// Find box as a text field: select all, copy, cut, paste, undo, words. Uses its own clipboard (EDITOR_TEST).
#include "../src/engine.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
#define private public   // the test looks at the find box itself
#include "../src/editor.h"
#undef private
#include "../src/editor.cpp"
#include <cstdio>
static int bad = 0;
// stand-ins for the engine: 10 px per column, and a style that must be back in place after every click
static int styleDepth = 0, leaks = 0;
namespace engine { void saveStyle() { styleDepth++; } void restoreStyle() { styleDepth--; } int uiCells(PFont, uint32_t cp) { return cp >= 0x1100 ? 2 : 1; } }
static void t_textFont(PFont, float) { if (!styleDepth) leaks++; }
static float t_textWidth(const char* s) { float w = 0; for (; *s; s++) if ((*s & 0xC0) != 0x80) w += (unsigned char) *s >= 0xE0 ? 20.f : 10.f; return w; }
static std::string f(CodeEditor& e) { return u8(e.findText()); }
#define CHECK(c) do { bool ok = (c); printf("%s %s\n", ok ? "ok  " : "FAIL", #c); bad += !ok; } while (0)
int main() {
  CodeEditor e; const std::string code = "float speed = 2;\nfloat size = 3;\nint speedUp = 1;"; e.setText(code, false);
  auto k = [&](int vk, bool ctrl = false, bool shift = false) { return e.key(vk, ctrl, shift, false); };
  auto type = [&](const char* s) { while (*s) e.chr((unsigned char) *s++); };
  k('F', true); type("speed"); CHECK(f(e) == "speed"); CHECK(e.cursorLine() == 1);
  k(VK_RETURN); CHECK(e.cursorLine() == 3);
  k('A', true); CHECK(e.hasSelection()); k('C', true); CHECK(g_testClip == U"speed");
  k('X', true); CHECK(f(e) == ""); CHECK(e.text(false) == code);          // Ctrl+X never cuts the code
  k('V', true); k('V', true); CHECK(f(e) == "speedspeed");
  k('Z', true); CHECK(f(e) == "speed"); k('Y', true); CHECK(f(e) == "speedspeed"); k('Z', true); k('Z', true, true); CHECK(f(e) == "speedspeed");
  CHECK(e.text(false) == code);
  k('A', true); type("float size"); CHECK(f(e) == "float size"); CHECK(e.cursorLine() == 2);   // typing replaces the selection
  k(VK_LEFT, true, true); k('C', true); CHECK(g_testClip == U"size"); k(VK_DELETE); CHECK(f(e) == "float ");
  k(VK_HOME); k(VK_DELETE); CHECK(f(e) == "loat "); k(VK_END); k(VK_BACK, true); CHECK(f(e) == "");
  g_testClip = U"int\tspeedUp\nsecond line"; k('V', true); CHECK(f(e) == "int speedUp");
  k(VK_HOME); k(VK_RIGHT, false, true); k(VK_RIGHT, false, true); k('X', true); CHECK(f(e) == "t speedUp"); CHECK(g_testClip == U"in");
  k('D', true); k(VK_OEM_2, true); k('K', true, true); k(VK_TAB); CHECK(e.text(false) == code);   // editor shortcuts stay out of the code
  k('F', true); CHECK(e.hasSelection());
  CHECK(!e.key(VK_F4, false, false, true));                                // Alt+F4 passes through
  {   // mouse: click, Shift+click, double click, and the same with Japanese
    SbApi api = {}; api.textFont = t_textFont; api.textWidth = t_textWidth;
    e.init(&api, PFont(), PFont(), ""); k('A', true); type("int speed");
    float bx, by, bw, bh; e.findBox(bx, by, bw, bh); float x = bx + 12, y = by + 5;   // text starts 12 px into the box
    e.mouseDown(x + 41, y, false, false); e.mouseUp(); e.mouseDown(x + 69, y, true, false); e.mouseUp(); k('C', true); CHECK(g_testClip == U"spe");
    e.mouseDown(x + 11, y, false, false); e.mouseUp(); e.mouseDown(x + 11, y, false, false); e.mouseUp(); k('C', true); CHECK(g_testClip == U"int");
    k('A', true); g_testClip = U"\u65E5\u672C\u8A9E"; k('V', true); e.mouseDown(x + 24, y + 9, false, false); e.mouseUp(); k(VK_END, false, true); k('C', true); CHECK(g_testClip == U"\u672C\u8A9E");
    CHECK(leaks == 0 && styleDepth == 0);                                 // never touches the sketch's text style
  }
  k(VK_ESCAPE); CHECK(!e.findOpen()); k('A', true); k('C', true); CHECK(g_testClip.size() == code.size());
  k('X', true); CHECK(e.text(false) == ""); k('Z', true); CHECK(e.text(false) == code);          // the code itself still works
  printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad;
}
