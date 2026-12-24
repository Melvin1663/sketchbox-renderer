// Find box as a text field: select all, copy, cut, paste, undo, words. Uses its own clipboard (EDITOR_TEST).
#include "../src/editor.cpp"
#include <cstdio>
static int bad = 0;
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
  k(VK_ESCAPE); CHECK(!e.findOpen()); k('A', true); k('C', true); CHECK(g_testClip.size() == code.size());
  k('X', true); CHECK(e.text(false) == ""); k('Z', true); CHECK(e.text(false) == code);          // the code itself still works
  printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad;
}
