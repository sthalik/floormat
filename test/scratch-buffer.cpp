#include "app.hpp"
#include "compat/scratch-buffer.inl"
#include "compat/stl/thread.hpp"
#include <array>
#include <latch>
#include <cr/String.h>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif

namespace floormat {

namespace {

struct counted_element
{
    static inline u32 num_constructed = 0, num_destroyed = 0;
    u32 value = 7;

    counted_element() noexcept { num_constructed++; }
    explicit counted_element(u32 value) noexcept : value{value} { num_constructed++; }
    counted_element(counted_element&& other) noexcept : value{other.value} { num_constructed++; other.value = 0; }
    counted_element& operator=(counted_element&&) = delete;
    ~counted_element() noexcept { num_destroyed++; }

    static u32 num_alive() { return num_constructed - num_destroyed; }
};

struct alignas(64) aligned_element { u32 value; };
struct large_element { u32 values[1301]; };

static_assert(sizeof(ScratchBuffer<u32>) == 2*sizeof(void*) + 2*sizeof(u32));
static_assert(!std::is_copy_constructible_v<ScratchBuffer<u32>> && !std::is_copy_assignable_v<ScratchBuffer<u32>>);
static_assert(std::is_nothrow_move_constructible_v<ScratchBuffer<String>>);
static_assert(std::is_nothrow_move_assignable_v<ScratchBuffer<String>>);

static_assert(std::is_convertible_v<ScratchBuffer<u32>&, ArrayView<u32>>);
static_assert(std::is_convertible_v<const ScratchBuffer<u32>&, ArrayView<const u32>>);
static_assert(!std::is_convertible_v<const ScratchBuffer<u32>&, ArrayView<u32>>);
static_assert(std::is_convertible_v<ScratchBuffer<wchar_t>&, ArrayView<wchar_t>>);
static_assert(std::is_convertible_v<ScratchBuffer<char>&, StringView>);
static_assert(std::is_convertible_v<const ScratchBuffer<char>&, StringView>);
static_assert(!std::is_convertible_v<ScratchBuffer<char>&, ArrayView<char>>);
static_assert(!std::is_convertible_v<ScratchBuffer<u8>&, StringView>);

template<typename T>
void check_asan_annotations([[maybe_unused]] const ScratchBuffer<T>& buf)
{
#if fm_ASAN
    const bool has_null = detail::ScratchBuffer::CharacterType<T>;
    const T* const first = buf.data();
    fm_assert(__sanitizer_verify_contiguous_container(first, first + buf.size() + has_null,
                                                      first + buf.capacity() + has_null));
    for (u32 i = buf.size() + has_null; i < buf.capacity() + has_null; i++)
    {
        const char* const element = reinterpret_cast<const char*>(first + i);
        fm_assert(__asan_address_is_poisoned(element) && __asan_address_is_poisoned(element + sizeof(T) - 1));
    }
#endif
}

void test_growth()
{
    constexpr u32 count = 5003;
    ScratchBuffer<u32> buf;
    fm_assert(buf.empty() && buf.size() == 0 && buf.capacity() == 0 && buf.data() == nullptr);
    fm_assert(buf.begin() == buf.end());

    for (u32 i = 0; i < count; i++)
    {
        fm_assert_equal(i*11 + 3, buf.push_back(i*11 + 3));
        fm_assert_equal(i + 1, buf.size());
        fm_assert(buf.capacity() >= buf.size());
        fm_assert_equal(i*11 + 3, buf.back());
    }
    check_asan_annotations(buf);

    u32 i = 0;
    for (u32 x : buf)
        fm_assert_equal(i++*11 + 3, x);
    fm_assert_equal(count, i);

    const u32* const data = buf.data();
    const u32 capacity = buf.capacity();
    buf.pop_back();
    fm_assert_equal((count - 2)*11 + 3, buf.back());
    buf.clear();
    fm_assert(buf.empty());
    check_asan_annotations(buf);
    buf.reserve(capacity);
    fm_assert(buf.data() == data && buf.capacity() == capacity);
    buf.reserve(capacity + 1);
    fm_assert(buf.capacity() > capacity);
    check_asan_annotations(buf);
}

void test_resize()
{
    ScratchBuffer<u32> buf;
    buf.resize(0);
    fm_assert(buf.capacity() == 0);
    buf.resize(3);
    fm_assert(buf[0] == 0 && buf[1] == 0 && buf[2] == 0);
    buf[0] = 13; buf[1] = 17; buf[2] = 19;
    buf.resize(2);
    buf.resize(4);
    fm_assert(buf[0] == 13 && buf[1] == 17 && buf[2] == 0 && buf[3] == 0);
    buf.resize(NoInit, 7001);
    fm_assert(buf.size() == 7001 && buf[0] == 13 && buf[1] == 17 && buf[2] == 0 && buf[3] == 0);
    check_asan_annotations(buf);
    buf.resize(NoInit, 1);
    fm_assert(buf.size() == 1 && buf[0] == 13);
    check_asan_annotations(buf);

    const ArrayView<const u32> view = buf;
    fm_assert(view.data() == buf.data() && view.size() == 1);
}

void test_alignment()
{
    ScratchBuffer<u8> bytes;
    ScratchBuffer<aligned_element> aligned;
    ScratchBuffer<large_element> large;
    for (u32 i = 0; i < 131; i++)
    {
        bytes.push_back((u8)i);
        aligned.push_back({i*5});
        large.push_back({{i*7}});
        fm_assert((uptr)bytes.data() % 64 == 0);
        fm_assert((uptr)aligned.data() % 64 == 0);
        fm_assert((uptr)large.data() % 64 == 0);
    }
    for (u32 i = 0; i < 131; i++)
    {
        fm_assert_equal(i, (u32)bytes[i]);
        fm_assert_equal(i*5, aligned[i].value);
        fm_assert_equal(i*7, large[i].values[0]);
        fm_assert_equal(0u, large[i].values[1300]);
    }
    check_asan_annotations(bytes);
    check_asan_annotations(aligned);
    check_asan_annotations(large);
}

void test_nontrivial_elements()
{
    counted_element::num_constructed = counted_element::num_destroyed = 0;
    {
        ScratchBuffer<counted_element> buf;
        for (u32 i = 0; i < 2003; i++)
        {
            buf.push_back(counted_element{i + 1});
            fm_assert_equal(i + 1, counted_element::num_alive());
        }
        for (u32 i = 0; i < 2003; i++)
            fm_assert_equal(i + 1, buf[i].value);
        buf.pop_back();
        fm_assert_equal(2002u, counted_element::num_alive());
        buf.resize(5);
        fm_assert_equal(5u, counted_element::num_alive());
        buf.resize(9);
        fm_assert_equal(9u, counted_element::num_alive());
        fm_assert(buf[4].value == 5 && buf[5].value == 7 && buf[8].value == 7);
        buf.clear();
        fm_assert_equal(0u, counted_element::num_alive());
        buf.resize(3);
    }
    fm_assert_equal(0u, counted_element::num_alive());
    {
        ScratchBuffer<counted_element> buf;
        buf.push_back(counted_element{11});
        buf.push_back(counted_element{13});
        const counted_element* const old_data = buf.data();
        const u32 n = buf.capacity() + 3;

        buf.resize(NoInit, n);
        fm_assert(buf.data() != old_data && buf.size() == n);
        fm_assert_equal(2u, counted_element::num_alive());
        fm_assert(buf[0].value == 11 && buf[1].value == 13);
        check_asan_annotations(buf);
        for (u32 i = 2; i < n; i++)
            construct_at(buf.data() + i, i*17);
        fm_assert_equal(n, counted_element::num_alive());

        buf.resize(NoInit, 3);
        fm_assert_equal(3u, counted_element::num_alive());
        fm_assert_equal(34u, buf[2].value);
        buf.resize(NoInit, 4);
        fm_assert_equal(3u, counted_element::num_alive());
        fm_assert_equal(19u, construct_at(buf.data() + 3, 19u)->value);
        check_asan_annotations(buf);
    }
    fm_assert_equal(0u, counted_element::num_alive());
}

void test_push_back_own_element()
{
    {
        ScratchBuffer<u32> buf;
        buf.push_back(23);
        buf.resize(buf.capacity());
        const u32 capacity = buf.capacity();
        fm_assert_equal(23u, buf.push_back(buf[0]));
        fm_assert(buf.capacity() > capacity && buf[0] == 23);
    }
    {
        const auto str = "longer than what String stores without an allocation"_s;
        ScratchBuffer<String> buf;
        buf.push_back(str);
        buf.resize(buf.capacity());
        const u32 capacity = buf.capacity();
        fm_assert(buf.push_back(buf[0]) == str);
        fm_assert(buf.capacity() > capacity && buf[0] == str);
        buf.resize(buf.capacity());
        fm_assert(buf.push_back(move(buf[0])) == str);
    }
}

void test_append_range()
{
    {
        ScratchBuffer<u32> buf;
        buf.append_range(ArrayView<const u32>{});
        fm_assert(buf.empty() && buf.capacity() == 0);

        const u32 values[] = { 59, 61, 67 };
        buf.append_range(values);
        buf.append_range(ArrayView<const u32>{});
        buf.append_range(std::array<u32, 2>{71, 73});
        fm_assert(buf.size() == 5);
        fm_assert(buf[0] == 59 && buf[2] == 67 && buf[3] == 71 && buf[4] == 73);
        check_asan_annotations(buf);

        const u32 capacity = buf.capacity();
        ScratchBuffer<u32> more;
        for (u32 i = 0; i < capacity; i++)
            more.push_back(i*13 + 5);
        buf.append_range(more);
        fm_assert(buf.capacity() > capacity && buf.size() == capacity + 5);
        fm_assert(buf[0] == 59 && buf[4] == 73);
        for (u32 i = 0; i < capacity; i++)
            fm_assert_equal(i*13 + 5, buf[i + 5]);
        check_asan_annotations(buf);
    }
    {
        // The elements are converted.
        const u8 bytes[] = { 79, 83 };
        ScratchBuffer<u32> buf;
        buf.append_range(bytes);
        fm_assert(buf.size() == 2 && buf[0] == 79 && buf[1] == 83);
    }
    {
        const auto str = "longer than what String stores without an allocation"_s;
        const String strings[] = { str, "short"_s };
        ScratchBuffer<String> buf;
        for (u32 i = 0; i < 101; i++)
            buf.append_range(strings);
        fm_assert_equal(202u, buf.size());
        fm_assert(buf[0] == str && buf[200] == str && buf[201] == "short"_s && strings[0] == str);
        check_asan_annotations(buf);
    }
}

template<usize Size>
void test_element_size()
{
    struct element { char bytes[Size]; };
    ScratchBuffer<element> buf;
    buf.reserve(1);
    const u32 capacity = buf.capacity();
    for (u32 n : { 1u, 0u, capacity - 1, capacity, capacity - 2, 3u })
    {
        buf.resize(NoInit, n);
        check_asan_annotations(buf);
    }
}

// The buffer's size isn't a multiple of ASan's 8-byte granule.
void test_odd_size()
{
    {
        ScratchBuffer<char> buf;
        buf.reserve(1);
        buf.reserve(buf.capacity() * 2 + 2);
        fm_assert(buf.capacity() % 2 == 0);
    }
    test_element_size<1>();
    test_element_size<3>();
    test_element_size<5>();
    test_element_size<7>();
    test_element_size<12>();
}

void test_move_and_swap()
{
    ScratchBuffer<u32> a;
    a.push_back(29);
    a.push_back(31);
    const u32* const data = a.data();

    ScratchBuffer<u32> b{move(a)};
    fm_assert(a.empty() && a.capacity() == 0 && a.data() == nullptr); // NOLINT(bugprone-use-after-move)
    fm_assert(b.data() == data && b.size() == 2 && b[1] == 31);

    a.push_back(37);
    a.swap(b);
    fm_assert(a.data() == data && a.size() == 2 && a[0] == 29);
    fm_assert(b.size() == 1 && b[0] == 37);

    const u32* const data2 = b.data();
    b = move(a);
    fm_assert(b.data() == data && b.size() == 2 && b[0] == 29);
    fm_assert(a.empty() && a.data() == data2); // NOLINT(bugprone-use-after-move)

    ScratchBuffer<char> c, d;
    c.push_back('x');
    d = move(c);
    fm_assert(StringView{d} == "x"_s);
    fm_assert(c.data()[0] == '\0' && StringView{c} == ""_s); // NOLINT(bugprone-use-after-move)
}

void test_reuse()
{
    const void *data1, *data2;
    {
        ScratchBuffer<u32> a, b;
        a.resize(NoInit, 41);
        b.resize(NoInit, 43);
        data1 = a.data();
        data2 = b.data();
        fm_assert(data1 != data2);
    }
#if fm_ASAN
    fm_assert(__asan_address_is_poisoned(data1) && __asan_address_is_poisoned(data2));
#endif
    for (u32 i = 0; i < 3; i++)
    {
        ScratchBuffer<u64> a;
        ScratchBuffer<char> b;
        a.push_back(47);
        b.push_back('y');
        fm_assert(a.data() == data1 && (const void*)b.data() == data2);
        fm_assert(a.size() == 1 && b.size() == 1);
        check_asan_annotations(a);
        check_asan_annotations(b);
    }

    u32 capacity;
    {
        ScratchBuffer<u32> a;
        a.reserve(100'003);
        capacity = a.capacity();
        fm_assert(capacity >= 100'003);
    }
    {
        ScratchBuffer<u32> a;
        a.push_back(53);
        fm_assert_equal(capacity, a.capacity());
    }
}

template<typename T>
void test_null_character()
{
    ScratchBuffer<T> buf;
    const auto is_null_terminated = [&] { return buf.data()[buf.size()] == T{}; };

    fm_assert(buf.data() != nullptr && is_null_terminated());
    buf.clear();
    buf.resize(0);
    fm_assert(buf.capacity() == 0 && is_null_terminated());
    buf.reserve(1);
    fm_assert(buf.empty() && is_null_terminated());

    for (u32 i = 0; i < 9001; i++)
    {
        buf.push_back((T)('a' + i % 23));
        fm_assert(is_null_terminated());
    }
    for (u32 i = 0; i < 9001; i++)
        fm_assert(buf[i] == (T)('a' + i % 23));
    check_asan_annotations(buf);

    buf.resize(NoInit, buf.capacity());
    fm_assert(is_null_terminated());
    buf.resize(NoInit, 59);
    fm_assert(is_null_terminated());
    buf.pop_back();
    fm_assert(buf.size() == 58 && is_null_terminated());
    buf.resize(61);
    fm_assert(buf[57] != T{} && buf[58] == T{} && is_null_terminated());
    buf.clear();
    fm_assert(is_null_terminated());
    check_asan_annotations(buf);
}

ScratchBuffer<char> make_text(StringView str)
{
    ScratchBuffer<char> buf;
    buf.append_range(str);
    return buf;
}

void test_string_view()
{
    const auto check = [](StringView actual, StringView expected) {
        fm_assert_equal(expected, actual);
        fm_assert(actual.flags() & StringViewFlag::NullTerminated);
        fm_assert(!(actual.flags() & StringViewFlag::Global));
    };

    auto buf = make_text("foo"_s);
    const auto& const_buf = buf;
    check(buf, "foo"_s);
    check(const_buf, "foo"_s);
    check(make_text("bar"_s), "bar"_s);
    check(StringView{buf}, "foo"_s);
    check(StringView{const_buf}, "foo"_s);
    check(StringView{make_text("bar"_s)}, "bar"_s);
    check(ScratchBuffer<char>{}, ""_s);
}

void test_threads()
{
    constexpr u32 num_threads = 8, num_iterations = 5'000;
    std::latch start(num_threads);
    std::array<std::thread, num_threads> threads;

    for (u32 k = 0; k < num_threads; k++)
        threads[k] = std::thread([&start, k] {
            start.arrive_and_wait();
            for (u32 i = 0; i < num_iterations; i++)
            {
                ScratchBuffer<u32> a;
                ScratchBuffer<u64> b;
                const u32 count = i % 67 + 1;
                for (u32 j = 0; j < count; j++)
                {
                    a.push_back(k*1009 + j);
                    b.push_back(k*2003 + j);
                }
                for (u32 j = 0; j < count; j++)
                    fm_assert(a[j] == k*1009 + j && b[j] == k*2003 + j);
            }
        });

    for (auto& t : threads)
        t.join();
}

} // namespace

void Test::test_scratch_buffer()
{
    test_growth();
    test_resize();
    test_alignment();
    test_nontrivial_elements();
    test_push_back_own_element();
    test_append_range();
    test_odd_size();
    test_move_and_swap();
    test_reuse();
    test_null_character<char>();
    test_null_character<wchar_t>();
    test_null_character<char8_t>();
    test_null_character<char16_t>();
    test_null_character<char32_t>();
    test_string_view();
    test_threads();
}

} // namespace floormat
