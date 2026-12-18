#include <cstdint>
#include <cstdio>
#include <new>

struct alignas(16) key_value { uint64_t key, value; };

alignas(64) static unsigned char buf[256];
__attribute__((noinline)) void* get(unsigned long) { return buf; }

int main()
{
    auto* const x = static_cast<key_value*>(get(80));
    for (uint32_t i = 0; i < 5; i++)
        ::new (static_cast<void*>(x + i)) key_value{i * 97, i * 101};
    for (uint32_t i = 0; i < 5; i++)
        if (!(x[i].key == i * 97 && x[i].value == i * 101))
        {
            std::printf("bad at %u: %llu %llu\n", i, (unsigned long long)x[i].key, (unsigned long long)x[i].value);
            return 1;
        }
    std::puts("ok");
    return 0;
}
