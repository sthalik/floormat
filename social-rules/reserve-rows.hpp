#pragma once
#include "compat/prelude.hpp"
#include "compat/heap-array.inl"
#include <algorithm>
#include <utility>

// Every compiled rule would inline a copy of this.
template<typename Row>
[[fm_noinline]] constexpr void grow_rows(floormat::HeapArray<Row[]>& rows, std::size_t num_kept_rows, std::size_t num_rows)
{
    auto new_size = std::max({num_rows, rows.size() * 2, std::size_t{16}});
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
