#include "arch.hpp"

#if defined __x86_64__ || defined _M_X64 || defined __SSE__ || defined _M_IX86_FP && _M_IX86_FP >= 1
#   define FLOORMAT_FP_MXCSR
#   include <pmmintrin.h>
#endif
#ifdef _WIN32
#   include <float.h>
#endif

namespace floormat {

void set_fp_mask() noexcept
{
#if defined FLOORMAT_FP_MXCSR
    // Setting DAZ faults on CPUs without it, such as the Pentium III and early Pentium 4 steppings.
    _mm_setcsr(_mm_getcsr() | _MM_MASK_MASK | _MM_FLUSH_ZERO_ON | _MM_DENORMALS_ZERO_ON);
// ARM's FZ bit flushes denormal inputs as well as results.
#elif defined __aarch64__ || defined __arm64__
    u64 fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    __asm__ volatile("msr fpcr, %0" : : "r"(fpcr | u64{1} << 24));
#elif defined __arm__ && defined __ARM_FP
    u32 fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr | u32{1} << 24));
#endif
#ifdef _WIN32
    (void)_controlfp(_DN_FLUSH, _MCW_DN);
#endif
}

namespace {

struct set_fp_mask_at_startup final
{
    set_fp_mask_at_startup() noexcept { set_fp_mask(); }
};

[[maybe_unused]] const set_fp_mask_at_startup fp_mask_at_startup;

} // namespace

} // namespace floormat
