#include <cstdint>
#include <cstdio>

template<typename T>
__attribute__((noipa)) bool has_only_positive(const T* a, int n)
{
    bool all = true;
    for (int i = 0; i < n; i++)
        all &= a[i] > 0;
    return all;
}

template<typename T>
__attribute__((noipa)) bool has_positive(const T* a, int n)
{
    bool any = false;
    for (int i = 0; i < n; i++)
        any |= a[i] > 0;
    return any;
}

template<typename T>
__attribute__((noipa)) bool has_odd_positive_count(const T* a, int n)
{
    bool odd = false;
    for (int i = 0; i < n; i++)
        odd ^= a[i] > 0;
    return odd;
}

template<typename T>
__attribute__((noipa)) int count_positive(const T* a, int n)
{
    int num_positive = 0;
#pragma GCC novector
    for (int i = 0; i < n; i++)
        num_positive += a[i] > 0;
    return num_positive;
}

template<typename T>
int count_wrong_results(const char* type_name)
{
    constexpr int max_n = 100;
    T a[max_n];
    int num_wrong_and = 0, num_wrong_or = 0, num_wrong_xor = 0;
    for (int n = 0; n <= max_n; n++)
        for (int k = -1; k < n; k++)
            for (int other = 0; other <= 1; other++)
            {
                for (int i = 0; i < n; i++)
                    a[i] = T(i == k ? !other : other);
                const int num_positive = count_positive(a, n);
                num_wrong_and += has_only_positive(a, n) != (num_positive == n);
                num_wrong_or += has_positive(a, n) != (num_positive != 0);
                num_wrong_xor += has_odd_positive_count(a, n) != (num_positive % 2 != 0);
            }
    std::printf("%s: &= %d, |= %d, ^= %d wrong\n", type_name, num_wrong_and, num_wrong_or, num_wrong_xor);
    return num_wrong_and + num_wrong_or + num_wrong_xor;
}

int main()
{
    const int num_wrong = count_wrong_results<int8_t>("int8_t") + count_wrong_results<int16_t>("int16_t") +
                          count_wrong_results<int32_t>("int32_t") + count_wrong_results<int64_t>("int64_t");
    return num_wrong != 0;
}
