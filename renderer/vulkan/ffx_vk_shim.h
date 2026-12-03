// Forced into the FidelityFX SDK's sources (renderer\CMakeLists.txt, fm4_ffx_vk):
// the program links no Vulkan loader (vulkan\vk.h loads the system's at run time), so the few
// Vulkan functions the SDK's backend calls by name (the rest go through the device's
// vkGetDeviceProcAddr) are this file's, forwarding to the backend's; and, outside Windows, the
// Microsoft C library's checked string functions its sources use.
#pragma once

#ifdef __cplusplus
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <bit>  // std::popcount, which ffx_util.h uses from C++20 on without including it

namespace renderer::vulkan {
extern PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
extern PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties;
extern PFN_vkGetPhysicalDeviceFeatures vkGetPhysicalDeviceFeatures;
extern PFN_vkGetPhysicalDeviceFeatures2 vkGetPhysicalDeviceFeatures2;
extern PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties;
extern PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties;
extern PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2;
extern PFN_vkCmdFillBuffer vkCmdFillBuffer;
}  // namespace renderer::vulkan

// Internal linkage: nothing named vk* leaves these objects.
static inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) {
  return ::renderer::vulkan::vkGetDeviceProcAddr(device, name);
}
static inline VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice device, const char* layer, uint32_t* count, VkExtensionProperties* properties) {
  return ::renderer::vulkan::vkEnumerateDeviceExtensionProperties(device, layer, count, properties);
}
static inline VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures(VkPhysicalDevice device,
                                                                     VkPhysicalDeviceFeatures* features) {
  ::renderer::vulkan::vkGetPhysicalDeviceFeatures(device, features);
}
static inline VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device,
                                                                      VkPhysicalDeviceFeatures2* features) {
  ::renderer::vulkan::vkGetPhysicalDeviceFeatures2(device, features);
}
static inline VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(
    VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties* properties) {
  ::renderer::vulkan::vkGetPhysicalDeviceMemoryProperties(device, properties);
}
static inline VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice device,
                                                                       VkPhysicalDeviceProperties* properties) {
  ::renderer::vulkan::vkGetPhysicalDeviceProperties(device, properties);
}
static inline VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice device,
                                                                        VkPhysicalDeviceProperties2* properties) {
  ::renderer::vulkan::vkGetPhysicalDeviceProperties2(device, properties);
}
static inline VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo* info,
                                                           const VkAllocationCallbacks* allocator,
                                                           VkBuffer* buffer) {
  const auto create = reinterpret_cast<PFN_vkCreateBuffer>(vkGetDeviceProcAddr(device, "vkCreateBuffer"));
  return create ? create(device, info, allocator, buffer) : VK_ERROR_INITIALIZATION_FAILED;
}
static inline VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer commands, VkBuffer buffer,
                                                         VkDeviceSize offset, VkDeviceSize size, uint32_t data) {
  ::renderer::vulkan::vkCmdFillBuffer(commands, buffer, offset, size, data);
}
// The SDK's breadcrumbs (a crash-marker aid this program does not turn on).
static inline VKAPI_ATTR void VKAPI_CALL vkCmdWriteBufferMarkerAMD(VkCommandBuffer, VkPipelineStageFlagBits, VkBuffer,
                                                                   VkDeviceSize, uint32_t) {}
static inline VKAPI_ATTR void VKAPI_CALL vkCmdWriteBufferMarker2AMD(VkCommandBuffer, VkPipelineStageFlags2, VkBuffer,
                                                                    VkDeviceSize, uint32_t) {}

#if !defined(_WIN32)
#include <cstddef>
#include <cstring>
#include <cwchar>
inline int wcscpy_s(wchar_t* dest, size_t size, const wchar_t* source) {
  if (!dest || !size) return 1;
  const size_t length = source ? std::wcslen(source) : 0;
  const size_t n = length < size ? length : size - 1;
  if (n) std::wmemcpy(dest, source, n);
  dest[n] = 0;
  return length < size ? 0 : 1;
}
template <size_t N>
inline int wcscpy_s(wchar_t (&dest)[N], const wchar_t* source) {
  return wcscpy_s(dest, N, source);
}
inline int strcpy_s(char* dest, size_t size, const char* source) {
  if (!dest || !size) return 1;
  const size_t length = source ? std::strlen(source) : 0;
  const size_t n = length < size ? length : size - 1;
  if (n) std::memcpy(dest, source, n);
  dest[n] = 0;
  return length < size ? 0 : 1;
}
template <size_t N>
inline int strcpy_s(char (&dest)[N], const char* source) {
  return strcpy_s(dest, N, source);
}
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <locale>  // std::wstring_convert (ffx_vk.cpp's branch without Windows)
#ifndef _countof
#define _countof(array) (sizeof(array) / sizeof((array)[0]))
#endif
#define FFX_UNUSED(x) ((void)(x))  // ffx_util.h's, which ffx_message.cpp gets only through Windows headers
inline int sprintf_s(char* dest, size_t size, const char* format, ...) {
  va_list arguments;
  va_start(arguments, format);
  const int n = std::vsnprintf(dest, size, format, arguments);
  va_end(arguments);
  return n;
}
template <size_t N, typename... Arguments>
inline int sprintf_s(char (&dest)[N], const char* format, Arguments... arguments) {
  return std::snprintf(dest, N, format, arguments...);
}
#endif
#endif  // __cplusplus
