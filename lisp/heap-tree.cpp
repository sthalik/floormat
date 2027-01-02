#include "heap-tree.hpp"
#include "error-message.hpp"
#include "compat/scratch-buffer.inl"

namespace floormat::lisp {

heap_syntax_tree::heap_syntax_tree() = default;
heap_syntax_tree::heap_syntax_tree(heap_syntax_tree&& other) noexcept = default;
heap_syntax_tree& heap_syntax_tree::operator=(heap_syntax_tree&& other) noexcept = default;
heap_syntax_tree::~heap_syntax_tree() = default;

bool heap_syntax_tree::has_error() const { return message_chars.size(); }
symbol_names heap_syntax_tree::symbols() const { return {chars, symbol_ranges, sorted_symbols}; }
StringView heap_syntax_tree::text_of(const item& x) const { return lisp::text_of(x, symbols()); }
ArrayView<const item> heap_syntax_tree::items_of(const item& list) const { return lisp::items_of(list, items); }

template<typename T> static HeapArray<T[]> copy_first(const ScratchBuffer<T>& array, u32 size)
{
    HeapArray<T[]> copy{DefaultInit, size};
    for (u32 i = 0; i < size; i++)
        copy[i] = array[i];
    return copy;
}

heap_syntax_tree read_text(StringView text, StringView file_name, u32 first_line)
{
    if (text.size() > ~u32{0} / 2)
        std::abort(); // Items have u32 indices, and a character can need two items.
    u32 text_size = u32(text.size());
    ScratchBuffer<item> items;
    ScratchBuffer<char> chars;
    ScratchBuffer<index_range> symbol_ranges;
    ScratchBuffer<u32> sorted_symbols;
    items.resize(NoInit, max_items_in(text_size));
    chars.resize(NoInit, max_chars_in(text_size));
    symbol_ranges.resize(NoInit, max_names_in(text_size));
    sorted_symbols.resize(NoInit, max_names_in(text_size));

    heap_syntax_tree tree;
    reader_error error;
    tree.top.position = {first_line, 1};
    reader r{.next_char = text.data(), .text_end = text.data() + text.size(), .items = items.data(),
             .chars = chars.data(), .symbols = {chars.data(), symbol_ranges.data(), sorted_symbols.data()},
             .max_size = text_size, .error = error, .line = first_line};
    if (r.read_all(tree.top))
    {
        tree.items = HeapArray<item[]>{DefaultInit, r.num_finished_items()};
        copy_used_items(items, r.num_finished_items(), tree.items.get(), tree.top);
        tree.chars = copy_first(chars, r.num_chars);
        tree.symbol_ranges = copy_first(symbol_ranges, r.symbols.num_symbols);
        tree.sorted_symbols = copy_first(sorted_symbols, r.symbols.num_symbols);
    }
    else
        tree.message_chars = message_of(error, file_name, chars.data()).chars;
    return tree;
}
StringView message_of(const heap_syntax_tree& tree) { return {tree.message_chars.get(), tree.message_chars.size()}; }

} // namespace floormat::lisp
