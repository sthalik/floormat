#pragma once
#include <cr/StringView.h>

namespace floormat::Test {

#ifdef __clang__
#pragma clang diagnostic push
// Clang 23 calls #embed an extension in C++26 too. https://github.com/llvm/llvm-project/issues/127610
#pragma clang diagnostic ignored "-Wc23-extensions"
#endif
constexpr inline u8 abbreviations_scm[]{
#embed "../lisp/samples/abbreviations.scm"
};
constexpr inline u8 comments_scm[]{
#embed "../lisp/samples/comments.scm"
};
constexpr inline u8 cons_scm[]{
#embed "../lisp/samples/cons.scm"
};
constexpr inline u8 life_cl[]{
#embed "../lisp/samples/life.cl"
};
#ifdef __clang__
#pragma clang diagnostic pop
#endif

template<usize N> StringView text_of_sample(const u8 (&bytes)[N]) { return {reinterpret_cast<const char*>(bytes), N}; }

} // namespace floormat::Test
