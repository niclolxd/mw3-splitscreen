// Play in Steam starts the mod: puts our launcher into the game's launch options, in Steam's own settings file, and takes it out again. Steam writes that
// file when it closes, so it has to be closed meanwhile. What the player had in there stays. The file from before stays beside it (.bak-splitscreen).
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <string>
#include <vector>

namespace steam {
struct Spot { size_t apps = 0, app = 0, line = 0, from = 0, to = 0; };  // behind the brackets { of "apps" and of the game; the launch options: start of the line, value without quotes

inline Spot look(const std::string& t, const std::string& id) {
  static const char* const want[] = {"userlocalconfigstore", "software", "valve", "steam", "apps"};
  Spot s;
  std::vector<std::string> path;
  std::string key;
  bool haveKey = false;
  size_t keyAt = 0;
  for (size_t i = 0; i < t.size(); i++) {
    if (t[i] == '{') {
      path.push_back(key), haveKey = false;
      bool apps = path.size() >= 5;
      for (size_t k = 0; apps && k < 5; k++) apps = path[k] == want[k];
      if (apps && path.size() == 5) s.apps = i + 1;
      if (apps && path.size() == 6 && path[5] == id) s.app = i + 1;
    } else if (t[i] == '}') {
      if (path.empty()) return {};
      path.pop_back(), haveKey = false;
    } else if (t[i] == '"') {
      const size_t a = i + 1;
      for (i = a; i < t.size() && t[i] != '"'; i++)
        if (t[i] == '\\') i++;
      if (i >= t.size()) return {};
      if (!haveKey) {
        key = t.substr(a, i - a), haveKey = true, keyAt = a - 1;
        for (auto& c : key) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
      } else {
        haveKey = false;
        bool here = path.size() == 6 && s.app && path[5] == id && key == "launchoptions";
        for (size_t k = 0; here && k < 5; k++) here = path[k] == want[k];
        if (here) s.line = t.rfind('\n', keyAt) + 1, s.from = a, s.to = i;
      }
    }
  }
  return path.empty() ? s : Spot{};
}
inline std::string plain(const std::string& v) {
  std::string o;
  for (size_t i = 0; i < v.size(); i++) o += v[i] == '\\' && i + 1 < v.size() ? v[++i] : v[i];
  return o;
}
inline std::string escaped(const std::string& v) {
  std::string o;
  for (const char c : v) (c == '"' || c == '\\') ? (o += '\\', o += c) : o += c;
  return o;
}
// Takes "...\NAME" (a program before the game's own command) out.
inline std::string without(std::string v, const std::string& name) {
  for (size_t end; (end = v.find("\\" + name + "\"")) != std::string::npos;) {
    const size_t a = end ? v.rfind('"', end - 1) : std::string::npos;
    if (a == std::string::npos) break;
    size_t b = end + name.size() + 2;
    while (b < v.size() && v[b] == ' ') b++;
    v.erase(a, b - a);
  }
  while (!v.empty() && v.back() == ' ') v.pop_back();
  while (!v.empty() && v.front() == ' ') v.erase(0, 1);
  return v == "%command%" ? "" : v;
}
inline std::string with(const std::string& was, const std::string& launcher, const std::string& name) {
  std::string v = without(without(was, name), "iw-pad.exe");  // IW-Pad starts the game itself, without us
  const std::string ours = "\"" + launcher + "\" %command%";
  const size_t c = v.find("%command%");
  if (c != std::string::npos) return v.replace(c, 9, ours);
  return v.empty() ? ours : ours + " " + v;
}
inline std::string change(std::string t, const std::string& id, const std::string& value) {  // "" when there is no place for it
  const Spot s = look(t, id);
  const std::string line = "\n\t\t\t\t\t\t\"LaunchOptions\"\t\t\"" + escaped(value) + "\"";
  if (s.from && value.empty()) {
    const size_t e = t.find('\n', s.to);
    return t.erase(s.line, e == std::string::npos ? e : e + 1 - s.line);
  }
  if (s.from) return t.replace(s.from, s.to - s.from, escaped(value));
  if (value.empty()) return t;
  if (s.app) return t.insert(s.app, line);
  if (s.apps) return t.insert(s.apps, "\n\t\t\t\t\t\"" + id + "\"\n\t\t\t\t\t{" + line + "\n\t\t\t\t\t}");
  return "";
}

inline std::wstring folder() {
  wchar_t p[MAX_PATH] = L"";
  DWORD n = sizeof p;
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, p, &n)) return L"";
  for (wchar_t* c = p; *c; c++)
    if (*c == L'/') *c = L'\\';
  return p;
}
inline std::string read(const std::wstring& path) {
  std::string t;
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return t;
  t.resize(GetFileSize(f, nullptr));
  DWORD got = 0;
  if (!ReadFile(f, t.data(), DWORD(t.size()), &got, nullptr)) got = 0;
  CloseHandle(f);
  t.resize(got);
  return t;
}
// The settings of every account here that knows the game; if none does, those used last.
inline std::vector<std::wstring> files(const std::string& id) {
  std::vector<std::wstring> all;
  std::wstring newest;
  FILETIME when{};
  WIN32_FIND_DATAW d;
  const std::wstring root = folder() + L"\\userdata\\";
  HANDLE h = FindFirstFileW((root + L"*").c_str(), &d);
  if (h == INVALID_HANDLE_VALUE) return all;
  do {
    const std::wstring p = root + d.cFileName + L"\\config\\localconfig.vdf";
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (d.cFileName[0] == L'.' || !GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) continue;
    const Spot s = look(read(p), id);
    if (s.app) all.push_back(p);
    if (s.apps && CompareFileTime(&a.ftLastWriteTime, &when) > 0) newest = p, when = a.ftLastWriteTime;
  } while (FindNextFileW(h, &d));
  FindClose(h);
  if (all.empty() && !newest.empty()) all.push_back(newest);
  return all;
}
inline std::string option(const std::wstring& file, const std::string& id) {
  const std::string t = read(file);
  const Spot s = look(t, id);
  return s.from ? plain(t.substr(s.from, s.to - s.from)) : "";
}
inline bool is_set(const std::string& id, const std::string& name) {  // for any account
  for (const auto& f : files(id))
    if (option(f, id).find(name) != std::string::npos) return true;
  return false;
}
inline bool running() {
  HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W e{};
  e.dwSize = sizeof e;
  bool on = false;
  for (BOOL ok = Process32FirstW(s, &e); ok && !on; ok = Process32NextW(s, &e)) on = !_wcsicmp(e.szExeFile, L"steam.exe");
  CloseHandle(s);
  return on;
}
inline bool in_game() {
  DWORD id = 0, n = sizeof id;
  return !RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"RunningAppID", RRF_RT_REG_DWORD, nullptr, &id, &n) && id;
}
inline bool close() {
  ShellExecuteW(nullptr, L"open", (folder() + L"\\steam.exe").c_str(), L"-shutdown", nullptr, SW_SHOWNORMAL);
  for (int i = 0; i < 160 && running(); i++) Sleep(250);
  if (running()) return false;
  Sleep(500);
  return true;
}
inline void open() { ShellExecuteW(nullptr, L"open", (folder() + L"\\steam.exe").c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

// Steam must be closed. launcher "": take ours out. False: nothing was changed, or not everywhere.
inline bool set(const std::string& id, const std::wstring& launcher, const std::string& name) {
  std::string path(size_t(WideCharToMultiByte(CP_UTF8, 0, launcher.c_str(), int(launcher.size()), nullptr, 0, nullptr, nullptr)), 0);
  WideCharToMultiByte(CP_UTF8, 0, launcher.c_str(), int(launcher.size()), path.data(), int(path.size()), nullptr, nullptr);
  bool ok = true, any = false;
  for (const auto& f : files(id)) {
    const std::string was = option(f, id), now = path.empty() ? without(was, name) : with(was, path, name);
    any = true;
    if (now == was) continue;
    const std::string t = change(read(f), id, now);
    const std::wstring fresh = f + L".new-splitscreen";
    if (t.empty() || !CopyFileW(f.c_str(), (f + L".bak-splitscreen").c_str(), FALSE)) { ok = false; continue; }
    HANDLE h = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD n = 0;
    const bool wrote = h != INVALID_HANDLE_VALUE && WriteFile(h, t.data(), DWORD(t.size()), &n, nullptr) && n == t.size();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!wrote || !MoveFileExW(fresh.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(fresh.c_str()), ok = false;
  }
  return ok && any;
}
}  // namespace steam
