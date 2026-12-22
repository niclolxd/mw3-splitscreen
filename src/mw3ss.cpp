// mw3ss.dll: MW3 split-screen mod for iw5sp.exe (Steam x64 build, see FEASIBILITY.md). Loaded by mw3ss.exe.
// Milestone 0: logging, call-site hooks, and a command mailbox (mw3ss_cmd.txt next to the exe is executed as
// console commands once per frame, then deleted) for driving tests from outside the game.
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <initializer_list>

namespace {

// ---- game build check and addresses (RVA from image base 0x140000000) ----
constexpr uintptr_t kImageBase = 0x140000000;
uintptr_t g_base = 0;
inline uintptr_t va(uintptr_t addr) { return g_base + (addr - kImageBase); }

using Cbuf_AddText_t = void (*)(int localClientNum, const char* text);
using Void_t = void (*)();

constexpr uintptr_t kCbufAddText = 0x14022f680;          // Cbuf_AddText(lc, text)
constexpr uintptr_t kScrDrawScreenField = 0x140083700;   // SCR_DrawScreenField(), once per frame
constexpr uintptr_t kSiteDrawScreenField = 0x140083a1f;  // call SCR_DrawScreenField in SCR_UpdateScreen

// ---- log ----
FILE* g_log = nullptr;
void logf(const char* fmt, ...) {
  if (!g_log) return;
  SYSTEMTIME t;
  GetLocalTime(&t);
  fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(g_log, fmt, ap);
  va_end(ap);
  fputc('\n', g_log);
  fflush(g_log);
}

char g_dir[MAX_PATH];  // game folder with trailing backslash

// ---- near trampolines and call-site patching ----
// A call site's rel32 can only reach +-2 GB, so each hook gets a small "jmp [rip]; dq target" stub allocated
// close to the game module.
uint8_t* g_stubs = nullptr;
size_t g_stubUsed = 0;

uint8_t* alloc_near(uintptr_t addr, size_t size) {
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  const uintptr_t gran = si.dwAllocationGranularity;
  for (uintptr_t off = gran; off < 0x70000000; off += gran) {
    for (uintptr_t cand : {(addr & ~(gran - 1)) - off, (addr & ~(gran - 1)) + off}) {
      void* p = VirtualAlloc(reinterpret_cast<void*>(cand), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
      if (p) return static_cast<uint8_t*>(p);
    }
  }
  return nullptr;
}

void* make_stub(void* target) {
  if (!g_stubs || g_stubUsed + 16 > 0x1000) return nullptr;
  uint8_t* s = g_stubs + g_stubUsed;
  g_stubUsed += 16;
  const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};  // jmp qword ptr [rip+0]
  memcpy(s, jmp, 6);
  memcpy(s + 6, &target, 8);
  return s;
}

// Redirect the E8 call at `site` (whose target must be `expected`) to `hook`. Returns false, changing nothing,
// when the bytes are not what this build should have.
bool patch_call(uintptr_t site, uintptr_t expected, void* hook) {
  auto p = reinterpret_cast<uint8_t*>(va(site));
  if (p[0] != 0xE8) {
    logf("patch_call %llx: not a call (%02x)", (unsigned long long)site, p[0]);
    return false;
  }
  const int32_t rel = *reinterpret_cast<int32_t*>(p + 1);
  if (reinterpret_cast<uintptr_t>(p) + 5 + rel != va(expected)) {
    logf("patch_call %llx: unexpected target", (unsigned long long)site);
    return false;
  }
  void* stub = make_stub(hook);
  if (!stub) return false;
  const intptr_t nrel = reinterpret_cast<intptr_t>(stub) - (reinterpret_cast<intptr_t>(p) + 5);
  if (nrel != static_cast<int32_t>(nrel)) return false;
  DWORD old;
  VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old);
  *reinterpret_cast<int32_t*>(p + 1) = static_cast<int32_t>(nrel);
  VirtualProtect(p, 5, old, &old);
  FlushInstructionCache(GetCurrentProcess(), p, 5);
  return true;
}

// ---- function detours ----
// Copies the first `n` bytes of the function (whole instructions, no RIP-relative ones: checked per hook against
// `expect`) to a trampoline that jumps back, and puts a 5-byte jmp to `hook` at the function start.
void* detour(uintptr_t fn, const uint8_t* expect, size_t n, void* hook) {
  auto p = reinterpret_cast<uint8_t*>(va(fn));
  if (memcmp(p, expect, n) != 0) {
    logf("detour %llx: unexpected bytes", (unsigned long long)fn);
    return nullptr;
  }
  if (!g_stubs || g_stubUsed + 48 > 0x1000) return nullptr;
  uint8_t* tramp = g_stubs + g_stubUsed;
  g_stubUsed += 32;
  memcpy(tramp, p, n);
  const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
  memcpy(tramp + n, jmp, 6);
  const uintptr_t back = reinterpret_cast<uintptr_t>(p) + n;
  memcpy(tramp + n + 6, &back, 8);
  void* stub = make_stub(hook);
  const intptr_t rel = reinterpret_cast<intptr_t>(stub) - (reinterpret_cast<intptr_t>(p) + 5);
  DWORD old;
  VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old);
  p[0] = 0xE9;
  *reinterpret_cast<int32_t*>(p + 1) = static_cast<int32_t>(rel);
  for (size_t i = 5; i < n; i++) p[i] = 0x90;
  VirtualProtect(p, n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), p, n);
  return tramp;
}

// Byte patch that can be undone.
struct BytePatch {
  uintptr_t addr;
  uint8_t bytes[4];
  size_t n;
  uint8_t orig[4];
  bool on;
};
void set_patch(BytePatch& b, bool on) {
  if (b.on == on) return;
  auto p = reinterpret_cast<uint8_t*>(va(b.addr));
  DWORD old;
  VirtualProtect(p, b.n, PAGE_EXECUTE_READWRITE, &old);
  if (on) {
    memcpy(b.orig, p, b.n);
    memcpy(p, b.bytes, b.n);
  } else {
    memcpy(p, b.orig, b.n);
  }
  VirtualProtect(p, b.n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), p, b.n);
  b.on = on;
}

// ---- Milestone 1: player 2 as a local co-op guest (plan: reports/05-m1-local-guest-plan.md) ----
template <class T> T& at(uintptr_t addr) { return *reinterpret_cast<T*>(va(addr)); }

struct NetAdr {  // 0x18 bytes in this build: +0 type, +4 ip[4], +8 port
  int type;
  uint8_t ip[4];
  uint16_t port;
  uint8_t pad[0x0e];
};
struct UserCmd {  // 0x40 bytes
  int serverTime, buttons, angles[3], weapon, offhand;
  int8_t forward, right, cam0, cam1;
  uint8_t rest[0x40 - 0x20];
};
static_assert(sizeof(UserCmd) == 0x40);

using NetAdrSetType_t = void (*)(NetAdr*, int);
using NetchanSetup_t = void (*)(int sock, void* chan, NetAdr* adr, int qport, void* out, int outLen, void* in, int inLen);
using DvarSetBoolByName_t = void (*)(const char*, bool);
using DvarSetBool_t = void (*)(void* dvar, bool);
using DvarSetStringByName_t = void (*)(const char*, const char*);
using CoopLaunch_t = void (*)(int lc);
using SysMilliseconds_t = int (*)();
using ClientUsercmd_t = void (*)(int clientNum, UserCmd* cmd);
using SvFrame_t = void (*)(int msec);
using DropClient_t = void (*)(void* client, const char* reason, int flag);

bool g_local = false;  // local split-screen session active
BytePatch g_noSend{0x140267970, {0xC3}, 1, {}, false};             // no frame packets to the remote slot
BytePatch g_noStall{0x140266ae0, {0x32, 0xC0, 0xC3}, 3, {}, false};  // never wait for the slot's frame acks
Void_t g_origPullInput = nullptr;   // FUN_140120860
SvFrame_t g_origSvFrame = nullptr;  // SV_Frame 0x14026b970
DropClient_t g_origDrop = nullptr;  // drop remote client 0x140263900
int g_p2Yaw = 0;
int g_p2Tick = 0;

bool local_start(const char* map, bool survival) {
  if (at<int>(0x1406e2558) >= 3) {
    logf("start refused: already connected");
    return false;
  }
  auto setType = reinterpret_cast<NetAdrSetType_t>(va(0x14023f330));
  auto setup = reinterpret_cast<NetchanSetup_t>(va(0x140249a50));
  at<int>(0x14064a028) = 0;
  at<DWORD>(0x1406479e4) = GetTickCount();
  setType(reinterpret_cast<NetAdr*>(va(0x140647a00)), 0);
  setType(reinterpret_cast<NetAdr*>(va(0x14064a070)), 0);
  NetAdr lb{};
  setType(&lb, 2);
  lb.ip[0] = 127; lb.ip[3] = 1; lb.port = 0;
  setup(0, reinterpret_cast<void*>(va(0x1406479f0)), &lb, 0, reinterpret_cast<void*>(va(0x140648028)), 0x1000,
        reinterpret_cast<void*>(va(0x140649028)), 0x1000);
  NetAdr fake{};  // type 1: "used" and "remote", and NET_SendPacket refuses it, so nothing leaves the PC
  fake.type = 1;
  fake.ip[0] = 0xde; fake.ip[1] = 0xad; fake.ip[2] = 0xbe; fake.ip[3] = 0xef; fake.port = 0x5353;
  setup(4, reinterpret_cast<void*>(va(0x14064a060)), &fake, 0, reinterpret_cast<void*>(va(0x14064a698)), 0x1000,
        reinterpret_cast<void*>(va(0x14064b698)), 0x1000);
  at<int>(0x14248ee58) = 2;
  at<uint8_t>(0x14247add3) = 1;
  at<uint8_t>(0x1406446ac) = 1;
  reinterpret_cast<DvarSetBoolByName_t>(va(0x1402c5300))("solo_play", false);
  reinterpret_cast<DvarSetBool_t>(va(0x1402c52b0))(at<void*>(0x14247add8), true);  // dvar "coop"
  reinterpret_cast<DvarSetStringByName_t>(va(0x1402c5e60))("coop_mapName", map);
  reinterpret_cast<DvarSetBoolByName_t>(va(0x1402c5300))("specialops", true);
  if (survival) reinterpret_cast<DvarSetBoolByName_t>(va(0x1402c5300))("so_survival", true);
  set_patch(g_noSend, true);
  set_patch(g_noStall, true);
  g_local = true;
  g_p2Yaw = 0;
  logf("local co-op start: %s (survival %d)", map, survival);
  reinterpret_cast<CoopLaunch_t>(va(0x140265a50))(0);
  return true;
}

void local_stop() {
  g_local = false;
  set_patch(g_noSend, false);
  set_patch(g_noStall, false);
  reinterpret_cast<NetAdrSetType_t>(va(0x14023f330))(reinterpret_cast<NetAdr*>(va(0x14064a070)), 0);
  at<int>(0x14248ee58) = 1;
  reinterpret_cast<Void_t>(va(0x140265ee0))();  // stopPrivateListen
  logf("local co-op stopped");
}

// Pulls local input each server frame; afterwards feed player 2 (client 1) one usercmd.
void hook_pull_input() {
  g_origPullInput();
  if (!g_local) return;
  const uintptr_t ent0 = 0x140f57cf0, ent1 = 0x140f57f90;
  if (at<int>(0x14252f4b8) < 4 || at<int>(0x142530ac8) != 4 || !at<uint8_t>(ent1 + 0xb4)) return;
  UserCmd c{};
  c.serverTime = at<int>(0x14252b62c);
  if (c.serverTime <= at<int>(0x1425332ec)) c.serverTime = at<int>(0x1425332ec) + 1;
  c.weapon = at<int>(0x14252f480);   // M1: same weapon as player 1's last cmd
  c.offhand = at<int>(0x14252f484);
  // Test pattern: walk forward for 2 s, then turn in place for 2 s, repeat.
  g_p2Tick++;
  if ((g_p2Tick / 40) % 2 == 0) {
    c.forward = 127;
  } else {
    g_p2Yaw = (g_p2Yaw + 400) & 0xffff;
  }
  c.angles[1] = g_p2Yaw;
  if (at<uint8_t>(ent0 + 0xb4)) at<uint8_t>(ent0 + 0xb2) |= 2;
  at<uint8_t>(ent1 + 0xb2) &= ~2;
  reinterpret_cast<ClientUsercmd_t>(va(0x140263750))(1, &c);
  at<uint8_t>(ent1 + 0xb2) |= 2;
  at<uint8_t>(ent0 + 0xb2) &= ~2;
  at<uint8_t>(ent1 + 0xb2) &= ~2;
  if (g_p2Tick % 100 == 1) {
    const float* o = reinterpret_cast<const float*>(va(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x1c));
    logf("p2 cmd t=%d, p2 origin %.0f %.0f %.0f", c.serverTime, o[0], o[1], o[2]);
  }
}

// SV_Frame runs even while the co-op load wait pauses the game: keep slot 1 "loaded" and acked.
void hook_sv_frame(int msec) {
  if (g_local) {
    const int now = reinterpret_cast<SysMilliseconds_t>(va(0x1402f2210))();
    static int logged = 0;
    if (logged++ % 200 == 0)
      logf("sv_frame: slot0 load %d marker %02x, slot1 load %d marker %02x, wait %d paused %d", at<int>(0x14064a034),
           at<uint8_t>(0x14252f469), at<int>(0x14064c6a4), at<uint8_t>(0x1425332e9), at<uint8_t>(0x1424a2e8a),
           at<uint8_t>(0x1424a2e8b));
    at<int>(0x14064c6a4) = 2;  // slot 1 (player 2)
    at<int>(0x14064c6a8) = now;
    at<uint8_t>(0x1425332e9) = 0x7f;
    at<int>(0x14064a034) = 2;  // slot 0 (player 1): normally set by the party's stats handshake, which we skip
    at<int>(0x14064a038) = now;
    at<uint8_t>(0x14252f469) = 0x7f;
  }
  g_origSvFrame(msec);
}

void hook_drop(void* client, const char* reason, int flag) {
  if (g_local && reinterpret_cast<uintptr_t>(client) == va(0x14252f4b8)) {
    logf("refused drop of player 2: %s", reason ? reason : "?");
    return;
  }
  g_origDrop(client, reason, flag);
}

bool install_m1() {
  static const uint8_t pullInput[] = {0x48, 0x89, 0x5c, 0x24, 0x08};
  static const uint8_t svFrame[] = {0x40, 0x57, 0x48, 0x83, 0xec, 0x20};
  static const uint8_t drop[] = {0x48, 0x83, 0xec, 0x28, 0x4c, 0x8b, 0xca};
  g_origPullInput = reinterpret_cast<Void_t>(detour(0x140120860, pullInput, sizeof pullInput, reinterpret_cast<void*>(hook_pull_input)));
  g_origSvFrame = reinterpret_cast<SvFrame_t>(detour(0x14026b970, svFrame, sizeof svFrame, reinterpret_cast<void*>(hook_sv_frame)));
  g_origDrop = reinterpret_cast<DropClient_t>(detour(0x140263900, drop, sizeof drop, reinterpret_cast<void*>(hook_drop)));
  return g_origPullInput && g_origSvFrame && g_origDrop;
}

// Mailbox lines starting with '!' are mod commands: "!start <map> [survival]", "!stop".
void mod_command(char* line) {
  char* arg = strchr(line, ' ');
  if (arg) *arg++ = 0;
  if (!strcmp(line, "!start") && arg) {
    char* opt = strchr(arg, ' ');
    if (opt) *opt++ = 0;
    local_start(arg, opt && !strncmp(opt, "survival", 8));
  } else if (!strcmp(line, "!stop")) {
    local_stop();
  } else {
    logf("unknown mod command %s", line);
  }
}

// ---- command mailbox ----
void run_mailbox() {
  static DWORD last = 0;
  const DWORD now = GetTickCount();
  if (now - last < 250) return;
  last = now;
  char path[MAX_PATH];
  snprintf(path, sizeof path, "%smw3ss_cmd.txt", g_dir);
  FILE* f = fopen(path, "rb");
  if (!f) return;
  static char buf[4096];
  const size_t n = fread(buf, 1, sizeof buf - 2, f);
  fclose(f);
  DeleteFileA(path);
  buf[n] = 0;
  if (n && buf[n - 1] != '\n') strcat(buf, "\n");
  logf("mailbox: %s", buf);
  // Lines starting with '!' are ours; the rest go to the game's console.
  static char game[4096];
  game[0] = 0;
  for (char* line = strtok(buf, "\r\n"); line; line = strtok(nullptr, "\r\n")) {
    if (line[0] == '!') {
      mod_command(line);
    } else {
      strncat(game, line, sizeof game - strlen(game) - 2);
      strcat(game, "\n");
    }
  }
  if (game[0]) reinterpret_cast<Cbuf_AddText_t>(va(kCbufAddText))(0, game);
}

// ---- hooks ----
void hook_draw_screen_field() {
  reinterpret_cast<Void_t>(va(kScrDrawScreenField))();
  run_mailbox();
}

DWORD WINAPI init(void*) {
  g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  GetModuleFileNameA(nullptr, g_dir, sizeof g_dir);
  if (char* s = strrchr(g_dir, '\\')) s[1] = 0;
  char path[MAX_PATH];
  snprintf(path, sizeof path, "%smw3ss.log", g_dir);
  g_log = fopen(path, "w");
  logf("mw3ss loaded, base %llx", (unsigned long long)g_base);
  g_stubs = alloc_near(g_base, 0x1000);
  if (!g_stubs) {
    logf("no stub memory near the module");
    return 0;
  }
  bool ok = patch_call(kSiteDrawScreenField, kScrDrawScreenField, reinterpret_cast<void*>(hook_draw_screen_field));
  logf("frame hook: %s", ok ? "ok" : "FAILED (unsupported build?)");
  logf("player 2 hooks: %s", install_m1() ? "ok" : "FAILED");
  return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) CloseHandle(CreateThread(nullptr, 0, init, nullptr, 0, nullptr));
  return TRUE;
}
