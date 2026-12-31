#include "app.hpp"
#include "compat/heap-array.inl"
#include <cr/ArrayView.h>

namespace floormat::Test {

namespace {

struct counted_element
{
    static inline u32 num_constructed = 0, num_destroyed = 0;
    u32 value = 7;

    counted_element() noexcept { num_constructed++; }
    ~counted_element() noexcept { num_destroyed++; }
    counted_element(const counted_element&) = delete;
    counted_element& operator=(const counted_element&) = delete;
};

struct plain_element { u32 a, b; };

static_assert(sizeof(HeapArray<u32[]>) == 2*sizeof(u32*) && sizeof(HeapArray<u32[4]>) == sizeof(u32*));
static_assert(!std::is_copy_constructible_v<HeapArray<u32[]>> && !std::is_copy_assignable_v<HeapArray<u32[]>>);
static_assert(std::is_nothrow_move_constructible_v<HeapArray<u32[4]>>);
static_assert(std::is_nothrow_move_assignable_v<HeapArray<u32[4]>>);
static_assert(std::is_same_v<decltype(std::declval<const HeapArray<u32[]>&>()[0]), const u32&>);
static_assert(std::is_same_v<decltype(std::declval<const HeapArray<u32[4]>&>().get()), const u32*>);
static_assert(std::is_same_v<HeapArray<u16[3][5]>::element_type, u16[5]>);
static_assert(std::is_convertible_v<HeapArray<u32[]>&, ArrayView<const u32>>);
static_assert(!std::is_convertible_v<const HeapArray<u32[]>&, ArrayView<u32>>);
static_assert(std::is_convertible_v<const HeapArray<u32[4]>&, ArrayView<const void>>);
static_assert(!std::is_convertible_v<HeapArray<u32[]>&, ArrayView<void>>);
static_assert(std::is_same_v<decltype(std::declval<const HeapArray<u32[]>&>().begin()), const u32*>);
static_assert(std::is_same_v<decltype(std::declval<const HeapArray<u32[4]>&>().end()), const u32*>);

static_assert([] {
    HeapArray<u32[3]> a{ValueInit};
    a[1] = 11;
    HeapArray<u32[3]> b{move(a)};
    HeapArray<u32[]> c{ValueInit, 2};
    c[1] = 13;
    const ArrayView<const u32> view = c;
    return !a && b.size() == 3 && b[0] == 0 && b[1] == 11 && b[2] == 0 &&
           c.size() == 2 && view.size() == 2 && view[1] == 13 && view.data() == c.get();
}());

void test_unsized()
{
    HeapArray<plain_element[]> a{ValueInit, 5};
    fm_assert(a && a != nullptr && a.size() == 5);
    for (u32 i = 0; i < 5; i++)
        fm_assert(a[i].a == 0 && a[i].b == 0);
    a[4] = {17, 19};
    fm_assert(a.get()[4].a == 17 && a.get()[4].b == 19);

    HeapArray<plain_element[]> b{};
    fm_assert(!b && b == nullptr && !b.get() && b.size() == 0);
}

void test_sized()
{
    HeapArray<u32[4]> a{ValueInit};
    for (u32 i = 0; i < 4; i++)
        fm_assert(a[i] == 0);
    a[0] = 23;
    a[3] = 29;
    fm_assert(a[0] == 23 && a[3] == 29);

    HeapArray<u16[3][5]> b{ValueInit};
    b[2][4] = 31;
    fm_assert(b[0][0] == 0 && b[2][4] == 31);
}

void test_array_view()
{
    HeapArray<u32[]> a{ValueInit, 3};
    const ArrayView<u32> view = a;
    view[2] = 37;
    fm_assert(view.data() == a.get() && view.size() == 3 && a[2] == 37);
    const auto& const_a = a;
    const ArrayView<const u32> const_view = const_a;
    fm_assert(const_view.data() == a.get() && const_view.size() == 3);

    HeapArray<u32[4]> b{ValueInit};
    const ArrayView<u32> sized_view = b;
    fm_assert(sized_view.data() == b.get() && sized_view.size() == 4);

    const ArrayView<const u32> empty_view = HeapArray<u32[]>{};
    fm_assert(!empty_view.data() && empty_view.isEmpty());

    const ArrayView<const void> void_view = a, const_void_view{const_a}, sized_void_view = b;
    fm_assert(void_view.data() == a.get() && void_view.size() == 3 * sizeof(u32));
    fm_assert(const_void_view.data() == a.get() && const_void_view.size() == 3 * sizeof(u32));
    fm_assert(sized_void_view.data() == b.get() && sized_void_view.size() == 4 * sizeof(u32));
}

void test_begin_end()
{
    HeapArray<u32[]> a{ValueInit, 3};
    u32 next_value = 41;
    for (u32& x : a)
        x = next_value++;
    fm_assert(next_value == 44 && a[0] == 41 && a[1] == 42 && a[2] == 43);

    HeapArray<u32[4]> b{ValueInit};
    b[0] = 47;
    b[3] = 53;
    u32 sum = 0, count = 0;
    for (const auto& const_b = b; const u32& x : const_b)
    {
        sum += x;
        count++;
    }
    fm_assert(sum == 100 && count == 4);

    const HeapArray<u32[]> empty;
    fm_assert(!empty.begin() && empty.begin() == empty.end());
}

void test_construction()
{
    counted_element::num_constructed = counted_element::num_destroyed = 0;
    {
        HeapArray<counted_element[]> a{DefaultInit, 3};
        fm_assert(counted_element::num_constructed == 3 && a[2].value == 7);
        HeapArray<counted_element[5]> b{ValueInit};
        fm_assert(counted_element::num_constructed == 8 && counted_element::num_destroyed == 0);
    }
    fm_assert(counted_element::num_destroyed == 8);
}

void test_move()
{
    counted_element::num_constructed = counted_element::num_destroyed = 0;
    HeapArray<counted_element[2]> a{DefaultInit};
    counted_element* const p = a.get();

    HeapArray<counted_element[2]> b{move(a)};
    fm_assert(!a && b.get() == p);

    HeapArray<counted_element[2]> c{DefaultInit};
    c = move(b);
    fm_assert(!b && c.get() == p && counted_element::num_destroyed == 2);

    auto& same = c;
    c = move(same);
    fm_assert(c.get() == p && counted_element::num_destroyed == 2);

    c = {};
    fm_assert(!c && counted_element::num_destroyed == 4);
}

void test_release_reset()
{
    counted_element::num_constructed = counted_element::num_destroyed = 0;
    HeapArray<counted_element[]> a{ValueInit, 3};
    counted_element* const p = a.release();
    fm_assert(p && !a && a.size() == 0 && counted_element::num_destroyed == 0);

    a.reset(p, 3);
    fm_assert(a.get() == p && a.size() == 3 && counted_element::num_destroyed == 0);
    a.reset(new counted_element[2], 2);
    fm_assert(a.size() == 2 && counted_element::num_destroyed == 3 && counted_element::num_constructed == 5);
    a = {};
    fm_assert(!a && a.size() == 0 && counted_element::num_destroyed == 5);

    HeapArray<counted_element[]> b{new counted_element[4], 4};
    fm_assert(b && b.size() == 4 && counted_element::num_constructed == 9);

    HeapArray<counted_element[2]> c{new counted_element[2]};
    c.reset(new counted_element[2]);
    fm_assert(c && counted_element::num_constructed == 13 && counted_element::num_destroyed == 7);
}

} // namespace

void test_heap_array()
{
    test_unsized();
    test_sized();
    test_array_view();
    test_begin_end();
    test_construction();
    test_move();
    test_release_reset();
}

} // namespace floormat::Test
