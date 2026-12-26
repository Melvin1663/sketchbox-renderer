// Sketchbox: the app window. Sketch list, live preview with timeline, code editor, console, and GPU video export.
#include "engine.h"
#include "exporter.h"
#include "builder.h"
#include "editor.h"
#include <windowsx.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <richedit.h>
#include <richole.h>
#include <tom.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <functional>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")


// ---------------------------------------------------------------- small helpers
static std::wstring W(const std::string& s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int) s.size(), nullptr, 0);
  std::wstring w(n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int) s.size(), &w[0], n); return w;
}
static std::string U(const std::wstring& w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int) w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0'); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int) w.size(), &s[0], n, nullptr, nullptr); return s;
}
static bool fileExists(const std::string& p) { DWORD a = GetFileAttributesW(W(p).c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static bool dirExists(const std::string& p) { DWORD a = GetFileAttributesW(W(p).c_str()); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static std::string readFile(const std::string& p) {
  FILE* f = nullptr; if (_wfopen_s(&f, W(p).c_str(), L"rb") || !f) return "";
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  std::string s(n, '\0'); size_t got = fread(&s[0], 1, n, f); fclose(f); s.resize(got); return s;
}
static bool writeFile(const std::string& p, const std::string& data) {
  FILE* f = nullptr; if (_wfopen_s(&f, W(p).c_str(), L"wb") || !f) return false;
  bool ok = fwrite(data.data(), 1, data.size(), f) == data.size(); fclose(f); return ok;
}
static uint64_t fileTime(const FILETIME& f) { return (uint64_t) f.dwHighDateTime << 32 | f.dwLowDateTime; }
static uint64_t fileTimeNow() { FILETIME f; GetSystemTimeAsFileTime(&f); return fileTime(f); }
static uint64_t mtime(const std::string& p) {
  WIN32_FILE_ATTRIBUTE_DATA d; if (!GetFileAttributesExW(W(p).c_str(), GetFileExInfoStandard, &d)) return 0;
  return (uint64_t) d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime;
}
static double now() { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double) t.QuadPart / f.QuadPart; }
static std::string fmtInt(long long v) {
  std::string s = std::to_string(v < 0 ? -v : v), o;
  for (size_t i = 0; i < s.size(); i++) { if (i && (s.size() - i) % 3 == 0) o += ','; o += s[i]; }
  return (v < 0 ? "-" : "") + o;
}
static std::string fmtTime(double sec) {
  if (sec < 0) sec = 0;
  int m = (int) (sec / 60); double s = sec - m * 60;
  char b[32]; snprintf(b, sizeof(b), "%d:%05.2f", m, s); return b;
}
static std::string fmtClock(double sec) {
  int t = (int) std::ceil(std::max(0.0, sec)); char b[32];
  if (t >= 3600) snprintf(b, sizeof(b), "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60); else snprintf(b, sizeof(b), "%d:%02d", t / 60, t % 60);
  return b;
}

// ---------------------------------------------------------------- theme
// colours come from the app icon: navy tile (#1A2540 -> #0B111E), off-white box (#E9ECF2), blue -> green sketch stroke
static const color C_BG = 0xFF0D1422, C_TITLE = 0xFF0A0F1A, C_PANEL = 0xFF111A2B, C_PANEL2 = 0xFF1B2640, C_BORDER = 0xFF1F2B45;
static const color C_TEXT = 0xFFE9ECF2, C_DIM = 0xFF8A95AB, C_FAINT = 0xFF4E5A73;
static const color C_ACCENT = 0xFF4F8CFF, C_RUN = 0xFF3FB950, C_RED = 0xFFF85149, C_YELLOW = 0xFFE3B341;
static const color C_HOVER = 0x14FFFFFF, C_PRESS = 0x24FFFFFF;

// ---------------------------------------------------------------- state
struct Rect {
  float x = 0, y = 0, w = 0, h = 0;
  bool in(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
  float r() const { return x + w; }
  float b() const { return y + h; }
};
struct SketchInfo { std::string name, folder, cpp; uint64_t modified = 0, created = 0; };
enum ConKind { CON_INFO, CON_OUTPUT, CON_WARN, CON_ERROR, CON_OK, CON_RUN };   // CON_RUN: the divider above each build
struct ConsoleLine { std::string text; color col; int errLine; ConKind kind; int repeat; };

static HWND g_wnd = nullptr;
static HDC g_dc = nullptr;
static CodeEditor g_ed;                       // the code editor (drawn on the GPU like the rest of the UI)
static bool g_edFocus = false;                // keyboard goes to the editor
static uint64_t g_savedVersion = 0;
static Rect g_codeHeadRect;
static float S = 1;   // DPI scale
static int g_W = 1280, g_H = 800;
// laptops with two GPUs: render on the NVIDIA one, so frames can go straight to its encoder
extern "C" __declspec(dllexport) unsigned long NvOptimusEnablement = 1;

static std::string g_root, g_sketchDir;
static SbApi* A = nullptr;
static PFont F_UI, F_BOLD, F_MONO, F_CODE;
static PImage I_LOGO, I_LOGO_BIG;   // the app icon, sized for the title bar and the empty preview

static std::vector<SketchInfo> g_sketches;
static int g_open = -1;                         // index into g_sketches
static bool g_editorDirty = false, g_crlf = true;
static uint64_t g_fileTime = 0;
static double g_lastWatch = 0;

// running sketch
static HMODULE g_dll = nullptr;
static std::string g_dllPath;
static void (*fnSetup)() = nullptr; static void (*fnDraw)() = nullptr; static void (*fnSeek)(int) = nullptr;
static bool g_loaded = false, g_playing = false;
static int g_frame = 0, g_serial = 1;
static double g_drawMs = 0;
// Built sketches that are not on screen stay loaded, so switching back is instant and never rebuilds.
struct Built {
  HMODULE dll; std::string dllPath; void (*setup)(); void (*draw)(); void (*seek)(int);
  engine::SketchState* state; int frame; double drawMs; uint64_t srcTime;
};
static std::map<std::string, Built> g_cache;              // by sketch folder
static uint64_t g_srcTime = 0;                            // file time of the source the shown build came from
static std::string g_buildFolder; static uint64_t g_buildSrcTime = 0;
// Playback clock: the frame shown at each screen refresh is start + (refresh time - t0) * fps, so motion stays even
// whatever the monitor's refresh rate; skipped-over frames are still drawn (sketches keep sequential state).
static double g_playT0 = 0; static int g_playFrame0 = 0;
static bool g_canvasFresh = false;
enum class AfterBuild { Restart, Keep };
static AfterBuild g_afterBuild = AfterBuild::Restart;
static std::string g_status; static color g_statusCol = C_DIM;

// export
static bool g_exporting = false, g_exportCancel = false;
static int g_exFrame = 0, g_exTotal = 0, g_exStart = 0; static double g_exT0 = 0; static std::string g_exPath;
// the export options screen (format, quality, encoder and length are remembered in export.txt)
static bool g_exDialog = false, g_exNvenc = false;
static int g_optFormat = 0, g_optQuality = 1, g_optEncoder = 0;
static std::string g_optPath;
static int g_exIn = 0, g_exOut = 0, g_exBack = 0;          // selected frames (inclusive); frame to return to on close
static std::string g_exRangeFor;                           // the selection is kept while the sketch and length stay the same
static double g_exRate = 0; static int g_exRateKey = -1;   // fps of the last export, for the time estimate
static double g_toastUntil = 0; static std::string g_toastText, g_toastPath;

// UI
static std::vector<ConsoleLine> g_console; static float g_consoleScroll = 0; static bool g_consoleStick = true;
static float g_sideScroll = 0;
static int g_conFilter = 0;                               // 0 everything, 1 problems, 2 the sketch's own output
static int g_conSelA = -1, g_conSelB = -1;               // selected lines (indices into g_console), anchor and end
static bool g_conFocus = false;                           // Ctrl+C / Ctrl+A go to the console
static int g_conJump = -1;                                // bring this line into view (the first error of a failed build)
static float g_conH = 150;                                // console height in unscaled pixels (drag its top edge)
static float g_zoom = 0, g_panX = 0, g_panY = 0;          // preview: screen pixels per video pixel (0 = fit)
static double g_tlZoom = 1, g_tlStart = 0; static int g_tlFrame = -1;   // timeline zoom and first visible frame
// One line of text with a caret, selection, clipboard and undo (sketch search and rename).
struct TextBox {
  std::wstring t; int c = 0, a = 0; float scroll = 0; const wchar_t* banned = L"";
  std::vector<std::wstring> undo;
  int lo() const { return std::min(c, a); }
  int hi() const { return std::max(c, a); }
  void set(const std::wstring& w) { t = w; a = 0; c = (int) t.size(); scroll = 0; undo.clear(); }   // all selected, ready to type over
  void put(const std::wstring& w) {
    std::wstring in; for (wchar_t ch : w) if (ch >= 32 && ch != 127 && !wcschr(banned, ch)) in += ch;
    in = in.substr(0, std::max(0, 60 - (int) t.size() + hi() - lo()));
    if (in.empty() && lo() == hi()) return;
    undo.push_back(t); if (undo.size() > 100) undo.erase(undo.begin());
    int at = lo(); t.replace(at, hi() - at, in); c = a = at + (int) in.size();
  }
  int word(int i, int d) const {
    auto sep = [&](int k) { return t[k] == L' ' || t[k] == L'_' || t[k] == L'-'; };
    if (d < 0) { while (i > 0 && sep(i - 1)) i--; while (i > 0 && !sep(i - 1)) i--; }
    else { while (i < (int) t.size() && !sep(i)) i++; while (i < (int) t.size() && sep(i)) i++; }
    return i;
  }
  void chr(uint32_t ch) {
    if (ch == 8) { if (lo() == hi() && c > 0) a = c - 1; if (lo() != hi()) put(L""); }
    else if (ch == 127) { if (lo() == hi()) a = word(c, -1); if (lo() != hi()) put(L""); }   // Ctrl+Backspace
    else if (ch >= 32 && ch < 0x10000) put(std::wstring(1, (wchar_t) ch));
  }
  bool key(int k, bool ctrl, bool shift);
};
static int g_rename = -1; static TextBox g_renameBox; static Rect g_renameRect;   // sketch being renamed in the list
// the sketch list: order, search and pins (order, pins and "last opened" are remembered in sidebar.txt)
enum { SORT_NAME, SORT_MODIFIED, SORT_OPENED, SORT_CREATED };
static int g_sort = SORT_NAME; static bool g_sortReverse = false;
static std::set<std::string> g_pins; static std::map<std::string, uint64_t> g_opened;   // by sketch name
static TextBox g_search; static bool g_searchFocus = false; static int g_searchPick = 0;   // picked row while searching with the keyboard
static std::vector<int> g_view;                           // the rows shown, as indices into g_sketches
static bool g_sideReveal = false, g_pickReveal = false; static double g_lastScan = 0;
static bool g_dblclick = false;
static bool g_showCode = true, g_showConsole = true; static float g_codeFrac = 0.42f;
static float g_mx = -1, g_my = -1, g_downX = -1, g_downY = -1; static bool g_mdown = false, g_pressed = false, g_released = false, g_rclick = false;
static float g_wheel = 0;
static enum { DRAG_NONE, DRAG_SEEK, DRAG_SPLIT, DRAG_CON, DRAG_PAN, DRAG_TLBAR, DRAG_IN, DRAG_OUT, DRAG_HEAD, DRAG_QUALITY, DRAG_CONSEL, DRAG_CONBAR, DRAG_TEXT } g_drag = DRAG_NONE;
static std::vector<Rect> g_titleHot;   // interactive rects in the title bar (for hit testing)
static bool g_dirty = true;
static HCURSOR g_cursor = nullptr;

static void render();
// UI actions run after the frame is drawn: a seek draws a sketch frame (switching the draw target to the canvas), and
// dialogs/menus pump messages that would start a second render inside this one.
static std::vector<std::function<void()>> g_later;
static void later(std::function<void()> f) { g_later.push_back(std::move(f)); }
static bool g_inRender = false;
static double nextVblank() {
  DWM_TIMING_INFO ti = {}; ti.cbSize = sizeof(ti);
  static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f);
  double t = now();
  if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod > 0) {
    double per = (double) ti.qpcRefreshPeriod / f.QuadPart, vb = (double) ti.qpcVBlank / f.QuadPart;
    if (vb < t - 1) vb = t;   // stale timing info
    while (vb < t) vb += per;
    return vb;
  }
  return t;
}
static void startPlayClock();
static void runSketch(AfterBuild mode);
static void saveEditor();
static void exportStart();
static void renameCommit();
static void sortMenu(); static void sketchMenu(int i); static void sidebarMenu(); static void previewMenu(); static void zoomMenu();
static void timelineMenu(); static void consoleMenu(int line);
static void clearPreviewState() { g_panX = g_panY = 0; g_tlZoom = 1; g_tlStart = 0; g_tlFrame = -1; }

// ---------------------------------------------------------------- console
static void consoleAdd(const std::string& text, color col, int errLine = 0, int forced = -1) {
  ConKind kind = forced >= 0 ? (ConKind) forced : col == C_RED ? CON_ERROR : col == C_YELLOW ? CON_WARN : col == C_RUN ? CON_OK : col == C_TEXT ? CON_OUTPUT : CON_INFO;
  size_t a = 0;
  while (a <= text.size()) {
    size_t b = text.find('\n', a); if (b == std::string::npos) b = text.size();
    std::string ln = text.substr(a, b - a); if (!ln.empty() && ln.back() == '\r') ln.pop_back();
    if (!(ln.empty() && b == text.size() && a > 0)) {
      // the same line again (a println in draw, say) becomes a counter instead of a flood
      if (!g_console.empty() && kind != CON_RUN && g_console.back().text == ln && g_console.back().kind == kind && g_console.back().errLine == errLine) g_console.back().repeat++;
      else g_console.push_back({ ln, col, errLine, kind, 1 });
    }
    a = b + 1;
  }
  if (g_console.size() > 5000) {
    int drop = (int) g_console.size() - 5000;
    g_console.erase(g_console.begin(), g_console.begin() + drop);
    g_conSelA = g_conSelA < drop ? -1 : g_conSelA - drop; g_conSelB = g_conSelB < drop ? -1 : g_conSelB - drop;
  }
  g_dirty = true;   // a view scrolled up stays where it is
}
static void engineLog(const char* s) { consoleAdd(s, C_TEXT); }
static void setStatus(const std::string& s, color c) { g_status = s; g_statusCol = c; g_dirty = true; }

// ---------------------------------------------------------------- sketches on disk
static void scanSketches() {
  std::string keep = g_open >= 0 && g_open < (int) g_sketches.size() ? g_sketches[g_open].folder : "";
  g_sketches.clear();
  WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(W(g_sketchDir + "*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
      std::string name = U(fd.cFileName), folder = g_sketchDir + name + "\\";
      std::string cpp = folder + name + ".cpp";
      if (!fileExists(cpp)) {
        WIN32_FIND_DATAW f2; HANDLE h2 = FindFirstFileW(W(folder + "*.cpp").c_str(), &f2);
        if (h2 == INVALID_HANDLE_VALUE) continue;
        cpp = folder + U(f2.cFileName); FindClose(h2);
      }
      // modified = the newest of the source and the files right inside data
      uint64_t mod = mtime(cpp);
      WIN32_FIND_DATAW f3; HANDLE h3 = FindFirstFileExW(W(folder + "data\\*").c_str(), FindExInfoBasic, &f3, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
      if (h3 != INVALID_HANDLE_VALUE) {
        do if (!(f3.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) mod = std::max(mod, fileTime(f3.ftLastWriteTime)); while (FindNextFileW(h3, &f3));
        FindClose(h3);
      }
      g_sketches.push_back({ name, folder, cpp, mod, fileTime(fd.ftCreationTime) });
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  std::sort(g_sketches.begin(), g_sketches.end(), [](const SketchInfo& a, const SketchInfo& b) { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
  g_open = -1;
  for (int i = 0; i < (int) g_sketches.size(); i++) if (g_sketches[i].folder == keep) g_open = i;
}

// Sketches added, removed or changed outside the app show up by themselves.
static void autoScan() {
  g_lastScan = now();
  if (g_rename >= 0 || g_exporting || g_mdown) return;
  if (g_open >= 0 && !fileExists(g_sketches[g_open].cpp)) return;   // being moved or replaced: keep what is open
  auto old = g_sketches;
  scanSketches();
  bool same = old.size() == g_sketches.size();
  for (size_t i = 0; same && i < old.size(); i++) same = old[i].name == g_sketches[i].name && old[i].cpp == g_sketches[i].cpp && old[i].modified == g_sketches[i].modified;
  if (!same) g_dirty = true;
}

static bool noSettings() {   // automated tests leave the user's settings alone (SKETCHBOX_TEST=2: a copy with its own folder)
  wchar_t v[8] = L""; return GetEnvironmentVariableW(L"SKETCHBOX_TEST", v, 8) > 0 && wcscmp(v, L"2") != 0;
}
static void saveSidebar() {
  if (noSettings()) return;
  std::string o = "sort\t" + std::to_string(g_sort) + "\t" + std::to_string(g_sortReverse) + "\n";
  for (auto& p : g_pins) o += "pin\t" + p + "\n";
  for (auto& p : g_opened) o += "opened\t" + p.first + "\t" + std::to_string(p.second) + "\n";
  writeFile(g_root + "sidebar.txt", o);
}
static void loadSidebar() {
  std::string s = readFile(g_root + "sidebar.txt");
  for (size_t p = 0; p < s.size();) {
    size_t e = s.find('\n', p); if (e == std::string::npos) e = s.size();
    std::vector<std::string> f; std::string l = s.substr(p, e - p); p = e + 1;
    if (!l.empty() && l.back() == '\r') l.pop_back();
    for (size_t q = 0; q <= l.size();) { size_t t = l.find('\t', q); if (t == std::string::npos) t = l.size(); f.push_back(l.substr(q, t - q)); q = t + 1; }
    if (f[0] == "sort" && f.size() > 2) { g_sort = std::max(0, std::min(3, atoi(f[1].c_str()))); g_sortReverse = f[2] == "1"; }
    else if (f[0] == "pin" && f.size() > 1) g_pins.insert(f[1]);
    else if (f[0] == "opened" && f.size() > 2) g_opened[f[1]] = _strtoui64(f[2].c_str(), nullptr, 10);
  }
}
static uint64_t sortTime(const SketchInfo& s) {
  if (g_sort == SORT_OPENED) { auto it = g_opened.find(s.name); return it == g_opened.end() ? 0 : it->second; }
  return g_sort == SORT_MODIFIED ? s.modified : g_sort == SORT_CREATED ? s.created : 0;
}
static void updateView() {
  auto lower = [](std::wstring w) { if (!w.empty()) CharLowerBuffW(&w[0], (DWORD) w.size()); for (auto& c : w) if (c == L'_' || c == L'-') c = L' '; return w; };
  std::vector<std::wstring> words; std::wstring q = lower(g_search.t);   // every word has to appear, in any order
  for (size_t p = 0; p < q.size();) { size_t e = q.find(L' ', p); if (e == std::wstring::npos) e = q.size(); if (e > p) words.push_back(q.substr(p, e - p)); p = e + 1; }
  g_view.clear();
  for (int i = 0; i < (int) g_sketches.size(); i++) {
    std::wstring n = lower(W(g_sketches[i].name)); bool hit = true;
    for (auto& w : words) hit = hit && n.find(w) != std::wstring::npos;
    if (hit) g_view.push_back(i);
  }
  std::stable_sort(g_view.begin(), g_view.end(), [](int x, int y) {   // g_sketches is in name order already
    bool px = g_pins.count(g_sketches[x].name) > 0, py = g_pins.count(g_sketches[y].name) > 0;
    if (px != py) return px;
    if (g_sort == SORT_NAME) return g_sortReverse ? x > y : x < y;
    uint64_t a = sortTime(g_sketches[x]), b = sortTime(g_sketches[y]);
    return g_sortReverse ? a < b : a > b;   // newest first
  });
  g_searchPick = std::max(0, std::min(g_searchPick, (int) g_view.size() - 1));
}
static void togglePin(const std::string& name) { if (!g_pins.erase(name)) g_pins.insert(name); saveSidebar(); g_dirty = true; }
static std::string fmtAgo(uint64_t t) {
  if (!t) return "";
  uint64_t n = fileTimeNow(); long long m = n > t ? (long long) ((n - t) / 600000000ULL) : 0;
  if (m < 1) return "now";
  if (m < 60) return std::to_string(m) + "m";
  if (m < 60 * 24) return std::to_string(m / 60) + "h";
  if (m < 60 * 24 * 30) return std::to_string(m / 1440) + "d";
  if (m < 60 * 24 * 365) return std::to_string(m / 43200) + "mo";
  return std::to_string(m / 525600) + "y";
}

static const char* TEMPLATE =
  "#include \"sketchbox.h\"\n"
  "\n"
  "PFont font;\n"
  "\n"
  "// Runs once when the sketch starts.\n"
  "void setup() {\n"
  "  size(1920, 1080);      // video size in pixels\n"
  "  frameRate(60);\n"
  "  setLength(10 * 60);    // 10 seconds of video\n"
  "  font = loadFont(\"Segoe UI\");   // an installed font, or a .ttf / .otf in this sketch's data folder\n"
  "}\n"
  "\n"
  "// Runs for every frame. frame() counts 0, 1, 2 ... up to the length.\n"
  "void draw() {\n"
  "  background(17);\n"
  "  float t = frame() / 60.0f;\n"
  "  noStroke();\n"
  "  fill(79, 140, 255);\n"
  "  rect(760 + 500 * sin(t * 2), 440, 400, 200, 24);\n"
  "  fill(255);\n"
  "  textFont(font, 64);\n"
  "  textAlign(CENTER, CENTER);\n"
  "  text(\"Hello, Sketchbox\", width() / 2, 300);\n"
  "}\n";

static void openSketch(int idx, bool run);

static void newSketch() {
  time_t t = time(nullptr); tm lt; localtime_s(&lt, &t);
  char base[64]; strftime(base, sizeof(base), "sketch_%y%m%d", &lt);
  std::string name;
  for (char c = 'a'; c <= 'z'; c++) { name = std::string(base) + c; if (!dirExists(g_sketchDir + name)) break; }
  std::string folder = g_sketchDir + name + "\\";
  CreateDirectoryW(W(folder).c_str(), nullptr);
  CreateDirectoryW(W(folder + "data").c_str(), nullptr);
  writeFile(folder + name + ".cpp", TEMPLATE);
  scanSketches();
  for (int i = 0; i < (int) g_sketches.size(); i++) if (g_sketches[i].name == name) { openSketch(i, true); break; }
  consoleAdd("Made a new sketch: " + folder, C_DIM);
}

// ---------------------------------------------------------------- code editor
static void editorLoad(const std::string& path, bool keepUndo) {
  std::string s = readFile(path);
  g_crlf = s.find("\r\n") != std::string::npos || s.find('\n') == std::string::npos;
  g_ed.setText(s, keepUndo);
  g_savedVersion = g_ed.version(); g_editorDirty = false; g_fileTime = mtime(path);
}

static void saveEditor() {
  if (g_open < 0) return;
  if (!writeFile(g_sketches[g_open].cpp, g_ed.text(g_crlf))) { consoleAdd("Could not save " + g_sketches[g_open].cpp, C_RED); return; }
  g_savedVersion = g_ed.version(); g_editorDirty = false; g_fileTime = mtime(g_sketches[g_open].cpp);
  g_dirty = true;
}

static void editorGoToLine(int line) {
  g_showCode = true; g_edFocus = true; g_searchFocus = false;
  g_ed.goToLine(line);
  g_dirty = true;
}

enum Cmd { CMD_RUN = 1, CMD_SAVE, CMD_EXPORT, CMD_NEW, CMD_STOP };

// ---------------------------------------------------------------- running sketches
static DWORD safeCall(void (*fn)()) { __try { fn(); } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); } return 0; }
static DWORD safeSeek(void (*fn)(int), int f) { __try { fn(f); } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); } return 0; }

static std::string crashText(DWORD code) {
  char b[128];
  if (code == EXCEPTION_ACCESS_VIOLATION) return "the sketch crashed: it read or wrote memory it doesn't own (often an index past the end of a vector, or an empty image).";
  if (code == 0xE06D7363) return "the sketch threw a C++ exception (for example std::out_of_range from .at() or std::stoi on bad text).";
  if (code == EXCEPTION_INT_DIVIDE_BY_ZERO) return "the sketch divided an integer by zero.";
  if (code == EXCEPTION_STACK_OVERFLOW) return "the sketch overflowed the stack (endless recursion?).";
  snprintf(b, sizeof(b), "the sketch crashed (exception 0x%08lX).", code); return b;
}

static void freeDll(HMODULE dll, const std::string& path) {
  FreeLibrary(dll);
  DeleteFileW(W(path).c_str());
  std::string base = path.substr(0, path.size() - 4);
  DeleteFileW(W(base + ".lib").c_str()); DeleteFileW(W(base + ".exp").c_str());
}
static void unloadSketch() {
  if (g_dll) { freeDll(g_dll, g_dllPath); g_dll = nullptr; }
  fnSetup = nullptr; fnDraw = nullptr; fnSeek = nullptr; g_loaded = false; g_playing = false;
}

static void dropCached(const std::string& folder) {
  auto it = g_cache.find(folder); if (it == g_cache.end()) return;
  freeDll(it->second.dll, it->second.dllPath);
  engine::destroySketch(it->second.state);
  g_cache.erase(it);
}
// Put the running sketch of this folder aside (or unload it if it isn't running), leaving the engine fresh.
static void stashCurrent(const std::string& folder) {
  if (g_loaded && g_dll) {
    g_cache[folder] = { g_dll, g_dllPath, fnSetup, fnDraw, fnSeek, engine::stashSketch(), g_frame, g_drawMs, g_srcTime };
    g_dll = nullptr; fnSetup = nullptr; fnDraw = nullptr; fnSeek = nullptr; g_loaded = false; g_playing = false;
  } else { unloadSketch(); engine::resetForSketch(); }
  g_frame = 0;
}
static bool restoreCached(const std::string& folder) {
  auto it = g_cache.find(folder); if (it == g_cache.end()) return false;
  Built b = it->second; g_cache.erase(it);
  g_dll = b.dll; g_dllPath = b.dllPath; fnSetup = b.setup; fnDraw = b.draw; fnSeek = b.seek;
  engine::restoreSketch(b.state);
  g_frame = b.frame; g_drawMs = b.drawMs; g_srcTime = b.srcTime; g_loaded = true; g_playing = false; g_canvasFresh = true;
  return true;
}

static void sketchFailed(DWORD code) {
  consoleAdd("Stopped: " + crashText(code), C_RED);
  setStatus("Crashed", C_RED);
  g_playing = false; g_loaded = false;
  if (g_exporting) g_exportCancel = true;
}

static void startPlayClock() { g_playT0 = nextVblank(); g_playFrame0 = g_frame; }
static void drawFrame(int f) {
  if (!g_loaded) return;
  engine::targetCanvas();
  engine::beginFrame(f);
  double t0 = now();
  DWORD code = safeCall(fnDraw);
  engine::endFrame();
  g_drawMs = (now() - t0) * 1000;
  if (code) { sketchFailed(code); return; }
  g_frame = f; g_canvasFresh = true; g_dirty = true;
}

static void seekTo(int f) {
  if (!g_loaded) return;
  f = std::max(0, std::min(f, engine::length() - 1));
  DWORD code = safeSeek(fnSeek, f);
  if (code) { sketchFailed(code); return; }
  drawFrame(f);
}

static void onBuilt(const builder::Result& r) {
  int errors = 0;
  std::map<int, std::string> diag;
  for (auto& ln : r.lines) {
    int line = 0;
    size_t p = ln.find(".cpp(");
    if (p != std::string::npos) line = atoi(ln.c_str() + p + 5);
    bool isErr = ln.find(": error") != std::string::npos || ln.find("fatal error") != std::string::npos;
    bool isWarn = ln.find(": warning") != std::string::npos;
    if (isErr) {
      errors++;
      size_t m = ln.find(": error"); if (m == std::string::npos) m = ln.find("fatal error");
      if (line > 0 && !diag.count(line) && m != std::string::npos) { std::string msg = ln.substr(m + 2); size_t c = msg.find(": "); diag[line] = c != std::string::npos ? msg.substr(c + 2) : msg; }
    }
    std::string shown = ln;
    size_t slash = ln.find_last_of("\\/", p);   // show "file.cpp(12): error ..." without the folder
    if (p != std::string::npos && slash != std::string::npos) shown = ln.substr(slash + 1);
    consoleAdd(shown, isErr ? C_RED : isWarn ? C_YELLOW : C_DIM, line);
  }
  // the user may have switched to another sketch while this one was building
  std::string cur = g_open >= 0 ? g_sketches[g_open].folder : "";
  bool background = g_buildFolder != cur;
  if (!background) g_ed.setDiagnostics(diag);
  if (!r.ok) {
    char b[96]; snprintf(b, sizeof(b), "Build failed (%d error%s). Click an error to jump to its line.", errors, errors == 1 ? "" : "s");
    consoleAdd(b, C_RED);
    for (int i = (int) g_console.size() - 1; i >= 0 && g_console[i].kind != CON_RUN; i--) if (g_console[i].kind == CON_ERROR && g_console[i].errLine > 0) g_conJump = i;
    g_showConsole = true; setStatus("Build failed", C_RED); return;
  }
  HMODULE m = LoadLibraryW(W(r.dll).c_str());
  if (!m) { consoleAdd("Could not load the built sketch DLL.", C_RED); setStatus("Load failed", C_RED); return; }
  auto ver = (int (*)()) GetProcAddress(m, "sb_version");
  auto bind = (void (*)(SbApi*)) GetProcAddress(m, "sb_bind");
  auto su = (void (*)()) GetProcAddress(m, "sb_setup");
  auto dr = (void (*)()) GetProcAddress(m, "sb_draw");
  auto sk = (void (*)(int)) GetProcAddress(m, "sb_seek");
  if (!ver || !bind || !su || !dr || !sk || ver() != SB_API_VERSION) {
    FreeLibrary(m); consoleAdd("This sketch was built for a different Sketchbox version. Rebuild it (Run).", C_RED); return;
  }
  int keepFrame = g_frame; bool keepPlaying = g_playing;
  if (background) stashCurrent(cur); else unloadSketch();
  dropCached(g_buildFolder);
  g_srcTime = g_buildSrcTime;
  g_dll = m; g_dllPath = r.dll; fnSetup = su; fnDraw = dr; fnSeek = sk;
  bind(engine::api());
  engine::resetForSketch();
  std::string folder = g_buildFolder; std::replace(folder.begin(), folder.end(), '\\', '/');
  engine::setSketchPath(folder);
  engine::targetCanvas(); engine::beginFrame(0);
  double t0 = now();
  DWORD code = safeCall(fnSetup);
  engine::endFrame();
  if (code) {
    consoleAdd("Stopped in setup(): " + crashText(code), C_RED); setStatus("Crashed", C_RED); g_loaded = false;
    if (background) { unloadSketch(); engine::resetForSketch(); restoreCached(cur); }
    return;
  }
  g_loaded = true;
  char b[160]; snprintf(b, sizeof(b), "Built in %.1f s, setup took %.2f s. %dx%d, %s frames at %g fps (%s).", r.seconds, now() - t0, engine::canvasWidth(),
                         engine::canvasHeight(), fmtInt(engine::length()).c_str(), engine::frameRateValue(), fmtTime(engine::length() / engine::frameRateValue()).c_str());
  consoleAdd(b, C_RUN);
  if (background) {   // keep it ready and go back to the sketch on screen
    seekTo(0); stashCurrent(g_buildFolder); restoreCached(cur);
    setStatus(g_loaded ? "Paused" : "", C_DIM);
    return;
  }
  setStatus("Running", C_RUN);
  if (g_afterBuild == AfterBuild::Keep) { seekTo(std::min(keepFrame, engine::length() - 1)); g_playing = keepPlaying; }
  else { seekTo(0); g_playing = true; }
  startPlayClock();
}

static void runSketch(AfterBuild mode) {
  if (g_open < 0) return;
  if (g_exporting) return;
  if (g_editorDirty) saveEditor();
  if (!builder::ready()) {
    std::string p = builder::problem();
    if (!p.empty()) consoleAdd(p, C_RED); else consoleAdd("Still looking for the C++ compiler; the sketch will build in a moment.", C_DIM);
    if (p.empty()) { g_afterBuild = mode; setStatus("Waiting for compiler", C_YELLOW); }
    return;
  }
  if (builder::busy()) { consoleAdd("Another build is still running.", C_DIM); return; }
  g_afterBuild = mode;
  g_buildFolder = g_sketches[g_open].folder; g_buildSrcTime = mtime(g_sketches[g_open].cpp);
  {
    time_t tt = time(nullptr); tm lt; localtime_s(&lt, &tt); char when[16]; strftime(when, sizeof(when), "%H:%M:%S", &lt);
    consoleAdd(std::string(mode == AfterBuild::Keep ? "Rebuild  " : "Run  ") + g_sketches[g_open].name + "  \xC2\xB7  " + when, C_DIM, 0, CON_RUN);
    g_consoleStick = true;
  }
  builder::start(g_sketches[g_open].cpp, g_sketches[g_open].folder + ".build\\", g_serial++);
  setStatus("Building", C_YELLOW);
}

static void openSketch(int idx, bool run) {
  if (idx < 0 || idx >= (int) g_sketches.size()) return;
  if (g_exporting) return;
  if (g_editorDirty && g_open >= 0) saveEditor();
  if (g_open >= 0 && g_open != idx) stashCurrent(g_sketches[g_open].folder);
  g_open = idx; clearPreviewState(); g_sideReveal = true;
  g_opened[g_sketches[idx].name] = fileTimeNow(); saveSidebar();
  editorLoad(g_sketches[idx].cpp, false);
  g_ed.setDiagnostics({});
  SetWindowTextW(g_wnd, W("Sketchbox - " + g_sketches[idx].name).c_str());
  setStatus("", C_DIM);
  if (restoreCached(g_sketches[idx].folder)) {
    setStatus("Paused", C_DIM);
    if (mtime(g_sketches[idx].cpp) != g_srcTime) consoleAdd(g_sketches[idx].name + " changed since it was built. Press Run (Ctrl+R) to rebuild it.", C_YELLOW);
  } else if (run) runSketch(AfterBuild::Restart);
  g_dirty = true;
}

// ---------------------------------------------------------------- export
static std::string g_exportPathOverride;
static const int QUALITY[3] = { 16, 19, 23 };

static void saveOptions() {
  if (GetEnvironmentVariableW(L"SKETCHBOX_TEST", nullptr, 0) > 0) return;
  writeFile(g_root + "export.txt", std::to_string(g_optFormat) + " " + std::to_string(g_optQuality) + " " + std::to_string(g_optEncoder));
}
static void loadOptions() {
  int f = 0, q = 1, e = 0;
  if (sscanf_s(readFile(g_root + "export.txt").c_str(), "%d %d %d", &f, &q, &e) == 3 && f >= 0 && f < 2 && q >= 0 && q < 3 && e >= 0 && e < 3) { g_optFormat = f; g_optQuality = q; g_optEncoder = e; }
}

static void exportBegin(const std::string& path, int start, int count) {
  int w = engine::canvasWidth(), h = engine::canvasHeight();
  if (w % 2 || h % 2) { consoleAdd("Video size must be even (for example 1920x1080).", C_RED); return; }
  exporter::Options o; o.output = path; o.fps = engine::frameRateValue();
  o.hevc = g_optFormat == 0; o.quality = QUALITY[g_optQuality]; o.encoder = (exporter::Encoder) g_optEncoder;
  std::string err;
  if (!exporter::start(w, h, o, err)) { consoleAdd("Export failed to start: " + err, C_RED); setStatus("Export failed", C_RED); return; }
  g_exPath = path; g_exStart = start;
  g_exporting = true; g_exportCancel = false; g_playing = false;
  g_exTotal = count; g_exFrame = 0; g_exT0 = now();
  DWORD code = safeSeek(fnSeek, start);
  if (code) sketchFailed(code);
  setStatus("Exporting", C_ACCENT);
  glSetSwapInterval(0);
  g_dirty = true;
}


// Ctrl+E / the Export button: open the export screen
static void exportStart() {
  if (g_exporting || g_open < 0 || g_exDialog) return;
  if (!g_loaded) { consoleAdd("Run the sketch first (it has to build before it can export).", C_YELLOW); return; }
  if (!g_exportPathOverride.empty()) { exportBegin(g_exportPathOverride, 0, engine::length()); return; }
  int total = engine::length();
  std::string key = g_sketches[g_open].folder + "|" + std::to_string(total);
  if (key != g_exRangeFor) { g_exRangeFor = key; g_exIn = 0; g_exOut = total - 1; }
  g_optPath = g_sketches[g_open].folder + g_sketches[g_open].name + ".mp4";
  g_exNvenc = exporter::hasNvenc();
  g_exBack = g_frame;
  g_exDialog = true; g_playing = false; g_edFocus = false; g_toastUntil = 0; g_dirty = true;
}

static void exportClose() {
  if (!g_exDialog) return;
  g_exDialog = false; g_playing = false;
  seekTo(g_exBack);
  g_dirty = true;
}

static void exportConfirm() {
  if (!g_exDialog || !g_loaded) return;
  g_exDialog = false; g_playing = false; saveOptions();
  exportBegin(g_optPath, g_exIn, g_exOut - g_exIn + 1);
}

// the preview on the export screen
static void dlgSeek(int f) { g_playing = false; seekTo(f); g_dirty = true; }
static void dlgPlay() {
  if (g_playing) { g_playing = false; g_dirty = true; return; }
  if (g_frame < g_exIn || g_frame >= g_exOut) seekTo(g_exIn);
  g_playing = true; startPlayClock();
}
static void dlgSetIn(int f) { g_exIn = f; if (g_exOut < f) g_exOut = engine::length() - 1; g_dirty = true; }
static void dlgSetOut(int f) { g_exOut = f; if (g_exIn > f) g_exIn = 0; g_dirty = true; }

static void exportBrowse() {
  wchar_t file[MAX_PATH] = {};
  wcsncpy_s(file, W(g_optPath).c_str(), _TRUNCATE);
  OPENFILENAMEW of = {}; of.lStructSize = sizeof(of); of.hwndOwner = g_wnd;
  of.lpstrFilter = L"MP4 video\0*.mp4\0"; of.lpstrFile = file; of.nMaxFile = MAX_PATH;
  of.lpstrDefExt = L"mp4"; of.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR; of.lpstrTitle = L"Export to";
  if (GetSaveFileNameW(&of)) g_optPath = U(file);
  g_dirty = true;
}

static int rateKey() { return (g_optEncoder * 2 + (g_optEncoder == 0 && g_exNvenc ? g_optFormat : 1)) * 100000 + engine::canvasHeight(); }

static void exportStep() {
  double until = now() + 0.033;
  while (g_exporting && !g_exportCancel && g_exFrame < g_exTotal && now() < until) {
    drawFrame(g_exStart + g_exFrame);
    if (!g_loaded) break;
    exporter::pushFrame();
    g_exFrame++;
  }
  if (g_exportCancel || g_exFrame >= g_exTotal || !g_loaded) {
    std::string err;
    bool ok = exporter::finish(err);
    g_exporting = false;
    glSetSwapInterval(1);
    double secs = now() - g_exT0;
    if (g_exportCancel || !g_loaded) {
      DeleteFileW(W(g_exPath).c_str());
      consoleAdd("Export cancelled.", C_YELLOW); setStatus(g_loaded ? "Running" : "Stopped", g_loaded ? C_RUN : C_RED);
    } else if (!ok) {
      consoleAdd("Export failed: " + err, C_RED); setStatus("Export failed", C_RED);
    } else {
      char b[256]; snprintf(b, sizeof(b), "Exported %s frames in %s (%.0f fps, %.1fx real time): ", fmtInt(g_exTotal).c_str(), fmtClock(secs).c_str(),
                             g_exTotal / secs, (g_exTotal / engine::frameRateValue()) / secs);
      consoleAdd(b + g_exPath, C_RUN); setStatus("Exported", C_RUN);
      if (secs > 0.5) { g_exRate = g_exTotal / secs; g_exRateKey = rateKey(); }
      char t[160]; snprintf(t, sizeof(t), "Exported in %s  \xC2\xB7  %.0f fps  \xC2\xB7  %.1fx real time", fmtClock(secs).c_str(), g_exTotal / secs, (g_exTotal / engine::frameRateValue()) / secs);
      g_toastText = t; g_toastPath = g_exPath; g_toastUntil = now() + 12;
    }
    g_dirty = true;
  }
}

// ---------------------------------------------------------------- immediate-mode UI
static bool hovered(const Rect& r) { return r.in(g_mx, g_my) && g_drag == DRAG_NONE; }
static bool clicked(const Rect& r) { return g_released && r.in(g_mx, g_my) && r.in(g_downX, g_downY); }
static void fillRect(const Rect& r, color c, float rad = 0) { A->noStroke(); A->fill(c); A->rect(r.x, r.y, r.w, r.h, rad, rad, rad, rad); }
static void label(const std::string& s, float x, float y, color c, PFont f, float size, int ah = LEFT, int av = CENTER) {
  A->fill(c); A->textFont(f, size * S); A->textAlign(ah, av); A->text(s.c_str(), x, y);
}
static float textW(const std::string& s, PFont f, float size) { A->textFont(f, size * S); return A->textWidth(s.c_str()); }

// draws a button; returns true when clicked
static bool button(const Rect& r, const std::string& text, color bg, color fg, float rad = 6, bool enabled = true) {
  bool h = enabled && hovered(r);
  if (bg >> 24) fillRect(r, bg, rad * S);
  if (h) fillRect(r, (g_mdown && r.in(g_downX, g_downY)) ? C_PRESS : C_HOVER, rad * S);
  if (!text.empty()) label(text, r.x + r.w / 2, r.y + r.h / 2, enabled ? fg : C_FAINT, F_BOLD, 13, CENTER, CENTER);
  if (h) g_cursor = LoadCursor(nullptr, IDC_HAND);
  return enabled && clicked(r);
}
static void iconPlay(float cx, float cy, float s, color c) { A->noStroke(); A->fill(c); A->triangle(cx - s * 0.4f, cy - s * 0.5f, cx - s * 0.4f, cy + s * 0.5f, cx + s * 0.5f, cy); }
static void iconPause(float cx, float cy, float s, color c) { fillRect({ cx - s * 0.42f, cy - s * 0.5f, s * 0.3f, s }, c, 1.5f * S); fillRect({ cx + s * 0.12f, cy - s * 0.5f, s * 0.3f, s }, c, 1.5f * S); }
static void iconStop(float cx, float cy, float s, color c) { fillRect({ cx - s * 0.42f, cy - s * 0.42f, s * 0.84f, s * 0.84f }, c, 2 * S); }

// ---------------------------------------------------------------- right-click menus
struct MenuItem { const wchar_t* text; std::function<void()> act; bool enabled = true; bool checked = false; };   // text nullptr = separator
static void popupMenu(std::vector<MenuItem> items) {
  HMENU m = CreatePopupMenu();
  for (int i = 0; i < (int) items.size(); i++) {
    if (!items[i].text) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    else AppendMenuW(m, MF_STRING | (items[i].enabled ? 0 : MF_GRAYED) | (items[i].checked ? MF_CHECKED : 0), i + 1, items[i].text);
  }
  POINT pt = { (LONG) g_mx, (LONG) g_my }; ClientToScreen(g_wnd, &pt);
  int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
  DestroyMenu(m);
  if (c > 0 && items[c - 1].act) items[c - 1].act();
  g_dirty = true;
}
static void copyText(const std::string& s) {
  std::wstring w = W(s);
  if (!OpenClipboard(g_wnd)) return;
  EmptyClipboard();
  HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
  if (g) { memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); }
  CloseClipboard();
}
static std::wstring pasteText() {
  std::wstring w;
  if (!OpenClipboard(g_wnd)) return w;
  if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) if (const wchar_t* p = (const wchar_t*) GlobalLock(h)) { w = p; GlobalUnlock(h); }
  CloseClipboard(); return w;
}
bool TextBox::key(int k, bool ctrl, bool shift) {
  int n = (int) t.size();
  auto go = [&](int to) { c = std::max(0, std::min(n, to)); if (!shift) a = c; };
  bool sel = lo() != hi();
  switch (k) {
    case VK_LEFT: if (sel && !shift && !ctrl) go(lo()); else go(ctrl ? word(c, -1) : c - 1); return true;
    case VK_RIGHT: if (sel && !shift && !ctrl) go(hi()); else go(ctrl ? word(c, 1) : c + 1); return true;
    case VK_HOME: go(0); return true;
    case VK_END: go(n); return true;
    case VK_DELETE: if (!sel) a = ctrl ? word(c, 1) : std::min(n, c + 1); if (lo() != hi()) put(L""); return true;
  }
  if (!ctrl) return false;
  switch (k) {
    case 'A': a = 0; c = n; return true;
    case 'C': case 'X': if (sel) { copyText(U(t.substr(lo(), hi() - lo()))); if (k == 'X') put(L""); } return true;
    case 'V': { std::wstring w = pasteText(); if (!w.empty()) put(w); return true; }
    case 'Z': if (!undo.empty()) { t = undo.back(); undo.pop_back(); c = a = (int) t.size(); } return true;
  }
  return false;
}
static void shellOpen(const std::string& p) { ShellExecuteW(nullptr, L"open", W(p).c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
static std::string noSlash(std::string p) { while (!p.empty() && p.back() == '\\') p.pop_back(); return p; }
static bool shellFileOp(UINT func, const std::string& from, const std::string& to, FILEOP_FLAGS flags) {
  std::wstring f = W(noSlash(from)), t = W(noSlash(to)); f.push_back(L'\0'); t.push_back(L'\0');   // double-terminated
  SHFILEOPSTRUCTW op = {}; op.hwnd = g_wnd; op.wFunc = func; op.pFrom = f.c_str(); if (func != FO_DELETE) op.pTo = t.c_str(); op.fFlags = flags;
  return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}
static std::string stemOf(const std::string& path) {
  std::string n = path.substr(path.find_last_of("\\/") + 1); size_t d = n.rfind('.'); return d == std::string::npos ? n : n.substr(0, d);
}

static void renameStart(int i) {
  // the row has to be in the list to be renamed
  if (!g_search.t.empty()) { updateView(); if (std::find(g_view.begin(), g_view.end(), i) == g_view.end()) g_search.set(L""); }
  if (i == g_open) g_sideReveal = true;
  g_rename = i; g_renameBox.banned = L"\\/:*?\"<>|"; g_renameBox.set(W(g_sketches[i].name)); g_edFocus = g_searchFocus = false; SetFocus(g_wnd); g_dirty = true; }
static void renameCommit() {
  int i = g_rename; g_rename = -1; g_dirty = true;
  if (i < 0 || i >= (int) g_sketches.size() || g_exporting) return;
  std::string name = U(g_renameBox.t);
  while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
  SketchInfo s = g_sketches[i];
  if (name.empty() || name == s.name) return;
  if (builder::busy() && g_buildFolder == s.folder) { consoleAdd("Wait for the build to finish before renaming.", C_YELLOW); return; }
  std::string folder = g_sketchDir + name + "\\";
  if (_stricmp(name.c_str(), s.name.c_str()) != 0 && dirExists(folder)) { consoleAdd("A sketch called " + name + " already exists.", C_RED); return; }
  bool wasOpen = i == g_open;
  if (wasOpen) { if (g_editorDirty) saveEditor(); unloadSketch(); engine::resetForSketch(); }
  dropCached(s.folder);   // its DLL lives inside the folder
  if (!MoveFileW(W(noSlash(s.folder)).c_str(), W(noSlash(folder)).c_str())) { consoleAdd("Could not rename " + s.name + " (is the folder open somewhere else?).", C_RED); return; }
  if (stemOf(s.cpp) == s.name) MoveFileW(W(folder + s.name + ".cpp").c_str(), W(folder + name + ".cpp").c_str());
  if (g_pins.erase(s.name)) g_pins.insert(name);
  { auto it = g_opened.find(s.name); if (it != g_opened.end()) { uint64_t t = it->second; g_opened.erase(it); g_opened[name] = t; } }
  saveSidebar();
  if (wasOpen) g_open = -1;
  scanSketches();
  if (wasOpen) for (int k = 0; k < (int) g_sketches.size(); k++) if (g_sketches[k].name == name) { openSketch(k, false); break; }
  consoleAdd("Renamed " + s.name + " to " + name + ".", C_DIM);
}
static void duplicateSketch(int i) {
  SketchInfo s = g_sketches[i];
  if (i == g_open && g_editorDirty) saveEditor();
  std::string name = s.name + "_copy"; for (int k = 2; dirExists(g_sketchDir + name); k++) name = s.name + "_copy" + std::to_string(k);
  std::string folder = g_sketchDir + name + "\\";
  if (!shellFileOp(FO_COPY, s.folder, folder, FOF_NOCONFIRMMKDIR)) { consoleAdd("Could not duplicate " + s.name + ".", C_RED); return; }
  if (stemOf(s.cpp) == s.name) MoveFileW(W(folder + s.name + ".cpp").c_str(), W(folder + name + ".cpp").c_str());
  scanSketches();
  for (int k = 0; k < (int) g_sketches.size(); k++) if (g_sketches[k].name == name) { openSketch(k, false); break; }
  consoleAdd("Duplicated " + s.name + " as " + name + ".", C_DIM);
}
static void deleteSketch(int i) {
  SketchInfo s = g_sketches[i];
  if (g_exporting || (builder::busy() && g_buildFolder == s.folder)) return;
  std::wstring q = L"Move the sketch \"" + W(s.name) + L"\" and everything in its folder to the Recycle Bin?";
  if (MessageBoxW(g_wnd, q.c_str(), L"Delete sketch", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
  bool wasOpen = i == g_open;
  if (wasOpen) { unloadSketch(); engine::resetForSketch(); }
  dropCached(s.folder);
  // FOF_WANTNUKEWARNING: ask again if it is too big for the Recycle Bin
  if (!shellFileOp(FO_DELETE, s.folder, "", FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING)) { consoleAdd("Could not delete " + s.name + ".", C_RED); }
  if (wasOpen) { g_open = -1; g_ed.setText("", false); g_ed.setDiagnostics({}); g_savedVersion = g_ed.version(); g_editorDirty = false; setStatus("", C_DIM); }
  scanSketches();
  if (!dirExists(s.folder)) { g_pins.erase(s.name); g_opened.erase(s.name); saveSidebar(); }
  updateView();
  if (wasOpen && !g_sketches.empty()) openSketch(g_view.empty() ? 0 : g_view[0], false);
  if (!dirExists(s.folder)) consoleAdd("Moved " + s.name + " to the Recycle Bin.", C_DIM);
}
static void sketchMenu(int i) {
  if (i < 0 || i >= (int) g_sketches.size()) return;
  SketchInfo s = g_sketches[i];
  bool open = i == g_open, built = open ? g_loaded : g_cache.count(s.folder) > 0, idle = !g_exporting;
  popupMenu({
    { L"Open", [i] { openSketch(i, false); }, idle && !open },
    { built ? L"Rebuild and run\tCtrl+R" : L"Build and run\tCtrl+R", [i] { openSketch(i, false); runSketch(AfterBuild::Restart); }, idle },
    { L"Unload", [i, s] { if (i == g_open) { unloadSketch(); setStatus("Stopped", C_DIM); } else dropCached(s.folder); }, idle && built },
    { nullptr },
    { g_pins.count(s.name) ? L"Unpin" : L"Pin to top", [s] { togglePin(s.name); } },
    { L"Rename\tF2", [i] { renameStart(i); }, idle },
    { L"Duplicate", [i] { duplicateSketch(i); }, idle },
    { L"Delete...", [i] { deleteSketch(i); }, idle },
    { nullptr },
    { L"Show in Explorer", [s] { shellOpen(s.folder); } },
    { L"Open .cpp in default editor", [s] { shellOpen(s.cpp); } },
    { L"Copy path", [s] { copyText(s.cpp); } },
  });
}
static void setSort(int s) { g_sort = s; g_sideScroll = 0; g_sideReveal = true; saveSidebar(); g_dirty = true; }
static std::vector<MenuItem> sortItems() {
  return {
    { L"Sort by name", [] { setSort(SORT_NAME); }, true, g_sort == SORT_NAME },
    { L"Sort by date modified", [] { setSort(SORT_MODIFIED); }, true, g_sort == SORT_MODIFIED },
    { L"Sort by last opened", [] { setSort(SORT_OPENED); }, true, g_sort == SORT_OPENED },
    { L"Sort by date created", [] { setSort(SORT_CREATED); }, true, g_sort == SORT_CREATED },
    { nullptr },
    { L"Reverse order", [] { g_sortReverse = !g_sortReverse; setSort(g_sort); }, true, g_sortReverse },
  };
}
static void sortMenu() { popupMenu(sortItems()); }
static void searchStart() {
  if (g_exDialog) return;
  if (g_rename >= 0) renameCommit();
  g_searchFocus = true; g_edFocus = false; g_conFocus = false; g_searchPick = 0; g_search.a = 0; g_search.c = (int) g_search.t.size(); g_dirty = true;
}
static void searchMenu() {
  bool sel = g_search.lo() != g_search.hi();
  popupMenu({
    { L"Cut\tCtrl+X", [] { g_search.key('X', true, false); }, sel }, { L"Copy\tCtrl+C", [] { g_search.key('C', true, false); }, sel },
    { L"Paste\tCtrl+V", [] { g_search.key('V', true, false); g_searchPick = 0; }, IsClipboardFormatAvailable(CF_UNICODETEXT) != 0 },
    { L"Select all\tCtrl+A", [] { g_search.key('A', true, false); }, !g_search.t.empty() },
  });
}
// the sketch above or below the open one, in the order shown
static void stepSketch(int d) {
  updateView(); if (g_view.empty() || g_exporting) return;
  int n = (int) g_view.size(), at = -1;
  for (int i = 0; i < n; i++) if (g_view[i] == g_open) at = i;
  openSketch(g_view[at < 0 ? 0 : (at + d + n) % n], false);
}
static void sidebarMenu() {
  std::vector<MenuItem> m = {
    { L"New sketch\tCtrl+N", [] { newSketch(); }, !g_exporting },
    { L"Find a sketch\tCtrl+P", [] { searchStart(); } },
    { nullptr },
  };
  for (auto& s : sortItems()) m.push_back(s);
  m.push_back({ nullptr });
  m.push_back({ L"Refresh list", [] { scanSketches(); }, !g_exporting });
  m.push_back({ L"Open sketches folder", [] { shellOpen(g_sketchDir); } });
  popupMenu(m);
}
static void togglePlay() {
  if (!g_loaded || g_exporting) return;
  if (g_frame >= engine::length() - 1 && !g_playing) seekTo(0);
  g_playing = !g_playing; startPlayClock();
}
static void setZoom(float z) { g_zoom = z; g_panX = g_panY = 0; g_dirty = true; }
static std::vector<MenuItem> zoomItems() {
  auto at = [](float z) { return std::fabs(g_zoom - z) < 0.001f; };
  return {
    { L"Fit\tCtrl+0", [] { setZoom(0); }, true, at(0) }, { L"25%", [] { setZoom(0.25f); }, true, at(0.25f) },
    { L"50%", [] { setZoom(0.5f); }, true, at(0.5f) }, { L"75%", [] { setZoom(0.75f); }, true, at(0.75f) },
    { L"100%\tCtrl+1", [] { setZoom(1); }, true, at(1) }, { L"150%", [] { setZoom(1.5f); }, true, at(1.5f) },
    { L"200%", [] { setZoom(2); }, true, at(2) }, { L"400%", [] { setZoom(4); }, true, at(4) },
  };
}
static void zoomMenu() { popupMenu(zoomItems()); }
static void previewMenu() {
  std::vector<MenuItem> m = { { g_playing ? L"Pause\tSpace" : L"Play\tSpace", [] { togglePlay(); }, !g_exporting }, { nullptr } };
  for (auto& z : zoomItems()) m.push_back(z);
  m.push_back({ nullptr });
  m.push_back({ L"Export video...\tCtrl+E", [] { exportStart(); }, !g_exporting });
  m.push_back({ L"Show sketch folder", [] { if (g_open >= 0) shellOpen(g_sketches[g_open].folder); }, g_open >= 0 });
  popupMenu(m);
}
static void timelineMenu() {
  popupMenu({
    { L"Go to start\tHome", [] { g_playing = false; seekTo(0); } },
    { L"Go to end\tEnd", [] { g_playing = false; seekTo(engine::length() - 1); } },
    { L"Reset timeline zoom", [] { g_tlZoom = 1; g_tlStart = 0; }, g_tlZoom > 1.001 },
    { nullptr },
    { L"Copy time", [] { copyText(fmtTime(g_frame / engine::frameRateValue())); } },
    { L"Copy frame number", [] { copyText(std::to_string(g_frame)); } },
  });
}
static bool conShown(const ConsoleLine& c) {
  return g_conFilter == 0 ? true : g_conFilter == 1 ? (c.kind == CON_ERROR || c.kind == CON_WARN) : c.kind == CON_OUTPUT;
}
static void conClear() { g_console.clear(); g_consoleScroll = 0; g_consoleStick = true; g_conSelA = g_conSelB = -1; g_conJump = -1; g_dirty = true; }
// the selected lines, or everything the current filter shows
static void conCopy() {
  int lo = std::min(g_conSelA, g_conSelB), hi = std::max(g_conSelA, g_conSelB);
  std::string all;
  for (int i = 0; i < (int) g_console.size(); i++)
    if (conShown(g_console[i]) && (g_conSelA < 0 || (i >= lo && i <= hi))) all += g_console[i].text + (g_console[i].repeat > 1 ? "  (x" + std::to_string(g_console[i].repeat) + ")" : "") + "\r\n";
  if (!all.empty()) copyText(all);
}
static void conSelectAll() { g_conSelA = 0; g_conSelB = (int) g_console.size() - 1; g_dirty = true; }
static void consoleMenu(int line) {
  bool on = line >= 0 && line < (int) g_console.size();
  if (on && !(line >= std::min(g_conSelA, g_conSelB) && line <= std::max(g_conSelA, g_conSelB))) g_conSelA = g_conSelB = line;
  int err = on ? g_console[line].errLine : 0;
  popupMenu({
    { L"Go to this line in the code", [err] { editorGoToLine(err); }, err > 0 },
    { L"Copy\tCtrl+C", [] { conCopy(); }, !g_console.empty() },
    { L"Select all\tCtrl+A", [] { conSelectAll(); }, !g_console.empty() },
    { nullptr },
    { L"Clear console", [] { conClear(); }, !g_console.empty() },
  });
}
static void editorMenu() {
  if (g_open < 0) return;
  g_edFocus = true;
  bool sel = g_ed.hasSelection(), clip = IsClipboardFormatAvailable(CF_UNICODETEXT) != 0;
  auto key = [](int vk, bool shift) { return [vk, shift] { g_ed.key(vk, true, shift, false); }; };
  if (g_ed.findFocused()) {   // right click in the find box
    popupMenu({
      { L"Undo\tCtrl+Z", key('Z', false) }, { L"Redo\tCtrl+Y", key('Y', false) }, { nullptr },
      { L"Cut\tCtrl+X", key('X', false), sel }, { L"Copy\tCtrl+C", key('C', false), sel }, { L"Paste\tCtrl+V", key('V', false), clip },
      { L"Select all\tCtrl+A", key('A', false), !g_ed.findText().empty() },
    });
    return;
  }
  float x = g_mx, y = g_my;
  popupMenu({
    { L"Undo\tCtrl+Z", key('Z', false) }, { L"Redo\tCtrl+Y", key('Y', false) }, { nullptr },
    { L"Cut\tCtrl+X", key('X', false), sel }, { L"Copy\tCtrl+C", key('C', false), sel }, { L"Paste\tCtrl+V", key('V', false), clip },
    { L"Select all\tCtrl+A", key('A', false) }, { nullptr },
    { L"Go to definition\tCtrl+click", [x, y] { g_ed.mouseDown(x, y, false, true); g_ed.mouseUp(); } },
    { L"Find\tCtrl+F", key('F', false) },
    { L"Toggle comment\tCtrl+/", key(VK_OEM_2, false) },
    { L"Duplicate line\tCtrl+D", key('D', false) },
    { L"Delete line\tCtrl+Shift+K", key('K', true) }, { nullptr },
    { L"Save\tCtrl+S", [] { saveEditor(); if (g_loaded) runSketch(AfterBuild::Keep); }, g_editorDirty },
    { L"Run\tCtrl+R", [] { runSketch(AfterBuild::Restart); }, !g_exporting },
  });
}

static void drawTitleBar(float titleH) {
  g_titleHot.clear();
  fillRect({ 0, 0, (float) g_W, titleH }, C_TITLE);
  // logo + names
  float x = 14 * S, cy = titleH / 2;
  if (I_LOGO.ok()) A->image(I_LOGO, std::round(x - 2 * S), std::round(cy - I_LOGO.height / 2.f));
  x += 30 * S;
  label("Sketchbox", x, cy, C_TEXT, F_BOLD, 14, LEFT, CENTER); x += textW("Sketchbox", F_BOLD, 14) + 10 * S;
  if (g_open >= 0) {
    label("/", x, cy, C_FAINT, F_UI, 14, LEFT, CENTER); x += 12 * S;
    std::string nm = g_sketches[g_open].name + (g_editorDirty ? "  \xE2\x97\x8F" : "");
    label(nm, x, cy, C_DIM, F_UI, 14, LEFT, CENTER); x += textW(nm, F_UI, 14) + 18 * S;
  }
  // Run / Stop
  float bh = 28 * S, by = cy - bh / 2;
  Rect run = { x, by, 78 * S, bh };
  g_titleHot.push_back(run);
  bool canRun = g_open >= 0 && !g_exporting;
  if (button(run, "", canRun ? C_RUN : C_PANEL2, 0xFFFFFFFF, 6, canRun)) later([] { runSketch(AfterBuild::Restart); });
  iconPlay(run.x + 18 * S, cy, 11 * S, canRun ? 0xFF0E2A14 : C_FAINT);
  label("Run", run.x + 30 * S, cy, canRun ? 0xFF0E2A14 : C_FAINT, F_BOLD, 13, LEFT, CENTER);
  Rect stop = { run.r() + 6 * S, by, bh, bh };
  g_titleHot.push_back(stop);
  if (button(stop, "", C_PANEL2, C_TEXT, 6, g_loaded && !g_exporting)) later([] { unloadSketch(); setStatus("Stopped", C_DIM); consoleAdd("Stopped.", C_DIM); });
  iconStop(stop.x + bh / 2, cy, 10 * S, g_loaded && !g_exporting ? C_TEXT : C_FAINT);
  x = stop.r() + 14 * S;
  if (!g_status.empty()) {
    if (builder::busy()) {   // little spinner
      float a = (float) fmod(now() * 6, 6.2831853);
      A->noStroke(); A->fill(C_YELLOW);
      for (int i = 0; i < 3; i++) { float t = a + i * 0.5f; A->ellipse(x + 6 * S + cosf(t) * 5 * S, cy + sinf(t) * 5 * S, 3.5f * S, 3.5f * S); }
      x += 18 * S;
    } else { A->noStroke(); A->fill(g_statusCol); A->ellipse(x + 4 * S, cy, 7 * S, 7 * S); x += 14 * S; }
    label(g_status, x, cy, g_statusCol, F_UI, 13, LEFT, CENTER);
  }
  // right side: window buttons, export, code toggle
  float wb = 46 * S;
  Rect cls = { g_W - wb, 0, wb, titleH }, mx = { g_W - 2 * wb, 0, wb, titleH }, mn = { g_W - 3 * wb, 0, wb, titleH };
  for (Rect* r : { &cls, &mx, &mn }) g_titleHot.push_back(*r);
  bool hc = hovered(cls);
  if (hc) fillRect(cls, 0xFFC42B1C);
  if (hovered(mx)) fillRect(mx, C_HOVER);
  if (hovered(mn)) fillRect(mn, C_HOVER);
  A->stroke(hc ? 0xFFFFFFFF : C_TEXT); A->strokeWeight(1 * S); A->noFill();
  float s5 = 5 * S;
  A->line(cls.x + wb / 2 - s5, cy - s5, cls.x + wb / 2 + s5, cy + s5); A->line(cls.x + wb / 2 + s5, cy - s5, cls.x + wb / 2 - s5, cy + s5);
  if (IsZoomed(g_wnd)) { A->rect(mx.x + wb / 2 - s5 + 2 * S, cy - s5, 8 * S, 8 * S, 1, 1, 1, 1); A->rect(mx.x + wb / 2 - s5, cy - s5 + 2 * S, 8 * S, 8 * S, 1, 1, 1, 1); }
  else A->rect(mx.x + wb / 2 - s5, cy - s5, 10 * S, 10 * S, 1, 1, 1, 1);
  A->line(mn.x + wb / 2 - s5, cy + 0.5f, mn.x + wb / 2 + s5, cy + 0.5f);
  A->noStroke();
  if (clicked(cls)) PostMessageW(g_wnd, WM_CLOSE, 0, 0);
  if (clicked(mx)) later([] { ShowWindow(g_wnd, IsZoomed(g_wnd) ? SW_RESTORE : SW_MAXIMIZE); });
  if (clicked(mn)) later([] { ShowWindow(g_wnd, SW_MINIMIZE); });

  Rect ex = { mn.x - 12 * S - 112 * S, by, 112 * S, bh };
  g_titleHot.push_back(ex);
  if (g_exporting) {
    float p = g_exTotal ? (float) g_exFrame / g_exTotal : 0;
    fillRect(ex, C_PANEL2, 6 * S);
    fillRect({ ex.x, ex.y, ex.w * p, ex.h }, 0xFF2D5BB5, 6 * S);
    char b[48]; snprintf(b, sizeof(b), "Exporting %d%%", (int) (p * 100));
    label(b, ex.x + ex.w / 2, cy, 0xFFFFFFFF, F_BOLD, 13, CENTER, CENTER);
  } else {
    bool can = g_loaded;
    if (button(ex, "", can ? C_ACCENT : C_PANEL2, 0xFFFFFFFF, 6, can)) later([] { exportStart(); });
    // a small "download" arrow
    float ax = ex.x + 20 * S; color ic = can ? 0xFFFFFFFF : C_FAINT;
    A->stroke(ic); A->strokeWeight(1.6f * S); A->line(ax, cy - 6 * S, ax, cy + 3 * S); A->line(ax - 4 * S, cy - 1 * S, ax, cy + 3 * S); A->line(ax + 4 * S, cy - 1 * S, ax, cy + 3 * S);
    A->line(ax - 6 * S, cy + 7 * S, ax + 6 * S, cy + 7 * S); A->noStroke();
    label("Export video", ex.x + 32 * S, cy, ic, F_BOLD, 13, LEFT, CENTER);
  }
  Rect code = { ex.x - 8 * S - 70 * S, by, 70 * S, bh };
  g_titleHot.push_back(code);
  if (button(code, "", g_showCode ? C_PANEL2 : 0, C_TEXT)) { g_showCode = !g_showCode; }
  label("</>  Code", code.x + code.w / 2, cy, g_showCode ? C_TEXT : C_DIM, F_BOLD, 13, CENTER, CENTER);
  fillRect({ 0, titleH - 1, (float) g_W, 1 }, C_BORDER);
}

// the text of a TextBox inside r: caret, selection, mouse, scrolling when it is longer than the box
static void drawTextBox(TextBox& b, const Rect& r, bool focus) {
  auto at = [&](int i) { return textW(U(b.t.substr(0, i)), F_UI, 13); };
  if (focus && (g_drag == DRAG_TEXT || (g_pressed && r.in(g_mx, g_my)))) {
    int best = 0; float want = g_mx - r.x + b.scroll, d = 1e9f;
    for (int i = 0; i <= (int) b.t.size(); i++) { float e = std::fabs(at(i) - want); if (e < d) { d = e; best = i; } }
    if (g_dblclick) { b.a = 0; b.c = (int) b.t.size(); }
    else { b.c = best; if (g_pressed && !(GetKeyState(VK_SHIFT) < 0)) b.a = best; if (g_pressed) g_drag = DRAG_TEXT; }
  }
  float cx = at(b.c), full = at((int) b.t.size());
  if (cx - b.scroll > r.w - 2 * S) b.scroll = cx - r.w + 2 * S;
  if (cx - b.scroll < 0) b.scroll = cx;
  b.scroll = std::max(0.f, std::min(b.scroll, std::max(0.f, full - r.w + 2 * S)));
  A->clip(r.x, r.y, r.w, r.h);
  if (focus && b.lo() != b.hi()) { float x0 = at(b.lo()), x1 = at(b.hi()); fillRect({ r.x + x0 - b.scroll, r.y + 3 * S, x1 - x0, r.h - 6 * S }, 0xFF2F4F8F, 2 * S); }
  label(U(b.t), r.x - b.scroll, r.y + r.h / 2, C_TEXT, F_UI, 13, LEFT, CENTER);
  if (focus) fillRect({ r.x + cx - b.scroll, r.y + 4 * S, 1.5f * S, r.h - 8 * S }, C_TEXT);
  A->clip(0, 0, 0, 0);
}
static void iconStar(float cx, float cy, float rad, color c) {
  A->noStroke(); A->fill(c);
  float px[10], py[10];
  for (int i = 0; i < 10; i++) { float an = -1.5707963f + i * 0.62831853f, q = i % 2 ? rad * 0.45f : rad; px[i] = cx + std::cos(an) * q; py[i] = cy + std::sin(an) * q; }
  for (int i = 1; i < 10; i += 2) A->triangle(px[i], py[i], px[(i + 1) % 10], py[(i + 1) % 10], px[(i + 2) % 10], py[(i + 2) % 10]);
  for (int i = 1; i < 10; i += 2) A->triangle(cx, cy, px[i], py[i], px[(i + 2) % 10], py[(i + 2) % 10]);
}
static std::string cutText(const std::string& s, float w, PFont f, float size) {   // "long_na..." when it does not fit
  if (textW(s, f, size) <= w) return s;
  std::wstring t = W(s);
  while (!t.empty() && textW(U(t) + "...", f, size) > w) t.pop_back();
  return U(t) + "...";
}

static void drawSidebar(const Rect& r) {
  updateView();
  fillRect(r, C_PANEL);
  fillRect({ r.r() - 1, r.y, 1, r.h }, C_BORDER);
  int n = (int) g_view.size();
  label("SKETCHES", r.x + 16 * S, r.y + 22 * S, C_DIM, F_BOLD, 11, LEFT, CENTER);
  float tw = textW("SKETCHES", F_BOLD, 11);
  label(g_search.t.empty() ? std::to_string(g_sketches.size()) : std::to_string(n) + " of " + std::to_string(g_sketches.size()), r.x + 23 * S + tw, r.y + 22 * S, C_FAINT, F_UI, 11, LEFT, CENTER);
  Rect fold = { r.r() - 36 * S, r.y + 8 * S, 28 * S, 28 * S };
  if (button(fold, "", 0, C_DIM)) ShellExecuteW(nullptr, L"open", W(g_sketchDir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  // folder icon
  fillRect({ fold.x + 7 * S, fold.y + 9 * S, 6 * S, 3 * S }, C_DIM, 1 * S);
  fillRect({ fold.x + 7 * S, fold.y + 11 * S, 14 * S, 9 * S }, C_DIM, 1.5f * S);
  Rect sb = { fold.x - 30 * S, fold.y, 28 * S, 28 * S };
  if (button(sb, "", 0, C_DIM)) later([] { sortMenu(); });
  for (int k = 0; k < 3; k++) fillRect({ sb.x + 7 * S, sb.y + (9 + k * 4.5f) * S, (14 - (g_sortReverse ? 2 - k : k) * 4.5f) * S, 2 * S }, g_sort != SORT_NAME || g_sortReverse ? C_ACCENT : C_DIM, 1 * S);
  // search
  Rect se = { r.x + 10 * S, r.y + 42 * S, r.w - 20 * S, 28 * S };
  fillRect(se, g_searchFocus ? C_ACCENT : C_BORDER, 5 * S); fillRect({ se.x + 1, se.y + 1, se.w - 2, se.h - 2 }, C_TITLE, 4 * S);
  float gx = se.x + 13 * S, gy = se.y + 13 * S;
  A->noFill(); A->stroke(C_DIM); A->strokeWeight(1.5f * S); A->ellipse(gx, gy, 9 * S, 9 * S); A->line(gx + 3.5f * S, gy + 3.5f * S, gx + 7 * S, gy + 7 * S); A->noStroke();
  Rect cl = { se.r() - 25 * S, se.y + 3 * S, 22 * S, 22 * S };
  bool hasText = !g_search.t.empty(), onClear = hasText && cl.in(g_mx, g_my);
  if (g_pressed && se.in(g_mx, g_my) && !onClear && !g_searchFocus) { g_searchFocus = true; g_edFocus = false; g_searchPick = 0; }
  if (se.in(g_mx, g_my) && !onClear) g_cursor = LoadCursor(nullptr, IDC_IBEAM);
  if (g_rclick && se.in(g_mx, g_my)) later([] { g_searchFocus = true; g_edFocus = false; searchMenu(); });
  if (!hasText && !g_searchFocus) label("Search   Ctrl+P", se.x + 26 * S, se.y + se.h / 2, C_FAINT, F_UI, 12, LEFT, CENTER);
  else drawTextBox(g_search, { se.x + 26 * S, se.y + 2 * S, se.w - (hasText ? 52 : 32) * S, se.h - 4 * S }, g_searchFocus);
  if (hasText) {
    if (button(cl, "", 0, C_DIM, 4)) later([] { g_search.set(L""); g_searchPick = 0; });
    float x = cl.x + cl.w / 2, y = cl.y + cl.h / 2, q = 3.5f * S;
    A->stroke(C_DIM); A->strokeWeight(1.5f * S); A->line(x - q, y - q, x + q, y + q); A->line(x - q, y + q, x + q, y - q); A->noStroke();
  }
  // the list: pinned sketches first, then a divider
  float itemH = 34 * S, top = r.y + 78 * S, bottom = r.b() - 52 * S;
  int pinned = 0; for (int i : g_view) if (g_pins.count(g_sketches[i].name)) pinned++;
  float gap = pinned && pinned < n ? 9 * S : 0, content = n * itemH + gap;
  auto rowY = [&](int k) { return k * itemH + (k >= pinned ? gap : 0); };
  if (r.in(g_mx, g_my) && g_wheel != 0) g_sideScroll -= g_wheel * itemH * 3;
  int show = -1;
  if (g_sideReveal) { for (int k = 0; k < n; k++) if (g_view[k] == g_open) show = k; g_sideReveal = false; }
  if (g_pickReveal) { show = g_searchPick; g_pickReveal = false; }
  if (show >= 0) g_sideScroll = std::max(rowY(show) + itemH - (bottom - top), std::min(g_sideScroll, rowY(show)));
  g_sideScroll = std::max(0.f, std::min(g_sideScroll, std::max(0.f, content - (bottom - top))));
  bool inList = g_my >= top && g_my < bottom;
  A->clip(r.x, top, r.w, bottom - top);
  if (gap > 0) fillRect({ r.x + 16 * S, top + pinned * itemH + gap / 2 - 1 - g_sideScroll, r.w - 32 * S, 1 }, C_BORDER);
  for (int k = 0; k < n; k++) {
    int i = g_view[k]; const std::string& name = g_sketches[i].name;
    Rect it = { r.x + 8 * S, top + rowY(k) - g_sideScroll, r.w - 16 * S, itemH - 2 * S };
    if (it.b() < top || it.y > bottom) continue;
    bool sel = i == g_open, pin = g_pins.count(name) > 0, over = inList && it.in(g_mx, g_my) && g_drag == DRAG_NONE;
    if (sel) { fillRect(it, 0xFF1C2D52, 6 * S); fillRect({ it.x, it.y + 7 * S, 3 * S, it.h - 14 * S }, C_ACCENT, 1.5f * S); }
    if (g_searchFocus && k == g_searchPick && (hasText || !sel)) fillRect(it, C_HOVER, 6 * S);
    Rect star = { it.r() - 44 * S, it.y + 5 * S, 22 * S, it.h - 10 * S };
    if (i != g_rename) {
      if (over && star.in(g_mx, g_my)) {
        fillRect(it, C_HOVER, 6 * S); g_cursor = LoadCursor(nullptr, IDC_HAND);
        if (clicked(star)) later([name] { togglePin(name); });
      } else if (inList && button(it, "", 0, C_TEXT) && !sel && !star.in(g_downX, g_downY)) later([i] { openSketch(i, false); });
      if (over && g_rclick) later([i] { sketchMenu(i); });
    }
    if (pin) iconStar(it.x + 15.5f * S, it.y + it.h / 2, 7.5f * S, sel ? C_ACCENT : C_DIM);
    else fillRect({ it.x + 10 * S, it.y + it.h / 2 - 7 * S, 11 * S, 14 * S }, sel ? C_ACCENT : C_FAINT, 2 * S);   // little document glyph
    if (i == g_rename) {
      Rect box = { it.x + 26 * S, it.y + 4 * S, it.w - 32 * S, it.h - 8 * S };
      fillRect(box, C_ACCENT, 4 * S); fillRect({ box.x + 1, box.y + 1, box.w - 2, box.h - 2 }, C_TITLE, 3 * S);
      g_renameRect = box; if (box.in(g_mx, g_my)) g_cursor = LoadCursor(nullptr, IDC_IBEAM);
      drawTextBox(g_renameBox, { box.x + 6 * S, box.y, box.w - 10 * S, box.h }, true);
      A->clip(r.x, top, r.w, bottom - top);
      continue;
    }
    std::string ago = g_sort == SORT_NAME ? "" : fmtAgo(sortTime(g_sketches[i]));
    float right = it.r() - 24 * S;
    if (over) { iconStar(star.x + star.w / 2, it.y + it.h / 2, 6.5f * S, star.in(g_mx, g_my) ? C_TEXT : pin ? C_ACCENT : C_FAINT); right = star.x; }
    else if (!ago.empty()) { label(ago, right, it.y + it.h / 2, C_FAINT, F_UI, 11, RIGHT, CENTER); right -= textW(ago, F_UI, 11); }
    PFont f = sel ? F_BOLD : F_UI;
    label(cutText(name, right - 6 * S - (it.x + 30 * S), f, 13), it.x + 30 * S, it.y + it.h / 2, sel ? C_TEXT : 0xFFC8C8C8, f, 13, LEFT, CENTER);
    bool built = sel ? g_loaded : g_cache.count(g_sketches[i].folder) > 0;   // green = running here, dim = built and waiting
    if (built) { A->noStroke(); A->fill(sel ? C_RUN : 0xFF2C6B39); A->ellipse(it.r() - 14 * S, it.y + it.h / 2, 7 * S, 7 * S); }
  }
  if (content > bottom - top) {   // where in the list we are
    float view = bottom - top, h = std::max(24 * S, view * view / content);
    fillRect({ r.r() - 5 * S, top + (view - h) * g_sideScroll / (content - view), 3 * S, h }, C_FAINT, 1.5f * S);
  }
  A->clip(0, 0, 0, 0);
  if (g_sketches.empty()) label("No sketches yet", r.x + 16 * S, top + 16 * S, C_FAINT, F_UI, 13, LEFT, CENTER);
  else if (!n) label("No sketch with that name", r.x + 16 * S, top + 16 * S, C_FAINT, F_UI, 13, LEFT, CENTER);
  if (g_rclick && r.in(g_mx, g_my) && !se.in(g_mx, g_my) && (g_my >= top + content - g_sideScroll || !inList)) later([] { sidebarMenu(); });
  Rect nb = { r.x + 10 * S, r.b() - 44 * S, r.w - 20 * S, 34 * S };
  if (button(nb, "", C_PANEL2, C_TEXT)) later([] { newSketch(); });
  label("+  New sketch", nb.x + nb.w / 2, nb.y + nb.h / 2, C_TEXT, F_BOLD, 13, CENTER, CENTER);
}

static void drawPreview(const Rect& area) {
  fillRect(area, C_BG);
  float tlH = g_exporting ? 92 * S : 56 * S;                         // progress takes the timeline's place while exporting
  float doneH = !g_exporting && now() < g_toastUntil ? 46 * S : 0;   // "exported" strip above the timeline
  Rect view = { area.x + 16 * S, area.y + 16 * S, area.w - 32 * S, area.h - tlH - doneH - 24 * S };
  float cw = (float) engine::canvasWidth(), ch = (float) engine::canvasHeight();
  float fit = std::min(view.w / cw, view.h / ch);
  bool live = g_loaded || g_exporting;
  if (live && view.in(g_mx, g_my) && g_wheel != 0) {   // zoom around the pointer
    float old = g_zoom > 0 ? g_zoom : fit;
    float z = std::max(std::min(fit, 0.1f), std::min(8.f, old * std::pow(1.2f, g_wheel)));
    if (std::fabs(z - 1) < 0.08f) z = 1;                 // stop at 100%
    float cx = view.x + view.w / 2 + g_panX, cy = view.y + view.h / 2 + g_panY;
    g_panX = g_mx - (g_mx - cx) * z / old - view.x - view.w / 2;
    g_panY = g_my - (g_my - cy) * z / old - view.y - view.h / 2;
    g_zoom = z;
  }
  float sc = live && g_zoom > 0 ? g_zoom : fit;
  float pw = std::floor(cw * sc), ph = std::floor(ch * sc);
  float mox = std::max(0.f, (pw - view.w) / 2), moy = std::max(0.f, (ph - view.h) / 2);
  bool canPan = live && (mox > 0 || moy > 0);
  if (canPan && g_pressed && view.in(g_mx, g_my) && !g_exporting) g_drag = DRAG_PAN;
  static float lastX = 0, lastY = 0;
  if (g_drag == DRAG_PAN) { if (!g_pressed) { g_panX += g_mx - lastX; g_panY += g_my - lastY; } g_cursor = LoadCursor(nullptr, IDC_SIZEALL); }
  lastX = g_mx; lastY = g_my;
  g_panX = std::max(-mox, std::min(mox, g_panX)); g_panY = std::max(-moy, std::min(moy, g_panY));
  if (live && g_dblclick && view.in(g_mx, g_my)) { g_zoom = 0; g_panX = g_panY = 0; g_drag = DRAG_NONE; }
  if (live && g_rclick && view.in(g_mx, g_my)) later([] { previewMenu(); });
  Rect pr = { std::floor(view.x + (view.w - pw) / 2 + g_panX), std::floor(view.y + (view.h - ph) / 2 + g_panY), pw, ph };
  if (live) {
    Rect cv = { view.x - 1, view.y - 1, view.w + 2, view.h + 2 };
    A->clip(cv.x, cv.y, cv.w, cv.h);
    fillRect({ pr.x - 1, pr.y - 1, pr.w + 2, pr.h + 2 }, C_BORDER);
    if (g_canvasFresh) { engine::updateCanvasMips(); g_canvasFresh = false; }
    engine::drawCanvas(pr.x, pr.y, pr.r(), pr.b());
    A->clip(0, 0, 0, 0);
  } else {
    fillRect(pr, 0xFF101828, 8 * S);
    if (I_LOGO_BIG.ok()) { A->tint(0x80FFFFFF); A->image(I_LOGO_BIG, std::round(pr.x + pr.w / 2 - I_LOGO_BIG.width / 2.f), std::round(pr.y + pr.h / 2 - I_LOGO_BIG.height - 22 * S)); A->tint(0xFFFFFFFF); }
    std::string msg = g_open < 0 ? "Pick a sketch on the left, or make a new one." : builder::busy() ? "Building..." : "Press Run (Ctrl+R) to start the sketch.";
    label(msg, pr.x + pr.w / 2, pr.y + pr.h / 2, C_DIM, F_UI, 15, CENTER, CENTER);
    if (g_open < 0) {
      Rect nb = { pr.x + pr.w / 2 - 80 * S, pr.y + pr.h / 2 + 26 * S, 160 * S, 34 * S };
      if (button(nb, "", C_ACCENT, 0xFFFFFFFF)) later([] { newSketch(); });
      label("+  New sketch", nb.x + nb.w / 2, nb.y + nb.h / 2, 0xFFFFFFFF, F_BOLD, 13, CENTER, CENTER);
    }
  }
  if (view.in(g_mx, g_my) && g_pressed) SetFocus(g_wnd);
  if (pw > view.w || ph > view.h) pr = view;   // overlays stay inside the view when zoomed in

  if (doneH > 0) {   // "exported", below the video
    Rect strip = { area.x, area.b() - tlH - doneH, area.w, doneH };
    fillRect(strip, 0xFF10231A);
    fillRect({ strip.x, strip.y, strip.w, 1 }, 0xFF235C3A);
    float cy = strip.y + strip.h / 2;
    A->noStroke(); A->fill(C_RUN); A->ellipse(strip.x + 22 * S, cy, 9 * S, 9 * S);
    Rect x = { strip.r() - 38 * S, cy - 14 * S, 28 * S, 28 * S }, sh = { x.x - 96 * S, cy - 14 * S, 90 * S, 28 * S };
    A->clip(strip.x, strip.y, sh.x - strip.x - 10 * S, strip.h);
    label(g_toastText, strip.x + 36 * S, cy, C_TEXT, F_UI, 12.5f, LEFT, CENTER);
    A->clip(0, 0, 0, 0);
    if (button(sh, "Show file", C_PANEL2, C_TEXT)) {
      std::wstring args = L"/select,\"" + W(g_toastPath) + L"\"";
      ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
      g_toastUntil = 0;
    }
    if (button(x, "", 0, C_DIM)) g_toastUntil = 0;
    A->stroke(C_DIM); A->strokeWeight(1.4f * S);
    A->line(x.x + 10 * S, x.y + 10 * S, x.r() - 10 * S, x.b() - 10 * S); A->line(x.r() - 10 * S, x.y + 10 * S, x.x + 10 * S, x.b() - 10 * S);
    A->noStroke();
  }

  if (g_exporting) {   // progress, in place of the timeline
    Rect panel = { area.x, area.b() - tlH, area.w, tlH };
    fillRect(panel, C_PANEL);
    fillRect({ panel.x, panel.y, panel.w, 1 }, C_BORDER);
    float p = g_exTotal ? (float) g_exFrame / g_exTotal : 0;
    double el = now() - g_exT0, fps = el > 0.2 ? g_exFrame / el : 0, left = fps > 0 ? (g_exTotal - g_exFrame) / fps : 0;
    std::string fn = g_exPath.substr(g_exPath.find_last_of("\\/") + 1);
    float x0 = panel.x + 16 * S, x1 = panel.r() - 16 * S;
    Rect cancel = { x1 - 80 * S, panel.y + 30 * S, 80 * S, 32 * S };
    float bx1 = cancel.x - 14 * S;
    char b[160];
    snprintf(b, sizeof(b), "%d%%", (int) (p * 100));
    label(b, x0, panel.y + 20 * S, C_TEXT, F_BOLD, 17);
    float nx = x0 + textW(b, F_BOLD, 17) + 10 * S;
    std::string remain = (fps > 0 ? fmtClock(left) : std::string("--")) + " left";
    label(remain, bx1, panel.y + 20 * S, C_TEXT, F_BOLD, 13, RIGHT, CENTER);
    A->clip(nx, panel.y, std::max(0.f, bx1 - textW(remain, F_BOLD, 13) - 12 * S - nx), tlH);
    label("Exporting " + fn, nx, panel.y + 21 * S, C_DIM, F_UI, 12.5f);
    A->clip(0, 0, 0, 0);
    Rect bar = { x0, panel.y + 40 * S, bx1 - x0, 10 * S };
    fillRect(bar, 0xFF22304D, 5 * S);
    fillRect({ bar.x, bar.y, std::max(bar.h, bar.w * p), bar.h }, C_ACCENT, 5 * S);
    snprintf(b, sizeof(b), "%s / %s frames  \xC2\xB7  %.0f fps  \xC2\xB7  %s elapsed", fmtInt(g_exFrame).c_str(), fmtInt(g_exTotal).c_str(), fps, fmtClock(el).c_str());
    float statW = textW(b, F_UI, 11.5f);
    label(b, x0, panel.y + 70 * S, C_DIM, F_UI, 11.5f);
    if (x0 + statW + 16 * S + textW(exporter::encoderName(), F_UI, 11.5f) < bx1) label(exporter::encoderName(), bx1, panel.y + 70 * S, C_FAINT, F_UI, 11.5f, RIGHT, CENTER);
    if (button(cancel, "Cancel", C_PANEL2, C_TEXT)) g_exportCancel = true;
    return;   // no timeline while exporting
  }

  // timeline
  Rect tl = { area.x, area.b() - tlH, area.w, tlH };
  fillRect(tl, C_PANEL);
  fillRect({ tl.x, tl.y, tl.w, 1 }, C_BORDER);
  float cy = tl.y + tl.h / 2;
  bool can = g_loaded && !g_exporting;
  Rect home = { tl.x + 12 * S, cy - 16 * S, 32 * S, 32 * S };
  if (button(home, "", 0, C_TEXT, 6, can)) later([] { seekTo(0); if (g_playing) startPlayClock(); });
  color ic = can ? C_TEXT : C_FAINT;
  fillRect({ home.x + 10 * S, cy - 6 * S, 2 * S, 12 * S }, ic);
  A->noStroke(); A->fill(ic); A->triangle(home.x + 22 * S, cy - 6 * S, home.x + 22 * S, cy + 6 * S, home.x + 13 * S, cy);
  Rect pp = { home.r() + 4 * S, cy - 18 * S, 36 * S, 36 * S };
  if (button(pp, "", can ? C_PANEL2 : 0, C_TEXT, 18, can)) later([] {
    if (g_frame >= engine::length() - 1 && !g_playing) seekTo(0);
    g_playing = !g_playing; startPlayClock();
  });
  if (g_playing) iconPause(pp.x + pp.w / 2, cy, 13 * S, ic); else iconPlay(pp.x + pp.w / 2 + 1 * S, cy, 13 * S, ic);
  int len = std::max(1, engine::length()); float fps = engine::frameRateValue();
  int shownFrame = g_exporting ? g_exFrame : g_frame;
  std::string tm = fmtTime(shownFrame / fps) + "  /  " + fmtTime(len / fps);
  float tx = pp.r() + 14 * S;
  label(tm, tx, cy, g_loaded ? C_TEXT : C_FAINT, F_MONO, 12.5f, LEFT, CENTER);
  float tmw = textW("00:00.00  /  00:00.00", F_MONO, 12.5f);
  std::string fr = "frame " + fmtInt(shownFrame) + " / " + fmtInt(len - 1);
  char perf[64]; snprintf(perf, sizeof(perf), "  \xC2\xB7  draw %.1f ms", g_drawMs);
  std::string right = fr + (g_loaded ? perf : "");
  float rw = textW(right, F_MONO, 12) + 16 * S;
  Rect zm = { tl.r() - rw - 72 * S, cy - 13 * S, 66 * S, 26 * S };
  Rect track = { tx + tmw + 18 * S, cy - 12 * S, zm.x - (tx + tmw + 18 * S) - 14 * S, 24 * S };
  double total = std::max(1, len - 1), maxZoom = std::max(1.0, total / std::max(1.0, 2.0 * fps));
  if (can && g_wheel != 0 && tl.in(g_mx, g_my) && !zm.in(g_mx, g_my)) {
    double span = total / g_tlZoom;
    if (GetKeyState(VK_SHIFT) < 0) g_tlStart -= g_wheel * span * 0.15;   // Shift+wheel pans
    else {                                                                // wheel zooms around the pointer
      double t = std::max(0.f, std::min(1.f, (g_mx - track.x) / std::max(1.f, track.w)));
      double at = g_tlStart + t * span;
      g_tlZoom = std::max(1.0, std::min(maxZoom, g_tlZoom * std::pow(1.25, g_wheel)));
      g_tlStart = at - t * total / g_tlZoom;
    }
  }
  g_tlZoom = std::min(g_tlZoom, maxZoom);
  double span = total / g_tlZoom;
  if (shownFrame != g_tlFrame && g_drag == DRAG_NONE && (shownFrame < g_tlStart || shownFrame > g_tlStart + span))
    g_tlStart = shownFrame > g_tlStart ? shownFrame : shownFrame - span;   // page along with the playhead
  g_tlFrame = shownFrame;
  g_tlStart = std::max(0.0, std::min(g_tlStart, total - span));
  float prog = (float) ((shownFrame - g_tlStart) / span), filled = std::max(0.f, std::min(1.f, prog));
  fillRect({ track.x, cy - 2 * S, track.w, 4 * S }, 0xFF26334F, 2 * S);
  if (filled > 0) fillRect({ track.x, cy - 2 * S, track.w * filled, 4 * S }, g_exporting ? C_ACCENT : 0xFF7A7A7A, 2 * S);
  bool th = can && (track.in(g_mx, g_my) || g_drag == DRAG_SEEK);
  A->noStroke(); A->fill(th ? 0xFFFFFFFF : 0xFFCFCFCF);
  if (prog >= 0 && prog <= 1) A->ellipse(track.x + track.w * prog, cy, (th ? 14 : 11) * S, (th ? 14 : 11) * S);
  if (g_tlZoom > 1.001) {   // zoom bar: which part of the video the track shows; drag to scroll
    Rect bar = { track.x, tl.b() - 9 * S, track.w, 5 * S };
    fillRect(bar, 0xFF1B2640, 2.5f * S);
    fillRect({ bar.x + (float) (g_tlStart / total) * bar.w, bar.y, std::max(8 * S, bar.w / (float) g_tlZoom), bar.h }, 0xFF5C6B8C, 2.5f * S);
    if (can && g_pressed && Rect{ bar.x, bar.y - 3 * S, bar.w, bar.h + 6 * S }.in(g_mx, g_my)) g_drag = DRAG_TLBAR;
    if (g_drag == DRAG_TLBAR) g_tlStart = std::max(0.0, std::min(total - span, (g_mx - bar.x) / std::max(1.f, bar.w) * total - span / 2));
  }
  {
    char z[24]; if (g_zoom > 0) snprintf(z, sizeof(z), "%d%%", (int) std::round(g_zoom * 100)); else snprintf(z, sizeof(z), "Fit");
    if (button(zm, "", C_PANEL2, C_TEXT, 6, can)) later([] { zoomMenu(); });
    label(z, zm.x + 10 * S, cy, can ? C_TEXT : C_FAINT, F_UI, 12, LEFT, CENTER);
    A->noStroke(); A->fill(can ? C_DIM : C_FAINT); A->triangle(zm.r() - 17 * S, cy - 2 * S, zm.r() - 9 * S, cy - 2 * S, zm.r() - 13 * S, cy + 3 * S);
  }
  if (g_rclick && tl.in(g_mx, g_my) && can) later([] { timelineMenu(); });
  if (can && g_pressed && track.in(g_mx, g_my) && g_drag != DRAG_TLBAR) { g_drag = DRAG_SEEK; g_playing = false; }
  if (g_drag == DRAG_SEEK && g_loaded) {
    float t = std::max(0.f, std::min(1.f, (g_mx - track.x) / std::max(1.f, track.w)));
    int f = std::max(0, std::min(len - 1, (int) std::round(g_tlStart + t * span)));
    if (f != g_frame) later([f] { if (f != g_frame) seekTo(f); });
  }
  if (track.in(g_mx, g_my) && can) g_cursor = LoadCursor(nullptr, IDC_HAND);
  label(right, tl.r() - 14 * S, cy, C_DIM, F_MONO, 12, RIGHT, CENTER);
}

static void drawCodeHeader(const Rect& r) {
  fillRect(r, C_PANEL);
  fillRect({ r.x, r.b() - 1, r.w, 1 }, C_BORDER);
  if (g_open < 0) return;
  std::string fn = g_sketches[g_open].cpp.substr(g_sketches[g_open].cpp.find_last_of("\\/") + 1);
  float cy = r.y + r.h / 2;
  label(fn, r.x + 14 * S, cy, C_TEXT, F_BOLD, 13, LEFT, CENTER);
  float x = r.x + 14 * S + textW(fn, F_BOLD, 13) + 10 * S;
  if (g_editorDirty) label("unsaved", x, cy, C_YELLOW, F_UI, 12, LEFT, CENTER);
  char b[64]; snprintf(b, sizeof(b), "Ln %d, Col %d", g_ed.cursorLine(), g_ed.cursorCol());
  Rect sv = { r.r() - 66 * S, cy - 13 * S, 56 * S, 26 * S };
  if (button(sv, "Save", g_editorDirty ? C_PANEL2 : 0, g_editorDirty ? C_TEXT : C_DIM, 6, g_editorDirty)) {
    later([] { saveEditor(); if (g_loaded) runSketch(AfterBuild::Keep); });
  }
  label(b, sv.x - 12 * S, cy, C_FAINT, F_MONO, 11.5f, RIGHT, CENTER);
}

// "file.cpp(12): error C2065: 'x': undeclared identifier" reads as just the message; the line number gets its own chip
static std::string conMessage(const ConsoleLine& c) {
  if (c.errLine > 0) {
    size_t p = c.text.find(": error"); if (p == std::string::npos) p = c.text.find(": warning"); if (p == std::string::npos) p = c.text.find("fatal error");
    if (p != std::string::npos) { size_t q = c.text.find(": ", p + 2); if (q != std::string::npos) return c.text.substr(q + 2); }
  }
  return c.text;
}
// splits a line into pieces of at most n columns (UTF-8 aware; Japanese etc. take two), preferring to break at spaces
static std::vector<std::string> conWrap(const std::string& t, int n) {
  std::vector<std::string> out; size_t start = 0;
  while (start < t.size()) {
    size_t i = start, space = std::string::npos; int count = 0;
    while (i < t.size() && count < n) {
      if (t[i] == ' ') space = i;
      unsigned char b = t[i]; uint32_t cp = b < 0x80 ? b : b < 0xE0 ? b & 31 : b < 0xF0 ? b & 15 : b & 7;
      size_t e = i + 1; while (e < t.size() && (t[e] & 0xC0) == 0x80) cp = cp << 6 | (t[e++] & 63);
      int cells = engine::uiCells(F_MONO, cp);
      if (count && count + cells > n) break;
      count += cells; i = e;
    }
    if (i < t.size() && space != std::string::npos && space > start + (i - start) / 2) i = space + 1;
    out.push_back(t.substr(start, i - start)); start = i;
  }
  if (out.empty()) out.push_back("");
  return out;
}

static void drawConsole(const Rect& r) {
  fillRect(r, 0xFF0B111E);
  fillRect({ r.x, r.y, r.w, 1 }, C_BORDER);
  int errors = 0, warnings = 0;
  for (auto& c : g_console) { if (c.kind == CON_ERROR) errors++; else if (c.kind == CON_WARN) warnings++; }
  if (g_pressed) g_conFocus = r.in(g_mx, g_my);

  // header: filters on the left, actions on the right
  Rect head = { r.x, r.y, r.w, 30 * S };
  float hx = r.x + 12 * S, hy = head.y + head.h / 2;
  auto tab = [&](const std::string& text, int id, color dot) {
    float w = textW(text, F_BOLD, 11.5f) + 20 * S + (dot ? 12 * S : 0);
    Rect t = { hx, head.y + 4 * S, w, 22 * S };
    if (button(t, "", g_showConsole && g_conFilter == id ? C_PANEL2 : 0, C_TEXT, 11)) { g_conFilter = id; g_showConsole = true; g_consoleStick = true; }
    if (dot) { A->noStroke(); A->fill(dot); A->ellipse(t.x + 13 * S, hy, 7 * S, 7 * S); }
    label(text, t.x + w - 10 * S, hy, g_showConsole && g_conFilter == id ? C_TEXT : C_DIM, F_BOLD, 11.5f, RIGHT, CENTER);
    hx += w + 4 * S;
  };
  tab("All", 0, 0);
  tab(errors + warnings ? "Problems  " + std::to_string(errors + warnings) : "Problems", 1, errors ? C_RED : warnings ? C_YELLOW : 0);
  tab("Sketch output", 2, 0);

  Rect fold = { r.r() - 34 * S, head.y + 4 * S, 24 * S, 22 * S };
  if (button(fold, "", 0, C_DIM, 4)) g_showConsole = !g_showConsole;
  A->noStroke(); A->fill(C_DIM);
  float fx = fold.x + fold.w / 2;
  if (g_showConsole) A->triangle(fx - 5 * S, hy - 2 * S, fx + 5 * S, hy - 2 * S, fx, hy + 4 * S);
  else A->triangle(fx - 5 * S, hy + 3 * S, fx + 5 * S, hy + 3 * S, fx, hy - 3 * S);
  Rect clr = { fold.x - 56 * S, fold.y, 50 * S, 22 * S }, cpy = { clr.x - 104 * S, fold.y, 100 * S, 22 * S };
  if (button(clr, "", 0, C_DIM, 4)) conClear();
  label("Clear", clr.x + clr.w / 2, hy, C_DIM, F_BOLD, 11.5f, CENTER, CENTER);
  if (button(cpy, "", 0, C_DIM, 4)) later([] { conCopy(); });
  label(g_conSelA >= 0 ? "Copy selected" : "Copy all", cpy.x + cpy.w / 2, hy, C_DIM, F_BOLD, 11.5f, CENTER, CENTER);
  if (!g_showConsole) return;

  const float lh = 18 * S, pad = 3 * S;
  Rect body = { r.x, head.b(), r.w, r.b() - head.b() };
  float charW = textW("0000000000", F_MONO, 12) / 10;
  struct Row { int line; std::vector<std::string> parts; float y, h; };
  std::vector<Row> rows; float content = 4 * S;
  for (int i = 0; i < (int) g_console.size(); i++) {
    const ConsoleLine& c = g_console[i];
    if (!conShown(c)) continue;
    float right = (c.errLine > 0 ? 76 * S : 0) + (c.repeat > 1 ? 56 * S : 0) + 18 * S;
    Row row = { i, {}, content, 0 };
    if (c.kind == CON_RUN) { row.parts = { c.text }; row.h = 24 * S; }
    else { row.parts = conWrap(conMessage(c), std::max(20, (int) ((r.w - 34 * S - right) / charW))); row.h = row.parts.size() * lh + pad; }
    content += row.h; rows.push_back(std::move(row));
  }
  content += 4 * S;
  float maxScroll = std::max(0.f, content - body.h);
  if (body.in(g_mx, g_my) && g_wheel != 0) { g_consoleScroll -= g_wheel * lh * 3; g_consoleStick = g_consoleScroll >= maxScroll; }
  if (g_conJump >= 0) {
    for (auto& row : rows) if (row.line == g_conJump) { g_consoleScroll = row.y - 4 * S; g_consoleStick = false; }
    g_conJump = -1;
  }
  Rect bar = { r.r() - 10 * S, body.y, 10 * S, body.h };
  if (maxScroll > 0 && g_pressed && bar.in(g_mx, g_my)) g_drag = DRAG_CONBAR;
  if (g_drag == DRAG_CONBAR) { g_consoleScroll = (g_my - body.y) / body.h * content - body.h / 2; g_consoleStick = g_consoleScroll >= maxScroll; }
  if (g_drag == DRAG_CONSEL) {   // dragging past an edge scrolls
    if (g_my < body.y) { g_consoleScroll -= lh; g_consoleStick = false; }
    else if (g_my > body.b()) g_consoleScroll += lh;
  }
  if (g_consoleStick) g_consoleScroll = maxScroll;
  g_consoleScroll = std::max(0.f, std::min(g_consoleScroll, maxScroll));
  if (g_drag == DRAG_NONE && g_consoleScroll >= maxScroll - 1) g_consoleStick = true;   // at the bottom: keep following

  int lo =std::min(g_conSelA, g_conSelB), hi = std::max(g_conSelA, g_conSelB);
  A->clip(body.x, body.y, body.w, body.h);
  if (rows.empty()) label(g_conFilter == 1 ? "No problems." : g_conFilter == 2 ? "Nothing printed yet. Use println() in a sketch." : "Empty.", r.x + 14 * S, body.y + 16 * S, C_FAINT, F_UI, 12);
  for (auto& row : rows) {
    float y = body.y + row.y - g_consoleScroll;
    if (y > body.b()) break;
    if (y + row.h < body.y) continue;
    const ConsoleLine& c = g_console[row.line];
    Rect lr = { r.x, y, r.w - 10 * S, row.h };
    bool over = lr.in(g_mx, g_my) && body.in(g_mx, g_my);
    if (c.kind == CON_ERROR) fillRect(lr, 0x22F85149); else if (c.kind == CON_WARN) fillRect(lr, 0x1CE3B341);
    if (g_conSelA >= 0 && row.line >= lo && row.line <= hi) fillRect(lr, 0x554F8CFF);
    else if (over && g_drag == DRAG_NONE) fillRect(lr, 0x0CFFFFFF);
    if (over && g_pressed && g_mx < bar.x) {
      if (GetKeyState(VK_SHIFT) >= 0 || g_conSelA < 0) g_conSelA = row.line;
      g_conSelB = row.line; g_drag = DRAG_CONSEL;
    }
    if (g_drag == DRAG_CONSEL && g_my >= y && g_my < y + row.h) g_conSelB = row.line;
    if (over && g_rclick) { int i = row.line; later([i] { consoleMenu(i); }); }
    float my = y + (row.h) / 2;
    if (c.kind == CON_RUN) {
      float tw = textW(c.text, F_BOLD, 11);
      fillRect({ r.x + 14 * S, my, 14 * S, 1 }, C_BORDER);
      label(c.text, r.x + 36 * S, my, C_DIM, F_BOLD, 11);
      fillRect({ r.x + 46 * S + tw, my, std::max(0.f, r.w - 66 * S - tw), 1 }, C_BORDER);
      continue;
    }
    float ix = r.x + 15 * S, iy = y + lh / 2 + pad / 2;
    A->noStroke();
    if (c.kind == CON_ERROR) { A->fill(C_RED); A->ellipse(ix, iy, 9 * S, 9 * S); }
    else if (c.kind == CON_WARN) { A->fill(C_YELLOW); A->triangle(ix, iy - 5 * S, ix + 5.5f * S, iy + 4 * S, ix - 5.5f * S, iy + 4 * S); }
    else if (c.kind == CON_OK) { A->fill(C_RUN); A->ellipse(ix, iy, 7 * S, 7 * S); }
    color col = c.kind == CON_ERROR ? 0xFFFFA8A2 : c.kind == CON_WARN ? 0xFFF2D38A : c.col;
    for (size_t k = 0; k < row.parts.size(); k++) label(row.parts[k], r.x + 28 * S, iy + k * lh, col, F_MONO, 12);
    float rx = r.r() - 18 * S;
    if (c.errLine > 0) {
      Rect chip = { rx - 68 * S, iy - 9 * S, 68 * S, 18 * S };
      int L = c.errLine;
      if (button(chip, "", C_PANEL2, C_TEXT, 9)) later([L] { editorGoToLine(L); });
      label("line " + std::to_string(L), chip.x + chip.w / 2, iy, C_TEXT, F_BOLD, 11, CENTER, CENTER);
      rx = chip.x - 8 * S;
    }
    if (c.repeat > 1) label("\xC3\x97" + fmtInt(c.repeat), rx, iy, C_DIM, F_BOLD, 11, RIGHT, CENTER);
    // a plain click on a problem jumps to it (a drag only selects)
    if (c.errLine > 0 && over && clicked(lr) && g_conSelA == g_conSelB && std::fabs(g_mx - g_downX) < 4 * S) { int L = c.errLine; later([L] { editorGoToLine(L); }); }
  }
  A->clip(0, 0, 0, 0);
  if (maxScroll > 0) {
    float th = std::max(24 * S, body.h * body.h / content), ty = body.y + (body.h - th) * (g_consoleScroll / maxScroll);
    fillRect({ r.r() - 7 * S, ty, 4 * S, th }, bar.in(g_mx, g_my) || g_drag == DRAG_CONBAR ? 0xFF6B7896 : 0xFF39445F, 2 * S);
  }
  if (!g_consoleStick && maxScroll > 0) {
    Rect latest = { r.x + r.w / 2 - 62 * S, r.b() - 30 * S, 124 * S, 22 * S };
    if (button(latest, "", C_ACCENT, 0xFFFFFFFF, 11)) g_consoleStick = true;
    label("Jump to latest", latest.x + latest.w / 2, latest.y + latest.h / 2, 0xFFFFFFFF, F_BOLD, 11.5f, CENTER, CENTER);
  }
  if (g_rclick && body.in(g_mx, g_my) && g_my >= body.y + content - g_consoleScroll) later([] { consoleMenu(-1); });
}

static std::string fmtTime(int frame) {
  double t = frame / (double) engine::frameRateValue(); int m = (int) (t / 60);
  char b[32]; snprintf(b, sizeof(b), "%d:%05.2f", m, t - m * 60);
  return b;
}
static void heading(const char* text, float x, float y) { label(text, x, y, C_DIM, F_BOLD, 11); }

// a choice shown as a card: radio dot, name, one line about it
static bool card(const Rect& r, const char* name, const char* about, bool on, bool enabled) {
  bool clickedIt = button(r, "", 0, 0, 8, enabled);
  fillRect(r, on ? 0xFF4F8CFF : 0xFF27324C, 8 * S);
  fillRect({ r.x + 1.5f * S, r.y + 1.5f * S, r.w - 3 * S, r.h - 3 * S }, on ? 0xFF1B2A4D : enabled && hovered(r) ? 0xFF1C2740 : 0xFF161F35, 7 * S);
  float cx = r.x + 17 * S, cy = r.y + r.h / 2;
  A->noStroke(); A->fill(on ? 0xFF4F8CFF : 0xFF3A4663); A->ellipse(cx, cy, 14 * S, 14 * S);
  A->fill(on ? 0xFF1B2A4D : 0xFF161F35); A->ellipse(cx, cy, 10 * S, 10 * S);
  if (on) { A->fill(0xFF4F8CFF); A->ellipse(cx, cy, 6 * S, 6 * S); }
  label(name, r.x + 33 * S, r.y + 15 * S, enabled ? C_TEXT : C_FAINT, F_BOLD, 13);
  label(about, r.x + 33 * S, r.y + 31 * S, enabled ? C_DIM : C_FAINT, F_UI, 11);
  return clickedIt;
}

static void drawExportDialog() {
  int total = engine::length(); float fps = engine::frameRateValue();
  g_exOut = std::max(0, std::min(g_exOut, total - 1)); g_exIn = std::max(0, std::min(g_exIn, g_exOut));
  fillRect({ 0, 40 * S, (float) g_W, g_H - 40 * S }, 0xD0050810);
  float W = std::min(1040 * S, g_W - 40 * S), H = std::min(640 * S, g_H - 52 * S);
  Rect c = { std::floor((g_W - W) / 2), std::floor(40 * S + (g_H - 40 * S - H) / 2), W, H };
  fillRect({ c.x - 1, c.y - 1, c.w + 2, c.h + 2 }, 0xFF27324C, 15 * S);
  fillRect(c, 0xFF111829, 14 * S);
  const float pad = 20 * S, sideW = 286 * S;
  label("Export video", c.x + pad, c.y + 27 * S, C_TEXT, F_BOLD, 17);
  char b[200];
  snprintf(b, sizeof(b), "%s  \xC2\xB7  %d x %d  \xC2\xB7  %g fps", g_sketches[g_open].name.c_str(), engine::canvasWidth(), engine::canvasHeight(), fps);
  label(b, c.x + pad + textW("Export video", F_BOLD, 17) + 14 * S, c.y + 28 * S, C_DIM, F_UI, 12);
  Rect close = { c.r() - 42 * S, c.y + 12 * S, 30 * S, 30 * S };
  if (button(close, "", 0, C_DIM)) later([] { exportClose(); });
  A->stroke(C_DIM); A->strokeWeight(1.5f * S);
  A->line(close.x + 10 * S, close.y + 10 * S, close.r() - 10 * S, close.b() - 10 * S); A->line(close.r() - 10 * S, close.y + 10 * S, close.x + 10 * S, close.b() - 10 * S);
  A->noStroke();

  // ---- left: preview, range, transport
  float lx = c.x + pad, lw = c.w - sideW - pad * 3;
  Rect view = { lx, c.y + 52 * S, lw, c.h - 52 * S - 126 * S };
  fillRect(view, 0xFF05070D, 10 * S);
  float cw = (float) engine::canvasWidth(), ch = (float) engine::canvasHeight();
  float sc = std::min((view.w - 12 * S) / cw, (view.h - 12 * S) / ch);
  float pw = std::floor(cw * sc), ph = std::floor(ch * sc), px = std::floor(view.x + (view.w - pw) / 2), py = std::floor(view.y + (view.h - ph) / 2);
  if (g_canvasFresh) { engine::updateCanvasMips(); g_canvasFresh = false; }
  engine::drawCanvas(px, py, px + pw, py + ph);
  if (button(view, "", 0, 0, 10)) later([] { dlgPlay(); });

  Rect tr = { lx + 8 * S, view.b() + 16 * S, lw - 16 * S, 36 * S };
  float span = (float) std::max(1, total - 1);
  auto X = [&](int f) { return tr.x + tr.w * f / span; };
  float xi = X(g_exIn), xo = X(g_exOut), xh = X(g_frame);
  fillRect(tr, 0xFF1A2338, 6 * S);
  fillRect({ xi, tr.y, std::max(1.f, xo - xi), tr.h }, 0xFF24427E);
  fillRect({ xi, tr.y, std::max(1.f, xo - xi), 2 * S }, C_ACCENT); fillRect({ xi, tr.b() - 2 * S, std::max(1.f, xo - xi), 2 * S }, C_ACCENT);
  double step = 1; const double steps[] = { 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800 };
  for (double s2 : steps) { step = s2; if (s2 * fps / span * tr.w >= 56 * S) break; }
  for (int k = 1; k * step * fps < span; k++) fillRect({ X((int) (k * step * fps)), tr.b() - 9 * S, 1, 7 * S }, 0x50FFFFFF);
  Rect hi = { xi - 9 * S, tr.y - 3 * S, 11 * S, tr.h + 6 * S }, ho = { xo - 2 * S, tr.y - 3 * S, 11 * S, tr.h + 6 * S };
  Rect grab = { tr.x - 10 * S, tr.y - 8 * S, tr.w + 20 * S, tr.h + 16 * S };
  if (g_pressed && grab.in(g_mx, g_my)) g_drag = hi.in(g_mx, g_my) ? DRAG_IN : ho.in(g_mx, g_my) ? DRAG_OUT : DRAG_HEAD;
  if (g_drag == DRAG_IN || g_drag == DRAG_OUT || g_drag == DRAG_HEAD) {
    int f = std::max(0, std::min((int) std::lround((g_mx - tr.x) / tr.w * span), total - 1));
    if (g_drag == DRAG_IN) { f = std::min(f, g_exOut); g_exIn = f; }
    else if (g_drag == DRAG_OUT) { f = std::max(f, g_exIn); g_exOut = f; }
    if (f != g_frame || g_playing) later([f] { dlgSeek(f); });
  }
  for (const Rect* h : { &hi, &ho }) {
    fillRect(*h, C_ACCENT, 4 * S);
    fillRect({ h->x + h->w / 2 - 0.75f * S, h->y + 13 * S, 1.5f * S, h->h - 26 * S }, 0xFFFFFFFF);
  }
  fillRect({ xh - S, tr.y - 6 * S, 2 * S, tr.h + 12 * S }, 0xFFFFFFFF);
  A->noStroke(); A->fill(0xFFFFFFFF); A->ellipse(xh, tr.y - 6 * S, 9 * S, 9 * S);
  if (hi.in(g_mx, g_my) || ho.in(g_mx, g_my) || g_drag == DRAG_IN || g_drag == DRAG_OUT) g_cursor = LoadCursor(nullptr, IDC_SIZEWE);

  float ry = tr.b() + 30 * S;
  Rect pp = { lx, ry - 17 * S, 34 * S, 34 * S };
  if (button(pp, "", C_PANEL2, C_TEXT, 17)) later([] { dlgPlay(); });
  if (g_playing) iconPause(pp.x + pp.w / 2, pp.y + pp.h / 2, 13 * S, C_TEXT); else iconPlay(pp.x + pp.w / 2 + S, pp.y + pp.h / 2, 13 * S, C_TEXT);
  label(fmtTime(g_frame), pp.r() + 10 * S, ry, C_TEXT, F_MONO, 13);
  Rect all = { lx + lw - 58 * S, ry - 14 * S, 58 * S, 28 * S }, so = { all.x - 82 * S, all.y, 76 * S, 28 * S }, si = { so.x - 88 * S, all.y, 82 * S, 28 * S };
  if (button(si, "[ Start", C_PANEL2, C_TEXT)) dlgSetIn(g_frame);
  if (button(so, "End ]", C_PANEL2, C_TEXT)) dlgSetOut(g_frame);
  if (button(all, "All", g_exIn == 0 && g_exOut == total - 1 ? 0xFF24427E : C_PANEL2, C_TEXT)) { g_exIn = 0; g_exOut = total - 1; }
  int count = g_exOut - g_exIn + 1;
  snprintf(b, sizeof(b), "%s  \xE2\x80\x93  %s", fmtTime(g_exIn).c_str(), fmtTime(g_exOut + 1).c_str());
  float mid = (pp.r() + 80 * S + si.x) / 2;
  if (si.x - pp.r() > 240 * S) { label(b, mid, ry - 8 * S, C_TEXT, F_UI, 12, CENTER, CENTER); label("Space play  \xC2\xB7  I / O set start and end", mid, ry + 9 * S, C_FAINT, F_UI, 10.5f, CENTER, CENTER); }

  // ---- right: settings
  float x = c.r() - pad - sideW, y = c.y + 62 * S;
  bool nv = g_optEncoder == 0 && g_exNvenc;
  heading("FORMAT", x, y);
  if (card({ x, y + 11 * S, sideW, 44 * S }, "HEVC (H.265)", "Fastest export, smallest file", nv && g_optFormat == 0, nv)) g_optFormat = 0;
  if (card({ x, y + 61 * S, sideW, 44 * S }, "H.264", nv ? "Plays and edits everywhere" : "The only choice with this encoder", !nv || g_optFormat == 1, true)) g_optFormat = 1;
  y += 128 * S;
  heading("QUALITY", x, y);
  static const char* qn[] = { "Smaller file", "High", "Best" };
  int pos = 2 - g_optQuality;
  label(qn[pos], x + sideW, y, C_ACCENT, F_BOLD, 12, RIGHT, CENTER);
  Rect sl = { x + 8 * S, y + 18 * S, sideW - 16 * S, 6 * S };
  Rect slGrab = { x, sl.y - 10 * S, sideW, 26 * S };
  if (g_pressed && slGrab.in(g_mx, g_my)) g_drag = DRAG_QUALITY;
  if (g_drag == DRAG_QUALITY) g_optQuality = 2 - std::max(0, std::min(2, (int) std::lround((g_mx - sl.x) / sl.w * 2)));
  if (slGrab.in(g_mx, g_my)) g_cursor = LoadCursor(nullptr, IDC_HAND);
  float kx = sl.x + sl.w * (2 - g_optQuality) / 2;
  fillRect(sl, 0xFF27324C, 3 * S); fillRect({ sl.x, sl.y, kx - sl.x, sl.h }, C_ACCENT, 3 * S);
  A->noStroke(); A->fill(0xFF51607F); for (int i = 0; i < 3; i++) A->ellipse(sl.x + sl.w * i / 2, sl.y + sl.h / 2, 4 * S, 4 * S);
  A->fill(0xFFFFFFFF); A->ellipse(kx, sl.y + sl.h / 2, 15 * S, 15 * S);
  y += 54 * S;
  heading("ENCODER", x, y);
  static const char* en[] = { "Automatic", "Windows", "CPU only" };
  Rect drop = { x, y + 11 * S, sideW, 32 * S };
  if (button(drop, "", C_PANEL2, C_TEXT, 8)) later([] {
    popupMenu({ { L"Automatic (fastest)", [] { g_optEncoder = 0; }, true, g_optEncoder == 0 }, { L"Windows encoder", [] { g_optEncoder = 1; }, true, g_optEncoder == 1 },
                { L"CPU only", [] { g_optEncoder = 2; }, true, g_optEncoder == 2 } });
  });
  label(en[g_optEncoder], drop.x + 12 * S, drop.y + drop.h / 2, C_TEXT, F_BOLD, 12.5f);
  label(g_optEncoder == 0 ? (g_exNvenc ? "NVIDIA GPU" : "no NVIDIA GPU found") : g_optEncoder == 1 ? "slower" : "slower, works anywhere", drop.r() - 28 * S, drop.y + drop.h / 2, C_DIM, F_UI, 11, RIGHT, CENTER);
  A->noStroke(); A->fill(C_DIM); A->triangle(drop.r() - 18 * S, drop.y + 14 * S, drop.r() - 10 * S, drop.y + 14 * S, drop.r() - 14 * S, drop.y + 19 * S);
  y += 62 * S;
  heading("SAVE AS", x, y);
  Rect file = { x, y + 11 * S, sideW, 44 * S };
  if (button(file, "", C_PANEL2, C_TEXT, 8)) later([] { exportBrowse(); });
  size_t slash = g_optPath.find_last_of("\\/");
  std::string name = g_optPath.substr(slash + 1), dir = g_optPath.substr(0, slash + 1);
  A->clip(file.x, file.y, file.w - 8 * S, file.h);
  label(name, file.x + 12 * S, file.y + 15 * S, C_TEXT, F_BOLD, 12.5f);
  if (textW(dir, F_UI, 10.5f) > file.w - 24 * S) {
    while (dir.size() > 4 && textW("..." + dir, F_UI, 10.5f) > file.w - 24 * S) { size_t k = 1; while (k < dir.size() && (dir[k] & 0xC0) == 0x80) k++; dir.erase(0, k); }
    dir = "..." + dir;
  }
  label(dir, file.x + 12 * S, file.y + 31 * S, C_DIM, F_UI, 10.5f);
  A->clip(0, 0, 0, 0);
  bool exists = fileExists(g_optPath);
  if (exists) label("Replaces the existing file", x, file.b() + 12 * S, C_YELLOW, F_UI, 11);

  Rect ok = { x, c.b() - pad - 42 * S, sideW, 42 * S };
  std::string sum = fmtTime(count) + "  \xC2\xB7  " + fmtInt(count) + (count == 1 ? " frame" : " frames");
  if (g_exRate > 0 && g_exRateKey == rateKey()) { int secs = std::max(1, (int) std::lround(count / g_exRate)); sum += "  \xC2\xB7  about " + (secs < 60 ? std::to_string(secs) + " s" : fmtClock(secs)); }
  label(sum, x + sideW / 2, ok.y - 13 * S, C_DIM, F_UI, 11.5f, CENTER, CENTER);
  if (button(ok, "", C_ACCENT, 0xFFFFFFFF, 9)) later([] { exportConfirm(); });
  label(g_exIn == 0 && g_exOut == total - 1 ? "Export" : "Export selection", ok.x + ok.w / 2, ok.y + ok.h / 2, 0xFFFFFFFF, F_BOLD, 14, CENTER, CENTER);
}

static void render() {
  if (g_inRender) { g_dirty = true; return; }
  g_inRender = true;
  RECT cr; GetClientRect(g_wnd, &cr);
  g_W = std::max(1L, cr.right); g_H = std::max(1L, cr.bottom);
  g_cursor = nullptr;
  engine::saveStyle();
  engine::targetWindow(g_W, g_H);
  // while the export screen is up nothing behind it reacts (the window's own buttons still do)
  float mx = g_mx, my = g_my; bool pressed = g_pressed, released = g_released, rclick = g_rclick; float wheel = g_wheel;
  bool modal = g_exDialog && !(my >= 0 && my < 40 * S && mx > g_W - 150 * S);
  if (modal) { g_mx = g_my = -1; g_pressed = g_released = g_rclick = false; g_wheel = 0; }
  A->background(C_BG);
  float titleH = 40 * S, sideW = 220 * S, conH = g_showConsole ? std::max(90 * S, std::min(g_conH * S, g_H - titleH - 220 * S)) : 30 * S;
  float bodyY = titleH, bodyH = g_H - titleH - conH;
  float restX = sideW, restW = g_W - sideW;
  float codeW = g_showCode ? std::max(260 * S, std::min(restW - 300 * S, restW * g_codeFrac)) : 0;
  Rect side = { 0, bodyY, sideW, (float) g_H - titleH };
  Rect prev = { restX, bodyY, restW - codeW, bodyH };
  Rect codeHead = { prev.r(), bodyY, codeW, 34 * S };
  Rect codeBody = { prev.r(), codeHead.b(), codeW, bodyH - codeHead.h };
  Rect con = { restX, bodyY + bodyH, restW, conH };
  Rect split = { prev.r() - 3 * S, bodyY, 6 * S, bodyH };
  if (g_showConsole) {   // drag the console's top edge
    Rect grip = { restX, con.y - 3 * S, restW, 7 * S };
    if (g_pressed && grip.in(g_mx, g_my)) g_drag = DRAG_CON;
    if (g_drag == DRAG_CON) g_conH = std::max(90.f, (g_H - g_my) / S);
  }
  drawSidebar(side);
  drawPreview(prev);
  g_editorDirty = g_ed.version() != g_savedVersion;
  if (g_showCode) {
    drawCodeHeader(codeHead);
    fillRect({ prev.r() - 1, bodyY, 1, bodyH }, C_BORDER);
    if (split.in(g_mx, g_my) || g_drag == DRAG_SPLIT) g_cursor = LoadCursor(nullptr, IDC_SIZEWE);
    if (g_pressed && split.in(g_mx, g_my)) g_drag = DRAG_SPLIT;
    if (g_drag == DRAG_SPLIT) g_codeFrac = std::max(0.15f, std::min(0.8f, (restX + restW - g_mx) / restW));
  }
  {
    drawConsole(con);
    if (g_showConsole && (g_drag == DRAG_CON || (g_drag == DRAG_NONE && Rect{ restX, con.y - 3 * S, restW, 7 * S }.in(g_mx, g_my)))) {
      g_cursor = LoadCursor(nullptr, IDC_SIZENS); fillRect({ con.x, con.y - 1, con.w, 2 * S }, C_ACCENT);
    }
  }
  g_codeHeadRect = g_showCode ? codeHead : Rect();
  if (g_showCode) {
    g_ed.setScale(S);
    g_ed.draw(codeBody.x, codeBody.y, codeBody.w, codeBody.h, g_edFocus && GetForegroundWindow() == g_wnd);
    if (g_ed.contains(g_mx, g_my) && g_drag == DRAG_NONE) g_cursor = g_ed.cursorAt(g_mx, g_my, GetKeyState(VK_CONTROL) < 0);
  } else g_ed.draw(-10000, -10000, 0, 0, false);
  drawTitleBar(titleH);
  if (modal) { g_mx = mx; g_my = my; g_pressed = pressed; g_released = released; g_rclick = rclick; g_wheel = wheel; g_cursor = nullptr; }
  if (g_exDialog) drawExportDialog();
  engine::flushNow();
  engine::targetCanvas();
  engine::restoreStyle();
  SwapBuffers(g_dc);
  if (g_cursor) SetCursor(g_cursor); else SetCursor(LoadCursor(nullptr, IDC_ARROW));
  g_dirty = false;
  g_inRender = false;
  if (!g_later.empty()) {
    auto q = std::move(g_later); g_later.clear();
    for (auto& f : q) f();
    g_dirty = true;
  }
}

// ---------------------------------------------------------------- window
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
  switch (m) {
    case WM_NCCALCSIZE:
      if (wp) {
        if (IsZoomed(h)) {   // keep the content on screen when maximized
          NCCALCSIZE_PARAMS* p = (NCCALCSIZE_PARAMS*) lp;
          UINT dpi = GetDpiForWindow(h);
          int f = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          p->rgrc[0].left += f; p->rgrc[0].right -= f; p->rgrc[0].top += f; p->rgrc[0].bottom -= f;
        }
        return 0;
      }
      break;
    case WM_NCHITTEST: {
      POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt);
      RECT rc; GetClientRect(h, &rc);
      int b = (int) (6 * S);
      if (!IsZoomed(h)) {
        bool l = pt.x < b, r = pt.x >= rc.right - b, t = pt.y < b, bo = pt.y >= rc.bottom - b;
        if (t && l) return HTTOPLEFT; if (t && r) return HTTOPRIGHT; if (bo && l) return HTBOTTOMLEFT; if (bo && r) return HTBOTTOMRIGHT;
        if (l) return HTLEFT; if (r) return HTRIGHT; if (t) return HTTOP; if (bo) return HTBOTTOM;
      }
      if (pt.y < 40 * S) {
        for (auto& r : g_titleHot) if (r.in((float) pt.x, (float) pt.y)) return HTCLIENT;
        return HTCAPTION;
      }
      return HTCLIENT;
    }
    case WM_GETMINMAXINFO: { MINMAXINFO* mm = (MINMAXINFO*) lp; mm->ptMinTrackSize = { (LONG) (960 * S), (LONG) (600 * S) }; return 0; }
    case WM_SIZE: if (g_dc && wp != SIZE_MINIMIZED) render(); return 0;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); if (g_dc) render(); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_DPICHANGED: {
      S = HIWORD(wp) / 96.0f;
      RECT* r = (RECT*) lp; SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) { SetCursor(g_cursor ? g_cursor : LoadCursor(nullptr, IDC_ARROW)); return TRUE; } break;
    case WM_MOUSEMOVE: {
      g_mx = (float) GET_X_LPARAM(lp); g_my = (float) GET_Y_LPARAM(lp);
      TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 }; TrackMouseEvent(&tme);
      g_ed.mouseMove(g_mx, g_my, GetKeyState(VK_CONTROL) < 0);
      // while playing, the main loop redraws on every refresh anyway; an extra redraw here would show the same frame twice
      if (g_playing || g_exporting) g_dirty = true; else render();
      return 0;
    }
    case WM_MOUSELEAVE: if (!g_mdown) { g_mx = g_my = -1; render(); } return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
      g_mx = g_downX = (float) GET_X_LPARAM(lp); g_my = g_downY = (float) GET_Y_LPARAM(lp);
      g_mdown = true; g_pressed = true; SetCapture(h);
      if (g_rename >= 0 && !g_renameRect.in(g_mx, g_my)) renameCommit();
      g_dblclick = m == WM_LBUTTONDBLCLK; g_searchFocus = false;   // drawSidebar gives it back when the click is in the box
      if (g_exDialog) { render(); g_pressed = false; g_dblclick = false; return 0; }
      if (g_showCode && g_ed.contains(g_mx, g_my)) { g_edFocus = true; g_ed.mouseDown(g_mx, g_my, GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_CONTROL) < 0); }
      else if (!g_codeHeadRect.in(g_mx, g_my)) g_edFocus = false;
      render(); g_pressed = false; g_dblclick = false; return 0;
    case WM_LBUTTONUP:
      g_mx = (float) GET_X_LPARAM(lp); g_my = (float) GET_Y_LPARAM(lp);
      g_mdown = false; g_released = true; ReleaseCapture(); g_ed.mouseUp(); render(); g_released = false; g_drag = DRAG_NONE; g_downX = g_downY = -1; render(); return 0;
    case WM_MBUTTONDOWN:
      g_mx = (float) GET_X_LPARAM(lp); g_my = (float) GET_Y_LPARAM(lp); g_pressed = true; SetCapture(h); render(); g_pressed = false; return 0;
    case WM_MBUTTONUP: ReleaseCapture(); g_drag = DRAG_NONE; render(); return 0;
    case WM_RBUTTONDOWN:
      g_mx = (float) GET_X_LPARAM(lp); g_my = (float) GET_Y_LPARAM(lp);
      if (g_rename >= 0) renameCommit();
      if (!g_exDialog && g_showCode && g_ed.contains(g_mx, g_my)) { g_edFocus = true; g_searchFocus = false; g_ed.rightClick(g_mx, g_my); }
      render(); return 0;
    case WM_RBUTTONUP:
      g_mx = (float) GET_X_LPARAM(lp); g_my = (float) GET_Y_LPARAM(lp); g_rclick = true;
      if (!g_exDialog && g_showCode && g_ed.contains(g_mx, g_my)) later([] { editorMenu(); });
      render(); g_rclick = false; return 0;
    case WM_MOUSEWHEEL: {
      if (g_exDialog) return 0;
      POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt);
      g_mx = (float) pt.x; g_my = (float) pt.y;
      if (g_showCode && g_ed.contains(g_mx, g_my)) { g_ed.wheel(GET_WHEEL_DELTA_WPARAM(wp) / 120.0f, GetKeyState(VK_SHIFT) < 0); render(); return 0; }
      g_wheel = GET_WHEEL_DELTA_WPARAM(wp) / 120.0f; render(); g_wheel = 0; return 0;
    }
    case WM_MOUSEHWHEEL: {
      if (g_exDialog) return 0;
      POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt);
      if (g_showCode && g_ed.contains((float) pt.x, (float) pt.y)) { g_ed.wheel(-GET_WHEEL_DELTA_WPARAM(wp) / 120.0f, true); render(); }
      return 0;
    }
    case WM_CHAR: {
      if (g_exDialog) return 0;
      static uint32_t hi = 0;
      uint32_t c = (uint32_t) wp;
      if (c >= 0xD800 && c < 0xDC00) { hi = c; return 0; }
      if (c >= 0xDC00 && c < 0xE000 && hi) { c = 0x10000 + ((hi - 0xD800) << 10) + (c - 0xDC00); hi = 0; }
      if (g_rename >= 0) {
        if (c == 13) renameCommit();
        else if (c == 27) g_rename = -1;
        else g_renameBox.chr(c);
        render(); return 0;
      }
      if (g_searchFocus) {
        updateView();
        if (c == 13) { if (!g_view.empty()) { int i = g_view[g_searchPick]; g_search.set(L""); g_searchFocus = false; openSketch(i, false); g_sideReveal = true; } }
        else if (c == 27) { if (g_search.t.empty()) g_searchFocus = false; else { g_search.set(L""); g_searchPick = 0; } }
        else if (c == 8 || c >= 32) { g_search.chr(c); g_searchPick = 0; g_sideScroll = 0; }
        render(); return 0;
      }
      if (g_edFocus && g_showCode && !(GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0)) { g_ed.chr(c); render(); }
      return 0;
    }
    case WM_SYSKEYDOWN:
      if (g_exDialog) break;
      if (g_edFocus && g_showCode && g_ed.key((int) wp, GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0, true)) { render(); return 0; }
      break;
    case WM_KEYUP:
      if (wp == VK_CONTROL) { g_ed.mouseMove(g_mx, g_my, false); render(); }
      return 0;
    case WM_KEYDOWN: {
      bool ctrl = GetKeyState(VK_CONTROL) < 0;
      if (g_exDialog) {
        int second = GetKeyState(VK_SHIFT) < 0 ? (int) (engine::frameRateValue() + 0.5f) : 1;
        if (wp == VK_ESCAPE) exportClose();
        else if (wp == VK_RETURN) exportConfirm();
        else if (wp == VK_SPACE) dlgPlay();
        else if (wp == 'I') dlgSetIn(g_frame);
        else if (wp == 'O') dlgSetOut(g_frame);
        else if (wp == VK_LEFT) dlgSeek(g_frame - second);
        else if (wp == VK_RIGHT) dlgSeek(g_frame + second);
        else if (wp == VK_HOME) dlgSeek(g_exIn);
        else if (wp == VK_END) dlgSeek(g_exOut);
        render(); return 0;
      }
      bool shift = GetKeyState(VK_SHIFT) < 0;
      if (g_rename >= 0) { g_renameBox.key((int) wp, ctrl, shift); render(); return 0; }   // letters, Enter and Esc come through WM_CHAR
      if (ctrl && wp == 'P') { searchStart(); render(); return 0; }
      if (ctrl && (wp == VK_NEXT || wp == VK_PRIOR)) { stepSketch(wp == VK_NEXT ? 1 : -1); render(); return 0; }
      if (g_searchFocus) {
        if (wp == VK_DOWN || wp == VK_UP) { g_searchPick += wp == VK_DOWN ? 1 : -1; g_pickReveal = true; updateView(); render(); return 0; }
        if (g_search.key((int) wp, ctrl, shift)) { if (wp == 'V' || wp == 'X' || wp == 'Z' || wp == VK_DELETE) g_searchPick = 0; render(); return 0; }
        if (!ctrl && wp != VK_F2 && wp != VK_F5 && !(wp == VK_ESCAPE && g_exporting)) { render(); return 0; }
      }
      if (g_conFocus && ctrl && (wp == 'C' || wp == 'A')) { if (wp == 'C') conCopy(); else conSelectAll(); render(); return 0; }
      if (g_conFocus && wp == VK_ESCAPE && g_conSelA >= 0 && !g_exporting) { g_conSelA = g_conSelB = -1; render(); return 0; }
      if (ctrl && (wp == '0' || wp == VK_NUMPAD0)) setZoom(0);
      else if (ctrl && (wp == '1' || wp == VK_NUMPAD1)) setZoom(1);
      else if (wp == VK_F2 && g_open >= 0 && !g_exporting) renameStart(g_open);
      else if (ctrl && wp == 'R') runSketch(AfterBuild::Restart);
      else if (ctrl && wp == 'S') { saveEditor(); if (g_loaded) runSketch(AfterBuild::Keep); }
      else if (ctrl && wp == 'E') exportStart();
      else if (ctrl && wp == 'N') newSketch();
      else if (wp == VK_F5) runSketch(AfterBuild::Restart);
      else if (wp == VK_ESCAPE && g_exporting) g_exportCancel = true;
      else if (g_edFocus && g_showCode) {
        if (wp == VK_CONTROL) g_ed.mouseMove(g_mx, g_my, true);
        else g_ed.key((int) wp, ctrl, GetKeyState(VK_SHIFT) < 0, false);
      }
      else if (g_loaded && !g_exporting) {
        if (wp == VK_SPACE) { if (g_frame >= engine::length() - 1 && !g_playing) seekTo(0); g_playing = !g_playing; startPlayClock(); }
        else if (wp == VK_RIGHT) { g_playing = false; if (g_frame + 1 < engine::length()) drawFrame(g_frame + 1); }
        else if (wp == VK_LEFT) { g_playing = false; seekTo(g_frame - 1); }
        else if (wp == VK_HOME) { g_playing = false; seekTo(0); }
        else if (wp == VK_END) { g_playing = false; seekTo(engine::length() - 1); }
      }
      if (wp == VK_ESCAPE && g_exporting) g_exportCancel = true;
      render(); return 0;
    }
    case WM_APP + 1:
      switch (wp) {
        case CMD_RUN: runSketch(AfterBuild::Restart); break;
        case CMD_SAVE: saveEditor(); if (g_loaded) runSketch(AfterBuild::Keep); break;
        case CMD_EXPORT: exportStart(); break;
        case 7 /* test hook: press the Export button of the options screen */: exportConfirm(); break;
        case CMD_NEW: newSketch(); break;
        case 6 /* test hook: export without the dialog */: g_exportPathOverride = g_root + "build\\ui_export_test.mp4"; exportStart(); g_exportPathOverride.clear(); break;
      }
      render(); return 0;
    case WM_CLOSE:
      g_editorDirty = g_ed.version() != g_savedVersion;
      if (g_exporting) { g_exportCancel = true; exportStep(); }
      if (g_editorDirty) {
        int r = MessageBoxW(h, L"Save changes to the sketch before closing?", L"Sketchbox", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDCANCEL) return 0;
        if (r == IDYES) saveEditor();
      }
      DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
  }
  return DefWindowProcW(h, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  // the app lives in <root>\bin\Sketchbox.exe; sketches in <root>\sketches
  wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::string p = U(exe); p = p.substr(0, p.find_last_of("\\/"));
  if (dirExists(p + "\\..\\include")) p = p.substr(0, p.find_last_of("\\/"));
  g_root = p + "\\"; g_sketchDir = g_root + "sketches\\";
  CreateDirectoryW(W(g_sketchDir).c_str(), nullptr);
  builder::prepare(g_root + "include");
  // dark right-click menus (uxtheme SetPreferredAppMode(ForceDark), exported by ordinal only)
  if (HMODULE ux = LoadLibraryW(L"uxtheme.dll")) if (auto mode = (int (WINAPI*)(int)) GetProcAddress(ux, MAKEINTRESOURCEA(135))) mode(2);
  bool quiet = GetEnvironmentVariableW(L"SKETCHBOX_TEST", nullptr, 0) > 0;   // automated tests: open behind other windows

  WNDCLASSEXW wc = { sizeof(wc) };
  wc.style = CS_OWNDC | CS_DBLCLKS; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"Sketchbox";
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hIcon = LoadIcon(inst, MAKEINTRESOURCE(1));
  wc.hIconSm = (HICON) LoadImageW(inst, MAKEINTRESOURCE(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  RegisterClassExW(&wc);
  UINT dpi = GetDpiForSystem(); S = dpi / 96.0f;
  RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
  int ww = std::min((int) (1500 * S), (int) (wa.right - wa.left) - 40), wh = std::min((int) (900 * S), (int) (wa.bottom - wa.top) - 40);
  g_wnd = CreateWindowExW(0, L"Sketchbox", L"Sketchbox", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                          wa.left + ((wa.right - wa.left) - ww) / 2, wa.top + ((wa.bottom - wa.top) - wh) / 2, ww, wh, nullptr, nullptr, inst, nullptr);
  S = GetDpiForWindow(g_wnd) / 96.0f;
  MARGINS mg = { 0, 0, 1, 0 }; DwmExtendFrameIntoClientArea(g_wnd, &mg);
  BOOL dark = TRUE; DwmSetWindowAttribute(g_wnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
  SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
  HGLRC rc;
  if (!glCreateContextFor(g_wnd, &g_dc, &rc)) { MessageBoxW(nullptr, L"Could not start OpenGL 3.3. Update the graphics driver.", L"Sketchbox", MB_ICONERROR); return 1; }
  engine::setLogCallback(engineLog);
  if (!engine::init()) { MessageBoxW(nullptr, W(engine::takeErrors()).c_str(), L"Sketchbox: renderer failed", MB_ICONERROR); return 1; }
  A = engine::api();
  {
    PImage big = A->loadImage((g_root + "assets\\icon_256.png").c_str());
    if (big.ok()) { I_LOGO = A->resizeImage(big, (int) std::round(24 * S), (int) std::round(24 * S)); I_LOGO_BIG = A->resizeImage(big, (int) std::round(88 * S), (int) std::round(88 * S)); }
  }
  F_UI = A->loadFont("Segoe UI"); F_BOLD = A->loadFont("Segoe UI Semibold"); F_MONO = A->loadFont("Consolas");
  // code font: JetBrains Mono if installed (machine or user fonts), then Cascadia Mono, then Consolas
  {
    wchar_t la[MAX_PATH]; std::string user = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH) ? U(la) + "\\Microsoft\\Windows\\Fonts\\" : "";
    for (std::string f : { user + "JetBrainsMono-Regular.ttf", user + "JetBrainsMono-VariableFont_wght.ttf", std::string("C:\\Windows\\Fonts\\JetBrainsMono-Regular.ttf"),
                           std::string("C:\\Windows\\Fonts\\CascadiaMono.ttf") })
      if (!F_CODE.ok() && fileExists(f)) F_CODE = A->loadFont(f.c_str());
    if (!F_CODE.ok()) F_CODE = F_MONO;
  }
  if (!F_BOLD.ok()) F_BOLD = F_UI;
  if (!F_MONO.ok()) F_MONO = F_UI;
  engine::markHostResources();
  glSetSwapInterval(1);
  g_ed.init(A, F_CODE, F_UI, g_root + "include\\sketchbox.h");
  g_ed.setScale(S);
  loadOptions(); loadSidebar();
  scanSketches();
  consoleAdd("Sketchbox ready. Sketches folder: " + g_sketchDir, C_DIM);
  if (quiet) { ShowWindow(g_wnd, SW_SHOWNOACTIVATE); SetWindowPos(g_wnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); }
  else ShowWindow(g_wnd, SW_SHOW);
  if (!g_sketches.empty()) {
    int pick = 0;
    std::string last = readFile(g_root + "last_sketch.txt");
    for (int i = 0; i < (int) g_sketches.size(); i++) if (g_sketches[i].name == last) pick = i;
    openSketch(pick, false);
  }
  bool pendingRun = false;
  MSG msg;
  for (;;) {
    bool busy = g_playing || g_exporting || builder::busy() || g_status == "Waiting for compiler";
    bool edLive = g_showCode && (g_ed.needsFrames() || (g_edFocus && GetForegroundWindow() == g_wnd));
    if (!busy && !g_dirty && !edLive) MsgWaitForMultipleObjects(0, nullptr, FALSE, 250, QS_ALLINPUT);
    else if (!busy && !g_dirty && edLive && !g_ed.needsFrames()) MsgWaitForMultipleObjects(0, nullptr, FALSE, 33, QS_ALLINPUT);   // caret blink
    if (edLive) g_dirty = true;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT) {
        if (g_open >= 0 && !quiet) writeFile(g_root + "last_sketch.txt", g_sketches[g_open].name);
        unloadSketch();
        while (!g_cache.empty()) dropCached(g_cache.begin()->first);
        return 0;
      }
      TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    if (g_status == "Waiting for compiler" && builder::ready()) { pendingRun = true; }
    if (pendingRun) { pendingRun = false; runSketch(g_afterBuild); }
    builder::Result br;
    if (builder::poll(br)) onBuilt(br);
    if (!g_playing && now() - g_lastScan > 2) autoScan();
    // watch the open file for edits made in another editor
    if (g_open >= 0 && now() - g_lastWatch > 0.5) {
      g_lastWatch = now();
      uint64_t t = mtime(g_sketches[g_open].cpp);
      if (t && t != g_fileTime) {
        if (!g_editorDirty) {
          editorLoad(g_sketches[g_open].cpp, true);
          consoleAdd("Reloaded " + g_sketches[g_open].name + " (changed on disk).", C_DIM);
          if (g_loaded) runSketch(AfterBuild::Keep);
        } else { g_fileTime = t; consoleAdd("The file changed on disk, but you have unsaved edits here; keeping yours.", C_YELLOW); }
      }
    }
    if (g_exporting) { exportStep(); render(); continue; }
    if (g_playing && g_loaded) {
      double t = nextVblank();
      int len = g_exDialog ? std::min(engine::length(), g_exOut + 1) : engine::length();
      int target = g_playFrame0 + (int) std::floor((t - g_playT0) * engine::frameRateValue() + 0.5);
      int drawn = 0;
      while (g_frame < target && g_frame + 1 < len && drawn < 30 && g_loaded) { drawFrame(g_frame + 1); drawn++; }
      if (drawn == 30) startPlayClock();          // the sketch is slower than real time: don't spiral
      if (g_exDialog && g_frame >= g_exOut) { seekTo(g_exIn); startPlayClock(); }   // the export screen loops the selection
      else if (g_frame + 1 >= len) g_playing = false;
      render();
      continue;
    }
    if (g_dirty || builder::busy()) render();
  }
}
