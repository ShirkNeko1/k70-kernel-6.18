// SPDX-License-Identifier: GPL-2.0-only
/* Used only by the standalone, single-instance candidate HAL tests. */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#define GPU_ENTRYPOINTS(X) \
	X(AllocateCommandBuffers) X(AllocateMemory) X(BeginCommandBuffer) \
	X(BindBufferMemory) X(BindImageMemory) X(CmdBeginRenderPass) \
	X(CmdClearAttachments) X(CmdCopyImageToBuffer) X(CmdEndRenderPass) \
	X(CmdPipelineBarrier) X(CreateBuffer) X(CreateCommandPool) \
	X(CreateDevice) X(CreateFramebuffer) X(CreateImage) X(CreateImageView) \
	X(CreateRenderPass) X(DestroyBuffer) X(DestroyCommandPool) \
	X(DestroyDevice) X(DestroyFramebuffer) X(DestroyImage) X(DestroyImageView) \
	X(DestroyInstance) X(DestroyRenderPass) X(EndCommandBuffer) \
	X(EnumerateDeviceExtensionProperties) X(EnumeratePhysicalDevices) \
	X(FreeMemory) X(GetBufferMemoryRequirements) X(GetDeviceProcAddr) \
	X(GetDeviceQueue2) X(GetImageMemoryRequirements) X(GetPhysicalDeviceFeatures2) \
	X(GetPhysicalDeviceImageFormatProperties) X(GetPhysicalDeviceMemoryProperties) \
	X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceQueueFamilyProperties) \
	X(MapMemory) X(QueueSubmit) X(QueueWaitIdle) X(UnmapMemory)

#define DECLARE(name) extern PFN_vk##name vk##name;
GPU_ENTRYPOINTS(DECLARE)
#undef DECLARE
VkResult vkCreateInstance(const VkInstanceCreateInfo *, const VkAllocationCallbacks *, VkInstance *);
