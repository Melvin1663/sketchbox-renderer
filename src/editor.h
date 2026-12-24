// Code editor drawn with the GPU renderer: line numbers, smooth scrolling, selection, undo, find, bracket matching,
// Ctrl+click to jump to a definition, hover help for sketch functions, and compile errors marked on their lines.
#pragma once
#include "engine.h"
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct EdPos {
  int line = 0, col = 0;
  bool operator==(const EdPos& o) const { return line == o.line && col == o.col; }
  bool operator!=(const EdPos& o) const { return !(*this == o); }
  bool operator<(const EdPos& o) const { return line < o.line || (line == o.line && col < o.col); }
};

class CodeEditor {
 public:
  void init(SbApi* api, PFont mono, PFont ui, const std::string& apiHeaderPath);
  void setScale(float s) { S = s; }
  void setText(const std::string& utf8, bool keepUndo);
  std::string text(bool crlf) const;
  uint64_t version() const { return version_; }

  void draw(float x, float y, float w, float h, bool focused);   // also advances smooth scrolling
  bool contains(float x, float y) const { return x >= X && y >= Y && x < X + Wd && y < Y + Ht; }
  void mouseDown(float x, float y, bool shift, bool ctrl);
  void mouseMove(float x, float y, bool ctrl);
  void mouseUp();
  void wheel(float notches, bool horizontal);
  bool key(int vk, bool ctrl, bool shift, bool alt);   // true when the editor used the key
  void chr(uint32_t cp);
  bool needsFrames() const;                           // scrolling animation, drag auto-scroll, cursor blink, hover delay
  bool dragging() const { return drag_; }
  HCURSOR cursorAt(float x, float y, bool ctrl) const;
  void goToLine(int line1);                           // 1-based
  void setDiagnostics(const std::map<int, std::string>& lineToMessage);   // 1-based lines
  int cursorLine() const { return cur_.line + 1; }
  int cursorCol() const { return cur_.col + 1; }
  int lineCount() const { return (int) lines_.size(); }
  void openFind();
  void rightClick(float x, float y);                  // moves the caret there unless the click is on the selection
  bool hasSelection() const { return findFocused() ? fcur_ != fanchor_ : hasSel(); }   // of the field that has the keyboard
  bool findOpen() const { return findOpen_; }
  bool findFocused() const { return findOpen_ && findFocus_; }
  const std::u32string& findText() const { return findText_; }

 private:
  struct Snap { std::vector<std::u32string> lines; EdPos cur, anchor; };
  struct Span { int a, b; color c; };
  // text model
  std::vector<std::u32string> lines_ = { U"" };
  EdPos cur_, anchor_;
  int goalVcol_ = -1;
  uint64_t version_ = 1;
  std::vector<Snap> undo_, redo_;
  int lastEditKind_ = 0; double lastEditTime_ = 0;
  // view
  SbApi* A = nullptr; PFont mono_, ui_;
  float S = 1, X = 0, Y = 0, Wd = 0, Ht = 0;
  float scrollY_ = 0, scrollX_ = 0, targetY_ = 0, targetX_ = 0;
  float cw_ = 8, lh_ = 18, fontSize_ = 14, gutterW_ = 40, textX_ = 0;
  double lastFrame_ = 0, lastActivity_ = 0;
  bool focused_ = false;
  // mouse
  bool drag_ = false, dragScroll_ = false; float dragGrab_ = 0;
  float mx_ = -1, my_ = -1; bool ctrlHeld_ = false;
  double lastClickTime_ = 0; int clickCount_ = 0; float lastClickX_ = 0, lastClickY_ = 0;
  EdPos dragOrigin_, dragOriginEnd_;
  double hoverSince_ = 0; EdPos hoverPos_{-1, -1};
  // syntax state: block comment open at the start of each line
  std::vector<uint8_t> lineState_; bool stateDirty_ = true;
  // diagnostics, api help
  std::map<int, std::string> diag_;   // 0-based line
  std::map<std::u32string, std::vector<std::string>> apiHelp_;
  // find
  bool findOpen_ = false, findFocus_ = false; std::u32string findText_; std::vector<EdPos> findHits_; int findIndex_ = -1;
  int fcur_ = 0, fanchor_ = 0; bool findDrag_ = false; float fscroll_ = 0;   // caret, other end of the selection, text scroll of the find box
  struct FindSnap { std::u32string text; int cur, anchor; };
  std::vector<FindSnap> fundo_, fredo_; bool ftyping_ = false;

  // helpers
  bool hasSel() const { return cur_ != anchor_; }
  EdPos selStart() const { return cur_ < anchor_ ? cur_ : anchor_; }
  EdPos selEnd() const { return cur_ < anchor_ ? anchor_ : cur_; }
  EdPos clampPos(EdPos p) const;
  int vcol(int line, int col) const;
  int colFromVcol(int line, float vc) const;
  EdPos posAt(float x, float y) const;
  std::u32string getRange(EdPos a, EdPos b) const;
  EdPos replaceRange(EdPos a, EdPos b, const std::u32string& t);
  void pushUndo(int kind);
  void restore(Snap& s);
  void changed();
  void insertText(const std::u32string& t, int kind);
  void deleteSelection();
  void moveTo(EdPos p, bool shift);
  void ensureVisible();
  void recomputeState();
  void lineSpans(int line, std::vector<Span>& out) const;
  bool wordAt(EdPos p, int& a, int& b) const;
  bool findMatchingBracket(EdPos& open, EdPos& close) const;
  bool goToDefinition(const std::u32string& word);
  void refreshFind(bool jump, bool forward);
  void findBox(float& x, float& y, float& w, float& h) const;
  int findColAt(float x);
  void findInsert(const std::u32string& t, bool typing);
  bool findKey(int vk, bool ctrl, bool shift);
  void copySelection(bool cut);
  void paste();
  void indentLines(bool outdent);
  void toggleComment();
  void moveLines(int dir);
  void duplicateLine();
  void deleteLine();
  float visibleLines() const { return Ht / lh_; }
  float maxScrollY() const;
};
