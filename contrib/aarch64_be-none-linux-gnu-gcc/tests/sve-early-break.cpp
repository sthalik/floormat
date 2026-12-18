#include <cstdio>

__attribute__((noipa)) const int* find_first_1_mod_4(const int* begin)
{
    const int* const end = begin + 5;
    for (const int* p = begin; p != end; ++p)
        if (*p % 4 == 1)
            return p;
    return end;
}

alignas(64) static int buf[32];

int main()
{
    int num_wrong = 0;
    for (int offset = 0; offset < 16; offset++)
        for (int pos = 0; pos <= 5; pos++)
        {
            for (int i = 0; i < 32; i++)
                buf[i] = 4 * i + 3;
            int* const begin = buf + offset;
            if (pos < 5)
                begin[pos] = 4 * pos + 1;
            const int* const found = find_first_1_mod_4(begin);
            if (found != begin + pos)
            {
                std::printf("offset %d pos %d: got %td\n", offset, pos, found - begin);
                num_wrong++;
            }
        }
    std::printf("%d wrong\n", num_wrong);
    return num_wrong != 0;
}
