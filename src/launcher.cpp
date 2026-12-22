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

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  wchar_t self[MAX_PATH];
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  std::wstring dir = self;
  dir.resize(dir.find_last_of(L"\\/") + 1);
  const std::wstring exe = dir + L"iw5sp.exe";
  // iw5sp.exe deletes steam_appid.txt at startup and only rewrites it when this file exists; without it, a game
  // started outside Steam restarts itself through Steam, without our DLL.
  CloseHandle(CreateFileW((dir + L"noship_create_steam_appid.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr));

  // The game leaves this file behind when it did not close by itself, and then asks about "safe mode" in a window that a
  // controller cannot answer.
  if (!game_running()) DeleteFileW((dir + L"__iw5sp").c_str());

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
  std::wstring cmd = L"\"" + exe + L"\"" + args;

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
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return ok ? 0 : 1;
}
