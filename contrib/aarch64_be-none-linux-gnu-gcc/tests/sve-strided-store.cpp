#include <cstddef>
#include <cstdio>
#include <cstring>

__attribute__((noipa)) void store4(int* __restrict rp, const int* __restrict rpp, size_t w, ptrdiff_t stride)
{
    for (size_t x = 0; x < w; x++, rp += stride)
    {
        int v = rpp[x];
        rp[0] = v;
        rp[1] = v + 1;
        rp[2] = v + 2;
        rp[3] = v + 3;
    }
}

int main()
{
    int in[32], out[32 * 4];
    for (int i = 0; i < 32; i++)
        in[i] = 100 * i;
    std::memset(out, -1, sizeof out);
    store4(out, in, 32, 4);
    int bad = 0;
    for (int x = 0; x < 32; x++)
        bad += out[4 * x] != 100 * x;
    std::printf("out[0] = %d, expected 0; %d of 32 wrong\n", out[0], bad);
    return bad != 0;
}
