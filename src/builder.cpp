#include "builder.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstring>

namespace builder {

static std::mutex s_mu;
static std::thread s_envThread, s_buildThread;
static std::atomic<bool> s_ready{false}, s_busy{false}, s_done{false};
static std::string s_problem, s_include;
static std::vector<char> s_env;     // environment block for cl.exe (UTF-16 pairs would be nicer; ANSI is fine here)
static Result s_result;
static std::string s_cl;   // full path of cl.exe (CreateProcess searches the parent PATH, not the env block)

// Runs a command line, returns exit code and its combined output.
static int run(const std::string& cmdline, const char* env, const std::string& cwd, std::string& out) {
  SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
  HANDLE rd, wr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOA si = { sizeof(si) }; PROCESS_INFORMATION pi = {};
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
  si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  std::string c = cmdline;
  BOOL ok = CreateProcessA(nullptr, &c[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, (LPVOID) env, cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
  CloseHandle(wr);
  if (!ok) { CloseHandle(rd); return -1; }
  char buf[4096]; DWORD n;
  while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
  CloseHandle(rd);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
  return (int) code;
}

// The compiler writes in the console's code page (932 on a Japanese PC, for example); the app works in UTF-8.
static std::string toUtf8(const std::string& s) {
  if (s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), (int) s.size(), nullptr, 0) > 0) return s;
  std::wstring w(s.size(), L'\0');
  w.resize(MultiByteToWideChar(CP_OEMCP, 0, s.c_str(), (int) s.size(), &w[0], (int) w.size()));
  std::string o(w.size() * 3, '\0');
  o.resize(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int) w.size(), &o[0], (int) o.size(), nullptr, nullptr));
  return o;
}

static bool exists(const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

static void findCompiler() {
  std::string vcvars;
  const char* pf86 = getenv("ProgramFiles(x86)");
  std::string vswhere = std::string(pf86 ? pf86 : "C:\\Program Files (x86)") + "\\Microsoft Visual Studio\\Installer\\vswhere.exe";
  if (exists(vswhere)) {
    std::string out;
    run("\"" + vswhere + "\" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath", nullptr, "", out);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    size_t nl = out.find_first_of("\r\n"); if (nl != std::string::npos) out = out.substr(0, nl);
    if (!out.empty() && exists(out + "\\VC\\Auxiliary\\Build\\vcvars64.bat")) vcvars = out + "\\VC\\Auxiliary\\Build\\vcvars64.bat";
  }
  if (vcvars.empty()) {
    const char* eds[] = { "Community", "Professional", "Enterprise", "BuildTools" };
    for (const char* y : { "2022", "2019" }) for (const char* e : eds) {
      std::string p = std::string("C:\\Program Files\\Microsoft Visual Studio\\") + y + "\\" + e + "\\VC\\Auxiliary\\Build\\vcvars64.bat";
      if (vcvars.empty() && exists(p)) vcvars = p;
      p = std::string("C:\\Program Files (x86)\\Microsoft Visual Studio\\") + y + "\\" + e + "\\VC\\Auxiliary\\Build\\vcvars64.bat";
      if (vcvars.empty() && exists(p)) vcvars = p;
    }
  }
  if (vcvars.empty()) { std::lock_guard<std::mutex> lk(s_mu); s_problem = "Visual Studio C++ tools not found. Install Visual Studio 2022 with 'Desktop development with C++'."; return; }
  // Capture the environment vcvars64 sets up, once.
  std::string out;
  std::string installer = std::string(pf86 ? pf86 : "C:\\Program Files (x86)") + "\\Microsoft Visual Studio\\Installer";
  int code = run("cmd.exe /d /s /c \"set \"PATH=" + installer + ";%PATH%\" && \"" + vcvars + "\" >nul 2>&1 && set\"", nullptr, "", out);
  std::vector<char> env;
  size_t a = 0; bool sawPath = false;
  while (a < out.size()) {
    size_t b = out.find('\n', a); if (b == std::string::npos) b = out.size();
    std::string ln = out.substr(a, b - a); if (!ln.empty() && ln.back() == '\r') ln.pop_back();
    if (ln.find('=') != std::string::npos && ln.find('=') > 0) {
      if (_strnicmp(ln.c_str(), "INCLUDE=", 8) == 0) sawPath = true;
      env.insert(env.end(), ln.begin(), ln.end()); env.push_back(0);
    }
    a = b + 1;
  }
  env.push_back(0);
  // find cl.exe on the PATH vcvars set up
  std::string clPath;
  for (const char* e = env.data(); *e; e += strlen(e) + 1) {
    if (_strnicmp(e, "PATH=", 5) != 0) continue;
    std::string paths = e + 5; size_t a = 0;
    while (a < paths.size() && clPath.empty()) {
      size_t b = paths.find(';', a); if (b == std::string::npos) b = paths.size();
      std::string d = paths.substr(a, b - a);
      if (!d.empty() && exists(d + "\\cl.exe")) clPath = d + "\\cl.exe";
      a = b + 1;
    }
  }
  std::lock_guard<std::mutex> lk(s_mu);
  if (clPath.empty()) { s_problem = "cl.exe was not found after running vcvars64.bat."; return; }
  s_cl = clPath;
  if (code != 0 || !sawPath) { s_problem = "Could not set up the compiler (vcvars64.bat failed)."; return; }
  s_env.swap(env);
  s_ready = true;
}

void prepare(const std::string& includeDir) {
  s_include = includeDir;
  s_envThread = std::thread(findCompiler);
  s_envThread.detach();
}
bool ready() { return s_ready; }
std::string problem() { std::lock_guard<std::mutex> lk(s_mu); return s_problem; }
bool busy() { return s_busy; }

void start(const std::string& cpp, const std::string& outDir, int serial) {
  if (s_busy) return;
  s_busy = true; s_done = false;
  std::string cppCopy = cpp, dir = outDir;
  s_buildThread = std::thread([cppCopy, dir, serial] {
    Result r;
    LARGE_INTEGER t0, t1, fq; QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&t0);
    CreateDirectoryA(dir.c_str(), nullptr);
    r.dll = dir + "sketch_" + std::to_string(serial) + ".dll";
    // /O2 fast code, /MD shared runtime, /utf-8 so names with accents work, /Zi off for speed
    std::string cmd = "\"" + s_cl + "\" /nologo /O2 /std:c++17 /EHsc /MD /utf-8 /W3 /wd4244 /wd4305 /wd4267 /LD /I\"" + s_include + "\" \"" + cppCopy +
                      "\" /Fo\"" + dir + "sketch.obj\" /Fe\"" + r.dll + "\" /link /INCREMENTAL:NO /NOLOGO";
    std::string out;
    int code = run(cmd, s_env.data(), dir, out);
    if (code == -1) out = "error: could not start the compiler (" + s_cl + ")";
    QueryPerformanceCounter(&t1);
    r.seconds = (t1.QuadPart - t0.QuadPart) / (double) fq.QuadPart;
    size_t a = 0;
    while (a < out.size()) {
      size_t b = out.find('\n', a); if (b == std::string::npos) b = out.size();
      std::string ln = out.substr(a, b - a); if (!ln.empty() && ln.back() == '\r') ln.pop_back();
      ln = toUtf8(ln);
      // skip noise: the echoed file name and "Creating library x.lib and object x.exp" (worded differently per language)
      bool creating = ln.find(".lib") != std::string::npos && ln.find(".exp") != std::string::npos;
      if (!ln.empty() && !creating && ln.find(".cpp") != ln.size() - 4) r.lines.push_back(ln);
      else if (!ln.empty() && ln.find("error") != std::string::npos) r.lines.push_back(ln);
      a = b + 1;
    }
    r.ok = code == 0 && GetFileAttributesA(r.dll.c_str()) != INVALID_FILE_ATTRIBUTES;
    { std::lock_guard<std::mutex> lk(s_mu); s_result = r; }
    s_done = true;
  });
  s_buildThread.detach();
}

bool poll(Result& out) {
  if (!s_busy || !s_done) return false;
  std::lock_guard<std::mutex> lk(s_mu);
  out = s_result; s_busy = false; s_done = false;
  return true;
}

}  // namespace builder
