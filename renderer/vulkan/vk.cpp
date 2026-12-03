#include "vulkan/vk.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace renderer::vulkan {

#define FM4_VK_DEFINE(name) PFN_##name name = nullptr;
FM4_VK_GLOBAL_FUNCTIONS(FM4_VK_DEFINE)
FM4_VK_INSTANCE_FUNCTIONS(FM4_VK_DEFINE)
FM4_VK_DEBUG_FUNCTIONS(FM4_VK_DEFINE)
FM4_VK_DEVICE_FUNCTIONS(FM4_VK_DEFINE)
FM4_VK_DEVICE_EXTENSION_FUNCTIONS(FM4_VK_DEFINE)
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#undef FM4_VK_DEFINE

bool LoadLoader() {
  if (vkGetInstanceProcAddr) return true;
#ifdef _WIN32
  HMODULE module = LoadLibraryW(L"vulkan-1.dll");
  if (!module) return false;
  vkGetInstanceProcAddr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(module, "vkGetInstanceProcAddr"));
#else
  void* module = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!module) module = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
  if (!module) return false;
  vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(module, "vkGetInstanceProcAddr"));
#endif
  if (!vkGetInstanceProcAddr) return false;
  bool ok = true;
#define FM4_VK_LOAD(name)                                                              \
  name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(VK_NULL_HANDLE, #name)); \
  ok = ok && name;
  FM4_VK_GLOBAL_FUNCTIONS(FM4_VK_LOAD)
#undef FM4_VK_LOAD
  return ok;
}

bool LoadInstance(VkInstance instance) {
  bool ok = true;
#define FM4_VK_LOAD(name)                                                        \
  name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name)); \
  ok = ok && name;
  FM4_VK_INSTANCE_FUNCTIONS(FM4_VK_LOAD)
#undef FM4_VK_LOAD
#define FM4_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
  FM4_VK_DEBUG_FUNCTIONS(FM4_VK_LOAD)
#undef FM4_VK_LOAD
  return ok;
}

bool LoadDevice(VkDevice device) {
  bool ok = true;
#define FM4_VK_LOAD(name)                                                    \
  name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
  ok = ok && name;
  FM4_VK_DEVICE_FUNCTIONS(FM4_VK_LOAD)
#undef FM4_VK_LOAD
#define FM4_VK_LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
  FM4_VK_DEVICE_EXTENSION_FUNCTIONS(FM4_VK_LOAD)
#undef FM4_VK_LOAD
  return ok;
}

}  // namespace renderer::vulkan
