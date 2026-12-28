// mw3ss.dll: MW3 split-screen mod for iw5sp.exe (Steam x64 build, see FEASIBILITY.md). Loaded by mw3ss.exe.
// Milestone 0: logging, call-site hooks, and a command mailbox (mw3ss_cmd.txt next to the exe is executed as
// console commands once per frame, then deleted) for driving tests from outside the game.
#include <algorithm>
#include <new>
#include <string>
#include <vector>
#include <windows.h>
#include <d3d9.h>
#include <objbase.h>
#include <wincodec.h>
#include <math.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdlib>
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
  if (p[0] != 0xE8 && p[0] != 0xE9) {  // or a jump at the end of a function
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

DWORD g_mainThread = 0;  // the game thread that draws frames

// ---- function detours ----
// Copies the first `n` bytes of the function (whole instructions, no RIP-relative ones: checked per hook against
// `expect`) to a trampoline that jumps back, and puts a 5-byte jmp to `hook` at the function start.
// "orig" gets the way back before the jump is written: the game is running already and may call the function at any moment.
void* detour(uintptr_t fn, const uint8_t* expect, size_t n, void* hook, void* orig) {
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
  if (!stub) return nullptr;
  *reinterpret_cast<void* volatile*>(orig) = tramp;
  const intptr_t rel = reinterpret_cast<intptr_t>(stub) - (reinterpret_cast<intptr_t>(p) + 5);
  DWORD old;
  VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old);
  uint8_t now[8];  // the jump in one write
  memcpy(now, p, 8);
  now[0] = 0xE9;
  const int32_t rel32 = static_cast<int32_t>(rel);
  memcpy(now + 1, &rel32, 4);
  for (size_t i = 5; i < n && i < 8; i++) now[i] = 0x90;
  uint64_t all;
  memcpy(&all, now, 8);
  *reinterpret_cast<volatile uint64_t*>(p) = all;
  for (size_t i = 8; i < n; i++) p[i] = 0x90;
  VirtualProtect(p, n, old, &old);
  FlushInstructionCache(GetCurrentProcess(), p, n);
  return tramp;
}

// Byte patch that can be undone.
struct BytePatch {
  uintptr_t addr;
  uint8_t bytes[8];
  size_t n;
  uint8_t orig[8];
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
  uint8_t pad[4];
  float gunPitch, gunYaw;  // +0x24/+0x28: the server aims shots with these (report 07)
  uint8_t rest[0x40 - 0x2c];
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
#ifdef MW3SS_TEST
bool g_promptTest = false;  // "!ptest 1": player 2's pickup prompt always on, to see where its button lands
#endif
bool g_split = false;  // the two halves are being drawn
BytePatch g_noSend{0x140267970, {0xC3}, 1, {}, false};             // no frame packets to the remote slot
BytePatch g_noStall{0x140266ae0, {0x32, 0xC0, 0xC3}, 3, {}, false};  // never wait for the slot's frame acks
Void_t g_origPullInput = nullptr;   // FUN_140120860
SvFrame_t g_origSvFrame = nullptr;  // SV_Frame 0x14026b970
DropClient_t g_origDrop = nullptr;  // drop remote client 0x140263900
int g_p2Tick = 0;
extern DWORD g_svThread;
bool g_p2Joined = false;  // "SPLIT SCREEN" was chosen in the Special Ops menu
bool g_survivalMap = false;  // the running local mission is a Survival map
extern int g_xpBoost[2];

// ---- Milestone 2: player 2's controller (XInput) -> usercmd (mapping: reports/07-m2-pad-mapping.md) ----
struct XPad {
  DWORD packet;
  WORD buttons;
  BYTE lt, rt;
  SHORT lx, ly, rx, ry;
};
using XInputGetState_t = DWORD(WINAPI*)(DWORD, XPad*);
XInputGetState_t g_xget = nullptr;
enum : WORD {
  X_UP = 0x1, X_DOWN = 0x2, X_LEFT = 0x4, X_RIGHT = 0x8, X_START = 0x10, X_BACK = 0x20, X_L3 = 0x40, X_R3 = 0x80,
  X_LB = 0x100, X_RB = 0x200, X_A = 0x1000, X_B = 0x2000, X_X = 0x4000, X_Y = 0x8000
};

struct P2Pad {
  int index = -2;          // XInput slot of player 2's pad; -2 = pick automatically, -1 = none found
  int forcedIndex = -1;    // set by "!pad N"
  XPad pad{};
  bool connected = false;
  WORD prev = 0;
  uint32_t latched = 0;    // buttons pressed since the last usercmd (taps shorter than a server frame)
  float yaw = 0, pitch = 0;
  bool angInit = false;
  int stance = 0, stancePrev = 0;
  bool stanceHeld = false;
  DWORD stanceT0 = 0;
  bool weapNext = false;
  int slot = -1;           // D-pad equipment slot pressed (0 up, 1 down, 2 left, 3 right)
  int back = 0;            // gun to return to when that slot is pressed again
  float gunOff[2] = {};    // aiming down sights: gun angles minus view angles (sway)
  int sel = 0;
  bool alt = false;
  DWORD lastSwitch = 0, lastPoll = 0, lastScan = 0;
  bool altAuto = false;  // the second mode was not asked for by the player: stay in the one the gun comes up in
  WORD heldMask = 0;       // buttons held when the pause menu closed: ignored until released
  int fakeTap = 0;    // "!faketap MS": the fake trigger goes on and off every MS
  bool fake = false;  // "!fakepad": test input from the mailbox instead of XInput
  XPad fakePad{};
  DWORD fakeUntil = 0;  // fake input released at this tick (0 = held until the next command)
} g_p2;

// Player 2's input of every rendered frame since the last server frame. Player 1's commands reach the server one per
// frame; sending only one per server frame (20 Hz) lost quick trigger taps and rounded every fire rate up to 50 ms steps.
struct P2Input {
  uint32_t buttons;
  float pitch, yaw;
  int8_t forward, right;
  float gunOff[2] = {};  // where the gun pointed in the picture player 2 saw: the server part runs up to 50 ms later, and the gun has moved on
};
P2Input g_inq[40];
int g_inqN = 0;
P2Input g_inLast{};
float g_sentAng[48][2] = {};  // the last view angles sent, one per picture
bool g_logCmds = false;  // "!cmdlog 0|1"

// PlayStation controllers read directly over HID (DualSense / DualSense Edge / DualShock 4, USB or Bluetooth), for
// player 2 when Windows offers no second XInput pad, and for player 1 when there are two of them and no XInput pad (Steam Input does not always present them as XInput).
// A background thread keeps the latest state as an XInput-style XPad.
struct HidPad {
  CRITICAL_SECTION lock;
  XPad state{};
  bool open = false;
  DWORD lastReport = 0;
  bool onlyChanges = false;  // short Bluetooth reports may stop while nothing moves
  char name[48] = "";
  wchar_t path[260] = L"";  // of the last pad read here, kept while it is gone: it comes back here, and so to the same player
  uint64_t serial = 0;      // the same by cable and by Bluetooth; 0 not known
} g_hid[2];
SRWLOCK g_hidFind = SRWLOCK_INIT;  // held while looking for a pad: path and serial of both

bool hid_parse(const uint8_t* r, DWORD n, bool dualsense, bool shortReport, XPad& out) {
  // Returns false for reports we do not understand. o = offset of the left stick X byte.
  int o;
  if (r[0] == 0x01 && n >= 10) o = 1;                       // USB (both), or Bluetooth simple mode
  else if (dualsense && r[0] == 0x31 && n >= 12) o = 2;     // DualSense Bluetooth full report
  else if (!dualsense && r[0] == 0x11 && n >= 12) o = 3;    // DualShock 4 Bluetooth full report
  else return false;
  const bool btSimple = shortReport;                         // triggers come after the buttons
  const uint8_t lx = r[o], ly = r[o + 1], rx = r[o + 2], ry = r[o + 3];
  uint8_t lt, rt, b0, b1;
  if (dualsense && !btSimple) {
    lt = r[o + 4]; rt = r[o + 5]; b0 = r[o + 7]; b1 = r[o + 8];
  } else {
    b0 = r[o + 4]; b1 = r[o + 5]; lt = r[o + 7]; rt = r[o + 8];
  }
  XPad p{};
  p.lx = SHORT((int(lx) - 128) * 256);
  p.ly = SHORT(-(int(ly) - 128) * 256 - (ly < 128 ? 1 : 0));
  p.rx = SHORT((int(rx) - 128) * 256);
  p.ry = SHORT(-(int(ry) - 128) * 256 - (ry < 128 ? 1 : 0));
  p.lt = lt;
  p.rt = rt;
  WORD b = 0;
  static const WORD hat[8] = {X_UP, X_UP | X_RIGHT, X_RIGHT, X_RIGHT | X_DOWN, X_DOWN, X_DOWN | X_LEFT, X_LEFT, X_LEFT | X_UP};
  if ((b0 & 0xf) < 8) b |= hat[b0 & 0xf];
  if (b0 & 0x10) b |= X_X;  // square
  if (b0 & 0x20) b |= X_A;  // cross
  if (b0 & 0x40) b |= X_B;  // circle
  if (b0 & 0x80) b |= X_Y;  // triangle
  if (b1 & 0x01) b |= X_LB;
  if (b1 & 0x02) b |= X_RB;
  if (b1 & 0x10) b |= X_BACK;   // create / share
  if (b1 & 0x20) b |= X_START;  // options
  if (b1 & 0x40) b |= X_L3;
  if (b1 & 0x80) b |= X_R3;
  p.buttons = b;
  out = p;
  return true;
}

// The Bluetooth address of a pad. By cable the pad is asked; over Bluetooth that would change its reports, but Windows knows it.
uint64_t hid_serial(HANDLE d, bool dualsense, const HIDP_CAPS& caps) {
  wchar_t s[128] = L"";
  if (HidD_GetSerialNumberString(d, s, sizeof s) && wcslen(s) == 12) return wcstoull(s, nullptr, 16);
  uint8_t r[64] = {uint8_t(dualsense ? 0x09 : 0x12)};
  if (caps.InputReportByteLength != 64 || caps.FeatureReportByteLength > sizeof r || !HidD_GetFeature(d, r, sizeof r)) return 0;
  uint64_t n = 0;
  for (int i = 6; i > 0; i--) n = n << 8 | r[i];
  return n;
}
DWORD WINAPI hid_thread(void* second) {
  HidPad& pad = g_hid[second ? 1 : 0];
  const HidPad& other = g_hid[second ? 0 : 1];
  while (second && !g_hid[0].path[0]) Sleep(1000);  // a single pad is always the first
  for (;;) {
    // Find a PlayStation pad that is not the other one.
    AcquireSRWLockExclusive(&g_hidFind);
    HANDLE h = INVALID_HANDLE_VALUE;
    bool dualsense = false;
    DWORD len = 64;  // of a report: 64 over USB, more over Bluetooth, also for the short ones (the rest is padding)
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA ifd{sizeof ifd};
    for (DWORD i = 0; set != INVALID_HANDLE_VALUE && h == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &ifd); i++) {
      DWORD need = 0;
      SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
      auto* det = static_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(calloc(1, need));
      if (!det) continue;
      det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
      if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, nullptr, nullptr) && wcsncmp(det->DevicePath, other.path, 259)) {
        HANDLE d = CreateFileW(det->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (d != INVALID_HANDLE_VALUE) {
          HIDD_ATTRIBUTES a{sizeof a};
          PHIDP_PREPARSED_DATA pp = nullptr;
          HIDP_CAPS caps{};
          bool ok = HidD_GetAttributes(d, &a) && a.VendorID == 0x054c &&
                    (a.ProductID == 0x0ce6 || a.ProductID == 0x0df2 || a.ProductID == 0x05c4 || a.ProductID == 0x09cc) &&
                    HidD_GetPreparsedData(d, &pp) && HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS &&
                    caps.UsagePage == 1 && (caps.Usage == 5 || caps.Usage == 4);  // the gamepad collection
          if (pp) HidD_FreePreparsedData(pp);
          uint64_t serial = 0;
          if (ok) {
            dualsense = a.ProductID == 0x0ce6 || a.ProductID == 0x0df2;
            serial = hid_serial(d, dualsense, caps);
            ok = !serial || serial != other.serial;  // else the other pad, by cable and Bluetooth at once
          }
          if (ok) {
            h = d;
            len = caps.InputReportByteLength;
            snprintf(pad.name, sizeof pad.name, "%s", dualsense ? "DualSense" : "DualShock 4");
            wcsncpy(pad.path, det->DevicePath, 259);
            pad.serial = serial;
          } else {
            CloseHandle(d);
          }
        }
      }
      free(det);
    }
    if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);
    ReleaseSRWLockExclusive(&g_hidFind);
    if (h == INVALID_HANDLE_VALUE) {
      Sleep(2000);
      continue;
    }
    logf("playstation pad %d found (%s, reports of %lu bytes)", second ? 2 : 1, pad.name, len);
    uint8_t buf[1024];
    if (len < 10 || len > sizeof buf) len = sizeof buf;
    DWORD n = 0;
    while (ReadFile(h, buf, len, &n, nullptr)) {
      XPad p;
      const bool shortReport = buf[0] == 0x01 && len != 64;
      if (!hid_parse(buf, n, dualsense, shortReport, p)) continue;
      EnterCriticalSection(&pad.lock);
      pad.state = p;
      pad.open = true;
      pad.onlyChanges = shortReport;
      pad.lastReport = GetTickCount();
      LeaveCriticalSection(&pad.lock);
    }
    EnterCriticalSection(&pad.lock);
    pad.open = false;
    pad.state = XPad{};
    LeaveCriticalSection(&pad.lock);
    CloseHandle(h);
    logf("playstation pad %d disconnected", second ? 2 : 1);
    Sleep(1000);
  }
}

bool hid_get(HidPad& pad, XPad& out) {
  EnterCriticalSection(&pad.lock);
  const bool ok = pad.open && (pad.onlyChanges || GetTickCount() - pad.lastReport < 1000);
  if (ok) out = pad.state;
  LeaveCriticalSection(&pad.lock);
  return ok;
}

DWORD WINAPI rumble_thread(void*);
bool pad_init() {
  for (HidPad& pad : g_hid) InitializeCriticalSection(&pad.lock);
  CloseHandle(CreateThread(nullptr, 0, rumble_thread, nullptr, 0, nullptr));
  for (HidPad& pad : g_hid) CloseHandle(CreateThread(nullptr, 0, hid_thread, &pad == g_hid ? nullptr : &pad, 0, nullptr));
  for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
    if (HMODULE m = LoadLibraryA(dll)) {
      g_xget = reinterpret_cast<XInputGetState_t>(GetProcAddress(m, "XInputGetState"));
      if (g_xget) return true;
    }
  }
  return false;
}

// Who has which pad: XInput slots 0 to 3, and the PlayStation pads read directly. Each player keeps their slot while it answers.
int g_p1Slot = -1;  // 4, 5: a PlayStation pad read directly
int g_p2Raw = 4;    // the PlayStation pad that is player 2's when there is no XInput pad for them: 4 or 5
// The two controllers traded places in the lobby: everything asks for the slot it knows and gets the other one's pad.
int g_swap[2] = {-1, -1};
int real_slot(int slot) { return slot < 0 || g_swap[0] < 0 ? slot : slot == g_swap[0] ? g_swap[1] : slot == g_swap[1] ? g_swap[0] : slot; }
const char* pad_name(int slot) { return real_slot(slot) >= 4 ? g_hid[real_slot(slot) - 4].name : "Xbox controller"; }
bool pad_read(int slot, XPad& out) {
  slot = real_slot(slot);
  if (slot < 4) return slot >= 0 && g_xget && g_xget(DWORD(slot), &out) == ERROR_SUCCESS;
  static DWORD packet = 0;
  const bool ok = hid_get(g_hid[slot - 4], out);
  if (ok) out.packet = ++packet;
  return ok;
}
// Are two pads one, seen in two ways? They go down at the same moment, four times in a row, with the sticks alike.
// (The same buttons were not enough: two players in a menu do that at times, and player 2's pad was gone until it was plugged in again.)
struct PadTwin {
  int same = 0;
  WORD was[2] = {};
  DWORD since[2] = {}, apart = 0;  // apart: since when the two differ
  bool seen[2] = {};               // these buttons of the one were met by the other
};
bool pads_alike(PadTwin& t, const XPad& a, const XPad& b) {  // once per picture
  DWORD now = GetTickCount();
  if (!now) now = 1;
  const WORD is[2] = {a.buttons, b.buttons};
  for (int k = 0; k < 2; k++) {
    if (is[k] == t.was[k]) continue;
    if (t.was[k] && !t.seen[k]) t.same = 0;  // a press of one pad only
    t.was[k] = is[k], t.since[k] = now, t.seen[k] = false;
  }
  if (is[0] != is[1] || abs(a.lx - b.lx) + abs(a.ly - b.ly) + abs(a.rx - b.rx) + abs(a.ry - b.ry) > 0x4000) {
    // for a moment: one is read later than the other. Longer: another player's pad
    if (!t.apart) t.apart = now;
    else if (now - t.apart > 150) t.same = 0;
    return false;
  }
  t.apart = 0;
  if (is[0] && !t.seen[0] && !t.seen[1]) t.same = abs(int(t.since[0] - t.since[1])) <= 80 ? t.same + 1 : 0;
  t.seen[0] = t.seen[1] = true;
  return t.same >= 4;
}
// Another program may make a second PlayStation pad of one.
bool hid_is_double() {
  static PadTwin twin;
  static bool yes = false;
  XPad a, b;
  if (!pad_read(4, a) || !pad_read(5, b)) {
    twin = PadTwin{};
    return yes = false;
  }
  if (!yes && pads_alike(twin, a, b)) yes = true, logf("both PlayStation pads are the same one");
  return yes;
}
bool g_p1Lost = false;  // player 1's controller dropped out during a mission
DWORD g_soloSlot = 0;  // the slot of the pad in use while there is only one player
bool g_two = false;  // there is a player 2: in the lobby, while loading and in a mission. Else every pad is player 1's
bool g_p1Keyboard = false;  // player 1 chose split screen with the keyboard or mouse and there is only one pad: it is player 2's
bool g_rawToo = false;      // then: the PlayStation pad was used while the XInput pad was not, so there are two pads
bool hid_is_p1();
#ifdef MW3SS_TEST
XPad g_p1Fake{};
DWORD g_p1FakeUntil = 0;
bool g_p1Hid = false;  // "!p1hid 1": the PlayStation pad plays player 1 (with "!fakepad 0" for player 2)
#endif
bool trigger_down(int player, int w, int v);
bool single_pistol(int w);
bool game_menu_up();
// With a pistol player 1's trigger has the same rule as player 2's: a clear move back is a release.
void p1_pistol(XPad* out) {
  if (at<int>(0x1406e2558) != 6 || game_menu_up()) return;
  const int w = at<uint32_t>(0x14052a084 + 0xac) & 0x1800 ? 0 : at<int>(0x14052a084 + 0x330);  // not behind a mounted gun
  const bool down = trigger_down(0, w, out->rt);
  if (single_pistol(w)) out->rt = down ? 255 : 0;
}
bool p1_read(XPad* out) {
#ifdef MW3SS_TEST
  if (g_p1Hid && pad_read(4, *out)) return true;
  if (GetTickCount() < g_p1FakeUntil) {
    *out = g_p1Fake;
    p1_pistol(out);
    return true;
  }
#endif
  if (!g_two) {  // the first pad there is
    static DWORD scanned = 0;
    DWORD& slot = g_soloSlot;
    if (g_xget && g_xget(slot, out) == ERROR_SUCCESS) return p1_pistol(out), true;
    if (g_xget && (!scanned || GetTickCount() - scanned >= 1000)) {  // asking empty slots is slow
      scanned = GetTickCount();
      for (DWORD s = 0; s < 4; s++)
        if (g_xget(s, out) == ERROR_SUCCESS) return slot = s, p1_pistol(out), true;
    }
    for (int s = 4; s < 6; s++)
      if (pad_read(s, *out)) return p1_pistol(out), true;
    return false;
  }
  if (!pad_read(g_p1Slot, *out)) return false;
  p1_pistol(out);
  return true;
}
int pad_pick() {
  if (g_p2.forcedIndex >= 0) return g_p2.forcedIndex;
  static int lastMask = -1;
  int mask = 0, count = 0;
  for (DWORD i = 0; i < 4; i++) {
    XPad p;
    if (pad_read(int(i), p)) mask |= 1 << i, count++;
  }
  if (mask != lastMask) {
    lastMask = mask;
    logf("xinput slots connected: %d%d%d%d", mask & 1, (mask >> 1) & 1, (mask >> 2) & 1, (mask >> 3) & 1);
  }
  const int was = g_p1Slot, spare = 9 - g_p2Raw;  // the PlayStation pad that is not player 2's
  XPad p;
  const bool raw2 = pad_read(g_p2Raw, p), rawSpare = pad_read(spare, p), rawP1 = !mask && rawSpare && !hid_is_double();
  if (g_p1Slot >= 0 && !(g_p1Slot < 4 ? mask >> g_p1Slot & 1 : rawP1)) g_p1Slot = -1;
  static int p1Raw = -1;  // player 1's PlayStation pad in this mission: theirs again if both were off
  static bool twoXi = false;  // two XInput pads were there in this mission
  if (!g_local) p1Raw = -1, twoXi = false;
  twoXi |= count > 1;
  // (In a mission player 1 keeps a pad once they have one: player 2's went off, and player 1's was given to player 2.)
  const bool keeps = g_rawToo || (g_local && g_p1Slot >= 0 && (twoXi || !hid_is_p1()));
  if ((g_p1Keyboard && count == 1 && !keeps)) g_p1Slot = -1;
  else
    for (int i = 0; i < 4 && g_p1Slot < 0; i++)
      if ((mask >> i & 1) && i != g_p2.index) g_p1Slot = i;
  if (rawP1 && (raw2 || p1Raw == spare)) g_p1Slot = spare;  // two PlayStation pads and no other: one each
  else if (rawSpare && !raw2 && g_p1Slot < 4) g_p2Raw = spare;
  if (g_local && g_p1Slot >= 4) p1Raw = g_p1Slot;
  if (g_p1Slot != was) logf("player 1 pad: %s %d", g_p1Slot < 4 ? "XInput slot" : g_hid[g_p1Slot - 4].name, g_p1Slot);
  if (g_p2.index >= 0 && (mask >> g_p2.index & 1)) return g_p2.index;
  for (int i = 0; i < 4; i++)
    if ((mask >> i & 1) && i != g_p1Slot) return i;
  return -1;
}

float stick(SHORT v, float dead) {
  float f = v / 32767.f;
  if (f > 1) f = 1;
  if (f < -1) f = -1;
  float a = f < 0 ? -f : f;
  if (a < dead) return 0;
  a = (a - dead) / (1 - dead);
  return f < 0 ? -a : a;
}

// Both axes together with a round dead zone.
void stick2(SHORT sx, SHORT sy, float dead, float& x, float& y) {
  x = sx / 32767.f;
  y = sy / 32767.f;
  const float len = sqrtf(x * x + y * y);
  if (len <= dead) {
    x = y = 0;
    return;
  }
  const float full = (len - dead) / (1 - dead), k = (full > 1.f ? 1.f : full) / len;
  x *= k;
  y *= k;
}

float norm180(float a) {

  while (a > 180) a -= 360;
  while (a < -180) a += 360;
  return a;
}

// ---- Pause: player 2's own menu, and a real pause for both players ----
// The game's pause menu only freezes the game in solo play (0x140083ae0: not in co-op, where the partner is online).
// Here both players sit at one PC, so either player's menu pauses for both, through the game's own cl_paused dvar.
void hud_step(int by);
void layout_step(int by);
void side_step();
const char* const kPlaceNames[] = {"TOP", "BOTTOM", "LEFT", "RIGHT", "CLASSIC, TOP", "CLASSIC, BOTTOM"};
enum { M_RESUME, M_SENS, M_INVERT, M_ASSIST, M_FOV, M_HUD, M_LAYOUT, M_VIEW, M_RUMBLE, M_RESTART, M_QUIT, M_COUNT };
extern bool g_aimAssist;
struct P2Menu {
  bool open = false;
  int item = 0;
  bool confirm = false;  // RESTART / QUIT chosen: waiting for A (yes) or B (no)
  int stickDir = 0;      // left stick used as a d-pad: last direction, so one push is one step
} g_menu;
int g_p2Sens = 5;           // 1..10, 5 = default speed
bool g_p2Invert = false;
int g_fov[2] = {65, 65};    // each player's own field of view, 65 to 90; 65 is the game's
void fov_step(int player, int by) {
  const int v = g_fov[player] + by * 5;
  g_fov[player] = v < 65 ? 65 : v > 90 ? 90 : v;
}
bool g_p1Menu = false;      // player 1's pause menu (or a page opened from it) is up
bool g_pauseOurs = false;   // we set cl_paused, so we clear it
extern bool g_shopOpen;
extern int g_shopText;
constexpr float kMapScale = 1.35f;  // the minimaps, in split screen
int g_hudPart = 0;                  // being painted: 1 the minimap, 2 the texts under it
float hud_k();
int g_hudSize = 100;  // of the HUD in split screen, percent
float g_hudMul = 1.f;  // the same while the mod draws its part of it
const char* button_mark(const char* name, bool ps);
bool lobby_catches(int key, int down);
bool lobby_page();
extern char g_pendingMap[64];
const char* raw_top_menu();
void lobby_pad_menu(WORD pressed);
bool g_reloadHint = false;  // the "Reload" hint is being drawn
extern bool g_p2Text;
bool g_p2KnifeBlood = false;  // player 2 stabbed somebody: blood on the knife (shown by p2_add_weapon)
void p2_shield_blast(int event, int damage);
struct P2Hint { int type = 0, weapon = 0, time = 0; };  // "can't do that" messages
extern P2Hint g_p2Hint;
float g_stepUp = 0.f;
int g_smear = 1;  // "!smear 0|1": old pictures mixed in for player 2 (p2_old_picture)
// The game keeps one old picture, for player 1; player 2 has one of their own (hook_copy_screen).
bool p2_can_smear() { return g_smear != 0; }
float g_remoteBlur = 1.6f;  // "!dronelook BLUR"
#ifdef MW3SS_TEST
bool g_testThermal = false;
#endif
float p2_stun(uintptr_t ps, float sway[2], int* fade);
bool p2_script_key(int command);
DWORD g_readyShown[2] = {};  // when each player's HUD last showed "press ... to ready up"
bool ready_shown(int player) { return g_readyShown[player] && GetTickCount() - g_readyShown[player] < 250; }
bool g_p1Ready = false;      // player 1 readied up with B: told to the mission in the server frame
#ifdef MW3SS_TEST
int g_p1Key = 0;  // "!p1key N": a key event of player 1 for the mission
#endif
const char* raw_top_menu();
#ifdef MW3SS_TEST
int g_kind[2] = {-1, -1};  // "!kind 0 1": as if player 1 had an Xbox pad (0) and player 2 a PlayStation pad (1); -1: what is there
#endif
bool p2_ps() {  // player 2 has a PlayStation pad
#ifdef MW3SS_TEST
  if (g_kind[1] >= 0) return g_kind[1] == 1;
#endif
  return !g_p2.fake && real_slot(g_p2.index < 0 ? g_p2Raw : g_p2.index) >= 4;
}
int g_p1Speed = 100;         // player 1's look speed in percent
bool g_p1Invert = false, g_p1Assist = true, g_p1PsButtons = false;
bool g_p1IsHid = false;     // player 1's pad is a PlayStation pad, also when Steam shows it as an Xbox pad
bool g_p1PadUsed = false;   // the controller was used last, not the keyboard
bool p1_ps() {
#ifdef MW3SS_TEST
  if (g_kind[0] >= 0) return g_kind[0] == 1;
#endif
  if (g_two && g_p1Slot >= 0 && (g_swap[0] >= 0 || real_slot(g_p1Slot) >= 4)) return real_slot(g_p1Slot) >= 4;
  return g_p1PsButtons || g_p1IsHid;
}
bool p1_on_pad() { return g_p1PadUsed; }
void draw_p2_shop();
bool shop_on_top();
void shop_input(const XPad& p, WORD pressed);
void shop_server_cmd(const char* text);
void shop_send_replies();
bool shop_take_reply(const char* text);
extern int g_menuFull;

// Where player 1's half is: 0 top, 1 bottom, 2 left, 3 right; 4 and 5: classic, player 1 above or below. Player 2 has the other one.
int g_place = 0;
#ifdef MW3SS_TEST
bool g_rumbleLog = false;  // "!rumble 1"
#endif
extern bool g_rumble[2];
// Before version 0.6 another program did player 1's controller and kept its settings with the game's: taken over once.
void settings_from_game() {
  char path[MAX_PATH], line[256];
  snprintf(path, sizeof path, "%splayers2\\config.cfg", g_dir);
  FILE* f = fopen(path, "r");
  if (!f) return;
  float v = 0;
  int n = 0;
  while (fgets(line, sizeof line, f)) {
    if (sscanf(line, "seta gpad_sensitivity \"%f\"", &v) == 1 && v >= 0.2f && v <= 5.f) g_p1Speed = int(v * 100 + 0.5f);
    if (sscanf(line, "seta gpad_invert \"%d\"", &n) == 1) g_p1Invert = n != 0;
    if (sscanf(line, "seta gpad_aim_assist \"%d\"", &n) == 1) g_p1Assist = n != 0;
    if (sscanf(line, "seta gpad_ps_glyphs \"%d\"", &n) == 1) g_p1PsButtons = n != 0;
  }
  fclose(f);
}
void settings_save();
void settings_load() {
  settings_from_game();
  char path[MAX_PATH];
  snprintf(path, sizeof path, "%smw3ss.cfg", g_dir);
  FILE* f = fopen(path, "r");
  if (!f) return;
  char key[32];
  int v;
  bool known = false;
  while (fscanf(f, "%31s %d", key, &v) == 2) {
    known |= !strcmp(key, "p1_look_speed");
    if (!strcmp(key, "p2_sensitivity") && v >= 1 && v <= 10) g_p2Sens = v;
    if (!strcmp(key, "player1_half") && v >= 0 && v <= 5) g_place = v;  // 0 top, 1 bottom, 2 left, 3 right, 4 classic top, 5 classic bottom
    if (!strcmp(key, "p1_look_speed") && v >= 20 && v <= 500) g_p1Speed = v;  // percent
    if (!strcmp(key, "p1_invert")) g_p1Invert = v != 0;
    if (!strcmp(key, "p1_aim_assist")) g_p1Assist = v != 0;
    if (!strcmp(key, "p1_ps_buttons")) g_p1PsButtons = v != 0;
    if (!strcmp(key, "p1_rumble")) g_rumble[0] = v != 0;
    if (!strcmp(key, "p2_rumble")) g_rumble[1] = v != 0;
    if (!strcmp(key, "hud_size") && v >= 70 && v <= 140) g_hudSize = v;
    if (!strcmp(key, "p1_fov") && v >= 65 && v <= 90) g_fov[0] = v;
    if (!strcmp(key, "p2_fov") && v >= 65 && v <= 90) g_fov[1] = v;
    if (!strcmp(key, "p2_invert")) g_p2Invert = v != 0;
    if (!strcmp(key, "p2_aim_assist")) g_aimAssist = v != 0;
  }
  fclose(f);
  if (!known) settings_save();
}

void settings_save() {
  char path[MAX_PATH];
  snprintf(path, sizeof path, "%smw3ss.cfg", g_dir);
  FILE* f = fopen(path, "w");
  if (!f) {
    logf("cannot write mw3ss.cfg");
    return;
  }
  fprintf(f, "p1_look_speed %d\np1_invert %d\np1_aim_assist %d\np1_ps_buttons %d\n", g_p1Speed, g_p1Invert, g_p1Assist, g_p1PsButtons);
  fprintf(f, "p2_sensitivity %d\np2_invert %d\np2_aim_assist %d\np1_fov %d\np2_fov %d\nplayer1_half %d\nhud_size %d\np1_rumble %d\np2_rumble %d\n", g_p2Sens, g_p2Invert ? 1 : 0, g_aimAssist ? 1 : 0, g_fov[0], g_fov[1], g_place, g_hudSize, g_rumble[0], g_rumble[1]);
  fclose(f);
}

bool game_menu_up() { return at<int>(0x1406e2550) & 0x10; }     // key catcher: a game menu has the input
bool load_wait() { return at<uint8_t>(0x1424a2e8a) != 0; }       // co-op load wait: the game owns cl_paused

bool p2_menu_allowed() {
  using BoolFn_t = bool (*)();
  return g_local && g_split && at<int>(0x1406e2558) == 6 && at<int>(0x142530ac8) == 4 &&
         !load_wait() && !game_menu_up() && !reinterpret_cast<BoolFn_t>(va(0x1401a1e50))() &&
         !reinterpret_cast<BoolFn_t>(va(0x1401a1e40))();  // the last two: a cinematic is playing
}

void p2_menu_close() {
  if (!g_menu.open) return;
  g_menu.open = false;
  g_p2.heldMask = g_p2.pad.buttons;  // the closing button must not also jump or crouch
  g_p2.latched = 0;
  g_inqN = 0;
  g_inLast.buttons = 0;
  settings_save();
  logf("player 2 menu closed");
}

int menu_stick(const XPad& p) { return p.ly < -20000 ? 1 : p.ly > 20000 ? 2 : p.lx > 20000 ? 3 : p.lx < -20000 ? 4 : 0; }
void p2_menu_input(const XPad& p, WORD pressed) {
  int dy = pressed & X_DOWN ? 1 : pressed & X_UP ? -1 : 0, dx = pressed & X_RIGHT ? 1 : pressed & X_LEFT ? -1 : 0;
  const int dir = menu_stick(p);
  if (dir != g_menu.stickDir) {
    g_menu.stickDir = dir;
    if (dir == 1) dy = 1;
    if (dir == 2) dy = -1;
    if (dir == 3) dx = 1;
    if (dir == 4) dx = -1;
  }
  if (pressed & X_START) return p2_menu_close();
  if (g_menu.confirm) {
    if (pressed & X_B) g_menu.confirm = false;
    if (pressed & X_A) {
      const bool quit = g_menu.item == M_QUIT;
      logf("player 2 menu: %s", quit ? "quit" : "restart");
      p2_menu_close();
      reinterpret_cast<Cbuf_AddText_t>(va(kCbufAddText))(0, quit ? "disconnect\n" : "fast_restart\n");
    }
    return;
  }
  if (pressed & X_B) return p2_menu_close();
  g_menu.item = (g_menu.item + dy + M_COUNT) % M_COUNT;
  const bool a = pressed & X_A;
  switch (g_menu.item) {
    case M_RESUME: if (a) p2_menu_close(); break;
    case M_SENS:
      g_p2Sens += dx;
      if (g_p2Sens < 1) g_p2Sens = 1;
      if (g_p2Sens > 10) g_p2Sens = 10;
      break;
    case M_FOV: fov_step(1, dx); break;
    case M_HUD: hud_step(dx); break;
    case M_LAYOUT: if (a || dx) layout_step(dx < 0 ? -1 : 1); break;
    case M_VIEW: if (a || dx) side_step(); break;
    case M_RUMBLE: if (a || dx) g_rumble[1] = !g_rumble[1]; break;
    case M_INVERT: if (a || dx) g_p2Invert = !g_p2Invert; break;
    case M_ASSIST: if (a || dx) g_aimAssist = !g_aimAssist; break;
    default: if (a) g_menu.confirm = true; break;
  }
}

// Every frame: decide whether the game should be paused, and close player 2's menu when it can no longer be used.
bool p1_read(XPad* out);
const char* raw_top_menu();
struct { bool open = false; int row = 0; } g_page;  // "SPLIT-SCREEN"
DWORD g_p1FovAt = 0;  // when player 1 last changed their view
// For a moment the pause menu is away and both halves are back: the menu's picture is a single one, with the game's own angle.
bool fov_preview() {
  if (g_page.open && (!g_local || !g_p1Menu || !strstr(raw_top_menu(), "pausedmenu"))) g_page.open = false;
  if (g_page.open) return true;
  if (g_p1FovAt && (int(GetTickCount() - g_p1FovAt) > 1500 || !g_local || !g_p1Menu || !strstr(raw_top_menu(), "pausedmenu"))) g_p1FovAt = 0;
  return g_p1FovAt != 0;
}
// The two choices as in the World at War mod: how the screen is shared, and which part is player 1's.
const char* layout_name() { return g_place >= 4 ? "CLASSIC" : g_place >= 2 ? "SIDE BY SIDE" : "TOP AND BOTTOM"; }
const char* side_name() { return g_place == 2 ? "LEFT" : g_place == 3 ? "RIGHT" : g_place & 1 ? "BOTTOM" : "TOP"; }
void layout_step(int by) { g_place = (g_place / 2 + by + 3) % 3 * 2 + (g_place & 1), settings_save(); }
void side_step() { g_place ^= 1, settings_save(); }
void hud_step(int by) { g_hudSize = g_hudSize + by * 5 < 70 ? 70 : g_hudSize + by * 5 > 140 ? 140 : g_hudSize + by * 5; }
constexpr float kLook[10] = {0.6f, 0.8f, 1.f, 1.25f, 1.5f, 1.8f, 2.2f, 2.7f, 3.3f, 4.f};  // what 1 to 10 stand for
int p1_look() {
  const float v = float(g_p1Speed) / 100;
  int best = 0;
  for (int i = 1; i < 10; i++)
    if (fabsf(kLook[i] - v) < fabsf(kLook[best] - v)) best = i;
  return best + 1;
}
void p1_pad_settings(WORD pressed) {
  const int by = (pressed & X_RB) ? 1 : (pressed & X_LB) ? -1 : 0, to = p1_look() + by;
  if (by && to >= 1 && to <= 10) g_p1Speed = int(kLook[to - 1] * 100 + 0.5f);
  if (pressed & X_Y) g_p1Assist = !g_p1Assist;
  if (pressed & X_BACK) g_rumble[0] = !g_rumble[0];
  if (pressed & X_X) g_p1Invert = !g_p1Invert;
  if (pressed & (X_RB | X_LB | X_Y | X_BACK | X_X)) settings_save();
  if (!g_local) return;  // the rest is about the two halves
  if (const int size = (pressed & X_R3) ? 1 : (pressed & X_L3) ? -1 : 0) hud_step(size), settings_save(), g_p1FovAt = GetTickCount() | 1;
}
void p1_fov_input() {  // player 1's pause menu: the triggers, or the arrow keys left and right, do nothing else there
  static int was = 0;
  static bool wasUp = false;
  static WORD wasButtons = 0xFFFF;
  WORD buttons = 0xFFFF;
  int now = 0;
  const bool up = g_p1Menu && !g_menu.open && !g_page.open && strstr(raw_top_menu(), "pausedmenu");
  if (up) {
    XPad p{};
    if (p1_read(&p)) {
      now = p.rt > 100 ? 1 : p.lt > 100 ? -1 : 0, buttons = p.buttons;
      if (wasUp && !g_p1Keyboard) p1_pad_settings(buttons & ~wasButtons);
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (!now && pid == GetCurrentProcessId()) now = GetAsyncKeyState(VK_RIGHT) < 0 ? 1 : GetAsyncKeyState(VK_LEFT) < 0 ? -1 : 0;
  }
  if (g_local && wasUp && now && now != was) fov_step(0, now), settings_save(), g_p1FovAt = GetTickCount() | 1;  // not a trigger still held from aiming or firing
  was = now;
  wasUp = up;
  wasButtons = buttons;
  if (fov_preview()) at<float>(0x14062d034) = at<float>(0x142605084) = 0.f;  // the blur behind open menus, set anew when they are painted
}
void pause_entry();
void pause_frame() {
  using MenuOpen_t = bool (*)(int lc, const char* name);
  using SetInt_t = void (*)(uintptr_t dvar, int v);
  const bool inMatch = at<int>(0x1406e2558) == 6, inGame = g_local && inMatch;
  // The Steam overlay opens player 1's pause menu, again in every frame for as long as its flag stays set (0x140080b90): once
  // is enough, or nobody gets out of the menu any more.
  uint8_t& overlay = at<uint8_t>(0x1427933ab);
  static bool overlayWas = false;
  if ((overlay != 0) != overlayWas) logf("steam overlay flag %d", overlayWas = overlay != 0);
  if (inGame && overlay && (game_menu_up() || g_menu.open)) overlay = 0;
  if (!inMatch || !game_menu_up()) g_p1Menu = false;
  else if (reinterpret_cast<MenuOpen_t>(va(0x1402999b0))(0, "pausedmenu")) g_p1Menu = true;
  p1_fov_input();
  pause_entry();
  if (g_menu.open && !p2_menu_allowed()) p2_menu_close();
  // Sometimes the game keeps "a menu has the input" after the mission briefing with no menu open: player 1 has no HUD
  // and no controls. Clear it when that lasts a second.
  static DWORD stuckSince = 0;
  if (inGame && game_menu_up() && at<int>(0x142605050 + 0x14c0) == 0 && !load_wait()) {
    if (!stuckSince) stuckSince = GetTickCount();
    else if (GetTickCount() - stuckSince > 1000) {
      logf("clearing a stuck menu flag");
      reinterpret_cast<void(__fastcall*)(int, uint32_t)>(va(0x14007f310))(0, ~0x10u);
      stuckSince = 0;
    }
  } else {
    stuckSince = 0;
  }
  const uintptr_t paused = at<uintptr_t>(0x141efb7a8);
  if (!paused) return;
  if (load_wait()) {
    g_pauseOurs = false;
    return;
  }
  const bool want = inGame && (g_split || g_menuFull) && (g_menu.open || g_p1Menu);
  if (!want && !g_pauseOurs) return;
  if (*reinterpret_cast<int*>(paused + 0x10) != int(want)) reinterpret_cast<SetInt_t>(va(0x1402c5ad0))(paused, want);
  if (want != g_pauseOurs) logf("game %s", want ? "paused" : "resumed");
  g_pauseOurs = want;
}

uintptr_t weapon_def(int w);
bool single_pistol(int w) {  // and not a machine pistol, which fires as long as it is held (0x140026e30: 0)
  const uintptr_t d = w & 0xff ? weapon_def(w) : 0;
  return d && at<int>(d + 0x58) == 5 && reinterpret_cast<int(__fastcall*)(uint64_t, uint8_t)>(va(0x140026e30))(uint32_t(w), 0) != 0;
}
// Is the fire trigger down? For pistols a quick spam rarely lets the trigger all the way up, so there a clear move
// back counts as a release and a clear move in as a new pull. Other guns: a simple threshold, so easing off a held
// trigger does not interrupt automatic fire.
bool trigger_down(int player, int w, int v) {
  static struct { bool down; int peak, low; } all[2] = {};
  auto& [down, peak, low] = all[player];
  if (!single_pistol(w)) {
    peak = low = v;
    return down = v > 30;
  }
  if (down) {
    if (v > peak) peak = v;
    if (v <= 30 || v < peak - 50) {
      down = false;
      low = v;
    }
  } else {
    if (v < low) low = v;
    if (v > 30 && (v > low + 35 || low <= 30)) {
      down = true;
      peak = v;
    }
  }
  return down;
}
bool p2_trigger(BYTE rt) {
  const uintptr_t ch = at<uintptr_t>(0x141140c30);
  return trigger_down(1, ch && !(at<uint32_t>(ch + 0xb0d8 + 0xac) & 0x1800) ? at<int>(ch + 0xb0d8 + 0x330) : 0, rt);
}

// ---- Turning and aim assist ----
bool g_aimAssist = true;  // player 2's pause menu; kept in mw3ss.cfg
float p2_ads();
int p2_camera_turret();
extern float g_rawAng[3];
extern float g_p2TanX, g_p2TanY;
extern bool g_p2Remote;
bool p2_eye_now(float out[3]);
#include "aim.h"
int mounted_gun(uintptr_t ps) {  // -1: not behind one
  return at<uint32_t>(ps + 0xac) & 0x1800 ? int(reinterpret_cast<uint32_t(__fastcall*)(uintptr_t)>(va(0x140072200))(va(ps)) & 0xff) : -1;
}

// Every rendered frame: read the pad, integrate look, run the stance and weapon-switch button logic.
#ifdef MW3SS_TEST
int g_turnLog = 0;
#endif
float g_p2LookZoom = 1.f;  // slower turning the further a sight zooms in, as for player 1
// A PlayStation pad that Steam also presents as an Xbox pad to player 1 is not player 2's: both show the same buttons.
bool hid_is_p1() {
  const int mine = g_two ? g_p1Slot : int(g_soloSlot);
  static int of = 4, with = -1;
  static PadTwin twin;
  static bool yes = false, before = false;  // before: it was until it was unplugged, so one press is enough
  XPad hid, one;
  if (of != g_p2Raw || mine >= 4 || (mine >= 0 && mine != with)) {
    of = g_p2Raw;
    if (mine >= 0) with = mine;
    twin = PadTwin{};
    return yes = before = false;
  }
  if (!pad_read(g_p2Raw, hid)) {
    before |= yes;
    twin = PadTwin{before ? 3 : 0};
    return yes = false;
  }
  if (!yes && pad_read(mine, one) && pads_alike(twin, one, hid)) logf("the PlayStation pad is player 1's"), yes = true;
  return yes;
}
bool p1_any_pad(XPad& p) { return p = XPad{}, p1_read(&p); }
void rumble_frame();
// ---- Player 1's controller: presses the game's own commands and keys ----
void game_key(int command, int id) {  // 0x14007c3a0: what stands behind every bound key; numbers as in the list at 0x1404c1870, up is one more than down
  reinterpret_cast<void(__fastcall*)(int, int, int)>(va(0x14007c3a0))(0, command, id);
}
// Buttons for the shortcuts of the menus: outside a match only (in one X shares money and the triggers change settings), not in our lobby (Y swaps the controllers), and not while a name is typed.
bool menu_shortcuts() { return at<int>(0x1406e2558) <= 1 && !lobby_page() && !at<int>(0x142615f80) && !at<int>(0x142615f84); }
void menu_key(int key) {  // 0x14007eaf0, a key of the keyboard: down and up
  auto event = reinterpret_cast<void(__fastcall*)(int, int, int)>(va(0x14007eaf0));
  event(0, key, 1), event(0, key, 0);
}
XPad g_p1Pad{};       // of this picture; empty without a controller
bool g_p1PadOn = false;
WORD g_p1PadHeld = 0;  // still down from a menu: does nothing until it was let go
bool pad_moved(const XPad& p) { return p.buttons || p.lt > 60 || p.rt > 60 || abs(p.lx) + abs(p.ly) > 12000 || abs(p.rx) + abs(p.ry) > 12000; }
void p1_buttons() {  // once per picture
  XPad p;
  const bool on = p1_any_pad(p);
  if (on != g_p1PadOn) logf("player 1's controller %s", on ? "is there" : "is gone");
  if (!on) g_p1PadUsed = false;
  else if (!g_p1PadOn || pad_moved(p)) g_p1PadUsed = true;
  g_p1PadOn = on, g_p1Pad = p;
  // a tap of X reloads, holding it uses things; a key of the keyboard does both at once
  if (const uintptr_t hold = at<uintptr_t>(0x14114a9d0); hold && at<int>(0x1406e2558) == 6) *reinterpret_cast<int*>(hold + 0x10) = g_p1PadUsed ? 250 : 0;
  static const struct { WORD button; int command; } kKeys[] = {
      {X_R3, 3}, {X_RB, 5}, {X_LB, 7}, {X_L3, 9}, {X_X, 11}, {X_UP, 15}, {X_DOWN, 17}, {X_LEFT, 19}, {X_RIGHT, 21}, {X_B, 23}, {X_A, 25}, {X_BACK, 63}};
  static WORD down = 0, prev = 0;  // told to the game; the last picture
  static bool fire = false, aim = false, menuWas = false, playWas = false;
  const int state = at<int>(0x1406e2558);
  const bool menu = at<uint32_t>(0x1406e2550) & 0x11, match = state == 6, play = match && !menu && !g_menu.open;  // 0x10 a menu, 1 the console
  g_p1PadHeld &= p.buttons;
  const WORD b = p.buttons & ~g_p1PadHeld, pressed = b & ~prev;
  prev = b;
  if (play && !playWas && on) game_key(2, 1100), game_key(14, 1101), game_key(10, 1003);  // let go while the match was loading: fire, aim, sprint
  playWas = play;
  for (int i = 0; i < int(sizeof kKeys / sizeof *kKeys); i++) {
    const WORD k = kKeys[i].button;
    const bool want = play && (b & k);
    if (want == bool(down & k)) continue;
    down ^= k;
    game_key(kKeys[i].command + !want, 1000 + i);
  }
  if (const bool want = play && p.rt > 30; want != fire) fire = want, game_key(fire ? 1 : 2, 1100);
  if (const bool want = play && p.lt > (aim ? 20 : 30); want != aim) aim = want, game_key(aim ? 13 : 14, 1101);
  if (menu) {
    static const struct { WORD button; int key; } kMenu[] = {{X_UP, 154}, {X_DOWN, 155}, {X_LEFT, 156}, {X_RIGHT, 157}, {X_A, 13}, {X_B, 27}, {X_START, 27}};
    static WORD was = 0;
    static DWORD next = 0;
    WORD m = p.buttons;
    static const WORD kDirs[] = {0, X_DOWN, X_UP, X_RIGHT, X_LEFT};
    m |= kDirs[menu_stick(p)];  // the left stick is a d-pad here
    // "Click to continue" after loading (menu 3): the game drops every key there but the mouse button and escape
    if (!match && at<int>(0x142615b20) == 3 && (m & (X_A | X_X))) m = (m & ~X_A) | X_B;
    if (!menuWas) was = m;  // still down from the match
    const DWORD t = GetTickCount();
    for (const auto& k : kMenu) {
      if (!(m & k.button)) continue;
      const bool first = !(was & k.button);
      if (first || ((k.button & (X_UP | X_DOWN | X_LEFT | X_RIGHT)) && int(t - next) > 0)) menu_key(k.key), next = t + (first ? 400 : 120);
    }
    // Shortcuts that only had a key: Friends (F), Filter (F1), pages, top and bottom of a list. The hints name them the same way (shop_label).
    static WORD shortWas = 0;
    static const struct { WORD button; int key; } kShort[] = {{X_Y, 'f'}, {X_X, 167}, {X_LB, 164}, {X_RB, 163}, {1, 165}, {2, 166}};  // 1, 2: the triggers
    const WORD s = WORD((p.buttons & (X_Y | X_X | X_LB | X_RB)) | (p.lt > 100 ? 1 : 0) | (p.rt > 100 ? 2 : 0));
    if (!menuWas) shortWas = s;
    if (menu_shortcuts())
      for (const auto& k : kShort)
        if (s & ~shortWas & k.button) menu_key(k.key);
    shortWas = s;
    was = m;
    g_p1PadHeld |= p.buttons;  // what is down when the menu closes does nothing in the match
  } else if (match) {
    if (pressed & X_START) menu_key(27);
    if (play && (pressed & X_Y)) game_key(66, 1102);  // weapnext
  } else if ((state == 1 || state == 2) && (pressed & (X_A | X_B | X_START))) {
    menu_key(27);  // a film before the menus
  }
  menuWas = menu;
}
int8_t axis8(float v) { return int8_t(v > 1 ? 127.f : v < -1 ? -127.f : v * 127.f); }
// The console's turning speeds in degrees a second (pitch, yaw), from the hip and aiming; the stick's curve.
void hook_p1_mouse(UserCmd* c, float weaponTime) {  // 0x14007e3c3: buttons and the keyboard's movement are in, the mouse comes now
  static LARGE_INTEGER last{};
  LARGE_INTEGER t, f;
  QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
  float dt = last.QuadPart ? float(double(t.QuadPart - last.QuadPart) / double(f.QuadPart)) : 0.f;
  dt = dt > 0.1f ? 0.1f : dt;
  last = t;
  const XPad& p = g_p1Pad;
  constexpr uintptr_t ps = 0x1406e4768;  // player 1's state as the last snapshot has it
  if (g_p1PadOn && (c->forward || c->right) && !pad_moved(p)) g_p1PadUsed = false;
  float rx, ry, mx, my;
  stick2(p.rx, p.ry, 0.2f, rx, ry);
  stick2(p.lx, p.ly, 0.2f, mx, my);
  if (g_p1PadOn && !(at<uint32_t>(ps + 0xc) & 0x800) && !g_menu.open) {
    float &pitch = at<float>(0x1406e2738), &yaw = at<float>(0x1406e273c);
    AimView view{reinterpret_cast<const float*>(va(0x140534e60)), {norm180(pitch + at<float>(ps + 0x60)), norm180(yaw + at<float>(ps + 0x64))}, {}, at<float>(0x140534e58), at<float>(0x140534e5c), at<float>(0x1406e2728)};
    aim_axis(view.angles[0], view.angles[1], view.axis);
    if (!(view.zoom > 0.01f && view.zoom < 1)) view.zoom = 1;  // a wide view does not turn faster; a sight turns slower
    float turn[2];
    aim_frame(0, 0x14052a084, view, g_p1Assist && view.tanX > 0 && view.tanY > 0, rx, g_p1Invert ? -ry : ry, mx, p.lt > 30, false, mounted_gun(0x14052a084), 0.5f * float(g_p1Speed) / 100, dt, turn);
    float dp = turn[0], dy = turn[1];
    const float most[2] = {at<float>(0x1406e272c), at<float>(0x1406e2730)};  // a stun's limit, degrees a second; 0 none
    if (most[0] > 0) dp = fmaxf(-most[0] * dt, fminf(most[0] * dt, dp));
    if (most[1] > 0) dy = fmaxf(-most[1] * dt, fminf(most[1] * dt, dy));
    if (!(at<uint32_t>(ps + 0x14) & 1)) pitch += dp, yaw += dy;
    if (mx != 0 || my != 0) c->forward = axis8(my), c->right = axis8(mx);
    if ((at<uint32_t>(ps + 0x10) & 0x50000) && (rx != 0 || ry != 0)) c->pad[0] = uint8_t(axis8((g_p1Invert ? 1.f : -1.f) * ry)), c->pad[1] = uint8_t(axis8(rx));  // what the mouse steers there
  }
  reinterpret_cast<void(__fastcall*)(UserCmd*, float)>(va(0x14007d9f0))(c, weaponTime);
}
void hook_p1_remote(int lc, UserCmd* c) {  // 0x14007e37c: steering a missile
  reinterpret_cast<void(__fastcall*)(int, UserCmd*)>(va(0x14007de20))(lc, c);
  float x, y;
  stick2(g_p1Pad.rx, g_p1Pad.ry, 0.2f, x, y);
  if (g_p1PadOn && (x != 0 || y != 0)) c->rest[0x3e - 0x2c] = uint8_t(axis8((g_p1Invert ? 1.f : -1.f) * y)), c->rest[0x3f - 0x2c] = uint8_t(axis8(-x));
}
// A game menu has player 1's input. Looked at in every frame: while the game is paused it makes no commands, and
// hook_create_cmd never saw the pause menu. The A that chose "Resume" was a jump then.
uint32_t g_p1Held = 0;  // buttons kept from the game until they are up
int g_p1HeldStance = -1;
DWORD g_p1MenuAt = 0;   // when a menu was last open
void p1_menu_watch() {
  if (at<int>(0x1406e2558) != 6 || !game_menu_up()) return;
  if (g_p1HeldStance < 0) g_p1HeldStance = at<int>(0x1406e26fc);
  g_p1Held = ~uint32_t(0x100 | 0x200 | 0x1000 | 0x400000);  // all but the stance and the gun's second mode, which is no button
  g_p1MenuAt = GetTickCount();
}

#ifdef MW3SS_TEST
void gone_test();
#endif
bool g_p1Zoom = false;  // player 1 clicked R3: told to the mission in the server frame
#ifdef MW3SS_TEST
DWORD g_p1TurnUntil = 0, g_p1TurnFrom = 0;  // "!p1turn MS": how far player 1 turned and walked in that time
void p1_turn_test() {
  static float at0[2];
  static LARGE_INTEGER t0;
  LARGE_INTEGER t, f;
  if (!g_p1TurnUntil || at<int>(0x1406e2558) != 6) return;
  QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
  static float turned[2], last[2];
  const float now[2] = {at<float>(0x1406e2738), at<float>(0x1406e273c)};
  if (g_p1TurnFrom) g_p1TurnFrom = 0, t0 = t, turned[0] = turned[1] = 0, memcpy(last, now, sizeof last), at0[0] = at<float>(0x14052a084 + 0x1c), at0[1] = at<float>(0x14052a084 + 0x20);
  for (int i = 0; i < 2; i++) turned[i] += norm180(now[i] - last[i]), last[i] = now[i];
  if (GetTickCount() < g_p1TurnUntil) return;
  g_p1TurnUntil = 0;
  const float s = float(double(t.QuadPart - t0.QuadPart) / double(f.QuadPart)), dx = at<float>(0x14052a084 + 0x1c) - at0[0], dy = at<float>(0x14052a084 + 0x20) - at0[1];
  const uintptr_t hold = at<uintptr_t>(0x14114a9d0);
  logf("p1 turn: %.1f %.1f degrees a second, walked %.0f a second, ads %.2f zoom %.2f, stance %d, weapon %x, hold %d, clip %d", turned[0] / s, turned[1] / s, sqrtf(dx * dx + dy * dy) / s,
       at<float>(0x14052a084 + 0x338), at<float>(0x1406e2728), at<int>(0x1406e26fc), at<int>(0x14052a084 + 0x330), hold ? *reinterpret_cast<int*>(hold + 0x10) : -1, at<int>(0x14052a084 + 0x3cc + 4));
}
void bot_frame();
#endif
void pad_poll() {
#ifdef MW3SS_TEST
  bot_frame();
  gone_test();
#endif
#ifdef MW3SS_TEST
  p1_turn_test();
#endif
  p1_menu_watch();
  p1_buttons();
  if (!g_xget) return;
  {  // R3 is "+melee" here, the keyboard's key is "+melee_zoom": scopes with a second zoom listen for that one
    static bool was = false;
    XPad mine;
    const bool down = g_local && at<int>(0x1406e2558) == 6 && !game_menu_up() && p1_read(&mine) && (mine.buttons & X_R3);
    if (down && !was) g_p1Zoom = true;
    was = down;
  }
  rumble_frame();
  const DWORD now = GetTickCount();
  static DWORD twoAt = 0;
  if (g_local || g_pendingMap[0] || lobby_page()) twoAt = now | 1;
  if (!g_local && !g_pendingMap[0] && raw_top_menu()[0] && !lobby_page() && !g_p2.pad.buttons) twoAt = 0;  // left the lobby
  if (const bool two = twoAt && int(now - twoAt) < 2000; two != g_two) {  // not in the short gaps between them
    g_two = two;
    g_swap[0] = g_swap[1] = -1;
    XPad x;  // player 1 keeps the pad that was used so far
    if (!two && g_p1Slot >= 0 && g_p1Slot < 4) g_soloSlot = DWORD(g_p1Slot);
    g_p1Slot = two && !g_p1Keyboard && g_xget(g_soloSlot, &x) == ERROR_SUCCESS ? int(g_soloSlot) : -1;
    g_p2.index = -1;
    g_p2.lastScan = 0;
    g_p2.heldMask = 0xFFFF;  // the button that opened the lobby is still down
    logf(two ? "two players: the pads are shared out" : "one player: any pad is player 1's");
  }
  // Player 1's controller drops out in a mission: the game waits, as it does for player 2.
  XPad one;
  if (g_p1Slot >= 0 && !pad_read(g_p1Slot, one)) {
    logf("player 1 pad disconnected");
    g_p1Slot = -1;
    g_p2.lastScan = 0;
    g_p1Lost = g_local && at<int>(0x1406e2558) == 6;
    if (g_menu.open) p2_menu_close();
  }
  if (g_p1Slot >= 0 || !g_local) g_p1Lost = false;
  static bool p1Told = false;  // it may have dropped out where no menu can open, such as in a shop: then afterwards
  if (!g_p1Lost) p1Told = false;
  else if (!p1Told && !strcmp(raw_top_menu(), "pausedmenu")) p1Told = true;
  else if (!p1Told && p2_menu_allowed()) {
    p1Told = true;
    reinterpret_cast<uint64_t (*)(int, int)>(va(0x14029f3f0))(0, 2);  // opens player 1's pause menu
  }
  hid_is_double();  // they need some presses to know
  const bool rawIsP1 = hid_is_p1();
  g_p1IsHid = rawIsP1;
  {
    static DWORD alone = 0;
    XPad raw, x;
    if (!g_two) g_rawToo = false;
    if (g_two && !g_local && g_p1Keyboard && !g_rawToo && g_p1Slot < 0 && pad_read(g_p2.index, x) && pad_read(g_p2Raw, raw) && raw.buttons && !x.buttons) {
      if (!alone) alone = now | 1;
      else if (int(now - alone) > 60) g_rawToo = true, g_p2.index = -1, g_p2.lastScan = 0;  // the XInput pad is player 1's, as with two of them
    } else {
      alone = 0;
    }
  }
  static bool p2Lost = false;  // player 2's dropped out, and the menu that says so has not been shown yet
  if (!g_local) p2Lost = false;
  if (g_two && now - g_p2.lastScan > 2000) {  // (re)scan every 2 s
    g_p2.lastScan = now;
    const int index = pad_pick();
    if (index >= 0 && index != g_p2.index) logf("player 2 pad: XInput slot %d", index);
    g_p2.index = index;
  }
  if (g_p2.fake) {
    if (g_p2.fakeUntil && GetTickCount() >= g_p2.fakeUntil) g_p2.fakePad = XPad{};
    g_p2.pad = g_p2.fakePad;
    if (g_p2.fakeTap) g_p2.pad.rt = (now / g_p2.fakeTap) & 1 ? 255 : g_p2.fakePad.rt;  // up only to the fake trigger value
  } else if (g_p2.index >= 0 && pad_read(g_p2.index, g_p2.pad)) {
    // second XInput pad
  } else if (!rawIsP1 && g_two && pad_read(g_p2Raw, g_p2.pad)) {  // (asked in the menus, too: it needs some presses to know)
    if (!g_p2.connected) logf("player 2 pad: %s", g_hid[g_p2Raw - 4].name);
  } else {
    if (g_p2.connected) {
      logf("player 2 pad disconnected");
      p2Lost = g_local && !g_menu.open;
    }
    if (p2Lost && !g_shopOpen && !g_menu.open && p2_menu_allowed()) {  // the game waits until it is back
      p2Lost = false;
      g_menu = P2Menu{};
      g_menu.open = true;
    }
    g_p2.connected = false;
    g_p2.pad = XPad{};
    if (g_p2.forcedIndex < 0) g_p2.index = -1;
    return;
  }
  g_p2.connected = true;
  p2Lost = false;
  // the precise clock: GetTickCount moves in steps of 16 ms, which made turning uneven
  static LARGE_INTEGER ticks = {}, perSecond = {};
  if (!perSecond.QuadPart) QueryPerformanceFrequency(&perSecond);
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  const float dt = ticks.QuadPart ? float(double(t.QuadPart - ticks.QuadPart) / double(perSecond.QuadPart)) : 0.f;
  ticks = t;
  const XPad& p = g_p2.pad;
  g_p2.heldMask &= p.buttons;
  const WORD b = p.buttons & ~g_p2.heldMask, pressed = b & ~g_p2.prev, released = g_p2.prev & ~b;
  g_p2.prev = b;
  if (const int state = at<int>(0x1406e2558); state != 6) {  // at the menus
    if (state <= 1 && !g_local) lobby_pad_menu(pressed);  // not while a mission loads
    return;
  }
  if (!g_local) return;
  if (g_p1Lost && game_menu_up() && strstr(raw_top_menu(), "eog_")) {  // the end screen is player 1's: without their pad nobody could go on
    static int stick = 0;
    const int dir = menu_stick(p), push = dir != stick ? dir : 0;
    stick = dir;
    const int key = (pressed & X_UP) || push == 2 ? 154 : (pressed & X_DOWN) || push == 1 ? 155 : pressed & X_A ? 13 : 0;
    auto send = reinterpret_cast<void(__fastcall*)(int, int, int)>(va(0x14029baa0));
    if (key) send(0, key, 1), send(0, key, 0);
    g_p2.latched = 0;
    g_inqN = 0;
    return;
  }
  if (g_menu.open) return p2_menu_input(p, pressed);
  if (g_shopOpen) {
    g_p2.latched = 0;
    g_inqN = 0;
    g_inLast.buttons = 0;
    if (!g_p1Menu) shop_input(p, pressed);
    return;
  }
  if ((pressed & X_START) && p2_menu_allowed()) {
    g_menu = P2Menu{};
    g_menu.open = true;
    g_menu.stickDir = menu_stick(p);  // still held from walking: that went from RESUME up to QUIT MISSION
    logf("player 2 menu opened");
    return;
  }
  if (g_pauseOurs) {  // player 1 paused: do not turn or act until the game runs again
    if ((pressed & X_START) && !strcmp(raw_top_menu(), "pausedmenu")) {  // player 1 may have no pad left: player 2 can go on, too
      logf("player 2 closes player 1's pause menu");
      reinterpret_cast<uint64_t (*)(int, int)>(va(0x14029f3f0))(0, 0);
      g_p2.heldMask |= X_START;
    }
    g_p2.latched = 0;
    g_inqN = 0;
    return;
  }

  if ((pressed & X_B) && ready_shown(1) && !g_p2Remote) {  // ready for the next wave, without crouching
    p2_script_key(80);
    g_p2.heldMask |= X_B;
    return;
  }

  // Look: right stick, squared response, slower while aiming.
  float rx, ry, mx, my;
  stick2(p.rx, p.ry, 0.2f, rx, ry);
  stick2(p.lx, p.ly, 0.2f, mx, my);
  const float step = dt < 0.1f ? dt : 0.1f;
  float lookYaw = 0, lookPitch = 0;
  if (at<uintptr_t>(0x141140c30)) {
    float eye[3] = {}, turn[2];
    const bool seen = p2_eye_now(eye) && g_p2TanX > 0 && g_p2TanY > 0;
    AimView view{eye, {norm180(g_rawAng[0]), norm180(g_rawAng[1])}, {}, g_p2TanX, g_p2TanY, g_p2LookZoom > 0.01f && g_p2LookZoom < 1 ? g_p2LookZoom : 1.f};
    aim_axis(view.angles[0], view.angles[1], view.axis);
    const uintptr_t me = at<uintptr_t>(0x141140c30) + 0xb0d8;
    aim_frame(1, me - reinterpret_cast<uintptr_t>(va(0)), view, g_aimAssist && seen && !g_p2Remote, rx, g_p2Invert ? -ry : ry, mx, p.lt > 30, p.buttons & X_R3, mounted_gun(me - reinterpret_cast<uintptr_t>(va(0))),
              g_p2Sens < 5 ? 0.2f * g_p2Sens : 1.f + 0.25f * (g_p2Sens - 5), step, turn);
    lookPitch = turn[0], lookYaw = turn[1];
  }
  // in the missile the stick steers; in the drone before that it looks around
  if (g_p2Remote && at<uintptr_t>(0x141140c30) && (at<uint32_t>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x10) & 2)) lookYaw = lookPitch = 0;
  if (at<uintptr_t>(0x141140c30)) {
    const float speed = p2_stun(at<uintptr_t>(0x141140c30) + 0xb0d8, nullptr, nullptr);
    lookYaw *= speed;
    lookPitch *= speed;
  }
  const uintptr_t lookPs = at<uintptr_t>(0x141140c30) ? at<uintptr_t>(0x141140c30) + 0xb0d8 : 0;
  const bool drone = lookPs && (at<uint32_t>(lookPs + 0x14) & 4);
  if (drone) {
    lookYaw *= 0.35f;
    lookPitch *= 0.35f;
  }
#ifdef MW3SS_TEST
  if (g_turnLog > 0) {
    static float turns[60];
    turns[--g_turnLog] = lookYaw;
    if (!g_turnLog) {
      char s[500];
      int n = 0;
      for (int i = 59; i >= 20; i--) n += snprintf(s + n, sizeof s - n, "%.2f ", turns[i]);
      logf("turn per frame: %s", s);
    }
  }
#endif
  g_p2.yaw += lookYaw;
  g_p2.pitch += lookPitch;
  const int lookPm = lookPs ? at<int>(lookPs + 4) : 0;
  if (drone || lookPm == 1 || lookPm == 7) {  // drones and seats only let the player look a little around: middle +0x12c, limits +0x134
    float* mine[2] = {&g_p2.pitch, &g_p2.yaw};
    for (int i = 0; i < 2; i++) {
      const float limit = at<float>(lookPs + 0x134 + i * 4);
      if (!(limit > 0.f && limit < 180.f)) continue;
      const float off = norm180(*mine[i] + at<float>(lookPs + 0x60 + i * 4) - at<float>(lookPs + 0x12c + i * 4));
      // take back only what the stick just added: the game turns the view by itself here, too, and correcting that as well
      // made the two chase each other (the dive at the start of Survival tipped up and down)
      const float added = i ? lookYaw : lookPitch;
      if (off > limit && added > 0.f) *mine[i] -= added < off - limit ? added : off - limit;
      if (off < -limit && added < 0.f) *mine[i] -= added > off + limit ? added : off + limit;
    }
  }

  // Stance on B: tap = crouch/stand, hold 300 ms = prone (or stand from prone). A stands up when not standing.
  if (pressed & X_B) {
    g_p2.stanceHeld = true;
    g_p2.stancePrev = g_p2.stance;
    g_p2.stanceT0 = now;
    if (g_p2.stance != 1) g_p2.stance = 1;
  }
  if (g_p2.stanceHeld && now - g_p2.stanceT0 >= 300) {
    g_p2.stance = g_p2.stancePrev == 2 ? 0 : 2;
    g_p2.stanceHeld = false;
  }
  if (released & X_B) {
    if (g_p2.stanceHeld && g_p2.stancePrev == 1) g_p2.stance = 0;
    g_p2.stanceHeld = false;
  }
  static bool jump = false;  // standing up with A is not also a jump
  if (pressed & X_A) {
    jump = g_p2.stance == 0;
    g_p2.stance = 0;
  }
  if (!(b & X_A)) jump = false;
  if (jump) g_p2.latched |= 0x400;
  if (pressed & X_Y) g_p2.weapNext = true;
  if (pressed & X_UP) g_p2.slot = 0;
  if (pressed & X_DOWN) g_p2.slot = 1;
  if (pressed & X_LEFT) g_p2.slot = 2;
  if (pressed & X_RIGHT) g_p2.slot = 3;
  // Commands by number, in the order of the game's key list at 0x1404c1870 ("+attack" is 1).
  static const struct { WORD button; int command; } kKeys[] = {
      {X_R3, 3},   {X_RB, 5},    {X_LB, 7},     {X_X, 11},  {X_UP, 15}, {X_DOWN, 17}, {X_LEFT, 19},
      {X_RIGHT, 21}, {X_B, 23}, {X_A, 25}, {X_Y, 66}, {X_BACK, 80}};
  for (const auto& k : kKeys)
    if ((pressed & k.button) && !p2_script_key(k.command)) {  // some missions listen to the other command of that button
      if (k.command == 11) p2_script_key(51);  // +activate
      if (k.command == 23) p2_script_key(72);  // togglecrouch
    }
  if (pressed & X_R3) p2_script_key(27);  // +melee_zoom: the second zoom of some scopes; on the keyboard it is the melee key

  uint32_t bits = 0;
  static bool fireWas = false, aimWas = false;
  const bool fire = p2_trigger(p.rt), aim = p.lt > 30;
  if (fire) bits |= 0x1;
  if (aim) bits |= 0x800 | 0x80000;
  if (fire && !fireWas) p2_script_key(1);
  if (aim && !aimWas) p2_script_key(13);
  fireWas = fire;
  aimWas = aim;
  if (b & X_X) bits |= 0x20;
  if (b & X_LB) bits |= 0x8000;
  if (b & X_RB) bits |= 0x4000;
  if (b & X_L3) bits |= 0x2 | 0x2000;
  if (b & X_R3) bits |= 0x4;
  g_p2.latched |= bits;

  P2Input in{g_p2.latched, g_p2.pitch, g_p2.yaw, int8_t(my * 127.f), int8_t(mx * 127.f), {g_p2.gunOff[0], g_p2.gunOff[1]}};
  g_p2.latched = 0;
  if (g_p2.stance == 1) in.buttons |= 0x200;
  if (g_p2.stance == 2) in.buttons |= 0x100;
  // slow motion or a long server frame: join frames with equal buttons, so no press or release is lost
  if (g_inqN && (g_inqN == 40 || (g_inqN >= 12 && g_inq[g_inqN - 1].buttons == in.buttons))) g_inqN--;
  g_inq[g_inqN++] = in;
  g_inLast = in;
  static int sent = 0;
  g_sentAng[sent][0] = in.pitch;
  g_sentAng[sent][1] = in.yaw;
  sent = (sent + 1) % 48;
}

uintptr_t weapon_def(int w) { return at<uintptr_t>(0x1404e8e60 + uintptr_t(w & 0xff) * 8); }

// Y: next primary weapon in player 2's inventory (CG_CycleWeapon 0x140074570, simplified).
// The game remembers for every gun whether it was last used in its second mode (launcher).
int weapon_slot(uintptr_t ps, int w) {
  for (int k = 0; k < 15; k++)
    if ((w & 0xff) && at<int>(ps + 0x234 + k * 4) == w) return k;
  return -1;
}
bool weapon_alt(uintptr_t ps, int w) {
  const int k = weapon_slot(ps, w);
  return k >= 0 && at<uint8_t>(ps + 0x270 + k * 0xc + 2) != 0;
}
bool weapon_has_alt(int w) { return (w & 0xff) && reinterpret_cast<uint8_t(__fastcall*)(uint64_t)>(va(0x1400271d0))(uint32_t(w)); }

void p2_weapon(uintptr_t ps, UserCmd& c) {
  const DWORD now = GetTickCount();
  // A request stands until it is met: the server starts no switch while throwing, stabbing or firing, and putting heavy
  // weapons away takes over a second.
  const int inHand = at<int>(ps + 0x330);
  const bool inAlt = at<int>(ps + 0x334) & 0x8000;
  // Empty hands (reviving, a ladder) are not a choice: the gun from before comes back, not the first one in the list.
  static int level = -1;
  static bool armed = false;  // had something in hand since the start of the level
  if (const int id = at<int>(0x14252b5c4); id != level) level = id, armed = false;
  if (inHand & 0xff) armed = true;
  else if (armed && weapon_slot(ps, g_p2.sel) >= 0) g_p2.lastSwitch = now;
  if ((inHand & 0xff) && at<int>(weapon_def(inHand) + 0x60) == 0) g_p2.back = inHand;
  if (g_p2.altAuto && inHand == g_p2.sel) g_p2.alt = inAlt;  // guns with a hybrid sight start in their second mode
  const bool met = inHand == g_p2.sel && inAlt == g_p2.alt, gone = weapon_slot(ps, g_p2.sel) < 0;
  if ((met && now - g_p2.lastSwitch > 300) || (gone && now - g_p2.lastSwitch > 1000) || now - g_p2.lastSwitch > 6000) {
    g_p2.sel = at<int>(ps + 0x330);
    g_p2.alt = (at<int>(ps + 0x334) >> 15) & 1;
  }
  if (!(g_p2.sel & 0xff) && now - g_p2.lastSwitch > 1000) {  // spawned empty-handed: take the best primary
    // Weapon class (WeaponDef+0x58): 0 rifle, 1 sniper, 2 MG, 3 SMG, 4 shotgun, 5 pistol, 7 launcher.
    int best = 0, bestRank = 99;
    for (int k = 0; k < 15; k++) {
      const int w = at<int>(ps + 0x234 + k * 4);
      const uintptr_t d = w & 0xff ? weapon_def(w) : 0;
      if (!d || at<int>(d + 0x60) != 0) continue;
      const int cls = at<int>(d + 0x58);
      const int rank = cls <= 4 ? 0 : cls == 5 ? 1 : 2;
      if (rank < bestRank) { bestRank = rank; best = w; }
    }
    if (best) {
      g_p2.sel = best;
      g_p2.alt = false;
      g_p2.altAuto = true;
      g_p2.lastSwitch = now;
      g_p2.weapNext = false;
    } else {
      g_p2.weapNext = true;  // no class info: take the first weapon
    }
  }
  // D-pad: equipment slots (CG_ActionSlotDown 0x14006dee0): 1 = weapon or equipment, 2 = underbarrel, 3 = night vision.
  if (g_p2.slot >= 0) {
    const int slot = g_p2.slot, type = at<int>(ps + 0x4dc + slot * 4), state = at<int>(ps + 0x20c);
    g_p2.slot = -1;
    const int cur = at<int>(ps + 0x330);
    const uintptr_t curDef = cur & 0xff ? weapon_def(cur) : 0;
    const bool blocked = at<int>(ps + 4) >= 6 || (state >= 1 && state <= 5) || (state >= 13 && state <= 15) ||
                         (at<int>(ps + 0xc) & 0xc00) || (at<int>(ps + 0x334) & 0x880) || (at<int>(ps + 0xac) & 0x200000) ||
                         (type != 3 && ((at<int>(ps + 0xc) & 8) || (at<int>(ps + 0xac) & 0x1800)));
    const bool locked = curDef && at<int>(curDef + 0x60) == 4;
    if (blocked) {
    } else if (type == 1 && !locked) {
      const int w = at<int>(ps + 0x4ec + slot * 4);
      bool held = false;
      for (int k = 0; k < 15; k++) held |= (w & 0xff) && at<int>(ps + 0x234 + k * 4) == w;
      if (held && w != cur) {
        g_p2.sel = w;
        g_p2.alt = weapon_alt(ps, w);
        g_p2.altAuto = true;
        g_p2.lastSwitch = now;
      } else if (held) {  // pressed again: back to the gun
        bool have = false;
        for (int k = 0; k < 15; k++) have |= (g_p2.back & 0xff) && at<int>(ps + 0x234 + k * 4) == g_p2.back;
        if (have) {
          g_p2.sel = g_p2.back;
          g_p2.alt = weapon_alt(ps, g_p2.back);
          g_p2.altAuto = true;
          g_p2.lastSwitch = now;
        } else {
          g_p2.weapNext = true;
        }
      }
    } else if (type == 2 && !locked && (cur & 0xff)) {
      const bool isAlt = at<int>(ps + 0x334) & 0x8000;
      if (isAlt || weapon_has_alt(cur)) {
        g_p2.sel = cur;
        g_p2.alt = !isAlt;
        g_p2.altAuto = false;
        g_p2.lastSwitch = now;
      } else {  // another gun has the launcher: take that one
        for (int k = 0; k < 15; k++)
          if (const int w = at<int>(ps + 0x234 + k * 4); weapon_has_alt(w)) {
            g_p2.sel = w;
            g_p2.alt = true;
            g_p2.altAuto = false;
            g_p2.lastSwitch = now;
            break;
          }
      }
    } else if (type == 3) {
      c.buttons |= 0x40000;
    }
    logf("p2 d-pad slot %d: type %d weapon %x%s", slot + 1, type, at<int>(ps + 0x4ec + slot * 4), blocked ? " (blocked)" : "");
  }
  if (g_p2.weapNext) {
    g_p2.weapNext = false;
    const bool blocked = at<int>(ps + 4) >= 6 || (at<int>(ps + 0xc) & 0xc08) || (at<int>(ps + 0x334) & 0x880) ||
                         (at<int>(ps + 0x10) & 2) || (at<int>(ps + 0xac) & 0x201800);
    const uintptr_t curDef = g_p2.sel & 0xff ? weapon_def(g_p2.sel) : 0;
    const int type = curDef && at<int>(curDef + 0x60) == 4 ? 4 : 0;
    int i = 0;
    for (int k = 0; k < 15; k++)
      if (at<int>(ps + 0x234 + k * 4) == g_p2.sel) i = k;
    const int selType = curDef ? at<int>(curDef + 0x60) : 0;
    bool done = blocked;
    if (!done && g_p2.alt && curDef && !at<uint8_t>(curDef + 0x9a9)) {  // from the launcher back to the gun it is on
      g_p2.alt = false;
      g_p2.altAuto = false;
      g_p2.lastSwitch = now;
      done = true;
    } else if (!done && selType != 0 && selType != 4 && weapon_slot(ps, g_p2.back) >= 0) {  // from equipment back to the gun
      g_p2.sel = g_p2.back;
      g_p2.alt = weapon_alt(ps, g_p2.back);
      g_p2.altAuto = true;
      g_p2.lastSwitch = now;
      done = true;
    }
    for (int n = 0; !done && n < 15; n++) {
      i = (i + 1) % 15;
      const int w = at<int>(ps + 0x234 + i * 4);
      const uintptr_t d = w & 0xff ? weapon_def(w) : 0;
      if (d && at<int>(d + 0x60) == type && w != g_p2.sel) {
        g_p2.sel = w;
        g_p2.alt = weapon_alt(ps, w);
        g_p2.altAuto = true;
        g_p2.lastSwitch = now;
        break;
      }
    }
  }
  c.weapon = g_p2.sel;
  c.offhand = at<int>(ps + 0x324);
  if (g_p2.alt) c.buttons |= 0x400000;
}

// One usercmd for player 2 from the input of one rendered frame. pick: run the weapon choice (once per server frame).
void p2_build_cmd(UserCmd& c, const P2Input& in, bool pick) {
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  const float* delta = reinterpret_cast<const float*>(ps + 0x60);
  float view = norm180(in.pitch + delta[0]);
  if (view > 85.f) view = 85.f;
  if (view < -85.f) view = -85.f;
  c.buttons = in.buttons;
  static int weapon = 0, offhand = 0, alt = 0;
  if (pick) {
    UserCmd w{};
    p2_weapon(ps, w);
    weapon = w.weapon;
    offhand = w.offhand;
    alt = w.buttons;
  }
  // while the mission loads player 1 is not there yet and holds nothing: or player 2 draws the gun unseen, and the long
  // first look at it is over before the picture comes
  const bool started = at<int>(0x1406e2558) == 6;
  c.weapon = started ? weapon : 0;
  c.offhand = started ? offhand : 0;
  if (started) c.buttons |= alt;
  c.angles[0] = int((view - delta[0]) * (65536.f / 360.f)) & 0xffff;
  c.angles[1] = int(in.yaw * (65536.f / 360.f)) & 0xffff;
  c.gunPitch = view + in.gunOff[0];
  c.gunYaw = norm180(in.yaw + delta[1] + in.gunOff[1]);
  // Looking through the drone (+0x14 bit 4) or steering the flying missile (+0x10 bit 2), see 0x14007de20.
  if ((at<uint32_t>(ps + 0x14) & 4) || (at<uint32_t>(ps + 0x10) & 2)) {
    c.buttons = (c.buttons & ~0x1000) | 0x100000;
    auto s8 = [](float v) { return uint8_t(int8_t(v > 1 ? 127.f : v < -1 ? -127.f : v * 127.f)); };
    c.rest[0x3e - 0x2c] = s8((g_p2Invert ? 1.f : -1.f) * stick(g_p2.pad.ry, 0.2f));
    c.rest[0x3f - 0x2c] = s8(-stick(g_p2.pad.rx, 0.2f));
  }
  if (const AimState& aim = g_aim[1]; aim.chargeDist && (c.buttons & 4)) {  // the step of the knife, which the game works out for player 1 only (end of 0x14007d9f0)
    const int16_t yaw = int16_t(int(floorf(aim.chargeYaw * (65536.f / 360.f) + 0.5f)));
    memcpy(&c.rest[0x38 - 0x2c], &yaw, 2);
    c.rest[0x3a - 0x2c] = aim.chargeDist;
  }
  if (g_p2.connected) {
    c.forward = in.forward;
    c.right = in.right;
  }
}

// Once per server frame, before the commands: first angles, respawn, pitch limits.
void p2_begin_cmds() {
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  if (!g_p2.angInit) {  // continue from the last angles the server has: no snap
    g_p2.pitch = at<int>(ps + 0xad60) * (360.f / 65536.f);
    g_p2.yaw = at<int>(ps + 0xad64) * (360.f / 65536.f);
    g_p2.angInit = true;
    g_inqN = 0;  // queued before the angles were known
    g_inLast = P2Input{0, g_p2.pitch, g_p2.yaw, 0, 0};
  }
  if (at<int>(ps + 0xc) & 0x400) g_p2.stance = 0;  // respawn
  const float d = at<float>(ps + 0x60);
  // Carried by the mission (1, 7) the game holds the view itself, also beyond 85 degrees: a limit here made the two pull
  // against each other, and the dive at the start of Survival tipped up and down.
  const int pm = at<int>(ps + 4);
  const float view = norm180(g_p2.pitch + d);
  const bool carried = (pm == 1 || pm == 7) && !(at<uint32_t>(ps + 0xac) & 0x1800);  // not behind a mounted gun or turret
  if (!carried && (view > 85.f || view < -85.f)) g_p2.pitch = (view > 0.f ? 85.f : -85.f) - d;
  if (!g_p2.connected) g_inLast.buttons = 0;
}

bool g_roleP2 = false;  // player 2 takes the special role of a mission (gunner, defuser...)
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
  reinterpret_cast<DvarSetBoolByName_t>(va(0x1402c5300))("so_survival", survival);
  // missions with two roles: who gets the one the menu names
  reinterpret_cast<DvarSetStringByName_t>(va(0x1402c5e60))("coop_start", g_roleP2 ? "so_char_client" : "so_char_host");
  set_patch(g_noSend, true);
  set_patch(g_noStall, true);
  g_local = true;
  g_survivalMap = survival;
  g_xpBoost[0] = g_xpBoost[1] = -1;
  g_p2.angInit = false;
  g_p2.stance = 0;
  g_p2.latched = 0;
  logf("local co-op start: %s (survival %d)", map, survival);
  reinterpret_cast<CoopLaunch_t>(va(0x140265a50))(0);
  return true;
}

void local_stop() {
  reinterpret_cast<DvarSetBoolByName_t>(va(0x1402c5300))("so_survival", false);
  reinterpret_cast<DvarSetStringByName_t>(va(0x1402c5e60))("coop_start", "");
  g_local = false;
  set_patch(g_noSend, false);
  set_patch(g_noStall, false);
  reinterpret_cast<NetAdrSetType_t>(va(0x14023f330))(reinterpret_cast<NetAdr*>(va(0x14064a070)), 0);
  at<int>(0x14248ee58) = 1;
  reinterpret_cast<Void_t>(va(0x140265ee0))();  // stopPrivateListen
  logf("local co-op stopped");
}

#ifdef MW3SS_TEST
// Test builds only (sh build.sh test): "!rushwave N" defeats all enemies until Survival wave N, for both players in turn.
int g_rushWave = 0;
extern bool g_bot;
bool g_testGod = false;  // "!god 0|1": nobody takes damage
int g_hurt = 0;  // "!hurt PLAYER": goes down
void rush_waves() {  // from the server frame
  if (g_hurt) {
    using Hurt_t = uint64_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, const float*, const float*, int, unsigned, int, uint32_t, uint8_t, int, unsigned, unsigned);
    const uintptr_t e = va(0x140f57cf0) + uintptr_t(g_hurt - 1) * 0x2a0;
    reinterpret_cast<Hurt_t>(va(0x14012c280))(e, e, e, nullptr, nullptr, 2000, 0, 11, 0, 0, 0, 0, 0);
    logf("hurt %d: health %d", g_hurt, *reinterpret_cast<int*>(e + 0x16c));
    g_hurt = 0;
  }
  if (g_testGod)
    for (int i = 0; i < 2; i++) at<uint8_t>(0x140f57cf0 + uintptr_t(i) * 0x2a0 + 0x141) = 0;
  if (g_bot) at<uint8_t>(0x140f57cf0 + 0x141) = 0;  // player 1 only
  static int turn = 0, tick = 0;
  if (!g_rushWave || ++tick % 10) return;
  if (at<int>(0x14252d06c + 2721) >= g_rushWave) {
    logf("wave %d reached", g_rushWave);
    g_rushWave = 0;
    return;
  }
  using Damage_t = uint64_t(__fastcall*)(uintptr_t target, uintptr_t inflictor, uintptr_t attacker, const float* dir, const float* point,
                                         int damage, unsigned flags, int mod, uint32_t weapon, uint8_t alt, int hitLoc, unsigned, unsigned);
  for (int i = 2; i < 0x7fe; i++) {
    const uintptr_t e = 0x140f57cf0 + uintptr_t(i) * 0x2a0;
    if (at<uint8_t>(e) != 0xd || !at<uint8_t>(e + 0xb4) || at<int>(e + 0x16c) <= 0) continue;
    const uintptr_t team = at<uintptr_t>(e + 0x120);
    if (!team || *reinterpret_cast<int*>(team + 8) != 1) continue;  // 1: axis
    const uintptr_t player = 0x140f57cf0 + uintptr_t(turn++ & 1) * 0x2a0;
    reinterpret_cast<Damage_t>(va(0x14012c280))(va(e), va(player), va(player), nullptr, nullptr, 20000, 0, 1, 0, 0, 0, 0, 0);
  }
}
#endif

// Pulls local input each server frame; afterwards feed player 2 (client 1) one usercmd.
// Out of ammo: the next gun with some (0x140071cf0 and 0x140074570 do it for player 1).
void p2_out_of_ammo(uintptr_t ps) {
  const int cur = at<int>(ps + 0x330);
  const uintptr_t d = cur & 0xff ? weapon_def(cur) : 0;
  if (!d || at<int>(ps + 4) >= 6 || at<uint8_t>(d + 0x991)) return;
  auto ammo = [&](int w, uint8_t alt) { return reinterpret_cast<int(__fastcall*)(uintptr_t, uint32_t, uint8_t)>(va(0x140020390))(ps, uint32_t(w), alt); };
  const bool alt = at<uint32_t>(ps + 0x334) & 0x8000;
  if (ammo(cur, alt)) return;
  if (const int k = weapon_slot(ps, cur); k >= 0 && at<uint8_t>(ps + 0x270 + k * 0xc + 1)) {  // two guns: both empty?
    const int key = reinterpret_cast<int(__fastcall*)(uint32_t, uint8_t)>(va(0x14001f7e0))(uint32_t(cur), alt);
    for (int i = 0; i < 15; i++)
      if (at<int>(ps + 0x3cc + i * 0xc) == key && (at<int>(ps + 0x3cc + i * 0xc + 4) || at<int>(ps + 0x3cc + i * 0xc + 8))) return;
  }
  int to = 0;
  if (alt) {
    to = cur;
  } else {
    const int type = at<int>(d + 0x60), want = type == 4 ? 4 : 0;
    int at0 = 0;
    for (int k = 0; k < 15; k++) {
      const int w = at<int>(ps + 0x234 + k * 4);
      if (w == cur) at0 = k;
      if (type != 0 && type != 4 && (g_p2.back & 0xff) && w == g_p2.back) to = w;  // equipment used up: back to the gun
    }
    for (int n = 1; !to && n < 15; n++) {
      const int w = at<int>(ps + 0x234 + ((at0 + n) % 15) * 4);
      const uintptr_t wd = w & 0xff ? weapon_def(w) : 0;
      if (wd && w != cur && at<int>(wd + 0x60) == want && ammo(w, 0)) to = w;
    }
  }
  if (!to) return;
  g_p2.sel = to;
  g_p2.alt = false;
  g_p2.weapNext = false;
  g_p2.lastSwitch = GetTickCount();
  logf("p2 out of ammo: %x -> %x", cur, to);
}

// Events of the player's own movement and weapon code, which the game leaves out for everybody but the player: read
// from the two rings in player 2's state. Called after every command; g_inq entries from "next" on are still to come.
P2Hint g_p2Hint;
void p2_events(int next) {
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  static const struct { int seq, events, params; } rings[] = {{0xb0, 0xb4, 0xc4}, {0xdc, 0xe4, 0xf4}};
  static int seen[2] = {};
  for (int r = 0; r < 2; r++) {
    const int seq = at<int>(ps + rings[r].seq);
    if (seq < seen[r] || seq > seen[r] + 64) seen[r] = seq;  // new level
    if (seq > seen[r] + 4) seen[r] = seq - 4;
    for (; seen[r] < seq; seen[r]++) {
      const int e = at<int>(ps + rings[r].events + (seen[r] & 3) * 4), param = at<int>(ps + rings[r].params + (seen[r] & 3) * 4);
      if (e >= 0xc && e <= 0xe) {  // the game changed the stance: sprinting stands up, a low ceiling keeps crouched
        g_p2.stance = e - 0xc;
        const uint32_t bits = g_p2.stance == 1 ? 0x200 : g_p2.stance == 2 ? 0x100 : 0;
        for (int i = next; i < g_inqN; i++) g_inq[i].buttons = (g_inq[i].buttons & ~0x300u) | bits;
        g_inLast.buttons = (g_inLast.buttons & ~0x300u) | bits;
      }
      if (e >= 0xd && e <= 0xf && param >= 1 && param <= 3 && !(at<uint32_t>(ps + 0xc) & 4))
        g_p2Hint = {2 + param, at<int>(ps + 0x330), at<int>(0x14052a074)};  // no room to stand, to crouch, to lie down
      if (e == 0x12) p2_out_of_ammo(ps);
      if (e == 0x33) g_p2KnifeBlood = true;
      if (e == 0x41 || e == 0x42) p2_shield_blast(e, param);
      if (e == 0x63 || e == 0x64)
        g_p2Hint = {2, reinterpret_cast<int(__fastcall*)(uintptr_t, int)>(va(0x140025490))(ps, at<int>(ps + (e == 0x63 ? 0x328 : 0x32c))),
                    at<int>(0x14052a074)};
      if (e >= 0x65 && e <= 0x67) g_p2Hint = {e == 0x65 ? 6 : e == 0x66 ? 8 : 7, 0, at<int>(0x14052a074)};
    }
  }
}

// Steps and kerbs: how far the movement code lifted player 2 at once, for the camera to follow smoothly (p2_step).
void __fastcall hook_server_pmove(uintptr_t pm) {  // 0x14011facf
  reinterpret_cast<void(__fastcall*)(uintptr_t)>(va(0x140016620))(pm);
  if (g_local && at<uintptr_t>(0x141140c30) && at<uintptr_t>(pm) == at<uintptr_t>(0x141140c30) + 0xb0d8) g_stepUp += at<float>(pm + 0x134);
}

void hook_pull_input() {
  g_origPullInput();
  if (!g_local) return;
  const uintptr_t ent0 = 0x140f57cf0, ent1 = 0x140f57f90;
  if (at<int>(0x14252f4b8) < 4 || at<int>(0x142530ac8) != 4 || !at<uint8_t>(ent1 + 0xb4)) return;
  UserCmd c{};
  const int last = at<int>(0x1425332ec), now = at<int>(0x14252b62c) > last ? at<int>(0x14252b62c) : last + 1;
  g_p2Tick++;
  p2_begin_cmds();
  shop_send_replies();
#ifdef MW3SS_TEST
  rush_waves();
#endif
  if (!g_inqN) g_inq[g_inqN++] = g_inLast;  // no frame was drawn since the last one: the buttons are still held
  int n = g_inqN;
  if (n > now - last) n = now - last;  // at least 1 ms each; the newest ones win
  if (now - last > 200) n = 1;         // first command after a load
  if (at<uint8_t>(ent0 + 0xb4)) at<uint8_t>(ent0 + 0xb2) |= 2;
  at<uint8_t>(ent1 + 0xb2) &= ~2;
  for (int i = 0; i < n; i++) {
    c = UserCmd{};
    c.serverTime = last + int((long long)(now - last) * (i + 1) / n);
    p2_build_cmd(c, g_inq[g_inqN - n + i], i == 0);
    reinterpret_cast<ClientUsercmd_t>(va(0x140263750))(1, &c);
    p2_events(g_inqN - n + i + 1);
    if (g_logCmds) {
      const uintptr_t p = at<uintptr_t>(0x141140c30) + 0xb0d8;
      logf("cmd %d t %d btn %x state %d time %d cmdtime %d", i, c.serverTime, c.buttons, at<int>(p + 0x20c), at<int>(p + 0x200), at<int>(p));
    }
  }
  g_inqN = 0;
  at<uint8_t>(ent1 + 0xb2) |= 2;
  at<uint8_t>(ent0 + 0xb2) &= ~2;
  at<uint8_t>(ent1 + 0xb2) &= ~2;
  if (g_p2Tick % 20 == 1) {
    const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
    const float* o = reinterpret_cast<const float*>(ps + 0x1c);
    const float* v = reinterpret_cast<const float*>(ps + 0x10c);
    logf("p2 origin %.0f %.0f %.0f view %.0f %.0f weapon %x flags %x health %d | cmd btn %x fwd %d right %d",
         o[0], o[1], o[2], v[0], v[1], at<int>(ps + 0x330), at<int>(ps + 0xc), at<int>(ps + 0x160), c.buttons,
         c.forward, c.right);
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
    // Player 2 has no profile here: same rank as player 1, so the Survival shops unlock the same things. This is the
    // server's copy for client 1; it is never saved.
    const int rank[2] = {0x14252d06c + 8 - 0x140000000, 0x14252d06c + 16 - 0x140000000};  // experience, prestige
    for (const int r : rank)
      if (!at<int>(0x140000000 + r + 16000)) memcpy(reinterpret_cast<void*>(va(0x140000000 + r + 16000)), reinterpret_cast<void*>(va(0x140000000 + r)), 4);
  }
  g_svThread = GetCurrentThreadId();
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
  g_origPullInput = reinterpret_cast<Void_t>(detour(0x140120860, pullInput, sizeof pullInput, reinterpret_cast<void*>(hook_pull_input), &g_origPullInput));
  g_origSvFrame = reinterpret_cast<SvFrame_t>(detour(0x14026b970, svFrame, sizeof svFrame, reinterpret_cast<void*>(hook_sv_frame), &g_origSvFrame));
  g_origDrop = reinterpret_cast<DropClient_t>(detour(0x140263900, drop, sizeof drop, reinterpret_cast<void*>(hook_drop), &g_origDrop));
  return g_origPullInput && g_origSvFrame && g_origDrop;
}

// ---- Milestone 3: split screen, player 1 top half, player 2 bottom half (plan: reports/06-m3-second-view-plan.md) ----
using DrawActiveFrame_t = void (*)(int lc, int a2, int a3, int drawType);
using IntFn_t = void (*)(int);
using CgDraw2D_t = void (*)(int lc, float* org, float* axis);
using SetupFloatViewport_t = void (*)(void* out, float x, float y, float w, float h, int W, int H, int applyAspect);
using SetupRefdef_t = void (*)(void* rd, float scale);
using AnglesToAxis_t = void (*)(const float* angles, float* axis);
using FxAddView_t = void (*)(int lc, void* rd, float* tanFov, float scale, uint8_t flag);
using FloatFn_t = float (*)();
using AllocViewInfo_t = void (*)(int* idx);
using RenderScene_t = void (*)(int lc, void* rd, int idx, float scale, int drawType);
using IntIntFn_t = void (*)(int, int);
using PtrFn_t = void (*)(void*);

int g_splitMode = 0;  // 1: player 1 top half only, 2: + player 2 view in one frontend pass (B), 3: separate pass (A)
int g_pass = 0;  // 1 while player 1's view draws, 2 while player 2's
uint8_t g_savedExtraCam[0x80];  // the level's own extra-camera settings (0x14054ce60..), restored when split ends
int g_savedViewport[4];
bool g_viewportSaved = false;

int vid_w() { return at<int>(0x14064fe4c); }
int vid_h() { return at<int>(0x14064fe50); }
bool side_by_side() { return g_place == 2 || g_place == 3; }
bool classic() { return g_place >= 4; }  // the console's own two pictures, set off against each other, each map in the black corner beside its picture
struct Half { int x, y, w, h; };
extern const Half* g_half;
void classic_map(const Half& r, float* x, float* y, float* size) {  // the square of the map: beside the upper picture at its lower edge, beside the lower one at its upper edge
  const float H = float(vid_h()), side = H * 228 / 1080, gap = H / 540;
  *x = r.y ? float(r.x) - gap - side : float(r.w) + gap;
  *y = r.y ? float(r.y) : float(r.h) - side;
  *size = side;
}
Half half_of(int player) {
  const bool second = (player == 2) != (g_place & 1);  // the lower or the right one
  const int w = vid_w(), h = vid_h();
  if (side_by_side()) return {second ? w / 2 : 0, 0, second ? w - w / 2 : w / 2, h};
  if (classic()) {  // measured in a video of the console: each 80 % of the width, 18 of 1080 lines between them, the upper one at the left edge, the lower one at the right
    const int cw = w * 4 / 5 & ~1, ch = (h - h / 60) / 2 & ~1;
    return {second ? w - cw : 0, second ? h - ch : 0, cw, ch};
  }
  return {0, second ? h / 2 : 0, w, second ? h - h / 2 : h / 2};
}
// A half as high as the screen is narrow: with the usual height of the view one would see little to the left and right. A bit more of both.
void half_view(const Half& r, float* tx, float* ty) {  // from the view of the whole screen
  const float part = *tx * (side_by_side() ? 1.25f : 1.f) / float(vid_w());
  *tx = part * float(r.w), *ty = part * float(r.h);
}

// When the extra camera's picture is copied to the screen (0x14018bbc0, and 0x14018b960 with blur) the engine trims a few
// pixels off every edge and stretches the rest over the gap, so player 2 looked ~3% wider and ~7% taller than player 1.
// Skip the trim while the screen is split (jne -> nops: take the main camera's path).
BytePatch g_noTrim[2] = {{0x14018bd38, {0x90, 0x90}, 2, {}, false}, {0x14018bada, {0x90, 0x90}, 2, {}, false}};
void set_no_trim(bool on) {
  static const uint8_t expect[2][2] = {{0x75, 0x10}, {0x75, 0x0f}};
  for (int i = 0; i < 2; i++) {
    if (on && !g_noTrim[i].on && memcmp(reinterpret_cast<void*>(va(g_noTrim[i].addr)), expect[i], 2)) {
      logf("no-trim patch %d: unexpected bytes", i);
      continue;
    }
    set_patch(g_noTrim[i], on);
  }
}

void set_split(int mode) {
  const bool on = mode > 0;
  g_splitMode = mode;
  if (on == g_split) return;
  if (on) {
    memcpy(g_savedViewport, reinterpret_cast<void*>(va(0x14054de30)), sizeof g_savedViewport);
    g_viewportSaved = true;
  } else if (g_viewportSaved) {
    memcpy(reinterpret_cast<void*>(va(0x14054de30)), g_savedViewport, sizeof g_savedViewport);
  }
  if (on) {
    memcpy(g_savedExtraCam, reinterpret_cast<void*>(va(0x14054ce60)), sizeof g_savedExtraCam);
  } else {
    memcpy(reinterpret_cast<void*>(va(0x14054ce60)), g_savedExtraCam, sizeof g_savedExtraCam);
  }
  g_split = on;
  set_no_trim(on);
  logf("split screen mode %d", mode);
}

// Player 2's eye. The server updates player 2 only on its 20 Hz frames (every 50 ms of game time), so drawing that
// directly looks choppy. Every value taken from it is interpolated between the last two updates, on the game's clock:
// in slow motion (breaches) the updates are several times further apart in real time. The result is computed once per
// rendered frame, so the camera and the gun always agree. Player 2's own stick input is added every frame; only the
// server's part of the view (delta angles: scripted turns, recoil) is interpolated.
struct P2Sample {
  int time;  // of the last movement in it, on the game's clock
  int played;  // the player's own time; behind when the mission moves them
  bool guess;
  bool steered;  // the view is not where the stick put it: the mission turns it
  int step, stepTime;  // server frame: angles are turned by the mission at its steady 50 ms
  float pos[3], ang[3], delta[3], link[3], ads, vel[3], spread, breath;
  int bob;
};
P2Sample g_sm[6]{};  // newest first
int g_smN = 0;
extern int g_p2Tick;
float g_breathNow = 1.f;  // how much a scope sways: 1, less while holding the breath
float g_smWant = 0.f;    // the time the picture shows
float g_linkNow[3] = {};  // angles of what player 2 is fixed to (+0x184)
bool g_smHave = false;
int g_frame = 0;  // rendered frames
float g_adsNow = 0.f;
float g_gunOffAll[3] = {};  // gun angles minus view angles
float g_velNow[3] = {};
int g_bobNow = 0;  // walking bob cycle, 0..255
float g_spreadNow = 0.f;  // aim spread scale, 0..255
float g_p2TanY = 0.5f;    // tangent of half player 2's vertical view
extern float g_p2TanX;
extern bool g_p2Remote;

double seconds_between(LARGE_INTEGER a, LARGE_INTEGER b) {
  static LARGE_INTEGER f{};
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  return double(b.QuadPart - a.QuadPart) / double(f.QuadPart);
}

#ifdef MW3SS_TEST
int g_walkLog = 0;
#endif
bool g_camTest = false;  // "!camtest 1": draw player 2.s half from player 1.s exact eye and angles (checks the projection)

// Carried by something (a seat in a helicopter): that thing is drawn between the two last states of the world. Player 2's place
// has to be taken from the very same moment, or eye and helicopter slide against each other.
struct SeatState { int time = 0; float pos[3], ang[3], delta[3], link[3]; } g_seat[2];
bool g_seatNow = false;
bool p2_seat(uintptr_t ps, float eye[3], float ang[3], float delta[3], float link[3]) {
  const uintptr_t from = at<uintptr_t>(0x1405145a0), to = at<uintptr_t>(0x1405145a8);
  if (!from || !to) return false;
  const int t0 = *reinterpret_cast<int*>(from + 4), t1 = *reinterpret_cast<int*>(to + 4), cg = at<int>(0x14052a074);
  if (g_seat[1].time != t1) {
    g_seat[0] = g_seat[1];
    SeatState& s = g_seat[1];
    s.time = t1;
    memcpy(s.pos, reinterpret_cast<void*>(ps + 0x1c), 12);
    s.pos[2] += at<float>(ps + 0x11c);
    memcpy(s.ang, reinterpret_cast<void*>(ps + 0x10c), 12);
    memcpy(s.delta, reinterpret_cast<void*>(ps + 0x60), 12);
    memcpy(s.link, reinterpret_cast<void*>(ps + 0x184), 12);
  }
  const SeatState &a = g_seat[0], &b = g_seat[1];
  if (a.time != t0 || t1 <= t0 || t1 - t0 > 200 || at<int>(ps + 4) != 1) return false;
  float d = 0;
  for (int i = 0; i < 3; i++) d += (b.pos[i] - a.pos[i]) * (b.pos[i] - a.pos[i]);
  if (d > 2000.f * 2000.f) return false;
  float f = float(cg - t0) / float(t1 - t0);
  f = f < 0.f ? 0.f : f > 1.f ? 1.f : f;
  for (int i = 0; i < 3; i++) {
    eye[i] = a.pos[i] + (b.pos[i] - a.pos[i]) * f;
    ang[i] = a.ang[i] + norm180(b.ang[i] - a.ang[i]) * f;
    delta[i] = a.delta[i] + norm180(b.delta[i] - a.delta[i]) * f;
    link[i] = a.link[i] + norm180(b.link[i] - a.link[i]) * f;
  }
  return true;
}
void p2_smooth(uintptr_t ps, float eye[3], float angles[3]) {
  P2Sample s;
  memcpy(s.pos, reinterpret_cast<void*>(ps + 0x1c), 12);
  s.pos[2] += at<float>(ps + 0x11c);
  memcpy(s.ang, reinterpret_cast<void*>(ps + 0x10c), 12);
  memcpy(s.delta, reinterpret_cast<void*>(ps + 0x60), 12);
  memcpy(s.link, reinterpret_cast<void*>(ps + 0x184), 12);
  s.ads = at<float>(ps + 0x338);
  memcpy(s.vel, reinterpret_cast<void*>(ps + 0x28), 12);
  s.bob = at<uint8_t>(ps + 0x18);
  s.spread = at<float>(ps + 0x33c);
  s.breath = at<float>(ps + 0x1e0);
  s.time = s.played = at<int>(ps);
  s.guess = false;
  s.steered = false;
  if (at<int>(ps + 4) == 1) {
    // The angles in the player's last command: the mission has put others there when they are none of those the stick sent
    // lately. (Not a comparison with the newest: that is always ahead while the stick moves, and made turrets lag.)
    const float up = at<int>(ps + 0xad60) * (360.f / 65536.f), side = at<int>(ps + 0xad64) * (360.f / 65536.f);
    s.steered = true;
    for (int i = 0; i < 48 && s.steered; i++)
      s.steered = fabsf(norm180(g_sentAng[i][0] - up)) > 0.5f || fabsf(norm180(g_sentAng[i][1] - side)) > 0.5f;
  }
  s.step = g_p2Tick;
  s.stepTime = s.time / 50 * 50;
  if (g_smN > 0) {
    const int steady = g_sm[0].stepTime + (s.step - g_sm[0].step) * 50;
    if (steady - s.stepTime <= 50 && s.stepTime - steady <= 50) s.stepTime = steady;
  }
  const int cg = at<int>(0x14052a074);
  static float step = 0.f;  // stairs: the eye follows a step over 100 ms (player 1: 0x140056ac0, 0x14006af30)
  static int stepAt = 0;
  // The updates come 50 ms apart by their own time, but are seen up to a frame later. The picture is drawn as far in the
  // past as the latest of them needs, so there is always an update on either side.
  static float behind = 70.f, frameMs = 16.f;
#ifdef MW3SS_TEST
  if (g_smN > 0 && s.step != g_sm[0].step && at<int>(ps + 4) == 1)
    logf("steer cg %d t %d cmd %.1f %.1f delta %.1f %.1f ang %.1f %.1f steered %d", cg, s.played, at<int>(ps + 0xad60) * (360.f / 65536.f), at<int>(ps + 0xad64) * (360.f / 65536.f), s.delta[0], s.delta[1], s.ang[0], s.ang[1], int(s.steered));
#endif
  P2Sample& newest = g_sm[0];
  float d2 = 0, before = 0;
  for (int i = 0; i < 3; i++) d2 += (s.pos[i] - newest.pos[i]) * (s.pos[i] - newest.pos[i]);
  // A jump is a teleport (no smoothing) only when it is large and out of line with the step before it; the dive from the
  // sky at the start of a Survival map moves over 400 units per update.
  if (g_smN > 1)
    for (int i = 0; i < 3; i++) before += (newest.pos[i] - g_sm[1].pos[i]) * (newest.pos[i] - g_sm[1].pos[i]);
  const bool teleport = d2 > 2000.f * 2000.f && d2 > 9.f * before;
  // moved by the mission: the new place comes before the player's time goes on, so it gets the time of the next update
  const bool carried = g_smHave && g_smN > 0 && s.played == newest.played && d2 > 0.0001f;
  if (carried) s.time = newest.time + 50, s.guess = true;
  else if (g_smN > 0 && s.played == newest.played) s.time = newest.time, s.guess = newest.guess;
  if (!g_smHave || g_smN < 1 || s.played < newest.played || s.played > newest.played + 1000 || teleport) {
    s.time = s.played;
    s.guess = false;
    g_sm[0] = s;
    g_smN = 1;
    step = g_stepUp = 0.f;
  } else if (newest.guess && s.played > newest.played) {
    if (g_smN > 1 && s.time <= g_sm[1].time) s.time = newest.time;
    g_sm[0] = s;  // its time has come
  } else if (s.time > newest.time) {
    memmove(g_sm + 1, g_sm, sizeof g_sm - sizeof g_sm[0]);
    if (g_smN < 6) g_smN++;
    g_sm[0] = s;
    if (g_stepUp >= 1.f || g_stepUp <= -1.f) {
      const float left = cg - stepAt < 100 && cg >= stepAt ? step * (1.f - float(cg - stepAt) / 100.f) : 0.f;
      step = left + g_stepUp;
      step = step > 16.f ? 16.f : step < -16.f ? -16.f : step;
      stepAt = cg;
      for (int i = 1; i < g_smN; i++) g_sm[i].pos[2] += g_stepUp;
    }
    g_stepUp = 0.f;
  } else {
    g_sm[0] = s;  // moved without playing on: by the mission
  }
  g_smHave = true;
  const float late = float(cg - g_sm[0].time);
  if (late > behind && late < 150.f) behind += late - behind > 4.f ? 4.f : late - behind;  // changes are too small to see
  const int ft = at<int>(0x14052a070);
  if (ft > 0 && ft < 60) frameMs += (float(ft) - frameMs) * 0.02f;
  const float room = 51.f + frameMs * 1.5f;  // an update apart, a frame, and some for uneven ones
  if (behind < room) behind += 0.1f;
  else if (late <= behind) behind -= float(ft) * 0.001f;
  const float want = float(cg) - behind;
  const float wantTurn = g_smWant = want - 30.f;  // the steady times are up to a frame earlier than the movement's
  int newer = 0;
  while (newer + 1 < g_smN && float(g_sm[newer + 1].time) > want) newer++;
  const P2Sample &b = g_sm[newer], &a = g_sm[newer + 1 < g_smN ? newer + 1 : newer];
  float f = b.time > a.time ? (want - float(a.time)) / float(b.time - a.time) : 1.f;
  f = f < 0.f ? 0.f : f > 1.f ? 1.f : f;
  int turn = 0;
  while (turn + 1 < g_smN && float(g_sm[turn + 1].stepTime) > wantTurn) turn++;
  const P2Sample &tb = g_sm[turn], &ta = g_sm[turn + 1 < g_smN ? turn + 1 : turn];
  float tf = tb.stepTime > ta.stepTime ? (wantTurn - float(ta.stepTime)) / float(tb.stepTime - ta.stepTime) : 1.f;
  tf = tf < 0.f ? 0.f : tf > 1.f ? 1.f : tf;
  float delta[3];
  for (int i = 0; i < 3; i++) {
    eye[i] = a.pos[i] + (b.pos[i] - a.pos[i]) * f;
    angles[i] = ta.ang[i] + norm180(tb.ang[i] - ta.ang[i]) * tf;
    delta[i] = ta.delta[i] + norm180(tb.delta[i] - ta.delta[i]) * tf;
    g_linkNow[i] = ta.link[i] + norm180(tb.link[i] - ta.link[i]) * tf;
  }
  g_seatNow = p2_seat(ps, eye, angles, delta, g_linkNow);
#ifdef MW3SS_TEST
  if (g_walkLog > 0) {  // "!walklog": how far the eye moves per ms in each frame
    static float was[3] = {};
    static int wasCg = 0, n = 0;
    static char line[1600];
    if (g_walkLog == 80) n = 0;
    else if (cg > wasCg) n += snprintf(line + n, sizeof line - n, "%d:%.2f@%d ", cg - wasCg, sqrtf((eye[0] - was[0]) * (eye[0] - was[0]) + (eye[1] - was[1]) * (eye[1] - was[1])) / float(cg - wasCg) * 10.f, at<int>(ps) - cg);
    memcpy(was, eye, 12);
    wasCg = cg;
    if (!--g_walkLog) logf("walk per frame: %s", line);
  }
#endif
  const int pmType = at<int>(ps + 4);
  if (cg >= stepAt && cg - stepAt < 100 && (pmType == 0 || pmType == 2 || pmType == 3)) eye[2] -= (1.f - float(cg - stepAt) / 100.f) * step;
  g_adsNow = a.ads + (b.ads - a.ads) * f;
  for (int i = 0; i < 3; i++) g_velNow[i] = a.vel[i] + (b.vel[i] - a.vel[i]) * f;
  g_spreadNow = a.spread + (b.spread - a.spread) * f;
  g_breathNow = a.breath + (b.breath - a.breath) * f;
  g_bobNow = (a.bob + int(float((b.bob - a.bob) & 255) * f)) & 255;
  if (!g_p2.angInit || at<int>(ps + 4) >= 6 || (at<uint32_t>(ps + 0x14) & 4)) return;
  // alive: our own look angles (same math the server uses), unless the server is moving the view by itself
  const float dy = norm180(g_p2.yaw + g_sm[0].delta[1] - g_sm[0].ang[1]), dp = norm180(g_p2.pitch + g_sm[0].delta[0] - g_sm[0].ang[0]);
  if (dy <= -45.f || dy >= 45.f || dp <= -45.f || dp >= 45.f) return;
  if (pmType == 1)
    for (int i = 0; i < g_smN; i++)
      if (g_sm[i].steered) return;  // the game's angles, all the way through
  float pitch = norm180(g_p2.pitch + delta[0]);
  const float cap = pmType == 1 && !(at<uint32_t>(ps + 0xac) & 0x1800) ? 89.9f : 85.f;  // turrets stop at 85, too
  if (pitch > cap) pitch = cap;
  if (pitch < -cap) pitch = -cap;
  angles[0] = pitch;
  angles[1] = norm180(g_p2.yaw + delta[1]);
}

float p2_ads();
extern float g_motionIdle;
extern int g_idleTime;
extern bool g_sway;
extern int g_hitTime;
float g_rawAng[3] = {};   // view angles before the walking bob
float g_viewBob[3] = {};  // what the bob adds to them

float g_landDip = 0.f;  // depth of the dip after landing (negative), and when player 2 landed
int g_landTime = 0;
float p2_land_dip() {  // down over 150 ms, back up over 300 ms, as in 0x14006a640
  const int t = at<int>(0x14052a074) - g_landTime;
  if (!g_landTime || t <= 0 || t >= 450) return 0.f;
  return t < 150 ? g_landDip * t / 150.f : g_landDip * (450 - t) / 300.f;
}

// Player 2's playerState with this frame's smoothed values, for the game's own motion code.
uintptr_t p2_smooth_ps(uintptr_t ps) {
  alignas(16) static uint8_t copy[0x1000];
  memcpy(copy, reinterpret_cast<void*>(ps), sizeof copy);
  memcpy(copy + 0x28, g_velNow, 12);
  memcpy(copy + 0x10c, g_rawAng, 12);
  *reinterpret_cast<float*>(copy + 0x338) = p2_ads();
  copy[0x18] = uint8_t(g_bobNow);
  *reinterpret_cast<int*>(copy + 0x494) = g_idleTime;
  *reinterpret_cast<float*>(copy + 0x1e0) = g_breathNow;
  return reinterpret_cast<uintptr_t>(copy);
}

// Recoil: the game keeps {kick speed[3], kick angles[3]} for player 1 at 0x14053afd8, starts it per shot in 0x14002b330
// and moves it every frame in 0x14006a130. Player 2 has their own block, swapped in for the call.
float g_kick[6] = {};
extern float* const g_gunKickVel;
extern bool g_motionOn;

void p2_kick_shot(uintptr_t ps, int hand) {
  if (!g_sway || !g_motionOn) return;
  using Kick_t = void(__fastcall*)(uintptr_t ps, float* gunVel, float* viewKick, void* seed, int hand);
  reinterpret_cast<Kick_t>(va(0x14002b330))(p2_smooth_ps(ps), g_gunKickVel, g_kick,
                                           reinterpret_cast<void*(__fastcall*)()>(va(0x1402b8d90))(), hand);
}

void p2_kick_frame(uintptr_t smoothPs) {
  static uint8_t savedPs[0x600];
  float saved[6];
  uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
  float* block = reinterpret_cast<float*>(va(0x14053afd8));
  memcpy(savedPs, cgPs, sizeof savedPs);
  memcpy(saved, block, sizeof saved);
  memcpy(cgPs, reinterpret_cast<void*>(smoothPs), sizeof savedPs);
  memcpy(block, g_kick, sizeof saved);
  reinterpret_cast<void(__fastcall*)(uintptr_t)>(va(0x14006a130))(va(0x140514580));
  memcpy(g_kick, block, sizeof saved);
  memcpy(block, saved, sizeof saved);
  memcpy(cgPs, savedPs, sizeof savedPs);
}

// Shake from explosions and the like (0x140032980), as felt at player 2's eye. The game's list has four, for player 1: those
// without a radius are the boost of the missile player 1 steers. Player 2 feels their own instead.
struct Shake { int start; float strength, length, radius, rest[5]; };
static_assert(sizeof(Shake) == 0x24);
int g_p2BoostAt = 0;  // when player 2's missile sped up, on the game's clock
void p2_shake(const float eye[3], float out[3]) {
  Shake* const list = &at<Shake>(0x1404e9870);
  float& phase = at<float>(0x1404e9900);  // new at random in every picture without a shake: player 2 has their own
  static float own = 0.f;
  Shake was[4];
  const float phaseWas = phase;
  memcpy(was, list, sizeof was);
  phase = own;
  const int now = at<int>(0x14052a074);
  bool boost = g_p2BoostAt && now >= g_p2BoostAt && now < g_p2BoostAt + 1000;
  for (int i = 0; i < 4; i++) {
    if (list[i].radius == 0.f) list[i] = Shake{};
    if (boost && (list[i].start > now || float(now - list[i].start) >= list[i].length)) {
      list[i] = Shake{g_p2BoostAt, at<float>(0x1403e5250), 1000.f, 0.f, {}};
      boost = false;
    }
  }
  float* org = reinterpret_cast<float*>(va(0x140534e60));
  float* ang = reinterpret_cast<float*>(va(0x140539d60));
  float savedOrg[3], savedAng[3];
  memcpy(savedOrg, org, 12);
  memcpy(savedAng, ang, 12);
  memcpy(org, eye, 12);
  memset(ang, 0, 12);
  reinterpret_cast<void(__fastcall*)(int)>(va(0x140032980))(0);
  memcpy(out, ang, 12);
  own = phase;
  phase = phaseWas;
  memcpy(list, was, sizeof was);
  memcpy(org, savedOrg, 12);
  memcpy(ang, savedAng, 12);
}

// Player 2's red damage arcs. The game keeps 12 of them for player 1 at 0x14053ac84 (0x44 bytes each), filled by
// 0x140055060 together with the flinch values at 0x14053afb4; player 2's are swapped in for filling and drawing.
constexpr uintptr_t kArcs = 0x14053ac84;
constexpr size_t kArcsSize = 12 * 0x44, kHitSize = 0x24;
uint8_t g_arcs[kArcsSize] = {};
void p2_damage_arc(uintptr_t ps, const float ang[3]) {
  uint8_t savedArcs[kArcsSize], savedHit[kHitSize], savedPs[0x600];
  float savedAxis[9], view[9];
  uint8_t *arcs = reinterpret_cast<uint8_t*>(va(kArcs)), *hit = reinterpret_cast<uint8_t*>(va(0x14053afb4));
  uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
  float* axis = reinterpret_cast<float*>(va(0x140534e6c));
  memcpy(savedArcs, arcs, sizeof savedArcs);
  memcpy(savedHit, hit, sizeof savedHit);
  memcpy(savedAxis, axis, sizeof savedAxis);
  memcpy(savedPs, cgPs, sizeof savedPs);
  reinterpret_cast<void (*)(const float*, float*)>(va(0x1402bd1d0))(ang, view);
  memcpy(arcs, g_arcs, sizeof g_arcs);
  memcpy(axis, view, sizeof view);
  memcpy(cgPs, reinterpret_cast<void*>(ps), sizeof savedPs);
  reinterpret_cast<void(__fastcall*)(int, int, int, int, char)>(va(0x140055060))(
      0, at<int>(ps + 0x150), at<int>(ps + 0x154), at<int>(ps + 0x158), char(at<uint8_t>(ps + 0x15c) & 1));
  memcpy(g_arcs, arcs, sizeof g_arcs);
  memcpy(cgPs, savedPs, sizeof savedPs);
  memcpy(axis, savedAxis, sizeof savedAxis);
  memcpy(hit, savedHit, sizeof savedHit);
  memcpy(arcs, savedArcs, sizeof savedArcs);
}

// Arcs and the live grenade warning (icon, direction, "throw back" when in reach): called while player 2's state,
// area and camera are in place.
void draw_p2_warnings() {
  uint8_t savedArcs[kArcsSize];
  uint8_t* arcs = reinterpret_cast<uint8_t*>(va(kArcs));
  memcpy(savedArcs, arcs, sizeof savedArcs);
  memcpy(arcs, g_arcs, sizeof g_arcs);
  reinterpret_cast<IntFn_t>(va(0x14003cc20))(0);
  memcpy(arcs, savedArcs, sizeof savedArcs);

  static uint8_t savedList[0x20 * 0x18 + 4];  // up to 32 grenades near player 1, and their number
  uint8_t* list = reinterpret_cast<uint8_t*>(va(0x140547af0));
  memcpy(savedList, list, 0x20 * 0x18);
  const int count = at<int>(0x140547df0);
  at<int>(0x140547df0) = 0;
  for (uintptr_t cent = 0x14054ea00, i = 0; i < 0x7fe; i++, cent += 0x1a8)
    if ((at<uint8_t>(cent + 0x18c) & 1) && at<uint8_t>(cent + 0xdc) == 3)  // a grenade or missile that exists now
      reinterpret_cast<void(__fastcall*)(uintptr_t, uintptr_t)>(va(0x14003c8c0))(va(0x140514580), va(cent));
  if (at<int>(0x140547df0) > 0) reinterpret_cast<IntFn_t>(va(0x14003d020))(0);
  at<int>(0x140547df0) = count;
  memcpy(list, savedList, 0x20 * 0x18);
}

// Flinch when hit: the same view kick the game computes for player 1 in 0x140055060, from the damage event in player
// 2's state (+0x14c event, +0x150 yaw, +0x154 pitch, +0x158 amount).
int g_hitTime = 0;
float g_hitPitch = 0.f, g_hitRoll = 0.f;
void p2_flinch(uintptr_t ps, const float ang[3]) {
  static int lastEvent = 0;
  const int event = at<int>(ps + 0x14c), amount = at<int>(ps + 0x158);
  if (event == lastEvent) return;
  lastEvent = event;
  if (!amount) return;
  p2_damage_arc(ps, ang);
  auto dvar = [](uintptr_t a) { return at<float>(at<uintptr_t>(a) + 0x10); };
  float kick = float(amount) * dvar(0x1404e7fc8);
  const float lo = dvar(0x1404e7fd8), hi = dvar(0x1404e7fd0);
  kick = (kick < lo ? lo : kick > hi ? hi : kick) * at<float>(ps + 0x524);
  const int yaw = at<int>(ps + 0x150), pitch = at<int>(ps + 0x154);
  if (yaw == 255 && pitch == 255) {  // no direction
    g_hitPitch = -kick;
    g_hitRoll = 0.f;
  } else {
    auto axis = reinterpret_cast<void (*)(const float*, float*)>(va(0x1402bd1d0));
    auto random = reinterpret_cast<float (*)()>(va(0x1402bcac0));
    const float from[3] = {pitch / 255.f * 360.f, yaw / 255.f * 360.f, 0.f};
    float dir[9], view[9];
    axis(from, dir);
    axis(ang, view);
    const float left = dir[0] * view[3] + dir[1] * view[4] + dir[2] * view[5];
    const float front = (dir[0] * view[0] + dir[1] * view[1] + dir[2] * view[2]) * kick;
    g_hitRoll = -kick * left + random() * front;
    g_hitPitch = front + random() * left * kick;
  }
  g_hitTime = at<int>(0x14052a074);
#ifdef MW3SS_TEST
  logf("p2 hit at %d", g_hitTime);
#endif
}

// Walking bob of the camera, and the sway of overlay scopes: what CG_OffsetFirstPersonView 0x14006a640 does for
// player 1, with the game's own functions.
// Stunned (flashbang, close explosion): the view sways and turning is slower, as for player 1 (0x14005fb70). Returns the
// look speed, 1 = normal. The effect's settings: +0x14 fade time, +0x18 speed, +0x1c size, +0x250 slows turning,
// +0x254 fade time, +0x258 look speed.
float p2_stun(uintptr_t ps, float sway[2], int* fade) {
  if (sway) sway[0] = sway[1] = 0.f;
  const int start = at<int>(ps + 0x51c), length = at<int>(ps + 0x520);
  const int gone = at<int>(0x14052a074) - start, left = length - gone;
  if (!start || length < 1 || gone < 0 || left < 1) return 1.f;
  const uintptr_t def = reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518));
  if (!def) return 1.f;
  if (fade && at<int>(def + 0x14) > 0) *fade = at<int>(def + 0x14);
  if (sway) {
    const float f = left < at<int>(def + 0x14) ? float(left) / float(at<int>(def + 0x14)) : 1.f;
    const float size = (3.f - 2.f * f) * f * f * at<float>(def + 0x1c), t = float(gone) * at<float>(def + 0x18);
    const float whole = floorf(t), k = t - whole;
    const float* p = reinterpret_cast<const float*>(va(0x1403f10d0)) + ((length * 0x3d + int(whole)) & 0x7f) * 2;
    for (int i = 0; i < 2; i++) {  // a smooth curve through four points of the game's table
      const float a = p[i], b = p[2 + i], c = p[4 + i], d = p[6 + i], e = d - c + b - a;
      sway[i] = (((a - b - e + e * k) * k + c - a) * k + b) * size;
    }
  }
  if (!at<uint8_t>(def + 0x250)) return 1.f;
  const int slow = at<int>(def + 0x254);
  const float f = left < slow ? float(left) / float(slow) : 1.f;
  return 1.f + (at<float>(def + 0x258) - 1.f) * f;
}

float g_stunTurn[2] = {};  // how far the stun drift turned the view: the gun does not follow it
bool g_noBob = false;      // behind a mounted gun, in a vehicle, dead: the view does not bob, but p2_jolt shakes it
void p2_view_bob(uintptr_t ps, float eye[3], float ang[3]) {
  g_stunTurn[0] = g_stunTurn[1] = 0.f;
  memcpy(g_rawAng, ang, sizeof g_rawAng);
  memset(g_viewBob, 0, sizeof g_viewBob);
  const int pm = at<int>(ps + 4);
  g_noBob = g_sway;
  if (!g_sway || pm == 2 || pm == 3 || pm >= 6 || (at<uint32_t>(ps + 0xac) & 0x201800)) return;
  const uint32_t w = at<uint32_t>(ps + ((at<uint8_t>(ps + 0x334) & 2) ? 0x324 : 0x330));
  if ((w & 0xff) && !at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8)) return;
  g_noBob = false;
  const uintptr_t cps = p2_smooth_ps(ps);
  struct alignas(16) ViewMotion {
    uintptr_t ps;
    int damageTime, time;
    float damagePitch, damageRoll, speed, dt, idle;
  } v{};
  v.ps = cps;
  v.time = at<int>(0x14052a074);
  v.damageTime = g_hitTime;
  v.damagePitch = g_hitPitch;
  v.damageRoll = g_hitRoll;
  v.speed = reinterpret_cast<float(__fastcall*)(uintptr_t, int)>(va(0x1400106d0))(cps, v.time);
  v.dt = at<int>(0x14052a070) * 0.001f;
  v.idle = g_motionIdle;
  if (w & 0xff) reinterpret_cast<void(__fastcall*)(ViewMotion*, float*)>(va(0x14002c1b0))(&v, g_viewBob);
  p2_kick_frame(cps);
  float shake[3];
  p2_shake(eye, shake);
  float stun[2];
  p2_stun(ps, stun, nullptr);
#ifdef MW3SS_TEST
  if (stun[0] != 0.f) {
    static DWORD said = 0;
    if (GetTickCount() - said > 300) said = GetTickCount(), logf("stun sway p2 %.3f %.3f, p1 %.3f %.3f", stun[0], stun[1], at<float>(0x1405469b4), at<float>(0x1405469b8));
  }
#endif
  // 0x14005f9f0: the view then points along (1, first, second) = forward, left, up
  g_stunTurn[0] = -atanf(stun[1]) * 57.29578f;
  g_stunTurn[1] = atanf(stun[0]) * 57.29578f;
  shake[0] += g_stunTurn[0];
  shake[1] += g_stunTurn[1];
  for (int i = 0; i < 3; i++) {
    g_viewBob[i] += g_kick[3 + i];
    ang[i] += g_viewBob[i] + shake[i];  // shots follow the recoil but not the shake
  }
  const float phase = float(g_bobNow) / at<float>(0x1403e4160) * at<float>(0x1403e8e38) * 2.f + at<float>(0x1403e8e44);
  using Bob_t = float(__fastcall*)(uintptr_t ps, float phase, float speed);
  eye[2] += reinterpret_cast<Bob_t>(va(0x14002c850))(cps, phase, v.speed) + p2_land_dip();
  const float side = reinterpret_cast<Bob_t>(va(0x14002c760))(cps, phase, v.speed);
  float ax[9];
  reinterpret_cast<void (*)(const float*, float*)>(va(0x1402bd1d0))(ang, ax);
  for (int i = 0; i < 3; i++) eye[i] -= ax[3 + i] * side;  // to the right
}
// What shakes player 1's view without the bob, too (0x14006b0c0..., 0x14006b5e6): a mounted gun while it fires, explosions
// and the like, a stun.
void p2_jolt(uintptr_t ps, const float eye[3], float ang[3]) {
  const uint32_t ent = at<uint32_t>(ps + 0x180);
  if ((at<uint32_t>(ps + 0xac) & 0x1800) && at<int>(ps + 0x17c) == 2 && ent < 0x7fe && !at<int>(at<uintptr_t>(0x14062ce98) + 0x10)) {
    const uint8_t gun = at<uint8_t>(0x14054ea00 + uintptr_t(ent) * 0x1a8 + 0x158);
    const uintptr_t def = gun ? at<uintptr_t>(0x1404e8e60 + uintptr_t(gun) * 8) : 0;
    auto random = reinterpret_cast<float (*)()>(va(0x1402bca90));  // -1 to 1
    if (def) {
      ang[0] += random() * at<float>(def + 0x83c);
      ang[1] += random() * at<float>(def + 0x838);
    }
  }
  float shake[3], stun[2];
  p2_shake(eye, shake);
  p2_stun(ps, stun, nullptr);
  ang[0] += shake[0] - atanf(stun[1]) * 57.29578f;
  ang[1] += shake[1] + atanf(stun[0]) * 57.29578f;
  ang[2] += shake[2];
}

// Player 2 looking through something else: the drone and the missile of the Survival air support, mounted cameras. Two
// ways, as in CG_CalcViewValues (0x14006b300...): playerState +0x14 bit 4: the eye is a tag of entity +0x19c and the
// angles are the player's; +0x10 bit 2: eye and angles are the tag named by config string 0x125f + (+0x48) of entity
// +0x44.
bool g_p2Remote = false;
struct {  // the camera's place on what it is fixed to
  int ent = -1;
  bool turns = false;
  float at[3], axis[9];
} g_mount;
bool p2_remote_view(uintptr_t ps, float eye[3], float ang[3]) {
  g_mount.ent = -1;
  using TagOrigin_t = int(__fastcall*)(uintptr_t pose, uintptr_t obj, uint32_t tag, float* origin);
  using TagMatrix_t = int(__fastcall*)(uintptr_t pose, uintptr_t obj, uint32_t tag, float* axis, float* origin);
  const bool eyeOnly = at<uint32_t>(ps + 0x14) & 4, linked = at<uint32_t>(ps + 0x10) & 2;
  if (!eyeOnly && !linked) return false;
  const int ent = at<int>(ps + (eyeOnly ? 0x19c : 0x44));
  if (ent < 0 || ent >= 0x7fe) return false;
  const uintptr_t cent = 0x14054ea00 + uintptr_t(ent) * 0x1a8;
  if (!(at<uint8_t>(cent + 0x18c) & 1)) return false;
  const uintptr_t obj = reinterpret_cast<uintptr_t(__fastcall*)(int, int)>(va(0x140246870))(at<uint16_t>(cent + 0x160), 0);
  if (!obj) return false;
  auto origin = reinterpret_cast<TagOrigin_t>(va(0x1400403f0));
  auto matrix = reinterpret_cast<TagMatrix_t>(va(0x140040200));
  float axis[9], org[3];
  if (eyeOnly) {
    if (!origin(va(cent), obj, at<uint16_t>(0x1413b8360), org) && !matrix(va(cent), obj, at<uint16_t>(0x1413b835c), axis, org))
      return false;
    if (!(at<uint32_t>(ps + 0xac) & 0x200000) && (!(at<uint32_t>(ps + 0xac) & 0x1800) || (at<uint32_t>(ps + 0x14) & 0x10)))
      reinterpret_cast<void(__fastcall*)(uintptr_t, float*)>(va(0x14000b890))(reinterpret_cast<uintptr_t>(g_linkNow), ang);
  } else {
    const char* name = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(at<int>(ps + 0x48) + 0x125f);
    const uint32_t tag = name ? reinterpret_cast<uint32_t(__fastcall*)(const char*)>(va(0x140255cc0))(name) : 0;
    if (!(tag && matrix(va(cent), obj, tag, axis, org)) && !matrix(va(cent), obj, at<uint16_t>(0x1413b835c), axis, org)) return false;
    reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(axis, ang);
  }
  memcpy(eye, org, 12);
  float body[9], view[9];
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(reinterpret_cast<const float*>(va(cent + 0x24)), body);
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(ang, view);
  for (int r = 0; r < 3; r++) {
    g_mount.at[r] = 0;
    for (int i = 0; i < 3; i++) g_mount.at[r] += (org[i] - at<float>(cent + 0x18 + i * 4)) * body[r * 3 + i];
    for (int c = 0; c < 3; c++) g_mount.axis[r * 3 + c] = view[r * 3] * body[c * 3] + view[r * 3 + 1] * body[c * 3 + 1] + view[r * 3 + 2] * body[c * 3 + 2];
  }
  g_mount.ent = ent;
  g_mount.turns = !eyeOnly;  // the drone's angles are the player's own
  return true;
}

extern bool g_camMove;
// A new map or a restart: the game's clock starts again, and moments remembered from before lie in the future. A hit
// taken before a restart made the camera spin until the clock got there.
void p2_camera_level() {
  static int level = -1, last = 0;
  const int id = at<int>(0x14252b5c4), now = at<int>(0x14052a074);
  if (id == level && now >= last) {
    last = now;
    return;
  }
  level = id;
  last = now;
  g_hitTime = g_landTime = g_idleTime = g_p2BoostAt = 0;
  g_hitPitch = g_hitRoll = g_landDip = 0.f;
  memset(g_kick, 0, sizeof g_kick);
  memset(g_arcs, 0, sizeof g_arcs);
  g_motionOn = false;
  g_motionIdle = 1.f;
  g_stepUp = 0.f;
  g_smHave = false;
  g_camMove = false;
}
// Angles that the server part sets 20 times a second, brought evenly to every picture as the game does it for player 1.
struct EvenAngles {
  float from[3] = {}, to[3] = {}, now[3] = {};
  int since = 0;
  const float* step(const float* want) {
    const int t = at<int>(0x14052a074);
    const bool jump = t < since || t - since > 300 || fabsf(norm180(want[0] - to[0])) + fabsf(norm180(want[1] - to[1])) + fabsf(norm180(want[2] - to[2])) > 40.f;
    if (jump) {
      memcpy(from, want, 12);
      memcpy(to, want, 12);
      since = t;
    } else if (memcmp(to, want, 12)) {
      memcpy(from, now, 12);
      memcpy(to, want, 12);
      since = t;
    }
    const float part = t - since >= 50 ? 1.f : float(t - since) / 50.f;
    for (int i = 0; i < 3; i++) now[i] = from[i] + norm180(to[i] - from[i]) * part;
    return now;
  }
} g_seatTilt, g_groundTilt;
// The mission rocks the ground under a player (+0x1a8): the submarine of Hit and Run. For player 1: 0x14006a640.
void p2_ground_tilt(uintptr_t ps, float ang[3]) {
  const float* tilt = g_groundTilt.step(reinterpret_cast<const float*>(va(ps + 0x1a8)));
  if (tilt[0] == 0.f && tilt[1] == 0.f && tilt[2] == 0.f) return;
  float ground[9], view[9], both[9];
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(tilt, ground);
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(ang, view);
  reinterpret_cast<void(__fastcall*)(const float*, const float*, float*)>(va(0x1402ba560))(view, ground, both);
  reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(both, ang);
}
float g_lastRemote[6] = {};  // eye and angles, for the moments the next thing to look through is not there yet
bool p2_eye(float eye[3], float angles[3]) {
  if (g_camTest) {
    const float* org = reinterpret_cast<const float*>(va(0x140534e48 + 0x18));
    const float* a = reinterpret_cast<const float*>(va(0x140539d60));
    for (int i = 0; i < 3; i++) { eye[i] = org[i]; angles[i] = a[i]; }
    return true;
  }
  if (g_local && at<int>(0x142530ac8) == 4) {
    if (!at<uintptr_t>(0x141140c30)) return false;
    static int frame = -1;
    static float e[3], a[3];
    if (frame != g_frame) {
      frame = g_frame;
      p2_camera_level();
      p2_smooth(at<uintptr_t>(0x141140c30) + 0xb0d8, e, a);
#ifdef MW3SS_TEST
      const float rawPitch = a[0];
      const int dbgCg = at<int>(0x14052a074), dbgN = g_smN;
#endif
      [[maybe_unused]] const float rawZ = e[2];
      [[maybe_unused]] float bobPitch = 0, turnPitch = 0;
      const bool was = g_p2Remote;
      const uintptr_t rps = at<uintptr_t>(0x141140c30) + 0xb0d8;
      g_p2Remote = p2_remote_view(rps, e, a);
      static DWORD seen = 0;
      if (g_p2Remote) {
        memcpy(g_lastRemote, e, 12);
        memcpy(g_lastRemote + 3, a, 12);
        seen = GetTickCount();
      } else if (was && ((at<uint32_t>(rps + 0x10) & 2) || (at<uint32_t>(rps + 0x14) & 4)) && GetTickCount() - seen < 500) {
        memcpy(e, g_lastRemote, 12);  // a missile just launched: stay with the last picture instead of player 2's feet
        memcpy(a, g_lastRemote + 3, 12);
        g_p2Remote = true;
      }
      if (g_p2Remote != was) logf("p2 remote view %s", g_p2Remote ? "on" : "off");
      p2_flinch(rps, a);  // always: a hit taken behind a mounted gun shows at once, not on leaving it
      if (!g_p2Remote) p2_view_bob(at<uintptr_t>(0x141140c30) + 0xb0d8, e, a);
      else memcpy(g_rawAng, a, 12);
      const uintptr_t tps = at<uintptr_t>(0x141140c30) + 0xb0d8;
      const int pmType = at<int>(tps + 4);
      bobPitch = a[0];
      if (!g_p2Remote && ((at<uint32_t>(tps + 0x10) & 0x20000) || (at<uint32_t>(tps + 0xac) & 0x200000))) {  // turning with a vehicle
        static uint8_t savedPs[0x600];
        uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
        memcpy(savedPs, cgPs, sizeof savedPs);
        memcpy(cgPs, reinterpret_cast<void*>(tps), sizeof savedPs);
        reinterpret_cast<void(__fastcall*)(int, float*)>(va(0x140068b90))(0, a);
        memcpy(cgPs, savedPs, sizeof savedPs);
      }
      turnPitch = a[0];
      if (!g_p2Remote && (pmType == 1 || pmType == 7) && !(at<uint32_t>(tps + 0xac) & 0x200000) &&
          (!(at<uint32_t>(tps + 0xac) & 0x1800) || (at<uint32_t>(tps + 0x14) & 0x10)))  // sitting on something that tilts
        reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x14000b890))(g_seatNow ? g_linkNow : g_seatTilt.step(reinterpret_cast<const float*>(va(tps + 0x184))), a);
      if (!g_p2Remote && pmType != 2 && pmType != 3 && pmType != 6 && pmType != 7) p2_ground_tilt(tps, a);
#ifdef MW3SS_TEST
      if (dbgCg < 2600 && dbgCg > 0)
        logf("dive cg %d t %d n %d z %.0f sv %.0f | pitch sm %.1f bob %.1f turn %.1f end %.1f roll %.1f | mine %.1f %.1f delta %.1f %.1f ang %.1f %.1f | f10 %x link %.1f %.1f %.1f ent %x", dbgCg, at<int>(tps), dbgN, rawZ,
             at<float>(tps + 0x24), rawPitch, bobPitch, turnPitch, a[0], a[2], g_p2.pitch, g_p2.yaw, at<float>(tps + 0x60), at<float>(tps + 0x64), at<float>(tps + 0x10c), at<float>(tps + 0x110), at<int>(tps + 0x10),
             at<float>(tps + 0x184), at<float>(tps + 0x188), at<float>(tps + 0x18c), at<int>(tps + 0x44));
#endif
      // behind a mounted gun the eye is where the gun wants the player (0x14006b0c0...)
      if (!g_p2Remote && (at<uint32_t>(tps + 0xac) & 0x1800) && at<uint32_t>(tps + 0x180) < 0x7fe) {
        const uintptr_t cent = 0x14054ea00 + uintptr_t(at<uint32_t>(tps + 0x180)) * 0x1a8;
        const uintptr_t obj = reinterpret_cast<uintptr_t(__fastcall*)(int, int)>(va(0x140246870))(at<uint16_t>(cent + 0x160), 0);
        float at0[3];
        using TagOrigin_t = int(__fastcall*)(uintptr_t pose, uintptr_t obj, uint32_t tag, float* origin);
        if (obj && reinterpret_cast<TagOrigin_t>(va(0x1400403f0))(va(cent), obj, at<uint16_t>(0x1413b8360), at0)) {
          memcpy(e, at0, 12);
          // The gun as other players see it follows a tenth of a second later, and the eye swung on after the view had
          // stopped. The eye keeps its place on the gun; the gun is turned to where player 2 looks now.
          using TagMatrix_t = int(__fastcall*)(uintptr_t pose, uintptr_t obj, uint32_t tag, float* axis, float* origin);
          float gun[9], pivot[3], look[9];
          if (reinterpret_cast<TagMatrix_t>(va(0x140040200))(va(cent), obj, at<uint16_t>(0x1413b833a), gun, pivot)) {  // tag_aim
            // Some only tilt with the view and do not turn, the cameras of Firewall for one: known by the gun not coming
            // round although the view has been still for a while.
            float now[3] = {a[0], a[1], 0.f}, at1[3];
            reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(gun, at1);
            static uint32_t which = 0x7ff;
            static bool turns = true;
            static float lastYaw = 0.f;
            static int stillFrom = 0;
            const int cg0 = at<int>(0x14052a074);
            if (which != at<uint32_t>(tps + 0x180)) which = at<uint32_t>(tps + 0x180), turns = p2_camera_turret() < 0, stillFrom = cg0;
            if (fabsf(norm180(a[1] - lastYaw)) > 0.05f || cg0 < stillFrom) stillFrom = cg0;
            lastYaw = a[1];
            if (cg0 - stillFrom > 400 && fabsf(norm180(a[1] - at1[1])) > 2.f) turns = false;
            if (!turns) now[1] = at1[1];
            reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(now, look);
            const float same = gun[0] * look[0] + gun[1] * look[1] + gun[2] * look[2];
            float on[3];
            for (int k = 0; k < 3; k++) on[k] = (at0[0] - pivot[0]) * gun[k * 3] + (at0[1] - pivot[1]) * gun[k * 3 + 1] + (at0[2] - pivot[2]) * gun[k * 3 + 2];
            if (same > 0.5f)
              for (int i = 0; i < 3; i++) e[i] = pivot[i] + look[i] * on[0] + look[3 + i] * on[1] + look[6 + i] * on[2];
#ifdef MW3SS_TEST
            static int said = 0;
            if (const int cg = at<int>(0x14052a074); cg - said > 700 || cg < said) {
              said = cg;
              float ga[3];
              reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(gun, ga);
              logf("turret eye: gun %.2f %.2f %.2f, look %.2f %.2f %.2f, on the gun %.2f %.2f %.2f, moved by %.2f %.2f %.2f", ga[0], ga[1], ga[2], a[0], a[1], a[2], on[0], on[1], on[2], e[0] - at0[0], e[1] - at0[1], e[2] - at0[2]);
            }
#endif
          }
        }
      }
      if (!g_p2Remote && g_noBob) p2_jolt(tps, e, a);
    }
    memcpy(eye, e, sizeof e);
    memcpy(angles, a, sizeof a);
    return true;
  }
  g_smHave = false;
  const float* org = reinterpret_cast<const float*>(va(0x140534e48 + 0x18));
  const float* left = reinterpret_cast<const float*>(va(0x140534e48 + 0x24 + 12));
  for (int i = 0; i < 3; i++) eye[i] = org[i] - left[i] * 64.f;
  const float* a = reinterpret_cast<const float*>(va(0x140539d60));  // player 1's refdef view angles
  angles[0] = a[0]; angles[1] = a[1]; angles[2] = a[2];
  return true;
}

// Player 2's view is drawn by the game's own picture-in-picture camera ("extra camera", CG_DrawExtraCam 0x1400541f0),
// moved to the bottom half: the renderer draws one 3D view per frontend pass, and the extra camera is the stock way to
// add a second one (reports/08-m3-second-view-crash.md). SCR_DrawScreenField runs it after player 1's view when
// 0x14054ce60 is set.

// ---- Two pairs of ears ----
// The engine has one listener (0x1425be4b8: origin, then axis at +0xc), always player 1. While a sound is being
// placed, the listener is switched to player 2's ears if player 2 is closer to it, then put back. The engine's own
// "which listener for this position" step (0x140009eb0, always 0 in this build) is the hook point for playing sounds.
struct Ear {
  float pos[3], axis[9];
};
Ear g_ear2{};
bool g_ear2Valid = false;  // set every frame with player 2's camera
int g_earDepth = 0;
Ear g_ear1{};              // player 1's listener while a swap is possible

int g_sndTest = 0;  // "!sndtest N", bits switch parts off: 1 ears, 2 own fire sounds, 4 hand sounds, 8 player 2's flash
struct EarScope {
  Ear saved;
  bool active;
  EarScope() : active(!(g_sndTest & 1) && g_local && g_split && g_ear2Valid && GetCurrentThreadId() == g_mainThread) {
    if (!active) return;
    memcpy(&saved, reinterpret_cast<void*>(va(0x1425be4b8)), sizeof saved);
    if (g_earDepth++ == 0) g_ear1 = saved;
  }
  ~EarScope() {
    if (!active) return;
    memcpy(reinterpret_cast<void*>(va(0x1425be4b8)), &saved, sizeof saved);
    g_earDepth--;
  }
};
void ear_select(const float* p) {
  if (!g_earDepth || !p || GetCurrentThreadId() != g_mainThread) return;
  if (reinterpret_cast<uintptr_t>(p) == va(0x1425be4b8)) return;  // played at the listener itself
  float d1 = 0, d2 = 0;
  for (int i = 0; i < 3; i++) {
    d1 += (p[i] - g_ear1.pos[i]) * (p[i] - g_ear1.pos[i]);
    d2 += (p[i] - g_ear2.pos[i]) * (p[i] - g_ear2.pos[i]);
  }
  memcpy(reinterpret_cast<void*>(va(0x1425be4b8)), d2 < d1 ? &g_ear2 : &g_ear1, sizeof(Ear));
}
typedef uint32_t(__fastcall* SndPlay_t)(void*, void*, float, float, float, uint32_t, float*, void*, uint32_t, char, float, uint32_t, int);
SndPlay_t g_origSndPlay = nullptr;
uint32_t __fastcall hook_snd_play(void* a, void* b, float c, float d, float e, uint32_t ent, float* org, void* h, uint32_t i, char j,
                                  float k, uint32_t l, int m) {  // 0x140274100: start a sound (distance cut-off)
  EarScope s;
  ear_select(org);
#ifdef MW3SS_TEST
  static int shouts = 0;
  if (const char* n = a ? *static_cast<const char**>(a) : nullptr; n && org && g_earDepth && shouts < 300)
    for (const char* w : {"_order_", "_inform", "_callout", "hostile", "_resp", "_exposed", "_threat", "_taunt"})
      if (strstr(n, w)) {  // who shouts how far from either player
        auto away = [&](const Ear& e) { return int(sqrtf((org[0] - e.pos[0]) * (org[0] - e.pos[0]) + (org[1] - e.pos[1]) * (org[1] - e.pos[1]) + (org[2] - e.pos[2]) * (org[2] - e.pos[2]))); };
        shouts++, logf("shout %s, entity %d: %d from player 1, %d from player 2", n, int(ent), away(g_ear1), away(g_ear2));
        break;
      }
#endif
  return g_origSndPlay(a, b,
 c, d, e, ent, org, h, i, j, k, l, m);
}
typedef void(__fastcall* SndPlace_t)(int);
SndPlace_t g_origSndPlace = nullptr;
void __fastcall hook_snd_place(int ch) {  // 0x14030e740: per-update 3D placement of a playing sound
  EarScope s;
  g_origSndPlace(ch);
}
uintptr_t __fastcall hook_snd_listener(const float* p) {  // 0x14030e8e8: which listener? (index stays 0)
  ear_select(p);
  return 0;
}
typedef float(__fastcall* SndAtten_t)(const float*, void*, float, float);  // returns the volume, 0..1
SndAtten_t g_origSndAtten = nullptr;
float __fastcall hook_snd_atten(const float* p, void* curve, float mn, float mx) {  // 0x140270870: volume by distance
  EarScope s;
  ear_select(p);
  return g_origSndAtten(p, curve, mn, mx);
}
bool p2_eye_now(float out[3]) {  // where player 2 looks from, this frame
  if (!g_ear2Valid) return false;
  memcpy(out, g_ear2.pos, 12);
  return true;
}

bool install_ears() {
  static const uint8_t play[] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08};
  static const uint8_t place[] = {0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x18};
  static const uint8_t atten[] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x40};
  g_origSndPlay = reinterpret_cast<SndPlay_t>(detour(0x140274100, play, sizeof play, reinterpret_cast<void*>(hook_snd_play), &g_origSndPlay));
  g_origSndPlace = reinterpret_cast<SndPlace_t>(detour(0x14030e740, place, sizeof place, reinterpret_cast<void*>(hook_snd_place), &g_origSndPlace));
  g_origSndAtten = reinterpret_cast<SndAtten_t>(detour(0x140270870, atten, sizeof atten, reinterpret_cast<void*>(hook_snd_atten), &g_origSndAtten));
  const bool ok = patch_call(0x14030e8e8, 0x140009eb0, reinterpret_cast<void*>(hook_snd_listener));
  return ok && g_origSndPlay && g_origSndPlace && g_origSndAtten;
}

float p2_ads();
// ---- "!trace N": record N rendered frames of player 2's motion to mw3ss_trace.csv (choppiness checks) ----
struct TraceRow { double t; int cg, dt, sv; float pos[3], ang[3], delta[3], cmd[2], eye[3], out[3], ads, adsOut; int anim, ef; DWORD th; float g1[3], g2[3]; };
TraceRow* g_trace = nullptr;
int g_traceN = 0, g_traceMax = 0;
DWORD g_svThread = 0;
extern bool g_camMove;
extern float g_camAxis[9], g_camPos[3];
void trace_frame(const float* eye, const float* ang) {
  if (g_traceN >= g_traceMax || !at<uintptr_t>(0x141140c30)) return;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  static LARGE_INTEGER t0;
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  if (!g_traceN) t0 = now;
  TraceRow& r = g_trace[g_traceN++];
  r.t = seconds_between(t0, now) * 1000;
  r.cg = at<int>(0x14052a074); r.dt = at<int>(0x14052a070); r.sv = at<int>(0x14252b62c);
  memcpy(r.pos, reinterpret_cast<void*>(ps + 0x1c), 12);
  memcpy(r.ang, reinterpret_cast<void*>(ps + 0x10c), 12);
  memcpy(r.delta, reinterpret_cast<void*>(ps + 0x60), 12);
  r.cmd[0] = g_p2.pitch; r.cmd[1] = g_p2.yaw;
  memcpy(r.eye, eye, 12); memcpy(r.out, ang, 12);
  r.ads = at<float>(ps + 0x338); r.adsOut = p2_ads();
  for (int i = 0; i < 3; i++) {  // gun angles minus view angles: player 1, player 2 (last frame)
    r.g1[i] = norm180(at<float>(0x140546a2c + i * 4) - at<float>(0x140539d60 + i * 4));
    r.g2[i] = g_gunOffAll[i];
  }
  r.g1[2] = r.g2[2] = 0;
  r.dt = at<int>(0x14052a070);
  float ca[3];
  reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(g_camAxis, ca);
  if (g_camMove) r.g2[2] = norm180(ca[0]);  // camera bone pitch
  r.g1[2] = norm180(at<float>(0x140539d60) - at<float>(0x14052a084 + 0x10c));
  r.anim = at<int>(ps + 0x1fc); r.ef = at<int>(ps + 0xac); r.th = g_svThread;
  if (g_traceN < g_traceMax) return;
  char path[MAX_PATH];
  snprintf(path, sizeof path, "%smw3ss_trace.csv", g_dir);
  if (FILE* o = fopen(path, "w")) {
    fprintf(o, "t,cg,dt,sv,px,py,pz,ap,ay,ar,dp,dy,dr,cp,cy,ex,ey,ez,op,oy,or,ads,adsout,anim,ef,svth,g1p,g1y,cam1,g2p,g2y,cam2\n");
    for (int i = 0; i < g_traceN; i++) {
      const TraceRow& q = g_trace[i];
      fprintf(o, "%.2f,%d,%d,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%d,%x,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n",
              q.t, q.cg, q.dt, q.sv, q.pos[0], q.pos[1], q.pos[2], q.ang[0], q.ang[1], q.ang[2], q.delta[0], q.delta[1], q.delta[2],
              q.cmd[0], q.cmd[1], q.eye[0], q.eye[1], q.eye[2], q.out[0], q.out[1], q.out[2], q.ads, q.adsOut, q.anim, q.ef,
              q.th == g_mainThread, q.g1[0], q.g1[1], q.g1[2], q.g2[0], q.g2[1], q.g2[2]);
    }
    fclose(o);
  }
  logf("trace written: %d frames", g_traceN);
}

float p2_ads();
extern DWORD g_svThread;
extern bool g_camMove;
extern float g_camAxis[9], g_camPos[3];
// Effects a mission sends to player 2 alone (or to everybody) as text commands, which only player 1's client carries out.
constexpr uintptr_t kBroadcast = 0x14026c428;  // return address of the "to all clients" call
struct P2Fx {
  bool hideGun = false, hideHud = false, hideAmmo = false, hideMap = false;
  float turretFov = 0.f;
  float fov = 0.f, fovFrom = 0.f, fovNow = 0.f;  // own field of view after set_lerp_fov; 0: the game's
  int fovStart = 0, fovMs = 0;
  int blurPrio = 0, blurStart = 0, blurMs = 0;
  bool blurReal = false;
  float blurFrom = 0.f, blurTo = 0.f, blur = 0.f;
  bool visionSeen = false;  // player 2 has got player 1's picture settings once in this level
  bool ownVision[5] = {};  // picture settings of its own: normal, night, missile, thermal, pain
  char vision[16][200] = {};  // commands to carry out while drawing
  int visionN = 0;
  struct { int n; bool answer, stop; } sounds[32] = {};
  int soundN = 0;
  char fog[4][200] = {};
  int fogN = 0;
  bool ownFog = false;  // player 2's differs from player 1's
  bool hasHaze = false;  // "thermalfog" for player 2: the dark haze of the AC-130's thermal picture
  float haze[7] = {};    // fading time, red, green, blue, where it begins, density, most
  struct { char text[256]; DWORD at; bool big; int since, kind; } messages[4] = {};  // kind 1, 2, 3: objective updated, completed, failed
  // texts of the mission, newest first
} g_fx;
void p2_fx_level() {  // a new map or restart: before its scripts send their first effects
  static int level = -1;
  if (const int id = at<int>(0x14252b5c4); id != level) {
    level = id;
    g_fx = P2Fx{};
  }
}
void p2_fx_command(const char* text, bool all) {  // server thread
  int ms = 0;
  float a = 0.f;
  if (!strncmp(text, "hideViewModel", 13)) g_fx.hideGun = true;
  else if (!strncmp(text, "showViewModel", 13)) g_fx.hideGun = false;
  else if (!strncmp(text, "clear_blur", 10)) {
    g_fx.blur = g_fx.blurTo = 0.f;
    g_fx.blurMs = g_fx.blurPrio = 0;
  } else if (!strncmp(text, "scr_blur ", 9)) {
    int real = 0, prio = 0;
    if (sscanf(text + 9, "%d %f %d %d", &ms, &a, &real, &prio) < 2 || (g_fx.blurMs && prio < g_fx.blurPrio)) return;
    g_fx.blurFrom = g_fx.blur;
    g_fx.blurTo = a;
    g_fx.blurReal = real == 1;
    g_fx.blurStart = g_fx.blurReal ? int(GetTickCount()) : at<int>(0x14052a074);
    g_fx.blurMs = ms > 0 ? ms : 1;
    g_fx.blurPrio = prio;
  } else if (!all && !strncmp(text, "set_lerp_fov ", 13)) {
    if (sscanf(text + 13, "%f %d", &a, &ms) < 1 || a < 1.f) return;
    g_fx.fovFrom = g_fx.fovNow > 1.f ? g_fx.fovNow : at<float>(at<uintptr_t>(0x14062ce60) + 0x10);
    g_fx.fov = a;
    g_fx.fovStart = at<int>(0x14052a074);
    g_fx.fovMs = ms;
  } else if (!all && !strncmp(text, "setclientdvar", 13)) {
    char name[64] = "", value[64] = "";
    if (sscanf(text + 13, " \"%63[^\"]\" \"%63[^\"]\"", name, value) < 1) sscanf(text + 13, " %63s %63s", name, value);
    const bool on = value[0] && strcmp(value, "0");
    if (!strcmp(name, "hud_drawHUD")) g_fx.hideHud = !on;
    else if (!strcmp(name, "ammoCounterHide")) g_fx.hideAmmo = on;
    else if (!strcmp(name, "compass")) g_fx.hideMap = !on;
    else if (!strcmp(name, "cg_fov") && atof(value) > 1) g_fx.fov = float(atof(value)), g_fx.fovMs = 0;
  } else if (!strncmp(text, "thermalfog ", 11)) {
    float* v = g_fx.haze;
    g_fx.hasHaze = sscanf(text + 11, "%f %f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6) == 7;
  } else if (!strncmp(text, "clearthermalfog", 15)) {
    g_fx.hasHaze = false;
  } else if (!all && !strncmp(text, "set_turret_fov ", 15)) {
    g_fx.turretFov = float(atof(text + 15));
  } else if (!strncmp(text, "gm ", 3) || !strncmp(text, "gmb ", 4) || !strncmp(text, "obj_update ", 11) || !strncmp(text, "obj_complete ", 13) || !strncmp(text, "obj_failed ", 11)) {
    const char* s = strchr(text, '"');
    if (!s || !s[1]) return;
    for (int i = 3; i > 0; i--) g_fx.messages[i] = g_fx.messages[i - 1];
    snprintf(g_fx.messages[0].text, sizeof g_fx.messages[0].text, "%s", s + 1);
    if (char* e = strrchr(g_fx.messages[0].text, '"')) *e = 0;
    g_fx.messages[0].at = GetTickCount();
    g_fx.messages[0].big = !strncmp(text, "gmb", 3);
    g_fx.messages[0].since = at<int>(0x14252b62c) + 350;  // when player 1's begins
    g_fx.messages[0].kind = !strncmp(text, "obj_update", 10) ? 1 : !strncmp(text, "obj_complete", 12) ? 2 : !strncmp(text, "obj_failed", 10) ? 3 : 0;
  } else if (!strncmp(text, "visionset_", 10)) {
    if (g_fx.visionN < 16) snprintf(g_fx.vision[g_fx.visionN++], sizeof g_fx.vision[0], "%c%s", all ? '*' : ' ', text + 10);
  } else {
    return;
  }
  logf("p2 effect%s: %.120s", all ? " (all)" : "", text);
}
// The game turns the sound down while player 1 holds their breath, is hurt or dazed (2 to 4). There is one pair of speakers here:
// player 2 would hear nothing, either.
void __fastcall hook_channel_volumes(int why, uintptr_t volumes, int ms) {  // calls of 0x140277ea0
  if (g_local && why >= 2 && why <= 4) return;
  reinterpret_cast<void(__fastcall*)(int, uintptr_t, int)>(va(0x140277ea0))(why, volumes, ms);
}
// Ringing in the ears after a flashbang (0x14005ff20), which the game plays for player 1 only. Both hear the same
// speakers: while player 1 is dazed, too, the game's own is enough, and the other sounds are not turned down for player 2.
void p2_ringing() {
  static int endAt = 0;  // when the closing sound was started, on the game's clock
  static bool on = false;
  using Alias_t = uintptr_t(__fastcall*)(const char*);
  using Play_t = uintptr_t(__fastcall*)(uintptr_t, int, const float*, int, int);
  using Blend_t = uintptr_t(__fastcall*)(uintptr_t, uintptr_t, float, float, int, const float*, int, int);
  const float* nowhere = reinterpret_cast<const float*>(va(0x140438e70));
  const int now = at<int>(0x14052a074);
  const uintptr_t ps = at<uintptr_t>(0x141140c30) ? at<uintptr_t>(0x141140c30) + 0xb0d8 : 0;
  const int start = ps ? at<int>(ps + 0x51c) : 0, length = ps ? at<int>(ps + 0x520) : 0, gone = now - start;
  const int start1 = at<int>(0x14052a084 + 0x51c), length1 = at<int>(0x14052a084 + 0x520);
  const bool one = start1 && now >= start1 && now < start1 + length1;
  const uintptr_t def = start && gone >= 0 && gone < length + 5000 ? reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518)) : 0;
  if (!g_split || !g_local || !def || !at<uint8_t>(def + 0x20) || one) {
    on = false;
    endAt = 0;
    return;
  }
  auto alias = reinterpret_cast<Alias_t>(va(0x1402bff70));
  const int fade = at<int>(def + 0x248), left = fade - gone + at<int>(def + 0x24c) + length;
  if (left > 0) {
    const float quiet = fade == 0 || fade < left ? 0.f : 1.f - float(left) / float(fade);
    reinterpret_cast<Blend_t>(va(0x140273960))(alias(reinterpret_cast<const char*>(va(def) + 0x21)), alias(reinterpret_cast<const char*>(va(def) + 0x61)), quiet, 1.f, 0x7ff, nowhere, 0, 1);
    if (!on) logf("p2 ringing");
    on = true;
  }
  const int end = start + at<int>(def + 0x24c) + length;
  if (now >= end && on && endAt != end) {
    endAt = end;
    reinterpret_cast<Play_t>(va(0x140273fd0))(alias(reinterpret_cast<const char*>(va(def) + 0xa1)), 0x7ff, nowhere, now - end, 1);
    logf("p2 ringing: end sound");
  }
  if (left <= 0) on = false;
}

void p2_fx_frame() {
  p2_ringing();
  const int now = at<int>(0x14052a074);
  p2_fx_level();
  for (int i = 0; i < g_fx.soundN; i++) {  // numbers of the level's sound list
    const auto& s = g_fx.sounds[i];
    if (!at<uintptr_t>(0x141140c30)) continue;
    if (s.stop) {
      reinterpret_cast<void(__fastcall*)(int, const char*)>(va(0x140279c90))(1, reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(s.n + 0xcaf));
      continue;
    }
    const uint32_t playing = reinterpret_cast<uint32_t(__fastcall*)(int, float*, int)>(va(0x14004a730))(1, reinterpret_cast<float*>(va(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x1c)), s.n);
    // the mission waits for the end of some: the game then reports it
    if (s.answer) reinterpret_cast<void(__fastcall*)(uint32_t, int64_t, int, uint16_t)>(va(0x14026f980))(playing, 1, 0, uint16_t(s.n));
  }
  for (int i = 0; i < g_fx.fogN; i++) {
    float v[19] = {};
    int n = 0;
    for (const char* t = strchr(g_fx.fog[i], ' '); t && n < 19; t = strchr(t + 1, ' ')) v[n++] = float(atof(t + 1));
    auto set = reinterpret_cast<void(__fastcall*)(int, float, uint8_t, uint8_t, uint8_t, float, float, uint8_t, uint8_t, uint8_t, uint8_t, float*, float, float, float)>(va(0x1401b74b0));
    auto change = reinterpret_cast<void(__fastcall*)(int, int, int, int)>(va(0x1401b75a0));
    auto c = [](float f) { return uint8_t(f * 255.f + 0.5f); };
    if (n < 8) {
      change(1, 0, at<int>(0x14052a074), n > 0 ? int(v[0]) : 0);
      continue;
    }
    const bool sun = v[7] != 0.f && n >= 17;
    float none[3] = {};
    if (sun) set(1, v[0], c(v[2]), c(v[3]), c(v[4]), v[1], v[5], 1, c(v[8]), c(v[9]), c(v[10]), v + 11, v[14], v[15], v[16]);
    else set(1, v[0], c(v[2]), c(v[3]), c(v[4]), v[1], v[5], 0, c(v[2]), c(v[3]), c(v[4]), none, 0, 0, 1);
    change(1, 1, at<int>(0x14052a074), int(v[6]));
  }
  g_fx.fogN = 0;
  g_fx.soundN = 0;
  if (g_fx.blurMs) {
    const float k = float((g_fx.blurReal ? int(GetTickCount()) : now) - g_fx.blurStart) / float(g_fx.blurMs);
    g_fx.blur = k >= 1.f ? g_fx.blurTo : g_fx.blurFrom + (g_fx.blurTo - g_fx.blurFrom) * (k > 0.f ? k : 0.f);
    if (k >= 1.f) g_fx.blurMs = g_fx.blurPrio = 0;
  }
}
// Player 2's picture settings (colour grading, "vision sets"): player 1's, except those the mission gave player 2 alone.
void p2_vision() {
  constexpr uintptr_t kMine = 0x14054cee0, kTheirs = 0x140546ae8;
  uint8_t* mine = reinterpret_cast<uint8_t*>(va(kMine));
  static const struct { int at, step, size; } parts[] = {{0x370, 0x9c, 0x9c}, {0x67c, 0x9c, 0x9c}, {0x988, 0x9c, 0x9c}, {0xc94, 0x14, 0x14}};
  static uint8_t keep[5][4][0x9c];
  // not while player 1 is hurt, so that player 1's damage and bleed-out effects do not show in player 2's half
  if (at<int>(0x14052a084 + 0x160) >= at<int>(0x14052a084 + 0x168)) {
    for (int i = 0; i < 5; i++)
      for (int p = 0; g_fx.ownVision[i] && p < 4; p++) memcpy(keep[i][p], mine + parts[p].at + i * parts[p].step, parts[p].size);
    memcpy(mine, reinterpret_cast<void*>(va(kTheirs)), 0xe38);
    g_fx.visionSeen = true;
    for (int i = 0; i < 5; i++)
      for (int p = 0; g_fx.ownVision[i] && p < 4; p++) memcpy(mine + parts[p].at + i * parts[p].step, keep[i][p], parts[p].size);
  }
  for (int n = 0; n < g_fx.visionN; n++) {
    static const char* const kinds[5] = {"naked ", "night ", "missilecam ", "thermal ", "pain "};
    const bool all = g_fx.vision[n][0] == '*';
    const char* cmd = g_fx.vision[n] + 1;
    if (!strncmp(cmd, "naked_slerp ", 12)) {  // part of the way from one to another: "FROM" "TO" n of 10000
      char from[64] = "", to[64] = "";
      int part = 0;
      if (sscanf(cmd + 12, " \"%63[^\"]\" \"%63[^\"]\" %d", from, to, &part) == 3) {
        g_fx.ownVision[0] = true;
        reinterpret_cast<uint64_t(__fastcall*)(uintptr_t, uint64_t, int, const char*, const char*, float, int)>(va(0x14006cab0))(va(kMine), 0, 3, from, to, float(part) / 10000.f, at<int>(0x14052a074));
      }
      continue;
    }
    for (int i = 0; i < 5; i++) {
      const size_t k = strlen(kinds[i]);
      if (strncmp(cmd, kinds[i], k)) continue;
      char name[64] = "";
      int ms = 0;
      if (cmd[k] == '"') {
        if (cmd[k + 1] != '"') sscanf(cmd + k, "\"%63[^\"]\" %d", name, &ms);
      } else {
        sscanf(cmd + k, "%63s %d", name, &ms);
      }
      if (!name[0]) g_fx.ownVision[i] = false;
      else if (!all || g_fx.ownVision[i]) {
        g_fx.ownVision[i] = true;
        reinterpret_cast<uint64_t(__fastcall*)(uintptr_t, uint64_t, int, const char*, int, int)>(va(0x14006c960))(
            va(kMine), uint64_t(i), 3, name, ms, at<int>(0x14052a074));
      }
    }
  }
  g_fx.visionN = 0;
}

// ---- Rumble ----
// The PC game has none. It follows from what happens to a player: shots, wounds, going down, explosions and whatever else shakes the
// view. The motors are set by a thread of their own, as a controller may take some milliseconds to answer. A PlayStation controller
// read directly rumbles by cable only: over Bluetooth it would need another kind of report.
using XInputSetState_t = DWORD(WINAPI*)(DWORD, WORD*);
bool g_rumble[2] = {true, true};
struct RumbleOut { volatile int slot; volatile int low, high; } g_rumbleOut[2] = {{-1, 0, 0}, {-1, 0, 0}};  // 0 to 255: the heavy and the light motor
volatile DWORD g_rumbleAt = 0;  // last picture that said something
void ps_rumble(int index, int low, int high) {
  static HANDLE h[2] = {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
  static wchar_t path[2][260] = {};
  static int length[2] = {};
  AcquireSRWLockShared(&g_hidFind);
  const bool other = wcscmp(path[index], g_hid[index].path) != 0;
  if (other) wcscpy(path[index], g_hid[index].path);
  ReleaseSRWLockShared(&g_hidFind);
  if (other || !g_hid[index].open) {
    if (h[index] != INVALID_HANDLE_VALUE) CloseHandle(h[index]), h[index] = INVALID_HANDLE_VALUE;
    if (!other) return;
  }
  if (h[index] == INVALID_HANDLE_VALUE) {
    h[index] = CreateFileW(path[index], GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h[index] == INVALID_HANDLE_VALUE) return;
    PHIDP_PREPARSED_DATA pp = nullptr;
    HIDP_CAPS caps{};
    if (HidD_GetPreparsedData(h[index], &pp)) HidP_GetCaps(pp, &caps), HidD_FreePreparsedData(pp);
    length[index] = caps.OutputReportByteLength;
  }
  uint8_t r[64] = {};
  if (length[index] == 48) r[0] = 0x02, r[1] = 0x03, r[3] = uint8_t(high), r[4] = uint8_t(low);       // DualSense
  else if (length[index] == 32) r[0] = 0x05, r[1] = 0x01, r[4] = uint8_t(high), r[5] = uint8_t(low);  // DualShock 4
  else return;
  DWORD n = 0;
  const BOOL sent = WriteFile(h[index], r, DWORD(length[index]), &n, nullptr);
  static bool told[2] = {};
  if (!told[index]) told[index] = true, logf("rumble of PlayStation pad %d: %s", index + 1, sent ? "ok" : "FAILED");
  if (!sent) CloseHandle(h[index]), h[index] = INVALID_HANDLE_VALUE, path[index][0] = 0;
}
DWORD WINAPI rumble_thread(void*) {
  XInputSetState_t set = nullptr;
  struct { int slot = -1, low = 0, high = 0; DWORD at = 0; } was[2];
  auto send = [&](int slot, int low, int high) {
    WORD speeds[2] = {WORD(low * 257), WORD(high * 257)};
    if (slot >= 4) ps_rumble(slot - 4, low, high);
    else if (slot >= 0 && set) set(DWORD(slot), speeds);
  };
  for (;; Sleep(8)) {
    const DWORD now = GetTickCount();
    for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"})  // whichever the reading part has loaded by now
      if (const HMODULE m = !set && g_rumbleAt ? GetModuleHandleA(dll) : nullptr) set = reinterpret_cast<XInputSetState_t>(GetProcAddress(m, "XInputSetState"));
    const bool alive = int(now - g_rumbleAt) < 250;  // loading or hanging: quiet
    for (int p = 0; p < 2; p++) {
      const int slot = g_rumbleOut[p].slot, low = alive ? g_rumbleOut[p].low : 0, high = alive ? g_rumbleOut[p].high : 0;
      if (slot != was[p].slot && (was[p].low || was[p].high)) send(was[p].slot, 0, 0);
      const bool moved = slot != was[p].slot ? low || high : abs(low - was[p].low) > 6 || abs(high - was[p].high) > 6 || (!low != !was[p].low) || (!high != !was[p].high);
      if (moved || ((low || high) && now - was[p].at > 1000)) send(slot, low, high), was[p].at = now, was[p].low = low, was[p].high = high;
      was[p].slot = slot;
    }
  }
}
struct Rumbler {
  int shots = 0, health = 0;
  bool known = false, down = false;
  DWORD shotUntil = 0, hurtUntil = 0;
  float shotLow = 0, shotHigh = 0, hurt = 0;
};
Rumbler g_rumbler[2];
struct RumbleShake { int start; float strength, length, radius, place[3]; };
// shots: a number that grows with every shot; kind: class of the gun (0 rifle, 1 sniper, 2 machine gun, 3 submachine gun, 4 shotgun, 5 pistol, 7 rocket)
void rumble_player(int p, int slot, int shots, int kind, int health, bool down, const float* place, float shake) {
  Rumbler& r = g_rumbler[p];
  const DWORD now = GetTickCount();
  if (r.known && shots != r.shots) {
    static const float strong[8] = {0.35f, 0.95f, 0.4f, 0.28f, 0.9f, 0.45f, 0.5f, 1.f};
    const float s = strong[kind >= 0 && kind < 8 ? kind : 0];
    r.shotLow = s * s, r.shotHigh = s, r.shotUntil = now + (s > 0.8f ? 170 : 70);
  }
  if (r.known && health < r.health) r.hurt = fminf(1.f, 0.35f + float(r.health - health) / 80.f), r.hurtUntil = now + 220;
  if (r.known && down && !r.down) r.hurt = 1.f, r.hurtUntil = now + 600;
  r.shots = shots, r.health = health, r.down = down, r.known = true;
  float low = fminf(1.f, shake), high = low * 0.5f;
  if (int(r.shotUntil - now) > 0) low = fmaxf(low, r.shotLow), high = fmaxf(high, r.shotHigh);
  if (int(r.hurtUntil - now) > 0) low = fmaxf(low, r.hurt), high = fmaxf(high, r.hurt * 0.6f);
  const bool on = g_rumble[p] && slot >= 0;
  g_rumbleOut[p].slot = slot;
  g_rumbleOut[p].low = on ? int(low * 255) : 0;
  g_rumbleOut[p].high = on ? int(high * 255) : 0;
#ifdef MW3SS_TEST
  static int told[2] = {};
  if (const int sum = int(low * 255) * 1000 + int(high * 255); g_rumbleLog && abs(sum - told[p]) > 8000) told[p] = sum, logf("RUMBLE player %d: %d %d%s", p + 1, int(low * 255), int(high * 255), on ? "" : " (off)");
#endif
}
float shake_at(const RumbleShake& s, int time, const float* place) {
  const int age = time - s.start;
  if (s.length <= 0 || age < 0 || float(age) >= s.length || s.strength <= 0) return 0;
  float part = 1.f - float(age) / s.length;
  if (s.radius > 0) {
    const float x = s.place[0] - place[0], y = s.place[1] - place[1], z = s.place[2] - place[2], far01 = sqrtf(x * x + y * y + z * z) / s.radius;
    if (far01 >= 1) return 0;
    part *= 1.f - far01;
  }
  return s.strength * part * 1.6f;
}
void rumble_quiet() {
  for (int p = 0; p < 2; p++) {
    g_rumbler[p].known = false;
    g_rumbleOut[p].low = 0;
    g_rumbleOut[p].high = 0;
  }
}
// ---- What each player did, for the end screen ----
struct Stats { int kills, heads, hits, shots, revives, downs, hitTime; };
Stats g_stats[2] = {};
void stats_hit(int player, bool enemy, int before, int after, int place, int kind, int time) {  // from the server part, after the damage
  Stats& s = g_stats[player];
  if (!enemy || before <= 0) return;
  if (kind >= 1 && kind <= 3 && s.hitTime != time) s.hits++, s.hitTime = time;  // bullets; the pellets of a shotgun are one shot
  if (after > 0) return;
  s.kills++;
  if (place == 1 || place == 2) s.heads++;  // helmet, head
}
void stats_frame(int time, const bool down[2], const bool busy[2], const float place[2][3], bool playing) {  // busy: no gun in hand, as while reviving
  static bool was[2] = {};
  static int busyAt[2] = {-10000, -10000};
  static int last = 0;
  if (time + 1000 < last) g_stats[0] = g_stats[1] = Stats{}, was[0] = was[1] = false, busyAt[0] = busyAt[1] = -10000;  // a new mission or a restart
  last = time;
  if (!playing) return;
  float gap = 0;
  for (int i = 0; i < 3; i++) gap += (place[0][i] - place[1][i]) * (place[0][i] - place[1][i]);
  for (int p = 0; p < 2; p++)
    if (busy[p]) busyAt[p] = time;
  for (int p = 0; p < 2; p++) {
    if (down[p] && !was[p]) g_stats[p].downs++;
    if (!down[p] && was[p] && !down[1 - p] && gap < 150.f * 150.f && time - busyAt[1 - p] < 1500) g_stats[1 - p].revives++;  // not by a self-revive of Survival
    was[p] = down[p];
  }
}
// Two rows, columns under each other; the better number is green. top: of the first row, in 720 lines.
template <class Rect, class Text, class Width> void stats_draw(float w, float k, float top, Rect rect, Text text, Width width) {
  const float white[4] = {1, 1, 1, 0.95f}, green[4] = {0.62f, 0.95f, 0.5f, 1}, grey[4] = {0.72f, 0.74f, 0.7f, 1}, back[4] = {0, 0, 0, 0.6f};
  static const char* const names[5] = {"KILLS", "HEADSHOTS", "ACCURACY", "REVIVES", "TIMES DOWN"};
  const float size = 0.36f * k, step = 148 * k, left = (w - (120 * k + 5 * step)) / 2;
  rect(left - 14 * k, top * k - 21 * k, 120 * k + 5 * step + 28 * k, 82 * k, back);
  int v[2][5];
  for (int p = 0; p < 2; p++) {
    const Stats& s = g_stats[p];
    const int part = s.shots > 0 ? s.hits * 100 / s.shots : 0;
    const int all[5] = {s.kills, s.heads, part > 100 ? 100 : part, s.revives, s.downs};
    memcpy(v[p], all, sizeof all);
  }
  for (int c = 0; c < 5; c++) {
    const float mid = left + 120 * k + step * (float(c) + 0.5f);
    text(names[c], mid - width(names[c], size * 0.85f) / 2, top * k, size * 0.85f, grey);
    for (int p = 0; p < 2; p++) {
      char s[16];
      snprintf(s, sizeof s, c == 2 ? "%d%%" : "%d", v[p][c]);
      const bool better = c == 4 ? v[p][c] < v[1 - p][c] : v[p][c] > v[1 - p][c];
      text(s, mid - width(s, size) / 2, (top + 25 + 25 * float(p)) * k, size, better ? green : white);
    }
  }
  for (int p = 0; p < 2; p++) text(p ? "PLAYER 2" : "PLAYER 1", left, (top + 25 + 25 * float(p)) * k, size, white);
}
using DamageFn_t = uint64_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, const float*, const float*, int, unsigned, int, uint32_t, uint8_t, int, unsigned, unsigned);
DamageFn_t g_origDamage = nullptr;
uint64_t __fastcall hook_damage_done(uintptr_t target, uintptr_t inflictor, uintptr_t attacker, const float* dir, const float* point, int damage, unsigned flags, int mod,
                                     uint32_t weapon, uint8_t alt, int hitLoc, unsigned a, unsigned b) {  // 0x14012c280, server part
  auto mem = [](uintptr_t p, int o) -> int& { return *reinterpret_cast<int*>(p + uintptr_t(o)); };
  auto team = [](uintptr_t e) { const uintptr_t s = *reinterpret_cast<uintptr_t*>(e + 0x120); return s ? *reinterpret_cast<int*>(s + 8) : 0; };
  const uintptr_t first = va(0x140f57cf0);
  const int player = !g_local || !target ? -1 : attacker == first ? 0 : attacker == first + 0x2a0 ? 1 : -1;
  const int before = player >= 0 ? mem(target, 0x16c) : 0;
  const bool enemy = player >= 0 && target > first + 0x2a0 && team(target) && team(target) != team(attacker);  // asked before: the dead lose their side
  const uint64_t r = g_origDamage(target, inflictor, attacker, dir, point, damage, flags, mod, weapon, alt, hitLoc, a, b);
  if (player >= 0) stats_hit(player, enemy, before, mem(target, 0x16c), hitLoc, mod, at<int>(0x14252b62c));
  return r;
}
using ClipKey_t = unsigned long long (*)(unsigned weapon, char alt);
void rumble_frame() {  // once per picture
  g_rumbleAt = GetTickCount();
  const uintptr_t both = at<uintptr_t>(0x141140c30);
  if (g_local && both && at<int>(0x1406e2558) == 6) {
    const uintptr_t two = both + 0xb0d8;
    const bool down[2] = {at<int>(both + 4) == 5 || at<int>(both + 0x160) <= 0, at<int>(two + 4) == 5 || at<int>(two + 0x160) <= 0};
    const bool busy[2] = {!(at<int>(both + 0x330) & 0xff), !(at<int>(two + 0x330) & 0xff)};
    const float place[2][3] = {{at<float>(both + 0x1c), at<float>(both + 0x20), at<float>(both + 0x24)}, {at<float>(two + 0x1c), at<float>(two + 0x20), at<float>(two + 0x24)}};
    stats_frame(at<int>(0x14052a074), down, busy, place, !strstr(raw_top_menu(), "eog_summary"));
  }
  if (!g_local || !both || at<int>(0x1406e2558) != 6 || game_menu_up() || g_pauseOurs || g_menu.open) return rumble_quiet();
  const int time = at<int>(0x14052a074);
  const auto* shakes = &at<RumbleShake>(0x1404e9870);
  for (int p = 0; p < 2; p++) {
    static int clips[2] = {}, shots[2] = {};
    const uintptr_t ps = both + uintptr_t(p) * 0xb0d8;
    static uint32_t guns[2] = {};
    const uint32_t gun = at<uint32_t>(ps + 0x330);
    const char alt = char((at<int>(ps + 0x334) >> 15) & 1);
    const int key = gun & 0xff ? int(reinterpret_cast<ClipKey_t>(va(0x14001f7e0))(gun, alt)) : 0;
    int clip = 0;  // rounds in the clip of the gun in hand: fewer than before means a shot
    for (int i = 0; key && i < 15; i++)
      if (at<int>(ps + 0x3cc + i * 0xc) == key) clip = at<int>(ps + 0x3cc + i * 0xc + 4) + at<int>(ps + 0x3cc + i * 0xc + 8);
    const bool shot = guns[p] == uint32_t(key) && clip < clips[p] && clips[p] - clip < 5;
    guns[p] = uint32_t(key);
    shots[p] += shot, g_stats[p].shots += shot;
    clips[p] = clip;
    const float place[3] = {at<float>(ps + 0x1c), at<float>(ps + 0x20), at<float>(ps + 0x24)};
    float shake = 0;
    for (int i = 0; i < 4; i++)
      if (p == 0 || shakes[i].radius > 0) shake = fmaxf(shake, shake_at(shakes[i], time, place));  // without a place: player 1's own
    if (p && g_p2BoostAt) shake = fmaxf(shake, shake_at(RumbleShake{g_p2BoostAt, at<float>(0x1403e5250), 1000.f, 0.f, {}}, time, place));
    const int w = at<int>(ps + 0x330);
    const uintptr_t def = w & 0xff ? weapon_def(w) : 0;
    const int slot = p == 0 ? (g_p1Keyboard ? -1 : real_slot(g_p1Slot)) : g_p2.fake || !g_p2.connected ? -1 : real_slot(g_p2.index < 0 ? g_p2Raw : g_p2.index);
    rumble_player(p, slot, shots[p], def ? at<int>(def + 0x58) : 0, at<int>(ps + 0x160), at<int>(ps + 4) == 5, place, shake);
  }
}
void pip_setup() {
  float eye[3], ang[3], axis[9];
  if (!p2_eye(eye, ang)) {
    at<uint8_t>(0x14054ce60) = 0;
    return;
  }
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(ang, axis);
  if (g_camMove && !g_camTest) {
    float v[9];
    memcpy(v, axis, sizeof v);
    for (int r = 0; r < 3; r++) {
      eye[r] += g_camPos[0] * v[r] + g_camPos[1] * v[3 + r] + g_camPos[2] * v[6 + r];
      for (int c = 0; c < 3; c++)
        axis[r * 3 + c] = g_camAxis[r * 3] * v[c] + g_camAxis[r * 3 + 1] * v[3 + c] + g_camAxis[r * 3 + 2] * v[6 + c];
    }
  }
  trace_frame(eye, ang);
  memcpy(g_ear2.pos, eye, sizeof eye);
  memcpy(g_ear2.axis, axis, sizeof axis);
  g_ear2Valid = at<uintptr_t>(0x141140c30) && at<int>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 4) < 6;
  at<uint8_t>(0x14054ce60) = 1;  // extra camera on
  at<uint8_t>(0x14054ce61) = 1;  // own refdef (0x140547f48), not player 1's
  at<uint8_t>(0x14054ce62) = 0;  // no blend
  at<int>(0x14054ced8) = 0x7ff;  // no entity to follow: use the origin and axis below
  float* f = reinterpret_cast<float*>(va(0x14054ce6c));
  memcpy(f, eye, 12);                                       // ce6c origin
  for (int i = 0; i < 3; i++) {
    f[3 + i] = -axis[3 + i];                                // ce78 right (= -left)
    f[6 + i] = axis[i];                                     // ce84 forward
    f[9 + i] = axis[6 + i];                                 // ce90 up
  }
  at<float>(0x14054ceb8) = at<float>(0x140534e48 + 0x48);   // zNear
  p2_fx_frame();
  // extra blur; a little in the drone and missile, where player 1 gets a smeared picture (p2_old_picture)
  float blur = g_p2Remote && !p2_can_smear() && g_remoteBlur > g_fx.blur ? g_remoteBlur : g_fx.blur;
  // stunned: player 1 sees double (old pictures mixed in, p2_old_picture); blurred when that is not possible
  if (at<uintptr_t>(0x141140c30)) {
    const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
    const int since = at<int>(ps + 0x51c), left = since + at<int>(ps + 0x520) - at<int>(0x14052a074);
    if (since && left > 0 && left <= at<int>(ps + 0x520)) {
      // only effects that touch the picture: 1 flashed, 0 blurred for +0x04 ms; others only slow the player (AC-130 seat)
      const uintptr_t def = reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518));
      const float most = !def ? 0.f : at<int>(def + 0x10) == 1 ? (g_smear ? 0.f : 5.f) : !p2_can_smear() && at<int>(def + 0x10) == 0 && at<int>(def + 4) > 0 && at<int>(ps + 0x520) < 60000 ? 2.5f : 0.f;
      const float stun = most * (left < 1500 ? float(left) / 1500.f : 1.f);
      if (stun > blur) blur = stun;
    }
  }
  at<float>(0x14054cebc) = blur;
  at<float>(0x14054cec0) = 1.f;                             // scale
  // Depth of field as the mission sets it for player 2 (+0x528, six numbers), eased between the 20 updates a second.
  if (g_local && at<uintptr_t>(0x141140c30)) {
    static float now6[6] = {};
    const float* want = reinterpret_cast<const float*>(va(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x528));
    const float part = at<int>(0x14052a070) * 0.02f;
    for (int i = 0; i < 6; i++) now6[i] += (want[i] - now6[i]) * (part > 1.f ? 1.f : part);
    memcpy(reinterpret_cast<void*>(va(0x14054cea0)), now6, sizeof now6);
  } else {
    memset(reinterpret_cast<void*>(va(0x14054cea0)), 0, 0x18);
  }
  p2_vision();  // colour grading
  // Thermal picture: the drone and missile cameras (0x14006a0f0), and thermal scopes.
  const uintptr_t tps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  const uint32_t tw = at<uint32_t>(tps + 0x330);
  bool thermal = at<uint32_t>(tps + 0x10) & 8;
  if (!thermal && (tw & 0xff) && at<float>(tps + 0x338) >= 1.f)
    thermal = reinterpret_cast<uint8_t(__fastcall*)(uint32_t, uint8_t)>(va(0x140027100))(tw, (at<uint32_t>(tps + 0x334) >> 15) & 1);
  if (at<uint32_t>(tps + 0x10) & 0x400) thermal = false;
#ifdef MW3SS_TEST
  thermal |= g_testThermal;
#endif
  at<uint8_t>(0x14054dd18) = thermal;
  at<uintptr_t>(0x14054ced0) = at<uintptr_t>(0x140547f30);  // how bodies look in it: chosen by the map
}

// The camera is set before this frame's entities have moved. Looking through one, that is a frame behind: the camera of a
// fast missile slid back into it. Placed again once they have.
void pip_follow() {
  if (!g_p2Remote || !g_local || g_mount.ent < 0) return;
  const uintptr_t cent = 0x14054ea00 + uintptr_t(g_mount.ent) * 0x1a8;
  float e[3], axis[9], body[9];
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(reinterpret_cast<const float*>(va(cent + 0x24)), body);
  memcpy(axis, g_ear2.axis, sizeof axis);
  if (!g_mount.turns) {
    // The drone turns the view with it, but the player's angles come 20 times a second and from a moment ago: turn them on
    // by as much as the drone, which moves every frame, has turned since.
    static struct { int ent; float time, ang[3]; } was[24];
    static int n = 0;
    const float now = float(at<int>(0x14052a074));
    if (n && (was[0].ent != g_mount.ent || now < was[0].time)) n = 0;
    if (!n || now > was[0].time) {
      memmove(was + 1, was, sizeof was - sizeof was[0]);
      if (n < 24) n++;
      was[0].ent = g_mount.ent;
      was[0].time = now;
      memcpy(was[0].ang, reinterpret_cast<const void*>(va(cent + 0x24)), 12);
    }
    int k = 0;
    while (k + 1 < n && was[k].time > g_smWant) k++;
    if (k > 0 && was[k].time <= g_smWant) {
      float then[3], old[9], rel[9];
      const float f = (g_smWant - was[k].time) / (was[k - 1].time - was[k].time);
      for (int i = 0; i < 3; i++) then[i] = was[k].ang[i] + norm180(was[k - 1].ang[i] - was[k].ang[i]) * f;
      reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(then, old);
      for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) rel[r * 3 + c] = axis[r * 3] * old[c * 3] + axis[r * 3 + 1] * old[c * 3 + 1] + axis[r * 3 + 2] * old[c * 3 + 2];
      for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) axis[r * 3 + c] = rel[r * 3] * body[c] + rel[r * 3 + 1] * body[3 + c] + rel[r * 3 + 2] * body[6 + c];
    }
  }
  for (int c = 0; c < 3; c++) {
    e[c] = at<float>(cent + 0x18 + c * 4);
    for (int r = 0; r < 3; r++) {
      e[c] += g_mount.at[r] * body[r * 3 + c];
      if (g_mount.turns) axis[r * 3 + c] = g_mount.axis[r * 3] * body[c] + g_mount.axis[r * 3 + 1] * body[3 + c] + g_mount.axis[r * 3 + 2] * body[6 + c];
    }
  }
  // Shaking: explosions and launches as on foot, and the missile's own, stronger the faster it is (0x14006b880).
  float shake[3] = {};
  p2_shake(e, shake);
  if (g_mount.turns && at<int>(cent + 0xdc) % 256 == 3) {
    const float* size = reinterpret_cast<const float*>(at<uintptr_t>(0x140640180) + 0x10);
    const float* often = reinterpret_cast<const float*>(at<uintptr_t>(0x140640188) + 0x10);
    const float* range = reinterpret_cast<const float*>(at<uintptr_t>(0x140640190) + 0x10);
    const float lo = range[0] > 0.f ? range[0] : 0.f, hi = range[1] > lo ? range[1] : lo + 1.f;
    float speed = 0;
    for (int i = 0; i < 3; i++) speed += at<float>(cent + 0x104 + i * 4) * at<float>(cent + 0x104 + i * 4);
    speed = sqrtf(speed);
    speed = (speed < lo ? lo : speed > hi ? hi : speed) / hi;
    const float t = float(at<int>(0x140534ea0)) / 1000.f * 3.14159265f;
    for (int i = 0; i < 3; i++) shake[i] += sinf(t * often[i]) * size[i] * speed;
  }
  if (shake[0] != 0.f || shake[1] != 0.f || shake[2] != 0.f) {
    float turned[3];
    reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(axis, turned);
    for (int i = 0; i < 3; i++) turned[i] += shake[i];
    reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(turned, axis);
  }
  memcpy(g_lastRemote, e, 12);
  memcpy(g_ear2.pos, e, 12);
  memcpy(g_ear2.axis, axis, sizeof axis);
  float* f = reinterpret_cast<float*>(va(0x14054ce6c));
  memcpy(f, e, 12);
  for (int i = 0; i < 3; i++) {
    f[3 + i] = -axis[3 + i];
    f[6 + i] = axis[i];
    f[9 + i] = axis[6 + i];
  }
}

// Patched calls inside CG_DrawExtraCam:
void hook_pip_viewport(int lc) {  // 0x14005437e: viewport from the script's PiP rect -> bottom half instead
  if (g_split) pip_follow();
  reinterpret_cast<IntFn_t>(va(0x140054a00))(lc);
  if (!g_split) return;
  const Half r = half_of(2);
  const int w = r.w, h = r.h;
  int* vp = reinterpret_cast<int*>(va(0x14054de30));
  memcpy(vp, &r, sizeof r);
  static bool logged = false;
  if (!logged) {
    logged = true;
    logf("pip viewport %dx%d (virtual %dx%d, render %u/%u)", w, h, vid_w(), vid_h(), at<unsigned>(0x141888670),
         at<unsigned>(0x141888678));
  }
}

using CalcFovTan_t = void (*)(float fov, float aspect, float* tx, float* ty);
// ---- Player 2's zoom ----
// Same math as the game's own CG_GetViewFov (0x140069e60) and ADS zoom fraction (0x140071a60), with player 2's weapon
// and aiming state. The server's ADS fraction changes at 20 Hz, so it is interpolated between updates.
float g_aspect = 16.f / 9.f;  // player 1's full-screen aspect, captured in hook_calc_fov
float p2_ads() { return g_local && at<uintptr_t>(0x141140c30) ? g_adsNow : 0.f; }  // smoothed with the eye
float g_zoomPart = 0.f;  // how far the scope is up: 0..1
float p2_base_fov() {
  const float game = at<float>(at<uintptr_t>(0x14062ce60) + 0x10);  // cg_fov
  if (g_fx.fov < 1.f) return game;
  const float k = g_fx.fovMs > 0 ? float(at<int>(0x14052a074) - g_fx.fovStart) / float(g_fx.fovMs) : 1.f;
  return k >= 1.f ? g_fx.fov : g_fx.fovFrom + (g_fx.fov - g_fx.fovFrom) * (k > 0.f ? k : 0.f);
}
float p2_fov() {
  float fov = g_fx.fovNow = p2_base_fov();
  g_p2LookZoom = 1.f;
  // Behind a mounted gun or a hacked turret: the gun's own view, and a closer one while aiming (0x1400696c8).
  if (const uintptr_t me = g_local && at<uintptr_t>(0x141140c30) ? at<uintptr_t>(0x141140c30) + 0xb0d8 : 0; me) {
    const uint32_t gun = reinterpret_cast<uint32_t(__fastcall*)(uintptr_t)>(va(0x140072200))(me) & 0xff;
    const uintptr_t def = gun ? at<uintptr_t>(0x1404e8e60 + uintptr_t(gun) * 8) : 0;
    // the AC-130: the left stick zooms, forward for closer, between the gun's two limits (0x140069700)
    static float view = 0.f;
    static int frame = -1;
    if (def && at<int>(def + 0x580) == 2 && at<float>(def + 0x8b8) > 1.f) {
      const float closest = at<float>(def + 0x8b4), widest = at<float>(def + 0x8b8);
      if (view < 1.f) view = widest;
      if (frame != g_frame) view -= float(at<int>(0x14052a070)) * 0.001f * float(g_inLast.forward) / 127.f * at<float>(def + 0x8b0);
      frame = g_frame;
      view = view < closest ? closest : view > widest ? widest : view;
      if (g_fx.fovNow > 1.f) g_p2LookZoom = view / g_fx.fovNow;
      return view * at<float>(at<uintptr_t>(0x14062ce78) + 0x10) * at<float>(at<uintptr_t>(0x14062ce90) + 0x10);
    }
    view = 0.f;
    if (def && at<int>(def + 0x580) != 2 && at<float>(def + 0x8a8) > 1.f) {
      const float ads = p2_ads(), wide = at<float>(def + 0x8a8), close = at<float>(def + 0x8ac);
      const float view = close > 1.f ? wide * (1.f - ads) + close * ads : wide;
      if (g_fx.fovNow > 1.f) g_p2LookZoom = view / g_fx.fovNow;
      return view * at<float>(at<uintptr_t>(0x14062ce78) + 0x10) * at<float>(at<uintptr_t>(0x14062ce90) + 0x10);
    }
  }
  if (g_fx.turretFov > 1.f && at<uintptr_t>(0x141140c30) && (at<uint32_t>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0xac) & 0x1800))
    return g_fx.turretFov * at<float>(at<uintptr_t>(0x14062ce78) + 0x10) * at<float>(at<uintptr_t>(0x14062ce90) + 0x10);
  if (g_p2Remote) {  // the missile camera uses the zoom of the control unit in hand
    const uintptr_t rps = at<uintptr_t>(0x141140c30) + 0xb0d8;
    const uint32_t rw = at<uint32_t>(rps + 0x330);
    if (at<uint32_t>(rps + 0x10) & 2)  // in the missile: missileRemoteFOV
      return at<float>(at<uintptr_t>(0x1406401b0) + 0x10) * at<float>(at<uintptr_t>(0x14062ce78) + 0x10) * at<float>(at<uintptr_t>(0x14062ce90) + 0x10);
    const float z = (rw & 0xff) && (at<uint32_t>(rps + 0x14) & 4)
                        ? reinterpret_cast<float(__fastcall*)(uint64_t, uint8_t)>(va(0x140022630))(rw, 0) : 0.f;
    return (z > 1.f ? z : fov) * at<float>(at<uintptr_t>(0x14062ce78) + 0x10) * at<float>(at<uintptr_t>(0x14062ce90) + 0x10);
  }
  // not where the mission or a mounted gun has a view of its own; 65 from the mission is the normal view again
  if ((g_fx.fov < 1.f || g_fx.fov == 65.f) && fov == 65.f) fov = float(g_fov[1]);
  if (g_local && at<int>(0x142530ac8) == 4 && at<uintptr_t>(0x141140c30)) {
    const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
    const uint32_t w = at<uint32_t>(ps + ((at<uint8_t>(ps + 0x334) & 2) ? 0x324 : 0x330));
    const uint8_t alt = (at<uint32_t>(ps + 0x334) >> 15) & 1;
    typedef char(__fastcall * CanAim_t)(uint64_t, uint8_t);
    typedef float(__fastcall * ZoomFov_t)(uint64_t, uint8_t);
    typedef void(__fastcall * ZoomFrac_t)(uint64_t, uint8_t, float*, float*);
    static float last = 0.f;
    static bool in = true;
    const float ads = p2_ads();
    g_zoomPart = 0.f;
    if (ads > last) in = true;
    if (ads < last) in = false;
    last = ads;
    if ((w & 0xff) && at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8) && ads > 0.f && at<int>(ps + 0x160) > 0 &&
        !(at<uint32_t>(ps + 0xac) & 0x1800) && reinterpret_cast<CanAim_t>(va(0x140027ae0))(w, alt)) {
      const float zoom = reinterpret_cast<ZoomFov_t>(va(0x140022630))(w, alt);
      float fIn[4] = {}, fOut[4] = {};
      reinterpret_cast<ZoomFrac_t>(va(0x140024620))(w, alt, fIn, fOut);
      const float part = in ? fIn[0] : fOut[0];
      float k = ads >= 1.f ? 1.f : part > 0.f ? (ads - (1.f - part)) / part : 0.f;
      k = k < 0.f ? 0.f : k > 1.f ? 1.f : k;
      g_zoomPart = k;
      if (zoom > 1.f) fov = fov * (1.f - k) + (zoom < fov ? zoom : fov) * k;
    }
  }
  if (g_fx.fovNow > 1.f) g_p2LookZoom = fov / g_fx.fovNow;
  return fov * at<float>(at<uintptr_t>(0x14062ce78) + 0x10) * at<float>(at<uintptr_t>(0x14062ce90) + 0x10);
}

void hook_pip_fov(float fov, float aspect, float* tx, float* ty) {  // 0x1400546a6: player 2's own zoom
  if (!g_split) {
    reinterpret_cast<CalcFovTan_t>(va(0x1402bbf30))(fov, aspect, tx, ty);
    return;
  }
  if (g_camTest) {
    *tx = at<float>(0x140534e58);
    *ty = at<float>(0x140534e5c);
    g_p2TanX = *tx, g_p2TanY = *ty;
    return;
  } else {
    float unused;
    reinterpret_cast<CalcFovTan_t>(va(0x1402bbf30))(p2_fov(), g_aspect, tx, &unused);
  }
  half_view(half_of(2), tx, ty);
  g_p2TanY = *ty;
  g_p2TanX = *tx;
}

// ---- Milestone 6: player 2's gun (static model, report 09 option A) ----
// The gun's own model is created as a private DObj (our memory, not the engine's pool) and added to the extra camera's
// scene as a view model after the scene was cut to player 2's view, so only player 2's half draws it.
struct DObjModel {
  void* model;
  uint16_t boneName;
  uint8_t ignoreCollision;
  uint8_t pad[5];
};
typedef void(__fastcall* DObjCreate_t)(const DObjModel* models, uint32_t count, void* animTree, void* objOut, uint16_t entnumPlus1);
typedef void(__fastcall* DObjFree_t)(void* obj);
typedef void(__fastcall* AddViewDObj_t)(void* obj, void* pose, uint32_t key, uint32_t fx, const float* light, float t, int mark);
alignas(16) uint8_t g_p2Obj[0xb0];
alignas(16) uint8_t g_p2Pose[0x70];
void* g_p2Model = nullptr;
int g_p2LastTime = 0;
float g_gunF = 27.f, g_gunR = 10.f, g_gunU = -6.f, g_gunAdsF = 14.f, g_gunAdsU = -4.1f, g_gunAdsR = 0.f;  // tune with "!gunpos F R U adsF adsU adsR"
bool g_showGun = true;  // "!gun 0|1"

uint32_t g_p2ModelWeapon = 0;
// The gun and its attachments as DObj models, like CG_ChangeViewmodelDobj (0x140073cf0): optic in weapon bits 12-14
// (its reticle in 21-23), underbarrel in 15-16, others in 17-20. Returns the number of models.
int p2_gun_models(uint32_t w, void* gun, DObjModel* out, bool hybrid) {
  int n = 0;
  auto add = [&](void* m) {
    if (m && n < 10) out[n++] = DObjModel{m, 0, 0, {}};
  };
  add(gun);
  const uintptr_t wc = at<uintptr_t>(0x1404e86e0 + (w & 0xff) * 8);
  if (!wc) return n;
  const uint32_t camo = (w >> 8) & 0xf;
  auto raw = [](uintptr_t p) { return p ? *reinterpret_cast<uintptr_t*>(p) : 0; };
  auto attachment = [&](uint32_t listOff, uint32_t i) { const uintptr_t l = raw(wc + listOff); return l ? raw(l + i * 8) : 0; };
  auto view_model = [&](uintptr_t a) { const uintptr_t l = a ? raw(a + 0x28) : 0; return l ? raw(l + camo * 8) : 0; };
  if (const uint32_t s = (w >> 12) & 7) {
    const uintptr_t a = attachment(0x20, s - 1);
    if (const uintptr_t m = view_model(a)) {
      add(reinterpret_cast<void*>(m));
      if (const uintptr_t r = hybrid ? 0 : raw(a + 0x30)) add(reinterpret_cast<void*>(raw(r + ((w >> 21) & 7) * 8)));
    }
  }
  if (const uint32_t u = (w >> 15) & 3) add(reinterpret_cast<void*>(view_model(attachment(0x28, u - 1))));
  for (uint32_t i = 0; i < 4; i++)
    if ((w >> 17) & (1u << i)) add(reinterpret_cast<void*>(view_model(attachment(0x30, i))));
  return n;
}

// Parts that come and go (0x1400731c0): the rocket of a launcher (gone once fired, back during the reload) and the knife
// in the left hand while stabbing.
void p2_loose_parts(uintptr_t ps, uintptr_t wd, uint32_t w, void** rocket, void** knife) {
  *rocket = *knife = nullptr;
  if (void* m = at<void*>(wd + 0x300)) {
    const uint8_t alt = (at<uint32_t>(ps + 0x334) >> 15) & 1;
    const int key = reinterpret_cast<int(__fastcall*)(uint32_t, uint8_t)>(va(0x14001f7e0))(w, alt);
    bool loaded = false;
    for (int i = 0; i < 15; i++)
      if (at<int>(ps + 0x3cc + i * 0xc) == key) loaded = at<int>(ps + 0x3cc + i * 0xc + 4) != 0;
    const int state = at<int>(ps + 0x20c);
    if (!loaded && state >= 8 && state <= 12)
      loaded = reinterpret_cast<int(__fastcall*)(uint32_t, uint8_t, uint8_t)>(va(0x140029ab0))(w, alt, 0) - at<int>(ps + 0x200) > at<int>(wd + 0x3c8);
    if (loaded) *rocket = m;
  }
  const uint32_t anim = (at<uint32_t>(ps + 0x1fc) & ~0x200u) - 8;
  if (anim < 2) *knife = at<void*>(wd + 0x308);
}
void *g_p2Rocket = nullptr, *g_p2Knife = nullptr;

// ---- Animated hands and gun ----
// Player 2's own copy of the game's view weapon: hands + gun + attachments with an animation tree built from the
// weapon's animations (like 0x140073cf0), driven by the game's own function (0x140075b40), which takes a playerState.
// That function also reads a few player 1 globals; player 2's values are put there for the length of the call only.
bool g_gunAnim = true;                    // "!gunanim 0": static gun only
alignas(16) uint8_t g_p2Anims[0xe00];     // weapon info block (0x140539ec0 layout; animations at +0x28)
void* g_p2Tree = nullptr;
void* g_p2Hands = nullptr;                // hands model the current gun was built with
int g_p2AnimState = -1;                   // hand block +0x18: last weapon animation
uint32_t g_p2LastWeapon = 0;              // 0x140539eb0: weapon of the last animation
typedef void(__fastcall* SetAnim_t)(void* obj, uint32_t anim, float weight, float time, float rate, int, int, int);

extern bool g_motionOn;
// The second gun when player 2 carries two of a kind.
struct LeftGun {
  alignas(16) uint8_t obj[0xb0] = {};
  alignas(16) uint8_t pose[0x70] = {};
  void* tree = nullptr;
  int animState = -1;
  bool made = false;
} g_left;
bool g_p2AltAnims = false, g_p2Thrown = false, g_p2Hybrid = false;

void p2_gun_forget() {  // level change: the engine dropped the memory, do not free it
  g_left = LeftGun{};
  memset(g_p2Obj, 0, sizeof g_p2Obj);
  g_p2Model = nullptr;
  g_p2Tree = nullptr;
  g_motionOn = false;
}
void p2_gun_free() {
  if (g_p2Model) reinterpret_cast<DObjFree_t>(va(0x1402f4540))(g_p2Obj);
  if (g_p2Tree) reinterpret_cast<void(__fastcall*)(void*)>(va(0x14023f2e0))(g_p2Tree);
  if (g_left.made) reinterpret_cast<DObjFree_t>(va(0x1402f4540))(g_left.obj);
  if (g_left.tree) reinterpret_cast<void(__fastcall*)(void*)>(va(0x14023f2e0))(g_left.tree);
  p2_gun_forget();
}
// Hands for the view weapon, or null when this weapon has no animations (then the static gun is used).
void* p2_hands(uintptr_t wd, uint32_t w) {
  const uintptr_t wc = at<uintptr_t>(0x1404e86e0 + (w & 0xff) * 8);
  if (!g_gunAnim || !wc) return nullptr;
  const uintptr_t names = *reinterpret_cast<uintptr_t*>(wc + 0x38);
  const char* idle = names ? *reinterpret_cast<const char**>(names + 8) : nullptr;
  if (!idle || !*idle) return nullptr;
  // the mission's hands for player 2 (playerState +0x108: number of the model), else player 1's, else the weapon's
  const int own = at<uintptr_t>(0x141140c30) ? at<int>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x108) : 0;
  if (own > 0) {
    const char* name = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(own + 0x88f);
    if (name && *name)
      if (void* h = reinterpret_cast<void*(__fastcall*)(const char*)>(va(0x1401c6e30))(name)) return h;
  }
  if (void* h = at<void*>(0x140539ec0)) return h;
  return *reinterpret_cast<void**>(wd + 0x10);
}
void p2_gun_start_anims(uint32_t w, void* obj, void* tree) {
  auto set = reinterpret_cast<SetAnim_t>(va(0x1402fd420));
  reinterpret_cast<void(__fastcall*)(void*, int, int)>(va(0x1402fa810))(tree, 0, 0);
  set(obj, 0, 1.f, 0.f, 1.f, 0, 1, 0);
  set(obj, 1, 1.f, 0.f, 1.f, 0, 1, 0);
  const uintptr_t anims = *reinterpret_cast<uintptr_t*>(tree);
  if (*reinterpret_cast<uintptr_t*>(anims + 0x290) != *reinterpret_cast<uintptr_t*>(anims + 0x20)) {
    set(obj, 0x28, 1.f, 0.f, 0.f, 0, 1, 0);
    reinterpret_cast<void(__fastcall*)(void*, uint32_t, float)>(va(0x1402fd920))(tree, 0x28, 1.f);
  }
  g_p2AnimState = -1;
  g_p2LastWeapon = w;
}
// Sounds marked in the hands animation (reload, bolt, weapon switch, knife): the game plays them for player 1 in
// 0x1400731c0, right after advancing the animation. Same for player 2, from player 2's position.
bool g_logNotes = false;
void p2_anim_sounds(uintptr_t ps) {
  struct Note { const char* name; uintptr_t pad; };
  const Note* notes = nullptr;
  const int n = reinterpret_cast<int(__fastcall*)(const Note**)>(va(0x1402f9100))(&notes);
  if (n <= 0 || !notes) return;
  const uint32_t w = at<uint32_t>(ps + ((at<uint8_t>(ps + 0x334) & 2) ? 0x324 : 0x330));
  const uint8_t alt = (at<uint32_t>(ps + 0x334) >> 15) & 1;
  const uintptr_t wd = at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8);
  if (!(w & 0xff) || !wd) return;
  using Table_t = char(__fastcall*)(uint32_t, uint8_t, const uint16_t**, const uint16_t**);
  using FindString_t = uint32_t(__fastcall*)(const char*);
  using String_t = const char*(__fastcall*)(uint32_t);
  using FindAlias_t = void*(__fastcall*)(const char*);
  using Play_t = int(__fastcall*)(void* alias, int ent, const float* origin, int, int);
  const uint16_t *marks = nullptr, *sounds = nullptr;
  if (!reinterpret_cast<Table_t>(va(0x140026380))(w, alt, &marks, &sounds)) {
    marks = *reinterpret_cast<const uint16_t**>(wd + 0x30);
    sounds = *reinterpret_cast<const uint16_t**>(wd + 0x38);
  }
  if (!marks || !sounds || (g_sndTest & 4)) return;
  for (int i = 0; i < n; i++) {
    if (!notes[i].name) continue;
    const uint32_t id = reinterpret_cast<FindString_t>(va(0x140255ab0))(notes[i].name);
    for (int k = 0; id && k < 24 && marks[k]; k++) {
      if (marks[k] != id || !sounds[k]) continue;
      const char* name = reinterpret_cast<String_t>(va(0x140255a60))(sounds[k]);
      void* alias = name ? reinterpret_cast<FindAlias_t>(va(0x1402bff70))(name) : nullptr;
      if (g_logNotes) logf("p2 anim sound: %s -> %s%s", notes[i].name, name ? name : "?", alias ? "" : " (not loaded)");
      if (alias) reinterpret_cast<Play_t>(va(0x140273fd0))(alias, 1, reinterpret_cast<const float*>(ps + 0x1c), 0, 1);
    }
  }
}

void p2_gun_animate(uintptr_t ps) {
  static uint8_t savedPs[0x400], savedHand[0x40];
  uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
  uint8_t* hand = reinterpret_cast<uint8_t*>(va(0x14054e0c0));
  memcpy(savedPs, cgPs, sizeof savedPs);
  memcpy(savedHand, hand, sizeof savedHand);
  const uint32_t savedWeapon = at<uint32_t>(0x140539eb0);
  memcpy(cgPs, reinterpret_cast<void*>(ps), sizeof savedPs);
  *reinterpret_cast<float*>(cgPs + 0x338) = p2_ads();  // the aiming pose follows this: smooth, not 20 Hz
  memset(hand, 0, sizeof savedHand);
  *reinterpret_cast<void**>(hand) = g_p2Obj;
  *reinterpret_cast<void**>(hand + 8) = g_p2Tree;
  *reinterpret_cast<int*>(hand + 0x18) = g_p2AnimState;
  if (g_left.made) {
    *reinterpret_cast<void**>(hand + 0x20) = g_left.obj;
    *reinterpret_cast<void**>(hand + 0x28) = g_left.tree;
    *reinterpret_cast<int*>(hand + 0x38) = g_left.animState;
  }
  at<uint32_t>(0x140539eb0) = g_p2LastWeapon;
  reinterpret_cast<void(__fastcall*)(int, uintptr_t, int)>(va(0x140075b40))(0, reinterpret_cast<uintptr_t>(cgPs), 0);
  if (g_left.made) {
    at<uint32_t>(0x140539eb0) = g_p2LastWeapon;
    reinterpret_cast<void(__fastcall*)(int, uintptr_t, int)>(va(0x140075b40))(0, reinterpret_cast<uintptr_t>(cgPs), 1);
    g_left.animState = *reinterpret_cast<int*>(hand + 0x38);
  }
  g_p2AnimState = *reinterpret_cast<int*>(hand + 0x18);
  g_p2LastWeapon = at<uint32_t>(0x140539eb0);
  at<uint32_t>(0x140539eb0) = savedWeapon;
  memcpy(hand, savedHand, sizeof savedHand);
  memcpy(cgPs, savedPs, sizeof savedPs);
  reinterpret_cast<void(__fastcall*)(void*, float, int)>(va(0x1402f93f0))(g_p2Obj, at<int>(0x14052a070) * 0.001f, 1);
  p2_anim_sounds(ps);
  reinterpret_cast<void(__fastcall*)(void*)>(va(0x1402f8610))(g_p2Obj);  // pose again this frame
  if (g_left.made) {
    reinterpret_cast<void(__fastcall*)(void*, float, int)>(va(0x1402f93f0))(g_left.obj, at<int>(0x14052a070) * 0.001f, 1);
    p2_anim_sounds(ps);
    reinterpret_cast<void(__fastcall*)(void*)>(va(0x1402f8610))(g_left.obj);
  }
}

// ---- Player 2's weapon motion: idle "breathing", lag when turning, walking bob, crouch tilt ----
// The game's own code (BG weapon position, 0x14002c990) with player 2's state. Its input block, as CG_AddViewWeapon
// 0x14006e990 fills it for player 1:
struct alignas(16) WeaponMotion {
  uintptr_t ps;
  float speed, dt;     // +0x08 horizontal speed, +0x0c frame time in seconds
  float idle;          // +0x10 idle amount, eased between stances
  int time;            // +0x14
  int damageTime;      // +0x18
  float damage[2];     // +0x1c
  float rot[3];        // +0x24 movement tilt
  float move[3];       // +0x30 movement offset
  float kick[3];       // +0x3c recoil angles
  float kickVel[3];    // +0x48
  float swayAng[3];    // +0x54 lag when turning
  float swayPos[3];    // +0x60
  float lastView[3];   // +0x6c
  float bob[3];        // +0x78 output
  int shockStart, shockLen, shockFade;  // +0x84 shell shock
};
static_assert(sizeof(WeaponMotion) == 0x90 && offsetof(WeaponMotion, lastView) == 0x6c, "layout of the game's block");
WeaponMotion g_motion{};
bool g_motionOn = false;
float* const g_gunKickVel = g_motion.kickVel;
int g_idleTime = 0;
float g_motionIdle = 1.f;  // idle amount after the last frame
bool g_sway = true;  // "!sway 0|1"

// Turns view angles + eye into the gun's angles and position. ps: player 2's playerState.
void p2_weapon_motion(uintptr_t ps, uint32_t w, const float eye[3], const float ang[3], float gunPos[3], float gunAng[3]) {
  const uintptr_t cps = p2_smooth_ps(ps);
  WeaponMotion& m = g_motion;
  if (!g_motionOn) {
    m = WeaponMotion{};
    m.idle = 1.f;
    memcpy(m.lastView, g_rawAng, sizeof m.lastView);
    g_motionOn = true;
  }
  m.ps = cps;
  m.dt = at<int>(0x14052a070) * 0.001f;
  m.time = at<int>(0x14052a074);
  m.speed = reinterpret_cast<float(__fastcall*)(uintptr_t, int)>(va(0x1400106d0))(cps, m.time);
  m.shockFade = 3000;
  p2_stun(ps, nullptr, &m.shockFade);
  m.damageTime = g_hitTime;
  m.damage[0] = g_hitPitch;
  m.damage[1] = g_hitRoll;
  reinterpret_cast<void(__fastcall*)(uintptr_t, float, int*)>(va(0x140018a50))(cps, m.dt, &g_idleTime);
  *reinterpret_cast<int*>(cps + 0x494) = g_idleTime;
  float off[4] = {}, rot[4] = {}, sway[9], view[9], gun[9];
  reinterpret_cast<void(__fastcall*)(WeaponMotion*, float*, float*)>(va(0x14002c990))(&m, off, rot);
  g_motionIdle = m.idle;
  auto axis = reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0));
  if (!reinterpret_cast<bool(__fastcall*)(uint32_t, uint8_t)>(va(0x140027ae0))(w, (at<uint32_t>(ps + 0x334) >> 15) & 1))
    for (int i = 0; i < 3; i++) rot[i] -= g_kick[3 + i];  // as in 0x14006fd70: guns without sights do not follow the kick
  axis(rot, sway);
  axis(ang, view);
  for (int r = 0; r < 3; r++)
    for (int c = 0; c < 3; c++) gun[r * 3 + c] = sway[r * 3] * view[c] + sway[r * 3 + 1] * view[3 + c] + sway[r * 3 + 2] * view[6 + c];
  reinterpret_cast<void(__fastcall*)(const float*, float*)>(va(0x1402b7970))(gun, gunAng);
  for (int i = 0; i < 3; i++) gunPos[i] = eye[i] + off[0] * view[i] + off[1] * view[3 + i] + off[2] * view[6 + i];
  gunPos[2] += p2_land_dip() * at<float>(0x1403e524c);  // the gun dips further than the view
  // While aiming down sights shots follow the gun, not the view (scopes drawn as an overlay move the view instead).
  const uint8_t alt = (at<uint32_t>(ps + 0x334) >> 15) & 1;
  const bool sights = p2_ads() > 0.f && reinterpret_cast<bool(__fastcall*)(uint32_t, uint8_t)>(va(0x140027ae0))(w, alt) &&
                      !*reinterpret_cast<int*>(reinterpret_cast<uintptr_t(__fastcall*)(uint32_t, uint8_t)>(va(0x1400264c0))(w, alt) + 0x20);
  for (int i = 0; i < 2; i++) g_p2.gunOff[i] = g_viewBob[i] + (sights ? norm180(gunAng[i] - ang[i]) : 0.f);
}

// The hands animations carry a camera bone (tag_camera) that moves the view: the knife lunge, some reloads. The game
// moves player 1's camera with it (0x14006b786). Same for player 2: the bone's place relative to the gun is taken when
// the gun is posed and applied to the camera on the next frame.
float g_camAxis[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, g_camPos[3] = {};
bool g_camMove = false;

void p2_read_camera_bone(const float gunPos[3], const float gunAxis[9]) {
  if (!g_p2Tree) return;
  float ax[9], org[3];
  using TagMatrix_t = int(__fastcall*)(void* pose, void* obj, uint32_t tag, float* axis, float* origin);
  if (!reinterpret_cast<TagMatrix_t>(va(0x140040200))(g_p2Pose, g_p2Obj, at<uint16_t>(0x1413b8362), ax, org)) return;
  for (int r = 0; r < 3; r++) {
    g_camPos[r] = 0;
    for (int k = 0; k < 3; k++) g_camPos[r] += (org[k] - gunPos[k]) * gunAxis[r * 3 + k];
    for (int c = 0; c < 3; c++)
      g_camAxis[r * 3 + c] = ax[r * 3] * gunAxis[c * 3] + ax[r * 3 + 1] * gunAxis[c * 3 + 1] + ax[r * 3 + 2] * gunAxis[c * 3 + 2];
  }
  g_camMove = true;
}

// Muzzle flash in player 2's own view: the weapon's first-person flash effect at the muzzle of their gun. The game
// plays it for player 1 only, on player 1's gun (0x14006e040).
int g_p2Shot[2] = {};   // shots since the gun was last drawn, right and left gun (counted in hook_flash_sound)
int g_p2Brass[2] = {};  // casings thrown out by the bolt or pump (hook_brass)
void p2_shots_forget() { g_p2Shot[0] = g_p2Shot[1] = g_p2Brass[0] = g_p2Brass[1] = 0; }
bool g_logFlash = false;
int g_flashKind = 1;  // "!flash KIND [MASK]": 0 off, 1 first-person effect, 2 world effect
int g_flashMask = 4;  // cameras that see it, one bit each: the extra camera (player 2) is number 2 (0x14050bde4)
void p2_muzzle_flash(uintptr_t ps, uint32_t w) {
  const uint8_t alt = (at<uint32_t>(ps + 0x334) >> 15) & 1;
  using TagMatrix_t = int(__fastcall*)(void* pose, void* obj, uint32_t tag, float* axis, float* origin);
  using PlayFx_t = void(__fastcall*)(int clientMask, void* fx, int time, const float* origin, const float* axis);
  using Effect_t = void*(__fastcall*)(uint32_t, uint8_t);
  for (int hand = 0; hand < 2; hand++) {
    const bool left = hand == 1 && g_left.made;
    void *obj = left ? static_cast<void*>(g_left.obj) : g_p2Obj, *pose = left ? static_cast<void*>(g_left.pose) : g_p2Pose;
    float axis[9], org[3];
    if (g_p2Shot[hand] && g_flashKind) {
      // the weapon's first-person flash, or the one other characters show
      void* fx = reinterpret_cast<Effect_t>(va(g_flashKind == 1 ? 0x14002ab60 : 0x14002bdb0))(w, alt);
      const uint32_t tag = reinterpret_cast<uint16_t(__fastcall*)(uint32_t, uint8_t)>(va(0x140026f00))(w, alt);
      const bool found = fx && reinterpret_cast<TagMatrix_t>(va(0x140040200))(pose, obj, tag, axis, org);
      if (g_logFlash) logf("p2 flash: hand %d effect %s, muzzle %s", hand, fx ? "yes" : "none", found ? "found" : "missing");
      if (found) reinterpret_cast<PlayFx_t>(va(0x1400d9e40))(g_flashMask, fx, at<int>(0x14062ca40), org, axis);
    }
    // the casing: with the shot, or with the bolt for guns worked by hand (0x140070d20, 0x140070b40)
    const bool bolt = reinterpret_cast<uint8_t(__fastcall*)(uint32_t, uint8_t)>(va(0x140027c80))(w, alt) != 0;
    if ((g_p2Shot[hand] && !bolt) || g_p2Brass[hand]) {
      void* fx = at<uint8_t>(at<uintptr_t>(0x14062cde0) + 0x10) ? reinterpret_cast<Effect_t>(va(0x14002ac80))(w, alt) : nullptr;
      const bool found = fx && reinterpret_cast<TagMatrix_t>(va(0x140040200))(pose, obj, at<uint16_t>(0x1413b8340), axis, org);  // tag_brass
      if (g_logFlash) logf("p2 casing: hand %d effect %s, place %s", hand, fx ? "yes" : "none", found ? "found" : "missing");
      if (found) reinterpret_cast<PlayFx_t>(va(0x1400d9e40))(g_flashMask, fx, at<int>(0x14062ca40), org, axis);
    }
  }
  p2_shots_forget();
}
bool is_p2_cent(const uint8_t* c);
// The casing of a gun worked by hand, some time after the shot.
void __fastcall hook_brass(int lc, uint8_t* es, uint32_t ev, uint8_t alt) {  // 0x1400431e1
  if (is_p2_cent(es - 0xdc)) g_p2Brass[reinterpret_cast<int64_t(__fastcall*)(uint32_t)>(va(0x140025920))(ev) == 1]++;
  reinterpret_cast<void(__fastcall*)(int, uint8_t*, uint32_t, uint8_t)>(va(0x140070b40))(lc, es, ev, alt);
}

void p2_add_weapon() {
  static int level = -1;  // new with every map and restart: the game has dropped the old models
  if (const int id = at<int>(0x14252b5c4); id != level) {
    level = id;
    p2_gun_forget();
  }
  if (g_p2Remote) {
    g_camMove = false;
    return;
  }
  g_p2.gunOff[0] = g_p2.gunOff[1] = 0.f;
  g_camMove = false;
  if (!g_local || at<int>(0x142530ac8) != 4 || !at<uintptr_t>(0x141140c30) || g_fx.hideGun) return;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  const int now = at<int>(0x14052a074);
  if (now < g_p2LastTime) {  // new level: the engine dropped its model memory; forget ours without freeing
    p2_gun_forget();
  }
  g_p2LastTime = now;
  const int pm = at<int>(ps + 4);
  if (pm == 2 || pm == 3 || pm >= 6 || at<int>(ps + 0x160) <= 0 || (at<uint32_t>(ps + 0xac) & 0x201800)) return;
  const uint32_t w = at<uint32_t>(ps + ((at<uint8_t>(ps + 0x334) & 2) ? 0x324 : 0x330));  // a grenade while throwing one
  if (!(w & 0xff)) return;
  const uintptr_t wd = at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8);
  if (!wd) return;
  void* model = nullptr;
  if (uintptr_t a = at<uintptr_t>(wd + 0x08)) model = at<void*>(a + ((w >> 8) & 0xf) * 8);
  if (!model)
    if (uintptr_t a = at<uintptr_t>(wd + 0x2f0)) model = at<void*>(a + ((w >> 8) & 0xf) * 8);
  if (!model) return;
  // Rebuild on a weapon change, and when the hands turn up later (just after a level start they are not loaded yet).
  void* hands = p2_hands(wd, w);
  void *rocket, *knife;
  p2_loose_parts(ps, wd, w, &rocket, &knife);
  const bool altMode = at<uint32_t>(ps + 0x334) & 0x8000, hybrid = at<uint32_t>(ps + 0x10) & 0x400;
  const int slot = weapon_slot(ps, int(w));
  const bool two = slot >= 0 && at<uint8_t>(ps + 0x270 + slot * 0xc + 1) && hands && g_gunAnim;
  const bool other = model != g_p2Model || w != g_p2ModelWeapon || (g_p2Tree && !g_gunAnim) || (hands && hands != g_p2Hands) ||
                     altMode != g_p2AltAnims || two != g_left.made;
  bool thrown = false;  // a grenade that has left the hand (0x1400731c0)
  if (const int st = at<int>(ps + 0x20c); (st == 6 || st == 0x13) && reinterpret_cast<int(__fastcall*)(uint32_t, uint8_t)>(va(0x140026f30))(w, 0) == 2) {
    int fireTime = 0, fireDelay = 0;
    reinterpret_cast<void(__fastcall*)(uint32_t, uint8_t, uint8_t, int*, int*)>(va(0x1400252f0))(w, 0, 0, &fireTime, &fireDelay);
    thrown = fireDelay < fireTime && at<int>(ps + 0x204) == 0;
  }
  if (other || rocket != g_p2Rocket || knife != g_p2Knife || thrown != g_p2Thrown || hybrid != g_p2Hybrid) {
    if (other) p2_gun_free();
    else reinterpret_cast<DObjFree_t>(va(0x1402f4540))(g_p2Obj);  // only the parts change: the animations go on
    DObjModel m[12];
    int n = 0;
    if (hands && !other && g_p2Tree) {
      m[n++] = DObjModel{hands, 0, 0, {}};
    } else if (hands) {
      memset(g_p2Anims, 0, sizeof g_p2Anims);
      reinterpret_cast<void(__fastcall*)(uint64_t, void*)>(va(0x1400701e0))(w, g_p2Anims);
      // animations: one gun +0x28, its second mode +0x2e0, two guns +0x598 (right) and +0x850 (left)
      auto tree = [](int at0) -> void* {
        return reinterpret_cast<void*(__fastcall*)(void*)>(va(0x14023f2d0))(g_p2Anims + at0);
      };
      g_p2Tree = tree(two ? 0x598 : altMode ? 0x2e0 : 0x28);
      if (two) g_left.tree = tree(0x850);
      m[n++] = DObjModel{hands, 0, 0, {}};
    }
    const int gun = n;
    if (!thrown || !g_p2Tree) n += p2_gun_models(w, model, m + n, hybrid);
    if (rocket && n < 12) m[n++] = DObjModel{rocket, at<uint16_t>(0x1413b8344), 0, {}};  // tag_clip
    if (knife && g_p2Tree && n < 12) m[n++] = DObjModel{knife, at<uint16_t>(two ? 0x1413b8366 : 0x1413b8364), 0, {}};  // tag_weapon_left, or right with two guns
    if (g_p2Tree && n > gun) m[gun].boneName = at<uint16_t>(0x1413b835e);  // tag_weapon
    reinterpret_cast<DObjCreate_t>(va(0x1402f4080))(m, n, g_p2Tree, g_p2Obj, 0);
    if (g_p2Tree && other) p2_gun_start_anims(w, g_p2Obj, g_p2Tree);
    if (g_left.tree && !g_left.made) {
      reinterpret_cast<DObjCreate_t>(va(0x1402f4080))(m, n, g_left.tree, g_left.obj, 0);
      p2_gun_start_anims(w, g_left.obj, g_left.tree);
      g_left.made = true;
    }
    // hide the parts this weapon does not have (every attachment is built into the gun model)
    typedef void(__fastcall * HideTags_t)(void*, uint8_t, uint32_t);
    typedef void(__fastcall * HideParts_t)(uint32_t, void*, uint32_t);
    using Reticle_t = void(__fastcall*)(uint8_t, void*, uint8_t, uint8_t);  // which of a hybrid sight's reticles
    for (void* obj : {static_cast<void*>(g_p2Obj), static_cast<void*>(g_left.obj)}) {
      if (obj == g_left.obj && !g_left.made) break;
      if (!thrown) reinterpret_cast<HideTags_t>(va(0x14002a880))(obj, uint8_t(w), 0);
      if (!thrown) reinterpret_cast<HideParts_t>(va(0x140029cc0))(w, obj, 0);
      if (!thrown) reinterpret_cast<Reticle_t>(va(0x14002a0e0))(uint8_t(w), obj, altMode, hybrid);
    }
    g_p2AltAnims = altMode;
    g_p2Thrown = thrown;
    g_p2Hybrid = hybrid;
    g_p2Model = model;
    g_p2ModelWeapon = w;
    g_p2Hands = hands;
    g_p2Rocket = rocket;
    g_p2Knife = knife;
    logf("p2 gun model: weapon %x, %d models%s%s%s", w, n, g_p2Tree ? ", animated" : "", g_left.made ? ", two guns" : "", altMode ? ", second mode" : "");
  }
  if (g_p2Tree) p2_gun_animate(ps);
  float eye[3], ang[3], ax[9];
  if (!p2_eye(eye, ang)) return;
  ang[0] -= g_stunTurn[0];
  ang[1] -= g_stunTurn[1];
  const float ads = p2_ads();
  float gunPos[3], gunAng[3];
  memcpy(gunPos, eye, sizeof eye);
  memcpy(gunAng, ang, sizeof ang);
  g_p2.gunOff[0] = g_p2.gunOff[1] = 0.f;
  if (g_sway) p2_weapon_motion(ps, w, eye, ang, gunPos, gunAng);
  for (int i = 0; i < 3; i++) g_gunOffAll[i] = norm180(gunAng[i] - ang[i]);
  reinterpret_cast<AnglesToAxis_t>(va(0x1402bd1d0))(gunAng, ax);  // forward, left, up
  // the animations place the hands relative to the eye; the static gun needs an offset
  const float F = g_p2Tree ? 0.f : g_gunF + (g_gunAdsF - g_gunF) * ads;
  const float R = (g_p2Tree ? 0.f : g_gunR + (g_gunAdsR - g_gunR) * ads);
  const float U = (g_p2Tree ? 0.f : g_gunU + (g_gunAdsU - g_gunU) * ads);
  memcpy(g_p2Pose, reinterpret_cast<void*>(va(0x140546a08)), 0x70);
  float* o = reinterpret_cast<float*>(g_p2Pose + 0x18);
  float* pa = reinterpret_cast<float*>(g_p2Pose + 0x24);
  for (int i = 0; i < 3; i++) o[i] = gunPos[i] + ax[i] * F - ax[3 + i] * R + ax[6 + i] * U;
  pa[0] = gunAng[0];
  pa[1] = gunAng[1];
  pa[2] = gunAng[2];
  if (g_left.made) {  // apart, by the gun's own distance
    memcpy(g_left.pose, g_p2Pose, sizeof g_left.pose);
    float* l = reinterpret_cast<float*>(g_left.pose + 0x18);
    const float apart = at<float>(wd + 0x630);
    for (int i = 0; i < 3; i++) {
      l[i] += -ax[3 + i] * apart * at<float>(0x1403f3b20);
      o[i] += -ax[3 + i] * apart;
    }
  }
  p2_read_camera_bone(o, ax);
  // Behind a scope that fills the screen the gun and its flash are not shown (0x14006e990).
  const uintptr_t sight = reinterpret_cast<uintptr_t(__fastcall*)(uint32_t, uint8_t)>(va(0x1400264c0))(w, altMode);
  if (g_zoomPart > 0.f && sight && (*reinterpret_cast<uintptr_t*>(sight) || *reinterpret_cast<int*>(sight + 0x20))) {
    p2_shots_forget();
    return;
  }
  if (g_p2KnifeBlood) {
    g_p2KnifeBlood = false;
    using TagMatrix_t = int(__fastcall*)(void* pose, void* obj, uint32_t tag, float* axis, float* origin);
    using PlayFx_t = void(__fastcall*)(int clientMask, void* fx, int time, const float* origin, const float* axis);
    void* blood = at<void*>(at<uint8_t>(at<uintptr_t>(0x14062cf78) + 0x10) ? 0x1405134b8 : 0x1405134c0);
    float bax[9], borg[3];
    if (knife && blood && reinterpret_cast<TagMatrix_t>(va(0x140040200))(g_p2Pose, g_p2Obj, at<uint16_t>(0x1413b8358), bax, borg))
      reinterpret_cast<PlayFx_t>(va(0x1400d9e40))(4, blood, at<int>(0x14062ca40), borg, bax);
  }
  p2_muzzle_flash(ps, w);
  const uint32_t fx = at<uint8_t>(at<uintptr_t>(0x1406402f8) + 0x10) ? 3u : 0u;
  reinterpret_cast<AddViewDObj_t>(va(0x1401d62c0))(g_p2Obj, g_p2Pose, 0x7ff, fx, eye, 0.f, at<uint8_t>(wd + 0x995));
  if (g_left.made) reinterpret_cast<AddViewDObj_t>(va(0x1401d62c0))(g_left.obj, g_left.pose, 0x7fe, fx, eye, 0.f, at<uint8_t>(wd + 0x995));
}

// The camera sits inside the missile player 2 steers: its model is left out (of both views; its trail stays).
using AddDObj_t = void(__fastcall*)(uintptr_t obj, uintptr_t pose, uint32_t ent, uint32_t flags, float* light, float scale);
// The missile or drone player 2 looks out of.
#ifdef MW3SS_TEST
void near_log(uintptr_t obj, uintptr_t pose, uint32_t ent, uintptr_t from) {  // what is drawn close to the camera of a drone or missile
  if (!g_p2Remote) return;
  float d = 0;
  const float* o = reinterpret_cast<const float*>(pose + 0x18);
  for (int i = 0; i < 3; i++) d += (o[i] - g_ear2.pos[i]) * (o[i] - g_ear2.pos[i]);
  if (d > 1500.f * 1500.f) return;
  static uint32_t seen[64];
  static int n = 0;
  const uint32_t key = (ent & 0xffff) | uint32_t(from) << 16;
  for (int i = 0; i < n; i++)
    if (seen[i] == key) return;
  if (n < 64) seen[n++] = key;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  logf("near camera: ent %x from +%llx, %.0f away, type %d; looking from %x / %x", ent, (unsigned long long)from, sqrtf(d), *reinterpret_cast<int*>(pose + 0xe4) & 0xff, at<int>(ps + 0x19c), at<int>(ps + 0x44));
}
#endif
bool p2_inside(uint32_t ent) {
  if (!g_local || !g_split || !at<uintptr_t>(0x141140c30)) return false;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  ent &= 0xffff;
  return ((at<uint32_t>(ps + 0x10) & 2) && at<uint32_t>(ps + 0x44) == ent) || ((at<uint32_t>(ps + 0x14) & 4) && at<uint32_t>(ps + 0x19c) == ent);
}
void __fastcall hook_missile_model(uintptr_t obj, uintptr_t pose, uint32_t ent, uint32_t flags, float* light, float scale) {  // 0x140040b40
#ifdef MW3SS_TEST
  near_log(obj, pose, ent, reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - va(0));
#endif
  if (p2_inside(ent)) return;
  reinterpret_cast<AddDObj_t>(va(0x1401d5840))(obj, pose, ent, flags, light, scale);
}

// The gun player 2 sits at and looks out of, when it is one without a first-person model (cameras with a gun, 0x140072360).
int p2_camera_turret() {
  if (!g_local || !g_split || !at<uintptr_t>(0x141140c30)) return -1;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  const uint32_t ent = at<uint32_t>(ps + 0x180);
  if (!(at<uint32_t>(ps + 0xac) & 0x1800) || !at<int>(ps + 0x17c) || ent >= 0x7ff) return -1;
  const uint8_t w = at<uint8_t>(0x14054eb58 + uintptr_t(ent) * 0x1a8);
  const uintptr_t def = w ? at<uintptr_t>(0x1404e8e60 + uintptr_t(w) * 8) : 0;
  return def && (at<int>(def + 0x580) == 2 || (at<uint32_t>(ps + 0x10) & 8)) ? int(ent) : -1;  // 8: thermal camera
}
void __fastcall hook_turret_model(uintptr_t obj, uintptr_t pose, uint32_t ent, uint32_t flags, float* light, float scale) {  // 0x140041836
#ifdef MW3SS_TEST
  near_log(obj, pose, ent, reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - va(0));
#endif
  if (int(ent & 0xffff) == p2_camera_turret() || p2_inside(ent)) return;
  reinterpret_cast<AddDObj_t>(va(0x1401d5840))(obj, pose, ent, flags, light, scale);
}

void hook_pip_bodies(int lc, int flag) {  // 0x140054835: re-add player bodies, but not player 2's own
  if (g_camTest) return;  // clean comparison: no bodies, no gun
  auto orig = reinterpret_cast<IntIntFn_t>(va(0x140054de0));
  if (!g_split) {
    orig(lc, flag);
    return;
  }
  const uint8_t b = at<uint8_t>(0x14054ed34);
  if (!g_p2Remote) at<uint8_t>(0x14054ed34) = b & ~1;  // seen from outside through a drone or missile
  orig(lc, flag);
  at<uint8_t>(0x14054ed34) = b;
  if (g_showGun) p2_add_weapon();
}

#ifdef MW3SS_TEST
// "!speed 1": once a second how many pictures there were and what took the time, in ms
struct Speed {
  bool on = false;
  int n = 0;
  double since = 0, last = 0, worst = 0;
  double sum[3] = {}, most[3] = {};  // the match, and in it player 1's view with both HUDs, player 2's view
} g_speed;
double speed_now() {
  static LARGE_INTEGER f{};
  LARGE_INTEGER t;
  if (!f.QuadPart) QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return double(t.QuadPart) * 1000 / double(f.QuadPart);
}
struct Timed {
  int part;
  double from;
  explicit Timed(int k) : part(k), from(speed_now()) {}
  ~Timed() {
    const double ms = speed_now() - from;
    g_speed.sum[part] += ms;
    if (ms > g_speed.most[part]) g_speed.most[part] = ms;
  }
};
void tell_speed() {  // once per picture
  Speed& s = g_speed;
  const double now = speed_now();
  if (!s.on || !s.last) return s = Speed{s.on, 0, now, s.on ? now : 0}, void();
  const double ms = now - s.last;
  s.last = now;
  s.n++;
  if (ms > s.worst) s.worst = ms;
  if (now - s.since < 1000) return;
  const double n = s.n;
  logf("SPEED %s: %d pictures, %.1f a second, %.2f ms, worst %.1f; match %.2f (%.1f), view 1 %.2f (%.1f), view 2 %.2f (%.1f)", g_split ? "split" : "one view", s.n,
       n * 1000 / (now - s.since), (now - s.since) / n, s.worst, s.sum[0] / n, s.most[0], s.sum[1] / n, s.most[1], s.sum[2] / n, s.most[2]);
  s = Speed{true, 0, now, now};
}
#endif
void hook_draw_active_frame(int lc, int a2, int a3, int drawType) {
#ifdef MW3SS_TEST
  const Timed t(0);
#endif
  auto orig = reinterpret_cast<DrawActiveFrame_t>(va(0x140068ed0));
  if (!g_split) {
    orig(lc, a2, a3, drawType);
    return;
  }
  int* vp = reinterpret_cast<int*>(va(0x14054de30));
  const Half mine = half_of(1);
  memcpy(vp, &mine, sizeof mine);
  if (g_splitMode >= 2) {
    pip_setup();
    if (at<uint8_t>(0x14054ce60)) drawType = 1;  // what SCR passes when an extra camera follows
  }
  g_pass = 1;
  orig(lc, a2, a3, drawType);
  g_pass = 0;
}

void hook_calc_fov(int lc) {
  if (at<float>(0x14054de40) > 0.f && at<float>(0x14054de44) > 0.f) g_aspect = at<float>(0x14054de40) * at<float>(0x14054de44);
  float& game = at<float>(at<uintptr_t>(0x14062ce60) + 0x10);  // cg_fov, for player 1's picture only
  const float was = game;
  // not while the mission changes the view (set_lerp_fov): that does not look at cg_fov, and stores its last value there itself
  const bool own = g_local && g_split && was == 65.f && g_fov[0] != 65 && at<int>(0x140547e54) < 1;
  if (own) game = float(g_fov[0]);
  reinterpret_cast<IntFn_t>(va(0x140068a80))(lc);
  if (own) game = was;
  if (g_split && g_pass == 1) {
    float* tan = reinterpret_cast<float*>(va(0x140534e58));
    half_view(half_of(1), tan, tan + 1);
  }
}

// The 2D area of one half of the screen. The game keeps the HUD inside a TV safe area (two pairs of dvars, 5-7% from
// the edges); in a half-height picture that looks lost in the middle, so a 24 pixel margin is used instead.
void even_units(float* p) {
  if (p[0] >= p[1]) return;
  const float by = p[1] / p[0];
  p[0] = p[1], p[4] = p[5];
  for (const int i : {0xa, 0xc, 0x12, 0x14}) p[i] /= by;  // left and right edge
}
void half_placement(uint8_t* out, int player, bool own = false, bool sized = true) {  // own: drawn inside the view of the half, which starts at its corner
  const Half r = half_of(player);
  const float big = sized ? float(g_hudSize) / 100.f : 1.f, size = float(vid_h()) / 720.f * big;
  float *safe[4], was[4];
  for (int i = 0; i < 4; i++) {
    static const uintptr_t dvars[4] = {0x1407172a0, 0x1407172a8, 0x1407172b0, 0x1407172b8};  // horizontal, vertical, x2
    safe[i] = reinterpret_cast<float*>(at<uintptr_t>(dvars[i]) + 0x10);
    was[i] = *safe[i];
    *safe[i] = 1.f - 48.f * size / (i & 1 ? vid_h() : vid_w());
  }
  reinterpret_cast<SetupFloatViewport_t>(va(0x14008da80))(out, 0.f, 0.f, float(r.w), float(r.h), vid_w(), vid_h(), 0);
  for (int i = 0; i < 4; i++) *safe[i] = was[i];
  // the game measures the bottom margin from the full screen: give the half its own
  float* p = reinterpret_cast<float*>(out);
  p[0x11] -= 14.f * size;
  p[0x19] -= 14.f * size;
  p[0xd] -= 14.f * size * p[5];
  p[0x15] -= 14.f * size * p[5];
  if (side_by_side()) {
    // Narrower than 4:3 the game squeezes everything. And as large as in halves one above the other: not twice that.
    even_units(p);
    for (const int i : {0, 1}) p[i] /= 2;
    for (const int i : {4, 5, 0xa, 0xb, 0xc, 0xd, 0x12, 0x13, 0x14, 0x15}) p[i] *= 2;
    p[0x1a] = (float(r.w) - 640.f * p[0]) / 2;
  }
  if (big != 1.f) {
    for (const int i : {0, 1}) p[i] *= big;
    for (const int i : {4, 5, 0xa, 0xb, 0xc, 0xd, 0x12, 0x13, 0x14, 0x15}) p[i] /= big;
    p[0x1a] = (float(r.w) - 640.f * p[0]) / 2;
  }
  if (own) return;
  // The origin of the area is ignored by the game: the middle (width and height, of which it takes the half) and the edges are moved.
  p[8] += 2.f * float(r.x), p[9] += 2.f * float(r.y);
  for (const int i : {0xe, 0x10, 0x16, 0x18}) p[i] += float(r.x);
  for (const int i : {0xf, 0x11, 0x17, 0x19}) p[i] += float(r.y);
}
// Things without an anchor (raw, or for the whole screen) do not follow: how far to move them, in their own units.
float half_shift(const float* p, int align, int from, int axis) {  // axis 0: x, 1: y
  return align == 0 ? float(from) / p[axis] : align == 4 ? float(from) / p[2 + axis] : align == 5 ? float(from) : align == 6 ? float(from) / p[4 + axis] : 0.f;
}
void move_hud_items(uintptr_t list, const uint8_t* place, const Half& r) {
  const float* p = reinterpret_cast<const float*>(place);
  for (int i = 0; i < 256; i++, list += 0xa8) {
    int* e = reinterpret_cast<int*>(list);
    if (!e[0]) break;
    if (e[0] == 13) continue;  // a marker in the world: x, y, z are world coordinates
    float* q = reinterpret_cast<float*>(e);
    q[1] += half_shift(p, e[11] >> 4 & 0xf, r.x, 0), q[2] += half_shift(p, e[11] & 0xf, r.y, 1);
    q[24] += half_shift(p, e[27] >> 4 & 0xf, r.x, 0), q[25] += half_shift(p, e[27] & 0xf, r.y, 1);  // where it is moving from
  }
}

// Revive marker: the script keeps an icon attached to the partner and gives it the revive picture when they go down,
// but leaves it invisible here. Show it while the partner is down. list: a player's script HUD items.
void show_revive_icon(int* list, int partner, uintptr_t partnerPs) {
  if (at<int>(partnerPs + 4) != 5) return;
  for (int i = 0; i < 256 && list[0]; i++, list += 0xa8 / 4)
    if (list[0] == 13 && list[4] == partner) {
      list[12] |= int(0xff000000);  // alpha
      list[0x29] &= ~0x40;           // was: shown only while the partner is off screen
    }
}

// Pieces of player 1's HUD replaced in split screen by draw_ammo_corner: not painted (Menu_Paint 0x1402abb70). The game
// turns their "visible" flags on again by itself, so the flags are no use.
using MenuPaint_t = char(__fastcall*)(uintptr_t dc, uintptr_t menu);
MenuPaint_t g_origMenuPaint = nullptr;
bool g_subtitles = false;  // being painted for both players, see draw_subtitles
void draw_equipment(uintptr_t ps, float cx, float cy, float fade = 1.f);
void draw_p1_fov();
char __fastcall hook_menu_paint(uintptr_t dc, uintptr_t menu) {
  if (fov_preview() && !g_half) {  // not player 2's HUD; the pause menu and the HUD, which has darkened layers behind it
    const char* name = *reinterpret_cast<const char* const*>(menu + 8);
    const bool paused = name && !strcmp(name, "pausedmenu");
    if (paused) draw_p1_fov();
    return 0;
  }
  if (g_split && dc == va(0x14062d000)) {
    const char* name = *reinterpret_cast<const char* const*>(menu + 8);
    // the game's own pause overlay (objectives, a second map) would cover player 1's HUD while player 2 has the menu
    if (g_menu.open && name && !strcmp(name, "objectiveinfo")) return 0;
    if (g_local && !g_subtitles && name && !strcmp(name, "subtitles")) return 0;
    for (const char* r : {"weaponinfo", "weaponinfo_lowdef", "compassv2", "stance", "dpad"})
      if (name && !strcmp(name, r)) return 0;
  }
  const char* menuName = *reinterpret_cast<const char* const*>(menu + 8);
  if (g_split && classic() && !g_half && dc == va(0x14062d000) && menuName && !strcmp(menuName, "minimap")) return 0;  // outside the picture: later, see draw_p1_map
  g_reloadHint = g_local && dc == va(0x14062d000) && menuName && !strcmp(menuName, "reload");
  g_hudPart = !g_split || dc != va(0x14062d000) || !menuName ? 0 : !strcmp(menuName, "minimap") ? 1
              : !strcmp(menuName, "waves") || !strcmp(menuName, "enemies") ? 2 : 0;
  const char r = g_origMenuPaint(dc, menu);
  g_hudPart = 0;
  g_reloadHint = false;
  if (menuName && !strcmp(menuName, "pausedmenu")) draw_p1_fov();
  return r;
}


bool map_settings_gone();
void hook_draw_2d(int lc, float* org, float* axis) {
  auto orig = reinterpret_cast<CgDraw2D_t>(va(0x140039f40));
  if (!g_split) {
    orig(lc, org, axis);
    return;
  }
  if (g_pass == 2) return;  // player 2's HUD comes in Milestone 4
  if (g_local && map_settings_gone()) return;  // the match is being restarted
  static uint8_t saved[3][0x70], top[0x70];
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  if (g_local && at<uintptr_t>(0x141140c30))
    show_revive_icon(reinterpret_cast<int*>(va(0x14052a084 + 0x548)), 1, at<uintptr_t>(0x141140c30) + 0xb0d8);
  half_placement(top, 1, true);
  for (int i = 0; i < 3; i++) {
    memcpy(saved[i], reinterpret_cast<void*>(va(places[i])), 0x70);
    memcpy(reinterpret_cast<void*>(va(places[i])), top, 0x70);
  }
  orig(lc, org, axis);
  if (fov_preview()) at<float>(0x14062d034) = 0.f;  // the blur behind an open menu; player 2's picture reads it, too
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), saved[i], 0x70);
}

// ---- Milestone 4: player 2's HUD, drawn in the bottom half after both 3D views, before menus/UI ----
using DrawPic_t = void (*)(float x, float y, float w, float h, float s0, float t0, float s1, float t1, const float* rgba,
                           void* material);
using DrawText_t = void (*)(const char* text, int maxChars, void* font, float x, float y, float xScale, float yScale,
                            float rotation, const float* rgba, int style);
using FindAsset_t = void* (*)(int type, const char* name, int allowDefault);

// Sizes of this mod's own HUD are for a 720 lines high picture; this makes them fit any other.
float hud_k() { return float(vid_h()) / 720.f * g_hudMul; }

float g_ox = 0;  // left edge of the half the mod draws into: x counts from there, y from the top of the screen
void draw_pic(float x, float y, float w, float h, float u, float v, float u2, float v2, const float* rgba, void* material) {
  // A moving picture (the missile control on the D-pad) is a sheet of small ones, rows and columns at +0xa and +0xb: one after the other
  const uint8_t* sheet = reinterpret_cast<const uint8_t*>(material);
  if (const int rows = sheet[0xa], cols = sheet[0xb]; rows * cols > 1 && rows <= 16 && cols <= 16 && u == 0 && v == 0 && u2 == 1 && v2 == 1) {
    const int n = int(GetTickCount() / 66) % (rows * cols);
    u = float(n % cols) / float(cols), v = float(n / cols) / float(rows);
    u2 = u + 1.f / float(cols), v2 = v + 1.f / float(rows);
  }
  reinterpret_cast<DrawPic_t>(va(0x1401d2090))(g_ox + x, y, w, h, u, v, u2, v2, rgba, material);
}
void hud_rect(float x, float y, float w, float h, const float* rgba) {
  draw_pic(x, y, w, h, 0, 0, 1, 1, rgba, at<void*>(0x14064fe88));
}

void* hud_font() {  // asked for every time: new video settings load the fonts again, and a remembered one is another font then
  void* font = reinterpret_cast<FindAsset_t>(va(0x1400a5a20))(0x18, "fonts/hudbigfont", 0);
  return font ? font : at<void*>(0x14064fe38);
}

void hud_text(const char* s, float x, float y, float scale, const float* rgba, bool alignRight = false) {
  if (alignRight) x -= float(strlen(s)) * 21.f * scale;  // rough width; the font has no cheap measure call here
  reinterpret_cast<DrawText_t>(va(0x1401d2520))(s, 0x7fffffff, hud_font(), g_ox + x, y, scale, scale, 0.f, rgba, 3);
}

// "iw5_acr_sp" -> "ACR"
void weapon_label(int w, char* out, size_t n) {
  out[0] = 0;
  const uintptr_t complete = at<uintptr_t>(0x1404e86e0 + uintptr_t(w & 0xff) * 8);
  if (!complete) return;
  const char* name = *reinterpret_cast<const char* const*>(complete);
  if (!name) return;
  if (!strncmp(name, "iw5_", 4)) name += 4;
  size_t i = 0;
  for (; name[i] && i + 1 < n; i++) out[i] = char(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]);
  out[i] = 0;
  for (const char* suffix : {"_SP", "_MP", "_SO"}) {
    const size_t l = strlen(out);
    if (l > 3 && !strcmp(out + l - 3, suffix)) out[l - 3] = 0;
  }
}

float hud_width(const char* s, float scale) {
  using TextWidth_t = int (*)(const char*, int, void*, int);
  return float(reinterpret_cast<TextWidth_t>(va(0x1401b80f0))(s, 0, hud_font(), 0)) * scale;
}

// Player 2's "press X to ..." prompt (the game's own is CG_DrawCursorhint near 0x14004fc84, for player 1 only). The
// server puts it in each player's state: +0x1b4 kind (5 = weapon), +0x1b8 hint string or -1, +0x1bc entity.
// The picture of the gun on the ground, or the grenade to throw back, beside the prompt (0x14004f...: icons by weapon at 0x14050be20, their shape in the
// weapon's data: 0 square, 1 two to one, 2 four to one).
void draw_pickup_picture(uintptr_t ps, float left, float middle, float k) {
  const int ent = at<int>(ps + 0x1bc);
  if (at<int>(ps + 0x1b4) != 5 || at<int>(ps + 0x1b8) >= 0 || ent < 0 || ent >= 0x7fe) return;
  const uintptr_t cent = 0x14054ea00 + uintptr_t(ent) * 0x1a8;
  const uint32_t w = at<uint32_t>(cent + 0x158);
  const uintptr_t def = w & 0xff ? at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8) : 0;
  void* icon = def ? at<void*>(0x14050be20 + ((w & 0xff) + 4) * 8) : nullptr;
  if (!icon) return;
  const int shape = at<uintptr_t>(def + 0x328) ? at<int>(def + 0x330) : at<uintptr_t>(def + 0x318) ? at<int>(def + 0x320) : 0;
  const float width = (shape ? 64.f : 32.f) * k, height = (shape == 2 ? 16.f : 32.f) * k;
  const float white[4] = {1, 1, 1, 0.9f};
  draw_pic(left, middle - height / 2, width, height, 0, 0, 1, 1, white, icon);
}

// Survival's shops open with a press; everything else keeps the game's hold. The prompt says so.
bool shop_prompt(uintptr_t ps) {
  const int text = at<int>(ps + 0x1b8);
  if (!at<int>(ps + 0x1b4) || text < 0 || text > 64) return false;
  const char* s = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(text + 0x92);
  return s && strstr(s, "ARMORY_USE");
}
void hold_to_press(char* s, size_t n) {  // "Hold X to use ..." -> "Press X to use ..."
  char* h = strstr(s, "Hold ");
  const bool upper = !h && (h = strstr(s, "HOLD "));
  if (!h || strlen(s) + 2 > n) return;
  memmove(h + 5, h + 4, strlen(h + 4) + 1);
  memcpy(h, upper ? "PRESS" : "Press", 5);
}
// Taking a gun from the ground needs the button held on a controller. Changed where the text is made: while it fades out nothing
// else tells any more that it was about a gun (reload_hint then let it say "Press" again).
const char* hook_pickup_text(const char* key) {  // calls of 0x14029f120 in player 1's prompt
  const char* s = reinterpret_cast<const char* (*)(const char*)>(va(0x14029f120))(key);
  if (!s || !g_local || !p1_on_pad() || (strcmp(key, "PLATFORM_PICKUPNEWWEAPON") && strcmp(key, "PLATFORM_SWAPWEAPONS")) || _strnicmp(s, "press ", 6)) return s;
  static char out[512];
  snprintf(out, sizeof out, "%s %s", s[1] == 'R' ? "HOLD" : "Hold", s + 6);
  return out;
}
const char* __fastcall hook_hint_text(int lc) {  // calls of 0x140052030: player 1's prompt
  const char* s = reinterpret_cast<const char*(__fastcall*)(int)>(va(0x140052030))(lc);
  static char out[1100];
  if (!s || !g_local || !shop_prompt(0x14052a084)) return s;
  snprintf(out, sizeof out, "%s", s);
  hold_to_press(out, sizeof out);
  return out;
}

bool p2_prompt(uintptr_t ps, char* out, size_t n) {
#ifdef MW3SS_TEST
  extern bool g_promptTest;
  if (g_promptTest) {  // "!ptest 1": the pickup prompt always, for measuring where its button picture lands
    snprintf(out, n, "Press %s to pick up the test gun", button_mark("X", p2_ps()));
    return true;
  }
#endif
  using Localize_t = const char* (*)(const char*);
  using LocalizeMsg_t = const char* (*)(const char*, const char*, int);
  using ConfigString_t = const char* (*)(int);
  using WeaponName_t = char* (*)(uint32_t w, char alt, char* out, int n);
  using CountPrimaries_t = int (*)(uintptr_t ps);
  const int kind = at<int>(ps + 0x1b4), str = at<int>(ps + 0x1b8), ent = at<int>(ps + 0x1bc);
  static int lastKind = 0, lastStr = -1;
  if (kind != lastKind || str != lastStr) {
    lastKind = kind;
    lastStr = str;
    logf("p2 use prompt: kind %d string %d entity %d", kind, str, ent);
  }
  if (!kind || ent < 0 || ent >= 0x800) return false;
  const char* text = nullptr;
  char name[256] = "";
  if (str >= 0) {
    text = reinterpret_cast<ConfigString_t>(va(0x140078c20))(str + 0x92);
    if (!text || !*text) return false;
    text = reinterpret_cast<LocalizeMsg_t>(va(0x140289a60))(text, "Hint String", 0);
  } else if (kind == 5) {
    const uint32_t w = at<uint32_t>(0x14054eb58 + uintptr_t(ent) * 0x1a8);
    if (!(w & 0xff) || !at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8)) return false;
    if (at<uint8_t>(0x14054ea00 + uintptr_t(ent) * 0x1a8 + 0xdc) == 3) {  // a live grenade in reach
      snprintf(out, n, "%s throw back", button_mark("RB", p2_ps()));
      return true;
    }
    const bool swap = at<int>(at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8) + 0x60) == 0 &&
                      reinterpret_cast<CountPrimaries_t>(va(0x140028400))(ps) > 1;
    text = reinterpret_cast<Localize_t>(va(0x14029f120))(swap ? "PLATFORM_SWAPWEAPONS" : "PLATFORM_PICKUPNEWWEAPON");
    reinterpret_cast<WeaponName_t>(va(0x140071790))(w, 0, name, sizeof name);
  }
  if (!text || !*text) return false;
  // put player 2's button where the game would put player 1's key
  const char* key = button_mark("X", p2_ps());
  size_t k = 0;
  auto put = [&](const char* s) { while (*s && k + 1 < n) out[k++] = *s++; };
  for (const char* s = text; *s && k + 1 < n;) {
    if (!strncmp(s, "&&1", 3)) { put(key); s += 3; }
    else if (!strncmp(s, "[{", 2) && strstr(s, "}]")) { put(key); s = strstr(s, "}]") + 2; }
    else out[k++] = *s++;
  }
  if (name[0]) {
    if (k && out[k - 1] != ' ') put(" ");
    put(name);
    if (k > 5 && !_strnicmp(out, "press", 5)) memcpy(out, out[1] == 'R' ? "HOLD " : "Hold ", 5);  // see hook_use
  }
  out[k] = 0;
  if (shop_prompt(ps)) hold_to_press(out, n);
  return k > 0;
}

// The crosshair turns green over a friend, but the game marks only its own soldiers as friends (0x140176530 asks for a flag players
// do not have), never the other player. The mark itself also forbids shooting close to a friend, so it stays as it is: only the
// colour changes. What each crosshair is on comes from the game's own look, on every server frame.
bool g_onPartner[2] = {};
void hook_look_trace(float* trace, const float* from, const float* to, uint32_t self, uint32_t mask, void* parts) {  // 0x1401766a4
  using Trace_t = void(__fastcall*)(float*, const float*, const float*, uint32_t, uint32_t, void*);
  reinterpret_cast<Trace_t>(va(0x1401359f0))(trace, from, to, self, mask, parts);
  const uint32_t me = self & 0xffff;
  if (me > 1) return;
  g_onPartner[me] = false;
  const uintptr_t both = at<uintptr_t>(0x141140c30);
  if (!g_local || !both || reinterpret_cast<uint16_t(__fastcall*)(float*)>(va(0x1402392c0))(trace) != 1 - me) return;
  const uintptr_t ps = both + me * 0xb0d8;
  const uint32_t w = at<uint32_t>(ps + 0x330);
  if (!(w & 0xff)) return;
  const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
  // as far as the gun reaches: the rule for red over an enemy
  g_onPartner[me] = trace[0] * sqrtf(dx * dx + dy * dy + dz * dz) < reinterpret_cast<float(__fastcall*)(uint32_t, uint8_t)>(va(0x140025110))(w, at<uint32_t>(ps + 0x334) >> 15 & 1);
}
void hook_crosshair_colour(int lc, float alpha, float* rgba) {  // player 1's, three places in 0x14003dc80
  reinterpret_cast<void(__fastcall*)(int, float, float*)>(va(0x14003d5f0))(lc, alpha, rgba);
  if (g_local && g_onPartner[0]) rgba[0] = 0.25f, rgba[1] = 1.f, rgba[2] = 0.25f;
}
// Its gap shows where the bullets go, so it belongs to the picture and not to the HUD, whose size can be set and is smaller side by side.
void crosshair_area(uint8_t* out, const Half& r) {
  reinterpret_cast<SetupFloatViewport_t>(va(0x14008da80))(out, float(r.x), float(r.y), float(r.w), float(r.h), vid_w(), vid_h(), 0);
  float* p = reinterpret_cast<float*>(out);
  // centred items sit at height field (+0x24) / 2 and ignore the area's own top: make that the middle of the half; the width likewise
  p[8] = float(2 * r.x + r.w), p[9] = float(2 * r.y + r.h);
  if (side_by_side()) even_units(p), p[0x1a] = float(r.x) + (float(r.w) - 640.f * p[0]) / 2;
}
void hook_p1_crosshair(int lc) {
  auto orig = reinterpret_cast<void(__fastcall*)(int)>(va(0x14003dc80));
  if (!g_split) return orig(lc);
  static uint8_t saved[3][0x70], area[0x70];
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  Half r = half_of(1);
  r.x = r.y = 0;  // drawn inside the view of the half, which starts at its corner
  crosshair_area(area, r);
  for (int i = 0; i < 3; i++) memcpy(saved[i], reinterpret_cast<void*>(va(places[i])), 0x70), memcpy(reinterpret_cast<void*>(va(places[i])), area, 0x70);
  orig(lc);
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), saved[i], 0x70);
}

// Player 2's crosshair, by the game's own code (CG_DrawCrosshair 0x14003dc80): four thin arms whose gap follows the
// weapon's current spread, plus the scope picture of scoped weapons. The functions read player 1's state, so player
// 2's is put in its place for the call, with a 2D area covering the bottom half.
// Blinded by a flashbang (0x14005f940): crosshair, name tags, map and markers are gone until it is over.
bool player_flashed(uintptr_t ps) {
  const int start = at<int>(ps + 0x51c), left = start + at<int>(ps + 0x520) - at<int>(0x14052a074);
  if (!start || left <= 0) return false;
  const int* def = reinterpret_cast<const int*>(reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518)));
  return def && def[4] == 1;
}

void draw_p2_crosshair(uintptr_t ps) {
  if (player_flashed(ps)) return;
  const uint32_t w = at<uint32_t>(ps + ((at<uint8_t>(ps + 0x334) & 2) ? 0x324 : 0x330));
  if (!(w & 0xff) || !at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8) || (at<uint32_t>(ps + 0xac) & 0x201800)) return;
  const int state = at<int>(ps + 0x20c);  // hidden while changing weapons and in some special states
  const bool arms = !(state >= 1 && state <= 5) && !(state >= 13 && state <= 15);
  const uint8_t alt = (at<uint32_t>(ps + 0x334) >> 15) & 1;
  static uint8_t savedPs[0x600], savedPlace[3][0x70], half[0x70];
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
  const uintptr_t mine = p2_smooth_ps(ps);
  memcpy(savedPs, cgPs, sizeof savedPs);
  memcpy(cgPs, reinterpret_cast<void*>(mine), sizeof savedPs);
  *reinterpret_cast<float*>(cgPs + 0x33c) = g_spreadNow;
  const float savedTan = at<float>(0x140534e5c);
  at<float>(0x140534e5c) = g_p2TanY;
  const Half r = half_of(2);
  crosshair_area(half, r);
  for (int i = 0; i < 3; i++) {
    memcpy(savedPlace[i], reinterpret_cast<void*>(va(places[i])), 0x70);
    memcpy(reinterpret_cast<void*>(va(places[i])), half, 0x70);
  }
  const float ads = p2_ads();
  if (ads >= 1.f || !arms) {
    // the scope picture only; the black around it goes to the edges of the whole screen (0x14003e410): kept to this half
    using Clip_t = void(__fastcall*)(int x, int y, int w, int h);
    reinterpret_cast<Clip_t>(va(0x1401d2a30))(r.x, r.y, r.w, r.h);
    reinterpret_cast<float(__fastcall*)(int)>(va(0x14003eb50))(0);
    reinterpret_cast<Clip_t>(va(0x1401d2a30))(0, 0, vid_w(), vid_h());
  } else {
    float scale = 1.f, in = 1.f, out = 1.f;
    if (ads > 0.f) {  // the arms close in while the gun comes up
      reinterpret_cast<void(__fastcall*)(uint32_t, uint8_t, float*, float*)>(va(0x140024010))(w, alt, &in, &out);
      const float part = in > 0.f ? in : 1.f, k = ads - (1.f - part);
      if (k > 0.f) scale = 1.f - k / part * 0.5f;
    }
    // over an enemy red, over a friend green, as the game marks it (0x14003d5f0)
    const uint32_t aim = at<uint32_t>(ps + 0x334);
    const bool friendly = (aim & 8) || g_onPartner[1], enemy = !friendly && (aim & 0x10) && at<uint8_t>(at<uintptr_t>(0x14062cd60) + 0x10);
    const float white[4] = {friendly ? 0.25f : 1.f, enemy ? 0.25f : 1.f, friendly || enemy ? 0.25f : 1.f, 1};
    using Arms_t = void(__fastcall*)(int lc, uint32_t w, uint8_t alt, const float* rgba, float x, float y, float spread, float size);
    reinterpret_cast<Arms_t>(va(0x14003e760))(0, w, alt, white, 0.f, 0.f, scale, scale);
    // the weapon's centre picture: the throwing marker of grenades (it pulses while one is cooked), some launchers
    void* centre = nullptr;
    int size = 0;
    reinterpret_cast<void(__fastcall*)(uint32_t, uint8_t, void**, int*)>(va(0x140024b60))(w, alt, &centre, &size);
    if (centre && size > 0) {
      const uintptr_t d = at<uintptr_t>(0x1404e8e60 + (w & 0xff) * 8);
      const int left = at<int>(ps + 0x34);  // time until the held grenade goes off
      float s = float(size);
      if (left && at<uint8_t>(d + 0x98d)) s += float(left % 1000) / 1000.f;
      s *= scale;
      using Pic_t = void(__fastcall*)(void* place, float x, float y, float w, float h, int hAlign, int vAlign, float s0, float t0,
                                      float s1, float t1, const float* rgba, void* material);
      reinterpret_cast<Pic_t>(va(0x140078540))(reinterpret_cast<void*>(va(places[0])), -s / 2, -s / 2, s, s, 2, 2, 0, 0, 1, 1, white, centre);
    }
  }
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), savedPlace[i], 0x70);
  at<float>(0x140534e5c) = savedTan;
  memcpy(cgPs, savedPs, sizeof savedPs);
}

// Grenades under the ammo, as many pictures as there are, one behind the other: tactical (LB) on the left, lethal (RB) on the right. cx, cy: middle of the D-pad.
void draw_grenades(uintptr_t ps, float cx, float cy) {
  using ByClass_t = uint32_t(__fastcall*)(uintptr_t ps, int cls);
  using Count_t = int(__fastcall*)(uintptr_t ps, int cls);
  const float u = hud_k() / 1.5f, size = 28.f * u;  // u: 1 of 1080 lines
  float x = cx - 150 * u;
  for (const uintptr_t slot : {0x328, 0x32c}) {
    const int cls = at<int>(ps + slot);
    if (!cls) continue;
    uint32_t w = reinterpret_cast<ByClass_t>(va(0x140025480))(ps, cls);          // one with ammo
    if (!(w & 0xff)) w = reinterpret_cast<ByClass_t>(va(0x140025490))(ps, cls);  // or an empty one
    const uintptr_t d = w & 0xff ? weapon_def(w) : 0;
    if (!d) continue;
    const int count = reinterpret_cast<Count_t>(va(0x140078070))(ps, cls);
    const float on[4] = {1, 1, 1, 0.9f}, behind[4] = {0.7f, 0.7f, 0.7f, 0.8f}, empty[4] = {1, 0.35f, 0.3f, 0.5f};
    if (void* icon = *reinterpret_cast<void**>(d + 0x318))
      for (int i = count > 4 ? 3 : count > 0 ? count - 1 : 0; i >= 0; i--) draw_pic(x + 11 * u * float(i), cy + 16 * u, size, size, 0, 0, 1, 1, count <= 0 ? empty : i ? behind : on, icon);
    x -= 76 * u;
  }
}

// Equipment (claymores, C4, air support, ...) around one small D-pad: every item sits at the direction that selects it,
bool glyph_draw(char id, float x, float y, float w, float h, float alpha);
extern int g_glyphHint;
float line_in(float top, float high, float scale);
// with its count. Drawn only when there is something on it. cx, cy: middle of the D-pad.
#ifdef MW3SS_TEST
bool g_fullDpad = false;
#endif
void draw_equipment(uintptr_t ps, float cx, float cy, float fade) {
  static const int dx[4] = {0, 0, -1, 1}, dy[4] = {-1, 1, 0, 0};  // slots: up, down, left, right
  const float normal[4] = {1, 1, 1, 0.9f * fade}, sel[4] = {1, 0.85f, 0.3f, fade}, none[4] = {1, 0.35f, 0.3f, 0.5f * fade}, dim[4] = {1, 1, 1, 0.28f * fade};
  uint32_t weapon[4] = {};
  uint8_t mode[4] = {};  // 1: the second mode (grenade launcher, underbarrel shotgun) of the gun in hand
  void* special[4] = {};  // a picture the mission puts on a slot instead, e.g. while a bought squad is on its way
  bool goggles[4] = {}, any = false;
  const bool gogglesOn = at<uint32_t>(ps + 0x334) & 0x40;
  const uint32_t held = at<uint32_t>(ps + 0x330);
  const bool altOn = at<uint32_t>(ps + 0x334) & 0x8000;
  for (int i = 0; i < 4; i++) {
    char name[64];
    if (at<int>(ps + 0x504 + i * 4) &&
        reinterpret_cast<uint64_t(__fastcall*)(int, int, char*, int)>(va(0x140053cf0))(0, at<int>(ps + 0x504 + i * 4), name, sizeof name)) {
      special[i] = reinterpret_cast<void*(__fastcall*)(const char*, int)>(va(0x1401c4ba0))(name, 7);
      any |= special[i] != nullptr;
    }
    if (!special[i] && at<int>(ps + 0x4dc + i * 4) == 3) {  // night vision goggles
      special[i] = reinterpret_cast<void*(__fastcall*)(const char*, int)>(va(0x1401c4ba0))("hud_icon_nvg", 7);
      goggles[i] = true;
      any = true;
    }
    if (at<int>(ps + 0x4dc + i * 4) == 2 && (held & 0xff) && weapon_def(int(held)) &&
        reinterpret_cast<uint8_t(__fastcall*)(uint64_t)>(va(0x1400271d0))(held)) {
      weapon[i] = held;
      mode[i] = 1;
      any = true;
    }
    if (at<int>(ps + 0x4dc + i * 4) != 1) continue;
    const uint32_t w = at<uint32_t>(ps + 0x4ec + i * 4);
    if (!(w & 0xff) || !weapon_def(int(w))) continue;
    for (int k = 0; k < 15; k++)
      if (at<uint32_t>(ps + 0x234 + k * 4) == w) weapon[i] = w;
    any |= weapon[i] != 0;
  }
#ifdef MW3SS_TEST
  if (g_fullDpad)  // "!dpad 1": something on every arm
    for (int i = 0; i < 4; i++) {
      if (i == 1 || i == 2) weapon[i] = held;
      else special[i] = reinterpret_cast<void*(__fastcall*)(const char*, int)>(va(0x1401c4ba0))(i ? "hud_icon_claymore" : "specialty_predator_missile", 7);
    }
#endif
  if (!any && !g_split) return;  // the console shows the cross at all times
  const float f = hud_k();
  // The D-pad itself, as on the console: the cross of the picture set, behind the items (the four lit arms are theirs to show)
  g_glyphHint = (ps == 0x14052a084 || ps == va(0x14052a084) ? p1_ps() : p2_ps()) ? 1 : 0;  // the cross of their own pad
  glyph_draw('H', g_ox + cx - 21.3f * f, cy - 21.3f * f, 42.6f * f, 42.6f * f, 0.85f * fade);  // 64 of 1080 lines, as in a video of the console
  g_glyphHint = -1;
  for (int i = 0; i < 4; i++) {
    const uint32_t w = weapon[i];
    const int ammo = w ? reinterpret_cast<int(__fastcall*)(uintptr_t, uint32_t, uint8_t)>(va(0x140020390))(ps, w, mode[i]) : 0;
    const float* c = !w ? dim : ammo <= 0 ? none : held == w && (!mode[i] || altOn) ? sel : normal;
    if (special[i]) {
      const float p = 25.f * f, off = 22.f * f;
      const float x = dx[i] < 0 ? cx - off - p : dx[i] > 0 ? cx + off : cx - p / 2, y = dy[i] < 0 ? cy - off - p : dy[i] > 0 ? cy + off : cy - p / 2;
      draw_pic(x, y, p, p, 0, 0, 1, 1, goggles[i] && gogglesOn ? sel : normal, special[i]);
      continue;
    }
    if (!w) continue;
    void* icon = reinterpret_cast<void*(__fastcall*)(uint32_t, uint8_t)>(va(0x1400230b0))(w, mode[i]);
    // The missile control's own picture is not loaded in Survival (it draws as dots), and its count means nothing.
    const uintptr_t info = at<uintptr_t>(0x1404e86e0 + (w & 0xff) * 8);
    const char* weaponName = info ? at<const char*>(info) : nullptr;
    const bool missile = weaponName && !strcmp(weaponName, "remote_missile_detonator");
    if (missile && g_survivalMap) icon = reinterpret_cast<void*(__fastcall*)(const char*, int)>(va(0x1401c4ba0))("specialty_predator_missile", 7);
    const bool wide = reinterpret_cast<int(__fastcall*)(uint32_t, uint8_t)>(va(0x140023170))(w, mode[i]) != 0;
    const float h = (wide ? 17.f : 25.f) * f, width = (wide ? 34.f : 25.f) * f, off = 22.f * f;
    const float x = dx[i] < 0 ? cx - off - width : dx[i] > 0 ? cx + off : cx - width / 2;
    const float y = dy[i] < 0 ? cy - off - h : dy[i] > 0 ? cy + off : cy - h / 2;
    if (icon) draw_pic(x, y, width, h, 0, 0, 1, 1, c, icon);
    if (missile) continue;
    char n[16];
    snprintf(n, sizeof n, "%d", ammo);
    const float t = 0.42f * f;
    if (dx[i] < 0) hud_text(n, x + (width - hud_width(n, t)) / 2, y + h + 13 * f, t, c);  // below: the ammo is on the left
    else hud_text(n, x + width + 2 * f, dx[i] > 0 ? line_in(cy - 7 * f, 14 * f, t) : y + h - 2 * f, t, c);
  }
}


// ---- Controller buttons as pictures ----
// Anywhere in a text, "\x01" and a letter stand for a button. The game's text drawing (0x1401d1790) and measuring
// (0x1401b80f0) are hooked: they leave room for it, and it is drawn there (glyphs.h).
//   s Start, o Options, q left stick
#define GLYPH_TABLE 0
#define GLYPH_MATERIAL 0x88
#define GLYPH_IMAGE 0x80
#define GLYPH_TEXTURE 0
#define GLYPH_ENTRY_IMAGE 8
#define GLYPH_FONTS {{"fonts/bigFont", 26, true}, {"fonts/extraBigFont", 26, true}, {"fonts/smallFont", 16, false}, {"fonts/boldFont", 21, false}, {"fonts/normalFont", 21, false}, {"fonts/objectiveFont", 21, false}, {"fonts/hudBigFont", 22, true}, {"fonts/hudSmallFont", 13, false}}
#define GLYPH_L1 GlyphBox{32, 18, 32}
#ifdef MW3SS_TEST
#define GLYPH_TEST
#endif
const void* glyph_like() { return at<void*>(0x14064fe88); }
void glyph_quad(float x, float y, float w, float h, const float* c, void* material) {
  reinterpret_cast<DrawPic_t>(va(0x1401d2090))(x, y, w, h, 0, 0, 1, 1, c, material);
}
bool glyph_pad_ps() { return g_half ? p2_ps() : p1_ps(); }
// Where the font draws its capitals, from the line and at text scale 1: middle and height (glyph: +3 top, +6 height).
void capital_place(void* font, float* middle, float* height) {
  const uintptr_t glyph = at<uintptr_t>(reinterpret_cast<uintptr_t>(font) + 0x20) + ('B' - 0x20) * 0x18;
  *height = at<uint8_t>(glyph + 6);
  *middle = at<int8_t>(glyph + 3) + *height / 2;
}
#include "glyphs.h"
float line_in(float top, float high, float scale) {  // where the line of a text has to be for its capitals to stand in the middle
  void* const font = hud_font();
  float middle = 0, tall = 0;
  if (font) capital_place(font, &middle, &tall);
  return top + high / 2 - middle * scale;
}

using RawText_t = void*(__fastcall*)(const char* s, int max, void* font, float x, float y, float sx, float sy, float rot,
                                     const float* rgba, int style, int cursor, char cursorChar);
using RawWidth_t = int(__fastcall*)(const char* s, int max, void* font, int style);
RawText_t g_origText = nullptr;
RawWidth_t g_origWidth = nullptr;
float button_room(char id, void* font) { return glyph_box(id, font).room; }

// "Reload" becomes "Press X to reload" with the player's button, as on consoles.
const char* reload_hint(const char* s) {
  // player 1 has to hold the button to take a gun from the ground (a controller also reloads with it)
  if (s && g_local && !g_p2Text && !strncmp(s, "Press \x01", 7) && GetCurrentThreadId() == g_mainThread && p1_on_pad() &&
      at<int>(0x14052a084 + 0x1b4) == 5 && at<int>(0x14052a084 + 0x1b8) < 0) {
    const int ent = at<int>(0x14052a084 + 0x1bc);
    if (ent < 0 || ent >= 0x7fe || at<uint8_t>(0x14054ea00 + uintptr_t(ent) * 0x1a8 + 0xdc) == 3) return s;
    static char hold[256];
    snprintf(hold, sizeof hold, "Hold %s", s + 6);
    return hold;
  }
  if (!g_reloadHint || !s || GetCurrentThreadId() != g_mainThread || !*s) return s;
  using Localize_t = const char* (*)(const char*);
  const char* word = reinterpret_cast<Localize_t>(va(0x14029f120))("PLATFORM_RELOAD");
  if (!word || _stricmp(s, word)) return s;
  static char out[320];
  const char* key = button_mark("X", g_p2Text && p2_ps());
  char keyboard[256] = "";
  if (!g_p2Text && !p1_on_pad()) {  // the keyboard's key
    if (!reinterpret_cast<int(__fastcall*)(int, const char*, char*, int)>(va(0x1402b0050))(0, "+reload", keyboard, sizeof keyboard) || !keyboard[0]) return s;
    key = keyboard;
  }
  if (!_stricmp(word, "Reload")) snprintf(out, sizeof out, "Press %s to reload", key);
  else snprintf(out, sizeof out, "%s %s", key, word);
  return out;
}

int __fastcall hook_text_width(const char* s, int max, void* font, int style) {  // 0x1401b80f0
  s = reload_hint(s);
  if (!s || !strchr(s, '\x01')) return g_origWidth(s, max, font, style);
  const GlyphHint hint(s);
  char part[512];
  float w = 0;
  while (*s) {
    const char* m = strchr(s, '\x01');
    const size_t n = m ? size_t(m - s) : strlen(s);
    snprintf(part, sizeof part, "%.*s", int(n < 511 ? n : 511), s);
    if (part[0]) w += g_origWidth(part, 0, font, style);
    if (!m || !m[1]) break;
    w += button_room(m[1], font);
    s = m + 2;
  }
  return int(w + 0.5f);
}
void* __fastcall hook_text(const char* s, int max, void* font, float x, float y, float sx, float sy, float rot, const float* rgba,
                           int style, int cursor, char cursorChar) {  // 0x1401d1790
  s = reload_hint(s);
  if (!s || !strchr(s, '\x01') || GetCurrentThreadId() != g_mainThread)
    return g_origText(s, max, font, x, y, sx, sy, rot, rgba, style, cursor, cursorChar);
  const GlyphHint hint(s);
  void* cmd = nullptr;
  char part[512], color[3] = "";
  while (*s) {
    const char* m = strchr(s, '\x01');
    const size_t n = m ? size_t(m - s) : strlen(s);
    snprintf(part, sizeof part, "%s%.*s", color, int(n < 500 ? n : 500), s);
    for (size_t i = 0; i + 1 < n; i++)  // the colour goes on after the picture
      if (s[i] == '^' && s[i + 1] >= '0' && s[i + 1] <= ';') color[0] = '^', color[1] = s[i + 1];
    if (n) {
      cmd = g_origText(part, max, font, x, y, sx, sy, rot, rgba, style, -1, 0);
      x += g_origWidth(part, 0, font, 0) * sx;
    }
    if (!m || !m[1]) break;
    const char id = m[1];
    float middle, tall;
    capital_place(font, &middle, &tall);
    const GlyphBox box = glyph_box(id, font);
    const float wide = box.w * sy, high = box.h * sy, left = floorf(x + (box.room * sx - wide) / 2 + 0.5f), top = floorf(y + middle * sy - high / 2 + 0.5f);
    const float alpha = rgba ? rgba[3] : 1.f;
    if (const char* const name = glyph_file(id, glyph_style(id)); !glyph_draw(id, left, top, wide, high, alpha) && name)
      g_origText(name, 0x7fffffff, font, left, y, sx, sy, rot, rgba, style, -1, 0);  // no picture: its name
    x += button_room(id, font) * sx;
    s = m + 2;
  }
  return cmd;
}

// The marker for a button by its name in words, as the texts had it; the text itself when it is none.
const char* button_mark(const char* name, bool ps) {
  static const struct { const char* name; const char *ps, *xbox; } marks[] = {
      {"SQUARE", "\x01""c", "\x01""C"}, {"X", "\x01""c", "\x01""C"}, {"CROSS", "\x01""a", "\x01""A"}, {"A", "\x01""a", "\x01""A"},
      {"CIRCLE", "\x01""b", "\x01""B"}, {"B", "\x01""b", "\x01""B"}, {"TRIANGLE", "\x01""d", "\x01""D"}, {"Y", "\x01""d", "\x01""D"},
      {"L1", "\x01""e", "\x01""i"}, {"LB", "\x01""e", "\x01""i"}, {"R1", "\x01""f", "\x01""j"}, {"RB", "\x01""f", "\x01""j"},
      {"L2", "\x01""g", "\x01""k"}, {"LT", "\x01""g", "\x01""k"}, {"R2", "\x01""h", "\x01""l"}, {"RT", "\x01""h", "\x01""l"},
      {"L3", "\x01""m", "\x01""m"}, {"LS", "\x01""m", "\x01""m"}, {"R3", "\x01""n", "\x01""n"}, {"RS", "\x01""n", "\x01""n"},
      {"D-PAD UP", "\x01""u", "\x01""u"}, {"D-PAD DOWN", "\x01""v", "\x01""v"}, {"D-PAD LEFT", "\x01""w", "\x01""w"}, {"D-PAD RIGHT", "\x01""x", "\x01""x"},
      {"CREATE", "\x01""y", "\x01""z"}, {"BACK", "\x01""y", "\x01""z"},
      {"START", "\x01""o", "\x01""s"}, {"LEFT STICK", "\x01""q", "\x01""q"}};
  char plain[32];  // without colours
  size_t n = 0;
  for (const char* s = name; *s && n + 1 < sizeof plain; s++) {
    if (*s == '^' && s[1] >= '0' && s[1] <= ';') s++;
    else plain[n++] = *s;
  }
  plain[n] = 0;
  for (const auto& m : marks)
    if (!_stricmp(plain, m.name)) return ps ? m.ps : m.xbox;
  return name;
}

// Prompts in player 2's half name player 2's buttons, not player 1's keys. Called where the game turns "[{+binding}]"
// into a key name.
// The picture of the button for a command of the game; null when it has none.
const char* mark_of(const char* binding, bool ps) {
  static const struct { const char *start, *ps, *xbox; } names[] = {
      {"+activate", "SQUARE", "X"},      {"+usereload", "SQUARE", "X"},     {"+reload", "SQUARE", "X"},
      {"+gostand", "CROSS", "A"},        {"+stance", "CIRCLE", "B"},        {"+togglecrouch", "CIRCLE", "B"},
      {"toggleprone", "CIRCLE", "B"},      {"togglecrouch", "CIRCLE", "B"},      {"+prone", "CIRCLE", "B"},
      {"+throw", "L2", "LT"},             {"+speed", "L2", "LT"},             {"+holdbreath", "L3", "L3"},
      {"goprone", "CIRCLE", "B"},          {"gocrouch", "CIRCLE", "B"},          {"lowerstance", "CIRCLE", "B"},
      {"+movedown", "CIRCLE", "B"},        {"+moveup", "CROSS", "A"},            {"raisestance", "CROSS", "A"},
      {"+scores", "BACK", "BACK"},         {"togglemenu", "START", "START"},     {"pause", "START", "START"},
      {"weapprev", "TRIANGLE", "Y"},       {"weapnext", "TRIANGLE", "Y"},     {"+frag", "R1", "RB"},             {"+smoke", "L1", "LB"},
      {"+attack", "R2", "RT"},           {"+speed_throw", "L2", "LT"},      {"+toggleads", "L2", "LT"},
      {"+melee", "R3", "R3"}, {"+changezoom", "R3", "R3"},            {"+sprint", "L3", "L3"},           {"+breath", "L3", "L3"},
      {"+actionslot 1", "D-PAD UP", "D-PAD UP"},     {"+actionslot 2", "D-PAD DOWN", "D-PAD DOWN"},
      {"+actionslot 3", "D-PAD LEFT", "D-PAD LEFT"}, {"+actionslot 4", "D-PAD RIGHT", "D-PAD RIGHT"},
  };
  for (const auto& n : names)
    if (!strncmp(binding, n.start, strlen(n.start))) return button_mark(n.xbox, ps);
  return nullptr;
}

uint8_t g_hudData[0x1ffc];     // player 1's own data while player 2's HUD is drawn: see ShopData
bool g_hudDataOut = false;
void p2_hud_data_back() {
  if (!g_hudDataOut) return;
  g_hudDataOut = false;
  memcpy(reinterpret_cast<void*>(va(0x141f09989)), g_hudData, sizeof g_hudData);
}
bool g_p2Text = false;  // player 2's script HUD is being drawn
using KeyName_t = int(__fastcall*)(int lc, const char* binding, char* out, int size);
int __fastcall hook_key_name(int lc, const char* binding, char* out, int size) {
  const int r = reinterpret_cast<KeyName_t>(va(0x1402adb00))(lc, binding, out, size);
#ifdef MW3SS_TEST
  { static std::string said; const std::string now = std::string(g_p2Text ? "p2 " : "p1 ") + (binding ? binding : "-") + " = " + (out ? out : "-"); if (said.find("|" + now + "|") == std::string::npos && said.size() < 4000) said += "|" + now + "|", logf("key name: %s", now.c_str()); }
#endif
  if (GetCurrentThreadId() != g_mainThread || !binding) return r;
  // driving and boats: the left stick
  const bool move = !strncmp(binding, "+forward", 8) || !strncmp(binding, "+back", 5) || (!strncmp(binding, "+move", 5) && strncmp(binding, "+moveup", 7));
  if (g_local && move && strncmp(binding, "+movedown", 9) && (g_p2Text || p1_on_pad())) {
    snprintf(out, size_t(size), "%s", button_mark("LEFT STICK", p1_ps()));
    return r;
  }
  if (g_local && (!strcmp(out, "F5") || !strcmp(binding, "skip"))) {  // Survival's "ready up": B / Circle
    g_readyShown[g_p2Text] = GetTickCount();
    if (g_p2Text) snprintf(out, size_t(size), "%s", button_mark("B", p2_ps()));
    else if (p1_on_pad()) snprintf(out, size_t(size), "%s", button_mark("B", p1_ps()));
    return r;
  }
  if (!g_p2Text) {
    if (const char* mark = p1_on_pad() ? mark_of(binding, p1_ps()) : nullptr) snprintf(out, size_t(size), "%s", mark);
    return r;
  }
  if (const char* mark = mark_of(binding, p2_ps())) snprintf(out, size_t(size), "%s", mark);
  return r;
}

// The same for the hints that ask for a key by its command (climb, hold breath).
int __fastcall hook_key_of(int lc, const char* binding, char* out, int size) {  // calls of 0x1402b0050
  const int n = reinterpret_cast<KeyName_t>(va(0x1402b0050))(lc, binding, out, size);
#ifdef MW3SS_TEST
  { static std::string said; const std::string now = std::string(g_p2Text ? "p2 " : "p1 ") + (binding ? binding : "-") + " = " + (out ? out : "-"); if (said.find("|" + now + "|") == std::string::npos && said.size() < 4000) said += "|" + now + "|", logf("key of: %s", now.c_str()); }
#endif
  if (GetCurrentThreadId() != g_mainThread || !binding) return n;
  if (!g_p2Text) {
    if (const char* mark = p1_on_pad() ? mark_of(binding, p1_ps()) : nullptr) snprintf(out, size_t(size), "%s", mark);
    return n;
  }
  if (const char* mark = mark_of(binding, p2_ps())) snprintf(out, size_t(size), "%s", mark);
  return n;
}

// The menus remember the results of their expressions (0x14028c670) until one of two counters moves: 0x1425fad74 every
// refresh, 0x1425fad70 when player data changes. After switching between the players' data both must move, or one
// player's texts show the other's numbers.
void menus_recalculate() {
  at<int>(0x1425fad70)++;
  at<int>(0x1425fad74)++;
}

// Player 2's minimap, cash, challenges and so on: pieces of the game's own HUD, which are menus painted by name
// (0x1402abb70) from the HUD's menu list 0x14062d000. Called while player 2's state, area and camera are in place.
// A small text of the mission (new objective) is on the screen. It stands in the corner of the map, which makes way for it,
// as the game does for player 1.
// How long a text has been up; objectives run on the game's clock, which stands while a mission begins.
// The next line is typed when the one before it is complete.
int p2_text_since(int i) {
  int since = 0;
  for (int k = 3; k >= i; k--) {
    const auto& m = g_fx.messages[k];
    if (!m.text[0] || !m.kind || at<int>(0x14252b62c) - m.since > 20000) continue;
    using LocalizeMsg_t = const char* (*)(const char*, const char*, int);
    const char* s = k > i ? reinterpret_cast<LocalizeMsg_t>(va(0x140289a60))(m.text, "game message", 0) : nullptr;
    if (since < m.since) since = m.since;
    if (k == i) return since;
    since += (s ? int(strlen(s)) : 0) * 50 + 150;
  }
  return g_fx.messages[i].since;
}
DWORD p2_text_age(int i) {
  const auto& m = g_fx.messages[i];
  if (!m.kind) return GetTickCount() - m.at;
  const int age = at<int>(0x14252b62c) - p2_text_since(i);
  return age < 0 ? (age < -20000 ? 100000u : 0u) : DWORD(age);
}
bool p2_corner_text() {
  for (int i = 0; i < 4; i++) {
    const auto& m = g_fx.messages[i];
    if (m.text[0] && !m.big && p2_text_age(i) <= (m.kind ? 6700u : 5000u)) return true;
  }
  return false;
}

void paint_p2_hud_menus() {
  static const char* const names[] = {"minimap", "enemies", "waves", "mini_challenge", "credit", "combat_performance",
                                      "unlock_hint", "armory_unlock_hint",
                                      "vehiclehud",       // boxes around targets (drone, missile)
                                      "missilecam_hud",   // the missile's crosshair
                                      "reload", "mantlehint", "holdbreathhint", "invalidcmdhint", "facemaskoverlay"};
  const uintptr_t dc = 0x14062d000;
  const int count = at<int>(dc + 0x1438);
  if (count < 1 || count > 640) return;
  // "Player 1 is flying a missile", which shows that crosshair: here for player 2
  const uint8_t missileWas = at<uint8_t>(0x140547921);
  at<uint8_t>(0x140547921) = (at<uint32_t>(0x14052a084 + 0x10) & 2) != 0;
  // the parts of the client state that tell the map who and where "we" are
  float* angles = reinterpret_cast<float*>(va(0x140539d60));
  float savedAngles[3];
  memcpy(savedAngles, angles, 12);
  memcpy(angles, g_rawAng, 12);
  const int savedClient = at<int>(0x140514584), savedFade = at<int>(0x14053b084);
  at<int>(0x140514584) = 1;
  at<int>(0x14053b084) = at<int>(0x14052a074);  // the map does not fade out
  uint8_t* data = reinterpret_cast<uint8_t*>(va(0x141f09989));  // player data: see ShopData
  memcpy(g_hudData, data, sizeof g_hudData);
  g_hudDataOut = true;
  memcpy(data, reinterpret_cast<void*>(va(0x14252d06c + 16000)), sizeof g_hudData);
  menus_recalculate();
  // What the hints (reload, climb, hold breath, "can't do that") read of player 1 besides the player state.
  const uintptr_t me = 0x14052a084;  // player 2's state is in place here
  const uintptr_t stun = at<int>(me + 0x51c) ? reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(me + 0x518)) : 0;
  const uintptr_t stunWas = at<uintptr_t>(0x1405469a0), lastCmd = 0x1406e2750 + uintptr_t(at<int>(0x1406e4750) & 0x7f) * 0x40 + 4;
  struct Swap { uintptr_t at; int now, was; } swaps[] = {
      {0x140539e9c, at<int>(me + 0x330), 0},                           // selected weapon
      // the middle of the map: where the camera is. The state itself moves 20 times a second only, and the map with it.
      {me + 0x1c, at<int>(g_p2Remote ? me + 0x1c : 0x14054ce6c), 0}, {me + 0x20, at<int>(g_p2Remote ? me + 0x20 : 0x14054ce70), 0},
      {0x140539e30, 0, 0},                                             // objectives screen open
      {0x1405469a8, stun ? at<int>(me + 0x51c) : 0, 0},                // stunned since, for how long
      {0x1405469ac, stun ? at<int>(me + 0x520) : 0, 0},
      {0x1406e2550, at<int>(0x1406e2550) & ~0x10, 0},                  // a menu has the input
      {lastCmd, int((at<uint32_t>(lastCmd) & ~0x2000u) | (g_inLast.buttons & 0x2000u)), 0},  // holding the breath
      {0x140539e68, g_p2Hint.type, 0}, {0x140539e6c, g_p2Hint.weapon, 0}, {0x140539e70, g_p2Hint.time, 0}};
  for (auto& s : swaps) {
    s.was = at<int>(s.at);
    at<int>(s.at) = s.now;
  }
  if (stun) at<uintptr_t>(0x1405469a0) = stun;
  const Half half2 = half_of(2);
  g_half = &half2;
  const bool corner = p2_corner_text();
  for (int i = 0; i < count; i++) {
    const uintptr_t menu = at<uintptr_t>(dc + 0x38 + uintptr_t(i) * 8);
    const char* name = menu ? *reinterpret_cast<const char* const*>(menu + 8) : nullptr;
    if (!name) continue;
    for (const char* want : names)
      if (!strcmp(name, want) && !((g_fx.hideMap || (corner && !classic())) && !strcmp(name, "minimap"))) {
        // target boxes are left out inside the extra camera's picture, which is all of player 2's half (0x140068780)
        const uint8_t extra = at<uint8_t>(0x14054ce60);
        // boxes of targets above player 2's picture would land in player 1's: drawing is limited to the half meanwhile
        const bool boxes = !strcmp(name, "vehiclehud");
        using Clip_t = void(__fastcall*)(int x, int y, int w, int h);
        if (boxes) reinterpret_cast<Clip_t>(va(0x1401d2a30))(half2.x, half2.y, half2.w, half2.h);
        if (boxes) at<uint8_t>(0x14054ce60) = 0;
        reinterpret_cast<char(__fastcall*)(uintptr_t, uintptr_t)>(va(0x1402abb70))(va(dc), menu);
        at<uint8_t>(0x14054ce60) = extra;
        if (boxes) reinterpret_cast<Clip_t>(va(0x1401d2a30))(0, 0, vid_w(), vid_h());
      }
  }
  g_half = nullptr;
  g_p2Hint = {at<int>(0x140539e68), at<int>(0x140539e6c), at<int>(0x140539e70)};  // the game ends them itself
  for (const auto& s : swaps) at<int>(s.at) = s.was;
  at<uintptr_t>(0x1405469a0) = stunWas;
  at<uint8_t>(0x140547921) = missileWas;
  p2_hud_data_back();
  menus_recalculate();
  at<int>(0x14053b084) = savedFade;
  at<int>(0x140514584) = savedClient;
  memcpy(angles, savedAngles, 12);
}

// Player 2's script HUD: money, armour, perks, wave and revive messages, objective markers, ... The server keeps a list
// per player in the playerState (+0x548, 256 items of 0xa8 bytes) and the game draws the list of 0x14052a084
// (0x1400455b0). Player 2's state, 2D area and camera are put in place for the call.
constexpr size_t kPsSize = 0xad54, kHudOffset = 0x548, kHudSize = 0xa8;
bool g_scriptHud = true;  // "!scripthud 0|1"
float g_p2TanX = 1.f;

// Some HUD pictures (the visor of the bomb suit) are lit by the light where the player stands (0x140039240). The game
// sets it once per frame for player 1; what follows in the drawing order uses the new one.
void hud_light(const float* eye, const float* angles, uint32_t* seen) {
  float diffuse[3], v[4][3];
  uint8_t was[0x3c];
  uint8_t* state = reinterpret_cast<uint8_t*>(va(0x14054ddf4));  // light last seen and the fade to the next one; other fades
  memcpy(was, state, sizeof was);
  if (seen) memcpy(state, seen, 16);
  reinterpret_cast<void(__fastcall*)(uintptr_t, const float*, const float*, float*, float*, float*, float*, float*)>(va(0x140039240))(
      va(0x140514580), eye, angles, diffuse, v[0], v[1], v[2], v[3]);
  if (seen) memcpy(seen, state, 16);
  memcpy(state, was, sizeof was);
  reinterpret_cast<void(__fastcall*)(const float*, const float*, const float*, const float*, const float*)>(va(0x1401d1980))(diffuse, v[0], v[1], v[2], v[3]);
}

// Film grain of cameras. Its material takes place and size of the noise from a clock that only runs inside player 1's view:
// for player 2 it stood still, a grey veil. The noise picture alone, in a copy of a plain picture's material, is moved here.
float g_grain[2] = {1.05f, 256.f};  // strength, height of the noise picture on the screen (it is three times as wide); "!grain STRENGTH SIZE"
const char* const kGrains[] = {"overlay_grain", "ac130_overlay_grain", "overlay_static"};  // Predator and turrets, AC-130, its static
void draw_p2_grain(int which, float alpha) {
  static uint64_t copies[3][32];
  static uint64_t taken[3] = {};
  uint64_t* mine = copies[which];
  uint64_t& from = taken[which];
  auto find = reinterpret_cast<const uint64_t*(__fastcall*)(const char*, int)>(va(0x1401c4ba0));
  const uint64_t *plain = find("white", 7), *grain = find(kGrains[which], 7);
  if (!plain || !grain || !grain[13]) return;
  if (from != grain[13] || mine[12] != plain[12] || mine[15] != plain[15]) {
    memcpy(mine, plain, 0x88);
    mine[13] = from = grain[13];  // its table of textures
  }
  static uint32_t seed = 1;
  seed = seed * 1664525u + 1013904223u;
  const Half r = half_of(2);
  const float W = float(r.w), y0 = float(r.y), h = float(r.h), size = g_grain[1] * float(vid_h()) / 1080.f;
  const float u = float(seed >> 24) / 256.f, v = float((seed >> 16) & 255) / 256.f;
  alpha *= g_grain[0];
  const float c[4] = {1, 1, 1, alpha > 1.f ? 1.f : alpha};
  reinterpret_cast<void (*)(float, float, float, float, float, float, float, float, const float*, void*)>(va(0x1401d2090))(
      float(r.x), y0, W, h, u, v, u + W / (size * 3.f), v + h / size, c, mine);
}

// The mission explains the AC-130 (zoom, weapons, enhanced imaging) to player 1 only. As the gunner player 2 gets the same
// three texts, as items like the mission's own: list is player 2's HUD items as they are about to be drawn.
void p2_gunner_hints(uintptr_t ps, int* list) {
  static const char* const texts[3] = {"AC130_HINT_ZOOM", "AC130_HINT_CYCLE_WEAPONS", "AC130_HINT_ENHANCED_VISION"};
  static int level = -1, step = 0, since = 0, index[3];
  static bool done = false;
  const int now = at<int>(0x14052a074), id = at<int>(0x14252b5c4);
  const int ent = p2_camera_turret();
  const uintptr_t def = ent >= 0 ? at<uintptr_t>(0x1404e8e60 + uintptr_t(at<uint8_t>(0x14054eb58 + uintptr_t(ent) * 0x1a8)) * 8) : 0;
  if (!def || at<int>(def + 0x580) != 2 || at<int>(ps + 4) >= 6) return;
  if (id != level || now < since - 10000) {
    level = id;
    step = 0;
    since = now + 8000;
    done = false;
    for (int t = 0; t < 3; t++) {
      index[t] = -1;
      for (int i = 0; i < 0x200 && index[t] < 0; i++) {
        const char* s = at<uint16_t>(0x1406dff62 + uintptr_t(0xb2 + i) * 2) ? reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(0xb2 + i) : nullptr;
        if (s && !strcmp(s, texts[t])) index[t] = i;
      }
    }
  }
  if (step > 2 || now < since) return;
  const bool did = step == 0 ? g_inLast.forward > 60 || g_inLast.forward < -60 : g_p2.prev & (step == 1 ? X_Y : X_X);
  if (!done && (did || now - since > 9500)) {
    done = true;
    since = now;
  }
  float alpha = done ? 1.f - float(now - since) / 400.f : float(now - since) / 500.f;
  if (done && alpha <= 0.f) {
    step++;
    since = now + 600;
    done = false;
    return;
  }
  alpha = (alpha > 1.f ? 1.f : alpha) * (0.675f + 0.275f * cosf(float(now) * 3.14159f / 750.f));
  if (index[step] < 0) return;
  int n = 0;
  while (n < 255 && list[n * 42]) n++;
  if (n >= 255) return;
  int* e = list + n * 42;
  memset(e, 0, 2 * 42 * 4);
  e[0] = 1;
  reinterpret_cast<float*>(e)[2] = -68.f;
  e[4] = 0x7ff;
  reinterpret_cast<float*>(e)[5] = 2.f;
  e[10] = 5;
  e[11] = 0x22;
  e[12] = int(uint32_t(alpha * 255.f) << 24 | 0xffffffu);
  e[33] = index[step];
  e[41] = 7;
}

void draw_p2_script_hud(uintptr_t ps) {
  if (!g_scriptHud) return;
  static uint8_t savedPs[kPsSize], savedPlace[3][0x70], half[0x70], savedView[0x48];
  uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
  uint8_t* view = reinterpret_cast<uint8_t*>(va(0x140534e48));  // viewport[4], tan x, tan y, origin[3], axis[9]
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  memcpy(savedPs, cgPs, kPsSize);
  memcpy(cgPs, reinterpret_cast<void*>(ps), kPsSize);
  show_revive_icon(reinterpret_cast<int*>(cgPs + kHudOffset), 0, at<uintptr_t>(0x141140c30));
  p2_gunner_hints(ps, reinterpret_cast<int*>(cgPs + kHudOffset));

  // The area is the bottom half. Its own top is ignored by the game, so shift the anchors (top and bottom safe edges,
  // centre) and, for items without an anchor (vertical modes 0 and 4..6: raw or full-screen), the items themselves.
  const Half r = half_of(2);
  half_placement(half, 2);
  const float* p = reinterpret_cast<const float*>(half);
  for (int i = 0; i < 3; i++) {
    memcpy(savedPlace[i], reinterpret_cast<void*>(va(places[i])), 0x70);
    memcpy(reinterpret_cast<void*>(va(places[i])), half, 0x70);
  }
  for (int i = 0; i < 256; i++) {
    int* e = reinterpret_cast<int*>(cgPs + kHudOffset + i * kHudSize);
    if (!e[0]) break;
    if (e[0] == 13) continue;  // a marker in the world: x, y, z are world coordinates
    if (e[36] && e[37] > 0) {
      // Typed letter by letter from [36] on, [37] ms each, going away [38] ms later for [39] ms: by a clock that only runs
      // inside player 1's view, so player 2 never saw these at all. Here they fade in and out at those times.
      const int age = at<int>(0x14052a074) - e[36], in = 10 * e[37], hold = e[38], out = e[39] > 0 ? e[39] : 1;
      const float part = age < 0 ? 0.f : age < in ? float(age) / float(in) : age <= hold ? 1.f : age < hold + out ? 1.f - float(age - hold) / float(out) : 0.f;
      for (int c : {12, 13}) e[c] = int((uint32_t(e[c]) & 0xffffffu) | uint32_t(float(uint32_t(e[c]) >> 24) * part) << 24);
      e[36] = e[37] = e[38] = e[39] = 0;
    }
    if (e[0] == 4 && (e[12] & 0xff000000) && at<uint16_t>(0x1406dff62 + uintptr_t(0x11df + e[0x13]) * 2)) {
      const char* picture = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(0x11df + e[0x13]);
      for (int g = 0; picture && g < 3; g++)
        if (!strcmp(picture, kGrains[g])) {
          draw_p2_grain(g, float(uint32_t(e[12]) >> 24) / 255.f);
          e[12] &= 0xffffff;
          break;
        }
    }
  }
  move_hud_items(reinterpret_cast<uintptr_t>(cgPs) + kHudOffset, half, r);

  memcpy(savedView, view, sizeof savedView);
  int* vp = reinterpret_cast<int*>(view);
  memcpy(vp, &r, sizeof r);
  float* fv = reinterpret_cast<float*>(view);
  fv[4] = g_p2TanX * p[8] / float(r.w);
  // The height field of the area was raised to move the centre down (above), and markers use it as their vertical
  // scale: widen the view angle by the same factor so they land where they should.
  fv[5] = g_p2TanY * p[9] / float(r.h);
  memcpy(fv + 6, g_ear2.pos, 12);
  memcpy(fv + 9, g_ear2.axis, 36);

  g_p2Text = true;
  const uintptr_t self = at<uintptr_t>(0x140534dd8);  // our own entity: no marker is drawn for it
  at<uintptr_t>(0x140534dd8) = va(0x14054ea00 + 0x1a8);
  static uint32_t lightSeen[4] = {};
  hud_light(g_ear2.pos, g_rawAng, lightSeen);
  // markers in the world are hidden while flashed: ask that about player 2
  const uintptr_t stunKind = at<uintptr_t>(0x1405469a0);
  const int stunStart = at<int>(0x1405469a8), stunLength = at<int>(0x1405469ac);
  if (const uintptr_t def = reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518))) {
    at<uintptr_t>(0x1405469a0) = def;
    at<int>(0x1405469a8) = at<int>(ps + 0x51c);
    at<int>(0x1405469ac) = at<int>(ps + 0x51c) ? at<int>(ps + 0x520) : 0;
  }
  for (int pass = 0; pass < 3; pass++) reinterpret_cast<IntIntFn_t>(va(0x1400455b0))(0, pass);
  {  // the objectives' own markers with the distance (0x14003aa90): each has a place on the screen that is eased from frame to frame
    static uint64_t mine[32];
    uint64_t theirs[32];
    for (int i = 0; i < 32; i++) {
      uint64_t& place = at<uint64_t>(0x14053b590 + uintptr_t(i) * 0x4f8);
      theirs[i] = place;
      place = mine[i];
    }
    const int catcher = at<int>(0x1406e2550);
    at<int>(0x1406e2550) &= ~0x10;  // not hidden by player 1's shop
    reinterpret_cast<IntFn_t>(va(0x14003aa90))(0);
    at<int>(0x1406e2550) = catcher;
    for (int i = 0; i < 32; i++) {
      uint64_t& place = at<uint64_t>(0x14053b590 + uintptr_t(i) * 0x4f8);
      mine[i] = place;
      place = theirs[i];
    }
  }
  paint_p2_hud_menus();
  if (at<uint32_t>(ps + 0x10) & 2) reinterpret_cast<IntFn_t>(va(0x1400707e0))(0);  // the missile's readouts
  memcpy(cgPs + 0x10c, g_rawAng, 12);
  draw_p2_warnings();  // hidden while flashed, like the markers
  at<uintptr_t>(0x1405469a0) = stunKind;
  at<int>(0x1405469a8) = stunStart;
  at<int>(0x1405469ac) = stunLength;
  at<uintptr_t>(0x140534dd8) = self;
  g_p2Text = false;

  memcpy(view, savedView, sizeof savedView);
  hud_light(reinterpret_cast<float*>(va(0x140534e60)), reinterpret_cast<float*>(va(0x140539d60)), nullptr);
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), savedPlace[i], 0x70);
  memcpy(cgPs, savedPs, kPsSize);
}


// Health bar in the bottom left corner of a player's half.

// Bottom right corner of a player's half, laid out as in a video of the console: the D-pad, to its left the ammo on a line, the weapon's name above, the grenades below. Same for
// both players; player 1's own (hidden in split screen, see hook_menu_paint) is laid out for a full screen.
void draw_ammo_corner(uintptr_t ps, const Half& half) {
  if (ps == at<uintptr_t>(0x141140c30) + 0xb0d8 && (g_p2Remote || g_fx.hideAmmo || p2_camera_turret() >= 0)) return;  // looking through the drone or missile
  const float k = hud_k(), u = k / 1.5f;
  const float cx = float(half.w) - 118 * u, cy = float(half.y + half.h) - 65 * u;  // the same corner in every layout
  draw_grenades(ps, cx, cy);
  draw_equipment(ps, cx, cy);
  const float line[4] = {1, 1, 1, 0.45f};
  hud_rect(cx - 250 * u, cy + 12 * u, 185 * u, fmaxf(1, 1.3f * u), line);
  for (int i = 0; i < 16; i++) {  // the foot of the arc around the D-pad
    const float a = float(i) * 0.05f, c[4] = {1, 1, 1, 0.45f * (1 - float(i) / 16)};
    hud_rect(cx - 66 * u * cosf(a), cy + 10 * u - 66 * u * sinf(a), fmaxf(1, 1.6f * u), 3.4f * u, c);
  }
  const int w = at<int>(ps + 0x330);
  if (!(w & 0xff) || !weapon_def(w)) return;
  const float white[4] = {1, 1, 1, 0.85f};
  const char alt = char((at<int>(ps + 0x334) >> 15) & 1);
  const unsigned key = unsigned(reinterpret_cast<ClipKey_t>(va(0x14001f7e0))(unsigned(w), alt));
  const unsigned ammoKey = unsigned(reinterpret_cast<ClipKey_t>(va(0x14001f5a0))(unsigned(w), alt));
  int clip = 0, left = 0, reserve = 0;  // {clip key, left hand, right hand} at +0x3cc, {ammo key, count} at +0x354
  for (int i = 0; i < 15; i++) {
    if (at<int>(ps + 0x3cc + i * 0xc) == int(key)) {
      clip = at<int>(ps + 0x3cc + i * 0xc + 4);
      left = at<int>(ps + 0x3cc + i * 0xc + 8);
    }
    if (at<int>(ps + 0x354 + i * 8) == int(ammoKey)) reserve = at<int>(ps + 0x354 + i * 8 + 4);
  }
  char label[256] = "", ammo[32];
  reinterpret_cast<char*(__fastcall*)(uint32_t, char, char*, int)>(va(0x140071790))(uint32_t(w), alt, label, sizeof label);
  if (!label[0]) weapon_label(w, label, 48);
  if (at<int>(weapon_def(w) + 0x60) != 0 && !reserve) snprintf(ammo, sizeof ammo, "%d", clip);  // equipment: just how many
  else if (const int k = weapon_slot(ps, w); k >= 0 && at<uint8_t>(ps + 0x270 + k * 0xc + 1)) snprintf(ammo, sizeof ammo, "%d | %d / %d", left, clip, reserve);
  else snprintf(ammo, sizeof ammo, "%d / %d", clip, reserve);
  if (at<int>(weapon_def(w) + 0x54) == 4) ammo[0] = 0;  // a riot shield has none
  if (!strchr(label, '_')) {  // else a script tool such as the missile control: only an internal name and a dummy count
    // red when the clip is nearly empty, by the gun's own limit (0x14004f730)
    const int full = reinterpret_cast<int(__fastcall*)(uintptr_t, uint32_t, uint8_t)>(va(0x140024c40))(ps, uint32_t(w), uint8_t(alt));
    const bool few = at<int>(weapon_def(w) + 0x60) == 0 && ammo[0] && full > 0 && float(clip) <= float(full) * at<float>(weapon_def(w) + 0x6bc);
    const float red[4] = {1, 0.3f, 0.25f, 0.95f};
    const float right = cx - 106 * u, size = 0.58f * k;
    hud_text(ammo, right - hud_width(ammo, size), line_in(cy - 15 * u, 20 * u, size), size, few ? red : white);
    hud_text(label, right - hud_width(label, 0.35f * k), cy - 24 * u, 0.35f * k, white);
  }
}

// During a restart or load the client's string table (names of pictures and texts the HUD refers to) is empty for some
// frames while the server still has the old HUD lists: drawing player 2's then reads null names.
// Text 0x889 (a setting of the map) is read by the game without a look whether it is there (0x1400384a0). It is on every
// map while a match runs; without it the table is being emptied for a restart.
#ifdef MW3SS_TEST
DWORD g_goneUntil = 0;
void gone_test() {
  static DWORD since = 0;  // the setting has to be there on every map
  static bool said = false;
  if (at<int>(0x1406e2558) != 6 || at<uint16_t>(0x1406dff62 + 0x889 * 2) || GetTickCount() < g_goneUntil) since = GetTickCount(), said = false;
  else if (!said && GetTickCount() - since > 1500) said = true, logf("FAILED: this map has no setting 0x889");
  constexpr int kFirst = 0x92, kCount = 0x1a00 - 0x92;
  static uint16_t was[kCount];
  static bool gone = false;
  uint16_t* list = &at<uint16_t>(0x1406dff62 + kFirst * 2);
  if (GetTickCount() < g_goneUntil) {
    if (!gone) memcpy(was, list, sizeof was), memset(list, 0, sizeof was), gone = true;
  } else if (gone) {
    memcpy(list, was, sizeof was);
    gone = false;
  }
}
#endif
bool map_settings_gone() {
  return at<int>(0x1406e2558) == 6 && !at<uint16_t>(0x1406dff62 + 0x889 * 2);
}
// Every text and picture name of the map comes from 0x140078c20, which gives nothing for an entry that is gone; most of
// the game reads the answer without a look. While the table is empty the answer is an empty text.
const char* __fastcall hook_map_string(uint32_t id) {  // 0x140078c2e
  if (!id && g_local && !at<uint16_t>(0x1406dff62 + 0x889 * 2)) return "";
  return reinterpret_cast<const char*(__fastcall*)(uint32_t)>(va(0x140255a60))(id);
}
// The two calls of 0x1400384a0, for either player: nothing to draw in that moment.
void __fastcall hook_marker(int lc, int kind, uintptr_t a, uintptr_t b, uintptr_t c) {  // 0x140052f83, 0x140053275
  if (!at<uint16_t>(0x1406dff62 + 0x889 * 2)) return;
  reinterpret_cast<void(__fastcall*)(int, int, uintptr_t, uintptr_t, uintptr_t)>(va(0x1400384a0))(lc, kind, a, b, c);
}
// The same with the texts of HUD items: one that is gone is empty, not a crash.
const char* __fastcall hook_hud_words(const char* text, const char* what, int mode) {  // 0x1400473d6, 0x140048213
  if (!text) return "";
  return reinterpret_cast<const char*(__fastcall*)(const char*, const char*, int)>(va(0x140289a60))(text, what, mode);
}
bool client_strings_ready() {
  if (map_settings_gone()) return false;
  if (at<int>(0x1406e2558) != 6 || !at<uint16_t>(0x1406dff62 + 0x91 * 2)) return false;
  const int* e = reinterpret_cast<const int*>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x548);
  for (int i = 0; i < 256 && e[0]; i++, e += 0xa8 / 4)
    if (e[0x13] > 0 && e[0x13] < 0x80 && !at<uint16_t>(0x1406dff62 + uintptr_t(0x11df + e[0x13]) * 2)) return false;
  return true;
}

// Blinded by a flashbang: the state is in each player's playerState (+0x518 kind, +0x51c start, +0x520 length); the
// game whitens the main view only (0x14005f7c0). Same fade here.
void draw_p2_flashed(uintptr_t ps, float top, float w, float h) {
  const int start = at<int>(ps + 0x51c), length = at<int>(ps + 0x520);
  const int left = start + length - at<int>(0x14052a074);
  if (!start || length < 1 || left < 1 || left > length) return;
  const int* def = reinterpret_cast<const int*>(reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518)));
  if (!def || def[4] != 1) return;  // 1: flashed; others only blur and shake
  // fade over the time the game keeps the frozen picture (def[3]); its white fade (def[2]) is longer than the blinding
  const float f = def[3] > 0 && left < def[3] ? float(left) / float(def[3]) : 1.f;
  const float white[4] = {1, 1, 1, (sinf((f - 0.5f) * 3.14159265f) + 1.f) * 0.5f};
  hud_rect(0, top, w, h, white);
}

struct DataRef { uintptr_t def, type; uint32_t offset, error; };  // a field of sp/playerdata.def
// The markers of the Survival shops on a player's minimap (the game shows them in the world only). Same picture as the
// marker, placed as the game places things on the turning map (0x140037a90), at the rim when out of range.
bool player_flashed(uintptr_t ps);
void draw_map_shops(const int* list, const Half& r, const float eye[3], float yaw) {
  const float s = float(vid_h() / 2) / 480.f * kMapScale * g_hudMul, top = float(r.y);
  float size = 100.f * s, half = size / 2;
  const float k = hud_k();
  float cx = 24 * k + 2 * s + half, cy = top + 24 * k + 2 * s + half;
  if (classic()) classic_map(r, &cx, &cy, &size), half = size / 2, cx += half - g_ox, cy += half;
  const float scale = size / at<float>(at<uintptr_t>(0x1404f7938) + 0x10);
  const float c = cosf(yaw / 57.29578f), n = sinf(yaw / 57.29578f);
  for (int i = 0; i < 256 && list[0]; i++, list += 0xa8 / 4) {
    if (list[0] != 13 || list[4] != 0x7ff || !(uint32_t(list[12]) >> 24)) continue;
    char name[64];
    if (!reinterpret_cast<int(__fastcall*)(int, int, char*, int)>(va(0x140053cf0))(0, list[0x13], name, sizeof name)) continue;
    void* icon = reinterpret_cast<void*(__fastcall*)(const char*, int)>(va(0x1401c4ba0))(name, 7);
    if (!icon) continue;
    const float* pos = reinterpret_cast<const float*>(list + 1);
    const float dx = (pos[0] - eye[0]) * scale, dy = (pos[1] - eye[1]) * scale;
    float x = dx * n - dy * c, y = -dy * n - dx * c;
    const float lim = half - 5 * k, m = fabsf(x) > fabsf(y) ? fabsf(x) : fabsf(y);
    if (m > lim) {
      x *= lim / m;
      y *= lim / m;
    }
    const float w = 14 * k, white[4] = {1, 1, 1, 1};
    draw_pic(cx + x - w / 2, cy + y - w / 2, w, w, 0, 0, 1, 1, white, icon);
  }
}

void classic_frame() {  // black around the two pictures
  const float black[4] = {0, 0, 0, 1};
  const Half a = half_of(g_place & 1 ? 2 : 1), b = half_of(g_place & 1 ? 1 : 2);  // the upper, the lower
  const float w = float(vid_w());
  hud_rect(float(a.w), 0, w - float(a.w), float(a.h), black), hud_rect(0, float(b.y), float(b.x), float(b.h), black), hud_rect(0, float(a.h), w, float(b.y - a.h), black);
}
void draw_p1_map() {  // player 1's HUD is drawn inside their picture, which the map now stands beside. Everything of player 1 is in place again here
  if (game_menu_up() || g_menu.open || player_flashed(0x14052a084)) return;
  const uintptr_t dc = 0x14062d000;
  static uint8_t saved[3][0x70], place[0x70];
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  const Half r = half_of(1);
  half_placement(place, 1);
  for (int i = 0; i < 3; i++) memcpy(saved[i], reinterpret_cast<void*>(va(places[i])), 0x70), memcpy(reinterpret_cast<void*>(va(places[i])), place, 0x70);
  g_half = &r;
  const int count = at<int>(dc + 0x1438);
  for (int i = 0; i < count && count <= 640; i++) {
    const uintptr_t menu = at<uintptr_t>(dc + 0x38 + uintptr_t(i) * 8);
    const char* const name = menu ? *reinterpret_cast<const char* const*>(menu + 8) : nullptr;
    if (name && !strcmp(name, "minimap")) reinterpret_cast<char(__fastcall*)(uintptr_t, uintptr_t)>(va(0x1402abb70))(va(dc), menu);
  }
  g_half = nullptr;
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), saved[i], 0x70);
}

// "P1" / "P2" above the partner's head, in each player's half. Small, one colour per player, seen through walls so the
// two can find each other; fainter when the partner is close.
void draw_partner_tag(const char* text, const float* rgb, const float head[3], const float eye[3], const float axis[9], float tanX,
                      float tanY, const Half& r) {
  float d[3], v[3] = {};
  for (int i = 0; i < 3; i++) d[i] = head[i] - eye[i];
  for (int r = 0; r < 3; r++)
    for (int i = 0; i < 3; i++) v[r] += d[i] * axis[r * 3 + i];  // forward, left, up
  if (v[0] < 20.f || tanX <= 0 || tanY <= 0) return;
  const float w = float(r.w), h = float(r.h), top = float(r.y);
  const float nx = -v[1] / v[0] / tanX, ny = -v[2] / v[0] / tanY;
  if (nx < -0.97f || nx > 0.97f || ny < -0.93f || ny > 0.95f) return;
  g_ox = float(r.x);
  const float scale = 0.32f * hud_k(), x = (nx + 1) * 0.5f * w, y = top + (ny + 1) * 0.5f * h;
  const float near01 = v[0] < 150.f ? v[0] / 150.f : 1.f;
  const float c[4] = {rgb[0], rgb[1], rgb[2], 0.35f + 0.5f * near01};
  hud_text(text, x - hud_width(text, scale) / 2, y, scale, c);
  g_ox = 0;
}

bool player_flashed(uintptr_t ps);
void draw_partner_tags(uintptr_t ps2) {
  static const float blue[3] = {0.5f, 0.8f, 1.f}, orange[3] = {1.f, 0.72f, 0.3f};
  const uintptr_t ps1 = at<uintptr_t>(0x141140c30);  // the server's state of player 1
  float head[3];
  if (!game_menu_up() && !player_flashed(ps1) && at<int>(ps2 + 0x160) > 0 && (at<uint8_t>(0x14054ea00 + 0x1a8 + 0x18c) & 1)) {
    for (int i = 0; i < 3; i++) head[i] = at<float>(0x14054ea00 + 0x1a8 + 0x18 + i * 4);  // as drawn in player 1's view
    head[2] += at<float>(ps2 + 0x11c) + 16.f;
    draw_partner_tag("P2", orange, head, reinterpret_cast<float*>(va(0x140534e60)), reinterpret_cast<float*>(va(0x140534e6c)),
                     at<float>(0x140534e58), at<float>(0x140534e5c), half_of(1));
  }
  if (g_ear2Valid && !shop_on_top() && !player_flashed(ps2) && at<int>(ps1 + 0x160) > 0) {
    for (int i = 0; i < 3; i++) head[i] = at<float>(0x14052a084 + 0x1c + i * 4);
    head[2] += at<float>(0x14052a084 + 0x11c) + 16.f;
    draw_partner_tag("P1", blue, head, g_ear2.pos, g_ear2.axis, g_p2TanX, g_p2TanY, half_of(2));
  }
}

#ifdef MW3SS_TEST
// Test builds only: a dot where player 2's aim assist aims, and how strong it is there (green: on the target).
bool g_aimDot = false;  // "!aimdot 1"
void draw_aim_dot(float top) {
  if (!g_aimDot) return;
  if (g_p2Remote || !g_ear2Valid) return;
  static AimTarget list[64];
  AimView view{g_ear2.pos, {}, {}, g_p2TanX, g_p2TanY, 1};
  aim_axis(g_rawAng[0], g_rawAng[1], view.axis);
  const int n = aim_targets(1, view, list);
  if (!n) return;
  const AimTarget& t = list[0];
  float d[3], v[3] = {};
  for (int i = 0; i < 3; i++) d[i] = t.at[i] - g_ear2.pos[i];
  for (int r = 0; r < 3; r++)
    for (int i = 0; i < 3; i++) v[r] += d[i] * g_ear2.axis[r * 3 + i];
  if (v[0] < 10) return;
  const float w = float(half_of(2).w), h = float(half_of(2).h);
  const float x = (1 - v[1] / v[0] / g_p2TanX) * 0.5f * w, y = (1 - v[2] / v[0] / g_p2TanY) * 0.5f * h;
  if (x < 0 || x > w || y < 0 || y > h) return;
  const float on[4] = {0.2f, 1, 0.2f, 1}, off[4] = {1, 0.2f, 1, 1};
  hud_rect(x - 3, top + y - 3, 6, 6, aim_find(list, n, view, 1e6f, 90, 90, false) ? on : off);
}
#endif

// Objective texts as the game types them for player 1 (0x14007a320): letter by letter, glowing, scrambled away at the end.
void draw_typed(const char* s, float x, float y, int kind, int since) {
  using Font_t = uint8_t*(__fastcall*)(int, int, float);
  using Typed_t = void(__fastcall*)(const char* text, int size, int first, int count, void* font, float x, float y, float xs, float ys,
                                    const float* rgba, int style, const float* glow, int start, int letter, int decay, int decayFor, void* a, void* b);
  static char text[512];
  auto number = [](uintptr_t dvar) { return at<int>(at<uintptr_t>(dvar) + 0x10); };
  const int age = at<int>(0x14252b62c) - since, letter = number(0x140641388) > 0 ? number(0x140641388) : 50, decay = number(0x1406413f8), decayFor = number(0x140641518);
  if (age < 0 || age > decay + decayFor) return;
  // The clock the game's own typing goes by only runs inside player 1's view, so the letters are chosen here.
  int n = 0;
  const int typed = age / letter, step = age / 40;
  for (; s[n] && n < typed && n < int(sizeof text) - 2; n++) {
    text[n] = s[n];
    if (age <= decay || s[n] == ' ') continue;
    const unsigned h = (unsigned(n) * 2654435761u) >> 16;  // every letter has its moment: scrambled first, then gone
    const int gone = int(h % unsigned(decayFor > 0 ? decayFor : 1)), left = gone - (age - decay);
    if (left <= 0) text[n] = ' ';
    else if (left < 120) text[n] = char('A' + (h + unsigned(step) * 7u) % 58u);
  }
  if (s[n] && n == typed) text[n] = char('!' + unsigned(step * 37 + n) % 90u), n++;
  text[n] = 0;
  uint8_t* font = reinterpret_cast<Font_t>(va(0x14029b4a0))(0, 6, 1.f);
  if (!font) return;
  const float size = 12.77f * hud_k() / float(*reinterpret_cast<int*>(font + 8)), white[4] = {1, 1, 1, 1};
  const uintptr_t glow = at<uintptr_t>(kind == 2 ? 0x1406419e8 : kind == 3 ? 0x140641a68 : 0x140641908) + 0x10;
  reinterpret_cast<Typed_t>(va(0x1401d1c00))(text, int(sizeof text), 0, int(strlen(text)), font, g_ox + x, y, size, size, white, 3,
                                             reinterpret_cast<const float*>(va(glow)), 0, 0, 0, 0, nullptr, nullptr);
}

void draw_p2_messages(float top, float w, float h) {  // texts the mission shows player 2: big ones in the middle, others at the top left
  const float k = hud_k();
  float yBig = top + h * 0.3f, ySmall = top + 44.6f * k;
  for (int i = 3; i >= 0; i--) {
    const auto& m = g_fx.messages[i];
    const DWORD age = p2_text_age(i);
    if (!m.text[0] || age > (m.kind ? 6700u : 5000u)) continue;
    using LocalizeMsg_t = const char* (*)(const char*, const char*, int);
    const char* s = reinterpret_cast<LocalizeMsg_t>(va(0x140289a60))(m.text, "game message", 0);
    if (!s || !*s) continue;
    const float a = age > 4000 ? float(5000 - age) / 1000.f * 0.9f : 0.9f, white[4] = {1, 1, 1, a}, pale[4] = {0.8f, 1, 0.8f, a};
    if (m.big) {
      hud_text(s, (w - hud_width(s, 0.4f * k)) / 2, yBig, 0.4f * k, white);
      yBig += 22 * k;
    } else if (m.kind) {
      draw_typed(s, 28 * k, ySmall, m.kind, p2_text_since(i));
      ySmall += 12.6f * k;
    } else {
      hud_text(s, 28 * k, ySmall, 0.32f * k, pale);  // in the map's corner, see p2_corner_text
      ySmall += 18 * k;
    }
  }
}

bool p1_remote() { return (at<uint32_t>(0x14052a084 + 0x10) & 2) || (at<uint32_t>(0x14052a084 + 0x14) & 4); }

// Old pictures mixed into the new one, for player 2 (for player 1: 0x140069ca0, 0x14005f7c0): the thermal cameras and
// stun grenades leave trails, a flashbang freezes the last picture and lets it fade away. The game's copy of a part of
// the screen does nothing on PC (0x14018a870) and its drawing starts at the top left corner, so: copy the whole screen
// (0x1401d2980) once both halves are there, before player 2's HUD, and draw the lower half of the copy ourselves.
// Player 2's own old picture. Copied and used on the drawing thread, inside the game's drawing commands: "copy the screen"
// with the numbers 8 (copy) and 9 (let go of it), and the drawing of the old picture with 8 as its left edge.
IDirect3DTexture9* g_oldTexture = nullptr;
uint8_t g_oldImage[0x80];  // looks like the game's image, with our texture
using DrawCommand_t = void(__fastcall*)(uintptr_t* at);
DrawCommand_t g_origCopyScreen = nullptr, g_origDrawOld = nullptr;
void old_texture_free() {
  if (g_oldTexture) g_oldTexture->Release();
  g_oldTexture = nullptr;
}
// Player 1's old picture (trails of thermal pictures, a flash): the game takes it from the top left corner of the screen, where player 2 may be.
void hook_old_quad(void* material, float x, float y, float w, float h, float u, float v, float u2, float v2, uint32_t rgba, int pass) {  // calls of 0x140188750
  if (g_split) {
    const Half r = half_of(1);
    const float du = float(r.x) / float(vid_w()), dv = float(r.y) / float(vid_h());
    u += du, u2 += du, v += dv, v2 += dv;
  }
  reinterpret_cast<void (*)(void*, float, float, float, float, float, float, float, float, uint32_t, int)>(va(0x140188750))(material, x, y, w, h, u, v, u2, v2, rgba, pass);
}
void __fastcall hook_copy_screen(uintptr_t* cmd) {  // 0x14018a780
  const int id = reinterpret_cast<int*>(*cmd)[1];
  if (id < 8) return g_origCopyScreen(cmd);
  if (at<int>(0x1415e504c)) reinterpret_cast<Void_t>(va(0x140196280))();  // what is still to be drawn
  if (id == 9) {
    old_texture_free();
  } else if (const uintptr_t image = at<uintptr_t>(0x141bb6e00)) {
    const uintptr_t target = at<uintptr_t>(0x14040ec20);
    auto device = *reinterpret_cast<IDirect3DDevice9**>(target + 0x110);
    auto from = at<IDirect3DSurface9*>(0x141bb6e08 + uintptr_t(*reinterpret_cast<int*>(target + 0xbd8)) * 0x20);
    auto theirs = *reinterpret_cast<IDirect3DTexture9**>(image);
    if (!g_oldTexture && theirs) {
      D3DSURFACE_DESC d{};
      theirs->GetLevelDesc(0, &d);
      const HRESULT r = device->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format, D3DPOOL_DEFAULT, &g_oldTexture, nullptr);
      if (FAILED(r)) g_oldTexture = nullptr, logf("old picture for player 2: failed %lx", (unsigned long)r);
      memcpy(g_oldImage, reinterpret_cast<void*>(image), sizeof g_oldImage);
      *reinterpret_cast<IDirect3DTexture9**>(g_oldImage) = g_oldTexture;
    }
    IDirect3DSurface9* to = nullptr;
    if (g_oldTexture && from && SUCCEEDED(g_oldTexture->GetSurfaceLevel(0, &to))) {
      device->StretchRect(from, nullptr, to, nullptr, D3DTEXF_LINEAR);
      to->Release();
    }
  }
  *cmd += *reinterpret_cast<uint16_t*>(*cmd + 2);
}
void __fastcall hook_draw_old(uintptr_t* cmd) {  // 0x1401868f0
  const bool ours = reinterpret_cast<float*>(*cmd)[4] == 8.f;
  g_origDrawOld(cmd);
  if (ours && g_oldTexture) at<uintptr_t>(0x1415e8ff0) = reinterpret_cast<uintptr_t>(g_oldImage);
}
void hook_before_reset() {  // 0x1401b9d00, called before the game resets the graphics device: nothing of ours may be left
  old_texture_free();
  reinterpret_cast<Void_t>(va(0x1401b9d00))();
}
void p2_old_picture(uintptr_t ps, float top, float w, float h) {
  static int frozenFor = 0;     // the flash the frozen picture belongs to
  static DWORD last = 0;        // when the last picture for a trail was taken
  static int lastTime = 0;
  static DWORD usedAt = 0;
  if (!g_smear) return;
  static bool have = false;
  auto copy = [&] {
    reinterpret_cast<void(__fastcall*)(int)>(va(0x1401d2980))(8);
    have = true;
    usedAt = GetTickCount();
  };
  if (have && GetTickCount() - usedAt > 2000) {  // not needed any more
    have = false;
    reinterpret_cast<void(__fastcall*)(int)>(va(0x1401d2980))(9);
  }
  auto draw = [&](uintptr_t material, const float* c) {
    // the game's own command makes the copy the current picture; here it draws nothing itself
    reinterpret_cast<void(__fastcall*)(float, float, float, float, float, float)>(va(0x1401d1ac0))(0, 0, 8, 0, 0, 0);
    draw_pic(0, top, w, h, g_ox / float(vid_w()), top / float(vid_h()), (g_ox + w) / float(vid_w()), (top + h) / float(vid_h()), c, at<void*>(material));
  };
  const int now = at<int>(0x14052a074), start = at<int>(ps + 0x51c), length = at<int>(ps + 0x520), left = start + length - now;
  const int* def = start && length > 0 && left > 0 && left <= length ? reinterpret_cast<const int*>(reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(at<int>(ps + 0x518))) : nullptr;
  if (def && def[4] == 1) {  // flashed
    last = 0;
    if (frozenFor != start) {
      frozenFor = start;
      copy();
      return;
    }
    auto wave = [&](int over) {
      const float f = over > 0 && left < over ? float(left) / float(over) : 1.f;
      return (sinf((f - 0.5f) * 3.14159265f) + 1.f) * 0.5f;
    };
    usedAt = GetTickCount();
    const float white = wave(def[2]), c[4] = {white, white, white, wave(def[3])};
    draw(0x141887dd8, c);
    return;
  }
  int ms = 0;  // how long a picture takes to fade to a hundredth
  if (def && def[4] == 0) ms = left < def[0] ? int(float(left) / float(def[0]) * float(def[1]) + 0.5f) : def[1];
  if (at<uint8_t>(0x14054dd18)) {
    const int thermal = at<int>(at<uintptr_t>(0x1406401f8) + 0x10);
    if (thermal > ms) ms = thermal;
  }
  if (ms < 1 || !p2_can_smear()) {
    last = 0;
    return;
  }
  const DWORD tick = GetTickCount();
  const int gone = now - lastTime;
  if (last && tick - last < 200 && gone >= 0 && gone < ms) {
    float a = powf(0.01f, float(gone) / float(ms));
    const float c[4] = {1, 1, 1, a > 0.99f ? 0.99f : a};
    draw(0x141887dd0, c);
  }
  copy();
  last = tick;
  lastTime = now;
}

// The colours of people in a thermal picture (r_thermalColorOffset, Scale, DetailScale): the game sets them for its main
// view (0x1401d7480) but not for the extra camera, where people came out black.
void __fastcall hook_pip_thermal_colors(int index, uintptr_t scene) {  // 0x1401d8038
  if (g_split) {
    float* c = reinterpret_cast<float*>(scene + 0x740);
    c[0] = at<float>(at<uintptr_t>(0x1418850d0) + 0x10);
    c[1] = at<float>(at<uintptr_t>(0x1418850c8) + 0x10);
    c[2] = at<float>(at<uintptr_t>(0x1418850d8) + 0x10);
    c[3] = 0.f;
  }
  reinterpret_cast<void(__fastcall*)(int, uintptr_t)>(va(0x1401d8910))(index, scene);
}

// Fog is kept for each camera (0x118 bytes from 0x141887ff4, which one is in use at 0x141888454), but missions set it for the
// first only: the extra camera drew without. It gets the same.
void __fastcall hook_pip_fog(int lc) {  // 0x14005483c
  const uint32_t view = *reinterpret_cast<uint32_t*>(at<uintptr_t>(0x141896b80) + 0x41a30);
  if (g_split && view > 0 && view < 4 && !g_fx.ownFog) {
    memcpy(reinterpret_cast<void*>(va(0x141887ff4 + view * 0x118)), reinterpret_cast<void*>(va(0x141887ff4)), 0x118);
    at<int>(0x141888454 + view * 4) = at<int>(0x141888454);
    // Thermal cameras have a fog of their own on many maps (0x14006c450); it follows player 1's view. When only one of the
    // two looks through one, player 2 gets the other fog: the thermal one, or the normal one the game has put aside.
    const bool mine = at<uint8_t>(0x14054dd18), theirs = at<uint8_t>(0x140547920);
    if (mine != theirs && at<uint8_t>(0x140547929)) {
      uint8_t* to = reinterpret_cast<uint8_t*>(va(0x1418880d4 + view * 0x118));
      memcpy(to, reinterpret_cast<void*>(va(mine ? 0x140547964 : 0x14054792c)), 0x38);
      memset(to, 0, 8);  // no fading over
    }
  }
  const bool haze = g_split && g_local && view > 0 && view < 4 && g_fx.hasHaze && at<uint8_t>(0x14054dd18);
  uint8_t* slots = reinterpret_cast<uint8_t*>(va(0x141887ff4 + view * 0x118));  // the two kept, now, and where it goes
  uint8_t slotsWas[0x118], fog[0x38] = {};
  if (haze) {  // laid out as 0x1401b74b0 does it
    memcpy(slotsWas, slots, sizeof slotsWas);
    const float* v = g_fx.haze;
    auto c = [](float f) { return uint32_t(f <= 0.f ? 0 : f >= 1.f ? 255 : int(f * 255.f + 0.5f)); };
    *reinterpret_cast<uint32_t*>(fog + 8) = 0xff000000u | c(v[1]) << 16 | c(v[2]) << 8 | c(v[3]);
    *reinterpret_cast<float*>(fog + 0xc) = v[4];
    *reinterpret_cast<float*>(fog + 0x10) = v[5];
    *reinterpret_cast<float*>(fog + 0x14) = v[6];
    *reinterpret_cast<uint32_t*>(fog + 0x1c) = *reinterpret_cast<uint32_t*>(fog + 8);
    for (int at0 : {0x38, 0x70, 0xe0}) memcpy(slots + at0, fog, sizeof fog);
  }
  reinterpret_cast<IntFn_t>(va(0x1401da600))(lc);
  if (haze) memcpy(slots, slotsWas, sizeof slotsWas);
  // no fog in the missile, and none in thermal pictures on maps without a fog of their own for them (0x14006a9b0)
  if (g_split && g_local && at<uintptr_t>(0x141140c30)) {
    const bool missile = at<uint32_t>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x10) & 2;
    if (missile || (at<uint8_t>(0x14054dd18) && !at<uint8_t>(0x140547929) && !haze)) reinterpret_cast<Void_t>(va(0x1401d6ae0))();
  }
}
// Which cameras show an effect meant for some players only (snow around a player, for instance): the game asks this about
// player 1; player 2 looks through the extra camera, bit 2.
int __fastcall hook_fx_viewers(uint32_t players) {  // calls of 0x14004a390
  int cameras = reinterpret_cast<int(__fastcall*)(uint32_t)>(va(0x14004a390))(players);
  if (g_local && (players & 2)) cameras |= 4;
  return cameras;
}

void draw_shield_cracks(uintptr_t ps, float top, float w, float h);
#ifdef MW3SS_TEST
bool g_handLog = false;
int g_camLog = 0;  // "!camlog PLAYER": turn (1/100 degree) and way of a camera per ms, frame by frame
int g_camLogOf = 2;
void cam_log() {
  static float dir[9], pos[3];
  static int time = 0, n = 0;
  static char line[1900];
  if (g_camLog <= 0) return;
  const float* e = g_camLogOf == 2 ? g_ear2.pos : reinterpret_cast<float*>(va(0x140534e60));
  const float* f = g_camLogOf == 2 ? g_ear2.axis : reinterpret_cast<float*>(va(0x140534e6c));
  const int now = at<int>(0x14052a074), ms = now - time;
  if (g_camLog == 60) n = 0;
  else if (ms > 0) {
    float a = 0, b = 0;
    for (int i = 3; i < 9; i++) a += (f[i] - dir[i]) * (f[i] - dir[i]) * 0.5f;
    for (int i = 0; i < 3; i++) b += (e[i] - pos[i]) * (e[i] - pos[i]);
    n += snprintf(line + n, sizeof line - n, "%.1f/%.2f ", sqrtf(a) * 5730.f / float(ms), sqrtf(b) / float(ms));
  }
  memcpy(dir, f, 36);
  memcpy(pos, e, 12);
  time = now;
  if (!--g_camLog) logf("camera p%d: %s", g_camLogOf, line);
}
#endif
void draw_p2_hud() {
#ifdef MW3SS_TEST
  cam_log();
  if (g_local && at<uintptr_t>(0x141140c30)) {  // "!handlog 1": what the hands of both players do
    static int was[2][5];
    for (int p = 0; p < 2 && g_handLog; p++) {
      const uintptr_t s = at<uintptr_t>(0x141140c30) + uintptr_t(p) * 0xb0d8;
      const int now[5] = {at<int>(s + 0x330), at<int>(s + 0x20c), at<int>(s + 0x1fc), at<int>(s + 0x334), at<int>(s + 4)};
      if (memcmp(now, was[p], sizeof now)) logf("hands p%d: weapon %x state %d anim %x flags %x pm %d time %d", p + 1, now[0], now[1], now[2], now[3], now[4], at<int>(s + 0x200));
      memcpy(was[p], now, sizeof now);
    }
  }
  if (g_local && at<uintptr_t>(0x141140c30) && g_camLog > 0) {
    static int seen[2];
    for (int p = 0; p < 2; p++) {
      const uintptr_t s = at<uintptr_t>(0x141140c30) + uintptr_t(p) * 0xb0d8;
      if (!(at<uint32_t>(s + 0x14) & 4) || at<int>(s) == seen[p]) continue;
      seen[p] = at<int>(s);
      const int ent = at<int>(s + 0x19c);
      const uintptr_t c = 0x14054ea00 + uintptr_t(ent) * 0x1a8;
      auto F = [&](uintptr_t a) { return at<float>(a); };
      logf("raw p%d t %d cg %d ang %.2f %.2f %.2f delta %.2f %.2f link %.2f %.2f %.2f drone %.2f %.2f %.2f clamp %.1f %.1f", p + 1, at<int>(s), at<int>(0x14052a074), F(s + 0x10c),
           F(s + 0x110), F(s + 0x114), F(s + 0x60), F(s + 0x64), F(s + 0x184), F(s + 0x188), F(s + 0x18c), F(c + 0x24), F(c + 0x28), F(c + 0x2c), F(s + 0x12c), F(s + 0x130));
      if (p == 0) logf("client p1 ang %.2f %.2f %.2f link %.2f %.2f %.2f view %.2f %.2f %.2f", F(0x14052a190), F(0x14052a194), F(0x14052a198), F(0x14052a208), F(0x14052a20c), F(0x14052a210), F(0x140539d60), F(0x140539d64), F(0x140539d68));
    }
  }
  if (g_local && at<uintptr_t>(0x141140c30)) {  // in flight: where the cameras are against their missile, once everything has moved
    static DWORD said = 0;
    for (int p = 0; p < 2 && GetTickCount() - said > 250; p++) {
      const uintptr_t mine = p ? at<uintptr_t>(0x141140c30) + 0xb0d8 : 0x14052a084;
      if (at<uint32_t>(mine + 0x14) & 4) {
        logf("drone p%d: view %.3f", p + 1, p ? g_p2TanX : at<float>(0x140534e58));
        said = GetTickCount();
      }
      if (!(at<uint32_t>(mine + 0x10) & 2)) continue;
      const uint32_t ent = at<uint32_t>(mine + 0x44);
      if (ent >= 0x7ff) continue;
      const uintptr_t c = 0x14054ea00 + uintptr_t(ent) * 0x1a8;
      const float* eye = p ? g_ear2.pos : reinterpret_cast<float*>(va(0x140534e60));
      const float* fwd = p ? g_ear2.axis : reinterpret_cast<float*>(va(0x140534e6c));
      float along = 0, all = 0;
      for (int i = 0; i < 3; i++) {
        const float d = eye[i] - at<float>(c + 0x18 + i * 4);
        along += d * fwd[i];
        all += d * d;
      }
      logf("flight p%d: ent %x type %d valid %x, eye is %.1f ahead of it, %.1f away, frame %d ms, view %.3f, height %.0f", p + 1, ent, at<int>(c + 0xe4), at<uint8_t>(c + 0x18c), along, sqrtf(all), at<int>(0x14052a070), p ? g_p2TanX : at<float>(0x140534e58), eye[2]);
      said = GetTickCount();
    }
  }
  if (g_local && at<uintptr_t>(0x141140c30)) {  // how far each camera moves while flashed
    static float lo[2][2], hi[2][2];
    static bool was = false;
    const uintptr_t sp = at<uintptr_t>(0x141140c30);
    const int left = at<int>(sp + 0x51c) + at<int>(sp + 0x520) - at<int>(0x14052a074), left2 = at<int>(sp + 0xb0d8 + 0x51c) + at<int>(sp + 0xb0d8 + 0x520) - at<int>(0x14052a074);
    const bool on = left > 0 && left2 > 0 && at<int>(sp + 0x51c);
    const float* ax[2] = {reinterpret_cast<float*>(va(0x140534e6c)), g_ear2.axis};
    for (int p = 0; p < 2 && on; p++) {
      const float v[2] = {asinf(ax[p][2]) * 57.3f, atan2f(ax[p][1], ax[p][0]) * 57.3f};
      for (int i = 0; i < 2; i++) {
        if (!was || v[i] < lo[p][i]) lo[p][i] = v[i];
        if (!was || v[i] > hi[p][i]) hi[p][i] = v[i];
      }
    }
    if (was && !on)
      for (int p = 0; p < 2; p++) logf("flash drift p%d: up/down %.2f, left/right %.2f degrees", p + 1, hi[p][0] - lo[p][0], hi[p][1] - lo[p][1]);
    was = on;
  }
#endif
  if (!g_split || g_splitMode < 2 || !g_local || at<int>(0x142530ac8) != 4) return;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  if (!at<uintptr_t>(0x141140c30) || !client_strings_ready()) return;
  struct Sized { Sized() { g_hudMul = float(g_hudSize) / 100.f; } ~Sized() { g_hudMul = 1.f; } } sized;
  const Half r1 = half_of(1), r2 = half_of(2);
  const float W = float(r2.w), k = hud_k(), y0 = float(r2.y), h = float(r2.h);
  g_ox = float(r2.x);
  const float white[4] = {1, 1, 1, 0.85f};

  p2_old_picture(ps, y0, W, h);
  g_ox = float(r1.x);
  if (!game_menu_up() && !p1_remote() && at<int>(0x14052a084 + 4) < 6) draw_ammo_corner(0x14052a084, r1);
  g_ox = 0;
  if (!g_menu.open) draw_partner_tags(ps);
#ifdef MW3SS_TEST
  draw_aim_dot(y0);
#endif
  if (classic()) classic_frame(), draw_p1_map();
  g_ox = float(r1.x);
  if (g_survivalMap && !g_menu.open) {
    if (!game_menu_up() && !p1_remote() && !player_flashed(0x14052a084))
      draw_map_shops(reinterpret_cast<int*>(va(0x14052a084 + 0x548)), r1, reinterpret_cast<float*>(va(0x140534e60)), at<float>(0x140539d64));
  }
  struct Back { ~Back() { g_ox = 0; } } back;
  g_ox = 0;
  const float line[4] = {0, 0, 0, 1};  // between the halves
  if (side_by_side()) hud_rect(float(vid_w() / 2 - 1), 0, 2, float(vid_h()), line);
  else if (!classic()) hud_rect(0, float(vid_h() / 2 - 1), float(vid_w()), 2, line);
  g_ox = float(r2.x);
  if (g_fx.hideHud) return;  // the mission turned player 2's HUD off
  // a scope lies under the rest of the HUD, as for player 1: its black surround hid the map
  const bool scoped = !g_menu.open && !g_p2Remote && p2_ads() >= 1.f && at<int>(ps + 0x160) > 0;
  if (scoped) draw_p2_crosshair(ps);
  if (!g_menu.open) draw_p2_script_hud(ps);  // with the map
  if (!g_menu.open) draw_p2_messages(y0, W, h);
  if (g_survivalMap && !g_menu.open && !g_p2Remote && !g_fx.hideMap && (classic() || !p2_corner_text()) && !player_flashed(ps))
    draw_map_shops(reinterpret_cast<int*>(ps + 0x548), r2, g_ear2.pos, g_rawAng[1]);

  draw_shield_cracks(ps, y0, W, h);
  if (!g_smear) draw_p2_flashed(ps, y0, W, h);

  const int health = at<int>(ps + 0x160);

  // Hurt or down: the red view player 1 gets from the game's own colour settings.
  static float redNow = 0.f;
  const int full = at<int>(ps + 0x168) > 0 ? at<int>(ps + 0x168) : 100;
  const float want = at<int>(ps + 4) == 5 ? 0.3f : health > 0 && health < full * 0.35f && !(at<uint32_t>(ps + 0x10) & 0x1000) ? 0.2f : 0.f;
  redNow += (want - redNow) * 0.05f;
  if (redNow > 0.01f) {
    const float red[4] = {0.45f, 0.05f, 0.03f, redNow};
    hud_rect(0, y0, W, h, red);
  }

  if (health <= 0) {  // down or dead
    const float c[4] = {1, 0.3f, 0.3f, 1};
    hud_text("PLAYER 2 DOWN", (W - hud_width("PLAYER 2 DOWN", 0.6f * hud_k())) / 2, y0 + h / 2, 0.6f * hud_k(), c);
    return;
  }

  const float cx = W / 2;
  if (!g_menu.open && !g_p2Remote && !scoped) draw_p2_crosshair(ps);

  char prompt[320];
  if (!g_menu.open && p2_prompt(ps, prompt, sizeof prompt)) {
    const float s = 0.36f * k;
    hud_text(prompt, cx - hud_width(prompt, s) / 2, y0 + h * 0.68f, s, white);
    // to the right of the text, as for player 1: the hint for climbing is below
    draw_pickup_picture(ps, cx + hud_width(prompt, s) / 2 + 4 * k, y0 + h * 0.68f - 5 * k, k);
  }

  draw_ammo_corner(ps, r2);
}

// Player 1's pause menu is the game's own page: a row at its bottom, in the same look.
// ---- "SPLIT-SCREEN" in the pause menu: a page of its own; behind it both halves show at once what is chosen ----
enum { PG_LAYOUT, PG_SIDE, PG_HUD, PG_BACK, PG_COUNT };
void page_key(int key) {  // the keys of the menus; a controller's buttons come as such
  if (key == 0x1b) return void(g_page.open = false);
  if (key == 0x9a || key == 0x9b) g_page.row = (g_page.row + (key == 0x9a ? PG_COUNT - 1 : 1)) % PG_COUNT;
  const bool enter = key == 0xd || key == 0xbf;
  const int by = key == 0x9c ? -1 : key == 0x9d || enter ? 1 : 0;
  if (!by) return;
  if (g_page.row == PG_LAYOUT) layout_step(by);
  if (g_page.row == PG_SIDE) side_step();
  if (g_page.row == PG_HUD && !enter) hud_step(by), settings_save();
  if (g_page.row == PG_BACK && enter) g_page.open = false;
}
void page_draw() {
  const float k = float(vid_h()) / 720.f, W = float(vid_w()), w = 470 * k, x = (W - w) / 2, y = 246 * k;
  const float back[4] = {0.03f, 0.04f, 0.04f, 0.86f}, bar[4] = {1, 1, 1, 0.16f}, white[4] = {1, 1, 1, 1}, grey[4] = {0.65f, 0.65f, 0.65f, 1};
  hud_rect(x, y, w, 212 * k, back);
  hud_text("SPLIT-SCREEN", x + 20 * k, y + 40 * k, 0.55f * k, white);
  for (int i = 0; i < PG_COUNT; i++) {
    static const char* const names[] = {"SCREEN LAYOUT", "PLAYER 1 POSITION", "HUD SIZE", "BACK"};
    const float at = y + (78 + 28 * i) * k;
    const bool on = i == g_page.row;
    if (on) hud_rect(x + 10 * k, at - line_in(0, 28, 0.42f) * k, w - 20 * k, 28 * k, bar);
    hud_text(names[i], x + 20 * k, at, 0.42f * k, on ? white : grey);
    char v[40] = "";
    if (i == PG_HUD) snprintf(v, sizeof v, "< %d >", g_hudSize);
    else if (i != PG_BACK) snprintf(v, sizeof v, "< %s >", i == PG_LAYOUT ? layout_name() : side_name());
    if (v[0]) hud_text(v, x + w - 20 * k - hud_width(v, 0.42f * k), at, 0.42f * k, on ? white : grey);
  }
  char h[120];
  XPad p;
  const bool ps = p1_ps();
  if (!g_p1Keyboard && p1_any_pad(p)) snprintf(h, sizeof h, "%s %s CHANGE    %s BACK", button_mark("D-PAD LEFT", ps), button_mark("D-PAD RIGHT", ps), button_mark("B", ps));
  else snprintf(h, sizeof h, "ARROW KEYS: CHANGE    ESC: BACK");
  hud_text(h, x + 20 * k, y + 196 * k, 0.32f * k, grey);
}
void draw_p1_fov() {
  if (g_page.open) return;  // drawn after both halves
  if (!g_p1Menu || g_menu.open || !strstr(raw_top_menu(), "pausedmenu")) return;
  const float H = float(vid_h()), k = H / 720.f, back[4] = {0, 0, 0, 0.55f}, white[4] = {1, 1, 1, 0.9f};
  XPad p{};
  const bool pad = p1_read(&p) && !g_p1Keyboard;
  if (!g_local && !pad) return;
  char s[260];
  const bool ps = p1_ps(), brief = fov_preview();
  if (!g_local)
    snprintf(s, sizeof s, "CONTROLLER:  %s %s look speed %d    %s aim assist %s    %s invert %s", button_mark("LB", ps), button_mark("RB", ps), p1_look(), button_mark("Y", ps), g_p1Assist ? "on" : "off",
             button_mark("X", ps), g_p1Invert ? "on" : "off");
  else if (pad && brief) snprintf(s, sizeof s, "PLAYER 1:  %s %s FIELD OF VIEW %d    %s %s HUD SIZE %d", button_mark("LT", ps), button_mark("RT", ps), g_fov[0], button_mark("LS", ps), button_mark("RS", ps), g_hudSize);
  else if (pad)
    snprintf(s, sizeof s, "PLAYER 1:  %s %s look speed %d    %s aim assist %s    %s invert %s    %s %s view %d    %s %s HUD %d    %s rumble %s", button_mark("LB", ps), button_mark("RB", ps), p1_look(),
             button_mark("Y", ps), g_p1Assist ? "on" : "off", button_mark("X", ps), g_p1Invert ? "on" : "off", button_mark("LT", ps), button_mark("RT", ps), g_fov[0],
             button_mark("LS", ps), button_mark("RS", ps), g_hudSize, button_mark(ps ? "CREATE" : "BACK", ps), g_rumble[0] ? "on" : "off");
  else snprintf(s, sizeof s, "PLAYER 1:  LEFT / RIGHT ARROW  FIELD OF VIEW %d", g_fov[0]);
  const Half r = half_of(1);
  const float y = fov_preview() ? float(r.y + r.h) - 44 * k : 660 * k;  // then in their own half
  g_ox = fov_preview() ? float(r.x) : 0;
  hud_rect(30 * k, y, hud_width(s, 0.36f * k) + 28 * k, 36 * k, back);
  hud_text(s, 44 * k, y + 25 * k, 0.36f * k, white);
  g_ox = 0;
}
void draw_p2_menu() {
  if (g_page.open) page_draw();
  if (!g_menu.open) return;
  const Half r1 = half_of(1), r2 = half_of(2);
  const float k = hud_k(), y0 = float(r2.y) + (side_by_side() ? float(r2.h) / 4 : 0.f);
  const float dim[4] = {0, 0, 0, 0.6f}, white[4] = {1, 1, 1, 1}, grey[4] = {0.65f, 0.65f, 0.65f, 1};
  const float bar[4] = {1, 1, 1, 0.16f}, hint[4] = {0.8f, 0.8f, 0.8f, 0.8f};
  hud_rect(float(r2.x), float(r2.y), float(r2.w), float(r2.h), dim);
  const float w = float(vid_w()) * 0.32f, x = float(r2.x) + (float(r2.w) - w) / 2;
  hud_text("PLAYER 2 - PAUSED", x, y0 + 62 * k, 0.55f * k, white);
  static const char* const names[M_COUNT] = {"RESUME", "LOOK SENSITIVITY", "INVERT LOOK", "AIM ASSIST", "FIELD OF VIEW", "HUD SIZE (BOTH)", "SCREEN LAYOUT", "PLAYER 1 POSITION", "RUMBLE", "RESTART MISSION", "QUIT MISSION"};
  for (int i = 0; i < M_COUNT; i++) {
    const float y = y0 + (92 + 22 * i) * k;
    const bool sel = i == g_menu.item;
    if (sel) hud_rect(x - 10 * k, y - (line_in(0, 22, 0.38f)) * k, w + 20 * k, 22 * k, bar);
    const bool ask = sel && g_menu.confirm;
    hud_text(ask ? (i == M_QUIT ? "QUIT FOR BOTH PLAYERS?" : "RESTART FOR BOTH PLAYERS?") : names[i], x, y, 0.38f * k,
             sel ? white : grey);
    char v[16] = "";
    if (i == M_SENS) snprintf(v, sizeof v, "%d", g_p2Sens);
    if (i == M_FOV) snprintf(v, sizeof v, "%d", g_fov[1]);
    if (i == M_RUMBLE) snprintf(v, sizeof v, "%s", g_rumble[1] ? "ON" : "OFF");
    if (i == M_HUD) snprintf(v, sizeof v, "%d", g_hudSize);
    if (i == M_INVERT) snprintf(v, sizeof v, "%s", g_p2Invert ? "ON" : "OFF");
    if (i == M_ASSIST) snprintf(v, sizeof v, "%s", g_aimAssist ? "ON" : "OFF");
    if (i == M_LAYOUT) snprintf(v, sizeof v, "%s", layout_name());
    if (i == M_VIEW) snprintf(v, sizeof v, "%s", side_name());
    if (v[0]) hud_text(v, fminf(x + w - 50 * k, x + w - hud_width(v, 0.38f * k)), y, 0.38f * k, sel ? white : grey);
  }
  const bool ps = p2_ps();  // a PlayStation pad read over HID
  char h[64];
  snprintf(h, sizeof h, g_menu.confirm ? "%s YES    %s NO" : "%s SELECT    %s BACK", button_mark("A", ps), button_mark("B", ps));
  hud_text(g_p2.connected ? h : "CONNECT A CONTROLLER (PLAYER 1: PAUSE AND RESUME TO GO ON WITHOUT)", x, y0 + 338 * k, 0.28f * k, hint);
  const char* const told = "PLAYER 2 PAUSED THE GAME";
  hud_text(told, float(r1.x) + (float(r1.w) - hud_width(told, 0.32f * k)) / 2, side_by_side() ? float(r1.y) + float(r1.h) / 2 : float(r1.y + r1.h) - 24 * k, 0.32f * k, white);
}

// What people say, for both players: at the bottom of the whole screen and in the size of the normal game, not small in
// player 1's half. Painted here the game's own layout for the full screen is in place.
int g_subtitleWidth = 0;  // the game's own, put back afterwards
uintptr_t g_subtitleSetting = 0x14062cf60;  // for wide screens; up to 4:3 the game uses another one, 0x14062cf58 (0x14004cc10)
void stats_screen() {
  if (g_local && at<int>(0x1406e2558) == 6 && strstr(raw_top_menu(), "eog_summary"))
    stats_draw(float(vid_w()), hud_k(), 60, hud_rect, [](const char* s, float x, float y, float size, const float* c) { hud_text(s, x, y, size, c); }, hud_width);
}
void draw_subtitles() {
  if ((!g_local || !g_split) && g_subtitleWidth) {  // also in player 1's pause menu: changing an option there saves all settings
    *reinterpret_cast<int*>(at<uintptr_t>(g_subtitleSetting) + 0x10) = g_subtitleWidth;
    g_subtitleWidth = 0;
  }
  if (!g_split || !g_local || at<int>(0x142530ac8) != 4 || !client_strings_ready()) return;
  const uintptr_t dc = 0x14062d000;
  const int count = at<int>(dc + 0x1438);
  for (int i = 0; i < count && i < 640; i++) {
    const uintptr_t menu = at<uintptr_t>(dc + 0x38 + uintptr_t(i) * 8);
    const char* name = menu ? *reinterpret_cast<const char* const*>(menu + 8) : nullptr;
    if (!name || strcmp(name, "subtitles")) continue;
    const uintptr_t item = *reinterpret_cast<int*>(menu + 0xb8) > 0 ? **reinterpret_cast<uintptr_t**>(menu + 0xc0) : 0;
    if (!item) return;
    // over half a screen the normal size is too much: smaller, and in longer lines (the width they are broken at)
    float& scale = *reinterpret_cast<float*>(item + 0xe0);
    const float was = scale;
    if (!g_subtitleWidth) g_subtitleSetting = at<float>(0x14054de40) <= at<float>(0x1403ef92c) ? 0x14062cf58 : 0x14062cf60;
    int& width = *reinterpret_cast<int*>(at<uintptr_t>(g_subtitleSetting) + 0x10);
    if (!g_subtitleWidth) g_subtitleWidth = width == 443 ? 320 : width;  // 443: saved by an older version
    const int room = int((float(vid_w()) / hud_k() - 512.f) / 1.7325f);  // clear of the D-pad: 443 at 16:9, less on narrower screens
    width = room < 443 ? room : 443;
    scale = was * 0.76f;
    // and down to the edge; in Survival armour and perks are there
    float *y = reinterpret_cast<float*>(item + 0xc), *y2 = reinterpret_cast<float*>(item + 0x20);
    const float yWas = *y, y2Was = *y2, down = side_by_side() ? -38.f : g_survivalMap ? 0.f : 31.f;  // side by side the line lies across both: above the ammo
    *y += down;
    *y2 += down;
    g_subtitles = true;
    reinterpret_cast<char(__fastcall*)(uintptr_t, uintptr_t)>(va(0x1402abb70))(va(dc), menu);
    g_subtitles = false;
    scale = was;
    *y = yWas;
    *y2 = y2Was;
    return;
  }
}

void hook_scr_2d_begin() {  // 0x1400837fb: SCR_DrawScreenField's 2D setup after the 3D views
  reinterpret_cast<Void_t>(va(0x1401d2930))();
  draw_p2_hud();
  draw_subtitles();
  stats_screen();
  draw_p2_menu();
  draw_p2_shop();
}

// The 3D scene is rendered at the render size (0x141888670/74) and stretched to the display size (0x141888678/7c).
// The main camera converts its viewport between the two (0x1401d83a0); the extra camera (0x1401d81e0) uses display
// pixels for both, so at a lower render size its picture is too wide and its centre is right of the crosshair.
typedef void(__fastcall* DrawScene_t)(uintptr_t a1, uintptr_t parms, uintptr_t a3, uintptr_t a4);
int g_viewLog = 0;  // "!viewlog": log the next frame of both cameras
void log_view(const char* who, uintptr_t parms, uintptr_t v) {
  const float* f = reinterpret_cast<const float*>(v);
  const int* r = reinterpret_cast<const int*>(parms + 0x148);
  logf("%s org %.3f %.3f %.3f fwd %.4f %.4f %.4f tan %.5f %.5f proj %.5f %.5f %.5f %.5f", who, f[64], f[65], f[66], f[67], f[68], f[69], f[80], f[81],
       f[16], f[21], f[24], f[25]);
  logf("%s render %d %d %d %d display %d %d %d %d scissor %d %d %d %d", who, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11]);
}
#ifdef MW3SS_TEST
int g_viewFix = 2;  // "!viewfix N", 0: as the game does it, 1: only the last step put right, 2: the wiping too
#endif
void __fastcall hook_pip_scene(uintptr_t a1, uintptr_t parms, uintptr_t a3, uintptr_t a4) {  // 0x1401d831e
#ifdef MW3SS_TEST
  const Timed t(2);
#endif
  const uint32_t rw = at<uint32_t>(0x141888670), rh = at<uint32_t>(0x141888674);
  const uint32_t dw = at<uint32_t>(0x141888678), dh = at<uint32_t>(0x14188867c);
  if (g_split && dw && dh) {
    const uint32_t* d = reinterpret_cast<const uint32_t*>(parms + 0x158);  // display rect: x, y, w, h (kept)
    const uint32_t x = d[0] * rw / dw, y = d[1] * rh / dh;
    const uint32_t r[4] = {x, y, (d[0] + d[2]) * rw / dw - x, (d[1] + d[3]) * rh / dh - y};
    memcpy(reinterpret_cast<void*>(parms + 0x148), r, sizeof r);  // render rect
    memcpy(reinterpret_cast<void*>(parms + 0x168), r, sizeof r);  // scissor
  }
  if (g_viewLog & 2) { g_viewLog &= ~2; log_view("P2", parms, a3); }
  reinterpret_cast<DrawScene_t>(va(0x1401d7f70))(a1, parms, a3, a4);
}
// The last step of a view, its picture copied to the screen, takes the place of the view in pixels of the render size. The extra camera's (at +0x160)
// is still in those of the display there: at a lower render size the picture began too far to the right, with old remains beside it.
void hook_view_out(uintptr_t view, char direct) {  // calls of 0x1401939f0, in the thread that draws
  const uint32_t rw = at<uint32_t>(0x141888670), rh = at<uint32_t>(0x141888674), dw = at<uint32_t>(0x141888678), dh = at<uint32_t>(0x14188867c);
  uint32_t* const r = reinterpret_cast<uint32_t*>(view + 0x160);
#ifdef MW3SS_TEST
  if (g_split) {  // every new combination of places, once
    static uint32_t seen[64][13];
    static int n = 0;
    uint32_t now[13];
    memcpy(now, reinterpret_cast<const void*>(view + 0x140), 48);
    now[12] = uint32_t(direct) | uint32_t(at<int>(0x1415e9480)) << 8;
    bool known = false;
    for (int i = 0; i < n; i++) known |= !memcmp(seen[i] + 4, now + 4, 36);
    if (!known && n < 64) {
      memcpy(seen[n++], now, sizeof now);
      logf("view place: %u %u %u %u | %u %u %u %u, direct %d, target %d, blur %d, render %u %u, fix %d", now[4], now[5], now[6], now[7], now[8], now[9], now[10], now[11], direct, at<int>(0x1415e9480),
           *reinterpret_cast<uint8_t*>(view + 0x32c), rw, rh, g_viewFix);
    }
  }
#endif
#ifdef MW3SS_TEST
  static int told = 0;
  if (g_split && told < 400) {
    const uint32_t* v = reinterpret_cast<const uint32_t*>(view + 0x140);
    if (++told % 80 < 2) logf("view out: %u %u %u %u | %u %u %u %u | %u %u %u %u, direct %d, render %u %u display %u %u target %d %d", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], direct, rw, rh, dw, dh, at<int>(0x1415e9480), at<int>(0x1415e9484));
  }
#endif
#ifdef MW3SS_TEST
  if (g_viewFix)
#endif
  if (g_split && dw && dh && (rw != dw || rh != dh)) {
    for (int player = 1; player <= 2; player++) {  // player 1's too, when it is the right or the lower one
      const Half h = half_of(player);
      if (r[0] != uint32_t(h.x) || r[1] != uint32_t(h.y) || r[2] != uint32_t(h.w) || r[3] != uint32_t(h.h)) continue;
      uint32_t was[4];
      memcpy(was, r, sizeof was);
      r[0] = was[0] * rw / dw, r[1] = was[1] * rh / dh;
      r[2] = (was[0] + was[2]) * rw / dw - r[0], r[3] = (was[1] + was[3]) * rh / dh - r[1];
      reinterpret_cast<void (*)(uintptr_t, char)>(va(0x1401939f0))(view, direct);
      if (player == 1) memcpy(r, was, sizeof was);  // its texts and menus come after this; player 2's place is still needed to cut it out of player 1's
      return;
    }
  }
  reinterpret_cast<void (*)(uintptr_t, char)>(va(0x1401939f0))(view, direct);
}
// Before the extra camera is drawn its place is wiped in the picture of the render size, but with the numbers of the display: at a lower render size the wiping of
// player 2's right half began too far to the right, and the strip before it now and then stayed black. Only for the wiping: what comes after it (blur, texts, menus)
// needs the place as it is.
void hook_view_wipe(float depth, uint32_t colour) {  // 0x14018e380
  const auto wipe = reinterpret_cast<void (*)(float, uint32_t)>(va(0x14018e010));
  const uint32_t rw = at<uint32_t>(0x141888670), rh = at<uint32_t>(0x141888674), dw = at<uint32_t>(0x141888678), dh = at<uint32_t>(0x14188867c);
  const uintptr_t list = at<uintptr_t>(0x1415e5078);
  if (!g_split || !list || !dw || !dh || (rw == dw && rh == dh)) return wipe(depth, colour);
  const int which = *reinterpret_cast<int*>(list + 0x41a30) + (*reinterpret_cast<int*>(list + 0x41a3c) != 0);  // as the game picks it
  uint32_t* const r = reinterpret_cast<uint32_t*>(*reinterpret_cast<uintptr_t*>(list + 0x41a40) + uintptr_t(which) * 0x14c0 + 0x160);
  uint32_t was[4];
  memcpy(was, r, sizeof was);
#ifdef MW3SS_TEST
  static uint32_t seen[16][6];
  static int n = 0;
  const uint32_t now[6] = {uint32_t(which), was[0], was[1], was[2], was[3], uint32_t(g_viewFix)};
  bool known = false;
  for (int i = 0; i < n; i++) known |= !memcmp(seen[i], now, sizeof now);
  if (!known && n < 16) memcpy(seen[n++], now, sizeof now), logf("wipe: view %d, %u %u %u %u, render %u %u, fix %d", which, was[0], was[1], was[2], was[3], rw, rh, g_viewFix);
  if (g_viewFix < 2) return wipe(depth, colour);
#endif
  for (int player = 1; player <= 2; player++) {
    const Half h = half_of(player);
    if (was[0] != uint32_t(h.x) || was[1] != uint32_t(h.y) || was[2] != uint32_t(h.w) || was[3] != uint32_t(h.h)) continue;
    r[0] = was[0] * rw / dw, r[1] = was[1] * rh / dh;
    r[2] = (was[0] + was[2]) * rw / dw - r[0], r[3] = (was[1] + was[3]) * rh / dh - r[1];
    break;
  }
  wipe(depth, colour);
  memcpy(r, was, sizeof was);
}
typedef void(__fastcall* DrawMain_t)(uintptr_t a1, uintptr_t view, uintptr_t parms, uintptr_t a4, uintptr_t a5);
void __fastcall hook_main_scene(uintptr_t a1, uintptr_t view, uintptr_t parms, uintptr_t a4, uintptr_t a5) {  // 0x1401d86a3: log only
#ifdef MW3SS_TEST
  const Timed t(1);
#endif
  if (g_viewLog & 1) { g_viewLog &= ~1; log_view("P1", parms, a4); }
  reinterpret_cast<DrawMain_t>(va(0x1401d7480))(a1, view, parms, a4, a5);
}

// Things a mission hides from or shows to one player only (its own drone, the arms of a dog attack): the game adds those
// player 1 may see to the main view, but all of them to the extra camera. Here: those player 2 may see.
void hook_pip_staged(uint32_t client, char all) {  // 0x14005482c
  auto add = reinterpret_cast<void(__fastcall*)(uint32_t, char)>(va(0x1401d5ee0));
  if (g_split && g_local) add(1, 0);
  else add(client, all);
}
// The look of a badly hurt player (vision set "near_death"), eased in and out as for player 1 (0x1400555xx).
// Night vision goggles of player 2: the game asks this about player 1's state (0x14006bed0: on, 0x14006dc10: how far the
// picture has faded while they go on or off), so player 2's is put in its place for the two questions.
#ifdef MW3SS_TEST
float g_glowPart = 1.f;
#endif
bool p2_night(float* part) {
  static uint8_t saved[0x600];
  uint8_t* cgPs = reinterpret_cast<uint8_t*>(va(0x14052a084));
  uint8_t &thermal = at<uint8_t>(0x140547920), &missile = at<uint8_t>(0x140547921);
  const uint8_t thermalWas = thermal, missileWas = missile;
  memcpy(saved, cgPs, sizeof saved);
  memcpy(cgPs, reinterpret_cast<void*>(va(at<uintptr_t>(0x141140c30) + 0xb0d8)), sizeof saved);
  thermal = at<uint8_t>(0x14054dd18);
  missile = g_p2Remote;
  const bool on = reinterpret_cast<uint64_t(__fastcall*)(int)>(va(0x14006bed0))(0) & 0xff;
  *part = reinterpret_cast<float(__fastcall*)(int)>(va(0x14006dc10))(0);
  const bool other = at<uint32_t>(0x14052a084 + 0x10) & 0x800;
  memcpy(cgPs, saved, sizeof saved);
  thermal = thermalWas;
  missile = missileWas;
  static bool was = false;
  if (on != was) logf("p2 night vision %s", on ? "on" : "off");
  was = on;
  return on || other;
}

// Night vision: the game's own glow (strength 15.7, everything else has about 1) turns every lamp into a white blob that
// hides half the picture. Much weaker and narrower, for both players.
float g_nightGlow[2] = {0.8f, 6.f};  // strength, width; "!nvglow STRENGTH WIDTH"
void night_glow(uintptr_t view) {
  float &strength = *reinterpret_cast<float*>(view + 0xd0), &width = *reinterpret_cast<float*>(view + 0xd4);
  if (strength > g_nightGlow[0]) strength = g_nightGlow[0];
  if (width > g_nightGlow[1]) width = g_nightGlow[1];
}
void hook_grade(uintptr_t lc, uintptr_t view, uintptr_t visions, char night, float part, float scale) {  // 0x14006b838: player 1
  reinterpret_cast<void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, char, float, float)>(va(0x14006c680))(lc, view, visions, night, part, scale);
  if (night && g_local) night_glow(view);  // the campaign keeps the game's own look
}
// Some picture settings give the sun a brightness of their own: the AC-130's thermal picture turns it down to 0.16, which
// leaves the snow dark and the warm things bright. The game does that for its main camera only (0x1401d83a0).
float g_pipSun = 0.f;
void __fastcall hook_pip_lights(uintptr_t lights, uintptr_t view) {  // 0x1401d82df, in the extra camera's 0x1401d81e0
  if (g_split && g_pipSun > 0.f) {
    auto set = [&](uint32_t i) {
      for (int k = 0; k < 3; k++) *reinterpret_cast<float*>(lights + uintptr_t(i) * 0x50 + 4 + uintptr_t(k) * 4) = g_pipSun;
    };
    if (!at<uint8_t>(0x141888630)) {
      const uint32_t sun = *reinterpret_cast<uint8_t*>(view + 0x16);
      if (sun && *reinterpret_cast<uint8_t*>(lights + uintptr_t(sun) * 0x50) == 1) set(sun);
    } else {
      const uint32_t count = *reinterpret_cast<uint32_t*>(at<uintptr_t>(0x141887c30) + 0x28);
      for (uint32_t i = 1; i <= count && i < 256; i++) set(i);
    }
  }
  reinterpret_cast<void(__fastcall*)(uintptr_t, uintptr_t)>(va(0x1401dabc0))(lights, view);
}
void hook_pip_grade(uintptr_t lc, uintptr_t view, uintptr_t visions, char night, float part, float scale) {  // 0x14005478e
  using Grade_t = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, char, float, float);
  static float hurt = 0.f;
  if (g_split && g_local && at<uintptr_t>(0x141140c30)) {
    const bool on = at<uint32_t>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0x10) & 0x1000;
    const float rate = at<float>(at<uintptr_t>(on ? 0x14062cdb8 : 0x14062cdc0) + 0x10), step = rate > 0.f ? rate * at<int>(0x14052a070) * 0.001f : 1.f;
    hurt += on ? step : -step;
    hurt = hurt < 0.f ? 0.f : hurt > 1.f ? 1.f : hurt;
    *reinterpret_cast<uint8_t*>(visions + 0xe3a) = hurt > 0.f;
    *reinterpret_cast<float*>(visions + 0xe3c) = hurt;
    night = p2_night(&part);
    *reinterpret_cast<uint8_t*>(view + 0x4f03) = night;
#ifdef MW3SS_TEST
    scale *= g_glowPart;
#endif
    scale *= 480.f;  // the glow's width is in lines of a 480 line picture; the extra camera gives it as a part of the height
  }
  reinterpret_cast<Grade_t>(va(0x14006c680))(lc, view, visions, night, part, scale);
#ifdef MW3SS_TEST
  if (const int cg = at<int>(0x14052a074); cg > 1400 && cg < 2800) {
    static int said = 0;
    if (cg - said > 90 || cg < said) {
      said = cg;
      for (uintptr_t v : {va(0x140534e48), view}) {
        auto f = [&](int o) { return *reinterpret_cast<float*>(v + o); };
        logf("glow %s cg %d on %d: %.3f %.3f %.3f %.3f %.3f | film %d %.3f %.3f %.3f %.3f | blur %.2f | ef4 %.3f f03 %d f14 %.3f f00 %x", v == view ? "p2" : "p1", cg, *reinterpret_cast<uint8_t*>(v + 0x84), f(0x88), f(0x8c), f(0x90), f(0x94), f(0x98),
             *reinterpret_cast<uint8_t*>(v + 0xc4), f(0xc8), f(0xcc), f(0xd0), f(0xd4), f(0x5c), f(0x4ef4), *reinterpret_cast<uint8_t*>(v + 0x4f03), f(0x4f14), *reinterpret_cast<int*>(v + 0x4f00));
      }
    }
  }
#endif
  g_pipSun = *reinterpret_cast<float*>(view + 0x4f14);
  if (night) night_glow(view);
  if (g_split) *reinterpret_cast<uint8_t*>(visions + 0xe3a) = 0;  // or the game takes it for a fade of its own
}

#ifdef MW3SS_TEST
// MW3SS_RENDER=1152x648: the scene really is drawn at this size and stretched to the screen, as the game does it on a Steam Machine
// ("!render" only changes the numbers: the picture is not stretched and stops short).
using MakeTargets_t = uint32_t(__fastcall*)();
MakeTargets_t g_origMakeTargets = nullptr;
uint32_t __fastcall hook_make_targets() {  // 0x1401d4040
  unsigned w = 0, h = 0;
  const char* const s = getenv("MW3SS_RENDER");
  if (s && sscanf(s, "%ux%u", &w, &h) == 2 && w >= 320 && h >= 180) {
    at<unsigned>(0x141888670) = w, at<unsigned>(0x141888674) = h;
    logf("test: drawn at %u x %u, shown at %u x %u", w, h, at<unsigned>(0x141888678), at<unsigned>(0x14188867c));
  }
  return g_origMakeTargets();
}
#endif
bool install_m3() {
#ifdef MW3SS_TEST
  static const uint8_t targets[6] = {0x41, 0x56, 0x48, 0x83, 0xec, 0x70};
  if (getenv("MW3SS_RENDER")) g_origMakeTargets = reinterpret_cast<MakeTargets_t>(detour(0x1401d4040, targets, sizeof targets, reinterpret_cast<void*>(hook_make_targets), &g_origMakeTargets));
#endif
  if (!patch_call(0x14005482c, 0x1401d5ee0, reinterpret_cast<void*>(hook_pip_staged))) logf("hidden things: FAILED");
  if (!patch_call(0x14005478e, 0x14006c680, reinterpret_cast<void*>(hook_pip_grade))) logf("hurt look: FAILED");
  if (!patch_call(0x14006b838, 0x14006c680, reinterpret_cast<void*>(hook_grade))) logf("night vision glow: FAILED");
  if (!patch_call(0x1401d82df, 0x1401dabc0, reinterpret_cast<void*>(hook_pip_lights))) logf("sun of the extra camera: FAILED");
  if (!patch_call(0x140078c2e, 0x140255a60, reinterpret_cast<void*>(hook_map_string))) logf("map strings during a restart: FAILED");
  for (const uintptr_t site : {0x1400473d6, 0x140048213})
    if (!patch_call(site, 0x140289a60, reinterpret_cast<void*>(hook_hud_words))) logf("HUD texts during a restart: FAILED");
  for (const uintptr_t site : {0x140052f83, 0x140053275})
    if (!patch_call(site, 0x1400384a0, reinterpret_cast<void*>(hook_marker))) logf("markers during a restart: FAILED");
  static const uint8_t copyScreen[] = {0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
  for (const uintptr_t site : {0x1401868b0, 0x140186a2a})
    if (!patch_call(site, 0x140188750, reinterpret_cast<void*>(hook_old_quad))) logf("old picture of a half: FAILED");
  static const uint8_t damaged[7] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08};
  logf("numbers of the players: %s", (g_origDamage = reinterpret_cast<DamageFn_t>(detour(0x14012c280, damaged, sizeof damaged, reinterpret_cast<void*>(hook_damage_done), &g_origDamage))) ? "ok" : "FAILED");
  g_origCopyScreen = reinterpret_cast<DrawCommand_t>(detour(0x14018a780, copyScreen, sizeof copyScreen, reinterpret_cast<void*>(hook_copy_screen), &g_origCopyScreen));
  static const uint8_t drawOld[] = {0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
  g_origDrawOld = reinterpret_cast<DrawCommand_t>(detour(0x1401868f0, drawOld, sizeof drawOld, reinterpret_cast<void*>(hook_draw_old), &g_origDrawOld));
  if (!g_origCopyScreen || !g_origDrawOld || !patch_call(0x1401bc250, 0x1401b9d00, reinterpret_cast<void*>(hook_before_reset))) logf("old picture: FAILED");
  bool ok = patch_call(0x140083793, 0x140068ed0, reinterpret_cast<void*>(hook_draw_active_frame));
  ok = patch_call(0x14006b83f, 0x140068a80, reinterpret_cast<void*>(hook_calc_fov)) && ok;
  ok = patch_call(0x1401d772f, 0x140039f40, reinterpret_cast<void*>(hook_draw_2d)) && ok;
  ok = patch_call(0x14005437e, 0x140054a00, reinterpret_cast<void*>(hook_pip_viewport)) && ok;
  ok = patch_call(0x1400546a6, 0x1402bbf30, reinterpret_cast<void*>(hook_pip_fov)) && ok;
  ok = patch_call(0x1401d86a3, 0x1401d7480, reinterpret_cast<void*>(hook_main_scene)) && ok;
  ok = patch_call(0x1401d831e, 0x1401d7f70, reinterpret_cast<void*>(hook_pip_scene)) && ok;
  ok = patch_call(0x140054835, 0x140054de0, reinterpret_cast<void*>(hook_pip_bodies)) && ok;
  ok = patch_call(0x1400837fb, 0x1401d2930, reinterpret_cast<void*>(hook_scr_2d_begin)) && ok;
  return ok;
}

// ---- Player 2's gunshots ----
// The client treats player 2 as another character and picks the quieter NPC fire sound (WeaponDef+0xb8). For player 2
// use the player's own fire sounds instead (report 10 section 4). Only the sound choice changes, not its position.
uint8_t* g_flashCent = nullptr;
int g_flashHand = 0;
bool is_p2_cent(const uint8_t* c) {
  return c && g_local && at<int>(0x142530ac8) == 4 && *reinterpret_cast<const uint16_t*>(c + 0x160) == 1 && c[0xdc] == 1;
}
typedef void(__fastcall* FlashSound_t)(int, uint8_t*, int, uint16_t, void*, uint32_t, uint8_t, uint8_t, int);
void __fastcall hook_flash_sound(int lc, uint8_t* cent, int ev, uint16_t tag, void* dobj, uint32_t w, uint8_t alt, uint8_t pl, int hand) {
  g_flashCent = cent;
  if (is_p2_cent(cent)) {
    g_p2Shot[hand == 1]++;
    p2_kick_shot(at<uintptr_t>(0x141140c30) + 0xb0d8, hand == 1 ? 1 : 0);
  }
  g_flashHand = hand;
  reinterpret_cast<FlashSound_t>(va(0x140071130))(lc, cent, ev, tag, dobj, w, alt, pl, hand);
  g_flashCent = nullptr;
}
// The mounted gun player 2 is behind fires as a thing of its own: ask as the game does for player 1 (0x140070d20).
bool is_p2_shot(const uint8_t* c) {
  if (is_p2_cent(c)) return true;
  if (!c || !g_local || c[0xdc] != 8 || at<int>(0x142530ac8) != 4 || !at<uintptr_t>(0x141140c30)) return false;
  const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
  return (at<uint32_t>(ps + 0xac) & 0x1800) && at<uint32_t>(ps + 0x180) == *reinterpret_cast<const uint16_t*>(c + 0x160);
}
typedef void*(__fastcall* FireAlias_t)(uint32_t, uint8_t);
void* __fastcall hook_fire_alias(uint32_t w, uint8_t alt) {
  if (!(g_sndTest & 2) && is_p2_shot(g_flashCent)) {
    void* a = g_flashHand == 1 ? reinterpret_cast<FireAlias_t>(va(0x140023f10))(w, alt) : nullptr;
    if (!a) a = reinterpret_cast<FireAlias_t>(va(0x140023e90))(w, alt);
    if (a) return a;
  }
  return reinterpret_cast<FireAlias_t>(va(0x140023d70))(w, alt);
}
typedef void*(__fastcall* LastAlias_t)(uint8_t, uint32_t, uint8_t);
void* __fastcall hook_last_alias(uint8_t pl, uint32_t w, uint8_t alt) {
  return reinterpret_cast<LastAlias_t>(va(0x140023df0))(pl || (!(g_sndTest & 2) && is_p2_shot(g_flashCent)), w, alt);
}
// Landing: the view and gun dip after a jump. The game does this in CG_EntityEvent for player 1 only (events
// 0x70..0x8e land, 0x8f..0xad hard land); player 2's character gets the same events.
typedef void(__fastcall* EntityEvent_t)(int lc, uint8_t* cent, int event, uint8_t flags);
EntityEvent_t g_origEntityEvent = nullptr;
// Bullets on player 2's riot shield (event 0x3f, 0x14006ef90): sound and shake with player 2's view in place. The marks on
// the glass are drawn by draw_shield_cracks; the game's are fixed to player 1's hands.
struct ShieldHit { float x, y; int time; uint32_t seed; } g_shieldHits[12] = {};
int g_shieldHitN = 0;
struct AsPlayer2View {  // player 2's eye where the game looks for player 1's, for one call
  uint8_t view[48], gun[12];
  AsPlayer2View() {
    memcpy(view, reinterpret_cast<void*>(va(0x140534e60)), sizeof view);
    memcpy(gun, reinterpret_cast<void*>(va(0x140534e94)), sizeof gun);
    memcpy(reinterpret_cast<void*>(va(0x140534e60)), g_ear2.pos, 12);
    memcpy(reinterpret_cast<void*>(va(0x140534e6c)), g_ear2.axis, 36);
    memcpy(reinterpret_cast<void*>(va(0x140534e94)), g_ear2.pos, 12);
  }
  ~AsPlayer2View() {
    memcpy(reinterpret_cast<void*>(va(0x140534e60)), view, sizeof view);
    memcpy(reinterpret_cast<void*>(va(0x140534e94)), gun, sizeof gun);
  }
};
void p2_shield_hit(const uint8_t* cent) {
  const uint32_t where = *reinterpret_cast<const uint32_t*>(cent + 0xe4);
  float v[3] = {};
  uint8_t back[8] = {};
  reinterpret_cast<void(__fastcall*)(uint32_t, float*, uint8_t*)>(va(0x14000f740))(where, v, back);
  g_shieldHits[g_shieldHitN++ % 12] = {v[1], v[2], at<int>(0x14052a074), GetTickCount() * 2654435761u + where};
  const int queued = at<int>(0x140547e78);
  at<int>(0x140547e78) = 2;  // full: no mark on player 1's shield
  {
    AsPlayer2View as;
    using Hit_t = void(__fastcall*)(uint32_t, uint32_t, uint32_t, uint8_t, uint32_t, uint64_t, uint32_t);
    reinterpret_cast<Hit_t>(va(0x14006ef90))(0, *reinterpret_cast<const uint16_t*>(cent + 0x162), *reinterpret_cast<const uint32_t*>(cent + 0x158),
                                             0, cent[0xdd], 0x3f, where);
  }
  at<int>(0x140547e78) = queued;
}
void p2_shield_blast(int event, int damage) {  // a grenade (0x41) or an explosion (0x42) on the shield: shake
  if (!g_ear2Valid) return;
  AsPlayer2View as;
  if (event == 0x41) reinterpret_cast<void(__fastcall*)()>(va(0x140070c80))();
  else reinterpret_cast<void(__fastcall*)(int, int)>(va(0x140070cc0))(0, damage);
}
void draw_shield_cracks(uintptr_t ps, float top, float w, float h) {
  const int gun = at<int>(ps + 0x330), now = at<int>(0x14052a074);
  const uintptr_t d = gun & 0xff ? weapon_def(gun) : 0;
  if (!d || at<int>(d + 0x54) != 4 || g_p2TanX <= 0 || g_p2TanY <= 0) return;  // 4: riot shield
  const float k = hud_k();
  for (const ShieldHit& hit : g_shieldHits) {
    const int age = now - hit.time;
    if (!hit.time || age < 0 || age > 25000) continue;
    const float depth = 16.f;  // the shield is held about this far from the eye
    const float cx = (1.f - hit.x / depth / g_p2TanX) * 0.5f * w, cy = top + (1.f - hit.y / depth / g_p2TanY) * 0.5f * h;
    const float fade = age > 20000 ? float(25000 - age) / 5000.f : 1.f;
    uint32_t r = hit.seed | 1;
    auto rnd = [&] { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return float(r % 1000) / 1000.f; };
    auto dot = [&](float x, float y, float s, float a) {
      const float c[4] = {0.93f, 0.96f, 1.f, a * fade};
      if (x > 0 && x < w && y > top && y < top + h) hud_rect(x - s / 2, y - s / 2, s, s, c);
    };
    dot(cx, cy, 5 * k, 0.8f);
    const int arms = 6 + int(rnd() * 3);
    for (int a = 0; a < arms; a++) {
      float ang = (float(a) + rnd() * 0.7f) * 6.2832f / float(arms);
      const float len = (14 + rnd() * 26) * k;
      float x = cx, y = cy;
      for (float t = 0; t < len; t += 1.5f * k) {
        x += cosf(ang) * 1.5f * k;
        y += sinf(ang) * 1.5f * k;
        if (rnd() < 0.12f) ang += (rnd() - 0.5f) * 1.1f;
        dot(x, y, (t < len * 0.4f ? 1.6f : 1.f) * k, 0.65f * (1.f - t / len * 0.6f));
      }
    }
  }
}

// Player 2's own events arrive as somebody else's: footsteps, reloads, landings and so on play the version other people
// make. For these events the game gets player 1's treatment with player 2's weapon in place (which sounds to play; nothing
// here touches player 1's gun or HUD).
bool own_event(int e) {
  return e == 0x02 || (e >= 0x18 && e <= 0x1b) || (e >= 0x1e && e <= 0x21) || e == 0x23 || e == 0x27 || e == 0x2c || e == 0x2e ||
         (e >= 0x5f && e <= 0x61) || (e >= 0x6b && e <= 0xae);
}
void play_on(int ent, void* alias) {
  if (alias) reinterpret_cast<void(__fastcall*)(int, uint32_t, void*)>(va(0x14004a490))(0, uint32_t(ent), alias);
}
// Events of player 2 that need more than that. True: done.
bool p2_event(uint8_t* cent, int event) {
  const int param = *reinterpret_cast<int*>(cent + 0xe4);
  const uint32_t w = *reinterpret_cast<uint32_t*>(cent + 0x158);
  const uint8_t alt = *reinterpret_cast<int*>(cent + 0x15c) != 0;
  if (event == 0x40) {  // the shield broke: no more cracks (the game would clear player 1's)
    memset(g_shieldHits, 0, sizeof g_shieldHits);
    return true;
  }
  if (event == 0x12) {  // click of an empty gun
    const uintptr_t d = w & 0xff ? weapon_def(int(w)) : 0;
    if (!d || at<uint8_t>(d + 0x991) || !at<void*>(d + 0x108)) return false;
    play_on(1, at<void*>(d + 0x108));
    return true;
  }
  if (event == 0x2f) {  // throwing a grenade
    void* a = reinterpret_cast<void*(__fastcall*)(uint32_t, uint8_t)>(va(0x140023e90))(uint32_t(param), alt);
    if (!a) return false;
    reinterpret_cast<void(__fastcall*)(uint32_t, const float*, void*)>(va(0x14004a4f0))(1, reinterpret_cast<float*>(cent + 0xf8), a);
    return true;
  }
  if (event == 0x10 || event == 0x11) {  // picking up a weapon, ammunition
    const uintptr_t d = param & 0xff ? weapon_def(param) : 0;
    void* a = d ? at<void*>(d + (event == 0x10 ? 0x88 : 0x98)) : nullptr;
    if (!a) return false;
    play_on(1, a);
    return true;
  }
  return false;
}

void __fastcall hook_entity_event(int lc, uint8_t* cent, int event, uint8_t flags) {
  if (g_local && g_split && g_ear2Valid && event >= 0x39 && event <= 0x3e && !(cent[0xde] & 4)) {
    AsPlayer2View as;  // a bullet passing player 2's head (0x14006f7c0)
    reinterpret_cast<void(__fastcall*)(int, float*, float*)>(va(0x140075010))(0, reinterpret_cast<float*>(cent + 0x134), reinterpret_cast<float*>(cent + 0x18));
  }
  if (event == 0x3f && g_local && g_split && g_ear2Valid && *reinterpret_cast<uint16_t*>(cent + 0x164) == 1) p2_shield_hit(cent);
  if (event == 0x62 && g_local && g_split && at<uintptr_t>(0x141140c30)) {  // a steered missile speeds up: the game asks for player 1's only
    const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
    const int ent = *reinterpret_cast<uint16_t*>(cent + 0x160);
    if ((at<uint32_t>(ps + 0x10) & 2) && at<int>(ps + 0x44) == ent) {
      g_p2BoostAt = at<int>(0x14052a074);
      play_on(ent, at<void*>(0x14050da78));
    }
  }
  if (event >= 0x70 && event <= 0xad && is_p2_cent(cent)) {
    int dip = *reinterpret_cast<int*>(cent + 0xe4);
    if (event >= 0x8f) {  // hard landing: the fall's damage, scaled as in 0x1400426c5
      const float part = float(dip & 0x7f) * 0.01f;
      dip = reinterpret_cast<int(__fastcall*)(float)>(va(0x140010720))(dip & 0x80 ? part * 172.f + 128.f : part * 150.f + 200.f);
    }
    if (dip > 0) {
      g_landDip = -float(dip);
      g_landTime = at<int>(0x14052a074);
    }
  }
  if (g_local && g_split && is_p2_cent(cent) && at<uintptr_t>(0x141140c30)) {
    if (p2_event(cent, event)) return;
    if (own_event(event)) {
      struct { uintptr_t at; uint32_t now, was; } swaps[] = {
          {0x14052a3b4, *reinterpret_cast<uint32_t*>(cent + 0x158), 0}, {0x14052a3b8, *reinterpret_cast<int*>(cent + 0x15c) ? 0x8000u : 0u, 0},
          {0x14052a130, at<uint32_t>(at<uintptr_t>(0x141140c30) + 0xb0d8 + 0xac), 0}, {0x140534e3c, at<uint32_t>(0x140534e3c), 0},
          {0x140534e40, at<uint32_t>(0x140534e40), 0}};
      for (auto& s : swaps) {
        s.was = at<uint32_t>(s.at);
        at<uint32_t>(s.at) = s.now;
      }
      g_origEntityEvent(lc, cent, event, flags | 1);
      for (const auto& s : swaps) at<uint32_t>(s.at) = s.was;
      return;
    }
  }
  g_origEntityEvent(lc, cent, event, flags);
}
bool install_sound() {
  static const uint8_t ev[] = {0x48, 0x8b, 0xc4, 0x44, 0x89, 0x40, 0x18};  // just after the function's own null check
  g_origEntityEvent = reinterpret_cast<EntityEvent_t>(detour(0x140042549, ev, sizeof ev, reinterpret_cast<void*>(hook_entity_event), &g_origEntityEvent));
  if (!g_origEntityEvent) return false;
  bool ok = patch_call(0x140070edc, 0x140071130, reinterpret_cast<void*>(hook_flash_sound));
  if (!patch_call(0x1400431e1, 0x140070b40, reinterpret_cast<void*>(hook_brass))) logf("casings: FAILED");
  ok = patch_call(0x140071166, 0x140023d70, reinterpret_cast<void*>(hook_fire_alias)) && ok;
  ok = patch_call(0x1400711d6, 0x140023df0, reinterpret_cast<void*>(hook_last_alias)) && ok;
  return ok;
}

// ---- Server commands to player 2 ----
// The server sends scripted orders (switch weapon, etc.) to a player's own game as reliable commands; player 2
// has no game of its own, so SV_AddServerCommand drops them for its slot. We read the ones that matter here.
typedef void(__fastcall* SvAddCmd_t)(uintptr_t cl, const char* text);
SvAddCmd_t g_origSvAddCmd = nullptr;
int g_svCmdLogged = 0;
bool g_logSvCmd = false;  // log every server command sent to player 2 ("!svcmdlog 1")

void __fastcall hook_sv_add_cmd(uintptr_t cl, const char* text) {
#ifdef MW3SS_TEST
  if (g_local && text && (cl - 0x14252b638) / 16000 == 0 && g_logSvCmd && strncmp(text, "cs ", 3) && strncmp(text, "s ", 2) && strncmp(text, "N ", 2) && strncmp(text, "ls ", 3) && strncmp(text, "snd", 3)) logf("p1 server cmd: %.200s", text);
#endif
  if (g_local && text && (cl - 0x14252b638) / 16000 == 0 && !strncmp(text, "fog", 3) && uintptr_t(__builtin_return_address(0)) != va(kBroadcast)) {
    p2_fx_level();
    g_fx.ownFog = true;  // fog for player 1 alone: player 2 keeps what there was
  }
  // colours for player 1 alone (the AC-130's picture): player 2 keeps those of before
  if (g_local && text && (cl - 0x14252b638) / 16000 == 0 && !strncmp(text, "visionset_", 10) && uintptr_t(__builtin_return_address(0)) != va(kBroadcast)) {
    p2_fx_level();
    static const char* const kinds[5] = {"naked", "night", "missilecam", "thermal", "pain"};
    for (int i = 0; i < 5; i++)
      if (g_fx.visionSeen && !strncmp(text + 10, kinds[i], strlen(kinds[i]))) g_fx.ownVision[i] = true;
#ifdef MW3SS_TEST
    logf("colours for player 1 only: %.100s", text);
#endif
  }
  if (g_local && text && (cl - 0x14252b638) / 16000 == 1) {
    p2_fx_level();
    if (g_logSvCmd && strncmp(text, "cs ", 3) && strncmp(text, "N ", 2) && strncmp(text, "ls ", 3) && g_svCmdLogged < 3000) {
      g_svCmdLogged++;
      logf("p2 server cmd: %.200s", text);
    }
    const bool all = uintptr_t(__builtin_return_address(0)) == va(kBroadcast);
    p2_fx_command(text, all);
    if (!all && g_fx.soundN < 32) {  // sounds for player 2 only
      int n = 0, ent = 0;
      if (!strncmp(text, "ls ", 3)) {
        const int got = sscanf(text + 3, "%d %d", &n, &ent);
        g_fx.sounds[g_fx.soundN++] = {n, got == 2, false};
      } else if (!strncmp(text, "ls_stop ", 8)) {
        g_fx.sounds[g_fx.soundN++] = {atoi(text + 8), false, true};
      }
    }
    if (!strncmp(text, "fog", 3) && (text[3] == ' ' || !text[3])) {
      if (!all) g_fx.ownFog = true;
      if (g_fx.ownFog && g_fx.fogN < 4) snprintf(g_fx.fog[g_fx.fogN++], sizeof g_fx.fog[0], "%s", text);
    }
    shop_server_cmd(text);
    if (!strncmp(text, "sw ", 3)) {  // script switchToWeapon: the player.s own game would select it
      const int w = atoi(text + 3);
      if (w > 0) {
        g_p2.sel = w;
        g_p2.alt = at<uintptr_t>(0x141140c30) && weapon_alt(at<uintptr_t>(0x141140c30) + 0xb0d8, w);
        g_p2.altAuto = true;
        g_p2.lastSwitch = GetTickCount();
        g_p2.weapNext = false;
        logf("p2 scripted weapon switch: %d", w);
      }
    }
  }
  g_origSvAddCmd(cl, text);
}

typedef void(__fastcall* FireWeapon_t)(uintptr_t ent, int seed);
FireWeapon_t g_origFire = nullptr;
void __fastcall hook_fire(uintptr_t ent, int seed) {  // debug: shot seeds and aim
  if (g_logSvCmd) {
    const uintptr_t gc = at<uintptr_t>(ent + 0x110);
    logf("fire ent %llx seed %d gun %.2f %.2f view %.2f %.2f spreadScale %.2f ads %.2f", (unsigned long long)ent, seed,
         gc ? at<float>(gc + 0xae18) : 0.f, gc ? at<float>(gc + 0xae1c) : 0.f, gc ? at<float>(gc + 0x10c) : 0.f,
         gc ? at<float>(gc + 0x110) : 0.f, gc ? at<float>(gc + 0xae44) : 0.f, gc ? at<float>(gc + 0x338) : 0.f);
  }
  g_origFire(ent, seed);
}

// Player 1's buttons: a press that was meant for a menu (buy, back) must not also jump, crouch, use or fire. Held back
// while a menu has the input and after it closed until the button is up; the stance stays as it was.
using CreateCmd_t = UserCmd*(__fastcall*)(UserCmd* c, int lc);
UserCmd* __fastcall hook_create_cmd(UserCmd* out, int lc) {  // 0x14007d595
  uint32_t& held = g_p1Held;
  int& stance = g_p1HeldStance;
  DWORD& closedAt = g_p1MenuAt;
  constexpr uintptr_t kStance = 0x1406e26fc;
  p1_menu_watch();
  const bool menu = at<int>(0x1406e2558) == 6 && game_menu_up();
  int& now = at<int>(kStance);
  if (stance >= 0) {
    if (GetTickCount() - closedAt < 500) now = stance;
    else stance = -1;
  }
  // B readies up while the prompt shows, without crouching
  static bool stanceWas = false, readying = false;
  static int readyStance = 0, lastStance = 0;
  const bool stanceKey = at<uint8_t>(0x1406e26f8) != 0;
  if (stanceKey && !stanceWas && !menu && stance < 0 && g_local && ready_shown(0) && p1_on_pad() &&
      !(at<uint32_t>(0x14052a084 + 0x10) & 2) && !(at<uint32_t>(0x14052a084 + 0x14) & 4)) {  // in a drone or missile B only cancels
    readying = true;
    readyStance = lastStance;
    g_p1Ready = true;
    logf("p1 ready up");
  }
  if (readying) now = readyStance;
  if (!stanceKey) readying = false;
  stanceWas = stanceKey;
  lastStance = now;
  UserCmd* c = reinterpret_cast<CreateCmd_t>(va(0x14007e1e0))(out, lc);
  // The goggles button is set in one command only, that is for one picture. The game itself looks 20 times a second and
  // missed it at high frame rates: keep it down until it has been seen. It counts once, when it goes down.
  static DWORD goggles = 0;
  if (c && (c->buttons & 0x40000)) goggles = GetTickCount() + 90;
  if (c && goggles && GetTickCount() < goggles) c->buttons |= 0x40000;
  if (held && c) {
    const uint32_t raw = uint32_t(c->buttons);
    // the controller part sends the press to the game some frames after the menu closed: only then look what is held
    if (!menu && GetTickCount() - closedAt > 200) held &= raw;
    static uint32_t told = 0;
    if (!menu && (raw & held) && told != closedAt) {
      told = closedAt;
      logf("p1 menu press held back: %x", raw & held);
    }
    c->buttons = int(raw & ~held);
  }
  return c;
}

// Does the hint in front of a player ask for holding the button? Reviving does, in every language.
bool hold_prompt(uintptr_t ps) {
  const int text = at<int>(ps + 0x1b8);
  if (!at<int>(ps + 0x1b4) || text < 0 || text > 64) return false;
  const char* key = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(text + 0x92);
  if (!key || !*key) return false;
  static char last[128] = "";  // asked for every command
  static bool yes = false;
  if (!strncmp(key, last, sizeof last - 1)) return yes;
  snprintf(last, sizeof last, "%s", key);
  const char* s = reinterpret_cast<const char* (*)(const char*, const char*, int)>(va(0x140289a60))(key, "Hint String", 0);
  return yes = strstr(key, "REVIVE") || (s && (strstr(s, "Hold") || strstr(s, "HOLD") || strstr(s, "hold")));
}
// A tap of X reloads, holding it picks a gun up or revives. The hold time is one setting for the whole game, which p1_buttons sets for
// player 1's device (0 for the keyboard): use player 2's own while player 2 is being handled.
void __fastcall hook_use(uintptr_t ent) {  // 0x14011ffeb
  auto use = reinterpret_cast<void(__fastcall*)(uintptr_t)>(va(0x140175c90));
  const uintptr_t dvar = at<uintptr_t>(0x14114a9d0), gc = at<uintptr_t>(0x141140c30);
  const int player = ent == va(0x140f57cf0) ? 0 : ent == va(0x140f57cf0) + 0x2a0 ? 1 : -1;
  if (!g_local || player < 0 || !dvar || !gc) return use(ent);
  int& hold = *reinterpret_cast<int*>(dvar + 0x10);
  const int was = hold;
  if (shop_prompt(gc + player * 0xb0d8)) hold = 0;
  else if (player == 1) hold = at<int>(gc + 0xb0d8 + 0x1b4) == 5 || hold_prompt(gc + 0xb0d8) ? 250 : 0;  // things on the ground; a partner who is down, or no reload beside them
  use(ent);
  hold = was;
}

bool install_svcmd() {
  static const uint8_t fire[] = {0x40, 0x55, 0x53, 0x56, 0x57};
  if (!(g_origFire = reinterpret_cast<FireWeapon_t>(detour(0x14016bf50, fire, sizeof fire, reinterpret_cast<void*>(hook_fire), &g_origFire)))) return false;
  static const uint8_t prologue[] = {0x48, 0x89, 0x74, 0x24, 0x18};
  g_origSvAddCmd = reinterpret_cast<SvAddCmd_t>(detour(0x14026b810, prologue, sizeof prologue, reinterpret_cast<void*>(hook_sv_add_cmd), &g_origSvAddCmd));
  return g_origSvAddCmd != nullptr;
}

// ---- Milestone 5: start split screen from the game's own menus ----
Cbuf_AddText_t g_origCbuf = nullptr;
bool g_logCbuf = false;  // log console commands the game queues ("!cbuflog 1"; used to find how menus launch missions)

char g_pendingMap[64] = "";  // mission to start as local co-op on the next frame (from the menu's launch command)
int g_lastConnState = -1;
bool g_sawActive = false;  // the local co-op mission has been running (so state <= 1 later means "back at the menus")

using DvarFind_t = uintptr_t (*)(const char* name);
const char* dvar_string(const char* name) {
  const uintptr_t d = reinterpret_cast<DvarFind_t>(va(0x1402c3890))(name);
  return d ? *reinterpret_cast<const char* const*>(d + 0x10) : nullptr;
}

// The Spec Ops menus launch a mission with "devmap dvarstring(ui_load_so_level)". With player 2 joined, start the same
// mission as a local co-op game instead.
bool intercept_launch(const char* text) {
  if (!g_p2Joined || g_local) return false;
  while (*text == ' ') text++;
  const char* rest = nullptr;
  if (!strncmp(text, "devmap ", 7)) rest = text + 7;
  else if (!strncmp(text, "map ", 4)) rest = text + 4;
  if (!rest) return false;
  char map[64] = "";
  if (!strncmp(rest, "dvarstring(ui_load_so_level)", 28)) {
    const char* v = dvar_string("ui_load_so_level");
    if (v) snprintf(map, sizeof map, "%s", v);
  } else {
    size_t n = 0;
    while (rest[n] && rest[n] != ' ' && rest[n] != ';' && rest[n] != '\n' && n + 1 < sizeof map) n++;
    memcpy(map, rest, n);
    map[n] = 0;
  }
  if (strncmp(map, "so_", 3)) return false;  // only Spec Ops maps
  snprintf(g_pendingMap, sizeof g_pendingMap, "%s", map);
  logf("menu launch of %s taken over for split screen", map);
  return true;
}

void hook_cbuf(int lc, const char* text) {
  if (g_logCbuf && text) {
    char line[200];
    size_t n = 0;
    for (const char* s = text; *s && n + 1 < sizeof line; s++) line[n++] = (*s == '\n' || *s == '\r') ? '|' : *s;
    line[n] = 0;
    logf("cbuf %d: %s", lc, line);
  }
  if (text && shop_take_reply(text)) return;
  if (text && intercept_launch(text)) return;
  g_origCbuf(lc, text);
}

// Player 1's pause menu and the end-of-mission screens are full-screen pages: player 2's half would cover their lower
// part. The game does not need two views then, so split screen is off until the page closes. Menus used while the
// game runs on (Survival's armories) stay in player 1's half.
int g_menuFull = 0;  // split mode to go back to, while a full-screen page is up

const char* top_menu() {
  const int n = at<int>(0x142605050 + 0x14c0);
  if (!game_menu_up() || n < 1 || n > 16) return "";
  const uintptr_t m = at<uintptr_t>(0x142605050 + 0x1440 + (n - 1) * 8);
  const char* name = m ? *reinterpret_cast<const char* const*>(m + 8) : nullptr;
  return name ? name : "";
}

void full_menu_frame(bool inGame) {
  static char last[64] = "";
  const char* top = inGame ? top_menu() : "";
  if (strncmp(last, top, sizeof last - 1)) {
    snprintf(last, sizeof last, "%s", top);
    if (top[0]) logf("game menu: %s", top);
  }
  const bool full = inGame && ((g_p1Menu && !fov_preview()) || strstr(top, "eog_summary"));
  if (full && g_split) {
    g_menuFull = g_splitMode;
    set_split(0);
  } else if (!full && g_menuFull) {
    if (inGame) set_split(g_menuFull);
    g_menuFull = 0;
  }
}

const char* table_cell(const char* table, int row, int col) {
  uintptr_t t = 0;
  reinterpret_cast<void(__fastcall*)(const char*, uintptr_t*)>(va(0x1402c0430))(table, &t);
  return t ? reinterpret_cast<const char*(__fastcall*)(uintptr_t, int, int)>(va(0x1402c0460))(t, row, col) : "";
}

// ---- Level 50 in split screen ----
// Both players count as level 50 (everything in the Survival shops is open) without touching the saved profile: the
// scripts and menus read "experience" with a boost on top, and the boost is taken off again whenever a script writes
// it, so player 1 keeps exactly the XP they really earned.
constexpr uint32_t kXpOffset = 8;  // "experience" in sp/playerdata.def
bool g_level50 = true;             // "!level50 0|1"
int level50_xp() {
  static int xp = -1;
  if (xp >= 0) return xp;
  int found = 0;
  for (int r = 0; r < 200; r++)  // rank number (from 0), name, lowest XP, ...
    if (!strcmp(table_cell("sp/rankTable.csv", r, 0), "49")) found = atoi(table_cell("sp/rankTable.csv", r, 2));
  if (!found) return 0;  // not loaded yet
  xp = found;
  logf("level 50 starts at %d XP", xp);
  return xp;
}
int g_xpBoost[2] = {-1, -1};  // per player, fixed for the mission so gained XP stays exact
int xp_boost(int client, int real) {
  if (!g_level50 || !g_local || client < 0 || client > 1) return 0;
  if (g_xpBoost[client] < 0) {
    const int want = level50_xp();
    if (!want || real <= 0) return 0;
    g_xpBoost[client] = want > real ? want - real : 0;
    logf("player %d: %d XP counts as %d", client + 1, real, real + g_xpBoost[client]);
  }
  return g_xpBoost[client];
}

int data_client(const uintptr_t* buffer) {
  return *buffer == va(0x14252d06c) ? 0 : *buffer == va(0x14252d06c + 16000) ? 1 : -1;
}
using GetInt_t = int(__fastcall*)(DataRef* ref, uintptr_t* buffer);
int __fastcall hook_pdata_get(DataRef* ref, uintptr_t* buffer) {  // GetPlayerData of an int
  const int v = reinterpret_cast<GetInt_t>(va(0x1402c0bd0))(ref, buffer);
  return ref->offset == kXpOffset ? v + xp_boost(data_client(buffer), v) : v;
}
using SetInt_t = unsigned(__fastcall*)(DataRef* ref, uintptr_t* buffer, void* changed, int value);
unsigned __fastcall hook_pdata_set(DataRef* ref, uintptr_t* buffer, void* changed, int value) {  // SetPlayerData
  if (ref->offset == kXpOffset) {
    const int client = data_client(buffer);
    if (client >= 0 && g_local && g_xpBoost[client] > 0) {
      // never less than there was: the script's value may be from before the boost, or cut off at the highest rank
      const int real = *reinterpret_cast<int*>(*buffer + kXpOffset);
      value -= g_xpBoost[client];
      if (value < real) {
        logf("player %d: XP stays at %d (the mission wrote %d)", client + 1, real, value);
        value = real;
      }
    }
#ifdef MW3SS_TEST
    if (client == 0 && g_local) value = at<int>(0x14252d06c + kXpOffset);  // matches of the tests leave the real XP as it is
#endif
  }
  return reinterpret_cast<SetInt_t>(va(0x1402c1890))(ref, buffer, changed, value);
}

// Player 1's menus read this PC's copy: boosted only while one of their shop menus draws or handles a key.
struct BoostedXp {
  static inline BoostedXp* active = nullptr;
  int* xp = nullptr;
  int was = 0;
  BoostedXp() {
    if (!g_level50 || !g_local || GetCurrentThreadId() != g_mainThread) return;
    int* p = reinterpret_cast<int*>(va(0x141f09989 + kXpOffset));
    const int want = level50_xp();
    if (*p <= 0 || want <= *p) return;
    xp = p;
    was = *p;
    *xp = want;
    active = this;
    menus_recalculate();
  }
  void undo() {
    if (!xp) return;
    *xp = was;
    xp = nullptr;
    active = nullptr;
  }
  ~BoostedXp() {
    if (!xp) return;
    undo();
    menus_recalculate();
  }
};

// ---- Player 2 at the Survival armories ----
// The shop is a menu the script opens on the buying player's own game ("popupopen N" / "openmenu N"), and the choice
// goes back as "mr N choice". Player 2 has no game of their own, so the menu opens on this one, player 2's pad moves
// through it, and the choice is handed to the server as player 2's. The menu reads cash and unlocks from this PC's
// player data; player 2's copy stands in only while the menu draws or handles a key, so nothing of it is ever saved.
extern bool g_logSvCmd;
char g_shopWant[64] = "";    // menu to open for player 2 on the next frame
bool g_shopOpen = false;     // player 2 is using a menu
bool g_shopClose = false;    // the mission closes it
char g_shopReply[8][256];    // choices waiting for the next server frame
int g_shopReplies = 0;
int g_shopIndex = 0;         // the menu's number in the script's list
bool g_shopQuit = false;     // the script has been told the menu is closed

// Each player has menus of their own. The game has one set (which are open, the chosen row, what has the focus), kept
// partly in the menus themselves. Player 1's is the one in place; player 2's is kept here and exchanged for it while
// something is done with player 2's shop.
struct P2Ui {
  static constexpr int kMenus = 256, kItems = 8000;
  int count = 0;  // menus loaded when this was made; 0: not in use
  uint8_t stack[0x84];
  int mode;
  uint32_t flags[kMenus], items[kItems];
  int cursor[kMenus];
  // The menus' variables (highlight, description...): 512 of {type 0 int, 1 float, 2 text; name; value}, at +0x14c8.
  struct Var { int type, pad; const char* name; uintptr_t value; } vars[512];
};
P2Ui g_p2Ui;
bool g_inP2Ui = false;
constexpr uintptr_t kUi = 0x142605050;

template <class F> void ui_each(F each) {  // each(menu number, menu, first item number or -1)
  int item = 0;
  for (int i = 0; i < at<int>(kUi + 0x1438) && i < P2Ui::kMenus; i++) {
    const uintptr_t menu = at<uintptr_t>(kUi + 0x38 + uintptr_t(i) * 8);
    if (!menu) continue;
    const char* name = at<const char*>(menu + 8);
    int first = -1;
    if (name && strstr(name, "armory") && at<uintptr_t>(menu + 0xc0) && item + at<int>(menu + 0xb8) <= P2Ui::kItems) {
      first = item;
      item += at<int>(menu + 0xb8);
    }
    each(i, menu, first);
  }
}

void p2_ui_make() {  // nothing open, nothing chosen
  memset(g_p2Ui.stack, 0, sizeof g_p2Ui.stack);
  g_p2Ui.mode = 0;
  g_p2Ui.count = at<int>(kUi + 0x1438);
  static_assert(sizeof g_p2Ui.vars == 0x3000);
  memcpy(g_p2Ui.vars, reinterpret_cast<void*>(va(kUi + 0x14c8)), sizeof g_p2Ui.vars);
  for (auto& v : g_p2Ui.vars)  // texts belong to one table: copy them
    if (v.name && v.type == 2 && v.value)
      v.value = reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(va(0x1402be440))(v.value);
  ui_each([](int i, uintptr_t menu, int first) {
    g_p2Ui.flags[i] = at<uint32_t>(menu + 0x58) & ~6u;
    g_p2Ui.cursor[i] = -1;
    for (int k = 0; first >= 0 && k < at<int>(menu + 0xb8); k++)
      g_p2Ui.items[first + k] = at<uint32_t>(at<uintptr_t>(at<uintptr_t>(menu + 0xc0) + uintptr_t(k) * 8) + 0x50) & ~2u;
  });
}

template <class T> void exchange(T& a, T& b) {
  const T t = a;
  a = b;
  b = t;
}
void p2_ui_exchange() {
  uint8_t t[sizeof g_p2Ui.stack];
  void* stack = reinterpret_cast<void*>(va(kUi + 0x1440));
  memcpy(t, stack, sizeof t);
  memcpy(stack, g_p2Ui.stack, sizeof t);
  memcpy(g_p2Ui.stack, t, sizeof t);
  exchange(at<int>(0x142615b20), g_p2Ui.mode);
  static uint8_t vars[sizeof g_p2Ui.vars];
  void* table = reinterpret_cast<void*>(va(kUi + 0x14c8));
  memcpy(vars, table, sizeof vars);
  memcpy(table, g_p2Ui.vars, sizeof vars);
  memcpy(g_p2Ui.vars, vars, sizeof vars);
  ui_each([](int i, uintptr_t menu, int first) {
    exchange(at<uint32_t>(menu + 0x58), g_p2Ui.flags[i]);
    exchange(at<int>(at<uintptr_t>(menu) + 0xa8), g_p2Ui.cursor[i]);
    for (int k = 0; first >= 0 && k < at<int>(menu + 0xb8); k++)
      exchange(at<uint32_t>(at<uintptr_t>(at<uintptr_t>(menu + 0xc0) + uintptr_t(k) * 8) + 0x50), g_p2Ui.items[first + k]);
  });
}
int p2_ui_open() {  // how many menus player 2 has open
  int n;
  memcpy(&n, g_p2Ui.stack + 0x80, 4);
  return g_p2Ui.count ? n : 0;
}

struct ShopData {  // player 2's data and menus in place of player 1's, for one call
  uint32_t keys[2];
  static constexpr size_t kSize = 0x1ffc;
  static inline ShopData* active = nullptr;
  bool on;
  static uint8_t* local() { return reinterpret_cast<uint8_t*>(va(0x141f09989)); }
  static uint8_t* saved() { static uint8_t s[kSize]; return s; }
  ShopData() : on(g_shopOpen && !g_inP2Ui && g_p2Ui.count && g_local && GetCurrentThreadId() == g_mainThread) {
    if (!on) return;
    active = this;
    g_inP2Ui = true;
    keys[0] = at<uint32_t>(0x1406e2550);  // who has the keyboard: stays as it is for player 1
    keys[1] = at<uint32_t>(0x1406e2554);
    p2_ui_exchange();
    memcpy(saved(), local(), kSize);
    memcpy(local(), reinterpret_cast<void*>(va(0x14252d06c + 16000)), kSize);
    int xp;
    memcpy(&xp, local() + kXpOffset, 4);
    xp += xp_boost(1, xp);
    memcpy(local() + kXpOffset, &xp, 4);
    menus_recalculate();
  }
  void undo() {
    if (!on) return;
    on = false;
    active = nullptr;
    p2_ui_exchange();
    at<uint32_t>(0x1406e2550) = keys[0];
    at<uint32_t>(0x1406e2554) = keys[1];
    g_inP2Ui = false;
    memcpy(local(), saved(), kSize);
  }
  ~ShopData() {
    if (!on) return;
    undo();
    menus_recalculate();
  }
};


void shop_key(int key) {
  ShopData d;
  if (!d.on) return;
  auto press = reinterpret_cast<void(__fastcall*)(int, int, int)>(va(0x14029baa0));
  press(0, key, 1);
  press(0, key, 0);
}

// A server command for player 2 about menus.
void shop_server_cmd(const char* text) {
  const bool popup = !strncmp(text, "popupopen ", 10), open = !strncmp(text, "openmenu ", 9);
  if (popup || open) {
    const int n = atoi(text + (popup ? 10 : 9));
    const char* name = n >= 0 && n < 32 ? reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(n + 0x11bf) : nullptr;
    if (g_logSvCmd || (name && strstr(name, "armory"))) logf("p2 menu: %s (%s)", name ? name : "?", text);
    if (name && strstr(name, "armory")) {
      snprintf(g_shopWant, sizeof g_shopWant, "%s", name);
      g_shopIndex = n;
    }
  } else if (g_shopOpen && !strncmp(text, "popupclose", 10)) {
    g_shopClose = true;  // in shop_frame
  } else if (!strncmp(text, "popupclose", 10) || !strncmp(text, "closemenu", 9)) {
    g_shopWant[0] = 0;
  }
}

// The menu's answer, a console command queued by the menu: "cmd mr N choice". True when it was player 2's.
bool shop_take_reply(const char* text) {
  if (!g_inP2Ui || strncmp(text, "cmd mr ", 7) || g_shopReplies >= 8) return false;
  char* out = g_shopReply[g_shopReplies++];
  snprintf(out, sizeof g_shopReply[0], "%s", text + 4);
  if (char* e = strpbrk(out, "\r\n;")) *e = 0;
  if (strstr(out, " quit")) g_shopQuit = true;
  logf("p2 menu answer: %s", out);
  return true;
}

// Key events a mission's script waits for ("this player pressed that key"): the game keeps {client, command, event name}
// at 0x141ef51f0 and the player's own game answers "n command". For player 2 the pad does.
bool p2_script_key(int command) {
  const int count = at<int>(0x141ef10ec);
  for (int i = 0; i < count && i < 512; i++) {
    const uintptr_t e = 0x141ef51f0 + uintptr_t(i) * 8;
    const int client = at<int>(e);
    if ((client != 1 && client != -1) || at<uint16_t>(e + 4) != command) continue;
    if (g_shopReplies >= 8) return true;
    snprintf(g_shopReply[g_shopReplies++], sizeof g_shopReply[0], "n %d", command);
    const char* name = reinterpret_cast<const char*(__fastcall*)(uint32_t)>(va(0x140255a60))(at<uint16_t>(e + 6));
    logf("p2 key event: %d %s", command, name ? name : "");
    return true;  // one answer wakes everything that waits for this key
  }
  return false;
}

void shop_send_replies() {  // from the server frame
#ifdef MW3SS_TEST
  if (g_p1Key) {
    char s[16];
    snprintf(s, sizeof s, "n %d", g_p1Key);
    g_p1Key = 0;
    reinterpret_cast<void(__fastcall*)(int, const char*)>(va(0x14012b2a0))(0, s);
  }
#endif
  if (g_p1Zoom) {
    g_p1Zoom = false;
    reinterpret_cast<void(__fastcall*)(int, const char*)>(va(0x14012b2a0))(0, "n 27");
  }
  if (g_p1Ready) {
    g_p1Ready = false;
    reinterpret_cast<void(__fastcall*)(int, const char*)>(va(0x14012b2a0))(0, "n 80");
  }
  for (int i = 0; i < g_shopReplies; i++)
    reinterpret_cast<void(__fastcall*)(int, const char*)>(va(0x14012b2a0))(1, g_shopReply[i]);
  g_shopReplies = 0;
}

// The shop is drawn in player 2's half, after both views, and player 1 plays on: right after the menu opens, the
// game's "a menu has the input" flag is taken away again; the pad reaches the menu through shop_key and the drawing is
// done here.
const Half* g_half = nullptr;  // while set: the game's 2D drawing goes to this half
using ApplyRect_t = void(__fastcall*)(float* place, float* x, float* y, float* w, float* h, int hAlign, int vAlign);
ApplyRect_t g_origApplyRect = nullptr;
void __fastcall hook_apply_rect(float* place, float* x, float* y, float* w, float* h, int hAlign, int vAlign) {  // 0x14008d020
  g_origApplyRect(place, x, y, w, h, hAlign, vAlign);
  if (g_hudPart && hAlign == 8 && vAlign == 8 && GetCurrentThreadId() == g_mainThread) {  // from the top left corner
    if (classic()) {
      if (g_hudPart == 1 && g_half) {  // the map and all on it: from 2 to 102 units, into the corner beside the picture
        float mx, my, side;
        classic_map(*g_half, &mx, &my, &side);
        const bool strip = fabsf(*w - 100.f * place[0]) < 1 && *h < 9.5f * place[1];  // the directions: outside the map, above that of the upper picture, below that of the lower one
        const float fx = side / (100.f * place[0]), fy = side / (100.f * place[1]);
        *x = mx + (*x - place[0x16] - 2.f * place[0]) * fx, *y = my + (*y - place[0x17] - 2.f * place[1]) * fy;
        *w *= fx, *h *= fy;
        if (strip) *y = g_half->y ? my + side : my - 9.f * fy;
      } else if (g_hudPart == 2) *y -= 102.f * place[1];  // the texts under it: where the map was
    } else if (g_hudPart == 1) {  // the map and all on it: larger
      *x = place[0x16] + (*x - place[0x16]) * kMapScale;
      *y = place[0x17] + (*y - place[0x17]) * kMapScale;
      *w *= kMapScale;
      *h *= kMapScale;
    } else {  // the texts under it: further down
      *y += 102.f * (kMapScale - 1.f) * place[1];
    }
  }
  // items anchored to an edge or the centre are moved by the placement itself; the rest (raw, full-screen) here
  auto anchored = [](int a) { return (a >= 1 && a <= 3) || (a >= 7 && a <= 10); };
  if (!g_half || GetCurrentThreadId() != g_mainThread) return;
  const float left = float(g_half->x), top = float(g_half->y), right = left + float(g_half->w), bottom = top + float(g_half->h);
  if (!anchored(hAlign)) *x += left;
  if (!anchored(vAlign)) *y += top;
  if (side_by_side() && *w > float(g_half->w) * 0.95f && *h > float(g_half->h) * 0.6f) {  // made for a wide picture: all of the half
    *x = left, *y = top, *w = right - left, *h = bottom - top;
    return;
  }
  if (*w > float(g_half->w) * 0.8f) {  // a dimming background larger than the half: keep it out of the other one
    if (*y < top) *h -= top - *y, *y = top;
    if (*x < left) *w -= left - *x, *x = left;
    if (side_by_side() && *x + *w > right) *w = right - *x;
    if (!side_by_side() && *h > float(g_half->h) * 0.8f && *y + *h > bottom) *h = bottom - *y;
  }
}

const char* raw_top_menu() {
  const int n = at<int>(0x142605050 + 0x14c0);
  if (n < 1 || n > 16) return "";
  const uintptr_t m = at<uintptr_t>(0x142605050 + 0x1440 + (n - 1) * 8);
  const char* name = m ? *reinterpret_cast<const char* const*>(m + 8) : nullptr;
  return name ? name : "";
}
bool shop_on_top() { return g_shopOpen && p2_ui_open() > 0; }

void draw_p2_shop() {
  if (!shop_on_top() || !g_split) return;
  static uint8_t saved[3][0x70], half[0x70];
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  half_placement(half, 2, false, false);
  const Half r = half_of(2);
  for (int i = 0; i < 3; i++) {
    memcpy(saved[i], reinterpret_cast<void*>(va(places[i])), 0x70);
    memcpy(reinterpret_cast<void*>(va(places[i])), half, 0x70);
  }
  const int arrow = at<int>(0x14260506c);
  at<int>(0x14260506c) = 0;  // no mouse arrow
  g_half = &r;
  {
    ShopData d;
    g_shopText = 2;
    if (d.on) reinterpret_cast<IntFn_t>(va(0x14029d170))(0);
    g_shopText = 0;
    at<int>(0x14260506c) = arrow;
  }
  g_half = nullptr;
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), saved[i], 0x70);
}

// Shop labels name keyboard keys ("Back ESC", "Share $500 F2"): put each player's own buttons there while their shop is
// drawn.
int g_shopText = 0;  // 1, 2: this player's shop is being drawn
const char* shop_label(const char* text) {
  static char out[4][256];
  static int turn = 0;
  if (!text || GetCurrentThreadId() != g_mainThread) return text;
  const bool ps = g_shopText == 2 ? p2_ps() : p1_ps();
  if (g_shopText != 2 && !p1_on_pad()) return text;
  if (!g_shopText && (strlen(text) > 40 || !game_menu_up())) return text;
  if (!g_shopText && !strstr(text, "ESC")) {  // "Friends ^2F^7" and so on in the menus outside a match; "Back ESC" below in every menu
    static const struct { const char *key, *button; } kKeys[] = {{"F", "Y"}, {"F1", "X"}, {"PGUP", "LB"}, {"PGDN", "RB"}, {"HOME", "LT"}, {"END", "RT"}};
    const char* c = menu_shortcuts() ? strchr(text, '^') : nullptr;
    if (!c || !c[1]) return text;
    for (const auto& k : kKeys)
      if (const size_t n = strlen(k.key); !strncmp(c + 2, k.key, n) && (!c[2 + n] || c[2 + n] == '^')) {
        char* o = out[turn++ & 3];
        snprintf(o, sizeof out[0], "%.*s%s%s", int(c - text), text, button_mark(k.button, ps), c + 2 + n);
        return o;
      }
    return text;
  }
  const size_t n = strlen(text);
  if (n < 2 || n > 200) return text;
  const char *from = nullptr, *to = nullptr;
  size_t len = 0;
  auto alnum = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
  auto find = [&](const char* key, bool coloured) {  // the key as a word of its own, maybe between colour codes
    const size_t k = strlen(key);
    for (const char* s = strstr(text, key); s; s = strstr(s + 1, key)) {
      const bool colour = s - text >= 2 && s[-2] == '^';
      if ((coloured && !colour) || (s > text && !colour && alnum(s[-1])) || alnum(s[k])) continue;
      from = s;
      len = k;
      return true;
    }
    return false;
  };
  if (find("ESC", false) || find("Esc", false) || find("B", true)) to = button_mark("B", ps);
  else if (find("F2", false)) to = button_mark("X", ps);
  if (!to) return text;
  char* o = out[turn++ & 3];
  snprintf(o, sizeof out[0], "%.*s%s%s", int(from - text), text, to, from + len);
  return o;
}
using UiText_t = void(__fastcall*)(void* place, const char* text, int max, void* font, float x, float y, int h, int v, float scale,
                                   float* color, int style);
UiText_t g_origUiText = nullptr;
void __fastcall hook_ui_text(void* place, const char* text, int max, void* font, float x, float y, int h, int v, float scale,
                             float* color, int style) {  // 0x14029a2b0
  g_origUiText(place, shop_label(text), max, font, x, y, h, v, scale, color, style);
}
using UiWidth_t = int(__fastcall*)(const char* text, int max, void* font, float scale);
UiWidth_t g_origUiWidth = nullptr;
int __fastcall hook_ui_width(const char* text, int max, void* font, float scale) {  // 0x14029fb10
  return g_origUiWidth(shop_label(text), max, font, scale);
}
using UiWidthStyle_t = int(__fastcall*)(const char* text, int max, void* font, float scale, int style);
UiWidthStyle_t g_origUiWidthStyle = nullptr;
int __fastcall hook_ui_width_style(const char* text, int max, void* font, float scale, int style) {  // 0x14029fb80
  return g_origUiWidthStyle(shop_label(text), max, font, scale, style);
}

using UiKey_t = void(__fastcall*)(int lc, int key, int down);
DWORD g_shareKey = 0;  // when "share" was last pressed for player 1
UiKey_t g_origUiKey = nullptr;
// Enter does nothing in a menu where no row is chosen. The end of a mission is one: it asks for the row "try_again", which
// does not exist. Then the first press chooses the first row.
bool choose_first_row() {
  const uintptr_t dc = va(0x142605050);
  const uintptr_t menu = reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t)>(va(0x1402aaa80))(dc);  // the one that gets the keys
  if (!menu) return false;
  const int count = *reinterpret_cast<int*>(menu + 0xb8);
  const uintptr_t* items = *reinterpret_cast<uintptr_t* const*>(menu + 0xc0);
  for (int i = 0; items && i < count; i++)
    if (items[i] && (*reinterpret_cast<uint32_t*>(items[i] + 0x50) & 6) == 6) return false;  // shown and chosen
  return items && reinterpret_cast<uintptr_t(__fastcall*)(uintptr_t, uintptr_t, int)>(va(0x1402ac5d0))(dc, menu, 1) != 0;
}
uintptr_t raw_top_menu_ptr();
const char* menu_item_name(uintptr_t menu, int i);
int menu_cursor(uintptr_t menu);
const char* menu_focus();
// "LOWER DIFFICULTY" and "LAST CHECKPOINT" are always grey in Special Ops. With two players the first becomes "SPLIT-SCREEN": a copy of the entry "OPTIONS"
// (a button, two icons, the text) in its place. Without split screen the menu gets its own row back.
constexpr char kPageEntry[] = "PAUSE_LIST_2";
void pause_entry() {
  constexpr size_t kSize = 0x1f8;
  alignas(16) static uint8_t mine[4][kSize];
  static uintptr_t own[4] = {};
  if (!strstr(raw_top_menu(), "pausedmenu")) return;
  const uintptr_t m = raw_top_menu_ptr();
  uintptr_t* items = m ? *reinterpret_cast<uintptr_t**>(m + 0xc0) : nullptr;
  const int count = items ? *reinterpret_cast<int*>(m + 0xb8) : 0;
  int from = -1, to = -1;
  for (int i = 0; i + 3 < count; i++) {
    if (!strcmp(menu_item_name(m, i), "PAUSE_LIST_1")) from = i;
    if (!strcmp(menu_item_name(m, i), kPageEntry)) to = i;
  }
  if (from < 0 || to != from + 4) return;
  const bool there = items[to] == reinterpret_cast<uintptr_t>(mine[0]);
  if (there == g_local) return;
  for (int k = 0; k < 4; k++) {
    if (there) {
      items[to + k] = own[k];
      continue;
    }
    own[k] = items[to + k];
    memcpy(mine[k], reinterpret_cast<void*>(items[from + k]), kSize);
    memcpy(mine[k], reinterpret_cast<void*>(own[k]), 0x30);  // the name and the place
    memcpy(mine[k] + 0x108, reinterpret_cast<void*>(own[k] + 0x108), 0x20);  // what happens under the mouse and when it is chosen: that moves the bar
    memcpy(mine[k] + 0x138, reinterpret_cast<void*>(own[k] + 0x138), 0x10);
    *reinterpret_cast<uint32_t*>(mine[k] + 0x50) &= ~3u;
    struct Formula { int what; const void* how; };  // worked out in every picture; below 4: the place, the others are colours
    static Formula kept[4][24];
    int n = 0;
    for (const uintptr_t it : {own[k], items[from + k]}) {
      const auto* formulas = *reinterpret_cast<const Formula* const*>(it + 0x1a0);
      for (int i = 0; formulas && i < *reinterpret_cast<int*>(it + 0x198) && n < 24; i++)
        if ((formulas[i].what < 4) == (it == own[k])) kept[k][n++] = formulas[i];
    }
    *reinterpret_cast<int*>(mine[k] + 0x198) = n;
    *reinterpret_cast<const Formula**>(mine[k] + 0x1a0) = kept[k];
    items[to + k] = reinterpret_cast<uintptr_t>(mine[k]);
  }
  if (!there) {
    *reinterpret_cast<const char**>(mine[3] + 0xf0) = "SPLIT-SCREEN";
    *reinterpret_cast<uintptr_t*>(mine[3] + 0x1b8) = 0;
    logf("split-screen entry in the pause menu");
  }
  menus_recalculate();
}
void __fastcall hook_ui_key(int lc, int key, int down) {  // 0x14029baa0
  if (at<int>(0x1406e2558) <= 1 && lobby_catches(key, down)) return;
  if (!g_inP2Ui && g_page.open) {
    if (down) page_key(key);
    return;
  }
  if (!g_inP2Ui && down && g_local && (key == 13 || key == 200) && g_p1Menu && strstr(raw_top_menu(), "pausedmenu") && !strcmp(menu_focus(), kPageEntry)) {
    const uintptr_t m = raw_top_menu_ptr(), item = (*reinterpret_cast<uintptr_t**>(m + 0xc0))[menu_cursor(m)];
    if (key == 200 && !reinterpret_cast<int(__fastcall*)(int, uintptr_t, float, float)>(va(0x1402add80))(0, item + 8, at<float>(0x142605060), at<float>(0x142605064))) return;
    g_page.open = true, g_page.row = 0;
    logf("split-screen page");
    return;
  }
  if (down && !g_inP2Ui) {
    XPad p;
    // A row for a key of the keyboard waits for one: a controller's arrow or enter took the place of the real key. Call it off.
    if (at<int>(0x142615f80) && p1_any_pad(p) && (p.buttons || menu_stick(p))) key = 27;
    else if (key == 13 && !at<int>(0x142615f80) && !at<int>(0x142615f84) && choose_first_row()) return;
  }
  if (g_inP2Ui || !g_local || !strstr(raw_top_menu(), "armory")) return g_origUiKey(lc, key, down);
  if (key == 168 && down) g_shareKey = GetTickCount();
  BoostedXp boost;
  g_origUiKey(lc, key, down);
}

// The arrow of the mouse in the menus: not while player 1 has a controller, unless the mouse has just been moved.
bool p1_pad_connected();
using Cursor_t = void(__fastcall*)(const float* place, float x, float y, float w, float h, int hAlign, int vAlign, const float* rgba, void* material);
struct Arrow { bool due; const float* place; float x, y, w, h; int hAlign, vAlign; const float* rgba; void* material; } g_arrow = {};
bool g_arrowLater = false;  // our own page is in front: the arrow of the mouse waits until it is drawn, or it was below it
void draw_arrow() {
  if (!g_arrow.due) return;
  g_arrow.due = false;
  const Arrow& a = g_arrow;
  reinterpret_cast<Cursor_t>(va(0x14028c2b0))(a.place, a.x, a.y, a.w, a.h, a.hAlign, a.vAlign, a.rgba, a.material);
}
void __fastcall hook_menu_cursor(const float* place, float x, float y, float w, float h, int hAlign, int vAlign, const float* rgba, void* material) {  // 0x14029d60a
  static float last[2] = {};
  static bool have = false;
  static DWORD moved = 0;
  const float now[2] = {at<float>(0x142605060), at<float>(0x142605064)};
  if (have && (now[0] != last[0] || now[1] != last[1])) moved = GetTickCount();
  have = true;
  last[0] = now[0];
  last[1] = now[1];
  if (p1_pad_connected() && (!moved || GetTickCount() - moved > 3000)) return;
  g_arrow = {true, place, x, y, w, h, hAlign, vAlign, rgba, material};
  if (!g_arrowLater) draw_arrow();
}

void hook_ui_refresh(int lc) {  // calls of 0x14029d170 by the game: player 1's menus
  auto draw = reinterpret_cast<IntFn_t>(va(0x14029d170));
  if (g_inP2Ui || !strstr(raw_top_menu(), "armory")) return draw(lc);
  BoostedXp boost;
  g_shopText = 1;
  if (!g_split) {
    draw(lc);
    g_shopText = 0;
    return;
  }
  static uint8_t saved[3][0x70], half[0x70];  // player 1's shop fits in the top half
  const uintptr_t places[3] = {0x140717330, 0x1407173a0, 0x1407172c0};
  half_placement(half, 1, false, false);
  const Half r = half_of(1);
  if (r.x || r.y) g_half = &r;
  for (int i = 0; i < 3; i++) {
    memcpy(saved[i], reinterpret_cast<void*>(va(places[i])), 0x70);
    memcpy(reinterpret_cast<void*>(va(places[i])), half, 0x70);
  }
  draw(lc);
  g_half = nullptr;
  g_shopText = 0;
  for (int i = 0; i < 3; i++) memcpy(reinterpret_cast<void*>(va(places[i])), saved[i], 0x70);
}

// X on player 1's controller shares money in a shop, as for player 2. If the controller part already sent the key
// itself, nothing is added.
void p1_share_button() {
  static bool was = false;
  static DWORD pressedAt = 0;
  XPad p{};
  const bool shop = g_local && game_menu_up() && strstr(raw_top_menu(), "armory") && p1_on_pad() && g_xget;
  const bool x = g_local && g_xget && pad_read(g_p1Slot, p) && (p.buttons & X_X);
  if (shop && x && !was) pressedAt = GetTickCount();  // not when it is still held from opening the shop
  was = x;
  if (!shop) pressedAt = 0;
  if (!pressedAt || GetTickCount() - pressedAt < 60) return;
  if (g_shareKey + 5 < pressedAt) {
    auto press = reinterpret_cast<UiKey_t>(va(0x14029baa0));
    press(0, 168, 1);
    press(0, 168, 0);
  }
  pressedAt = 0;
}

void shop_end(const char* why) {
  g_shopOpen = false;
  for (auto& v : g_p2Ui.vars)
    if (v.name && v.type == 2 && v.value) {
      reinterpret_cast<void(__fastcall*)(uintptr_t)>(va(0x1402be460))(v.value);
      v.type = 0;
      v.value = 0;
    }
  g_p2Ui.count = 0;
  g_p2.heldMask = g_p2.pad.buttons;  // the closing button must not also act in the game
  if (!g_shopQuit && g_shopReplies < 8) snprintf(g_shopReply[g_shopReplies++], sizeof g_shopReply[0], "mr %d quit", g_shopIndex);
  logf("p2 menu closed: %s", why);
}

// A shop list starts on its first row; the game picks "share $500", which comes first in the menu's item list. Going
// back from a list returns to the row it was opened from.
struct ShopRows {
  uintptr_t last = 0;
  int frames = 0, start = -1, seenN = 0;
  struct { uintptr_t menu; int cursor; } seen[8] = {};
};
void shop_first_row(ShopRows& s) {
  auto& [last, frames, start, seenN, seen] = s;
  const uintptr_t dc = va(0x142605050);
  const int n = at<int>(dc + 0x14c0);
  const bool shop = g_local && at<int>(0x1406e2558) == 6 && n >= 1 && n <= 16 && strstr(raw_top_menu(), "armory");
  if (!shop) {
    last = 0;
    seenN = 0;
    return;
  }
  const uintptr_t menu = at<uintptr_t>(dc + 0x1440 + (n - 1) * 8);
  int& cursor = at<int>(at<uintptr_t>(menu) + 0xa8);
  if (menu != last) {
    last = menu;
    frames = 0;
    start = -1;
    for (int i = 0; i < seenN; i++)
      if (seen[i].menu == menu) start = seen[i].cursor;
    const int count = at<int>(menu + 0xb8);
    const uintptr_t items = at<uintptr_t>(menu + 0xc0);
    for (int i = 0; start < 0 && items && i < count && i < 512; i++) {
      const uintptr_t item = at<uintptr_t>(items + i * 8);
      const char* name = item ? at<const char*>(item) : nullptr;
      if (name && strstr(name, "_POPUP_")) start = i;
    }
  }
  if (start > 0 && frames < 3) {  // a few frames: rows become selectable when the menu has been worked out once
    frames++;
    if (cursor != start) {
      cursor = start - 1;
      auto next = reinterpret_cast<void*(__fastcall*)(uintptr_t, uintptr_t, int)>(va(0x1402ac5d0));
      BoostedXp boost;  // (player 2's data already has it)
      next(dc, menu, 1);
    }
    return;
  }
  int i = 0;
  while (i < seenN && seen[i].menu != menu) i++;
  if (i == seenN && seenN < 8) seenN++;
  if (i < 8) seen[i] = {menu, cursor};
}

void shop_frame(bool inGame) {
  if (!inGame) {
    g_shopWant[0] = 0;
    g_shopOpen = false;
    g_p2Ui.count = 0;
    g_shopReplies = 0;
    return;
  }
  static int level = -1;
  if (const int id = at<int>(0x14252b5c4); id != level) {  // restarted: the new round knows nothing of an open shop
    level = id;
    g_shopWant[0] = 0;
    g_shopClose = false;
    if (g_shopOpen) {
      g_shopQuit = true;
      shop_end("restart");
    }
    g_shopReplies = 0;
  }
  if (g_shopOpen && g_shopClose) {
    ShopData d;
    if (d.on) reinterpret_cast<void(__fastcall*)(int, uint8_t)>(va(0x140299aa0))(0, 1);
  }
  g_shopClose = false;
  if (g_shopOpen && p2_ui_open() == 0) shop_end("done");
  if (g_shopWant[0] && !g_shopOpen && (!game_menu_up() || strstr(raw_top_menu(), "armory")) &&
      !g_menu.open && !load_wait()) {
    char name[64];
    snprintf(name, sizeof name, "%s", g_shopWant);
    g_shopWant[0] = 0;
    g_shopOpen = true;
    g_shopQuit = false;
    p2_ui_make();
    {
      ShopData d;
      at<int>(0x142615b20) = 9;  // a mission's popup (0x14029ce80, without moving the mouse)
      reinterpret_cast<void(__fastcall*)(uintptr_t, const char*)>(va(0x1402ad950))(va(kUi), name);
    }
    g_p2.heldMask |= g_p2.pad.buttons;  // the button that opened it must be let go first
    logf("p2 menu open: %s", name);
  }
}


// Player 2's pad while their menu is open.
void shop_input(const XPad& p, WORD pressed) {
  static int last = 0;
  static DWORD repeatAt = 0;
  const int dir = (p.buttons & X_UP) || p.ly > 20000 ? 154 : (p.buttons & X_DOWN) || p.ly < -20000 ? 155
                : (p.buttons & X_LEFT) || p.lx < -20000 ? 156 : (p.buttons & X_RIGHT) || p.lx > 20000 ? 157 : 0;
  const DWORD now = GetTickCount();
  if (dir && (dir != last || now >= repeatAt)) {
    shop_key(dir);
    repeatAt = now + (dir != last ? 400 : 120);
  }
  last = dir;
  if (pressed & X_A) shop_key(13);
  if (pressed & X_X) shop_key(168);  // F2: share $500 with the other player
  if (pressed & (X_B | X_START)) shop_key(27);
}

// ---- Split screen in the game's own menus ----
// "SPLIT SCREEN" stands under "SOLO PLAY" in the Special Ops menu and opens the same pages: mode, then the list of maps
// or missions with their pictures. Under the picture both players are shown. Choosing a map gives the difficulty and the
// roles where there are any, both players say they are ready, and it starts. Nothing here goes through the game's online
// lobbies: the choice is read from the list, the game's own button is not pressed.
struct LobbyMission { const char *map, *name, *role[2]; };  // role: the one the menu names, the other one
const LobbyMission kSurvivalMaps[] = {  // in the order of the game's list
    {"so_survival_mp_paris", "RESISTANCE"},   {"so_survival_mp_village", "VILLAGE"},   {"so_survival_mp_interchange", "INTERCHANGE"},
    {"so_survival_mp_underground", "UNDERGROUND"}, {"so_survival_mp_dome", "DOME"},    {"so_survival_mp_bravo", "MISSION"},
    {"so_survival_mp_seatown", "SEATOWN"},    {"so_survival_mp_carbon", "CARBON"},     {"so_survival_mp_bootleg", "BOOTLEG"},
    {"so_survival_mp_hardhat", "HARDHAT"},    {"so_survival_mp_lambeth", "FALLEN"},    {"so_survival_mp_radar", "OUTPOST"},
    {"so_survival_mp_alpha", "LOCKDOWN"},     {"so_survival_mp_plaza2", "ARKADEN"},    {"so_survival_mp_exchange", "DOWNTURN"},
    {"so_survival_mp_mogadishu", "BAKAARA"}};
const LobbyMission kSpecOps[] = {
    {"so_deltacamp", "STAY SHARP"},
    {"so_milehigh_hijack", "MILEHIGH JACK"},
    {"so_zodiac2_ny_harbor", "OVER REACTOR"},
    {"so_assassin_payback", "HIT AND RUN"},
    {"so_killspree_paris_a", "TOXIC PARADISE"},
    {"so_timetrial_london", "FIREWALL", {"CAMERAS", "ON FOOT"}},
    {"so_stealth_warlord", "FATAL EXTRACTION"},
    {"so_rescue_hijack", "HOSTAGE TAKER"},
    {"so_trainer2_so_deltacamp", "CHARGES SET"},
    {"so_stealth_prague", "RESISTANCE MOVEMENT"},
    {"so_heliswitch_berlin", "LITTLE BROS", {"HELICOPTER", "ON FOOT"}},
    {"so_ied_berlin", "INVISIBLE THREAT", {"BOMB SUIT", "SNIPER"}},
    {"so_jeep_paris_b", "SERVER CRASH"},
    {"so_littlebird_payback", "SMACK TOWN", {"ON FOOT", "HELICOPTER"}},
    {"so_nyse_ny_manhattan", "FLOOD THE MARKET"},
    {"so_assault_rescue_2", "FIRE MISSION", {"AC-130 GUNNER", "ON FOOT"}}};
enum { LR_SKILL, LR_ROLE, LR_PLACE, LR_READY, LR_COUNT };
struct Lobby {
  const LobbyMission* chosen = nullptr;  // picked in the list, being set up
  int row = LR_READY, skill = 1;
  bool role2 = false, ready[2] = {};
  DWORD bothSince = 0;
} g_lobby;
int g_skillWas[3] = {-1, -1, -1};  // the game's own difficulty settings, put back afterwards
uintptr_t skill_dvar(int i) {  // g_gameskill and the one of each player
  return i == 0 ? reinterpret_cast<uintptr_t (*)(const char*)>(va(0x1402c3890))("g_gameskill") : at<uintptr_t>(0x14252b608 + uintptr_t(i - 1) * 8);
}

uintptr_t raw_top_menu_ptr() {
  const int n = at<int>(0x142605050 + 0x14c0);
  return n < 1 || n > 16 ? 0 : at<uintptr_t>(0x142605050 + 0x1440 + (n - 1) * 8);
}
const char* menu_item_name(uintptr_t menu, int i) {
  if (!menu || i < 0 || i >= *reinterpret_cast<int*>(menu + 0xb8)) return "";
  const uintptr_t item = (*reinterpret_cast<uintptr_t**>(menu + 0xc0))[i];
  const char* n = item ? *reinterpret_cast<const char**>(item) : nullptr;
  return n ? n : "";
}
int menu_cursor(uintptr_t menu) {
  const uintptr_t window = menu ? *reinterpret_cast<uintptr_t*>(menu) : 0;
  return window ? *reinterpret_cast<int*>(window + 0xa8) : -1;
}
const char* menu_focus() {
  const uintptr_t m = raw_top_menu_ptr();
  return menu_item_name(m, menu_cursor(m));
}

// The new button. Each button of that menu is four items (bar, two icons, text) with formulas for its own row, so the rows
// stay and what they do moves: the row under "SOLO PLAY" gets its action, "CALLSIGN" and "BARRACKS" go one down, and
// "STORE" makes room (it only sells online).
constexpr char kSplitButton[] = "SPECOPS_BUTTON_LIST_3";
void add_split_button(uintptr_t menu) {
  static const char* const kText = "SPLIT SCREEN";
  uintptr_t* items = *reinterpret_cast<uintptr_t**>(menu + 0xc0);
  const int count = *reinterpret_cast<int*>(menu + 0xb8);
  int row[4] = {-1, -1, -1, -1};  // rows 2 to 5
  for (int i = 0; i + 3 < count; i++)
    for (int k = 0; k < 4; k++) {
      char name[32];
      snprintf(name, sizeof name, "SPECOPS_BUTTON_LIST_%d", k + 2);
      if (!strcmp(menu_item_name(menu, i), name)) row[k] = i;
    }
  if (row[0] < 0 || row[1] != row[0] + 4 || row[2] != row[0] + 8 || row[3] != row[0] + 12) return;
  auto field = [&](int r, int part, size_t off) -> uintptr_t& { return *reinterpret_cast<uintptr_t*>(items[row[r] + part] + off); };
  if (field(1, 3, 0xf0) == reinterpret_cast<uintptr_t>(kText)) return;  // done
  for (int r = 3; r > 0; r--) {
    field(r, 0, 0x128) = field(r - 1, 0, 0x128);                                      // action
    for (int part = 1; part < 3; part++) field(r, part, 0x1a8) = field(r - 1, part, 0x1a8);  // when the icons show
    field(r, 3, 0xf0) = field(r - 1, 3, 0xf0);                                        // text, or its formula
    field(r, 3, 0x1b8) = field(r - 1, 3, 0x1b8);
  }
  field(1, 3, 0xf0) = reinterpret_cast<uintptr_t>(kText);
  field(1, 3, 0x1b8) = 0;
  menus_recalculate();
  logf("split screen button added");
}

bool lobby_page() {
  const char* top = raw_top_menu();
  if (at<uint8_t>(0x1406446ac)) return false;  // online co-op with a friend
  return g_p2Joined && !g_local && (!strcmp(top, "popmenu_specops_survival") || !strcmp(top, "popmenu_specops_mission"));
}
const LobbyMission* lobby_focus() {  // the map or mission the list stands on
  const char *top = raw_top_menu(), *name = menu_focus(), *n = strstr(name, "BUTTON_LIST_");
  const int row = n ? atoi(n + 12) : -1;
  if (row < 0 || row > 15) return nullptr;
  return strstr(top, "survival") ? &kSurvivalMaps[row] : &kSpecOps[row];
}
bool lobby_row_used(int row) {
  const LobbyMission* m = g_lobby.chosen;
  return row >= LR_PLACE || (m && (row == LR_SKILL ? strncmp(m->map, "so_survival", 11) != 0 : m->role[0] != nullptr));
}
void lobby_reset() {
  g_lobby.chosen = nullptr;
  g_lobby.ready[0] = false;
  g_lobby.bothSince = 0;
}
void lobby_step(int by) {  // left and right
  Lobby& l = g_lobby;
  if (l.row == LR_PLACE) {
    g_place = (g_place + by + 6) % 6;
    return settings_save();
  }
  if (l.row == LR_SKILL) l.skill = (l.skill - 1 + by + 3) % 3 + 1;
  if (l.row == LR_ROLE) l.role2 = !l.role2;
  if (l.row != LR_READY) l.ready[0] = l.ready[1] = false;
}
// Where the rows of the panel were drawn, in parts of the picture: for the mouse.
struct { float x0, x1, y0[LR_COUNT], y1[LR_COUNT]; } g_lobbyPlace = {};
int lobby_row_at_mouse() {
  POINT p;
  RECT c;
  const HWND w = GetForegroundWindow();
  if (!GetCursorPos(&p) || !ScreenToClient(w, &p) || !GetClientRect(w, &c) || c.right < 1 || c.bottom < 1) return -1;
  const float x = float(p.x) / float(c.right), y = float(p.y) / float(c.bottom);
  if (x < g_lobbyPlace.x0 || x > g_lobbyPlace.x1) return -1;
  for (int i = 0; i < LR_COUNT; i++)
    if (lobby_row_used(i) && y >= g_lobbyPlace.y0[i] && y < g_lobbyPlace.y1[i]) return i;
  return -1;
}
bool lobby_catches(int key, int down) {  // player 1's keys at the menus; true: the game's menus do not get it
  Lobby& l = g_lobby;
  const char* top = raw_top_menu();
  bool press = key == 13;
  if (key == 200) {  // mouse: only on the list, not on the buttons at the bottom
    POINT p;
    RECT r;
    const HWND w = GetForegroundWindow();
    press = GetCursorPos(&p) && ScreenToClient(w, &p) && GetClientRect(w, &r) && p.x * 100 < r.right * 36;
    // Where a button reaches further than that, as the game does it (0x1402aac50): SOLO PLAY pressed there still led to split screen.
    const uintptr_t m = raw_top_menu_ptr();
    const int i = menu_cursor(m);
    if (!press && m && i >= 0 && i < *reinterpret_cast<int*>(m + 0xb8))
      if (const uintptr_t item = (*reinterpret_cast<uintptr_t**>(m + 0xc0))[i])
        press = reinterpret_cast<int(__fastcall*)(int, uintptr_t, float, float)>(va(0x1402add80))(0, item + 8, at<float>(0x142605060), at<float>(0x142605064)) != 0;
  }
  if (!strcmp(top, "main_specops") && down && press) {
    const char* name = menu_focus();
    if (!strcmp(name, kSplitButton)) {
      g_p2Joined = true;
      bool byPad = false;
      XPad p;
      for (int i = 0; i < 6; i++) byPad |= pad_read(i, p) && (p.buttons & X_A);
      g_p1Keyboard = !byPad;
      g_p2.lastScan = 0;
    }
    else if (!strncmp(name, "SPECOPS_BUTTON_LIST_", 20)) g_p2Joined = false;  // solo play and the rest
    return false;  // the button does what "SOLO PLAY" does
  }
  if (!lobby_page()) return false;
  if (key == 200 && l.chosen)
    if (const int row = lobby_row_at_mouse(); row >= 0) {
      if (!down) return true;
      l.row = row;
      if (row == LR_READY) l.ready[0] = !l.ready[0];
      else lobby_step(1);
      return true;
    }
  if (key == 200 && down && l.chosen) {  // a click: choose another one, or a button at the bottom
    lobby_reset();
    if (!press) return false;
  }
  if (!l.chosen) {
    if (!press) return false;
    if (down && (l.chosen = lobby_focus())) {
      l.row = LR_READY;
      if (lobby_row_used(LR_ROLE)) l.row = LR_ROLE;
      if (lobby_row_used(LR_SKILL)) l.row = LR_SKILL;
      l.ready[0] = l.row == LR_READY;  // nothing to set up
      l.ready[1] = false;              // player 2 agrees to this one
      logf("lobby: %s", l.chosen->map);
    }
    return true;
  }
  if (!down) return true;
  if (key == 154 || key == 155) {
    const int d = key == 154 ? LR_COUNT - 1 : 1;
    do l.row = (l.row + d) % LR_COUNT;
    while (!lobby_row_used(l.row));
  }
  if (key == 156) lobby_step(-1);
  if (key == 157) lobby_step(1);
  if (key == 13) {
    if (l.row == LR_READY) l.ready[0] = !l.ready[0];
    else l.row = LR_READY;
  }
  if (key == 27) lobby_reset();
  return true;
}
bool can_swap() { return g_p1Slot >= 0 && g_p2.connected && !g_p2.fake; }
WORD g_lobbyWas = 0xFFFF;  // player 1's buttons in the lobby, one picture ago
void swap_pads() {
  if (!can_swap()) return;
  if (g_swap[0] >= 0) g_swap[0] = g_swap[1] = -1;
  else g_swap[1] = g_p2.index < 0 ? g_p2Raw : g_p2.index, g_swap[0] = g_p1Slot;
  g_p2.heldMask = 0xFFFF;
  g_lobbyWas = 0xFFFF;  // pressed by player 2, the button is player 1's now and still down: it swapped them back at once
  g_lobby.ready[0] = g_lobby.ready[1] = false;
  logf("the controllers are swapped: player 1 %s, player 2 %s", pad_name(g_p1Slot), pad_name(g_p2.index < 0 ? g_p2Raw : g_p2.index));
}
void lobby_pad_menu(WORD pressed) {  // player 2's pad at the menus
  if (lobby_page()) {
    if (pressed & X_Y) return swap_pads();
    if (pressed & X_A) g_lobby.ready[1] = !g_lobby.ready[1];
    if ((pressed & X_B) && !g_lobby.ready[1] && g_p1Slot < 0 && !g_p1Keyboard && g_origUiKey) {  // the only controller: it can go back, too
      if (g_lobby.chosen) return lobby_reset();
      g_origUiKey(0, 27, 1);
      g_origUiKey(0, 27, 0);
      return;
    }
    if (pressed & X_B) g_lobby.ready[1] = false;
  }
}
// The groups of Survival maps and missions open with the rank (7, 14, 24 and 4, 9, 14); two friends on a new PC could only choose from the first.
// The menus compare the rank with a table of the game (row: group, column 5: rank needed): there every group gets what the first one has, 0.
// Rank, stars, best times and what is saved stay as they are.
#ifdef MW3SS_TEST
bool g_lockGroups = false;  // "!lock 1": to see them locked
#endif
void open_all_groups() {
  struct Cell { const char* text; int hash; };
  struct Table { const char* name; int columns, rows; Cell* cells; }* t = nullptr;
  reinterpret_cast<void(__fastcall*)(const char*, Table**)>(va(0x1402c0430))("sp/specOpsTable.csv", &t);
  if (!t || !t->cells || t->columns < 6) return;
  auto cell = [&](int row, int column) -> Cell& { return t->cells[row * t->columns + column]; };
  auto row_of = [&](const char* group) {
    for (int r = 0; r < t->rows; r++)
      if (cell(r, 1).text && !strcmp(cell(r, 1).text, group)) return r;
    return -1;
  };
  const int first = row_of("so_survival_1");
  if (first < 0 || !cell(first, 5).text || strcmp(cell(first, 5).text, "0")) return;  // not the table we know
  Cell none = cell(first, 5);
#ifdef MW3SS_TEST
  if (g_lockGroups) none.text = "99";
#endif
  int opened = 0;
  for (const char* kind : {"so_survival_", "so_mw3_mission_", "so_chaos_"})
    for (int i = 2; i <= 4; i++) {
      char group[32];
      snprintf(group, sizeof group, "%s%d", kind, i);
      if (const int r = row_of(group); r >= 0 && cell(r, 5).text && strcmp(cell(r, 5).text, none.text)) cell(r, 5) = none, opened++;
    }
  if (opened) logf("groups of missions: %d now need rank %s", opened, none.text);
}
void lobby_menus() {  // every frame at the menus
  static DWORD looked = 0;
  if (GetTickCount() - looked > 200) looked = GetTickCount(), open_all_groups();
  static char last[64] = "";
  static bool open = false;  // the two missions for two players only are open
  Lobby& l = g_lobby;
  const char* top = raw_top_menu();
  if (strncmp(top, last, sizeof last - 1)) {
    logf("main menu: %s", top[0] ? top : "-");
    snprintf(last, sizeof last, "%s", top);
    lobby_reset();
  }
  if (!strcmp(top, "main_specops")) add_split_button(raw_top_menu_ptr());
  {
    XPad p{};
    const WORD now = lobby_page() && pad_read(g_p1Slot, p) ? p.buttons : 0xFFFF;
    const bool swap = now & ~g_lobbyWas & X_Y;
    g_lobbyWas = now;
    if (swap) swap_pads();
  }
  const bool page = lobby_page(), want = page && strstr(top, "mission");
  if (want != open && g_origCbuf) {
    open = want;
    g_origCbuf(0, open ? "set solo_play 0\n" : "set solo_play 1\n");
  }
  if (!page) {
    g_lobby.ready[1] = false;
    return;
  }
  if (!g_p2.connected) l.ready[1] = false;
  if (!l.chosen || !l.ready[0] || !l.ready[1]) {
    l.bothSince = 0;
    return;
  }
  if (!l.bothSince) l.bothSince = GetTickCount();
  if (GetTickCount() - l.bothSince < 3000) return;
  snprintf(g_pendingMap, sizeof g_pendingMap, "%s", l.chosen->map);
  g_roleP2 = l.chosen->role[0] && l.role2;
  if (lobby_row_used(LR_SKILL))
    for (int i = 0; i < 3; i++)
      if (const uintptr_t skill = skill_dvar(i)) {
        if (g_skillWas[i] < 0) g_skillWas[i] = *reinterpret_cast<int*>(skill + 0x10);
        reinterpret_cast<void (*)(uintptr_t, int)>(va(0x1402c5ad0))(skill, l.skill);
      }
  lobby_reset();
  l.ready[1] = false;
}

bool p1_pad_connected() {
  static DWORD at = 0;
  static bool found = false;
  if (!at || GetTickCount() - at > 1000) {
    at = GetTickCount();
    found = false;
    XPad p;
    found = p1_read(&p);
  }
  return found;
}

#ifdef MW3SS_TEST
bool g_sheet = false;  // "!sheet 1": all button pictures at once
void glyph_sheet() {
  if (!g_sheet) return;
  const float w = float(vid_w()), h = float(vid_h()), back[4] = {0.1f, 0.1f, 0.12f, 1}, white[4] = {1, 1, 1, 1};
  hud_rect(0, 0, w, h, back);
  static const char* const rows[] = {"Xbox  \x01""A \x01""B \x01""C \x01""D \x01""i \x01""j \x01""k \x01""l \x01""z \x01""s end", "PS  \x01""a \x01""b \x01""c \x01""d \x01""e \x01""f \x01""g \x01""h \x01""y \x01""o end", "Pad  \x01""m \x01""n \x01""u \x01""v \x01""w \x01""x \x01""q end"};
  float y = h * 0.08f;
  for (const float s : {0.3f, 0.5f, 0.75f, 1.2f})
    for (const char* r : rows) hud_text(r, w * 0.03f, y, s * h / 720, white), y += h * (0.022f + 0.058f * s);
}
#endif
void lobby_draw() {  // under the picture of the map
  Lobby& l = g_lobby;
  const float k = hud_k(), middle = (float(vid_w()) - 1280 * k) / 2, over = middle + (778 + 408 + 8) * k - float(vid_w());
  const float left = over > 0 ? middle - over : middle;  // 4:3 screens
  const float white[4] = {1, 1, 1, 0.95f}, grey[4] = {0.72f, 0.74f, 0.7f, 1}, green[4] = {0.62f, 0.95f, 0.5f, 1}, red[4] = {1, 0.45f, 0.38f, 1},
              card[4] = {0.1f, 0.12f, 0.11f, 0.85f}, bar[4] = {0.45f, 0.5f, 0.43f, 0.95f}, head[4] = {0.16f, 0.19f, 0.18f, 0.95f};
  constexpr float x0 = 778, w0 = 408;  // the width of the game's own picture
  auto box = [&](float x, float y, float w, float h, const float* c) { hud_rect(left + x * k, y * k, w * k, h * k, c); };
  auto text = [&](const char* s, float x, float y, float size, const float* c) { hud_text(s, left + x * k, y * k, size * k, c); };
  auto right = [&](const char* s, float x, float y, float size, const float* c) { hud_text(s, left + x * k - hud_width(s, size * k), y * k, size * k, c); };
  const bool pad1 = p1_pad_connected(), ps2 = p2_ps();
  char s[200];
  float y = 438;
  // the two players
  for (int p = 0; p < 2; p++) {
    const bool here = p == 0 || g_p2.connected;
    box(x0, y, w0, 40, card);
    box(x0, y, 4, 40, l.ready[p] ? green : here ? bar : red);
    snprintf(s, sizeof s, "PLAYER %d", p + 1);
    text(s, x0 + 14, y + 18, 0.4f, white);
    const char* device = p == 0 ? (pad1 && g_p1Slot >= 0 ? pad_name(g_p1Slot) : pad1 ? "Xbox controller" : "Keyboard and mouse") : !here ? "Connect a controller" : g_p2.fake ? "Xbox controller" : pad_name(g_p2.index < 0 ? g_p2Raw : g_p2.index);
    text(device, x0 + 14, y + 35, 0.31f, here ? grey : red);
    if (l.ready[p]) right("READY", x0 + w0 - 12, line_in(y, 40, 0.46f), 0.46f, green);
    else if (p == 0) right(l.chosen ? "Not ready" : "Choosing", x0 + w0 - 12, line_in(y, 40, 0.36f), 0.36f, grey);
    else if (here) {
      snprintf(s, sizeof s, "Press %s when ready", button_mark("A", ps2));
      right(s, x0 + w0 - 12, line_in(y, 40, 0.36f), 0.36f, white);
    }
    y += 44;
  }
  // what player 1 sets up
  if (l.bothSince) {
    const int left3 = 3 - int((GetTickCount() - l.bothSince) / 1000);
    snprintf(s, sizeof s, "STARTING IN %d", left3 < 1 ? 1 : left3);
    box(x0, y, w0, 34, head);
    text(s, x0 + (w0 - hud_width(s, 0.42f * k) / k) / 2, line_in(y, 34, 0.42f), 0.42f, green);
  } else if (l.chosen) {
    static const char* const skills[] = {"", "REGULAR", "HARDENED", "VETERAN"};
    int rows = 0;
    for (int i = 0; i < LR_COUNT; i++) rows += lobby_row_used(i);
    const float step = rows > 3 ? 27 : 30;
    for (int i = 0; i < LR_COUNT; i++) {
      if (!lobby_row_used(i)) continue;
      const bool on = i == l.row;
      box(x0, y, w0, step - 2, on ? bar : head);
      const float W = float(vid_w()), H = float(vid_h());
      g_lobbyPlace.x0 = (left + x0 * k) / W, g_lobbyPlace.x1 = (left + (x0 + w0) * k) / W;
      g_lobbyPlace.y0[i] = y * k / H, g_lobbyPlace.y1[i] = (y + step) * k / H;
      if (i == LR_READY) snprintf(s, sizeof s, "%s", l.ready[0] ? "WAITING FOR PLAYER 2" : "READY UP");
      if (i == LR_SKILL) snprintf(s, sizeof s, "< %s >", skills[l.skill]);
      if (i == LR_ROLE) snprintf(s, sizeof s, "< P1 %s, P2 %s >", l.chosen->role[l.role2 ? 1 : 0], l.chosen->role[l.role2 ? 0 : 1]);
      if (i == LR_PLACE) snprintf(s, sizeof s, "< %s >", kPlaceNames[g_place]);
      if (i == LR_READY) text(s, x0 + 14, line_in(y, step - 2, 0.38f), 0.38f, on ? white : grey);
      else {
        text(i == LR_SKILL ? "DIFFICULTY" : i == LR_ROLE ? "ROLES" : "PLAYER 1'S HALF", x0 + 14, line_in(y, step - 2, 0.35f), 0.35f, on ? white : grey);
        right(s, x0 + w0 - 12, line_in(y, step - 2, 0.33f), 0.33f, on ? white : grey);
      }
      y += step;
    }
  }
  if (!l.bothSince && can_swap()) {
    snprintf(s, sizeof s, "%s SWAP CONTROLLERS", button_mark("Y", real_slot(g_p1Slot) >= 4));
    right(s, x0 + w0 - 12, y + 16, 0.28f, grey);
  }
}

// Called every frame before the screen is drawn: starts a pending split-screen mission, turns split screen on once
// the mission runs, and cleans up when the game is back at the menus.
void menu_frame() {
  const int state = at<int>(0x1406e2558);
  if (state != g_lastConnState) {
    logf("connection state %d -> %d", g_lastConnState, state);
    g_lastConnState = state;
  }
  if (g_pendingMap[0]) {
    char map[64];
    snprintf(map, sizeof map, "%s", g_pendingMap);
    g_pendingMap[0] = 0;
    local_start(map, !strncmp(map, "so_survival", 11));
  }
  if (state <= 1 && !g_local) lobby_menus();
  pause_frame();
  shop_frame(g_local && state == 6);
  p1_share_button();
  static ShopRows rows1, rows2;
  shop_first_row(rows1);
  if (g_shopOpen) {
    ShopData d;
    if (d.on) shop_first_row(rows2);
  } else {
    rows2 = ShopRows{};
  }
  full_menu_frame(g_local && state == 6);
  if (g_local && state == 6) g_sawActive = true;
  if (g_local && g_p2Joined && state == 6 && !g_split && !g_menuFull) set_split(2);
  if (g_local && g_sawActive && state <= 1) {  // back at the menus
    g_sawActive = false;
    set_split(0);
    local_stop();
    for (int i = 0; i < 3; i++)
      if (g_skillWas[i] >= 0) {
        if (const uintptr_t skill = skill_dvar(i)) reinterpret_cast<void (*)(uintptr_t, int)>(va(0x1402c5ad0))(skill, g_skillWas[i]);
        g_skillWas[i] = -1;
      }
  }
}

void hook_ui_draw() {  // 0x14008393c: 2D setup after the menus; draw the "player 2" line on top when not in a game
  reinterpret_cast<Void_t>(va(0x1401d2930))();
  if (g_p1Lost && !strcmp(raw_top_menu(), "pausedmenu")) {
    const float k = hud_k(), H = float(vid_h()), W = float(vid_w()), c[4] = {1, 1, 1, 0.95f}, bg[4] = {0, 0, 0, 0.6f};
    char text[160];
    snprintf(text, sizeof text, "PLAYER 1: CONNECT A CONTROLLER  (PLAYER 2: %s TO GO ON WITHOUT)", button_mark("START", p2_ps()));
    hud_rect(0, H - 40 * k, W, 40 * k, bg);
    hud_text(text, (W - hud_width(text, 0.38f * k)) / 2, H - 13 * k, 0.38f * k, c);
  }
  g_arrowLater = false;
  if (at<int>(0x1406e2558) > 1 || !g_xget) return draw_arrow();  // in a mission or loading one
#ifdef MW3SS_TEST
  struct Sheet { ~Sheet() { glyph_sheet(); } } sheet;
#endif
  g_arrowLater = lobby_page();
  if (g_arrowLater) lobby_draw();
  draw_arrow();
}

// The game checks its online login (0x1401f2a50) and ends the match when that failed, also one that never leaves this PC.
void __fastcall hook_online_check(int state) {  // 0x1401f2010
  if (!g_local) reinterpret_cast<void(__fastcall*)(int)>(va(0x1401f2a50))(state);
}

// The game's own errors (0x14023c700): written to the log, which tells why a match ended. Losing the online service is no
// reason to end a match that never leaves this PC.
using GameError_t = void(__fastcall*)(int kind, const char* text, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
GameError_t g_origError = nullptr;
void __fastcall hook_game_error(int kind, const char* text, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f) {
  const uintptr_t from = reinterpret_cast<uintptr_t>(__builtin_return_address(0)) - va(0);
  const bool skip = g_local && text && strstr(text, "DEMONWARE");
  static DWORD said = 0;
  if (!skip || GetTickCount() - said > 5000) {
    said = GetTickCount();
    logf("game error %d from +%llx%s: %.200s", kind, (unsigned long long)from, skip ? " (skipped)" : "", text ? text : "-");
  }
  if (!skip && g_local) g_sawActive = true;  // ended while loading: menu_frame cleans up once the menus are back
  // The game jumps out of whatever it is doing. In the middle of a shop's menu level 50, or player 2's data, would stay in place
  // of player 1's own and be saved.
  if (!skip && GetCurrentThreadId() == g_mainThread) {
    if (BoostedXp::active) BoostedXp::active->undo();
    if (ShopData::active) ShopData::active->undo();
    if (g_hudDataOut) {
      p2_hud_data_back();
      at<int>(0x140514584) = 0;  // "we" are player 1 again
    }
    g_half = nullptr;
    g_ox = 0;
    g_shopText = 0;
  }
  if (!skip) g_origError(kind, text, a, b, c, d, e, f);
}

bool install_m5() {
  static const uint8_t error[] = {0x48, 0x89, 0x54, 0x24, 0x10, 0x4c, 0x89, 0x44, 0x24, 0x18, 0x4c, 0x89, 0x4c, 0x24, 0x20};
  g_origError = reinterpret_cast<GameError_t>(detour(0x14023c700, error, sizeof error, reinterpret_cast<void*>(hook_game_error), &g_origError));
  logf("game errors: %s", g_origError ? "ok" : "FAILED");
  logf("online check: %s", patch_call(0x1401f2010, 0x1401f2a50, reinterpret_cast<void*>(hook_online_check)) ? "ok" : "FAILED");
  for (const uintptr_t site : {0x1400837a8, 0x1400838c1, 0x140083917})
    if (!patch_call(site, 0x14029d170, reinterpret_cast<void*>(hook_ui_refresh))) return false;
  static const uint8_t key[] = {0x48, 0x89, 0x6c, 0x24, 0x10};
  g_origUiKey = reinterpret_cast<UiKey_t>(detour(0x14029baa0, key, sizeof key, reinterpret_cast<void*>(hook_ui_key), &g_origUiKey));
  if (!g_origUiKey || !patch_call(0x140155b9b, 0x1402c0bd0, reinterpret_cast<void*>(hook_pdata_get)) ||
      !patch_call(0x140155d54, 0x1402c1890, reinterpret_cast<void*>(hook_pdata_set)))
    return false;
  static const uint8_t paint[] = {0x48, 0x89, 0x5c, 0x24, 0x20, 0x57};
  g_origMenuPaint = reinterpret_cast<MenuPaint_t>(detour(0x1402abb70, paint, sizeof paint, reinterpret_cast<void*>(hook_menu_paint), &g_origMenuPaint));
  static const uint8_t text[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10}, width[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};
  g_origUiText = reinterpret_cast<UiText_t>(detour(0x14029a2b0, text, sizeof text, reinterpret_cast<void*>(hook_ui_text), &g_origUiText));
  g_origUiWidth = reinterpret_cast<UiWidth_t>(detour(0x14029fb10, width, sizeof width, reinterpret_cast<void*>(hook_ui_width), &g_origUiWidth));
  g_origUiWidthStyle = reinterpret_cast<UiWidthStyle_t>(detour(0x14029fb80, width, sizeof width, reinterpret_cast<void*>(hook_ui_width_style), &g_origUiWidthStyle));
  logf("shop labels: %s", g_origUiText && g_origUiWidth && g_origUiWidthStyle ? "ok" : "FAILED");
  if (!g_origMenuPaint) return false;
  static const uint8_t rect[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x63, 0x44, 0x24, 0x30};
  if (!patch_call(0x1402b07ae, 0x1402adb00, reinterpret_cast<void*>(hook_key_name))) return false;
  logf("button names in menus: %s", patch_call(0x1402a9ff7, 0x1402adb00, reinterpret_cast<void*>(hook_key_name)) ? "ok" : "FAILED");
  g_origApplyRect = reinterpret_cast<ApplyRect_t>(detour(0x14008d020, rect, sizeof rect, reinterpret_cast<void*>(hook_apply_rect), &g_origApplyRect));
  if (!g_origApplyRect) return false;
  static const uint8_t cbuf[] = {0x48, 0x89, 0x5c, 0x24, 0x08};
  g_origCbuf = reinterpret_cast<Cbuf_AddText_t>(detour(kCbufAddText, cbuf, sizeof cbuf, reinterpret_cast<void*>(hook_cbuf), &g_origCbuf));
  if (!patch_call(0x14008393c, 0x1401d2930, reinterpret_cast<void*>(hook_ui_draw))) return false;
  return g_origCbuf != nullptr;
}

#ifdef MW3SS_TEST
// "!pdata NAME": log player data fields (sp/playerdata.def) whose name contains NAME, for both players.
struct PdProp { const char* name; int type, index; uint32_t offset; };
struct PdStruct { int count; PdProp* props; int size; uint32_t bitOffset; };
void pdata_walk(uintptr_t def, int type, int index, uint32_t offset, const char* path, const char* want, int depth) {
  if (depth > 5) return;
  const uint8_t* d1 = reinterpret_cast<const uint8_t*>(va(0x14252d06c));
  const uint8_t* d2 = d1 + 16000;
  if (type == 5) {  // struct
    const PdStruct& s = (*reinterpret_cast<PdStruct**>(def + 0x20))[index];
    for (int i = 0; i < s.count && i < 500; i++) {
      char p[200];
      snprintf(p, sizeof p, "%s.%s", path, s.props[i].name);
      const bool bit = s.props[i].type == 2;
      pdata_walk(def, s.props[i].type, s.props[i].index, bit ? offset * 8 + s.props[i].offset : offset + s.props[i].offset, p, want, depth + 1);
    }
  } else if (!want || strstr(path, want)) {
    if (type == 0 && offset < 0x1ff8)
      logf("pdata %s: int at %u: %d / %d", path, offset, *reinterpret_cast<const int*>(d1 + offset), *reinterpret_cast<const int*>(d2 + offset));
    else logf("pdata %s: type %d index %d at %u", path, type, index, offset);
  }
}
void pdata_dump(const char* want) {
  const uintptr_t def = reinterpret_cast<uintptr_t (*)(const char*, unsigned)>(va(0x1402c0770))("sp/playerdata.def", 0x1ffc);
  if (!def) return;
  const int* root = reinterpret_cast<const int*>(def + 0x48);
  logf("pdata root type %d index %d", root[0], root[1]);
  pdata_walk(def, root[0], root[1], 0, "", want, 0);
}

// Mailbox lines starting with '!' are mod commands: "!start <map> [survival]", "!stop", "!split 0|1".
// "!walk MENU MENU ...": opens each menu, goes through it with player 1's (simulated) controller alone, and tells which rows it never came to and
// whether B leaves it.
struct { char list[2000]; char menu[64]; int step = 0, moves = 0, dir = 0; DWORD at = 0; std::vector<int> seen; } g_walk;
void walk_frame() {
  auto& w = g_walk;
  const DWORD t = GetTickCount();
  if (w.at && int(t - w.at) < 0) return;
  const uintptr_t m = reinterpret_cast<uintptr_t(*)(uintptr_t)>(va(0x1402aaa80))(va(0x142605050));
  const char* name = m ? *reinterpret_cast<const char* const*>(m + 8) : "";
  if (!name) name = "";
  if (w.step == 0) {
    if (!w.list[0]) return;
    if (name[0] && strcmp(name, "main_selection") && strcmp(name, "main_specops") && w.moves++ < 12) {  // what the last one left open
      char line[100];
      snprintf(line, sizeof line, "closemenu %s\n", name);
      reinterpret_cast<Cbuf_AddText_t>(va(kCbufAddText))(0, line);
      w.at = t + 150;
      return;
    }
    char* sp = strchr(w.list, ' ');
    if (sp) *sp = 0;
    snprintf(w.menu, sizeof w.menu, "%s", w.list);
    if (sp) memmove(w.list, sp + 1, strlen(sp + 1) + 1); else w.list[0] = 0;
    if (!w.menu[0]) return;
    char line[100];
    snprintf(line, sizeof line, "openmenu %s\n", w.menu);
    reinterpret_cast<Cbuf_AddText_t>(va(kCbufAddText))(0, line);
    w.step = 1, w.moves = w.dir = 0, w.seen.clear(), w.at = t + 1300;
    return;
  }
  const int cur = m ? *reinterpret_cast<int*>(*reinterpret_cast<uintptr_t*>(m) + 0xa8) : -1;
  if (w.step == 1) {
    if (strcmp(name, w.menu)) { logf("WALK %s: did not open (\"%s\" is there)", w.menu, name); w.step = 0; return; }
    if (std::find(w.seen.begin(), w.seen.end(), cur) == w.seen.end()) w.seen.push_back(cur), w.moves = 0;
    else w.moves++;
    if (w.moves > 2) w.moves = 0, w.dir++;  // round: down, then up
    if (w.dir < 2 && w.seen.size() < 90) {
      static const WORD kDir[] = {X_DOWN, X_UP};
      g_p1Fake = XPad{}, g_p1Fake.buttons = kDir[w.dir], g_p1FakeUntil = GetTickCount() + 60;
      w.at = t + 130;
      return;
    }
    const int n = *reinterpret_cast<int*>(m + 0xb8);
    uintptr_t* items = *reinterpret_cast<uintptr_t**>(m + 0xc0);
    auto rect = [&](int i) { return reinterpret_cast<float*>(items[i] + 8); };
    std::string got, lost, keys;
    auto list = [&](uintptr_t k) {
      for (int left = 40; k && left; k = *reinterpret_cast<uintptr_t*>(k + 16), left--) keys += " " + std::to_string(*reinterpret_cast<int*>(k)) + (*reinterpret_cast<int*>(k) > 32 && *reinterpret_cast<int*>(k) < 127 ? std::string("=") + char(*reinterpret_cast<int*>(k)) : "");
    };
    list(*reinterpret_cast<uintptr_t*>(*reinterpret_cast<uintptr_t*>(m) + 0x40));
    for (int i = 0; i < n; i++)
      if (items[i] && *reinterpret_cast<uintptr_t*>(items[i] + 0x160) && reinterpret_cast<uintptr_t (*)(int, uintptr_t)>(va(0x1402b21b0))(0, items[i])) keys += " [" + std::to_string(i) + "]", list(*reinterpret_cast<uintptr_t*>(items[i] + 0x160));
    if (!keys.empty()) logf("WALK %s KEYS:%.500s", w.menu, keys.c_str());
    for (int i : w.seen)
      if (i >= 0 && i < n) got += std::string(" ") + std::to_string(i) + ":" + (*reinterpret_cast<const char**>(items[i]) ? *reinterpret_cast<const char**>(items[i]) : "-");
    for (int i = 0; i < n; i++) {
      if (!items[i] || !reinterpret_cast<uintptr_t (*)(int, uintptr_t)>(va(0x1402b1de0))(0, items[i])) continue;
      bool ok = false;
      for (int k : w.seen) ok = ok || (k >= 0 && k < n && (k == i || (fabsf(rect(k)[0] - rect(i)[0]) < 2 && fabsf(rect(k)[1] - rect(i)[1]) < 2)));
      char one[160];
      snprintf(one, sizeof one, " %d:%s(type %d at %.0f %.0f, %.0f x %.0f)", i, *reinterpret_cast<const char**>(items[i]) ? *reinterpret_cast<const char**>(items[i]) : "-", *reinterpret_cast<int*>(items[i] + 0xc4), rect(i)[0], rect(i)[1], rect(i)[2], rect(i)[3]);
      if (!ok) lost += one;
    }
    logf("WALK %s: %d rows:%.700s", w.menu, int(w.seen.size()), got.c_str());
    if (!lost.empty()) logf("WALK %s NOT REACHED:%.900s", w.menu, lost.c_str());
    g_p1Fake = XPad{}, g_p1Fake.buttons = X_B, g_p1FakeUntil = GetTickCount() + 60;
    w.step = 2, w.at = t + 500;
    return;
  }
  if (!strcmp(name, w.menu)) {
    logf("WALK %s: B does not leave it", w.menu);
    char line[100];
    snprintf(line, sizeof line, "closemenu %s\n", w.menu);
    reinterpret_cast<Cbuf_AddText_t>(va(kCbufAddText))(0, line);
  }
  w.step = 0, w.at = t + 200;
}
#ifdef MW3SS_TEST
// "!bot 1": the test program plays player 1: stays near player 2, shoots at enemies in sight, revives player 2, cannot be hurt.
bool g_bot = false;
void bot_frame() {
  const uintptr_t both = at<uintptr_t>(0x141140c30);
  if (!g_bot || !g_local || !both || at<int>(0x1406e2558) != 6 || game_menu_up() || g_pauseOurs || g_menu.open) return;
  const uintptr_t two = both + 0xb0d8;
  const DWORD now = GetTickCount();
  static DWORD fought = 0, reload = 0, stuckAt = 0, lost = 0;
  static float was[2] = {};
  const float dx = at<float>(two + 0x1c) - at<float>(both + 0x1c), dy = at<float>(two + 0x20) - at<float>(both + 0x20), gap = sqrtf(dx * dx + dy * dy);
  const bool down = at<int>(two + 4) == 5;
  float &pitch = at<float>(0x1406e2738), &yaw = at<float>(0x1406e273c);
  const float yawNow = yaw + at<float>(0x1406e4768 + 0x64), pitchNow = pitch + at<float>(0x1406e4768 + 0x60);
  g_p1Fake = XPad{};
  g_p1FakeUntil = now + 200;
  auto turn = [&](float toPitch, float toYaw, float part) { pitch += norm180(toPitch - pitchNow) * part, yaw += norm180(toYaw - yawNow) * part; };
  if (!down || gap > 400) {
    static AimTarget list[64];
    AimView v{reinterpret_cast<const float*>(va(0x140534e60)), {}, {}, 1e6f, 1e6f, 1};
    const AimTarget* best = nullptr;
    for (int t = 0; t < 2 && !best; t++) {
      aim_axis(0, yawNow + float(t) * 180, v.axis);
      const int n = aim_targets(0, v, list);
      for (int i = 0; i < n; i++)
        if (aim_soldier(list[i].ent) && list[i].distSq < 1500.f * 1500 && (!best || list[i].distSq < best->distSq)) best = &list[i];
    }
    if (best && !(down && gap > 90)) {
      float to[2] = {};
      aim_angles(v.eye, best->at, to);
      turn(to[0], to[1], .2f);
      if (fabsf(norm180(to[1] - yawNow)) < 4) g_p1Fake.rt = now / 120 & 1 && now % 1600 < 900 ? 255 : 0, fought = now;  // short bursts: player 2 should have some left
      reload = 0;
      return;
    }
  }
  if (fought && now - fought > 1500 && !reload && !down) reload = now;
  if (reload && now - reload < 100) g_p1Fake.buttons |= X_X;  // tap: reload
  const float want = atan2f(dy, dx) * 57.29578f;
  if (gap > (down ? 45.f : 220.f)) {
    turn(0, want, .15f);
    if (fabsf(norm180(want - yawNow)) < 40) g_p1Fake.ly = 32767;
    if (now - stuckAt > 700) {  // held up by something: jump and go round it
      const float mx = at<float>(both + 0x1c) - was[0], my = at<float>(both + 0x20) - was[1];
      lost = mx * mx + my * my < 30.f * 30 ? now : 0;
      was[0] = at<float>(both + 0x1c), was[1] = at<float>(both + 0x20), stuckAt = now;
    }
    if (lost) g_p1Fake.lx = now / 2100 & 1 ? 32767 : -32767, g_p1Fake.buttons |= now - lost < 100 ? X_A : 0;
  } else if (down) {
    turn(50, want, .2f);
    g_p1Fake.buttons |= X_X;  // hold: revive
  }
}
#endif
void mod_command(char* line) {
  char* arg = strchr(line, ' ');
  if (arg) *arg++ = 0;
  if (!strcmp(line, "!start") && arg) {
    char* opt = strchr(arg, ' ');
    if (opt) *opt++ = 0;
    g_roleP2 = opt && strstr(opt, "role2");
    local_start(arg, opt && !strncmp(opt, "survival", 8));
  } else if (!strcmp(line, "!stop")) {
    local_stop();
  } else if (!strcmp(line, "!kind") && arg) {
    sscanf(arg, "%d %d", &g_kind[0], &g_kind[1]);
  } else if (!strcmp(line, "!glyphs")) {  // which button pictures read, and how big they come out (file or carried inside the mod)
    for (const char* p = "ABCDabcdefghijklmnouvwxyzsq"; *p; p++)
      for (int ps = 0; ps < 2; ps++)
        if (const Glyph* g = glyph_for(*p, ps)) logf("glyph %c %s %d x %d", *p, ps ? "ps3" : "xbox", g->w, g->h);
  } else if (!strcmp(line, "!ptest")) {
    g_promptTest = arg && atoi(arg) != 0;
  } else if (!strcmp(line, "!fakepad")) {  // !fakepad <buttons hex> <lx> <ly> <rx> <ry> <lt> <rt>, or "!fakepad off"
    XPad& f = g_p2.fakePad;
    int lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0, ms = 0;
    unsigned bt = 0;
    g_p2.fake = arg && strcmp(arg, "off") && sscanf(arg, "%x %d %d %d %d %d %d %d", &bt, &lx, &ly, &rx, &ry, &lt, &rt, &ms) >= 1;
    f.buttons = WORD(bt); f.lx = SHORT(lx); f.ly = SHORT(ly); f.rx = SHORT(rx); f.ry = SHORT(ry); f.lt = BYTE(lt); f.rt = BYTE(rt);
    g_p2.fakeUntil = ms > 0 ? GetTickCount() + DWORD(ms) : 0;
    logf("fake pad %s: %04x %d %d %d %d %d %d", g_p2.fake ? "on" : "off", bt, lx, ly, rx, ry, lt, rt);
  } else if (!strcmp(line, "!p1menu")) {  // what Esc / Start does for player 1
    reinterpret_cast<IntFn_t>(va(0x1400823b0))(0);
  } else if (!strcmp(line, "!trace")) {
    g_traceMax = 0;
    free(g_trace);
    const int n = arg ? atoi(arg) : 600;
    g_trace = static_cast<TraceRow*>(calloc(size_t(n), sizeof(TraceRow)));
    g_traceN = 0;
    if (g_trace) g_traceMax = n;
  } else if (!strcmp(line, "!cbuflog")) {
    g_logCbuf = arg && *arg == '1';
  } else if (!strcmp(line, "!gun")) {
    g_showGun = !arg || *arg != '0';
  } else if (!strcmp(line, "!cmdlog")) {
    g_logCmds = arg && *arg == '1';
  } else if (!strcmp(line, "!faketap")) {
    g_p2.fakeTap = arg ? atoi(arg) : 0;
  } else if (!strcmp(line, "!scripthud")) {
    g_scriptHud = !arg || *arg != '0';
  } else if (!strcmp(line, "!pdata")) {
    pdata_dump(arg);
  } else if (!strcmp(line, "!lobbypad") && arg) {  // test: buttons of player 2 at the menus
    lobby_pad_menu(WORD(strtol(arg, nullptr, 16)));
  } else if (!strcmp(line, "!shop")) {  // test: open a menu for player 2
    snprintf(g_shopWant, sizeof g_shopWant, "%s", arg ? arg : "survival_armory_weapon");
  } else if (!strcmp(line, "!flash")) {
    if (arg) sscanf(arg, "%d %d", &g_flashKind, &g_flashMask);
  } else if (!strcmp(line, "!csv") && arg) {  // log a table of the game
    for (int r = 0; r < 120; r++) {
      char row[400] = "";
      for (int col = 0; col < 9; col++) {
        const size_t l = strlen(row);
        snprintf(row + l, sizeof row - l, "%.36s;", table_cell(arg, r, col));
      }
      if (row[0] != ';') logf("csv %d: %s", r, row);
    }
  } else if (!strcmp(line, "!lock")) {
    g_lockGroups = arg && *arg == '1';
  } else if (!strcmp(line, "!level50")) {
    g_level50 = !arg || *arg != '0';
#ifdef MW3SS_TEST
  } else if (!strcmp(line, "!sndtest")) {
    g_sndTest = arg ? atoi(arg) : 0;
  } else if (!strcmp(line, "!dronelook") && arg) {
    g_remoteBlur = float(atof(arg));
  } else if (!strcmp(line, "!smear")) {
    if (arg) g_smear = atoi(arg);
  } else if (!strcmp(line, "!hurt") && arg) {
    g_hurt = atoi(arg) == 2 ? 2 : 1;
  } else if (!strcmp(line, "!stats")) {
    for (int p = 0; p < 2; p++) logf("STATS %d: kills %d heads %d hits %d shots %d revives %d downs %d", p + 1, g_stats[p].kills, g_stats[p].heads, g_stats[p].hits, g_stats[p].shots, g_stats[p].revives, g_stats[p].downs);
  } else if (!strcmp(line, "!rumble") && arg) {
    g_rumbleLog = atoi(arg) != 0;
  } else if (!strcmp(line, "!sheet") && arg) {
    extern bool g_sheet;
    g_sheet = atoi(arg) != 0;
  } else if (!strcmp(line, "!render") && arg) {  // as if the game ran at a lower render size
    sscanf(arg, "%u %u", &at<unsigned>(0x141888670), &at<unsigned>(0x141888674));
  } else if (!strcmp(line, "!viewfix") && arg) {
    g_viewFix = atoi(arg);
  } else if (!strcmp(line, "!place") && arg) {  // 0 to 3: where player 1's half is
    g_place = atoi(arg) % 6;
  } else if (!strcmp(line, "!say") && arg) {  // as if somebody in the mission said it
    reinterpret_cast<void(__fastcall*)(int, int, const char*, int, int, int)>(va(0x140079840))(0, 4, arg, 8000, at<int>(at<uintptr_t>(g_subtitleSetting) + 0x10), 0x20);
  } else if (!strcmp(line, "!thermal")) {  // the thermal picture for player 2 without a missile
    g_testThermal = arg && *arg == '1';
  } else if (!strcmp(line, "!shieldhit")) {  // a mark on player 2's shield
    static uint32_t n = 7;
    n = n * 1103515245u + 12345u;
    g_shieldHits[g_shieldHitN++ % 12] = {float(int(n >> 16) % 9 - 4), float(int(n >> 8) % 9 - 4), at<int>(0x14052a074), n};
  } else if (!strcmp(line, "!give") && arg && at<uintptr_t>(0x141140c30)) {  // "!give HEX [akimbo] [player]": only this gun
    unsigned w = 0;
    int akimbo = 0, player = 1;
    if (sscanf(arg, "%x %d %d", &w, &akimbo, &player) >= 1 && weapon_def(int(w))) {
      const uintptr_t ps = at<uintptr_t>(0x141140c30) + uintptr_t(player & 1) * 0xb0d8;
      if (at<int>(weapon_def(int(w)) + 0x60) == 0)
        for (int k = 0; k < 15; k++) {
          const int have = at<int>(ps + 0x234 + k * 4);
          if ((have & 0xff) && at<int>(weapon_def(have) + 0x60) == 0 && have != at<int>(ps + 0x330)) at<int>(ps + 0x234 + k * 4) = 0;
        }
      reinterpret_cast<int(__fastcall*)(uintptr_t, uint32_t, int)>(va(0x14016e050))(ps, w, akimbo);
      reinterpret_cast<void(__fastcall*)(uintptr_t, uint32_t, uint8_t, int)>(va(0x140029c10))(ps, w, 0, 200);
      reinterpret_cast<void(__fastcall*)(uintptr_t, uint32_t, uint8_t, int)>(va(0x140029c10))(ps, w, 1, 20);
      if (player == 1) {
        g_p2.sel = int(w);
        g_p2.alt = false;
        g_p2.lastSwitch = GetTickCount();
      }
      logf("gave player %d weapon %x", player + 1, w);
    }
  } else if (!strcmp(line, "!god")) {
    g_testGod = arg && *arg == '1';
    if (!g_testGod)
      for (int i = 0; i < 2; i++) at<uint8_t>(0x140f57cf0 + uintptr_t(i) * 0x2a0 + 0x141) = 1;
  } else if (!strcmp(line, "!p2fx") && arg) {  // a command as the mission would send it to player 2
    p2_fx_command(arg, false);
  } else if (!strcmp(line, "!hudlist")) {  // both players' script HUD items, as numbers
    for (int p = 0; p < 2 && at<uintptr_t>(0x141140c30); p++)
      for (int i = 0; i < 256; i++) {
        const int* e = reinterpret_cast<const int*>(at<uintptr_t>(0x141140c30) + uintptr_t(p) * 0xb0d8 + 0x548 + uintptr_t(i) * 0xa8);
        if (!e[0]) break;
        char s[600] = "";
        for (int k = 0, n = 0; k < 42; k++) n += snprintf(s + n, sizeof s - n, "%d:%x ", k, e[k]);
        logf("hud p%d #%d %s", p + 1, i, s);
        if (e[0] == 4) {
          const char* n = at<uint16_t>(0x1406dff62 + uintptr_t(0x11df + e[0x13]) * 2) ? reinterpret_cast<const char*(*)(int)>(va(0x140078c20))(0x11df + e[0x13]) : nullptr;
          const uintptr_t m = n && *n ? reinterpret_cast<uintptr_t(__fastcall*)(const char*, int)>(va(0x1401c4ba0))(n, 7) : 0;
          char b[400] = "";
          for (int k = 0, q = 0; m && k < 0x80; k += 8) q += snprintf(b + q, sizeof b - q, "%llx ", (unsigned long long)*reinterpret_cast<uint64_t*>(m + k));
          logf("hud picture %s: %s", n ? n : "?", b);
        }
      }
  } else if (!strcmp(line, "!pic") && arg) {  // is this picture there? "!pic own": those of the weapons on the D-pad
    auto tell = [](const char* n, uintptr_t m) {
      char b[900] = "";
      int q = 0;
      for (int k = 0; m && k < 0x98; k += 8) q += snprintf(b + q, sizeof b - q, "%llx ", (unsigned long long)*reinterpret_cast<uint64_t*>(m + k));
      logf("picture %s: \"%s\" %s", n, m ? *reinterpret_cast<const char**>(m) : "-", b);
      const uintptr_t im = m ? *reinterpret_cast<uintptr_t*>(m + 0x80) : 0;
      const uintptr_t tex = im ? *reinterpret_cast<uintptr_t*>(im + 8) : 0;
      q = 0;
      for (int k = 0; im && k < 0x18; k += 8) q += snprintf(b + q, sizeof b - q, "%llx ", (unsigned long long)*reinterpret_cast<uint64_t*>(im + k));
      if (tex > 0x10000 && !IsBadReadPtr(reinterpret_cast<void*>(tex), 0x60))
        for (int k = 0; k < 0x60; k += 8) q += snprintf(b + q, sizeof b - q, "| %llx ", (unsigned long long)*reinterpret_cast<uint64_t*>(tex + k));
      if (im) logf("  image %s", b);
    };
    if (!strcmp(arg, "own")) {
      const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
      for (int i = 0; i < 4; i++)
        if (const uint32_t w = at<uint32_t>(ps + 0x4ec + i * 4); at<int>(ps + 0x4dc + i * 4) == 1 && (w & 0xff))
          tell(at<const char*>(at<uintptr_t>(0x1404e86e0 + (w & 0xff) * 8)), reinterpret_cast<uintptr_t>(reinterpret_cast<void*(__fastcall*)(uint32_t, uint8_t)>(va(0x1400230b0))(w, 0)));
    } else {
      tell(arg, reinterpret_cast<uintptr_t(__fastcall*)(const char*, int)>(va(0x1401c4ba0))(arg, 7));
    }
  } else if (!strcmp(line, "!aimgun")) {  // the aim numbers of both players' guns
    for (int pl = 0; pl < 2 && at<uintptr_t>(0x141140c30); pl++) {
      const uint32_t w = at<uint32_t>(at<uintptr_t>(0x141140c30) + uintptr_t(pl) * 0xb0d8 + 0x330) & 0xff;
      const uintptr_t def = at<uintptr_t>(0x1404e8e60 + uintptr_t(w) * 8);
      char b[600] = "";
      for (int k = 0x510, q = 0; def && k < 0x558; k += 4) q += snprintf(b + q, sizeof b - q, "%x:%g ", k, at<float>(def + k));
      logf("gun %d %s: %s", pl + 1, w ? at<const char*>(at<uintptr_t>(0x1404e86e0 + uintptr_t(w) * 8)) : "-", b);
    }
  } else if (!strcmp(line, "!aimlog")) {  // "!aimlog MS": what the aim assist of both players does
    g_aimLogTo = GetTickCount() + (arg ? atoi(arg) : 1000);
  } else if (!strcmp(line, "!face") && arg) {  // "!face PLAYER DEG": look at the nearest enemy in sight, DEG beside it
    int pl = 0;
    float beside = 0;
    sscanf(arg, "%d %f", &pl, &beside);
    pl = pl == 2;
    static AimTarget list[64];
    AimView v{pl ? g_ear2.pos : reinterpret_cast<const float*>(va(0x140534e60)), {}, {}, 1e6f, 1e6f, 1};
    const float yaw = pl ? g_rawAng[1] : at<float>(0x1406e273c) + at<float>(0x1406e4768 + 0x64), pitch = pl ? g_rawAng[0] : at<float>(0x1406e2738) + at<float>(0x1406e4768 + 0x60);
    const AimTarget* best = nullptr;
    int n = 0;
    for (int turn = 0; turn < 2 && !best; turn++) {
      aim_axis(0, yaw + float(turn) * 180, v.axis);
      n = aim_targets(pl, v, list);
      for (int i = 0; i < n; i++)
        if (aim_soldier(list[i].ent) && (!best || list[i].distSq < best->distSq)) best = &list[i];
    }
    float to[2] = {};
    if (best) {
      aim_angles(v.eye, best->at, to);
      (pl ? g_p2.pitch : at<float>(0x1406e2738)) += norm180(to[0] - pitch), (pl ? g_p2.yaw : at<float>(0x1406e273c)) += norm180(to[1] + beside - yaw);
    }
    logf("face %d: listed %d, in sight %d, ent %d at %.0f", pl + 1, at<int>(0x1404db890 + uintptr_t(pl) * 0x210c), n, best ? best->ent : -1, best ? sqrtf(best->distSq) : 0.f);
  } else if (!strcmp(line, "!walklog")) {
    g_walkLog = 80;
  } else if (!strcmp(line, "!walk") && arg) {
    snprintf(g_walk.list + strlen(g_walk.list), sizeof g_walk.list - strlen(g_walk.list), "%s%s", g_walk.list[0] ? " " : "", arg);
  } else if (!strcmp(line, "!p1pad") && arg) {  // "!p1pad BUTTONS MS": player 1's controller holds these
    unsigned b = 0;
    int ms = 100;
    b = unsigned(strtoul(arg, nullptr, 16));
    if (const char* more = strchr(arg, ' ')) ms = atoi(more);
    g_p1Fake = XPad{};
    g_p1Fake.buttons = WORD(b);
    int sx = 0, sy = 0, lx = 0, ly = 0;  // "!p1pad BUTTONS MS RX RY LT LX LY"
    int lt = 0;
    int rt = 0;
    if (sscanf(arg, "%*x %*d %d %d %d %d %d %d", &sx, &sy, &lt, &lx, &ly, &rt) >= 2) g_p1Fake.rt = BYTE(rt), g_p1Fake.rx = SHORT(sx), g_p1Fake.ry = SHORT(sy), g_p1Fake.lt = BYTE(lt), g_p1Fake.lx = SHORT(lx), g_p1Fake.ly = SHORT(ly);
    g_p1FakeUntil = GetTickCount() + DWORD(ms);
  } else if (!strcmp(line, "!p1key") && arg) {
    g_p1Key = atoi(arg);
  } else if (!strcmp(line, "!p1sel") && arg) {  // player 1 takes out a weapon they have
    reinterpret_cast<void(__fastcall*)(int, uint32_t, int)>(va(0x140072c60))(0, uint32_t(strtoul(arg, nullptr, 16)), 0);
  } else if (!strcmp(line, "!camlog") && arg) {
    g_camLogOf = atoi(arg);
    g_camLog = 60;
  } else if (!strcmp(line, "!handlog")) {
    g_handLog = !arg || *arg == '1';
  } else if (!strcmp(line, "!hit") && at<uintptr_t>(0x141140c30)) {  // a hit on player 2, as the server reports it
    const uintptr_t ps = at<uintptr_t>(0x141140c30) + 0xb0d8;
    at<int>(ps + 0x150) = 60;
    at<int>(ps + 0x154) = 10;
    at<int>(ps + 0x158) = 40;
    at<int>(ps + 0x14c)++;
  } else if (!strcmp(line, "!join")) {  // as after "SPLIT SCREEN" in the menu
    g_p2Joined = true;
  } else if (!strcmp(line, "!cs") && arg) {  // where a text stands in the list of config strings
    for (int i = 0; i < 0x1a00; i++)
      if (at<uint16_t>(0x1406dff62 + uintptr_t(i) * 2)) {
        const char* s = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(i);
        if (s && strstr(s, arg)) logf("cs %x: %s", i, s);
      }
  } else if (!strcmp(line, "!gone") && arg) {  // takes the map setting away for a moment, as a restart does
    g_goneUntil = GetTickCount() + DWORD(atoi(arg));
  } else if (!strcmp(line, "!guns")) {  // what both players carry, and whether its sight is thermal
    for (int p = 0; p < 2 && at<uintptr_t>(0x141140c30); p++)
      for (int i = 0; i < 15; i++) {
        const uint32_t w = at<uint32_t>(at<uintptr_t>(0x141140c30) + uintptr_t(p) * 0xb0d8 + 0x234 + uintptr_t(i) * 4);
        if (!(w & 0xff)) continue;
        const uintptr_t info = at<uintptr_t>(0x1404e86e0 + (w & 0xff) * 8);
        logf("gun p%d: %x %s thermal %d", p + 1, w, info ? at<const char*>(info) : "?", reinterpret_cast<uint8_t(__fastcall*)(uint32_t, uint8_t)>(va(0x140027100))(w, 0));
      }
  } else if (!strcmp(line, "!dpad") && arg) {
    g_fullDpad = atoi(arg) != 0;
  } else if (!strcmp(line, "!slots")) {  // what is on the D-pad: type 3 is night vision
    const uintptr_t two = at<uintptr_t>(0x141140c30) ? at<uintptr_t>(0x141140c30) + 0xb0d8 : 0;
    for (int i = 0; i < 4; i++) logf("slot %d: p1 type %d, p2 type %d", i, at<int>(0x14052a084 + 0x4dc + i * 4), two ? at<int>(two + 0x4dc + i * 4) : -1);
  } else if (!strcmp(line, "!goggles") && arg && at<uintptr_t>(0x141140c30)) {  // both players: night vision on or off
    for (int p = 0; p < 2; p++) {
      int& flags = at<int>(at<uintptr_t>(0x141140c30) + uintptr_t(p) * 0xb0d8 + 0x334);
      flags = *arg == '1' ? flags | 0x40 : flags & ~0x40;
    }
  } else if (!strcmp(line, "!bot") && arg) {  // the only controller is player 2's then
    g_bot = g_p1Keyboard = *arg == '1';
    g_p1Slot = -1, g_p2.index = -1, g_p2.lastScan = 0;
  } else if (!strcmp(line, "!p1hid") && arg) {
    g_p1Hid = *arg == '1';
  } else if (!strcmp(line, "!grain") && arg) {
    sscanf(arg, "%f %f", &g_grain[0], &g_grain[1]);
  } else if (!strcmp(line, "!nvglow") && arg) {
    sscanf(arg, "%f %f", &g_nightGlow[0], &g_nightGlow[1]);
  } else if (!strcmp(line, "!glow") && arg) {  // width of player 2's glow, 1 = as player 1's
    g_glowPart = float(atof(arg));
  } else if (!strcmp(line, "!p1turn") && arg) {
    g_p1TurnFrom = 1, g_p1TurnUntil = GetTickCount() + atoi(arg);
  } else if (!strcmp(line, "!turnlog")) {
    g_turnLog = 60;
  } else if (!strcmp(line, "!stun") && arg && at<uintptr_t>(0x141140c30)) {  // "!stun PLAYER KIND MS": kind 1 flashbang, 0 stun grenade
    int p = 2, kind = 1, ms = 5000;
    sscanf(arg, "%d %d %d", &p, &kind, &ms);
    for (int i = 0; i < 16; i++) {
      const int* d = reinterpret_cast<const int*>(reinterpret_cast<uintptr_t(__fastcall*)(int)>(va(0x14000d380))(i));
      if (!d) continue;
      logf("stun %d: %d %d %d %d kind %d", i, d[0], d[1], d[2], d[3], d[4]);
      if (d[4] != kind || (kind == 0 && d[1] < 1) || ms <= 0) continue;
      const uintptr_t ps = at<uintptr_t>(0x141140c30) + (p == 2 ? 0xb0d8 : 0);
      at<int>(ps + 0x518) = i;
      at<int>(ps + 0x51c) = at<int>(0x14052a074);
      at<int>(ps + 0x520) = ms;
      ms = 0;
    }
  } else if (!strcmp(line, "!aimdot")) {
    g_aimDot = arg && *arg == '1';
  } else if (!strcmp(line, "!shop1") && arg) {  // open a menu for player 1
    reinterpret_cast<int(__fastcall*)(int, const char*, char)>(va(0x14029ce80))(0, arg, 1);
  } else if (!strcmp(line, "!prompts1")) {  // what the game makes of player 1's prompts, in all its ways
    auto tell = [](const char* what, const char* from, const char* s) {
      std::string t;
      for (const char* c = s ? s : "-"; *c; c++) t += *c == '\x01' ? std::string("<PICTURE ") + (c[1] ? *++c : '?') + ">" : std::string(1, *c);
      logf("prompt %s: %s -> %s", what, from, t.c_str());
    };
    logf("prompts: player 1 on a pad %d", p1_on_pad());
    const int hint = at<int>(0x140539e5c);
    for (int i = 0; i < 32; i++) {
      const char* raw = reinterpret_cast<const char* (*)(int)>(va(0x140078c20))(i + 0x92);
      if (!raw || !*raw) continue;
      at<int>(0x140539e5c) = i;
      tell("hint", raw, hook_hint_text(0));
    }
    at<int>(0x140539e5c) = hint;
    for (const char* b : {"+activate", "+usereload", "+reload", "+gostand", "+stance", "togglecrouch", "toggleprone", "goprone", "gocrouch", "lowerstance", "raisestance", "+movedown", "+moveup", "+prone", "weapnext", "weapprev", "+frag", "+smoke",
                          "+attack", "+speed_throw", "+toggleads_throw", "+throw", "+ads", "+melee", "+melee_zoom", "+melee_breath", "+breath_sprint", "+sprint", "+holdbreath", "+changezoom", "+actionslot 1", "+actionslot 2", "+actionslot 3",
                          "+actionslot 4", "+scores", "togglemenu", "pause", "skip", "+forward", "+back", "+moveleft", "+moveright"}) {
      char from[80], out[400] = "";
      snprintf(from, sizeof from, "[{%s}]", b);
      reinterpret_cast<void (*)(int, const char*, char*, int)>(va(0x1402b06f0))(0, from, out, sizeof out);
      tell("text", b, out);
    }
  } else if (!strcmp(line, "!key1") && arg) {
    reinterpret_cast<void(__fastcall*)(int, int, int)>(va(0x14029baa0))(0, atoi(arg), 1);
    reinterpret_cast<void(__fastcall*)(int, int, int)>(va(0x14029baa0))(0, atoi(arg), 0);
  } else if (!strcmp(line, "!key2") && arg) {
    shop_key(atoi(arg));
  } else if (!strcmp(line, "!rows")) {  // each player's open menu and chosen row
    for (int p = 1; p <= 2; p++) {
      const bool two = p == 2;
      if (two && !g_shopOpen) break;
      alignas(ShopData) char room[sizeof(ShopData)];
      ShopData* d = two ? new (room) ShopData : nullptr;
      const int n = at<int>(kUi + 0x14c0);
      const uintptr_t m = n > 0 && n <= 16 ? at<uintptr_t>(kUi + 0x1440 + (n - 1) * 8) : 0;
      const int cur = m ? at<int>(at<uintptr_t>(m) + 0xa8) : -1;
      const uintptr_t it = cur >= 0 ? at<uintptr_t>(at<uintptr_t>(m + 0xc0) + cur * 8) : 0;
      const char* name = it ? at<const char*>(it) : nullptr;
      logf("rows: player %d open %d %s row %d %s", p, n, raw_top_menu(), cur, name ? name : "-");
      if (d) d->~ShopData();
    }
  } else if (!strcmp(line, "!speed")) {
    g_speed.on = arg && *arg == '1';
  } else if (!strcmp(line, "!rushwave")) {
    g_rushWave = arg ? atoi(arg) : 0;
#endif
  } else if (!strcmp(line, "!sway")) {
    g_sway = !arg || *arg != '0';
  } else if (!strcmp(line, "!gunanim")) {
    g_gunAnim = !arg || *arg != '0';
  } else if (!strcmp(line, "!gunpos")) {
    if (arg) sscanf(arg, "%f %f %f %f %f %f", &g_gunF, &g_gunR, &g_gunU, &g_gunAdsF, &g_gunAdsU, &g_gunAdsR);
    logf("gun pos %.1f %.1f %.1f ads %.1f %.1f", g_gunF, g_gunR, g_gunU, g_gunAdsF, g_gunAdsU);
  } else if (!strcmp(line, "!viewlog")) {
    g_viewLog = 3;
  } else if (!strcmp(line, "!camtest")) {
    g_camTest = arg && *arg == '1';
  } else if (!strcmp(line, "!svcmdlog")) {
    g_logSvCmd = arg && *arg == '1';
    g_logNotes = g_logSvCmd;
    g_logFlash = g_logSvCmd;
  } else if (!strcmp(line, "!pad")) {
    g_p2.forcedIndex = arg ? atoi(arg) : -1;
    g_p2.index = g_p2.forcedIndex >= 0 ? g_p2.forcedIndex : -1;
    logf("player 2 pad set to %d", g_p2.forcedIndex);
  } else if (!strcmp(line, "!split")) {
    set_split(arg ? atoi(arg) : 0);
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
#endif



// ---- hooks ----
void hook_draw_screen_field() {
#ifdef MW3SS_TEST
  tell_speed();
#endif
  g_mainThread = GetCurrentThreadId();
  g_frame++;
  pad_poll();
  menu_frame();
  reinterpret_cast<Void_t>(va(kScrDrawScreenField))();
#ifdef MW3SS_TEST
  walk_frame();
  run_mailbox();
#endif
}

// Crash reporter: logs the faulting thread, address and the code addresses found on its stack (game addresses as
// unrelocated VAs, mod addresses as "mw3ss+offset") so crashes can be traced without a debugger.
HMODULE g_self = nullptr;
LONG CALLBACK crash_handler(EXCEPTION_POINTERS* ep) {
  const DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
      code != EXCEPTION_STACK_OVERFLOW)
    return EXCEPTION_CONTINUE_SEARCH;
  static volatile LONG reported = 0;
  if (InterlockedIncrement(&reported) > 2) return EXCEPTION_CONTINUE_SEARCH;
  const uintptr_t self = reinterpret_cast<uintptr_t>(g_self);
  auto name = [&](uintptr_t a, char* out, size_t n) {
    if (a >= g_base && a < g_base + 0x3000000) snprintf(out, n, "%llx", (unsigned long long)(a - g_base + 0x140000000));
    else if (a >= self && a < self + 0x100000) snprintf(out, n, "mw3ss+%llx", (unsigned long long)(a - self));
    else out[0] = 0;
  };
  CONTEXT* c = ep->ContextRecord;
  char rip[40];
  name(c->Rip, rip, sizeof rip);
  logf("CRASH %08lx in thread %lu%s at %s (rip %llx), data address %llx", code, GetCurrentThreadId(),
       GetCurrentThreadId() == g_mainThread ? " (main)" : "", rip[0] ? rip : "?", (unsigned long long)c->Rip,
       (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1]);
  char line[1024] = "stack:";
  size_t len = strlen(line);
  const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(c->Rsp);
  for (int i = 0, found = 0; i < 0x400 && found < 24; i++) {
    MEMORY_BASIC_INFORMATION mbi;
    if (i % 512 == 0 && (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)) break;
    char a[40];
    name(sp[i], a, sizeof a);
    if (!a[0]) continue;
    len += snprintf(line + len, sizeof line - len, " %s", a);
    found++;
  }
  logf("%s", line);
  return EXCEPTION_CONTINUE_SEARCH;
}
// Soldiers shout only while level.player, who is always player 1, is near: an enemy next to player 2 alone was silent. The scripts of this game
// are compiled, so the answer is corrected instead: where the distance() of these very places in the scripts of the shouts measures from
// player 1, it measures from the nearer player. A place is known by the bytes around the call: level.player.origin before, the limit after.
bool shout_distance_here(const uint8_t* p) {  // p: just after the call in the script
  static const uint8_t kPlayer[] = {0x67, 0x62, 0x08, 0x94, 0x6a, 0x85, 0x06};
  static const struct { int before, n; uint8_t after[9]; } kPlaces[] = {
      {0, 7, {0x67, 0x78, 0x0b, 0x4b, 0x57, 0x02, 0x00}},                    // battlechatter: farther than bcs_maxTalkingDistFromPlayer
      {3, 7, {0x04, 0xdc, 0x05, 0x4b, 0x57, 0x02, 0x00}},                    // the same: farther than 1500
      {0, 7, {0x68, 0x72, 0x0b, 0x4b, 0x96, 0x57, 0x55}},                    // shouts in a fight: farther than fbt_desiredDistMax
      {0, 9, {0x04, 0x00, 0x08, 0x4b, 0x57, 0x0b, 0x00, 0x09, 0xcd}},        // names of places: farther than 2048 (two places)
      {3, 7, {0x04, 0x00, 0x04, 0x4a, 0x57, 0x27, 0x00}},                    // battlechatter_ai: nearer than 1024
      {4, 7, {0x04, 0x00, 0x02, 0x4a, 0x57, 0x0c, 0x00}},                    // a grenade nearer than 512
      {3, 7, {0x02, 0xaf, 0x4a, 0x57, 0x02, 0x00, 0x0c}}};                   // pain: a dying soldier's last grenade, not within 175 of a player
  if (p[-3] != 0x86 || p[-2] != 0xd2 || p[-1] != 0) return false;            // distance()
  for (const auto& k : kPlaces)
    if (!memcmp(p, k.after, k.n) && !memcmp(p - 3 - k.before - sizeof kPlayer, kPlayer, sizeof kPlayer)) return true;
  return false;
}
void hook_script_distance(float d) {  // call of 0x14025c0a0 (hand a number back to the script) at the end of distance()
  const uint8_t* const* frame = at<const uint8_t* const*>(0x14246a338);
  if (g_local && g_split && frame && *frame && shout_distance_here(*frame)) {
    const uintptr_t clients = at<uintptr_t>(0x141140c30);
    const float* one = clients ? reinterpret_cast<const float*>(clients + 0x1c) : nullptr;
    const float* two = clients ? reinterpret_cast<const float*>(clients + 0xb0d8 + 0x1c) : nullptr;
    float a[2][3];
    for (int i = 0; i < 2; i++) reinterpret_cast<void (*)(int, float*)>(va(0x14025d600))(i, a[i]);
    auto len = [](const float* x, const float* y) { return sqrtf((x[0] - y[0]) * (x[0] - y[0]) + (x[1] - y[1]) * (x[1] - y[1]) + (x[2] - y[2]) * (x[2] - y[2])); };
    if (one && two)
      for (int i = 0; i < 2; i++)
        if (len(a[i], one) < 40) {  // player 1 (may have moved a little within this frame)
          const float other = len(a[1 - i], two);
#ifdef MW3SS_TEST
          static int told = 0;
          if (told < 60 && other < d) told++, logf("shout distance: %.0f from player 1, %.0f from player 2", d, other);
#endif
          if (other < d) d = other;
          break;
        }
  }
  reinterpret_cast<void (*)(float)>(va(0x14025c0a0))(d);
}

// Scripts wait for a spoken line to end. How long it takes is told to the server ("sl"), in co-op by the one of the two computers the
// line belongs to. Here is only one: a line of the other's was never told, and every line of the radio after it could wait for good.
void hook_sound_length(uint64_t line, uint32_t ms, int always, int whose) {  // calls of 0x14004c6d0
#ifdef MW3SS_TEST
  static int told = 0;
  if (told < 200) told++, logf("sound length: %d, %d ms, always %d, whose %d%s", int(line), int(ms), always, whose, whose && !always ? " (was not told)" : "");
#endif
  reinterpret_cast<void (*)(uint64_t, uint32_t, int, int)>(va(0x14004c6d0))(line, ms, g_local ? 1 : always, whose);
}
bool sound_lengths_hooked() {
  bool ok = true;
  for (const uintptr_t site : {0x14005b01a, 0x14026f8b0, 0x14026f972, 0x140270437, 0x140272b66, 0x140274d47})
    ok = patch_call(site, 0x14004c6d0, reinterpret_cast<void*>(hook_sound_length)) && ok;
  return ok;
}


DWORD WINAPI init(void*) {
  g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  GetModuleFileNameA(nullptr, g_dir, sizeof g_dir);
  if (char* s = strrchr(g_dir, '\\')) s[1] = 0;
  if (GetFileAttributesA(g_dir) == INVALID_FILE_ATTRIBUTES) g_dir[0] = 0;  // letters this Windows cannot write so: the game runs in its folder anyway
  char path[MAX_PATH];
  snprintf(path, sizeof path, "%smw3ss.log", g_dir);
  g_log = fopen(path, "w");
  logf("mw3ss loaded, base %llx", (unsigned long long)g_base);
  AddVectoredExceptionHandler(1, crash_handler);
  g_stubs = alloc_near(g_base, 0x1000);
  if (!g_stubs) {
    logf("no stub memory near the module");
    return 0;
  }
  settings_load();  // before the hooks: they are called from the moment they are in place
  logf("xinput: %s", pad_init() ? "ok" : "not found");
  bool ok = patch_call(kSiteDrawScreenField, kScrDrawScreenField, reinterpret_cast<void*>(hook_draw_screen_field));
  logf("frame hook: %s", ok ? "ok" : "FAILED (unsupported build?)");
  logf("player 2 hooks: %s", install_m1() ? "ok" : "FAILED");
  logf("split-screen hooks: %s", install_m3() ? "ok" : "FAILED");
  logf("menu hooks: %s", install_m5() ? "ok" : "FAILED");
  logf("sound hooks: %s", install_sound() ? "ok" : "FAILED");
  logf("listener hooks: %s", install_ears() ? "ok" : "FAILED");
  logf("server command hook: %s", install_svcmd() ? "ok" : "FAILED");
  logf("player 1 menu button guard: %s", patch_call(0x14007d595, 0x14007e1e0, reinterpret_cast<void*>(hook_create_cmd)) ? "ok" : "FAILED");
  for (const uintptr_t site : {0x14004fd53, 0x14004fd7b, 0x14004fda5})
    if (!patch_call(site, 0x14029f120, reinterpret_cast<void*>(hook_pickup_text))) logf("pickup text: FAILED");
  logf("player 2 pickup hold: %s", patch_call(0x14011ffeb, 0x140175c90, reinterpret_cast<void*>(hook_use)) ? "ok" : "FAILED");
  for (const uintptr_t site : {0x14005f069, 0x14005ffae, 0x14005fff0, 0x14006e7b2})
    if (!patch_call(site, 0x140277ea0, reinterpret_cast<void*>(hook_channel_volumes))) logf("sound volumes: FAILED");
  logf("thermal colors: %s", patch_call(0x1401d8038, 0x1401d8910, reinterpret_cast<void*>(hook_pip_thermal_colors)) ? "ok" : "FAILED");
  logf("fog: %s", patch_call(0x14005483c, 0x1401da600, reinterpret_cast<void*>(hook_pip_fog)) ? "ok" : "FAILED");
  for (const uintptr_t site : {0x140044286, 0x140044360, 0x14006e8c8})
    if (!patch_call(site, 0x14004a390, reinterpret_cast<void*>(hook_fx_viewers))) logf("effects for one player: FAILED");
  logf("menu cursor: %s", patch_call(0x14029d60a, 0x14028c2b0, reinterpret_cast<void*>(hook_menu_cursor)) ? "ok" : "FAILED");
  logf("turret model: %s", patch_call(0x140041836, 0x1401d5840, reinterpret_cast<void*>(hook_turret_model)) ? "ok" : "FAILED");
  for (const uintptr_t site : {0x14002e7a8, 0x140041915, 0x1400419d9, 0x140041b0b, 0x1402d9b31})  // vehicles and moving things of the mission
    if (!patch_call(site, 0x1401d5840, reinterpret_cast<void*>(hook_missile_model))) logf("drone model: FAILED");
  logf("missile model: %s", patch_call(0x140040b40, 0x1401d5840, reinterpret_cast<void*>(hook_missile_model)) ? "ok" : "FAILED");
  logf("stairs: %s", patch_call(0x14011facf, 0x140016620, reinterpret_cast<void*>(hook_server_pmove)) ? "ok" : "FAILED");
  static const uint8_t raw[] = {0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18}, wide[] = {0x48, 0x89, 0x6c, 0x24, 0x20, 0x48, 0x89, 0x4c, 0x24, 0x08};
  g_origWidth = reinterpret_cast<RawWidth_t>(detour(0x1401b80f0, wide, sizeof wide, reinterpret_cast<void*>(hook_text_width), &g_origWidth));
  g_origText = reinterpret_cast<RawText_t>(detour(0x1401d1790, raw, sizeof raw, reinterpret_cast<void*>(hook_text), &g_origText));
  logf("button pictures: %s", g_origWidth && g_origText ? "ok" : "FAILED");
  bool keys = true;
  for (const uintptr_t site : {0x14004fd2dull, 0x14004fd97ull, 0x14004fdc1ull, 0x14004fe3aull, 0x140052079ull, 0x140051d21ull})
    keys = patch_call(site, 0x1402b0050, reinterpret_cast<void*>(hook_key_of)) && keys;
  logf("prompt keys: %s", keys ? "ok" : "FAILED");
  logf("shop prompt: %s", patch_call(0x14004fcbc, 0x140052030, reinterpret_cast<void*>(hook_hint_text)) &&
                                   patch_call(0x14004fe17, 0x140052030, reinterpret_cast<void*>(hook_hint_text)) &&
                                   patch_call(0x140050359, 0x140052030, reinterpret_cast<void*>(hook_hint_text)) ? "ok" : "FAILED");
  bool green = patch_call(0x1401766a4, 0x1401359f0, reinterpret_cast<void*>(hook_look_trace));
  for (const uintptr_t site : {0x14003ddf8ull, 0x14003df17ull, 0x14003dfe9ull}) green = patch_call(site, 0x14003d5f0, reinterpret_cast<void*>(hook_crosshair_colour)) && green;
  logf("green crosshair over the other player: %s", green ? "ok" : "FAILED");
  logf("size of player 1's crosshair: %s", patch_call(0x14003a26f, 0x14003dc80, reinterpret_cast<void*>(hook_p1_crosshair)) ? "ok" : "FAILED");
  logf("shouts near player 2: %s", patch_call(0x14014f906, 0x14025c0a0, reinterpret_cast<void*>(hook_script_distance)) ? "ok" : "FAILED");
  logf("player 1's controller: %s", patch_call(0x14007e3c3, 0x14007d9f0, reinterpret_cast<void*>(hook_p1_mouse)) && patch_call(0x14007e37c, 0x14007de20, reinterpret_cast<void*>(hook_p1_remote)) ? "ok" : "FAILED");
  logf("picture of player 2 at a lower render size: %s", patch_call(0x14018e7b6, 0x1401939f0, reinterpret_cast<void*>(hook_view_out)) && patch_call(0x14018e8b5, 0x1401939f0, reinterpret_cast<void*>(hook_view_out)) &&
                                                          patch_call(0x1401941c9, 0x1401939f0, reinterpret_cast<void*>(hook_view_out)) ? "ok" : "FAILED");
  logf("wiping at a lower render size: %s", patch_call(0x14018e380, 0x14018e010, reinterpret_cast<void*>(hook_view_wipe)) ? "ok" : "FAILED");
  logf("sound lengths: %s", sound_lengths_hooked() ? "ok" : "FAILED");
  logf("hint keys: %s", patch_call(0x1400527a2, 0x1402b0050, reinterpret_cast<void*>(hook_key_of)) &&
                                 patch_call(0x140052547, 0x1402b0050, reinterpret_cast<void*>(hook_key_of)) ? "ok" : "FAILED");
  logf("ready");
  return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) g_self = self;
  if (reason == DLL_PROCESS_ATTACH) CloseHandle(CreateThread(nullptr, 0, init, nullptr, 0, nullptr));
  return TRUE;
}
