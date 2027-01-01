#include "spritebatch.hpp"
#include "quads-gl.hpp"
#include "object.hpp"
#include "anim-atlas.hpp"
#include "point.inl"
#include "depth.hpp"
#include "sprite-list.hpp"
#include "sprite-atlas.hpp"
#include "hwy.hpp"
#include "shaders/shader.hpp"
#include "loader/loader.hpp"
#include "compat/assume-aligned.hpp"
#include <cstring>
#include <cr/GrowableArray.h>
#include <cr/Memory.h>
#include <mg/Mesh.h>
#include <mg/Buffer.h>
#include <mg/Context.h>
#include <mg/Extensions.h>

namespace floormat {

namespace {

template<typename T>
u32 ensure_buffer_size(GL::Buffer& buf, u32 capacity, u32 count)
{
    if (count <= capacity) [[likely]]
        return capacity;
    constexpr auto factor = 1.5f;
    auto new_cap = u32((float)count * factor);
    if (!buf.id())
        buf = GL::Buffer{};
    buf.setData({nullptr, new_cap * sizeof(T)}, GL::BufferUsage::DynamicDraw);
    return new_cap;
}

struct merge_state
{
    struct run { u32 pos, end; };
    Array<run> runs;
    // Depth key in the high half, run in the low half: one load and one compare per replay level.
    Array<u64> tree;
};

struct quick_draw
{
    GL::Mesh _mesh{NoCreate};
    GL::Buffer _vertex_buffer{NoCreate}, _index_buffer{NoCreate};
};

// A slot holds the buffers of one draw() call. Writing a mapped slot waits for the GPU to finish its last draw,
// so there are enough for 3 frames of up to 4 draw() calls each.
constexpr u32 mapped_slot_count = 12, unmapped_slot_count = 3;

struct slot
{
    GL::Mesh mesh{NoCreate};
    GL::Buffer vertex_buffer_handle{NoCreate};
    GL::Buffer index_buffer_handle{NoCreate};
    Quads::vertexes* mapped_vertexes = nullptr;
    u32 mapped_capacity = 0;
    // How much of this slot's index buffer holds identity indexes. A permuted upload overwrites
    // them, so it drops back to 0 and the next identity upload rewrites from the start.
    u32 index_uploaded = 0;
    GLsync last_draw_fence = nullptr;

    ~slot() noexcept
    {
        if (last_draw_fence)
            glDeleteSync(last_draw_fence);
        if (mapped_vertexes)
            vertex_buffer_handle.unmap();
    }
};

void wait_for_fence(GLsync fence)
{
    GLenum ret;
    do
        ret = glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 1'000'000'000);
    while (ret == GL_TIMEOUT_EXPIRED);
    fm_assert(ret != GL_WAIT_FAILED);
}

template<typename T> void reserve(Array<T>& A, u32 size) // todo reuse this, many places naively reserve without 1.5
{
    if (arrayCapacity(A) < size)
        arrayReserve(A, (u32)((float)size * 1.5f));
    arrayResize(A, NoInit, size);
}

// arrayReserve() would reallocate it without the alignment.
void reserve_aligned(Array<u64>& A, u32 size)
{
    if (A.size() < size)
        A = Utility::allocateAligned<u64, 64>(NoInit, ((u32)((float)size * 1.5f) + 7) & ~7u);
}

// Sorts depths[0, n) ascending and sets indexes[i] = base + the position depths[i] came from.
// Equal depths keep their order. scratch needs n elements, starting on 64 bytes.
void sort_depths(u32* depths, u32* indexes, u32 base, u32 n, u64* scratch)
{
    scratch = assume_aligned<64>(scratch);
    // The index in the low half makes equal depths sort by position.
    for (auto i = 0u; i < n; i++)
        scratch[i] = (u64)depths[i] << 32 | (base + i);
    vqsort(scratch, n);
    for (auto i = 0u; i < n; i++)
    {
        depths[i] = (u32)(scratch[i] >> 32);
        indexes[i] = (u32)scratch[i];
    }
}

// k-way merge through a loser tree. Keys are unique, so equal depths leave in run order, which is
// emission order: the same order as sorting (depth, emission index).
void merge_runs(const u32* D, const u32* S, const u32* Starts, u32 k, u32 size,
                merge_state::run* runs, u64* T, u32* M)
{
    // Above every depth, which src/depth.cpp checks.
    constexpr auto exhausted = (u64)UINT32_MAX << 32;

    // Sentinel nodes have depth 0 and run k. Depths start above 0, so the build pushes every one of them out of T.
    for (auto i = 0u; i < k; i++)
    {
        runs[i] = {Starts[i], Starts[i + 1]};
        T[i] = k;
    }
    for (auto i = k - 1; i != (u32)-1; i--)
    {
        auto cur = (u64)D[Starts[i]] << 32 | i;
        for (u32 p = (k + i) / 2; p > 0; p /= 2)
            if (cur > T[p])
                std::swap(cur, T[p]);
        T[0] = cur;
    }

    for (auto i = 0u; i < size; i++)
    {
        const auto w = (u32)T[0];
        auto& rw = runs[w];
        M[i] = S[rw.pos];
        rw.pos++;
        auto cur = rw.pos < rw.end ? (u64)D[rw.pos] << 32 | w : exhausted | w;

        // Selects, so the compiler emits cmov. A branch here mispredicts: the outcome depends on the depths.
        for (u32 p = (k + w) / 2; p > 0; p /= 2)
        {
            const auto t = T[p];
            const bool lt = t < cur;
            const auto loser = lt ? cur : t;
            cur = lt ? t : cur;
            T[p] = loser;
        }
        T[0] = cur;
    }
}

} // namespace

struct SpriteBatch::Impl
{
    merge_state m;

    quick_draw quick;

    // index_buffer stays identity for its whole life, so every slot can share one monotone
    // upload watermark into it. A permuted order goes to index_permuted instead.
    Array<Quads::indexes> index_buffer, index_permuted;

    Array<Quads::vertexes> verts;
    Quads::vertexes* vertex_dest = nullptr;
    // Counts quads. clear() zeroes it, so the next begin_chunk() calls reserve_vertex_dest().
    u32 vertex_dest_capacity = 0;
    // depths[i] is the depth of quad sort_indexes[i]. Below AVX2, end_chunk<true> sorts both in
    // place, so the merge reads a key without going through sort_indexes first.
    Array<u32> depths;
    Array<u32> starts, sort_indexes, merge_output, perm;
    Array<u64> sort_keys;

    slot slots[mapped_slot_count];
    u32 slot_count = unmapped_slot_count;
    u32 slot_idx = 0;
    u32 buffer_capacity = 0;
    u32 last_start = 0;
    // Where emit() writes next. verts and depths only grow within a frame, so their size() is
    // past the written quads. last_start is the quad count.
    u32 emit_pos = 0;
    bool in_chunk = false;
    // True only while sort_indexes[i] == i for all i. Cleared by both things that permute
    // sort_indexes: end_chunk<true> below AVX2 and sort_vertex_buffer(). Only clear() sets it back.
    bool sort_indexes_in_orig_order = true;
    bool buffer_storage_supported = false;

    void reserve_vertex_dest(u32 size);
};

ArrayView<const u32> SpriteBatch::merged_order() const { return impl->sort_indexes; }

SpriteBatch::SpriteBatch()
{
    auto& impl = *this->impl;
    arrayReserve(impl.index_buffer, 16);
    arrayReserve(impl.verts, 16);
    arrayReserve(impl.depths, 16);
    arrayReserve(impl.starts, 16);
    arrayAppend(impl.starts, 0u);
    arrayReserve(impl.sort_indexes, 16);
    impl.buffer_storage_supported = GL::Context::hasCurrent() &&
        GL::Context::current().isExtensionSupported<GL::Extensions::ARB::buffer_storage>();
    impl.slot_count = impl.buffer_storage_supported ? mapped_slot_count : unmapped_slot_count;
}

SpriteBatch::~SpriteBatch() noexcept = default;

[[fm_always_inline]] void SpriteBatch::begin_chunk(u32 max_quads)
{
    auto& impl = *this->impl;
    fm_debug2_assert(!impl.in_chunk);
    fm_debug2_assert(impl.sort_indexes.size() == impl.last_start);
    fm_debug2_assert(impl.last_start <= impl.vertex_dest_capacity);
    impl.in_chunk = true;
    const auto size = impl.last_start + max_quads;
    if (impl.vertex_dest_capacity < size)
        impl.reserve_vertex_dest(size);
    if (impl.depths.size() < size)
        reserve(impl.depths, size);
    impl.emit_pos = impl.last_start;
}

void SpriteBatch::Impl::reserve_vertex_dest(u32 size)
{
    if (!buffer_storage_supported)
    {
        reserve(verts, size);
        vertex_dest = verts.data();
        vertex_dest_capacity = size;
    }
    else
    {
        auto& s = slots[slot_idx];
        if (s.last_draw_fence)
        {
            wait_for_fence(s.last_draw_fence);
            glDeleteSync(s.last_draw_fence);
            s.last_draw_fence = nullptr;
        }
        if (s.mapped_capacity < size)
        {
            using SF = GL::Buffer::StorageFlag;
            using MF = GL::Buffer::MapFlag;
            const auto capacity = (u32)((float)size * 1.5f);
            const auto bytes = (GLsizeiptr)(capacity * sizeof(Quads::vertexes));
            auto buf = GL::Buffer{};
            buf.setStorage((usize)bytes, SF::MapWrite|SF::MapPersistent|SF::MapCoherent);
            auto* const V = reinterpret_cast<Quads::vertexes*>(
                buf.map(0, bytes, MF::Write|MF::Persistent|MF::Coherent).data());
            fm_assert(V);
            // Copied on the GPU, since reading a mapping made without MapFlag::Read is undefined.
            if (last_start > 0)
                GL::Buffer::copy(s.vertex_buffer_handle, buf, 0, 0, (GLsizeiptr)(last_start * sizeof(Quads::vertexes)));
            if (s.mapped_vertexes)
                s.vertex_buffer_handle.unmap();
            s.vertex_buffer_handle = move(buf);
            // Its vertex array refers to the old buffer. draw() makes a new one.
            s.mesh = GL::Mesh{NoCreate};
            s.mapped_vertexes = V;
            s.mapped_capacity = capacity;
        }
        vertex_dest = s.mapped_vertexes;
        vertex_dest_capacity = s.mapped_capacity;
    }
}

void SpriteBatch::clear()
{
    auto& impl = *this->impl;
    fm_debug2_assert(!impl.in_chunk);
    arrayClear(impl.verts);
    arrayClear(impl.depths);
    arrayClear(impl.starts);
    arrayAppend(impl.starts, 0u); // leading bound, so end_chunk appends only run ends
    arrayClear(impl.sort_indexes);
    arrayClear(impl.merge_output);
    arrayClear(impl.m.runs);
    arrayClear(impl.m.tree);
    //arrayClear(impl.index_buffer);
    impl.vertex_dest_capacity = 0;
    impl.last_start = 0;
    impl.emit_pos = 0;
    impl.in_chunk = false;
    impl.sort_indexes_in_orig_order = true;
}

void SpriteBatch::ensure_allocated(u32 count)
{
    auto& impl = *this->impl;
    if (count <= impl.buffer_capacity) [[likely]]
        return;
    u32 new_cap = 0;
    for (auto i = 0u; i < impl.slot_count; i++)
    {
        auto& s = impl.slots[i];
        new_cap = ensure_buffer_size<Quads::indexes>(s.index_buffer_handle, impl.buffer_capacity, count);
        if (!impl.buffer_storage_supported)
        {
            const auto cap = ensure_buffer_size<Quads::vertexes>(s.vertex_buffer_handle, impl.buffer_capacity, count);
            (void)cap;
            fm_debug2_assert(cap == new_cap);
        }
        s.index_uploaded = 0; // setData() orphaned the old contents
    }
    impl.buffer_capacity = new_cap;
}

void SpriteBatch::emit(const Quads::vertexes& vertexes, u32 depth)
{
    auto& impl = *this->impl;
    fm_debug3_assert(impl.in_chunk);
    const auto i = impl.emit_pos++;
    fm_debug3_assert(i < impl.vertex_dest_capacity);
    impl.vertex_dest[i] = vertexes;
    impl.depths.data()[i] = depth;
}

// Defined before any use. A specialization named earlier is declared from the header and never
// gets fm_always_inline.
template<bool do_sort>
[[fm_always_inline]]
void SpriteBatch::end_chunk()
{
    auto& impl = *this->impl;
    fm_debug2_assert(impl.in_chunk);
    impl.in_chunk = false;

    const auto first = impl.last_start;
    const auto last = impl.emit_pos;
    auto& S = impl.sort_indexes;

    fm_debug2_assert(last <= impl.vertex_dest_capacity);

    if (first == last) [[unlikely]]
        return;

    fm_debug2_assert(S.size() == first);

    reserve(S, last);
    // A copy. Once last's address escapes, clang reloads it in the loop below and leaves the loop scalar.
    arrayAppend(impl.starts, auto(last));
    impl.last_start = last;

    // The sort uses xmm6-xmm14, which Win64 makes callee-saved. With a runtime do_sort,
    // unsorted calls saved them too.
    if constexpr(do_sort)
    {
        // From AVX2 up, sort_vertex_buffer() vqsorts every quad at once. Only the merge needs sorted runs.
        if (!vqsort_avx2_or_better())
        {
            const auto n = last - first;
            reserve_aligned(impl.sort_keys, n);
            sort_depths(impl.depths.data() + first, S.data() + first, first, n, impl.sort_keys.data());
            impl.sort_indexes_in_orig_order = false;
            return;
        }
    }

    auto* const Sp = S.data();
    for (auto i = first; i < last; i++)
        Sp[i] = i;
}

template void SpriteBatch::end_chunk<false>();
template void SpriteBatch::end_chunk<true>();

void SpriteBatch::emit(SpriteList& list)
{
    const auto size = list.size();
    begin_chunk(size);
    auto& impl = *this->impl;
    const auto first = impl.emit_pos;

    const auto* const Vin = list.Vertexes.data();
    const auto* const Din = list.Depths.data();
    auto* const V = impl.vertex_dest + first;
    auto* const D = impl.depths.data() + first;
    if (size)
    {
        std::memcpy(V, Vin, size * sizeof *Vin);
        std::memcpy(D, Din, size * sizeof *Din);
    }
    impl.emit_pos += size;
    end_chunk<false>();
}

// Sorting the zip_view directly moves 124 bytes per iter_move to order by a 4-byte key. Sort a
// permutation instead, then walk its cycles in place.
void SpriteBatch::sort_by_depth(SpriteList& list)
{
    auto& impl = *this->impl;
    const auto n = list.size();
    if (n < 2 || vqsort_avx2_or_better())
        return;

    reserve(impl.perm, n);
    reserve_aligned(impl.sort_keys, n);
    sort_depths(list.Depths.data(), impl.perm.data(), 0, n, impl.sort_keys.data());

    auto* const V = list.Vertexes.data();
    auto* const P = impl.perm.data();

    for (auto i = 0u; i < n; i++)
    {
        if (P[i] == i)
            continue;
        const auto v = V[i];
        auto j = i;
        for (;;)
        {
            const auto k = P[j];
            P[j] = j; // P[j] == j is also the visited mark, so no second array is needed
            if (k == i)
                break;
            V[j] = V[k];
            j = k;
        }
        V[j] = v;
    }
}

void SpriteBatch::sort_vertex_buffer(bool do_sort)
{
    auto& impl = *this->impl;
    fm_assert(!impl.in_chunk);

    const auto size = impl.last_start;
    const auto k = (u32)impl.starts.size() - 1; // number of runs

    fm_debug_assert(impl.merge_output.isEmpty());
    fm_debug_assert(impl.m.runs.isEmpty());
    fm_debug_assert(impl.m.tree.isEmpty());

    // Array::operator[] is bounds-checked unless NDEBUG is defined.
    const auto* const D = impl.depths.data();
    const auto* const S = impl.sort_indexes.data();
    const auto* const Starts = impl.starts.data();
    const bool vq = vqsort_avx2_or_better();

#ifndef FM_NO_DEBUG3
    // end_chunk<false> trusts the caller to have sorted the run. The only such caller feeding
    // a sorted batch is chunk::scenery_static_mesh, sorted under `if (modify_static)`.
    if (do_sort && !vq)
        for (auto r = 0u; r < k; r++)
            for (auto i = Starts[r] + 1; i < Starts[r + 1]; i++)
                fm_assert(D[i-1] <= D[i]);
#endif

    if (!do_sort || k == 0 || (k == 1 && !vq))
    {
        // sort skipped (depth-buffered opaque pass), empty, or one run already sorted by
        // end_chunk — sort_indexes already holds the order draw() needs.
        return;
    }

    reserve(impl.merge_output, size);
    auto* const M = impl.merge_output.data();

    if (vq)
    {
        reserve_aligned(impl.sort_keys, size);
        auto* const K = assume_aligned<64>(impl.sort_keys.data());
        for (auto i = 0u; i < size; i++)
            K[i] = (u64)D[i] << 32 | S[i];
        vqsort(K, size);
        for (auto i = 0u; i < size; i++)
            M[i] = (u32)K[i];
    }
    else
    {
        // Runs are never empty: end_chunk() returns before appending to starts when first == last.
        reserve(impl.m.runs, k);
        reserve(impl.m.tree, k);
        merge_runs(D, S, Starts, k, size, impl.m.runs.data(), impl.m.tree.data(), M);
    }

    // swap so draw() reads merged order from sort_indexes
    std::swap(impl.sort_indexes, impl.merge_output);
    impl.sort_indexes_in_orig_order = false;
}

void SpriteBatch::unsort_vertex_buffer()
{
    auto& impl = *this->impl;
    fm_assert(!impl.in_chunk);
    // The early-out fills V and returns without swapping, so it leaves merge_output empty.
    if (!impl.merge_output.isEmpty())
    {
        std::swap(impl.sort_indexes, impl.merge_output);
        arrayClear(impl.merge_output);
    }
    arrayClear(impl.m.runs);
    arrayClear(impl.m.tree);
}

void SpriteBatch::draw(tile_shader& shader, bool do_sort)
{
    auto& impl = *this->impl;
    fm_assert(!impl.in_chunk);
    const auto size = impl.last_start;

    if (size == 0)
        return;

    // raise the per-draw cap by widening Quads::index_type in src/quads.hpp.
    fm_assert(size <= Quads::max_quads_per_buffer);

    const auto& S = impl.sort_indexes;
    fm_debug_assert(size == S.size());
    fm_debug_assert(size <= impl.vertex_dest_capacity);
    fm_debug_assert(impl.starts.size() > 1);
    fm_debug_assert(impl.merge_output.isEmpty());

    // Nothing permuted sort_indexes, so the merged order is the emission order and the index
    // permutation would come out identity.
    const bool direct = !do_sort && impl.sort_indexes_in_orig_order;
    if (!direct)
        sort_vertex_buffer(do_sort);
    ensure_allocated(size);

    auto& slot = impl.slots[impl.slot_idx];
    // A coherent mapping makes emit()'s writes visible to the draw below.
    if (!impl.buffer_storage_supported)
        slot.vertex_buffer_handle.setSubData(0, ArrayView{ impl.verts.data(), size });

    if (direct)
    {
        auto& I = impl.index_buffer;
        const auto Isz = (u32)I.size();
        reserve(I, size);
        for (auto i = Isz; i < size; i++)
            I[i] = Quads::quad_indexes(i);
        // quad_indexes(i) depends only on i, so already-uploaded entries never go stale
        if (size > slot.index_uploaded)
        {
            slot.index_buffer_handle.setSubData(GLintptr(slot.index_uploaded * sizeof(Quads::indexes)),
                                                ArrayView{ I.data() + slot.index_uploaded, size - slot.index_uploaded });
            slot.index_uploaded = size;
        }
    }
    else
    {
        // Winding survives because quad_indexes(N) offsets a fixed pattern by N*vertexes_per_quad.
        auto& I = impl.index_permuted;
        reserve(I, size);
        auto* const Ip = I.data();
        const auto* const Sp = S.data();
        for (auto i = 0u; i < size; i++)
            Ip[i] = Quads::quad_indexes(Sp[i]);
        slot.index_buffer_handle.setSubData(0, ArrayView{ Ip, size });
        slot.index_uploaded = 0;
    }

    auto& mesh = slot.mesh;
    if (!mesh.id())
    {
        mesh = GL::Mesh{GL::MeshPrimitive::Triangles};
        mesh.addVertexBuffer(slot.vertex_buffer_handle, 0, tile_shader::Position{}, tile_shader::TextureCoordinates{}, tile_shader::Depth{},
                             tile_shader::LightmapSampleOffset{tile_shader::LightmapSampleOffset::DataType::Short},
                             tile_shader::Ambient{tile_shader::Ambient::DataType::Half},
                             tile_shader::LightCoefficient{tile_shader::LightCoefficient::DataType::Half});
        mesh.setIndexBuffer(slot.index_buffer_handle, 0, Quads::index_gl_type);
    }
    mesh.setCount((Int)(Quads::indexes_per_quad * size));
    fm_assert(mesh.isIndexed());

    shader.draw(loader.atlas().texture(), mesh);

    if (impl.buffer_storage_supported)
    {
        fm_debug_assert(!slot.last_draw_fence);
        slot.last_draw_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    impl.slot_idx = (impl.slot_idx + 1) % impl.slot_count;
    clear();
}

void SpriteBatch::emit_quick(tile_shader& shader, const anim_atlas& atlas, rotation r, usize frame,
                             const Vector3& center, const Quads::depths& depth)
{
    auto& impl = *this->impl;
    const auto pos = atlas.frame_quad(center, r, frame);
    const auto& g = atlas.group(r);
    const auto* sp = g.sprites[frame];
    fm_debug3_assert(sp);
    const auto uv3 = loader.atlas().texcoords_for(sprite{sp}, !g.mirror_from.isEmpty());
    const auto vertexes = Quads::make_vertexes(pos, uv3, depth);
    auto& quick = impl.quick;
    auto& mesh = quick._mesh;

    if (!quick._vertex_buffer.id())
        quick._vertex_buffer = GL::Buffer{{nullptr, sizeof vertexes}, GL::BufferUsage::DynamicDraw};
    quick._vertex_buffer.setSubData(0, {&vertexes, 1});

    if (!quick._index_buffer.id())
    {
        const auto indexes = Quads::quad_indexes(0);
        quick._index_buffer = GL::Buffer{{&indexes, 1}, GL::BufferUsage::StaticDraw};
    }

    if (!mesh.id())
    {
        mesh = GL::Mesh{GL::MeshPrimitive::Triangles};
        mesh.addVertexBuffer(quick._vertex_buffer, 0, tile_shader::Position{}, tile_shader::TextureCoordinates{}, tile_shader::Depth{},
                             tile_shader::LightmapSampleOffset{tile_shader::LightmapSampleOffset::DataType::Short},
                             tile_shader::Ambient{tile_shader::Ambient::DataType::Half},
                             tile_shader::LightCoefficient{tile_shader::LightCoefficient::DataType::Half});
        mesh.setIndexBuffer(quick._index_buffer, 0, Quads::index_gl_type);
        mesh.setCount((Int)Quads::indexes_per_quad);
        fm_debug3_assert(mesh.isIndexed());
    }
    shader.draw(loader.atlas().texture(), quick._mesh);
}

} // namespace floormat
