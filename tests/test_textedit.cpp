#include <string>

#include "app/text_edit.h"
#include "test_util.h"

using ui::TextEdit;

namespace {
// Deterministic fake metrics: every character is 8 px wide.
int measure(const std::string& s) { return int(s.size()) * 8; }
TextEdit::Measure fn() { return TextEdit::Measure([](const std::string& s) { return measure(s); }); }
}  // namespace

TEST(insert_at_caret) {
  TextEdit e;
  e.setText("helloworld");
  e.caret = 5;
  CHECK(e.insert(" "));
  CHECK(e.text == "hello world");
  CHECK_EQ(e.caret, 6);
  e.moveHome();
  CHECK(e.insert(">> "));
  CHECK(e.text == ">> hello world");
  CHECK_EQ(e.caret, 3);
}

TEST(backspace_and_delete) {
  TextEdit e;
  e.setText("abcd");
  CHECK_EQ(e.caret, 4);
  CHECK(e.backspace());
  CHECK(e.text == "abc");
  CHECK_EQ(e.caret, 3);
  e.moveHome();
  CHECK(!e.backspace());  // nothing before the caret
  CHECK(e.deleteForward());
  CHECK(e.text == "bc");
  CHECK_EQ(e.caret, 0);
  e.moveEnd();
  CHECK(!e.deleteForward());
}

TEST(navigation) {
  TextEdit e;
  e.setText("hello");
  e.moveHome();
  CHECK_EQ(e.caret, 0);
  CHECK(e.moveRight());
  CHECK_EQ(e.caret, 1);
  CHECK(e.moveLeft());
  CHECK_EQ(e.caret, 0);
  CHECK(!e.moveLeft());
  e.moveEnd();
  CHECK_EQ(e.caret, 5);
  CHECK(!e.moveRight());
  e.caret = 99;
  e.clampCaret();
  CHECK_EQ(e.caret, 5);
  e.caret = -3;
  e.clampCaret();
  CHECK_EQ(e.caret, 0);
}

TEST(hit_testing_places_caret_between_characters) {
  TextEdit e;
  e.setText("abcdef");  // 6 chars, each 8 px
  CHECK_EQ(e.indexFromX(0, fn()), 0);
  CHECK_EQ(e.indexFromX(3, fn()), 0);
  CHECK_EQ(e.indexFromX(5, fn()), 1);
  CHECK_EQ(e.indexFromX(12, fn()), 2);   // between 'b' and 'c'
  CHECK_EQ(e.indexFromX(20, fn()), 3);   // between 'c' and 'd'
  CHECK_EQ(e.indexFromX(48, fn()), 6);   // past the end
  CHECK_EQ(e.indexFromX(-10, fn()), 0);
}

TEST(horizontal_scroll_keeps_caret_visible) {
  TextEdit e;
  e.setText(std::string(40, 'x'));  // 320 px of text
  const int innerWidth = 100;
  e.moveEnd();
  e.ensureVisible(innerWidth, fn());
  int x = e.caretX(fn());
  CHECK(x - e.scrollPx <= innerWidth);
  CHECK(x - e.scrollPx >= 0);
  e.moveHome();
  e.ensureVisible(innerWidth, fn());
  CHECK_EQ(e.scrollPx, 0);
  // A click far right then ensureVisible keeps the caret inside too.
  e.caret = e.indexFromX(e.scrollPx + innerWidth - 4, fn());
  e.ensureVisible(innerWidth, fn());
  CHECK(e.caretX(fn()) - e.scrollPx <= innerWidth);
}

TEST(typing_after_click_matches_a_real_sequence) {
  // Click between 'A' and 'B', then type "x", then press End and type "y".
  TextEdit e;
  e.setText("AB");
  e.caret = e.indexFromX(8, fn());  // start of 'B'
  CHECK_EQ(e.caret, 1);
  e.insert("x");
  CHECK(e.text == "AxB");
  e.moveEnd();
  e.insert("y");
  CHECK(e.text == "AxBy");
  e.backspace();
  CHECK(e.text == "AxB");
  CHECK_EQ(e.caret, 3);
}

TEST_MAIN()
