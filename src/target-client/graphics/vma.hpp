#pragma once

// VMA marks only some pointers with clang nullability attributes, and clang then warns about every
// unmarked one in each file that includes it.
#define VMA_NULLABLE
#define VMA_NOT_NULL
#define VMA_NULLABLE_NON_DISPATCHABLE
#define VMA_NOT_NULL_NON_DISPATCHABLE
#include <vk_mem_alloc.h>
