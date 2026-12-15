// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the Vulkan specification, and the names the NDK's
// libvulkan.so exports (AOSP frameworks/native, libvulkan.map.txt, Apache-2.0).
// No GPL-3.0 sources.
//
// libvulkan.so for an app on a device with no Vulkan driver. Android has the
// library on every device, and an app's library can be linked to it and draw
// with GL where no instance can be made (Google Maps' libelements.so). Without
// a libvulkan.so such a library does not load. vkCreateInstance fails here with
// VK_ERROR_INCOMPATIBLE_DRIVER, as Android's does with no driver, so the calls
// that need an instance or a device are there to be linked to and not reached.
//
// ACL_WEBVIEW_VULKAN stages acl_vulkan_fwd.c as libvulkan.so in its place.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VK_SUCCESS 0
#define VK_ERROR_INCOMPATIBLE_DRIVER (-9)
#define VK_API_VERSION_1_1 ((1u << 22) | (1u << 12))

typedef void (*PFN_vkVoidFunction)(void);

int32_t vkCreateInstance(const void* info,
                         const void* allocator,
                         void** instance) {
  (void)info;
  (void)allocator;
  if (instance != NULL)
    *instance = NULL;
  return VK_ERROR_INCOMPATIBLE_DRIVER;
}

int32_t vkEnumerateInstanceVersion(uint32_t* version) {
  *version = VK_API_VERSION_1_1;
  return VK_SUCCESS;
}

int32_t vkEnumerateInstanceExtensionProperties(const char* layer,
                                               uint32_t* count,
                                               void* properties) {
  (void)layer;
  (void)properties;
  *count = 0;
  return VK_SUCCESS;
}

int32_t vkEnumerateInstanceLayerProperties(uint32_t* count, void* properties) {
  (void)properties;
  *count = 0;
  return VK_SUCCESS;
}

PFN_vkVoidFunction vkGetInstanceProcAddr(void* instance, const char* name) {
  if (instance != NULL || name == NULL)
    return NULL;
#define GLOBAL(f)            \
  if (strcmp(name, #f) == 0) \
  return (PFN_vkVoidFunction)f
  GLOBAL(vkCreateInstance);
  GLOBAL(vkEnumerateInstanceVersion);
  GLOBAL(vkEnumerateInstanceExtensionProperties);
  GLOBAL(vkEnumerateInstanceLayerProperties);
  GLOBAL(vkGetInstanceProcAddr);
#undef GLOBAL
  return NULL;
}

PFN_vkVoidFunction vkGetDeviceProcAddr(void* device, const char* name) {
  (void)device;
  (void)name;
  return NULL;
}

// The rest take an instance, a device, or something made from one.
#define NEEDS_INSTANCE(f)                \
  int32_t f(void) {                      \
    return VK_ERROR_INCOMPATIBLE_DRIVER; \
  }
NEEDS_INSTANCE(vkAcquireNextImage2KHR)
NEEDS_INSTANCE(vkAcquireNextImageKHR)
NEEDS_INSTANCE(vkAllocateCommandBuffers)
NEEDS_INSTANCE(vkAllocateDescriptorSets)
NEEDS_INSTANCE(vkAllocateMemory)
NEEDS_INSTANCE(vkBeginCommandBuffer)
NEEDS_INSTANCE(vkBindBufferMemory)
NEEDS_INSTANCE(vkBindBufferMemory2)
NEEDS_INSTANCE(vkBindImageMemory)
NEEDS_INSTANCE(vkBindImageMemory2)
NEEDS_INSTANCE(vkCmdBeginQuery)
NEEDS_INSTANCE(vkCmdBeginRendering)
NEEDS_INSTANCE(vkCmdBeginRenderPass)
NEEDS_INSTANCE(vkCmdBeginRenderPass2)
NEEDS_INSTANCE(vkCmdBindDescriptorSets)
NEEDS_INSTANCE(vkCmdBindIndexBuffer)
NEEDS_INSTANCE(vkCmdBindPipeline)
NEEDS_INSTANCE(vkCmdBindVertexBuffers)
NEEDS_INSTANCE(vkCmdBindVertexBuffers2)
NEEDS_INSTANCE(vkCmdBlitImage)
NEEDS_INSTANCE(vkCmdBlitImage2)
NEEDS_INSTANCE(vkCmdClearAttachments)
NEEDS_INSTANCE(vkCmdClearColorImage)
NEEDS_INSTANCE(vkCmdClearDepthStencilImage)
NEEDS_INSTANCE(vkCmdCopyBuffer)
NEEDS_INSTANCE(vkCmdCopyBuffer2)
NEEDS_INSTANCE(vkCmdCopyBufferToImage)
NEEDS_INSTANCE(vkCmdCopyBufferToImage2)
NEEDS_INSTANCE(vkCmdCopyImage)
NEEDS_INSTANCE(vkCmdCopyImage2)
NEEDS_INSTANCE(vkCmdCopyImageToBuffer)
NEEDS_INSTANCE(vkCmdCopyImageToBuffer2)
NEEDS_INSTANCE(vkCmdCopyQueryPoolResults)
NEEDS_INSTANCE(vkCmdDispatch)
NEEDS_INSTANCE(vkCmdDispatchBase)
NEEDS_INSTANCE(vkCmdDispatchIndirect)
NEEDS_INSTANCE(vkCmdDraw)
NEEDS_INSTANCE(vkCmdDrawIndexed)
NEEDS_INSTANCE(vkCmdDrawIndexedIndirect)
NEEDS_INSTANCE(vkCmdDrawIndexedIndirectCount)
NEEDS_INSTANCE(vkCmdDrawIndirect)
NEEDS_INSTANCE(vkCmdDrawIndirectCount)
NEEDS_INSTANCE(vkCmdEndQuery)
NEEDS_INSTANCE(vkCmdEndRendering)
NEEDS_INSTANCE(vkCmdEndRenderPass)
NEEDS_INSTANCE(vkCmdEndRenderPass2)
NEEDS_INSTANCE(vkCmdExecuteCommands)
NEEDS_INSTANCE(vkCmdFillBuffer)
NEEDS_INSTANCE(vkCmdNextSubpass)
NEEDS_INSTANCE(vkCmdNextSubpass2)
NEEDS_INSTANCE(vkCmdPipelineBarrier)
NEEDS_INSTANCE(vkCmdPipelineBarrier2)
NEEDS_INSTANCE(vkCmdPushConstants)
NEEDS_INSTANCE(vkCmdResetEvent)
NEEDS_INSTANCE(vkCmdResetEvent2)
NEEDS_INSTANCE(vkCmdResetQueryPool)
NEEDS_INSTANCE(vkCmdResolveImage)
NEEDS_INSTANCE(vkCmdResolveImage2)
NEEDS_INSTANCE(vkCmdSetBlendConstants)
NEEDS_INSTANCE(vkCmdSetCullMode)
NEEDS_INSTANCE(vkCmdSetDepthBias)
NEEDS_INSTANCE(vkCmdSetDepthBiasEnable)
NEEDS_INSTANCE(vkCmdSetDepthBounds)
NEEDS_INSTANCE(vkCmdSetDepthBoundsTestEnable)
NEEDS_INSTANCE(vkCmdSetDepthCompareOp)
NEEDS_INSTANCE(vkCmdSetDepthTestEnable)
NEEDS_INSTANCE(vkCmdSetDepthWriteEnable)
NEEDS_INSTANCE(vkCmdSetDeviceMask)
NEEDS_INSTANCE(vkCmdSetEvent)
NEEDS_INSTANCE(vkCmdSetEvent2)
NEEDS_INSTANCE(vkCmdSetFrontFace)
NEEDS_INSTANCE(vkCmdSetLineWidth)
NEEDS_INSTANCE(vkCmdSetPrimitiveRestartEnable)
NEEDS_INSTANCE(vkCmdSetPrimitiveTopology)
NEEDS_INSTANCE(vkCmdSetRasterizerDiscardEnable)
NEEDS_INSTANCE(vkCmdSetScissor)
NEEDS_INSTANCE(vkCmdSetScissorWithCount)
NEEDS_INSTANCE(vkCmdSetStencilCompareMask)
NEEDS_INSTANCE(vkCmdSetStencilOp)
NEEDS_INSTANCE(vkCmdSetStencilReference)
NEEDS_INSTANCE(vkCmdSetStencilTestEnable)
NEEDS_INSTANCE(vkCmdSetStencilWriteMask)
NEEDS_INSTANCE(vkCmdSetViewport)
NEEDS_INSTANCE(vkCmdSetViewportWithCount)
NEEDS_INSTANCE(vkCmdUpdateBuffer)
NEEDS_INSTANCE(vkCmdWaitEvents)
NEEDS_INSTANCE(vkCmdWaitEvents2)
NEEDS_INSTANCE(vkCmdWriteTimestamp)
NEEDS_INSTANCE(vkCmdWriteTimestamp2)
NEEDS_INSTANCE(vkCreateAndroidSurfaceKHR)
NEEDS_INSTANCE(vkCreateBuffer)
NEEDS_INSTANCE(vkCreateBufferView)
NEEDS_INSTANCE(vkCreateCommandPool)
NEEDS_INSTANCE(vkCreateComputePipelines)
NEEDS_INSTANCE(vkCreateDescriptorPool)
NEEDS_INSTANCE(vkCreateDescriptorSetLayout)
NEEDS_INSTANCE(vkCreateDescriptorUpdateTemplate)
NEEDS_INSTANCE(vkCreateDevice)
NEEDS_INSTANCE(vkCreateEvent)
NEEDS_INSTANCE(vkCreateFence)
NEEDS_INSTANCE(vkCreateFramebuffer)
NEEDS_INSTANCE(vkCreateGraphicsPipelines)
NEEDS_INSTANCE(vkCreateImage)
NEEDS_INSTANCE(vkCreateImageView)
NEEDS_INSTANCE(vkCreatePipelineCache)
NEEDS_INSTANCE(vkCreatePipelineLayout)
NEEDS_INSTANCE(vkCreatePrivateDataSlot)
NEEDS_INSTANCE(vkCreateQueryPool)
NEEDS_INSTANCE(vkCreateRenderPass)
NEEDS_INSTANCE(vkCreateRenderPass2)
NEEDS_INSTANCE(vkCreateSampler)
NEEDS_INSTANCE(vkCreateSamplerYcbcrConversion)
NEEDS_INSTANCE(vkCreateSemaphore)
NEEDS_INSTANCE(vkCreateShaderModule)
NEEDS_INSTANCE(vkCreateSwapchainKHR)
NEEDS_INSTANCE(vkDestroyBuffer)
NEEDS_INSTANCE(vkDestroyBufferView)
NEEDS_INSTANCE(vkDestroyCommandPool)
NEEDS_INSTANCE(vkDestroyDescriptorPool)
NEEDS_INSTANCE(vkDestroyDescriptorSetLayout)
NEEDS_INSTANCE(vkDestroyDescriptorUpdateTemplate)
NEEDS_INSTANCE(vkDestroyDevice)
NEEDS_INSTANCE(vkDestroyEvent)
NEEDS_INSTANCE(vkDestroyFence)
NEEDS_INSTANCE(vkDestroyFramebuffer)
NEEDS_INSTANCE(vkDestroyImage)
NEEDS_INSTANCE(vkDestroyImageView)
NEEDS_INSTANCE(vkDestroyInstance)
NEEDS_INSTANCE(vkDestroyPipeline)
NEEDS_INSTANCE(vkDestroyPipelineCache)
NEEDS_INSTANCE(vkDestroyPipelineLayout)
NEEDS_INSTANCE(vkDestroyPrivateDataSlot)
NEEDS_INSTANCE(vkDestroyQueryPool)
NEEDS_INSTANCE(vkDestroyRenderPass)
NEEDS_INSTANCE(vkDestroySampler)
NEEDS_INSTANCE(vkDestroySamplerYcbcrConversion)
NEEDS_INSTANCE(vkDestroySemaphore)
NEEDS_INSTANCE(vkDestroyShaderModule)
NEEDS_INSTANCE(vkDestroySurfaceKHR)
NEEDS_INSTANCE(vkDestroySwapchainKHR)
NEEDS_INSTANCE(vkDeviceWaitIdle)
NEEDS_INSTANCE(vkEndCommandBuffer)
NEEDS_INSTANCE(vkEnumerateDeviceExtensionProperties)
NEEDS_INSTANCE(vkEnumerateDeviceLayerProperties)
NEEDS_INSTANCE(vkEnumeratePhysicalDeviceGroups)
NEEDS_INSTANCE(vkEnumeratePhysicalDevices)
NEEDS_INSTANCE(vkFlushMappedMemoryRanges)
NEEDS_INSTANCE(vkFreeCommandBuffers)
NEEDS_INSTANCE(vkFreeDescriptorSets)
NEEDS_INSTANCE(vkFreeMemory)
NEEDS_INSTANCE(vkGetAndroidHardwareBufferPropertiesANDROID)
NEEDS_INSTANCE(vkGetBufferDeviceAddress)
NEEDS_INSTANCE(vkGetBufferMemoryRequirements)
NEEDS_INSTANCE(vkGetBufferMemoryRequirements2)
NEEDS_INSTANCE(vkGetBufferOpaqueCaptureAddress)
NEEDS_INSTANCE(vkGetDescriptorSetLayoutSupport)
NEEDS_INSTANCE(vkGetDeviceBufferMemoryRequirements)
NEEDS_INSTANCE(vkGetDeviceGroupPeerMemoryFeatures)
NEEDS_INSTANCE(vkGetDeviceGroupPresentCapabilitiesKHR)
NEEDS_INSTANCE(vkGetDeviceGroupSurfacePresentModesKHR)
NEEDS_INSTANCE(vkGetDeviceImageMemoryRequirements)
NEEDS_INSTANCE(vkGetDeviceImageSparseMemoryRequirements)
NEEDS_INSTANCE(vkGetDeviceMemoryCommitment)
NEEDS_INSTANCE(vkGetDeviceMemoryOpaqueCaptureAddress)
NEEDS_INSTANCE(vkGetDeviceQueue)
NEEDS_INSTANCE(vkGetDeviceQueue2)
NEEDS_INSTANCE(vkGetEventStatus)
NEEDS_INSTANCE(vkGetFenceStatus)
NEEDS_INSTANCE(vkGetImageMemoryRequirements)
NEEDS_INSTANCE(vkGetImageMemoryRequirements2)
NEEDS_INSTANCE(vkGetImageSparseMemoryRequirements)
NEEDS_INSTANCE(vkGetImageSparseMemoryRequirements2)
NEEDS_INSTANCE(vkGetImageSubresourceLayout)
NEEDS_INSTANCE(vkGetMemoryAndroidHardwareBufferANDROID)
NEEDS_INSTANCE(vkGetPhysicalDeviceExternalBufferProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceExternalFenceProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceExternalSemaphoreProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceFeatures)
NEEDS_INSTANCE(vkGetPhysicalDeviceFeatures2)
NEEDS_INSTANCE(vkGetPhysicalDeviceFormatProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceFormatProperties2)
NEEDS_INSTANCE(vkGetPhysicalDeviceImageFormatProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceImageFormatProperties2)
NEEDS_INSTANCE(vkGetPhysicalDeviceMemoryProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceMemoryProperties2)
NEEDS_INSTANCE(vkGetPhysicalDevicePresentRectanglesKHR)
NEEDS_INSTANCE(vkGetPhysicalDeviceProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceProperties2)
NEEDS_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties2)
NEEDS_INSTANCE(vkGetPhysicalDeviceSparseImageFormatProperties)
NEEDS_INSTANCE(vkGetPhysicalDeviceSparseImageFormatProperties2)
NEEDS_INSTANCE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
NEEDS_INSTANCE(vkGetPhysicalDeviceSurfaceFormatsKHR)
NEEDS_INSTANCE(vkGetPhysicalDeviceSurfacePresentModesKHR)
NEEDS_INSTANCE(vkGetPhysicalDeviceSurfaceSupportKHR)
NEEDS_INSTANCE(vkGetPhysicalDeviceToolProperties)
NEEDS_INSTANCE(vkGetPipelineCacheData)
NEEDS_INSTANCE(vkGetPrivateData)
NEEDS_INSTANCE(vkGetQueryPoolResults)
NEEDS_INSTANCE(vkGetRenderAreaGranularity)
NEEDS_INSTANCE(vkGetSemaphoreCounterValue)
NEEDS_INSTANCE(vkGetSwapchainImagesKHR)
NEEDS_INSTANCE(vkInvalidateMappedMemoryRanges)
NEEDS_INSTANCE(vkMapMemory)
NEEDS_INSTANCE(vkMergePipelineCaches)
NEEDS_INSTANCE(vkQueueBindSparse)
NEEDS_INSTANCE(vkQueuePresentKHR)
NEEDS_INSTANCE(vkQueueSubmit)
NEEDS_INSTANCE(vkQueueSubmit2)
NEEDS_INSTANCE(vkQueueWaitIdle)
NEEDS_INSTANCE(vkResetCommandBuffer)
NEEDS_INSTANCE(vkResetCommandPool)
NEEDS_INSTANCE(vkResetDescriptorPool)
NEEDS_INSTANCE(vkResetEvent)
NEEDS_INSTANCE(vkResetFences)
NEEDS_INSTANCE(vkResetQueryPool)
NEEDS_INSTANCE(vkSetEvent)
NEEDS_INSTANCE(vkSetPrivateData)
NEEDS_INSTANCE(vkSignalSemaphore)
NEEDS_INSTANCE(vkTrimCommandPool)
NEEDS_INSTANCE(vkUnmapMemory)
NEEDS_INSTANCE(vkUpdateDescriptorSets)
NEEDS_INSTANCE(vkUpdateDescriptorSetWithTemplate)
NEEDS_INSTANCE(vkWaitForFences)
NEEDS_INSTANCE(vkWaitSemaphores)
