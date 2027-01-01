// Shows which line each compiler reports for a multi-line raw string, which read_literal()'s errors depend on.
// It isn't built. Compile it by hand, and the error about lines<> names one number for each case.
#include <algorithm>
#include <cstddef>

template<std::size_t N> struct string_with_line
{
    char chars[N]{};
    int line;
    consteval string_with_line(const char (&s)[N], int line = __builtin_LINE()) : line{line} { std::copy_n(s, N, chars); }
};
template<string_with_line S> consteval int operator""_line() { return S.line; }
template<string_with_line S> consteval int line_of_argument() { return S.line; }
consteval int line_of_call(const char*, int line = __builtin_LINE()) { return line; }
#define LINE_OF_MACRO(...) (sizeof(__VA_ARGS__), __LINE__)
template<int Literal, int Argument, int Call, int Macro> struct lines;

#line 100
constexpr int literal = R"(
  a
  b
)"_line;
#line 200
constexpr int argument = line_of_argument<R"(
  a
  b
)">();
#line 300
constexpr int call = line_of_call(R"(
  a
  b
)");
#line 400
constexpr int macro = LINE_OF_MACRO(R"(
  a
  b
)");
lines<literal, argument, call, macro> show_lines;
