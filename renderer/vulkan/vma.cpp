// The Vulkan Memory Allocator (MIT; the SDK vendors it, thirdparty\vulkan-memory-allocator),
// compiled once for the Vulkan backend, its functions fetched at run time (vk.h).
#include "vulkan/vk.h"

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>
