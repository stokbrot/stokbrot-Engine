// The one translation unit that contains the VMA implementation (the header is a single-file library).
// volk is included first so VK_NO_PROTOTYPES is set; VMA then fetches every function through
// vkGetInstanceProcAddr / vkGetDeviceProcAddr (VMA_DYNAMIC_VULKAN_FUNCTIONS), which GpuDevice passes in.
#include <volk.h>

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_IMPLEMENTATION
#pragma warning(push, 0) // third-party header: not built with our /W4 /WX
#include <vma/vk_mem_alloc.h>
#pragma warning(pop)
