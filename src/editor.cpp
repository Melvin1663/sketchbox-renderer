#include "editor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static const int TAB = 4;          // a tab character's width in columns
static const int INDENT = 2;       // spaces per indent level (Tab key)
static const int MAX_UNDO = 300;

// colours (VS Code dark-like)
static const color E_BG = 0xFF111A2B, E_GUTTER = 0xFF111A2B, E_LN = 0xFF4E5A73, E_LN_CUR = 0xFFC9D1E0, E_CURLINE = 0x0CFFFFFF;
static const color E_SEL = 0xFF264F78, E_SEL_UNFOCUSED = 0xFF2A3550, E_CARET = 0xFFE8E8E8, E_TEXT = 0xFFD4D4D4;
static const color C_KW = 0xFF569CD6, C_TYPE = 0xFF4EC9B0, C_STR = 0xFFCE9178, C_NUM = 0xFFB5CEA8, C_COM = 0xFF6A9955, C_PRE = 0xFFC586C0;
static const color C_FN = 0xFFDCDCAA, C_CONST = 0xFF4FC1FF, C_API = 0xFFDCDCAA;

static inline color withAlpha(color c, float a) { int ai = (int) std::max(0.f, std::min(255.f, a)); return (c & 0xFFFFFF) | (uint32_t) ai << 24; }
static double nowSec() { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double) t.QuadPart / f.QuadPart; }

static std::string u8(const std::u32string& s, size_t a = 0, size_t b = std::u32string::npos) {
  std::string o; b = std::min(b, s.size());
  for (size_t i = a; i < b; i++) {
    uint32_t c = s[i];
    if (c < 0x80) o += (char) c;
    else if (c < 0x800) { o += (char) (0xC0 | c >> 6); o += (char) (0x80 | (c & 63)); }
    else if (c < 0x10000) { o += (char) (0xE0 | c >> 12); o += (char) (0x80 | (c >> 6 & 63)); o += (char) (0x80 | (c & 63)); }
    else { o += (char) (0xF0 | c >> 18); o += (char) (0x80 | (c >> 12 & 63)); o += (char) (0x80 | (c >> 6 & 63)); o += (char) (0x80 | (c & 63)); }
  }
  return o;
}
static std::u32string u32(const std::string& s) {
  std::u32string o; const unsigned char* p = (const unsigned char*) s.c_str(); const unsigned char* e = p + s.size();
  while (p < e) {
    uint32_t c = *p++;
    if (c >= 0xF0 && p + 2 < e) { c = (c & 7) << 18 | (p[0] & 63) << 12 | (p[1] & 63) << 6 | (p[2] & 63); p += 3; }
    else if (c >= 0xE0 && p + 1 < e) { c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && p < e) { c = (c & 31) << 6 | (p[0] & 63); p += 1; }
    o.push_back(c);
  }
  return o;
}
static bool isWordCh(uint32_t c) { return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80; }
static bool isSpace(uint32_t c) { return c == ' ' || c == '\t'; }

static const char* KEYWORDS[] = { "if", "else", "for", "while", "do", "return", "break", "continue", "switch", "case", "default", "struct", "class", "const",
  "static", "inline", "auto", "void", "int", "float", "double", "bool", "char", "true", "false", "nullptr", "new", "delete", "using", "namespace", "template",
  "typename", "unsigned", "long", "short", "sizeof", "enum", "public", "private", "protected", "virtual", "override", "this", "operator", "constexpr",
  "extern", "typedef", "static_cast", "goto", "signed", "uint8_t", "uint32_t", "int64_t", "uint64_t", "int32_t", "size_t" };
static const char* TYPES[] = { "color", "PImage", "PFont", "std", "string", "u32string", "vector", "map", "unordered_map", "set", "pair", "array", "function" };
static bool inList(const std::u32string& w, const char* const* list, size_t n) {
  for (size_t i = 0; i < n; i++) {
    const char* k = list[i]; size_t j = 0;
    for (; j < w.size() && k[j]; j++) if ((uint32_t) (unsigned char) k[j] != w[j]) break;
    if (j == w.size() && !k[j]) return true;
  }
  return false;
}

// ---------------------------------------------------------------- setup
void CodeEditor::init(SbApi* api, PFont mono, PFont ui, const std::string& apiHeaderPath) {
  A = api; mono_ = mono; ui_ = ui;
  // hover help: the inline wrappers in sketchbox.h, with their trailing comments
  FILE* f = nullptr;
  if (fopen_s(&f, apiHeaderPath.c_str(), "rb") == 0 && f) {
    char buf[1024];
    while (fgets(buf, sizeof(buf), f)) {
      std::string ln = buf;
      while (!ln.empty() && (ln.back() == '\n' || ln.back() == '\r')) ln.pop_back();
      size_t p = ln.find("inline ");
      if (p == std::string::npos || p > 2) continue;
      size_t paren = ln.find('(');
      if (paren == std::string::npos) continue;
      size_t ns = paren; while (ns > 0 && isWordCh((unsigned char) ln[ns - 1])) ns--;
      std::string name = ln.substr(ns, paren - ns);
      // signature = text before the body; comment = text after "//"
      size_t body = ln.find(" {", paren);
      std::string sig = ln.substr(p + 7, (body == std::string::npos ? ln.size() : body) - (p + 7));
      size_t cm = ln.find("//");
      if (cm != std::string::npos) sig += "    // " + ln.substr(cm + 2 + (ln.size() > cm + 2 && ln[cm + 2] == ' ' ? 1 : 0));
      apiHelp_[u32(name)].push_back(sig);
    }
    fclose(f);
  }
}

void CodeEditor::setText(const std::string& s, bool keepUndo) {
  if (keepUndo) pushUndo(0); else { undo_.clear(); redo_.clear(); }
  lines_.clear();
  std::u32string all = u32(s), ln;
  for (size_t i = 0; i < all.size(); i++) {
    uint32_t c = all[i];
    if (c == '\r') { if (i + 1 < all.size() && all[i + 1] == '\n') i++; lines_.push_back(ln); ln.clear(); }
    else if (c == '\n') { lines_.push_back(ln); ln.clear(); }
    else ln.push_back(c);
  }
  lines_.push_back(ln);
  cur_ = clampPos(keepUndo ? cur_ : EdPos()); anchor_ = cur_;
  if (!keepUndo) { scrollY_ = targetY_ = 0; scrollX_ = targetX_ = 0; }
  changed();
}

std::string CodeEditor::text(bool crlf) const {
  std::string o;
  for (size_t i = 0; i < lines_.size(); i++) { o += u8(lines_[i]); if (i + 1 < lines_.size()) o += crlf ? "\r\n" : "\n"; }
  return o;
}

void CodeEditor::changed() { version_++; stateDirty_ = true; if (findOpen_) refreshFind(false, true); }

// ---------------------------------------------------------------- positions
EdPos CodeEditor::clampPos(EdPos p) const {
  p.line = std::max(0, std::min(p.line, (int) lines_.size() - 1));
  p.col = std::max(0, std::min(p.col, (int) lines_[p.line].size()));
  return p;
}
int CodeEditor::vcol(int line, int col) const {
  const std::u32string& l = lines_[line]; int v = 0;
  for (int i = 0; i < col && i < (int) l.size(); i++) v = l[i] == '\t' ? (v / TAB + 1) * TAB : v + engine::uiCells(mono_, l[i]);
  return v;
}
int CodeEditor::colFromVcol(int line, float vc) const {
  const std::u32string& l = lines_[line]; int v = 0;
  for (int i = 0; i < (int) l.size(); i++) {
    int nv = l[i] == '\t' ? (v / TAB + 1) * TAB : v + engine::uiCells(mono_, l[i]);
    if (vc < nv) return (vc - v) * 2 >= (nv - v) ? i + 1 : i;   // nearest edge
    v = nv;
  }
  return (int) l.size();
}
EdPos CodeEditor::posAt(float x, float y) const {
  EdPos p;
  p.line = (int) std::floor((y - Y + scrollY_) / lh_);
  if (p.line < 0) return { 0, 0 };
  if (p.line >= (int) lines_.size()) { p.line = (int) lines_.size() - 1; p.col = (int) lines_[p.line].size(); return p; }
  float vx = (x - textX_ + scrollX_) / cw_;
  p.col = colFromVcol(p.line, vx);
  return p;
}
std::u32string CodeEditor::getRange(EdPos a, EdPos b) const {
  if (b < a) std::swap(a, b);
  if (a.line == b.line) return lines_[a.line].substr(a.col, b.col - a.col);
  std::u32string o = lines_[a.line].substr(a.col);
  for (int l = a.line + 1; l < b.line; l++) { o += U'\n'; o += lines_[l]; }
  o += U'\n'; o += lines_[b.line].substr(0, b.col);
  return o;
}
EdPos CodeEditor::replaceRange(EdPos a, EdPos b, const std::u32string& t) {
  if (b < a) std::swap(a, b);
  a = clampPos(a); b = clampPos(b);
  std::u32string head = lines_[a.line].substr(0, a.col), tail = lines_[b.line].substr(b.col);
  std::vector<std::u32string> ins(1);
  for (uint32_t c : t) { if (c == '\n') ins.emplace_back(); else if (c != '\r') ins.back().push_back(c); }
  EdPos end{ a.line + (int) ins.size() - 1, (int) ins.back().size() + (ins.size() == 1 ? (int) head.size() : 0) };
  ins.front() = head + ins.front();
  ins.back() += tail;
  lines_.erase(lines_.begin() + a.line, lines_.begin() + b.line + 1);
  lines_.insert(lines_.begin() + a.line, ins.begin(), ins.end());
  // compile errors stay with their text when lines are added or removed above them
  int delta = (int) ins.size() - (b.line - a.line + 1);
  if (delta && !diag_.empty()) {
    std::map<int, std::string> d;
    for (auto& kv : diag_) { if (kv.first > b.line) d[kv.first + delta] = kv.second; else if (kv.first <= a.line) d[kv.first] = kv.second; }
    diag_.swap(d);
  }
  changed();
  return end;
}

// ---------------------------------------------------------------- undo
void CodeEditor::pushUndo(int kind) {
  double t = nowSec();
  bool merge = kind != 0 && kind == lastEditKind_ && t - lastEditTime_ < 1.0 && !undo_.empty();
  lastEditKind_ = kind; lastEditTime_ = t;
  redo_.clear();
  if (merge) return;
  undo_.push_back({ lines_, cur_, anchor_ });
  if ((int) undo_.size() > MAX_UNDO) undo_.erase(undo_.begin());
}
void CodeEditor::restore(Snap& s) { lines_ = s.lines; cur_ = clampPos(s.cur); anchor_ = clampPos(s.anchor); changed(); ensureVisible(); }

void CodeEditor::insertText(const std::u32string& t, int kind) {
  pushUndo(kind);
  EdPos a = selStart(), b = selEnd();
  cur_ = anchor_ = replaceRange(a, b, t);
  goalVcol_ = -1; ensureVisible();
}
void CodeEditor::deleteSelection() { if (hasSel()) { pushUndo(2); cur_ = anchor_ = replaceRange(selStart(), selEnd(), U""); ensureVisible(); } }

void CodeEditor::moveTo(EdPos p, bool shift) {
  cur_ = clampPos(p);
  if (!shift) anchor_ = cur_;
  lastEditKind_ = 0;
  ensureVisible();
}

float CodeEditor::maxScrollY() const { return std::max(0.f, (lines_.size() - 1) * lh_); }
void CodeEditor::ensureVisible() {
  lastActivity_ = nowSec();
  float cy = cur_.line * lh_;
  if (cy < targetY_) targetY_ = cy;
  if (cy + lh_ > targetY_ + Ht - lh_ * 0.5f) targetY_ = cy + lh_ - Ht + lh_ * 0.5f;
  targetY_ = std::max(0.f, std::min(targetY_, maxScrollY()));
  float cx = vcol(cur_.line, cur_.col) * cw_, viewW = Wd - (textX_ - X) - 16 * S;
  if (cx < targetX_ + cw_ * 2) targetX_ = std::max(0.f, cx - cw_ * 8);
  if (cx > targetX_ + viewW - cw_ * 2) targetX_ = cx - viewW + cw_ * 8;
}

// ---------------------------------------------------------------- syntax
void CodeEditor::recomputeState() {
  lineState_.assign(lines_.size(), 0);
  bool inBlock = false;
  for (size_t l = 0; l < lines_.size(); l++) {
    lineState_[l] = inBlock ? 1 : 0;
    const std::u32string& s = lines_[l];
    bool inStr = false; uint32_t q = 0;
    for (size_t i = 0; i < s.size(); i++) {
      uint32_t c = s[i];
      if (inBlock) { if (c == '*' && i + 1 < s.size() && s[i + 1] == '/') { inBlock = false; i++; } continue; }
      if (inStr) { if (c == '\\') i++; else if (c == q) inStr = false; continue; }
      if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') break;
      if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') { inBlock = true; i++; continue; }
      if (c == '"' || c == '\'') { inStr = true; q = c; }
    }
  }
  stateDirty_ = false;
}

void CodeEditor::lineSpans(int line, std::vector<Span>& out) const {
  out.clear();
  const std::u32string& s = lines_[line];
  int n = (int) s.size(), i = 0;
  bool inBlock = line < (int) lineState_.size() && lineState_[line];
  if (inBlock) {
    int e = 0; while (e + 1 < n && !(s[e] == '*' && s[e + 1] == '/')) e++;
    if (e + 1 < n) e += 2; else e = n;
    out.push_back({ 0, e, C_COM }); i = e;
  }
  int firstNonSpace = 0; while (firstNonSpace < n && isSpace(s[firstNonSpace])) firstNonSpace++;
  if (i == 0 && firstNonSpace < n && s[firstNonSpace] == '#') {   // preprocessor: directive coloured, then strings / <headers>
    int e = firstNonSpace + 1; while (e < n && isWordCh(s[e])) e++;
    out.push_back({ firstNonSpace, e, C_PRE }); i = e;
    while (i < n) {
      if (s[i] == '"' || s[i] == '<') { uint32_t close = s[i] == '"' ? '"' : '>'; int a = i++; while (i < n && s[i] != close) i++; i = std::min(n, i + 1); out.push_back({ a, i, C_STR }); }
      else if (s[i] == '/' && i + 1 < n && s[i + 1] == '/') { out.push_back({ i, n, C_COM }); i = n; }
      else i++;
    }
    return;
  }
  while (i < n) {
    uint32_t c = s[i];
    if (isSpace(c)) { i++; continue; }
    int a = i;
    if (c == '/' && i + 1 < n && s[i + 1] == '/') { out.push_back({ i, n, C_COM }); return; }
    if (c == '/' && i + 1 < n && s[i + 1] == '*') {
      i += 2; while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++;
      i = i + 1 < n ? i + 2 : n; out.push_back({ a, i, C_COM }); continue;
    }
    if (c == '"' || c == '\'') {
      i++; while (i < n && s[i] != c) { if (s[i] == '\\') i++; i++; }
      i = std::min(n, i + 1); out.push_back({ a, i, C_STR }); continue;
    }
    if ((c >= '0' && c <= '9') || (c == '.' && i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9')) {
      while (i < n && (isWordCh(s[i]) || s[i] == '.' || s[i] == '\'')) i++;
      out.push_back({ a, i, C_NUM }); continue;
    }
    if (isWordCh(c)) {
      while (i < n && isWordCh(s[i])) i++;
      std::u32string w = s.substr(a, i - a);
      if (inList(w, KEYWORDS, _countof(KEYWORDS))) out.push_back({ a, i, C_KW });
      else if (inList(w, TYPES, _countof(TYPES))) out.push_back({ a, i, C_TYPE });
      else {
        bool allCaps = w.size() > 1; for (uint32_t ch : w) if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_')) allCaps = false;
        int k = i; while (k < n && isSpace(s[k])) k++;
        if (allCaps) out.push_back({ a, i, C_CONST });
        else if (k < n && s[k] == '(') out.push_back({ a, i, apiHelp_.count(w) ? C_API : C_FN });
      }
      continue;
    }
    i++;
  }
}

bool CodeEditor::wordAt(EdPos p, int& a, int& b) const {
  if (p.line < 0 || p.line >= (int) lines_.size()) return false;
  const std::u32string& s = lines_[p.line];
  int i = std::min(p.col, (int) s.size());
  if ((i >= (int) s.size() || !isWordCh(s[i])) && i > 0 && isWordCh(s[i - 1])) i--;
  if (i >= (int) s.size() || !isWordCh(s[i])) return false;
  a = i; b = i;
  while (a > 0 && isWordCh(s[a - 1])) a--;
  while (b < (int) s.size() && isWordCh(s[b])) b++;
  return true;
}

bool CodeEditor::findMatchingBracket(EdPos& open, EdPos& close) const {
  auto at = [&](EdPos p) -> uint32_t { return p.col >= 0 && p.col < (int) lines_[p.line].size() ? lines_[p.line][p.col] : 0; };
  EdPos p = cur_; uint32_t c = at(p);
  auto isB = [](uint32_t ch) { return ch == '(' || ch == ')' || ch == '[' || ch == ']' || ch == '{' || ch == '}'; };
  if (!isB(c) && p.col > 0) { p.col--; c = at(p); }
  if (!isB(c)) return false;
  bool fwd = c == '(' || c == '[' || c == '{';
  uint32_t want = c == '(' ? ')' : c == ')' ? '(' : c == '[' ? ']' : c == ']' ? '[' : c == '{' ? '}' : '{';
  int depth = 0, steps = 0;
  EdPos q = p;
  while (steps++ < 200000) {
    uint32_t ch = at(q);
    if (ch == c) depth++;
    else if (ch == want && --depth == 0) { open = fwd ? p : q; close = fwd ? q : p; return true; }
    if (fwd) { q.col++; if (q.col >= (int) lines_[q.line].size()) { do { q.line++; } while (q.line < (int) lines_.size() && lines_[q.line].empty()); if (q.line >= (int) lines_.size()) return false; q.col = 0; } }
    else { q.col--; if (q.col < 0) { do { q.line--; } while (q.line >= 0 && lines_[q.line].empty()); if (q.line < 0) return false; q.col = (int) lines_[q.line].size() - 1; } }
  }
  return false;
}

// Ctrl+click: the first place the word is declared (a type-like word or * & > before it, then ( = ; , [ { or : after it)
bool CodeEditor::goToDefinition(const std::u32string& word) {
  static const char* notTypes[] = { "return", "else", "new", "delete", "case", "goto", "throw", "sizeof", "co_return", "using" };
  if (stateDirty_) recomputeState();
  std::vector<Span> sp;
  for (int l = 0; l < (int) lines_.size(); l++) {
    const std::u32string& s = lines_[l];
    lineSpans(l, sp);
    size_t from = 0;
    while ((from = s.find(word, from)) != std::u32string::npos) {
      int a = (int) from, b = a + (int) word.size(); from = b;
      if ((a > 0 && isWordCh(s[a - 1])) || (b < (int) s.size() && isWordCh(s[b]))) continue;
      bool inComment = false; for (auto& x : sp) if (a >= x.a && a < x.b && (x.c == C_COM || x.c == C_STR)) inComment = true;
      if (inComment) continue;
      int k = a - 1; while (k >= 0 && isSpace(s[k])) k--;
      if (k < 0) continue;
      bool typeBefore = false;
      if (s[k] == '*' || s[k] == '&' || s[k] == '>') typeBefore = true;
      else if (isWordCh(s[k])) {
        int e = k + 1, st = k; while (st > 0 && isWordCh(s[st - 1])) st--;
        std::u32string prev = s.substr(st, e - st);
        typeBefore = !inList(prev, notTypes, _countof(notTypes));
      }
      int j = b; while (j < (int) s.size() && isSpace(s[j])) j++;
      bool after = j >= (int) s.size() || s[j] == '(' || s[j] == '=' || s[j] == ';' || s[j] == ',' || s[j] == '[' || s[j] == '{' || s[j] == ':' || s[j] == ')';
      if (typeBefore && after) {
        anchor_ = { l, a }; cur_ = { l, b };
        targetY_ = std::max(0.f, std::min(l * lh_ - Ht / 3, maxScrollY()));
        lastActivity_ = nowSec();
        return true;
      }
    }
  }
  return false;
}

// ---------------------------------------------------------------- clipboard
#ifdef EDITOR_TEST   // tests use their own clipboard, never the user's
std::u32string g_testClip;
static void setClipboard(const std::u32string& t) { g_testClip = t; }
static std::u32string getClipboard() { return g_testClip; }
#else
static void setClipboard(const std::u32string& t) {
  std::wstring w;
  for (uint32_t c : t) {
    if (c == '\n') { w += L"\r\n"; continue; }
    if (c >= 0x10000) { c -= 0x10000; w += (wchar_t) (0xD800 + (c >> 10)); w += (wchar_t) (0xDC00 + (c & 0x3FF)); } else w += (wchar_t) c;
  }
  if (!OpenClipboard(nullptr)) return;
  EmptyClipboard();
  HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
  if (g) { memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); }
  CloseClipboard();
}
static std::u32string getClipboard() {
  std::u32string t;
  if (!OpenClipboard(nullptr)) return t;
  if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
    const wchar_t* w = (const wchar_t*) GlobalLock(h);
    for (size_t i = 0; w && w[i]; i++) {
      uint32_t c = w[i];
      if (c >= 0xD800 && c < 0xDC00 && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (w[i + 1] - 0xDC00); i++; }
      if (c != '\r') t.push_back(c);
    }
    GlobalUnlock(h);
  }
  CloseClipboard();
  return t;
}
#endif

// ---------------------------------------------------------------- find
void CodeEditor::openFind() {
  bool had = findFocused();   // pressed again inside the box: only select its text
  findOpen_ = true; findFocus_ = true;
  if (!had && hasSel() && selStart().line == selEnd().line) { findText_ = getRange(selStart(), selEnd()); fundo_.clear(); fredo_.clear(); }
  fanchor_ = 0; fcur_ = (int) findText_.size(); ftyping_ = false;
  refreshFind(false, true);
}
void CodeEditor::findBox(float& x, float& y, float& w, float& h) const { w = 300 * S; h = 32 * S; x = X + Wd - w - 24 * S; y = Y + 8 * S; }
int CodeEditor::findColAt(float x) {   // caret position nearest to x
  float bx, by, bw, bh; findBox(bx, by, bw, bh);
  if (!A) return 0;
  engine::saveStyle();   // called on mouse input: the sketch's own font and size must stay as they are
  A->textFont(mono_, fontSize_);
  float rel = x - (bx + 12 * S) + fscroll_, prev = 0; int at = (int) findText_.size();
  for (int i = 1; i <= (int) findText_.size(); i++) {
    float w = A->textWidth(u8(findText_.substr(0, i)).c_str());
    if (rel < (prev + w) / 2) { at = i - 1; break; }
    prev = w;
  }
  engine::restoreStyle();
  return at;
}
void CodeEditor::findInsert(const std::u32string& t, bool typing) {   // replaces the selection
  int a = std::min(fcur_, fanchor_), b = std::max(fcur_, fanchor_);
  if (!typing || !ftyping_ || a != b) { fundo_.push_back({ findText_, fcur_, fanchor_ }); if (fundo_.size() > 200) fundo_.erase(fundo_.begin()); }   // a run of typing is one undo step
  ftyping_ = typing; fredo_.clear();
  findText_.replace(a, b - a, t);
  fcur_ = fanchor_ = a + (int) t.size();
  refreshFind(false, true);
}
bool CodeEditor::findKey(int vk, bool ctrl, bool shift) {   // everything is used up here, so no shortcut reaches the code behind the box
  int n = (int) findText_.size(), a = std::min(fcur_, fanchor_), b = std::max(fcur_, fanchor_);
  auto wordL = [&](int i) { while (i > 0 && !isWordCh(findText_[i - 1])) i--; while (i > 0 && isWordCh(findText_[i - 1])) i--; return i; };
  auto wordR = [&](int i) { while (i < n && isWordCh(findText_[i])) i++; while (i < n && !isWordCh(findText_[i])) i++; return i; };
  auto move = [&](int to) { fcur_ = to; if (!shift) fanchor_ = to; ftyping_ = false; };
  auto erase = [&](int from, int to) { if (from == to) return; fanchor_ = from; fcur_ = to; findInsert(U"", false); };
  auto swapState = [&](std::vector<FindSnap>& from, std::vector<FindSnap>& to) {
    if (from.empty()) return;
    to.push_back({ findText_, fcur_, fanchor_ }); FindSnap s = from.back(); from.pop_back();
    findText_ = s.text; fcur_ = s.cur; fanchor_ = s.anchor; ftyping_ = false; refreshFind(false, true);
  };
  switch (vk) {
    case VK_LEFT:  move(!shift && a != b && !ctrl ? a : ctrl ? wordL(fcur_) : std::max(0, fcur_ - 1)); return true;
    case VK_RIGHT: move(!shift && a != b && !ctrl ? b : ctrl ? wordR(fcur_) : std::min(n, fcur_ + 1)); return true;
    case VK_HOME:  move(0); return true;
    case VK_END:   move(n); return true;
    case VK_UP:    refreshFind(true, false); return true;   // previous / next match
    case VK_DOWN:  refreshFind(true, true); return true;
    case VK_BACK:  if (a != b) erase(a, b); else erase(ctrl ? wordL(a) : std::max(0, a - 1), a); return true;
    case VK_DELETE:
      if (shift && a != b) { setClipboard(findText_.substr(a, b - a)); erase(a, b); return true; }
      if (a != b) erase(a, b); else erase(a, ctrl ? wordR(a) : std::min(n, a + 1)); return true;
    case VK_INSERT:
      if (ctrl && a != b) setClipboard(findText_.substr(a, b - a));
      if (!shift) return true;
      vk = 'V'; ctrl = true; break;
  }
  if (ctrl) switch (vk) {
    case 'A': fanchor_ = 0; fcur_ = n; ftyping_ = false; break;
    case 'C': if (a != b) setClipboard(findText_.substr(a, b - a)); break;
    case 'X': if (a != b) { setClipboard(findText_.substr(a, b - a)); erase(a, b); } break;
    case 'V': { std::u32string t = getClipboard(); size_t e = t.find(U'\n'); if (e != std::u32string::npos) t.resize(e);   // the box holds one line
      for (auto& ch : t) if (ch == '\t') ch = ' ';
      if (!t.empty()) findInsert(t, false); break; }
    case 'Z': if (shift) swapState(fredo_, fundo_); else swapState(fundo_, fredo_); break;
    case 'Y': swapState(fredo_, fundo_); break;
    case 'F': openFind(); break;
  }
  return true;
}
void CodeEditor::refreshFind(bool jump, bool forward) {
  findHits_.clear();
  if (findText_.empty()) { findIndex_ = -1; return; }
  auto lower = [](uint32_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
  std::u32string q = findText_; for (auto& c : q) c = lower(c);
  for (int l = 0; l < (int) lines_.size(); l++) {
    std::u32string s = lines_[l]; for (auto& c : s) c = lower(c);
    size_t p = 0; while ((p = s.find(q, p)) != std::u32string::npos) { findHits_.push_back({ l, (int) p }); p += q.size(); }
  }
  findIndex_ = -1;
  if (findHits_.empty()) return;
  EdPos from = jump ? (forward ? selEnd() : selStart()) : selStart();
  if (forward) {
    findIndex_ = 0;
    for (int i = 0; i < (int) findHits_.size(); i++) if (jump ? (from < findHits_[i] || from == findHits_[i]) && findHits_[i] != selStart() : !(findHits_[i] < from)) { findIndex_ = i; break; }
  } else {
    findIndex_ = (int) findHits_.size() - 1;
    for (int i = (int) findHits_.size() - 1; i >= 0; i--) if (findHits_[i] < from) { findIndex_ = i; break; }
  }
  EdPos h = findHits_[findIndex_];
  anchor_ = h; cur_ = { h.line, h.col + (int) findText_.size() };
  if (h.line * lh_ < targetY_ || h.line * lh_ > targetY_ + Ht - 2 * lh_) targetY_ = std::max(0.f, std::min(h.line * lh_ - Ht / 3, maxScrollY()));
}

// ---------------------------------------------------------------- clipboard and line commands
void CodeEditor::copySelection(bool cut) {
  std::u32string t; bool wholeLine = !hasSel();
  if (wholeLine) t = lines_[cur_.line] + U"\n"; else t = getRange(selStart(), selEnd());
  setClipboard(t);
  if (cut) {
    pushUndo(0);
    if (wholeLine) {
      if (lines_.size() > 1) { lines_.erase(lines_.begin() + cur_.line); changed(); } else replaceRange({ 0, 0 }, { 0, (int) lines_[0].size() }, U"");
      cur_ = anchor_ = clampPos({ cur_.line, cur_.col });
    } else cur_ = anchor_ = replaceRange(selStart(), selEnd(), U"");
    ensureVisible();
  }
}
void CodeEditor::paste() {
  std::u32string t = getClipboard();
  if (!t.empty()) insertText(t, 0);
}
void CodeEditor::indentLines(bool outdent) {
  pushUndo(0);
  int l0 = selStart().line, l1 = selEnd().line;
  if (hasSel() && selEnd().col == 0 && l1 > l0) l1--;
  for (int l = l0; l <= l1; l++) {
    std::u32string& s = lines_[l];
    if (outdent) {
      int n = 0; while (n < INDENT && n < (int) s.size() && s[n] == ' ') n++;
      if (n == 0 && !s.empty() && s[0] == '\t') n = 1;
      s.erase(0, n);
      if (cur_.line == l) cur_.col = std::max(0, cur_.col - n);
      if (anchor_.line == l) anchor_.col = std::max(0, anchor_.col - n);
    } else if (!s.empty() || l0 == l1) {
      s.insert(0, std::u32string(INDENT, ' '));
      if (cur_.line == l) cur_.col += INDENT;
      if (anchor_.line == l) anchor_.col += INDENT;
    }
  }
  changed();
}
void CodeEditor::toggleComment() {
  pushUndo(0);
  int l0 = selStart().line, l1 = selEnd().line;
  if (hasSel() && selEnd().col == 0 && l1 > l0) l1--;
  bool allCommented = true; int minIndent = 1 << 30;
  for (int l = l0; l <= l1; l++) {
    const std::u32string& s = lines_[l]; int i = 0; while (i < (int) s.size() && isSpace(s[i])) i++;
    if (i == (int) s.size()) continue;
    minIndent = std::min(minIndent, i);
    if (!(i + 1 < (int) s.size() && s[i] == '/' && s[i + 1] == '/')) allCommented = false;
  }
  if (minIndent == (1 << 30)) return;
  for (int l = l0; l <= l1; l++) {
    std::u32string& s = lines_[l]; int i = 0; while (i < (int) s.size() && isSpace(s[i])) i++;
    if (i == (int) s.size()) continue;
    if (allCommented) {
      int n = (i + 2 < (int) s.size() && s[i + 2] == ' ') ? 3 : 2;
      s.erase(i, n);
      if (cur_.line == l && cur_.col > i) cur_.col = std::max(i, cur_.col - n);
      if (anchor_.line == l && anchor_.col > i) anchor_.col = std::max(i, anchor_.col - n);
    } else {
      s.insert(minIndent, U"// ");
      if (cur_.line == l && cur_.col >= minIndent) cur_.col += 3;
      if (anchor_.line == l && anchor_.col >= minIndent) anchor_.col += 3;
    }
  }
  changed();
}
void CodeEditor::moveLines(int dir) {
  int l0 = selStart().line, l1 = selEnd().line;
  if (hasSel() && selEnd().col == 0 && l1 > l0) l1--;
  if ((dir < 0 && l0 == 0) || (dir > 0 && l1 >= (int) lines_.size() - 1)) return;
  pushUndo(0);
  if (dir < 0) { std::u32string t = lines_[l0 - 1]; lines_.erase(lines_.begin() + l0 - 1); lines_.insert(lines_.begin() + l1, t); }
  else { std::u32string t = lines_[l1 + 1]; lines_.erase(lines_.begin() + l1 + 1); lines_.insert(lines_.begin() + l0, t); }
  cur_.line += dir; anchor_.line += dir;
  changed(); ensureVisible();
}
void CodeEditor::duplicateLine() {
  pushUndo(0);
  if (hasSel()) { std::u32string t = getRange(selStart(), selEnd()); EdPos e = selEnd(); EdPos ne = replaceRange(e, e, t); anchor_ = e; cur_ = ne; }
  else { lines_.insert(lines_.begin() + cur_.line + 1, lines_[cur_.line]); cur_.line++; anchor_ = cur_; changed(); }
  ensureVisible();
}
void CodeEditor::deleteLine() {
  pushUndo(0);
  int l0 = selStart().line, l1 = selEnd().line;
  if ((int) lines_.size() <= l1 - l0 + 1) { lines_ = { U"" }; cur_ = anchor_ = {}; }
  else { lines_.erase(lines_.begin() + l0, lines_.begin() + l1 + 1); cur_ = anchor_ = clampPos({ l0, cur_.col }); }
  changed(); ensureVisible();
}

void CodeEditor::goToLine(int line1) {
  EdPos p = clampPos({ line1 - 1, 0 });
  int i = 0; while (i < (int) lines_[p.line].size() && isSpace(lines_[p.line][i])) i++;
  anchor_ = { p.line, i }; cur_ = { p.line, (int) lines_[p.line].size() };
  targetY_ = std::max(0.f, std::min(p.line * lh_ - Ht / 3, maxScrollY()));
  lastActivity_ = nowSec();
}
void CodeEditor::setDiagnostics(const std::map<int, std::string>& d) {
  diag_.clear();
  for (auto& kv : d) if (kv.first >= 1) diag_[kv.first - 1] = kv.second;
}

// ---------------------------------------------------------------- input
void CodeEditor::rightClick(float x, float y) {
  lastActivity_ = nowSec();
  if (findOpen_) {
    float fx, fy, fw, fh; findBox(fx, fy, fw, fh);
    findFocus_ = x >= fx && x < fx + fw && y >= fy && y < fy + fh;
    if (findFocus_) { int i = findColAt(x); if (i < std::min(fcur_, fanchor_) || i > std::max(fcur_, fanchor_)) fcur_ = fanchor_ = i; ftyping_ = false; return; }
  }
  EdPos p = posAt(std::max(x, textX_), y);
  if (hasSel() && !(p < selStart()) && !(selEnd() < p)) return;
  cur_ = anchor_ = p; goalVcol_ = -1; lastEditKind_ = 0;
}

void CodeEditor::mouseDown(float x, float y, bool shift, bool ctrl) {
  lastActivity_ = nowSec();
  mx_ = x; my_ = y;   // the drag auto-scroll reads these
  if (findOpen_) {   // the find box takes the keyboard when clicked; the text takes it back
    float fx, fy, fw, fh; findBox(fx, fy, fw, fh);
    findFocus_ = x >= fx && x < fx + fw && y >= fy && y < fy + fh;
    if (findFocus_) {
      double t = nowSec(); int i = findColAt(x);
      clickCount_ = t - lastClickTime_ < GetDoubleClickTime() / 1000.0 && std::fabs(x - lastClickX_) < 4 * S && std::fabs(y - lastClickY_) < 4 * S ? clickCount_ % 3 + 1 : 1;
      lastClickTime_ = t; lastClickX_ = x; lastClickY_ = y; ftyping_ = false;
      if (clickCount_ == 1) { fcur_ = i; if (!shift) fanchor_ = i; findDrag_ = true; }
      else if (clickCount_ == 2) {   // the word under the mouse
        int a = i, b = i, n = (int) findText_.size();
        while (a > 0 && isWordCh(findText_[a - 1])) a--; while (b < n && isWordCh(findText_[b])) b++;
        fanchor_ = a; fcur_ = b;
      } else { fanchor_ = 0; fcur_ = (int) findText_.size(); }
      return;
    }
  }
  // scrollbar
  float sbX = X + Wd - 12 * S;
  if (x >= sbX) {
    float content = maxScrollY() + Ht, thumbH = std::max(30 * S, Ht * Ht / content), thumbY = Y + (Ht - thumbH) * (maxScrollY() > 0 ? scrollY_ / maxScrollY() : 0);
    dragScroll_ = true;
    if (y >= thumbY && y < thumbY + thumbH) dragGrab_ = y - thumbY;
    else { dragGrab_ = thumbH / 2; float t = (y - Y - dragGrab_) / std::max(1.f, Ht - thumbH); targetY_ = scrollY_ = std::max(0.f, std::min(1.f, t)) * maxScrollY(); }
    return;
  }
  EdPos p = posAt(std::max(x, textX_), y);
  if (x < textX_ - 4 * S) {   // gutter: select whole lines
    anchor_ = { p.line, 0 }; cur_ = clampPos({ p.line + 1, 0 }); if (cur_.line == p.line) cur_.col = (int) lines_[p.line].size();
    dragOrigin_ = anchor_; dragOriginEnd_ = cur_; drag_ = true; clickCount_ = 3; return;
  }
  if (ctrl) {
    int a, b;
    if (wordAt(p, a, b)) { std::u32string w = lines_[p.line].substr(a, b - a); if (goToDefinition(w)) return; }
  }
  double t = nowSec();
  if (t - lastClickTime_ < GetDoubleClickTime() / 1000.0 && std::fabs(x - lastClickX_) < 4 * S && std::fabs(y - lastClickY_) < 4 * S) clickCount_ = clickCount_ % 3 + 1;
  else clickCount_ = 1;
  lastClickTime_ = t; lastClickX_ = x; lastClickY_ = y;
  if (clickCount_ == 2) {
    int a, b; if (wordAt(p, a, b)) { anchor_ = { p.line, a }; cur_ = { p.line, b }; } else { anchor_ = cur_ = p; }
  } else if (clickCount_ == 3) {
    anchor_ = { p.line, 0 }; cur_ = clampPos({ p.line + 1, 0 }); if (cur_.line == p.line) cur_.col = (int) lines_[p.line].size();
  } else {
    cur_ = p; if (!shift) anchor_ = p;
  }
  dragOrigin_ = selStart(); dragOriginEnd_ = selEnd();
  goalVcol_ = -1; lastEditKind_ = 0;
  drag_ = true;
}
void CodeEditor::mouseMove(float x, float y, bool ctrl) {
  mx_ = x; my_ = y; ctrlHeld_ = ctrl;
  if (findDrag_) { fcur_ = findColAt(x); lastActivity_ = nowSec(); return; }
  if (dragScroll_) {
    float content = maxScrollY() + Ht, thumbH = std::max(30 * S, Ht * Ht / content);
    float t = (y - Y - dragGrab_) / std::max(1.f, Ht - thumbH);
    targetY_ = scrollY_ = std::max(0.f, std::min(1.f, t)) * maxScrollY();
    return;
  }
  if (drag_) {
    EdPos p = posAt(std::max(x, textX_), y);
    if (clickCount_ == 1) cur_ = p;
    else {   // word / line drag: extend by whole words or lines
      EdPos a = p, b = p; int wa, wb;
      if (clickCount_ == 2 && wordAt(p, wa, wb)) { a.col = wa; b.col = wb; }
      if (clickCount_ == 3) { a.col = 0; b = clampPos({ p.line + 1, 0 }); if (b.line == p.line) b.col = (int) lines_[p.line].size(); }
      if (a < dragOrigin_) { anchor_ = dragOriginEnd_; cur_ = a; } else { anchor_ = dragOrigin_; cur_ = b < dragOriginEnd_ ? dragOriginEnd_ : b; }
    }
    lastActivity_ = nowSec();
  }
  EdPos hp = (x >= textX_ && contains(x, y)) ? posAt(x, y) : EdPos{ -1, -1 };
  if (hp != hoverPos_) { hoverPos_ = hp; hoverSince_ = nowSec(); }
}
void CodeEditor::mouseUp() { drag_ = false; dragScroll_ = false; findDrag_ = false; }
void CodeEditor::wheel(float notches, bool horizontal) {
  if (horizontal) targetX_ = std::max(0.f, targetX_ - notches * cw_ * 8);
  else targetY_ = std::max(0.f, std::min(targetY_ - notches * lh_ * 3, maxScrollY()));
  hoverSince_ = nowSec();
}

bool CodeEditor::key(int vk, bool ctrl, bool shift, bool alt) {
  lastActivity_ = nowSec();
  if (findOpen_) {
    if (vk == VK_ESCAPE) { findOpen_ = false; findDrag_ = false; return true; }
    if ((vk == VK_RETURN && findFocus_) || vk == VK_F3) { refreshFind(true, !shift); return true; }
    if (findFocus_) return alt ? false : findKey(vk, ctrl, shift);   // Alt+F4 and friends stay Windows' business
  }
  if (vk == VK_F3) { if (!findText_.empty()) { findOpen_ = true; refreshFind(true, !shift); } return true; }
  const std::u32string& line = lines_[cur_.line];
  auto wordLeft = [&](EdPos p) {
    if (p.col == 0) return p.line > 0 ? EdPos{ p.line - 1, (int) lines_[p.line - 1].size() } : p;
    const std::u32string& s = lines_[p.line]; int i = p.col;
    while (i > 0 && isSpace(s[i - 1])) i--;
    if (i > 0 && isWordCh(s[i - 1])) { while (i > 0 && isWordCh(s[i - 1])) i--; }
    else if (i > 0) { while (i > 0 && !isWordCh(s[i - 1]) && !isSpace(s[i - 1])) i--; }
    return EdPos{ p.line, i };
  };
  auto wordRight = [&](EdPos p) {
    const std::u32string& s = lines_[p.line];
    if (p.col >= (int) s.size()) return p.line + 1 < (int) lines_.size() ? EdPos{ p.line + 1, 0 } : p;
    int i = p.col;
    if (isWordCh(s[i])) { while (i < (int) s.size() && isWordCh(s[i])) i++; }
    else if (!isSpace(s[i])) { while (i < (int) s.size() && !isWordCh(s[i]) && !isSpace(s[i])) i++; }
    while (i < (int) s.size() && isSpace(s[i])) i++;
    return EdPos{ p.line, i };
  };
  int page = std::max(1, (int) visibleLines() - 2);
  switch (vk) {
    case VK_LEFT:
      if (alt) return false;
      if (hasSel() && !shift) { moveTo(selStart(), false); goalVcol_ = -1; return true; }
      moveTo(ctrl ? wordLeft(cur_) : (cur_.col > 0 ? EdPos{ cur_.line, cur_.col - 1 } : cur_.line > 0 ? EdPos{ cur_.line - 1, (int) lines_[cur_.line - 1].size() } : cur_), shift);
      goalVcol_ = -1; return true;
    case VK_RIGHT:
      if (alt) return false;
      if (hasSel() && !shift) { moveTo(selEnd(), false); goalVcol_ = -1; return true; }
      moveTo(ctrl ? wordRight(cur_) : (cur_.col < (int) line.size() ? EdPos{ cur_.line, cur_.col + 1 } : cur_.line + 1 < (int) lines_.size() ? EdPos{ cur_.line + 1, 0 } : cur_), shift);
      goalVcol_ = -1; return true;
    case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT: {
      int dir = (vk == VK_UP || vk == VK_PRIOR) ? -1 : 1;
      if (alt && (vk == VK_UP || vk == VK_DOWN)) { moveLines(dir); return true; }
      if (ctrl && (vk == VK_UP || vk == VK_DOWN)) { targetY_ = std::max(0.f, std::min(targetY_ + dir * lh_, maxScrollY())); return true; }
      int n = (vk == VK_PRIOR || vk == VK_NEXT) ? page : 1;
      if (goalVcol_ < 0) goalVcol_ = vcol(cur_.line, cur_.col);
      int nl = cur_.line + dir * n;
      EdPos p;
      if (nl < 0) p = { 0, 0 };
      else if (nl >= (int) lines_.size()) p = { (int) lines_.size() - 1, (int) lines_.back().size() };
      else p = { nl, colFromVcol(nl, (float) goalVcol_) };
      int g = goalVcol_; moveTo(p, shift); goalVcol_ = g;
      if (n > 1) targetY_ = std::max(0.f, std::min(targetY_ + dir * n * lh_, maxScrollY()));
      return true;
    }
    case VK_HOME: {
      if (ctrl) { moveTo({ 0, 0 }, shift); goalVcol_ = -1; return true; }
      int i = 0; while (i < (int) line.size() && isSpace(line[i])) i++;
      moveTo({ cur_.line, cur_.col == i ? 0 : i }, shift); goalVcol_ = -1; return true;   // smart home
    }
    case VK_END:
      if (ctrl) moveTo({ (int) lines_.size() - 1, (int) lines_.back().size() }, shift); else moveTo({ cur_.line, (int) line.size() }, shift);
      goalVcol_ = -1; return true;
    case VK_BACK: {
      if (hasSel()) { deleteSelection(); return true; }
      EdPos a = cur_;
      if (ctrl) a = wordLeft(cur_);
      else if (cur_.col > 0) {
        int i = 0; while (i < cur_.col && line[i] == ' ') i++;
        if (i == cur_.col && cur_.col >= 1) a.col = std::max(0, ((cur_.col - 1) / INDENT) * INDENT);   // back to the previous indent stop
        else a.col = cur_.col - 1;
        // delete an auto-closed pair together
        if (cur_.col < (int) line.size()) {
          uint32_t o = line[cur_.col - 1], c = line[cur_.col];
          if ((o == '(' && c == ')') || (o == '[' && c == ']') || (o == '{' && c == '}') || (o == '"' && c == '"') || (o == '\'' && c == '\'')) { pushUndo(2); cur_ = anchor_ = replaceRange({ cur_.line, cur_.col - 1 }, { cur_.line, cur_.col + 1 }, U""); ensureVisible(); return true; }
        }
      } else if (cur_.line > 0) a = { cur_.line - 1, (int) lines_[cur_.line - 1].size() };
      if (a != cur_) { pushUndo(2); cur_ = anchor_ = replaceRange(a, cur_, U""); ensureVisible(); }
      goalVcol_ = -1; return true;
    }
    case VK_DELETE: {
      if (shift && !hasSel()) { deleteLine(); return true; }
      if (hasSel()) { deleteSelection(); return true; }
      EdPos b = ctrl ? wordRight(cur_) : (cur_.col < (int) line.size() ? EdPos{ cur_.line, cur_.col + 1 } : cur_.line + 1 < (int) lines_.size() ? EdPos{ cur_.line + 1, 0 } : cur_);
      if (b != cur_) { pushUndo(3); cur_ = anchor_ = replaceRange(cur_, b, U""); ensureVisible(); }
      return true;
    }
    case VK_RETURN: {
      if (ctrl) {   // Ctrl+Enter: new line below, Ctrl+Shift+Enter: above
        int i = 0; while (i < (int) line.size() && isSpace(line[i])) i++;
        std::u32string ind = line.substr(0, i);
        pushUndo(0);
        if (shift) { lines_.insert(lines_.begin() + cur_.line, ind); cur_ = anchor_ = { cur_.line, i }; }
        else { lines_.insert(lines_.begin() + cur_.line + 1, ind); cur_ = anchor_ = { cur_.line + 1, i }; }
        changed(); ensureVisible(); return true;
      }
      EdPos a = selStart();
      const std::u32string& l = lines_[a.line];
      int i = 0; while (i < (int) l.size() && i < a.col && isSpace(l[i])) i++;
      std::u32string ind = l.substr(0, i);
      int k = a.col - 1; while (k >= 0 && isSpace(l[k])) k--;
      bool opens = k >= 0 && (l[k] == '{' || l[k] == '(' || l[k] == '[');
      EdPos b = selEnd();
      bool closes = b.col < (int) lines_[b.line].size() && (lines_[b.line][b.col] == '}' || lines_[b.line][b.col] == ')' || lines_[b.line][b.col] == ']');
      std::u32string t = U"\n" + ind;
      if (opens) {
        t += std::u32string(INDENT, ' ');
        if (closes) { insertText(t + U"\n" + ind, 0); cur_ = anchor_ = { cur_.line - 1, (int) ind.size() + INDENT }; ensureVisible(); return true; }
      }
      insertText(t, 0);
      return true;
    }
    case VK_TAB:
      if (shift || (hasSel() && selStart().line != selEnd().line)) { indentLines(shift); return true; }
      { int v = vcol(cur_.line, cur_.col); int n = INDENT - v % INDENT; insertText(std::u32string(n, ' '), 1); }
      return true;
    case VK_ESCAPE:
      if (hasSel()) { anchor_ = cur_; return true; }
      return false;
  }
  if (ctrl) {
    switch (vk) {
      case 'A': anchor_ = { 0, 0 }; cur_ = { (int) lines_.size() - 1, (int) lines_.back().size() }; return true;
      case 'C': copySelection(false); return true;
      case 'X': copySelection(true); return true;
      case 'V': paste(); return true;
      case 'Z': if (shift) goto redo;
        if (!undo_.empty()) { redo_.push_back({ lines_, cur_, anchor_ }); Snap s = undo_.back(); undo_.pop_back(); restore(s); lastEditKind_ = 0; }
        return true;
      case 'Y': redo:
        if (!redo_.empty()) { undo_.push_back({ lines_, cur_, anchor_ }); Snap s = redo_.back(); redo_.pop_back(); restore(s); lastEditKind_ = 0; }
        return true;
      case 'D': duplicateLine(); return true;
      case 'K': if (shift) { deleteLine(); return true; } break;
      case 'L': { int l = selEnd().line; anchor_ = { selStart().line, 0 }; cur_ = clampPos({ l + 1, 0 }); if (cur_.line == l) cur_.col = (int) lines_[l].size(); return true; }
      case 'F': openFind(); return true;
      case VK_OEM_2: toggleComment(); return true;   // Ctrl+/
      case VK_OEM_4: indentLines(true); return true;  // Ctrl+[
      case VK_OEM_6: indentLines(false); return true; // Ctrl+]
    }
  }
  return false;
}

void CodeEditor::chr(uint32_t c) {
  lastActivity_ = nowSec();
  if (c < 32 || c == 127) return;   // Enter, Tab, Backspace and Ctrl+letters come through key()
  if (findOpen_ && findFocus_) { findInsert(std::u32string(1, c), true); return; }
  const std::u32string& l = lines_[cur_.line];
  uint32_t next = cur_.col < (int) l.size() ? l[cur_.col] : 0;
  // type over a closing bracket or quote that is already there
  if (!hasSel() && (c == ')' || c == ']' || c == '}' || c == '"' || c == '\'') && next == c) { moveTo({ cur_.line, cur_.col + 1 }, false); return; }
  uint32_t close = c == '(' ? ')' : c == '[' ? ']' : c == '{' ? '}' : c == '"' ? '"' : c == '\'' ? '\'' : 0;
  if (close && hasSel() && selStart().line == selEnd().line) {   // wrap the selection
    std::u32string inner = getRange(selStart(), selEnd()); EdPos a = selStart();
    insertText(std::u32string(1, c) + inner + std::u32string(1, close), 0);
    anchor_ = { a.line, a.col + 1 }; cur_ = { a.line, a.col + 1 + (int) inner.size() };
    return;
  }
  bool before = next == 0 || isSpace(next) || next == ')' || next == ']' || next == '}' || next == ';' || next == ',';
  uint32_t prev = cur_.col > 0 && cur_.col <= (int) l.size() ? l[cur_.col - 1] : 0;
  if (close && before && !((c == '"' || c == '\'') && isWordCh(prev))) {
    insertText(std::u32string(1, c) + std::u32string(1, close), 1);
    cur_.col--; anchor_ = cur_;
    return;
  }
  if (c == '}' && !hasSel()) {   // outdent a lone closing brace
    int i = 0; while (i < cur_.col && l[i] == ' ') i++;
    if (i == cur_.col && i >= INDENT) { pushUndo(0); replaceRange({ cur_.line, 0 }, { cur_.line, INDENT }, U""); cur_.col -= INDENT; anchor_ = cur_; }
  }
  insertText(std::u32string(1, c), isWordCh(c) ? 1 : 4);
}

bool CodeEditor::needsFrames() const {
  if (std::fabs(scrollY_ - targetY_) > 0.3f || std::fabs(scrollX_ - targetX_) > 0.3f) return true;
  if (drag_ && (my_ < Y || my_ > Y + Ht)) return true;
  double t = nowSec();
  if (hoverPos_.line >= 0 && t - hoverSince_ < 0.6) return true;
  return false;
}

HCURSOR CodeEditor::cursorAt(float x, float y, bool ctrl) const {
  if (!contains(x, y) || x >= X + Wd - 12 * S || x < textX_ - 4 * S) return LoadCursor(nullptr, IDC_ARROW);
  if (findOpen_) { float fx, fy, fw, fh; findBox(fx, fy, fw, fh); if (x >= fx && x < fx + fw && y >= fy && y < fy + fh) ctrl = false; }
  if (ctrl) { int a, b; if (wordAt(posAt(x, y), a, b)) return LoadCursor(nullptr, IDC_HAND); }
  return LoadCursor(nullptr, IDC_IBEAM);
}

// ---------------------------------------------------------------- drawing
void CodeEditor::draw(float x, float y, float w, float h, bool focused) {
  X = x; Y = y; Wd = w; Ht = h; focused_ = focused;
  fontSize_ = 13.5f * S; lh_ = std::round(20 * S);
  A->textFont(mono_, fontSize_);
  cw_ = A->textWidth("M");
  int digits = std::max(3, (int) std::to_string(lines_.size()).size());
  gutterW_ = std::round(digits * cw_ + 34 * S);
  textX_ = X + gutterW_ + 8 * S;
  if (stateDirty_) recomputeState();
  // smooth scrolling and drag auto-scroll
  double t = nowSec(); float dt = (float) std::min(0.05, lastFrame_ > 0 ? t - lastFrame_ : 0.016); lastFrame_ = t;
  if (drag_ && !dragScroll_) {
    if (my_ < Y) targetY_ = std::max(0.f, targetY_ - (Y - my_) * dt * 12);
    if (my_ > Y + Ht) targetY_ = std::min(maxScrollY(), targetY_ + (my_ - Y - Ht) * dt * 12);
    if (my_ < Y || my_ > Y + Ht) { cur_ = posAt(std::max(mx_, textX_), std::max(Y, std::min(my_, Y + Ht - 1))); }
  }
  targetY_ = std::max(0.f, std::min(targetY_, maxScrollY()));
  float k = 1 - std::exp(-dt * 22);
  scrollY_ += (targetY_ - scrollY_) * k; if (std::fabs(targetY_ - scrollY_) < 0.3f) scrollY_ = targetY_;
  scrollX_ += (targetX_ - scrollX_) * k; if (std::fabs(targetX_ - scrollX_) < 0.3f) scrollX_ = targetX_;

  A->noStroke(); A->fill(E_BG); A->rect(X, Y, Wd, Ht, 0, 0, 0, 0);
  A->clip(X, Y, Wd, Ht);
  int first = std::max(0, (int) std::floor(scrollY_ / lh_)), last = std::min((int) lines_.size() - 1, (int) std::ceil((scrollY_ + Ht) / lh_));
  float textRight = X + Wd - 12 * S;
  EdPos s0 = selStart(), s1 = selEnd();
  EdPos bo{ -1, -1 }, bc{ -1, -1 }; bool haveBr = focused && !hasSel() && findMatchingBracket(bo, bc);
  // word under the cursor: highlight its other occurrences
  std::u32string curWord; { int a, b; if (!hasSel() && wordAt(cur_, a, b)) curWord = lines_[cur_.line].substr(a, b - a); }
  if (hasSel() && s0.line == s1.line) { std::u32string sw = getRange(s0, s1); bool word = !sw.empty(); for (auto c : sw) if (!isWordCh(c)) word = false; if (word) curWord = sw; }
  std::vector<Span> spans;
  for (int l = first; l <= last; l++) {
    float ly = std::round(Y + l * lh_ - scrollY_);
    const std::u32string& s = lines_[l];
    // backgrounds: current line, diagnostics, selection
    bool isCur = l == cur_.line;
    auto dg = diag_.find(l);
    if (dg != diag_.end()) { A->fill(0x22F85149); A->rect(X, ly, Wd, lh_, 0, 0, 0, 0); }
    else if (isCur && !hasSel()) { A->fill(E_CURLINE); A->rect(X, ly, Wd, lh_, 0, 0, 0, 0); }
    A->clip(textX_ - 2 * S, Y, textRight - textX_ + 2 * S, Ht);
    if (hasSel() && l >= s0.line && l <= s1.line) {
      int a = l == s0.line ? vcol(l, s0.col) : 0, b = l == s1.line ? vcol(l, s1.col) : vcol(l, (int) s.size()) + (l < s1.line ? 1 : 0);
      if (b > a) { A->fill(focused ? E_SEL : E_SEL_UNFOCUSED); A->rect(textX_ + a * cw_ - scrollX_, ly, (b - a) * cw_, lh_, 3 * S, 3 * S, 3 * S, 3 * S); }
    }
    // find hits and same-word highlights
    if (findOpen_ && !findText_.empty()) for (int i = 0; i < (int) findHits_.size(); i++) if (findHits_[i].line == l) {
      int a = vcol(l, findHits_[i].col), b = vcol(l, findHits_[i].col + (int) findText_.size());
      A->fill(i == findIndex_ ? 0x88E3B341 : 0x44E3B341); A->rect(textX_ + a * cw_ - scrollX_, ly + 1, (b - a) * cw_, lh_ - 2, 2 * S, 2 * S, 2 * S, 2 * S);
    }
    if (!curWord.empty() && curWord.size() > 1) {
      size_t p = 0;
      while ((p = s.find(curWord, p)) != std::u32string::npos) {
        int a = (int) p, b = a + (int) curWord.size(); p = b;
        if ((a > 0 && isWordCh(s[a - 1])) || (b < (int) s.size() && isWordCh(s[b]))) continue;
        int va = vcol(l, a), vb = vcol(l, b);
        A->fill(0x1EFFFFFF); A->rect(textX_ + va * cw_ - scrollX_, ly + 1, (vb - va) * cw_, lh_ - 2, 2 * S, 2 * S, 2 * S, 2 * S);
      }
    }
    if (haveBr) for (EdPos q : { bo, bc }) if (q.line == l) {
      int v = vcol(l, q.col);
      A->noFill(); A->stroke(0x90A0A0A0); A->strokeWeight(1 * S);
      A->rect(textX_ + v * cw_ - scrollX_ + 0.5f, ly + 1.5f, cw_ - 1, lh_ - 3, 2 * S, 2 * S, 2 * S, 2 * S);
      A->noStroke();
    }
    // indent guides
    {
      int ind = 0; while (ind < (int) s.size() && s[ind] == ' ') ind++;
      if (ind == (int) s.size()) {   // blank line: use the next non-blank line's indent
        for (int q = l + 1; q < (int) lines_.size() && q < l + 50; q++) { int i2 = 0; while (i2 < (int) lines_[q].size() && lines_[q][i2] == ' ') i2++; if (i2 < (int) lines_[q].size()) { ind = i2; break; } }
      }
      for (int g = INDENT; g < ind; g += INDENT) { A->fill(0x14FFFFFF); A->rect(std::round(textX_ + g * cw_ - scrollX_), ly, 1, lh_, 0, 0, 0, 0); }
    }
    // text
    lineSpans(l, spans);
    A->textFont(mono_, fontSize_); A->textAlign(LEFT, CENTER);
    float cy = ly + lh_ / 2;
    int pos = 0; size_t si = 0;
    int startCol = colFromVcol(l, std::floor(scrollX_ / cw_) - 1), endCol = colFromVcol(l, std::floor((scrollX_ + (textRight - textX_)) / cw_) + 2);
    while (pos < (int) s.size()) {
      int segEnd = (int) s.size(); color col = E_TEXT;
      while (si < spans.size() && spans[si].b <= pos) si++;
      if (si < spans.size()) { if (spans[si].a <= pos) { segEnd = spans[si].b; col = spans[si].c; } else segEnd = spans[si].a; }
      int a = std::max(pos, startCol), b = std::min(segEnd, endCol);
      if (b > a) {
        A->fill(col);
        bool ascii = true; for (int i = a; i < b; i++) if (s[i] >= 0x80 || s[i] == '\t') ascii = false;
        if (ascii) A->text(u8(s, a, b).c_str(), textX_ + vcol(l, a) * cw_ - scrollX_, cy);
        else for (int i = a; i < b; i++) if (s[i] != '\t' && s[i] != ' ') {
          std::string ch = u8(s, i, i + 1);
          float gap = s[i] < 0x80 ? 0 : (engine::uiCells(mono_, s[i]) * cw_ - A->textWidth(ch.c_str())) / 2;   // wide characters sit in the middle of their two columns
          A->text(ch.c_str(), textX_ + vcol(l, i) * cw_ + gap - scrollX_, cy);
        }
      }
      pos = segEnd;
    }
    // ctrl+hover: underline the identifier that Ctrl+click would follow
    if (ctrlHeld_ && hoverPos_.line == l) {
      int a, b; if (wordAt(hoverPos_, a, b)) { A->fill(0xFF4F8CFF); A->rect(textX_ + vcol(l, a) * cw_ - scrollX_, ly + lh_ - 3 * S, (vcol(l, b) - vcol(l, a)) * cw_, 1 * S, 0, 0, 0, 0); }
    }
    // diagnostics: wavy underline under the text
    if (dg != diag_.end()) {
      int i0 = 0; while (i0 < (int) s.size() && isSpace(s[i0])) i0++;
      float xa = textX_ + vcol(l, i0) * cw_ - scrollX_, xb = textX_ + vcol(l, (int) s.size()) * cw_ - scrollX_;
      if (xb - xa < cw_ * 3) xb = xa + cw_ * 3;
      A->stroke(0xFFF85149); A->strokeWeight(1 * S); float yy = ly + lh_ - 3 * S, st = 3 * S;
      for (float xx = xa; xx < xb; xx += st) A->line(xx, yy + (fmodf((xx - xa) / st, 2) < 1 ? 0 : 1.5f * S), xx + st, yy + (fmodf((xx - xa) / st, 2) < 1 ? 1.5f * S : 0));
      A->noStroke();
    }
    A->clip(X, Y, Wd, Ht);
    // gutter
    char num[16]; snprintf(num, sizeof(num), "%d", l + 1);
    A->fill(isCur ? E_LN_CUR : E_LN); A->textFont(mono_, fontSize_ * 0.92f); A->textAlign(RIGHT, CENTER);
    A->text(num, X + gutterW_ - 14 * S, cy);
    if (dg != diag_.end()) { A->fill(0xFFF85149); A->ellipse(X + 9 * S, cy, 7 * S, 7 * S); }
  }
  // caret: a 2 px bar that blinks after a pause in typing
  if (focused) {
    double since = t - lastActivity_;
    float alpha = since < 0.5 ? 1.f : (float) (0.5 + 0.5 * std::cos((since - 0.5) * 3.14159265 / 0.55));
    alpha = std::max(0.f, std::min(1.f, alpha * 1.6f - 0.3f));
    float cx = textX_ + vcol(cur_.line, cur_.col) * cw_ - scrollX_, cy0 = std::round(Y + cur_.line * lh_ - scrollY_);
    if (cx >= textX_ - 1 && cx <= textRight) { A->fill(withAlpha(E_CARET, 255 * alpha)); A->rect(std::round(cx) - 1, cy0 + 2 * S, 2 * S, lh_ - 4 * S, 0, 0, 0, 0); }
  }
  // scrollbar with markers (errors red, find hits yellow, cursor line)
  {
    float sbX = X + Wd - 12 * S, content = maxScrollY() + Ht;
    float total = std::max(1.f, (float) lines_.size());
    for (auto& kv : diag_) { A->fill(0xFFF85149); A->rect(sbX + 2 * S, Y + Ht * kv.first / total, 8 * S, 3 * S, 0, 0, 0, 0); }
    if (findOpen_) for (auto& hh : findHits_) { A->fill(0xAAE3B341); A->rect(sbX + 2 * S, Y + Ht * hh.line / total, 8 * S, 2 * S, 0, 0, 0, 0); }
    A->fill(0x60FFFFFF); A->rect(sbX + 2 * S, Y + Ht * cur_.line / total, 8 * S, 2 * S, 0, 0, 0, 0);
    if (maxScrollY() > 0) {
      float thumbH = std::max(30 * S, Ht * Ht / content), thumbY = Y + (Ht - thumbH) * (scrollY_ / maxScrollY());
      bool hot = dragScroll_ || (mx_ >= sbX && contains(mx_, my_));
      A->fill(hot ? 0x50FFFFFF : 0x28FFFFFF); A->rect(sbX + 3 * S, thumbY, 6 * S, thumbH, 3 * S, 3 * S, 3 * S, 3 * S);
    }
  }
  // find bar
  if (findOpen_) {
    float fx, fy, fw, fh; findBox(fx, fy, fw, fh);
    bool on = findFocus_ && focused;
    A->fill(on ? 0xFF3B6FD4 : 0xFF070B14); A->rect(fx - 1, fy - 1, fw + 2, fh + 2, 7 * S, 7 * S, 7 * S, 7 * S);
    A->fill(0xFF1B2640); A->rect(fx, fy, fw, fh, 6 * S, 6 * S, 6 * S, 6 * S);
    char info[48];
    if (findText_.empty()) info[0] = 0; else if (findHits_.empty()) snprintf(info, sizeof(info), "No results"); else snprintf(info, sizeof(info), "%d of %d", findIndex_ + 1, (int) findHits_.size());
    A->textFont(ui_, 12 * S); A->textAlign(RIGHT, CENTER); A->fill(findHits_.empty() && !findText_.empty() ? 0xFFF85149 : 0xFF9A9A9A);
    A->text(info, fx + fw - 12 * S, fy + fh / 2);
    float room = fw - 24 * S - (info[0] ? A->textWidth(info) + 12 * S : 0);
    A->textFont(mono_, fontSize_); A->textAlign(LEFT, CENTER);
    auto upTo = [&](int i) { return i <= 0 ? 0.f : A->textWidth(u8(findText_.substr(0, i)).c_str()); };
    float cx = upTo(fcur_), full = upTo((int) findText_.size()), tx = fx + 12 * S;
    if (cx - fscroll_ > room - 2 * S) fscroll_ = cx - room + 2 * S;   // long text scrolls with the caret
    if (cx < fscroll_) fscroll_ = cx;
    fscroll_ = std::max(0.f, std::min(fscroll_, full - room + 2 * S));
    A->clip(tx - 1 * S, fy, room + 2 * S, fh);
    if (fcur_ != fanchor_) { float sa = upTo(std::min(fcur_, fanchor_)), sb = upTo(std::max(fcur_, fanchor_)); A->fill(on ? 0xFF2F5CB0 : 0xFF33415F); A->rect(tx + sa - fscroll_, fy + 6 * S, sb - sa, fh - 12 * S, 2 * S, 2 * S, 2 * S, 2 * S); }
    A->fill(findText_.empty() ? 0xFF6A6A6A : E_TEXT);
    A->text(findText_.empty() ? "Find" : u8(findText_).c_str(), tx - fscroll_, fy + fh / 2);
    if (on && std::fmod(t - lastActivity_, 1.0) < 0.6) { A->fill(E_CARET); A->rect(tx + cx - fscroll_, fy + 8 * S, 1.5f * S, fh - 16 * S, 0, 0, 0, 0); }
    A->clip(X, Y, Wd, Ht);
  }
  A->clip(0, 0, 0, 0);
  // hover help: compile error, or a sketch function's signature
  if (hoverPos_.line >= 0 && t - hoverSince_ > 0.45 && !drag_ && contains(mx_, my_)) {
    std::vector<std::string> tip; color tipCol = E_TEXT;
    auto dg = diag_.find(hoverPos_.line);
    int a, b;
    if (dg != diag_.end()) { tip.push_back(dg->second); tipCol = 0xFFFF8A80; }
    else if (wordAt(hoverPos_, a, b)) {
      auto it = apiHelp_.find(lines_[hoverPos_.line].substr(a, b - a));
      if (it != apiHelp_.end()) for (size_t i = 0; i < it->second.size() && i < 6; i++) tip.push_back(it->second[i]);
    }
    if (!tip.empty()) {
      A->textFont(mono_, 12.5f * S);
      float tw = 0; for (auto& s : tip) tw = std::max(tw, A->textWidth(s.c_str()));
      float th = tip.size() * 18 * S + 12 * S;
      float tx = std::min(mx_ + 12 * S, X + Wd - tw - 32 * S), ty = std::round(Y + (hoverPos_.line + 1) * lh_ - scrollY_ + 4 * S);
      if (ty + th > Y + Ht) ty = std::round(Y + hoverPos_.line * lh_ - scrollY_ - th - 4 * S);
      tx = std::max(tx, 8 * S);
      A->fill(0xFF070B14); A->rect(tx - 1, ty - 1, tw + 26 * S, th + 2, 7 * S, 7 * S, 7 * S, 7 * S);
      A->fill(0xFF1B2640); A->rect(tx, ty, tw + 24 * S, th, 6 * S, 6 * S, 6 * S, 6 * S);
      A->textAlign(LEFT, CENTER); A->fill(tipCol);
      for (size_t i = 0; i < tip.size(); i++) A->text(tip[i].c_str(), tx + 12 * S, ty + 6 * S + 9 * S + i * 18 * S);
    }
  }
}
