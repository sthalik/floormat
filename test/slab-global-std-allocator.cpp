#include "slab-allocator-common.hpp"
#include "compat/slab-allocator.inl"
#include "compat/slab-allocator-std.hpp"
#include "compat/never-destroyed.hpp"
#include "compat/construct-at.hpp"
#include "compat/assert.hpp"
#include <iterator>
#include <list>
#include <memory>
#include <string>
#include <vector>

namespace floormat::slab_test {

namespace {

using enum slab::thread_model;

constexpr slab::tunables tunables = without_guard_pages(single_threaded);

constinit never_destroyed<slab::memory_resource<void, tunables>> container_resource;
template<typename U> constinit never_destroyed<slab::memory_resource<void, tunables>> resource_of_type;

struct resource_per_type
{
    template<typename U> static constexpr auto* resource = &resource_of_type<U>.value;
};

template<typename T> using container_allocator = slab::global_std_allocator<T, &container_resource.value>;
template<typename T> using per_type_allocator = slab::global_std_allocator<T, resource_per_type{}>;

struct destructor_counter
{
    u32* count;

    explicit constexpr destructor_counter(u32* count) noexcept: count{count} {}
    constexpr ~destructor_counter() noexcept { ++*count; }
};

template<typename R>
bool is_in_arena(const R& r, const void* p)
{
    const slab::detail::arena& arena = r.arena();
    return arena.base && (uptr)p - (uptr)arena.base < (usize)arena.bump_offset * 16;
}

template<typename R>
void destroy_and_recreate(never_destroyed<R>& r)
{
    destroy_at(&r.value);
    construct_at(&r.value);
}

template<typename T, typename R>
u32 num_allocated_objects(R& r)
{
    return r.template num_allocated_buffers<sizeof(T), alignof(T), T>();
}

void test_never_destroyed()
{
    u32 count = 0;
    {
        never_destroyed<destructor_counter> x{&count};
        fm_assert(x.value.count == &count);
    }
    fm_assert(count == 0);
}

void test_default_constructed_containers()
{
    using u64_allocator = container_allocator<u64>;
    static_assert(std::is_same_v<std::allocator_traits<u64_allocator>::rebind_alloc<u32>, container_allocator<u32>>);
    static_assert(std::allocator_traits<u64_allocator>::is_always_equal::value);
    static_assert(std::is_nothrow_default_constructible_v<u64_allocator>);
    static_assert(sizeof(std::vector<u64, u64_allocator>) == sizeof(std::vector<u64>));

    const auto& r = container_resource.value;
    {
        std::vector<u64, u64_allocator> v;
        for (u64 i = 0; i < 1000; i++)
            v.push_back(i * 7);
        std::list<std::pair<const u32, u64>, container_allocator<std::pair<const u32, u64>>> pairs;
        for (u32 i = 0; i < 300; i++)
            pairs.emplace_back(i, u64{i} * 3);
        std::basic_string<char, std::char_traits<char>, container_allocator<char>> s(1000, 'x');
        s += "tail";
        fm_assert(is_in_arena(r, v.data()) && is_in_arena(r, &*pairs.begin()) && is_in_arena(r, s.data()));
        for (usize i = 0; i < 1000; i++)
            fm_assert(v[i] == i * 7);
        u32 i = 0;
        for (const auto& [k, x] : pairs)
        {
            fm_assert(k == i && x == u64{i} * 3);
            i++;
        }
        fm_assert(i == 300);
        fm_assert(s.size() == 1004 && s[999] == 'x' && s.ends_with("tail"));
    }
    destroy_and_recreate(container_resource);
}

void test_rebound_types_sharing_resource()
{
    auto& r = container_resource.value;
    container_allocator<test_object<48>> a;
    std::allocator_traits<container_allocator<test_object<48>>>::rebind_alloc<u64> b{a};
    fm_assert(a == b);
    test_object<48>* const p = a.allocate(1);
    u64* const q = b.allocate(1);
    fm_assert(num_allocated_objects<test_object<48>>(r) == 1 && num_allocated_objects<u64>(r) == 1);
    a.deallocate(p, 1);
    b.deallocate(q, 1);
    destroy_and_recreate(container_resource);
}

void test_resource_per_type_through_rebind()
{
    using u64_allocator = per_type_allocator<u64>;
    using u32_allocator = std::allocator_traits<u64_allocator>::rebind_alloc<u32>;
    static_assert(std::is_same_v<u32_allocator, per_type_allocator<u32>>);
    const auto& r64 = resource_of_type<u64>.value;
    const auto& r32 = resource_of_type<u32>.value;
    u64_allocator a;
    u32_allocator b{a};
    u64* const p = a.allocate(1);
    u32* const q = b.allocate(1);
    fm_assert(is_in_arena(r64, p) && !is_in_arena(r64, q) && is_in_arena(r32, q));
    b.deallocate(q, 1);
    a.deallocate(p, 1);
    {
        std::list<std::pair<const int, int>, per_type_allocator<std::pair<const int, int>>> pairs;
        for (int i = 0; i < 307; i++)
            pairs.emplace_back(i, i * 7);
        fm_assert(pairs.size() == 307 && std::next(pairs.begin(), 293)->second == 2051);
        fm_assert(!resource_of_type<std::pair<const int, int>>.value.arena().base);
    }
    destroy_and_recreate(resource_of_type<u64>);
    destroy_and_recreate(resource_of_type<u32>);
}

} // namespace

void test_slab_global_std_allocator()
{
    test_never_destroyed();
    test_default_constructed_containers();
    test_rebound_types_sharing_resource();
    test_resource_per_type_through_rebind();
}

} // namespace floormat::slab_test
