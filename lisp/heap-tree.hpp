#pragma once
#include "reader.hpp"
#include "compat/heap-array.hpp"

namespace floormat::lisp {

struct heap_syntax_tree
{
    HeapArray<item[]> items;
    HeapArray<char[]> chars;
    HeapArray<index_range[]> symbol_ranges;
    HeapArray<u32[]> sorted_symbols;
    item top;
    HeapArray<char[]> message_chars; // empty when the text has no error

    heap_syntax_tree();
    heap_syntax_tree(heap_syntax_tree&& other) noexcept;
    heap_syntax_tree& operator=(heap_syntax_tree&& other) noexcept;
    ~heap_syntax_tree();

    bool has_error() const;
    symbol_names symbols() const;
    // Views and items taken from the tree stay valid when it is moved.
    StringView text_of(const item& x) const;
    ArrayView<const item> items_of(const item& list) const;
};

heap_syntax_tree read_text(StringView text, StringView file_name = {}, u32 first_line = 1);
StringView message_of(const heap_syntax_tree& tree);

} // namespace floormat::lisp
