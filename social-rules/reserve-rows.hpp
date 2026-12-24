#pragma once
#include "compat/prelude.hpp"
#include "compat/heap-array.inl"
#include "entity/name-of.hpp"
#include <algorithm>
#include <utility>

// Warns once for each type of row and size, however many tables have rows of that type.
template<typename Row, std::size_t Size>
void warn_when_passing(std::size_t old_size, std::size_t new_size, std::size_t num_rows)
{
    if (old_size < Size && new_size >= Size)
    {
        auto name = floormat::name_of<Row>;
        fm_warn_once("a table of %.*s has %zu rows", int(name.size()), name.data(), num_rows);
    }
}

// Every compiled rule would inline a copy of this.
template<typename Row>
[[fm_noinline]] constexpr void grow_rows(floormat::HeapArray<Row[]>& rows, std::size_t num_kept_rows, std::size_t num_rows)
{
    auto new_size = std::max({num_rows, rows.size() * 2, std::size_t{16}});
    if !consteval
    {
        warn_when_passing<Row, 10'000>(rows.size(), new_size, num_rows);
        warn_when_passing<Row, 100'000>(rows.size(), new_size, num_rows);
        warn_when_passing<Row, 1'000'000>(rows.size(), new_size, num_rows);
    }
    floormat::HeapArray<Row[]> new_rows{floormat::DefaultInit, new_size};
    std::copy_n(rows.get(), num_kept_rows, new_rows.get());
    rows = std::move(new_rows);
}

// Makes room for num_rows rows and keeps the first num_kept_rows. Pointers into `rows` are lost when it grows.
template<typename Row>
constexpr void reserve_rows(floormat::HeapArray<Row[]>& rows, std::size_t num_kept_rows, std::size_t num_rows)
{
    if (num_rows > rows.size())
        grow_rows(rows, num_kept_rows, num_rows);
}
