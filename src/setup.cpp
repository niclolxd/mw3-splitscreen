// mw3-splitscreen-setup.exe: installs the mod into the game's folder. Everything it needs is inside (resources, see
// tools/package.sh); it downloads nothing. Finds the game through Steam's own list of library folders.
// Without windows: setup.exe /install "FOLDER"   or   /uninstall "FOLDER"   (exit code 0: done)
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <string>
#include <vector>

#ifndef SETUP_VERSION
#define SETUP_VERSION L"dev"
#endif
static const wchar_t* const kTitle = L"MW3 Split-Screen " SETUP_VERSION;
static const wchar_t* const kGame = L"\\steamapps\\common\\Call of Duty Modern Warfare 3";
static const wchar_t* const kList = L"mw3ss-installed.txt";  // what was installed, for uninstalling

struct File { int id; const wchar_t* name; };
static const File kFiles[] = {{101, L"mw3ss.exe"},
                              {102, L"mw3ss.dll"},
                              {103, L"iw-pad.dll"},
                              {104, L"mw3ss-readme.txt"},
                              {105, L"mw3ss-iw-pad.txt"},
                              {106, L"mw3ss-iw-pad-license.txt"}};

static bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static bool is_game(const std::wstring& dir) { return !dir.empty() && exists(dir + L"\\iw5sp.exe"); }

static std::wstring find_game() {
  wchar_t steam[MAX_PATH] = L"";
  DWORD n = sizeof steam;
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, steam, &n)) {
    n = sizeof steam;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", RRF_RT_REG_SZ, nullptr, steam, &n)) return L"";
  }
  std::wstring root = steam;
  for (auto& c : root)
    if (c == L'/') c = L'\\';
  if (is_game(root + kGame)) return root + kGame;
  HANDLE f = CreateFileW((root + L"\\steamapps\\libraryfolders.vdf").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return L"";
  std::string text(GetFileSize(f, nullptr), 0);
  DWORD got = 0;
  ReadFile(f, text.data(), DWORD(text.size()), &got, nullptr);
  CloseHandle(f);
  text.resize(got);
  for (size_t at = 0; (at = text.find("\"path\"", at)) != std::string::npos;) {  // "path"  "D:\\Steam"
    const size_t a = text.find('"', at + 6), b = a == std::string::npos ? a : text.find('"', a + 1);
    if (b == std::string::npos) break;
    std::string p;
    for (size_t i = a + 1; i < b; i++) {
      if (text[i] == '\\' && text[i + 1] == '\\') i++;
      p += text[i];
    }
    at = b + 1;
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, p.c_str(), int(p.size()), nullptr, 0)), 0);
    MultiByteToWideChar(CP_UTF8, 0, p.c_str(), int(p.size()), w.data(), int(w.size()));
    if (is_game(w + kGame)) return w + kGame;
  }
  return L"";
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

static bool write_file(const std::wstring& path, const void* data, DWORD size) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD wrote = 0;
  const bool ok = WriteFile(f, data, size, &wrote, nullptr) && wrote == size;
  CloseHandle(f);
  return ok;
}

static DWORD install(const std::wstring& dir) {  // 0 or the Windows error
  const bool ours = exists(dir + L"\\" + kList) || exists(dir + L"\\mw3ss.dll");
  std::string list;
  for (const File& file : kFiles) {
    const std::wstring to = dir + L"\\" + file.name;
    if (file.id == 103 && !ours && exists(to)) continue;  // IW-Pad was installed by itself before: leave it
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(file.id), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    if (!g) return ERROR_RESOURCE_DATA_NOT_FOUND;
    if (!write_file(to, LockResource(g), SizeofResource(nullptr, r))) return GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
    for (const wchar_t* c = file.name; *c; c++) list += char(*c);
    list += "\r\n";
  }
  if (!write_file(dir + L"\\" + kList, list.data(), DWORD(list.size()))) return GetLastError();
  return 0;
}

static std::wstring shortcut_path() {
  wchar_t desk[MAX_PATH];
  return SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk) == S_OK ? std::wstring(desk) + L"\\MW3 Split-Screen.lnk" : L"";
}
static void make_shortcut(const std::wstring& dir) {
  IShellLinkW* link = nullptr;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&link)))) return;
  link->SetPath((dir + L"\\mw3ss.exe").c_str());
  link->SetWorkingDirectory(dir.c_str());
  link->SetIconLocation((dir + L"\\iw5sp.exe").c_str(), 0);
  link->SetDescription(L"Modern Warfare 3 with split screen");
  IPersistFile* file = nullptr;
  if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file)))) {
    file->Save(shortcut_path().c_str(), TRUE);
    file->Release();
  }
  link->Release();
}

static DWORD uninstall(const std::wstring& dir) {
  std::string list;
  HANDLE f = CreateFileW((dir + L"\\" + kList).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f != INVALID_HANDLE_VALUE) {
    list.resize(GetFileSize(f, nullptr));
    DWORD got = 0;
    ReadFile(f, list.data(), DWORD(list.size()), &got, nullptr);
    list.resize(got);
    CloseHandle(f);
  } else {
    list = "mw3ss.exe mw3ss.dll iw-pad.dll";  // copied by hand
  }
  for (const File& file : kFiles) {  // only names this setup knows, whatever the list says
    std::string name;
    for (const wchar_t* c = file.name; *c; c++) name += char(*c);
    if (list.find(name) != std::string::npos && !DeleteFileW((dir + L"\\" + file.name).c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) return GetLastError();
  }
  for (const wchar_t* n : {L"mw3ss.log", L"mw3ss.cfg", kList}) DeleteFileW((dir + L"\\" + n).c_str());
  DeleteFileW(shortcut_path().c_str());
  return 0;
}

// Runs this program again as administrator when the folder needs it.
static DWORD elevated(const wchar_t* what, const std::wstring& dir) {
  wchar_t self[MAX_PATH];
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  const std::wstring args = std::wstring(what) + L" \"" + dir + L"\"";
  SHELLEXECUTEINFOW s{};
  s.cbSize = sizeof s;
  s.fMask = SEE_MASK_NOCLOSEPROCESS;
  s.lpVerb = L"runas";
  s.lpFile = self;
  s.lpParameters = args.c_str();
  if (!ShellExecuteExW(&s) || !s.hProcess) return GetLastError() ? GetLastError() : ERROR_ACCESS_DENIED;
  WaitForSingleObject(s.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(s.hProcess, &code);
  CloseHandle(s.hProcess);
  return code;
}

static std::wstring pick_folder() {
  std::wstring out;
  IFileDialog* d = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, reinterpret_cast<void**>(&d)))) return out;
  d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  d->SetTitle(L"Choose the Modern Warfare 3 folder (with iw5sp.exe in it)");
  IShellItem* item = nullptr;
  if (d->Show(nullptr) == S_OK && d->GetResult(&item) == S_OK) {
    wchar_t* p = nullptr;
    if (item->GetDisplayName(SIGDN_FILESYSPATH, &p) == S_OK) {
      out = p;
      CoTaskMemFree(p);
    }
    item->Release();
  }
  d->Release();
  return out;
}

static int ask(const wchar_t* head, const std::wstring& text, const std::vector<TASKDIALOG_BUTTON>& buttons, const wchar_t* check, BOOL* checked, PCWSTR icon) {
  TASKDIALOGCONFIG c{};
  c.cbSize = sizeof c;
  c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | (buttons.empty() ? 0 : TDF_USE_COMMAND_LINKS) | (check && *checked ? TDF_VERIFICATION_FLAG_CHECKED : 0);
  c.dwCommonButtons = buttons.empty() ? TDCBF_OK_BUTTON : TDCBF_CANCEL_BUTTON;
  c.pszWindowTitle = kTitle;
  c.pszMainIcon = icon;
  c.pszMainInstruction = head;
  c.pszContent = text.c_str();
  c.cButtons = UINT(buttons.size());
  c.pButtons = buttons.data();
  c.pszVerificationText = check;
  int hit = IDCANCEL;
  TaskDialogIndirect(&c, &hit, nullptr, checked);
  return hit;
}
static std::wstring error_text(DWORD e) {
  wchar_t* s = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM, nullptr, e, 0, reinterpret_cast<wchar_t*>(&s), 0, nullptr);
  std::wstring out = s ? s : L"Error " + std::to_wstring(e);
  LocalFree(s);
  return out;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argc == 3 && (!wcscmp(argv[1], L"/install") || !wcscmp(argv[1], L"/uninstall"))) {
    if (!is_game(argv[2])) return ERROR_PATH_NOT_FOUND;
    if (game_running()) return ERROR_BUSY;
    return int(argv[1][1] == L'i' ? install(argv[2]) : uninstall(argv[2]));
  }
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  std::wstring dir = find_game();
  BOOL shortcut = TRUE;
  for (;;) {
    const bool have = is_game(dir), old = have && exists(dir + L"\\mw3ss.dll");
    std::vector<TASKDIALOG_BUTTON> b;
    if (have) b.push_back({10, old ? L"Update\nInstall this version over the one that is there" : L"Install\nPuts the mod and IW-Pad (controller support) into the game's folder"});
    b.push_back({11, have ? L"Choose another folder" : L"Choose the game's folder"});
    if (old) b.push_back({12, L"Uninstall\nRemoves the mod; the game itself is not changed"});
    const std::wstring text = have ? L"Game folder:\n" + dir + L"\n\nNothing else is needed. Your saves and the game's own files stay as they are."
                                   : L"Modern Warfare 3 (2011) was not found in your Steam libraries. Install it with Steam first, or choose its folder.";
    const int hit = ask(L"Two players on one screen, for Spec Ops and Survival", text, b, have ? L"Make a shortcut on the desktop" : nullptr, &shortcut, have ? TD_INFORMATION_ICON : TD_WARNING_ICON);
    if (hit == 11) {
      const std::wstring d = pick_folder();
      if (d.empty()) continue;
      if (is_game(d)) dir = d;
      else ask(L"That is not the right folder", L"There is no iw5sp.exe in\n" + d, {}, nullptr, nullptr, TD_WARNING_ICON);
      continue;
    }
    if (hit != 10 && hit != 12) return 0;
    if (game_running()) {
      ask(L"The game is running", L"Close Modern Warfare 3 first, then try again.", {}, nullptr, nullptr, TD_WARNING_ICON);
      continue;
    }
    DWORD e = hit == 10 ? install(dir) : uninstall(dir);
    if (e == ERROR_ACCESS_DENIED) e = elevated(hit == 10 ? L"/install" : L"/uninstall", dir);
    if (e) {
      ask(L"That did not work", error_text(e), {}, nullptr, nullptr, TD_ERROR_ICON);
      continue;
    }
    if (hit == 12) {
      DeleteFileW(shortcut_path().c_str());
      ask(L"Uninstalled", L"The mod is gone. Start the game with Steam as before.", {}, nullptr, nullptr, TD_INFORMATION_ICON);
      return 0;
    }
    if (shortcut) make_shortcut(dir);
    ask(L"Installed",
        std::wstring(L"1. Start Steam and connect both controllers.\n2. Start the game with ") + (shortcut ? L"\"MW3 Split-Screen\" on the desktop" : L"mw3ss.exe in the game's folder") +
            L".\n3. Choose Special Ops, then SPLIT SCREEN.\n\nPlay offline: the PC version still has security holes in online Special Ops.\nControls and help: mw3ss-readme.txt in the game's folder.",
        {}, nullptr, nullptr, TD_INFORMATION_ICON);
    return 0;
  }
}
