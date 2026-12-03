// The Vulkan functions the backend calls, loaded at run time from the system's
// loader (vulkan-1.dll on Windows, libvulkan.so.1 elsewhere): the exe starts on a machine without
// Vulkan, and the backend is then unavailable. One instance and one device a process, so the
// functions are plain globals in this namespace (instance-level ones after LoadInstance, device
// ones after LoadDevice).
#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace renderer::vulkan {

#define FM4_VK_GLOBAL_FUNCTIONS(X)        \
  X(vkCreateInstance)                     \
  X(vkEnumerateInstanceExtensionProperties) \
  X(vkEnumerateInstanceLayerProperties)   \
  X(vkEnumerateInstanceVersion)

#define FM4_VK_INSTANCE_FUNCTIONS(X)            \
  X(vkDestroyInstance)                          \
  X(vkEnumeratePhysicalDevices)                 \
  X(vkGetPhysicalDeviceProperties)              \
  X(vkGetPhysicalDeviceProperties2)             \
  X(vkGetPhysicalDeviceFeatures)                \
  X(vkGetPhysicalDeviceFeatures2)               \
  X(vkGetPhysicalDeviceQueueFamilyProperties)   \
  X(vkGetPhysicalDeviceFormatProperties)        \
  X(vkGetPhysicalDeviceImageFormatProperties)   \
  X(vkGetPhysicalDeviceMemoryProperties)        \
  X(vkEnumerateDeviceExtensionProperties)       \
  X(vkCreateDevice)                             \
  X(vkGetDeviceProcAddr)

// VK_EXT_debug_utils (present when the instance enabled it: validation runs).
#define FM4_VK_DEBUG_FUNCTIONS(X)      \
  X(vkCreateDebugUtilsMessengerEXT)    \
  X(vkDestroyDebugUtilsMessengerEXT)

#define FM4_VK_DEVICE_FUNCTIONS(X)         \
  X(vkDestroyDevice)                       \
  X(vkGetDeviceQueue)                      \
  X(vkDeviceWaitIdle)                      \
  X(vkQueueWaitIdle)                       \
  X(vkQueueSubmit2)                        \
  X(vkCreateCommandPool)                   \
  X(vkDestroyCommandPool)                  \
  X(vkResetCommandPool)                    \
  X(vkAllocateCommandBuffers)              \
  X(vkBeginCommandBuffer)                  \
  X(vkEndCommandBuffer)                    \
  X(vkCreateSemaphore)                     \
  X(vkDestroySemaphore)                    \
  X(vkGetSemaphoreCounterValue)            \
  X(vkWaitSemaphores)                      \
  X(vkCreateImageView)                     \
  X(vkDestroyImageView)                    \
  X(vkCreateBufferView)                    \
  X(vkDestroyBufferView)                   \
  X(vkCreateSampler)                       \
  X(vkDestroySampler)                      \
  X(vkCreateShaderModule)                  \
  X(vkDestroyShaderModule)                 \
  X(vkCreateDescriptorSetLayout)           \
  X(vkDestroyDescriptorSetLayout)          \
  X(vkCreatePipelineLayout)                \
  X(vkDestroyPipelineLayout)               \
  X(vkCreatePipelineCache)                 \
  X(vkDestroyPipelineCache)                \
  X(vkGetPipelineCacheData)                \
  X(vkCreateGraphicsPipelines)             \
  X(vkCreateComputePipelines)              \
  X(vkDestroyPipeline)                     \
  X(vkCreateDescriptorPool)                \
  X(vkDestroyDescriptorPool)               \
  X(vkResetDescriptorPool)                 \
  X(vkAllocateDescriptorSets)              \
  X(vkUpdateDescriptorSets)                \
  X(vkCreateQueryPool)                     \
  X(vkDestroyQueryPool)                    \
  X(vkGetDeviceImageMemoryRequirements)    \
  X(vkCmdPipelineBarrier2)                 \
  X(vkCmdBindPipeline)                     \
  X(vkCmdBindDescriptorSets)               \
  X(vkCmdPushConstants)                    \
  X(vkCmdDispatch)                         \
  X(vkCmdDraw)                             \
  X(vkCmdDrawIndexed)                      \
  X(vkCmdCopyBuffer)                       \
  X(vkCmdCopyImage)                        \
  X(vkCmdCopyBufferToImage)                \
  X(vkCmdCopyImageToBuffer)                \
  X(vkCmdBindIndexBuffer)                  \
  X(vkCmdSetViewport)                      \
  X(vkCmdSetScissor)                       \
  X(vkCmdSetStencilReference)              \
  X(vkCmdSetBlendConstants)                \
  X(vkCmdSetPrimitiveTopology)             \
  X(vkCmdSetPrimitiveRestartEnable)        \
  X(vkCmdBeginRendering)                   \
  X(vkCmdEndRendering)                     \
  X(vkCmdClearAttachments)                 \
  X(vkCmdClearColorImage)                  \
  X(vkCmdClearDepthStencilImage)           \
  X(vkCmdFillBuffer)                       \
  X(vkCmdUpdateBuffer)                     \
  X(vkCmdBeginQuery)                       \
  X(vkCmdEndQuery)                         \
  X(vkCmdResetQueryPool)                   \
  X(vkResetQueryPool)                      \
  X(vkCmdWriteTimestamp2)                  \
  X(vkCmdCopyQueryPoolResults)             \
  X(vkGetQueryPoolResults)

// Device extensions, loaded when the device has them (null otherwise).
#define FM4_VK_DEVICE_EXTENSION_FUNCTIONS(X) \
  X(vkCmdBeginConditionalRenderingEXT)       \
  X(vkCmdEndConditionalRenderingEXT)         \
  X(vkCmdSetSampleLocationsEXT)              \
  X(vkSetDebugUtilsObjectNameEXT)            \
  X(vkGetPipelineExecutablePropertiesKHR)    \
  X(vkGetPipelineExecutableStatisticsKHR)

#define FM4_VK_DECLARE(name) extern PFN_##name name;
FM4_VK_GLOBAL_FUNCTIONS(FM4_VK_DECLARE)
FM4_VK_INSTANCE_FUNCTIONS(FM4_VK_DECLARE)
FM4_VK_DEBUG_FUNCTIONS(FM4_VK_DECLARE)
FM4_VK_DEVICE_FUNCTIONS(FM4_VK_DECLARE)
FM4_VK_DEVICE_EXTENSION_FUNCTIONS(FM4_VK_DECLARE)
extern PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
#undef FM4_VK_DECLARE

// Loads the system's Vulkan loader and its global functions; false: no Vulkan here.
bool LoadLoader();
// The instance's functions; false if a required one is missing.
bool LoadInstance(VkInstance instance);
// The device's functions; false if a required one is missing (the extension ones may be null).
bool LoadDevice(VkDevice device);

}  // namespace renderer::vulkan
