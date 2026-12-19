#pragma once
#include "defs.hpp"

namespace floormat {

class virtual_memory
{
    void release() noexcept;

    char* _data = nullptr;
    usize _size = 0;

public:
    struct page_range { usize offset, bytes; };

    constexpr virtual_memory() noexcept = default;
    // Takes ownership of bytes reserved at data. On Windows the destructor releases only the allocation at data.
    explicit virtual_memory(char* data, usize bytes) noexcept;
    ~virtual_memory() noexcept;
    virtual_memory(virtual_memory&& other) noexcept;
    virtual_memory& operator=(virtual_memory&& other) noexcept;
    fm_DISABLE_COPY(virtual_memory);

    // Releases the previous reservation.
    void reserve(usize bytes);
    // Rounds out to whole pages. Pages already committed keep their contents.
    void commit(usize offset, usize bytes);
    // offset and bytes must be multiples of page_size().
    // The pages must not be accessed before the next commit(), which returns them zeroed.
    void decommit(usize offset, usize bytes);
    // Like decommit(), but when is_lazy_decommit_supported() the system frees the pages only when it needs memory.
    // They stay accessible, and until a page is written it holds zeros or its old bytes.
    void decommit_lazily(usize offset, usize bytes);
    // Decommits each range like decommit_lazily(offset, bytes), in one system call where the system allows.
    void decommit_lazily(ArrayView<const page_range> ranges);
    static bool is_lazy_decommit_supported();
    // The new mapping has none of the old one's madvise() advice.
    static bool is_mapping_replaced_by_decommit();

    char* data() const;
    usize size() const;
    static usize page_size();

    // Returns committed pages holding bytes, at a multiple of alignment, a power of two.
    [[nodiscard]] static char* map_pages(usize bytes, usize alignment);
    // p and bytes must be a result of map_pages() and its argument.
    static void unmap_pages(char* p, usize bytes);
};

} // namespace floormat
