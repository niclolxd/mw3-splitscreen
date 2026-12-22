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
  reinterpret_cast<Cbuf_AddText_t>(va(kCbufAddText))(0, buf);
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
  return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) CloseHandle(CreateThread(nullptr, 0, init, nullptr, 0, nullptr));
  return TRUE;
}
