// Small editable-text model used by the toolbar fields (caret, scrolling,
// hit-testing).  Framework-free and unit-testable: measuring is injected.
#pragma once

#include <climits>
#include <cstdlib>
#include <functional>
#include <string>

namespace ui {

struct TextEdit {
  std::string text;
  int caret = 0;     // 0..text.size()
  int scrollPx = 0;  // horizontal scroll of the rendered text, in pixels
  uint64_t blinkResetMs = 0;

  using Measure = std::function<int(const std::string&)>;

  void setText(const std::string& s) {
    text = s;
    caret = int(text.size());
    scrollPx = 0;
  }

  void clear() {
    text.clear();
    caret = 0;
    scrollPx = 0;
  }

  bool empty() const { return text.empty(); }
  int size() const { return int(text.size()); }

  void clampCaret() {
    if (caret < 0) caret = 0;
    if (caret > size()) caret = size();
  }

  // Inserts `s` at the caret and returns true if anything changed.
  bool insert(const std::string& s) {
    if (s.empty()) return false;
    clampCaret();
    text.insert(size_t(caret), s);
    caret += int(s.size());
    return true;
  }

  bool backspace() {
    if (caret <= 0) return false;
    clampCaret();
    if (caret <= 0) return false;
    text.erase(size_t(caret - 1), 1);
    --caret;
    return true;
  }

  bool deleteForward() {
    clampCaret();
    if (caret >= size()) return false;
    text.erase(size_t(caret), 1);
    return true;
  }

  bool moveLeft() {
    if (caret <= 0) return false;
    --caret;
    return true;
  }

  bool moveRight() {
    if (caret >= size()) return false;
    ++caret;
    return true;
  }

  void moveHome() { caret = 0; }
  void moveEnd() { caret = size(); }

  int caretX(const Measure& measure) const {
    int c = caret;
    if (c < 0) c = 0;
    if (c > size()) c = size();
    return measure(text.substr(0, size_t(c)));
  }

  // Keeps the caret inside a field whose text area is `innerWidth` pixels wide.
  void ensureVisible(int innerWidth, const Measure& measure) {
    if (innerWidth <= 0) {
      scrollPx = 0;
      return;
    }
    int x = caretX(measure);
    int margin = 3;
    if (x - scrollPx > innerWidth - margin) scrollPx = x - (innerWidth - margin);
    if (x - scrollPx < margin) scrollPx = x - margin;
    if (scrollPx < 0) scrollPx = 0;
  }

  // Caret position for a click at `x` pixels from the text origin.  A click in
  // the left half of a character goes before it, the right half after it.
  int indexFromX(int x, const Measure& measure) const {
    if (x <= 0) return 0;
    int previous = 0;
    for (int i = 0; i < size(); ++i) {
      int next = measure(text.substr(0, size_t(i + 1)));
      int middle = (previous + next) / 2;
      if (x < middle) return i;
      previous = next;
    }
    return size();
  }
};

}  // namespace ui
