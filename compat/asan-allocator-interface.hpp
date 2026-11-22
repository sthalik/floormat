#pragma once
#include <stddef.h>
#include <sanitizer/common_interface_defs.h>

#if __has_include(<sanitizer/allocator_interface.h>)
#include <sanitizer/allocator_interface.h>
#else
extern "C" {
SANITIZER_CDECL size_t __sanitizer_get_current_allocated_bytes(void);
SANITIZER_CDECL const void* __sanitizer_get_allocated_begin(const void*);
SANITIZER_CDECL size_t __sanitizer_get_allocated_size(const volatile void*);
SANITIZER_CDECL int __sanitizer_get_ownership(const volatile void*);
}
#endif
