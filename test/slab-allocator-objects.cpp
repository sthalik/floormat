#include "compat/slab-allocator-std.hpp"
#include "slab-allocator-tests.hpp"
#include <deque>
#include <initializer_list>
#include <list>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace floormat {

using namespace floormat::slab_test;

namespace {

using enum slab::thread_model;

struct global_test_tag;
using global_test_resource = slab::memory_resource<global_test_tag, without_guard_pages(single_threaded)>;
constinit global_test_resource global_test_memory_resource;

} // namespace

template<>
constexpr inline global_test_resource* slab::global_resource<global_test_resource> = &global_test_memory_resource;

namespace {

// std::vector allows an incomplete element type, which slab::std_allocator must support.
struct self_referential_node
{
    std::vector<self_referential_node, slab::std_allocator<self_referential_node, default_resource>> children;
};

template<u32 I> struct distinct_16_byte_object { u64 words[2]; };

struct product_or_sum
{
    u32 value;
    product_or_sum(u32 a, u32 b) noexcept;
    product_or_sum(std::initializer_list<u32> list) noexcept;
};

product_or_sum::product_or_sum(u32 a, u32 b) noexcept: value{a * b} {}

product_or_sum::product_or_sum(std::initializer_list<u32> list) noexcept: value{0}
{
    for (u32 x : list)
        value += x;
}

struct throwing_constructor
{
    u64 values[4];
    explicit throwing_constructor(u32 x);
};

throwing_constructor::throwing_constructor(u32 x): values{x, x, x, x}
{
    if (x == 13)
        throw x;
}

struct throwing_destructor
{
    u64 values[4];
    ~throwing_destructor() noexcept(false);
};

throwing_destructor::~throwing_destructor() noexcept(false)
{
    if (values[0] == 19)
        throw values[0];
}

[[fm_noinline]] void test_construct_and_destroy()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    struct derived_object : product_or_sum {};
    static_assert(can_destroy<slab::allocator<product_or_sum, R>, product_or_sum>);
    static_assert(!can_destroy<slab::allocator<product_or_sum, R>, derived_object>);
    R r;
    const slab::allocator<product_or_sum, R> a{&r};
    static_assert(noexcept(a.construct(3u, 5u)) && noexcept(a.construct_with_braces(3u, 5u)));
    product_or_sum* const x = a.construct(3u, 5u);
    product_or_sum* const y = a.construct_with_braces(3u, 5u);
    fm_assert(x->value == 15 && y->value == 8);
    fm_assert(a.num_allocated_buffers() == 2);
    a.destroy(x);
    a.destroy(y);
    a.destroy(nullptr);
    fm_assert(a.num_allocated_buffers() == 0);

    const slab::allocator<throwing_constructor, R> b{&r};
    static_assert(!noexcept(b.construct(1u)) && !noexcept(b.construct_with_braces(1u)));
    void* const first = b.allocate();
    b.deallocate(first);
    u32 thrown = 0;
    try {
        (void)b.construct(13u);
    } catch (u32 value) {
        thrown = value;
    }
    fm_assert(thrown == 13 && b.num_allocated_buffers() == 0);
    thrown = 0;
    try {
        (void)b.construct_with_braces(13u);
    } catch (u32 value) {
        thrown = value;
    }
    fm_assert(thrown == 13 && b.num_allocated_buffers() == 0);
    throwing_constructor* const z = b.construct(7u);
    fm_assert(z->values[3] == 7);
    b.destroy(z);
    fm_assert(b.num_allocated_buffers() == 0);

    const slab::allocator<throwing_destructor, R> c{&r};
    static_assert(!noexcept(c.destroy(nullptr)));
    throwing_destructor* const w = c.construct();
    w->values[0] = 19;
    u64 thrown_by_destructor = 0;
    try {
        c.destroy(w);
    } catch (u64 value) {
        thrown_by_destructor = value;
    }
    fm_assert(thrown_by_destructor == 19 && c.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_allocator_and_resource_share_pools()
{
    using R = slab::memory_resource<void, Tunables>;
    R r;
    const slab::allocator<test_object<64>, R> a{&r};
    void* const p = a.allocate();
    void* const q = r.template allocate<64, 1>();
    void* const x = r.template allocate<64, 16>();
    fm_assert(a.num_allocated_buffers() == 3);
    fm_assert((r.template num_allocated_buffers<64, 16>() == 3));
    a.deallocate(q);
    r.template deallocate<64, 1>(x);
    r.template deallocate<64, 16>(p);
    fm_assert(a.num_allocated_buffers() == 0);

    R r2;
    void* const y = r2.template allocate<64, 16>();
    const slab::allocator<test_object<64>, R> b{&r2};
    void* const z = b.allocate();
    fm_assert(b.num_allocated_buffers() == 2);
    b.deallocate(y);
    r2.template deallocate<64, 16>(z);
    fm_assert(b.num_allocated_buffers() == 0);
}

struct alignas(16) key_value
{
    u64 key, value;
};

struct alignas(64) aligned_element { u64 values[8]; };

template<slab::tunables Tunables>
[[fm_noinline]] void test_std_allocator()
{
    using R = slab::memory_resource<void, Tunables>;
    using A = slab::std_allocator<key_value, R>;
    using B = slab::std_allocator<u32, R>;
    using traits = std::allocator_traits<A>;
    static_assert(std::is_same_v<typename traits::template rebind_alloc<u32>, B>);
    static_assert(!traits::is_always_equal::value && !std::is_default_constructible_v<A>);
    static_assert(std::is_constructible_v<A, R*> && !std::is_convertible_v<R*, A>);
    static_assert(!traits::propagate_on_container_copy_assignment::value);
    static_assert(!traits::propagate_on_container_move_assignment::value);
    static_assert(!traits::propagate_on_container_swap::value);
    R r, other;
    A a{&r};
    const B b{a};
    const A c{&other};
    fm_assert(a == b && b == a && a != c && b.resource() == &r);
    fm_assert(traits::select_on_container_copy_construction(a).resource() == &r);

    const slab::allocator<key_value, R> s{&r};
    const slab::allocator<aligned_element, R> t{&r};
    constexpr bool has_slabs = R::tunables.buffer_source == slab::buffer_source::slabs;
    if constexpr (has_slabs)
        fm_assert(s.num_committed_slabs() == 0 && t.num_committed_slabs() == 0);
    key_value* const p = construct_at(a.allocate(1), key_value{83, 89});
    fm_assert(s.num_allocated_buffers() == 1 && t.num_allocated_buffers() == 0);
    slab::std_allocator<aligned_element, R> e{a};
    aligned_element* const q = e.allocate(1);
    fm_assert(t.num_allocated_buffers() == 1 && (uptr)q % 64 == 0);
    if constexpr (has_slabs)
        fm_assert(s.num_committed_slabs() == 1 && t.num_committed_slabs() == 1);
    e.deallocate(q, 1);

    key_value* const x = a.allocate(5);
    fm_assert((uptr)x % alignof(key_value) == 0 && s.num_allocated_buffers() == 1);
    for (u32 i = 0; i < 5; i++)
        construct_at(x + i, key_value{i * 97, i * 101});
    for (u32 i = 0; i < 5; i++)
        fm_assert(x[i].key == i * 97 && x[i].value == i * 101);
    a.deallocate(x, 5);
    fm_assert(p->key == 83 && p->value == 89);
    a.deallocate(p, 1);
    fm_assert(s.num_allocated_buffers() == 0 && t.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_std_containers()
{
    using R = slab::memory_resource<void, Tunables>;
    using allocator = slab::std_allocator<key_value, R>;
    // The list fills several slabs, which a pool without is_empty_slab_given_back keeps after they empty.
    constexpr u32 n = 3 * Tunables.max_slab_bytes / sizeof(key_value);
    R r;
    {
        std::list<key_value, allocator> list{allocator{&r}};
        for (u32 i = 0; i < n; i++)
            list.push_back({i * 7919, i});
        fm_assert(r.num_allocated_buffers() >= n);
        list.remove_if([](const key_value& x) { return x.value % 3 == 0; });
        u32 num_left = 0;
        u64 previous = 0;
        for (const key_value& x : list)
        {
            fm_assert(x.value % 3 != 0 && x.key == x.value * 7919 && x.value > previous);
            previous = x.value;
            num_left++;
        }
        fm_assert(num_left == n - (n + 2) / 3);
    }
    fm_assert(r.num_allocated_buffers() == 0);
    {
        std::deque<key_value, allocator> deque{allocator{&r}};
        for (u32 i = 0; i < n; i++)
            deque.push_back({i * 7919, i});
        fm_assert(r.num_allocated_buffers() > 0);
        for (u32 i = 0; i < n / 2; i++)
            deque.pop_front();
        for (u32 i = 0; i < n; i++)
            deque.push_front({i * 7907, i});
        fm_assert(deque.size() == n + n / 2);
        for (u32 i = 0; i < n; i++)
            fm_assert(deque[n - 1 - i].key == i * 7907 && deque[n - 1 - i].value == i);
        for (u32 i = n / 2; i < n; i++)
            fm_assert(deque[n / 2 + i].key == i * 7919 && deque[n / 2 + i].value == i);
    }
    fm_assert(r.num_allocated_buffers() == 0);
    {
        const slab::allocator<aligned_element, R> v{&r};
        std::vector<aligned_element, slab::std_allocator<aligned_element, R>> vector{
            slab::std_allocator<aligned_element, R>{&r}};
        vector.reserve(1);
        fm_assert(v.num_allocated_buffers() == 1);
        for (u64 i = 0; i < 100; i++)
            vector.push_back({{i * 31, i * 37}});
        fm_assert((uptr)vector.data() % 64 == 0 && v.num_allocated_buffers() == 0);
        for (usize i = 0; i < 100; i++)
            fm_assert(vector[i].values[0] == i * 31 && vector[i].values[1] == i * 37);
    }
    fm_assert(r.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_array_of_std_allocators()
{
    using R = slab::memory_resource<void, Tunables>;
    using A = slab::std_allocator<key_value, R>;
    using string = std::basic_string<char, std::char_traits<char>, slab::std_allocator<char, R>>;
    constexpr u32 num_resources = 3, num_allocators = 2 * num_resources;
    constexpr usize num_elements_above_largest_slab = Tunables.max_slab_bytes / sizeof(key_value) + 1;
    static_assert(sizeof(A) == sizeof(R*));
    R r[num_resources];
    A a[num_allocators] = {A{&r[0]}, A{&r[1]}, A{&r[2]}, A{&r[0]}, A{&r[1]}, A{&r[2]}};
    for (u32 i = 0; i < num_allocators; i++)
        for (u32 j = 0; j < num_allocators; j++)
            fm_assert((a[i] == a[j]) == (i % num_resources == j % num_resources));

    key_value* p[num_allocators];
    key_value* q[num_allocators];
    for (u32 i = 0; i < num_allocators; i++)
    {
        p[i] = construct_at(a[i].allocate(1), key_value{i, i * 3});
        q[i] = a[i].allocate(7);
    }
    for (R& x : r)
        fm_assert(x.template num_allocated_buffers<sizeof(key_value), alignof(key_value), key_value>() == 2);
    // Each buffer is freed through the other allocator of its resource.
    for (u32 i = 0; i < num_allocators; i++)
    {
        A& b = a[(i + num_resources) % num_allocators];
        fm_assert(p[i]->key == i && p[i]->value == i * 3);
        b.deallocate(p[i], 1);
        b.deallocate(q[i], 7);
    }
    for (R& x : r)
        fm_assert(x.num_allocated_buffers() == 0);

    {
        std::vector<std::list<key_value, A>> lists;
        std::vector<std::vector<key_value, A>> vectors;
        std::vector<string> strings;
        lists.reserve(num_allocators);
        vectors.reserve(num_allocators);
        strings.reserve(num_allocators);
        for (u32 i = 0; i < num_allocators; i++)
        {
            std::list<key_value, A>& list = lists.emplace_back(a[i]);
            for (u32 j = 0; j < 100; j++)
                list.push_back({i, j});
            vectors.emplace_back(num_elements_above_largest_slab, key_value{i, i}, a[i]);
            strings.emplace_back(1000, (char)('a' + i), slab::std_allocator<char, R>{a[i]});
        }
        for (R& x : r)
            fm_assert(x.num_allocated_buffers() > 0);

        const std::list<key_value, A> copy = lists[0];
        fm_assert(copy.get_allocator() == a[0] && copy.size() == 100 && copy.back().value == 99);
        lists[1] = std::move(lists[2]);
        fm_assert(lists[1].get_allocator() == a[1] && lists[1].size() == 100 && lists[1].front().key == 2);
        const key_value* const node = &lists[1].front();
        lists[4] = std::move(lists[1]);
        fm_assert(&lists[4].front() == node && lists[4].size() == 100);
        for (u32 i = 0; i < num_allocators; i++)
        {
            fm_assert(vectors[i].get_allocator() == a[i] && vectors[i].back().key == i);
            fm_assert(strings[i].get_allocator() == a[i] && strings[i][999] == (char)('a' + i));
        }
    }
    for (R& x : r)
        fm_assert(x.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_array_of_global_resource_allocators()
{
    using G = slab::std_allocator<key_value, global_test_resource>;
    using traits = std::allocator_traits<G>;
    constexpr u32 n = 4;
    constexpr usize num_elements_above_largest_slab =
        global_test_resource::tunables.max_slab_bytes / sizeof(key_value) + 1;
    static_assert(std::is_empty_v<G> && traits::is_always_equal::value);
    global_test_resource& r = global_test_memory_resource;
    G g[n];
    key_value* p[n];
    for (u32 i = 0; i < n; i++)
        p[i] = construct_at(g[i].allocate(1), key_value{i, i * 5});
    fm_assert(r.num_allocated_buffers<sizeof(key_value), alignof(key_value), key_value>() == n);
    for (u32 i = 0; i < n; i++)
    {
        fm_assert(p[i]->key == i && p[i]->value == i * 5);
        g[n - 1 - i].deallocate(p[i], 1);
    }
    fm_assert(r.num_allocated_buffers() == 0);

    {
        std::list<key_value, G> lists[n];
        for (u32 i = 0; i < n; i++)
            for (u32 j = 0; j < 100; j++)
                lists[i].push_back({i, j});
        const key_value* const node = &lists[1].front();
        lists[0] = std::move(lists[1]);
        fm_assert(&lists[0].front() == node && lists[0].size() == 100);
        const std::vector<key_value, G> vector(num_elements_above_largest_slab, key_value{7, 11});
        fm_assert(vector.back().key == 7 && r.num_allocated_buffers() > 0);
    }
    fm_assert(r.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_destroying_after_lock_free_deallocation()
{
    using R = slab::memory_resource<void, without_guard_pages(multi_threaded)>;
    R r;
    void* p[3];
    for (u32 i = 0; i < 3; i++)
        p[i] = r.allocate<64, 8>();
    for (u32 i = 0; i < 3; i++)
        r.deallocate<64, 8>(p[i]);
}

[[fm_noinline]] void test_alignment_above_4096()
{
    using R = slab::memory_resource<void, without_guard_pages(single_threaded)>;
    static_assert(has_num_committed_slabs<R, 8192, 8192>);
    static_assert(can_count_committed_slabs<slab::allocator<aligned_8_kib_object, R>>);
    R r;
    const slab::allocator<aligned_8_kib_object, R> a{&r};
    char* p[3];
    for (u32 i = 0; i < 3; i++)
    {
        p[i] = allocate_bytes(a);
        fm_assert((uptr)p[i] % 8192 == 0);
        p[i][8191] = (char)(i + 83);
    }
    for (u32 i = 0; i < 3; i++)
    {
        fm_assert(p[i][8191] == (char)(i + 83));
        a.deallocate(p[i]);
    }
    fm_assert(a.num_allocated_buffers() == 0 && a.num_committed_slabs() == 1);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_64_byte_alignment()
{
    using R = slab::memory_resource<void, Tunables>;
    using A = slab::std_allocator<aligned_element, R>;
    constexpr usize num_elements_above_largest_slab = Tunables.max_slab_bytes / sizeof(aligned_element) + 1;
    R r;
    // Its slab ends 48 bytes past a multiple of 64, so the next extent begins with padding.
    const slab::allocator<test_object<48>, R> b{&r};
    char* const x = allocate_bytes(b);
    const slab::allocator<aligned_element, R> s{&r};
    A a{&r};
    char* const p[] = {
        reinterpret_cast<char*>(a.allocate(100)),
        allocate_bytes(s),
        allocate_bytes(s),
        reinterpret_cast<char*>(a.allocate(1)),
        reinterpret_cast<char*>(a.allocate(8)),
        reinterpret_cast<char*>(a.allocate(num_elements_above_largest_slab)),
        static_cast<char*>(r.template allocate<64, 64>()),
        static_cast<char*>(r.template allocate<200, 64>()),
        static_cast<char*>(r.template allocate<70000, 64>()),
    };
    for (u32 i = 0; i < std::size(p); i++)
    {
        fm_assert((uptr)p[i] % 64 == 0);
        p[i][0] = (char)(i * 7 + 11);
        p[i][63] = (char)(i * 13 + 17);
    }
    for (u32 i = 0; i < std::size(p); i++)
        fm_assert(p[i][0] == (char)(i * 7 + 11) && p[i][63] == (char)(i * 13 + 17));
    fm_assert(s.num_allocated_buffers() == (Tunables.has_pool_per_type ? 3u : 4u));
    a.deallocate(reinterpret_cast<aligned_element*>(p[0]), 100);
    s.deallocate(p[1]);
    s.deallocate(p[2]);
    a.deallocate(reinterpret_cast<aligned_element*>(p[3]), 1);
    a.deallocate(reinterpret_cast<aligned_element*>(p[4]), 8);
    a.deallocate(reinterpret_cast<aligned_element*>(p[5]), num_elements_above_largest_slab);
    r.template deallocate<64, 64>(p[6]);
    r.template deallocate<200, 64>(p[7]);
    r.template deallocate<70000, 64>(p[8]);
    b.deallocate(x);
    fm_assert(s.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0);
}

[[fm_noinline]] void test_operator_new_in_slab_allocator()
{
    constexpr slab::tunables tunables{.buffer_source = slab::buffer_source::operator_new, .has_pool_per_type = false};
    using R = slab::memory_resource<void, tunables>;
    static_assert(!has_num_committed_slabs<R, 48, 16>);
    static_assert(!can_count_committed_slabs<slab::allocator<test_object<40>, R>>);
    R r;
    const slab::allocator<test_object<40>, R> a{&r};
    char* const p = allocate_bytes(a);
    char* const q = allocate_bytes(a);
    char* const s = static_cast<char*>(r.allocate<40, 8>());
    fm_assert((uptr)p % 16 == 0 && (uptr)q % 16 == 0 && (uptr)s % 16 == 0 && a.num_allocated_buffers() == 3);
#if fm_ASAN
    fm_assert(is_owned_by_asan_allocator(p) && is_owned_by_asan_allocator(s));
    fm_assert(!is_poisoned(p + 39) && is_poisoned(p + 40));
#endif
    r.deallocate<40, 8>(s);
    a.deallocate(p);
#if fm_ASAN
    fm_assert(!is_owned_by_asan_allocator(p) && is_poisoned(p));
#endif
    fm_assert(a.num_allocated_buffers() == 1);
    a.deallocate(q);

    char* const x = static_cast<char*>(r.allocate<8192, 8192>());
    char* const y = static_cast<char*>(r.allocate<69632, 4096>());
    char* const w = static_cast<char*>(r.allocate<65537, 1>());
    fm_assert((uptr)x % 8192 == 0 && (uptr)y % 4096 == 0 && (uptr)w % 16 == 0);
    fm_assert(r.num_allocated_buffers<8192, 8192>() == 1);
#if fm_ASAN
    fm_assert(is_owned_by_asan_allocator(x) && is_owned_by_asan_allocator(y) && is_owned_by_asan_allocator(w));
    fm_assert(!is_poisoned(w + 65536) && is_poisoned(w + 65537));
#endif
    r.deallocate<8192, 8192>(x);
    r.deallocate<69632, 4096>(y);
    r.deallocate<65537, 1>(w);

    slab::std_allocator<u64, R> c{&r};
    u64* const v = c.allocate(16);
    fm_assert((r.num_allocated_buffers<128, 16>() == 1));
    c.deallocate(v, 16);
    constexpr usize num_elements[] = {16, 450, 8750};
    for (usize n : num_elements)
    {
        char* const u = reinterpret_cast<char*>(c.allocate(n));
        fm_assert((uptr)u % 16 == 0);
#if fm_ASAN
        fm_assert(is_owned_by_asan_allocator(u));
        fm_assert(!is_poisoned(u + n * sizeof(u64) - 1) && is_poisoned(u + n * sizeof(u64)));
#endif
        c.deallocate(reinterpret_cast<u64*>(u), n);
    }
    fm_assert(a.num_allocated_buffers() == 0 && r.num_allocated_buffers<128, 16>() == 0);
    fm_assert(r.num_allocated_buffers<8192, 8192>() == 0 && !r.arena().base);
}

[[fm_noinline]] void test_align_val_t_for_sizes_not_multiple_of_alignment()
{
    using slab::detail::is_alignment_guaranteed_without_align_val_t;
    constexpr usize default_alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__;
    fm_assert(is_alignment_guaranteed_without_align_val_t(2 * default_alignment, default_alignment));
    fm_assert(!is_alignment_guaranteed_without_align_val_t(default_alignment / 2 * 3, default_alignment));
    fm_assert(!is_alignment_guaranteed_without_align_val_t(default_alignment / 2, default_alignment));
    fm_assert(!is_alignment_guaranteed_without_align_val_t(4 * default_alignment, 2 * default_alignment));
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_vector_growth_keeping_elements()
{
    using R = slab::memory_resource<void, Tunables>;
    using A = slab::std_allocator<u64, R>;
    constexpr u32 n = 40000;
    static_assert(n * sizeof(u64) > Tunables.max_slab_bytes);
    R r;
    {
        std::vector<u64, A> v{A{&r}};
        usize capacity = 0;
        u32 num_reallocations = 0;
        for (u32 i = 0; i < n; i++)
        {
            v.push_back((u64)i * 2654435761);
            if (v.capacity() != capacity)
            {
                capacity = v.capacity();
                num_reallocations++;
                for (u32 j = 0; j <= i; j++)
                    fm_assert(v[j] == (u64)j * 2654435761);
            }
        }
        fm_assert(num_reallocations >= 15);
    }
    fm_assert(r.num_allocated_buffers() == 0);
}

template<slab::tunables Tunables>
[[fm_noinline]] void test_pools_of_types_with_one_rounded_size()
{
    using R = slab::memory_resource<void, Tunables>;
    constexpr bool has_pool_per_type = Tunables.has_pool_per_type;
    R r;
    const slab::allocator<same_size_a, R> a{&r};
    const slab::allocator<same_size_b, R> b{&r};
    const slab::allocator<test_object<96>, R> c{&r};
    slab::std_allocator<same_size_a, R> arrays{&r};
    slab::std_allocator<same_size_b, R> arrays_b{&r};
    same_size_a* const x = a.construct();
    same_size_b* const y = b.construct();
    char* const z = allocate_bytes(c);
    same_size_a* const w = arrays.allocate(2);
    same_size_b* const v = arrays_b.allocate(2);
    if constexpr (has_pool_per_type)
        fm_assert(a.num_allocated_buffers() == 1 && b.num_allocated_buffers() == 1 && c.num_allocated_buffers() == 1);
    else
        fm_assert(a.num_allocated_buffers() == 2 && b.num_allocated_buffers() == 2 && c.num_allocated_buffers() == 3);
    fm_assert(r.template num_allocated_buffers<48, 16>() == (has_pool_per_type ? 0u : 2u));
    fm_assert(r.template num_allocated_buffers<96, 16>() == (has_pool_per_type ? 2u : 3u));
    write_pattern(reinterpret_cast<char*>(w), 96, 7);
    write_pattern(reinterpret_cast<char*>(v), 96, 11);
    fm_assert(has_pattern(reinterpret_cast<const char*>(w), 96, 7));
    arrays_b.deallocate(v, 2);
    fm_assert(has_pattern(reinterpret_cast<const char*>(w), 96, 7));
    arrays.deallocate(w, 2);
    c.deallocate(z);
    b.destroy(y);
    a.destroy(x);
    fm_assert(a.num_allocated_buffers() == 0 && b.num_allocated_buffers() == 0 && c.num_allocated_buffers() == 0);
    fm_assert(r.template num_allocated_buffers<96, 16>() == 0);
}

template<u32... I>
[[fm_noinline]] void test_pool_per_type_index_used_by_second_resource(std::integer_sequence<u32, I...>)
{
    using R = slab::memory_resource<void, with_pool_per_type(single_threaded)>;
    constexpr u32 last = sizeof...(I) - 1;
    using L = distinct_16_byte_object<last>;
    R r1, r2;
    const std::tuple a1{slab::allocator<distinct_16_byte_object<I>, R>{&r1}...};
    const std::tuple a2{slab::allocator<distinct_16_byte_object<I>, R>{&r2}...};
    void* const p[] = {std::get<I>(a1).allocate()...};
    fm_assert(slab::detail::pool_per_type_index<L> != (u32)-1);
    fm_assert(((std::get<I>(a1).num_allocated_buffers() == 1) && ...));
    void* const v = r2.allocate<16, 8>();
    fm_assert(((std::get<I>(a2).num_allocated_buffers() == 0) && ...));
    void* const q = std::get<last>(a2).allocate();
    fm_assert(((std::get<I>(a2).num_allocated_buffers() == (I == last ? 1u : 0u)) && ...));
    fm_assert(r1.num_allocated_buffers<16, 8>() == 0 && r2.num_allocated_buffers<16, 8>() == 1);
    std::get<last>(a2).deallocate(q);
    r2.deallocate<16, 8>(v);
    (std::get<I>(a1).deallocate(p[I]), ...);
    fm_assert(((std::get<I>(a1).num_allocated_buffers() == 0) && ...));
}

template<typename T, typename R>
void check_std_allocator_objects(R& r, u32 serial)
{
    constexpr u32 n = 67;
    slab::std_allocator<T, R> a{&r};
    const slab::allocator<T, R> s{&r};
    T* p[n];
    for (u32 i = 0; i < n; i++)
    {
        p[i] = a.allocate(1);
        write_pattern(reinterpret_cast<char*>(p[i]), sizeof(T), serial * n + i);
    }
    fm_assert(s.num_allocated_buffers() == n);
    for (u32 i = 0; i < n; i += 2)
        a.deallocate(p[i], 1);
    fm_assert(s.num_allocated_buffers() == n / 2);
    for (u32 i = 1; i < n; i += 2)
        fm_assert(has_pattern(reinterpret_cast<const char*>(p[i]), sizeof(T), serial * n + i));
    for (u32 i = 0; i < n; i += 2)
    {
        p[i] = a.allocate(1);
        write_pattern(reinterpret_cast<char*>(p[i]), sizeof(T), serial * n + i);
    }
    for (u32 i = 0; i < n; i++)
        fm_assert(has_pattern(reinterpret_cast<const char*>(p[i]), sizeof(T), serial * n + i));
    for (u32 i = n; i-- > 0; )
        a.deallocate(p[i], 1);
    fm_assert(s.num_allocated_buffers() == 0);
}

template<slab::thread_model Model, usize... I>
[[fm_noinline]] void test_std_allocator_objects_at_each_bitmap_word_count(std::index_sequence<I...>)
{
    using R = slab::memory_resource<void, with_pool_per_type(Model)>;
    // A slab holds at most 4096 buffers.
    constexpr usize smallest_object_bytes = R::tunables.max_slab_bytes / 4096;
    static_assert(((R::template pool_constants<(smallest_object_bytes << I), 1>.num_bitmap_words_per_slab ==
                    64u >> I) && ...));
    R r;
    (check_std_allocator_objects<test_object<(smallest_object_bytes << I)>>(r, (u32)I), ...);
}

} // namespace

void run_slab_allocator_object_tests()
{
    test_construct_and_destroy();
    test_allocator_and_resource_share_pools<slab::tunables{.has_pool_per_type = false}>();
    test_allocator_and_resource_share_pools<without_pool_per_type(single_threaded)>();
    test_std_allocator<slab::tunables{.buffer_source = slab::buffer_source::slabs}>();
    test_std_allocator<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_std_allocator<without_guard_pages(single_threaded)>();
    test_std_containers<slab::tunables{.buffer_source = slab::buffer_source::slabs,
                                       .is_empty_slab_given_back = false}>();
    test_std_containers<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_std_containers<slab::tunables{.has_pool_per_type = false}>();
    test_std_containers<without_guard_pages(single_threaded)>();
    test_std_containers<without_pool_per_type(single_threaded)>();
    test_array_of_std_allocators<slab::tunables{.buffer_source = slab::buffer_source::slabs}>();
    test_array_of_std_allocators<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_array_of_std_allocators<without_guard_pages(single_threaded)>();
    test_array_of_std_allocators<with_arrays_mapped_above_largest_slab>();
    test_array_of_global_resource_allocators();
    test_destroying_after_lock_free_deallocation();
    test_alignment_above_4096();
    test_64_byte_alignment<without_guard_pages(single_threaded)>();
    test_64_byte_alignment<without_pool_per_type(single_threaded)>();
    test_64_byte_alignment<slab::tunables{.buffer_source = slab::buffer_source::guard_pages}>();
    test_64_byte_alignment<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_64_byte_alignment<with_arrays_mapped_above_largest_slab>();
    test_operator_new_in_slab_allocator();
    test_align_val_t_for_sizes_not_multiple_of_alignment();
    test_vector_growth_keeping_elements<slab::tunables{.buffer_source = slab::buffer_source::slabs}>();
    test_vector_growth_keeping_elements<slab::tunables{.buffer_source = slab::buffer_source::operator_new}>();
    test_vector_growth_keeping_elements<without_guard_pages(single_threaded)>();
    test_vector_growth_keeping_elements<with_arrays_mapped_above_largest_slab>();
    test_pools_of_types_with_one_rounded_size<without_pool_per_type(single_threaded)>();
    test_pools_of_types_with_one_rounded_size<with_pool_per_type(single_threaded)>();
    test_pools_of_types_with_one_rounded_size<with_pool_per_type(multi_threaded)>();
    test_pools_of_types_with_one_rounded_size<with_pool_per_type(single_threaded, slab::buffer_source::guard_pages)>();
    test_pool_per_type_index_used_by_second_resource(std::make_integer_sequence<u32, 16>{});
    test_std_allocator_objects_at_each_bitmap_word_count<single_threaded>(std::make_index_sequence<7>{});
    test_std_allocator_objects_at_each_bitmap_word_count<multi_threaded>(std::make_index_sequence<7>{});
}

} // namespace floormat
