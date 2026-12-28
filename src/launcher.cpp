// mw3ss.exe: starts iw5sp.exe from its own folder, passing all arguments through, then loads mw3ss.dll (and
// IW-Pad's iw-pad.dll when it is installed next to the game, for controller support) into it.
// Steam: set the MW3 launch option to   bash -c 'exec "${@/iw5sp.exe/mw3ss.exe}"' -- %command%   (SteamOS/Proton)
// or start mw3ss.exe directly on Windows while Steam runs.
#include <windows.h>
#include <tlhelp32.h>
#include <string>

static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static void fail(const wchar_t* what) {
  wchar_t msg[512];
  wsprintfW(msg, L"%s failed (error %lu).", what, GetLastError());
  MessageBoxW(nullptr, msg, L"MW3 split-screen", MB_ICONERROR);
}

static bool inject(HANDLE proc, const std::wstring& dll) {
  const size_t bytes = (dll.size() + 1) * sizeof(wchar_t);
  void* mem = VirtualAllocEx(proc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  auto load = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
  if (!mem || !WriteProcessMemory(proc, mem, dll.c_str(), bytes, nullptr)) return false;
  HANDLE th = CreateRemoteThread(proc, nullptr, 0, load, mem, 0, nullptr);
  if (!th) return false;
  WaitForSingleObject(th, 10000);
  DWORD code = 0;
  GetExitCodeThread(th, &code);
  CloseHandle(th);
  return code != 0;
}

static bool game_running() {
  HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W e{};
  e.dwSize = sizeof e;
  bool on = false;
  for (BOOL ok = Process32FirstW(s, &e); ok && !on; ok = Process32NextW(s, &e)) on = !_wcsicmp(e.szExeFile, L"iw5sp.exe");
  CloseHandle(s);
  return on;
}

// "Set Optimal Settings?" comes up after a change of the PC (another graphics card), in a window no controller can answer. No
// keeps the settings. Its title is in the language of the game: from localization.txt. The same after an update of the game.
static std::string g_titles[2] = {"Set Optimal Settings?", "Recommended Settings Updated"};
static void read_titles(const std::wstring& dir) {
  HANDLE f = CreateFileW((dir + L"localization.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  std::string s(65536, '\0');
  DWORD n = 0;
  if (!ReadFile(f, s.data(), DWORD(s.size()), &n, nullptr)) n = 0;
  CloseHandle(f);
  s.resize(n);
  static const char* const keys[2] = {"WIN_COMPUTER_CHANGE_TITLE", "WIN_CONFIGURE_UPDATED_TITLE"};
  for (int i = 0; i < 2; i++) {
    const size_t k = s.find(keys[i]), a = k == std::string::npos ? k : s.find('"', k), b = a == std::string::npos ? a : s.find('"', a + 1);
    if (b != std::string::npos && b > a + 1 && b - a < 80) g_titles[i] = s.substr(a + 1, b - a - 1);
  }
}
static BOOL CALLBACK say_no(HWND h, LPARAM pid) {
  DWORD p = 0;
  wchar_t kind[16];
  char title[80];
  GetWindowThreadProcessId(h, &p);
  if (p != DWORD(pid) || !GetClassNameW(h, kind, 16) || wcscmp(kind, L"#32770")) return TRUE;
  if (GetWindowTextA(h, title, 80) && (title == g_titles[0] || title == g_titles[1])) PostMessageW(h, WM_COMMAND, IDNO, 0);
  return TRUE;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  wchar_t self[MAX_PATH];
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  std::wstring dir = self;
  dir.resize(dir.find_last_of(L"\\/") + 1);
  const std::wstring exe = dir + L"iw5sp.exe";
  if (!exists(exe)) {  // before anything is written into a folder that is not the game's
    MessageBoxW(nullptr, L"iw5sp.exe is not in this folder.\n\nPut mw3ss.exe, mw3ss.dll and iw-pad.dll into the folder of Modern Warfare 3 (Steam: right-click the game, Manage, Browse local files).", L"MW3 split-screen", MB_ICONERROR);
    return 1;
  }
  if (!exists(dir + L"mw3ss.dll")) {
    MessageBoxW(nullptr, L"mw3ss.dll is missing beside mw3ss.exe. If a virus scanner took it away, allow it there and install the mod again.", L"MW3 split-screen", MB_ICONERROR);
    return 1;
  }
  for (int i = 0; game_running(); i++) {  // just closed, it needs a moment to go
    if (i == 20) {
      MessageBoxW(nullptr, L"Modern Warfare 3 is already running. Close it first, then start it with mw3ss.exe.", L"MW3 split-screen", MB_ICONERROR);
      return 1;
    }
    Sleep(250);
  }
  // iw5sp.exe deletes steam_appid.txt at startup and only rewrites it when this file exists; without it, a game
  // started outside Steam restarts itself through Steam, without our DLL.
  CloseHandle(CreateFileW((dir + L"noship_create_steam_appid.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr));

  // The game leaves this file behind when it did not close by itself, and then asks about "safe mode" in a window that a
  // controller cannot answer.
  DeleteFileW((dir + L"__iw5sp").c_str());

  const wchar_t* args = GetCommandLineW();
  const bool quoted = *args == L'"';
  for (args += quoted; *args && (quoted ? *args != L'"' : *args != L' '); args++) {}
  if (*args == L'"') args++;
  // As a Steam launch option ("<path>\mw3ss.exe" %command%) Steam passes the game's own command first: drop that
  // iw5sp.exe path and keep only its arguments.
  {
    const wchar_t* p = args;
    while (*p == L' ') p++;
    const bool q = *p == L'"';
    const wchar_t* start = p + q;
    const wchar_t* end = start;
    while (*end && (q ? *end != L'"' : *end != L' ')) end++;
    const std::wstring first(start, end);
    if (first.size() >= 9 && _wcsicmp(first.c_str() + first.size() - 9, L"iw5sp.exe") == 0) args = end + (q && *end == L'"');
  }
  std::wstring rest = args;
  if (const size_t at = rest.find(L" -splitscreen"); at != std::wstring::npos) rest.erase(at, 13);  // from the icon on Linux, not for the game
  std::wstring cmd = L"\"" + exe + L"\"" + rest;

  // Started outside Steam on Windows, the game asks Steam to relaunch it (without our DLL) unless the Steam app id
  // is in its environment, as when Steam starts it.
  SetEnvironmentVariableW(L"SteamAppId", L"42680");
  SetEnvironmentVariableW(L"SteamGameId", L"42680");

  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
    fail(L"Starting iw5sp.exe");
    return 1;
  }
  // Load after the game is up: the DLL only patches code that runs every frame.
  WaitForInputIdle(pi.hProcess, 15000);
  Sleep(1500);
  bool ok = inject(pi.hProcess, dir + L"mw3ss.dll");
  if (ok && exists(dir + L"iw-pad.dll")) inject(pi.hProcess, dir + L"iw-pad.dll");
  if (!ok && WaitForSingleObject(pi.hProcess, 0) != WAIT_TIMEOUT) {
    MessageBoxW(nullptr, L"The game exited before mw3ss.dll could load.", L"MW3 split-screen", MB_ICONERROR);
  } else if (!ok) {
    fail(L"Loading mw3ss.dll");
  }
  read_titles(dir);
  for (int i = 0; ok && i < 40 && WaitForSingleObject(pi.hProcess, 500) == WAIT_TIMEOUT; i++) EnumWindows(say_no, LPARAM(pi.dwProcessId));
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return ok ? 0 : 1;
}
