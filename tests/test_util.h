// Minimal test harness: no dependencies, deterministic exit code.
#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace testing {

struct Case {
  const char* name;
  void (*fn)();
};

inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}

inline int& failures() {
  static int f = 0;
  return f;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

inline void fail(const char* file, int line, const std::string& msg) {
  std::printf("  FAIL %s:%d  %s\n", file, line, msg.c_str());
  ++failures();
}

inline std::string hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s.push_back(d[p[i] >> 4]);
    s.push_back(d[p[i] & 15]);
  }
  return s;
}

}  // namespace testing

#define TEST(name)                                            \
  static void name();                                         \
  static ::testing::Registrar reg_##name(#name, name);        \
  static void name()

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) ::testing::fail(__FILE__, __LINE__, "CHECK(" #cond ")");  \
  } while (0)

#define CHECK_EQ(a, b)                                                          \
  do {                                                                          \
    auto va = (a);                                                              \
    auto vb = (b);                                                              \
    if (!(va == vb)) ::testing::fail(__FILE__, __LINE__, "CHECK_EQ(" #a ", " #b ")"); \
  } while (0)

#define CHECK_HEX(ptr, n, expected)                                                  \
  do {                                                                               \
    std::string got = ::testing::hex((const uint8_t*)(ptr), (n));                    \
    if (got != (expected))                                                           \
      ::testing::fail(__FILE__, __LINE__, "hex mismatch: got " + got + " want " + (expected)); \
  } while (0)

#define TEST_MAIN()                                                                 \
  int main() {                                                                      \
    int run = 0;                                                                    \
    for (auto& c : ::testing::registry()) {                                         \
      std::printf("[ RUN  ] %s\n", c.name);                                         \
      int before = ::testing::failures();                                           \
      c.fn();                                                                       \
      ++run;                                                                        \
      std::printf("[ %s ] %s\n", ::testing::failures() == before ? " OK " : "FAIL", c.name); \
    }                                                                               \
    std::printf("%d tests, %d failures\n", run, ::testing::failures());             \
    return ::testing::failures() ? 1 : 0;                                           \
  }
