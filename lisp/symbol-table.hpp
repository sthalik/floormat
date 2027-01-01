#pragma once
#include <cr/ArrayView.h>
#include <cr/StringView.h>

namespace floormat::lisp {

struct index_range
{
    u32 first = 0, size = 0;
};

constexpr inline u32 no_symbol = ~u32{0};

// When no symbol has the name, symbol_index is no_symbol and insertion_point is its place in sorted_indices.
struct symbol_lookup_result
{
    u32 symbol_index, insertion_point;
};
// Names are sorted by their bytes, and a name comes before longer names that start with it.
constexpr symbol_lookup_result find_symbol(const char* chars, const index_range* ranges, const u32* sorted_indices,
                                           u32 num_symbols, const char* name, u32 name_size)
{
    u32 from = 0, to = num_symbols;
    while (from < to)
    {
        u32 middle = (from + to) / 2, index = sorted_indices[middle], size = ranges[index].size, i = 0;
        const char* other = chars + ranges[index].first;
        while (i < size && i < name_size && other[i] == name[i])
            i++;
        if (i == size && i == name_size)
            return {index, middle};
        else if (i < name_size && (i == size || u8(other[i]) < u8(name[i])))
            from = middle + 1;
        else
            to = middle;
    }
    return {no_symbol, from};
}

struct symbol_names
{
    ArrayView<const char> chars;
    ArrayView<const index_range> ranges;
    ArrayView<const u32> sorted_indices;

    constexpr StringView name(u32 symbol_index) const
    {
        auto range = ranges[symbol_index];
        return {chars.data() + range.first, range.size};
    }
    constexpr u32 find(StringView name) const
    {
        return find_symbol(chars.data(), ranges.data(), sorted_indices.data(), u32(sorted_indices.size()),
                           name.data(), u32(name.size())).symbol_index;
    }
};

struct symbol_table
{
    const char* chars;
    index_range* ranges;
    u32* sorted_indices;
    u32 num_symbols = 0;

    // Returns the index of the symbol whose name is at that range of chars. A new name keeps using the range.
    constexpr u32 find_or_add(index_range range)
    {
        auto [symbol_index, insertion_point] = find_symbol(chars, ranges, sorted_indices, num_symbols,
                                                           chars + range.first, range.size);
        if (symbol_index != no_symbol)
            return symbol_index;
        else
        {
            for (u32 i = num_symbols; i > insertion_point; i--)
                sorted_indices[i] = sorted_indices[i - 1];
            sorted_indices[insertion_point] = num_symbols;
            ranges[num_symbols] = range;
            return num_symbols++;
        }
    }
    // Removes the symbols that were added after the first num_kept.
    constexpr void keep_first(u32 num_kept)
    {
        if (num_kept < num_symbols)
        {
            u32 num_sorted = 0;
            for (u32 i = 0; i < num_symbols; i++)
                if (sorted_indices[i] < num_kept)
                    sorted_indices[num_sorted++] = sorted_indices[i];
            num_symbols = num_kept;
        }
    }
};

} // namespace floormat::lisp
