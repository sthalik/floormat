#include <arm_sve.h>
#include <cstdint>
#include <cstdio>

__attribute__((noipa)) void store_lane0(uint16_t* out, svuint16_t v)
{
    svst1_u16(svptrue_pat_b16(SV_VL1), out, v);
}

__attribute__((noipa)) void sort2(uint16_t* k)
{
    const svbool_t one = svptrue_pat_b16(SV_VL1);
    const svuint16_t a = svld1_u16(one, k), b = svld1_u16(one, k + 1);
    svst1_u16(one, k, svmin_u16_x(svptrue_b16(), a, b));
    svst1_u16(one, k + 1, svmax_u16_x(svptrue_b16(), a, b));
}

int main()
{
    uint16_t out = 0, k[2] = { 221, 17 };
    store_lane0(&out, svindex_u16(100, 1));
    sort2(k);
    std::printf("store_lane0: %u\nsort2: %u %u\n", out, k[0], k[1]);
    return !(out == 100 && k[0] == 17 && k[1] == 221);
}
