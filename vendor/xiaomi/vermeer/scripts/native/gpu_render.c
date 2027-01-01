// SPDX-License-Identifier: GPL-2.0-only
/* Offscreen render-pass smoke test. Only the unprotected control is read back. */
#include <vulkan/vulkan_core.h>
#include <stdbool.h>
#ifdef __ANDROID__
extern int printf(const char *, ...) __attribute__((format(printf, 1, 2)));
extern int strcmp(const char *, const char *);
#include "gpu_ahb.h"
#else
#include <stdio.h>
#include <string.h>
#endif

#define SIDE 64
#define FORMAT VK_FORMAT_R8G8B8A8_UNORM

static uint32_t memory_type(const VkPhysicalDeviceMemoryProperties *mem,
			    uint32_t mask, bool secure, VkMemoryPropertyFlags required)
{
	const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
		VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

	for (uint32_t i = 0; i < mem->memoryTypeCount; i++) {
		VkMemoryPropertyFlags flags = mem->memoryTypes[i].propertyFlags;

		if ((mask & (1u << i)) && (flags & required) == required &&
		    !!(flags & VK_MEMORY_PROPERTY_PROTECTED_BIT) == secure &&
		    !(secure && (flags & host)))
			return i;
	}
	return UINT32_MAX;
}

#define CHECK(fn, ...) do {                                      \
	VkResult result = fn(__VA_ARGS__);                       \
	if (result != VK_SUCCESS) {                              \
		printf("render failed %s rc=%d\n", #fn, result);  \
		goto done;                                        \
	}                                                         \
} while (0)

static int render(VkPhysicalDevice pd, uint32_t family, bool secure)
{
	int error = 1;
	VkDevice device = VK_NULL_HANDLE;
	VkImage image = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	VkDeviceMemory pixels = VK_NULL_HANDLE, staging = VK_NULL_HANDLE;
	VkBuffer buffer = VK_NULL_HANDLE;
	VkRenderPass pass = VK_NULL_HANDLE;
	VkFramebuffer fb = VK_NULL_HANDLE;
	VkCommandPool pool = VK_NULL_HANDLE;
	VkPhysicalDeviceMemoryProperties mem;
	VkMemoryRequirements req;
	VkQueue queue = VK_NULL_HANDLE;
	VkCommandBuffer cmd;
	float priority = 1.0f;
	VkDeviceQueueCreateInfo q = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.flags = secure ? VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT : 0,
		.queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
	};
	VkPhysicalDeviceProtectedMemoryFeatures pm = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,
		.protectedMemory = secure,
	};
	VkDeviceCreateInfo dev = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = secure ? &pm : NULL,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &q,
	};
	VkDeviceQueueInfo2 qi = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
		.flags = q.flags, .queueFamilyIndex = family,
	};
	VkImageCreateInfo img = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.flags = secure ? VK_IMAGE_CREATE_PROTECTED_BIT : 0,
		.imageType = VK_IMAGE_TYPE_2D, .format = FORMAT, .extent = { SIDE, SIDE, 1 },
		.mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
			(secure ? 0 : VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
	};
	VkImageFormatProperties props;

	vkGetPhysicalDeviceMemoryProperties(pd, &mem);
	CHECK(vkGetPhysicalDeviceImageFormatProperties, pd, FORMAT, img.imageType, img.tiling,
	      img.usage, img.flags, &props);
	CHECK(vkCreateDevice, pd, &dev, NULL, &device);
	vkGetDeviceQueue2(device, &qi, &queue);
	if (!queue)
		goto done;
	CHECK(vkCreateImage, device, &img, NULL, &image);
	vkGetImageMemoryRequirements(device, image, &req);
	VkMemoryAllocateInfo alloc = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
		.memoryTypeIndex = memory_type(&mem, req.memoryTypeBits, secure,
					       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
	};

	if (alloc.memoryTypeIndex == UINT32_MAX) {
		printf("render failed no compatible image memory\n");
		goto done;
	}
	CHECK(vkAllocateMemory, device, &alloc, NULL, &pixels);
	CHECK(vkBindImageMemory, device, image, pixels, 0);
	if (!secure) {
		VkBufferCreateInfo buf = {
			.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
			.size = SIDE * SIDE * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		};
		CHECK(vkCreateBuffer, device, &buf, NULL, &buffer);
		vkGetBufferMemoryRequirements(device, buffer, &req);
		alloc.allocationSize = req.size;
		alloc.memoryTypeIndex = memory_type(&mem, req.memoryTypeBits, false,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		if (alloc.memoryTypeIndex == UINT32_MAX)
			goto done;
		CHECK(vkAllocateMemory, device, &alloc, NULL, &staging);
		CHECK(vkBindBufferMemory, device, buffer, staging, 0);
	}

	VkImageViewCreateInfo vi = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = FORMAT,
		.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
	};
	CHECK(vkCreateImageView, device, &vi, NULL, &view);
	VkAttachmentDescription attachment = {
		.format = FORMAT, .samples = VK_SAMPLE_COUNT_1_BIT,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
	};
	VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sub = {
		.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1, .pColorAttachments = &ref,
	};
	VkRenderPassCreateInfo rp = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = 1, .pAttachments = &attachment,
		.subpassCount = 1, .pSubpasses = &sub,
	};
	CHECK(vkCreateRenderPass, device, &rp, NULL, &pass);
	VkFramebufferCreateInfo frame = {
		.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
		.attachmentCount = 1, .pAttachments = &view, .width = SIDE, .height = SIDE, .layers = 1,
	};
	CHECK(vkCreateFramebuffer, device, &frame, NULL, &fb);
	VkCommandPoolCreateInfo cp = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
		.flags = secure ? VK_COMMAND_POOL_CREATE_PROTECTED_BIT : 0,
	};
	CHECK(vkCreateCommandPool, device, &cp, NULL, &pool);
	VkCommandBufferAllocateInfo cb = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
	};
	CHECK(vkAllocateCommandBuffers, device, &cb, &cmd);
	VkCommandBufferBeginInfo start = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	CHECK(vkBeginCommandBuffer, cmd, &start);
	VkClearValue red = { .color.float32 = { 1, 0, 0, 1 } };
	VkRenderPassBeginInfo begin = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
		.renderPass = pass, .framebuffer = fb, .renderArea.extent = { SIDE, SIDE },
		.clearValueCount = 1, .pClearValues = &red,
	};
	VkClearAttachment green = {
		.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .clearValue.color.float32 = { 0, 1, 0, 1 },
	};
	VkClearRect rect = { .rect = { { 16, 16 }, { 32, 32 } }, .layerCount = 1 };

	vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdClearAttachments(cmd, 1, &green, 1, &rect);
	vkCmdEndRenderPass(cmd);
	if (!secure) {
		VkImageMemoryBarrier barrier = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
			.oldLayout = attachment.finalLayout, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = image, .subresourceRange = vi.subresourceRange,
		};
		VkBufferImageCopy copy = {
			.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.imageExtent = img.extent,
		};
		VkMemoryBarrier host = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
		};
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
		vkCmdCopyImageToBuffer(cmd, image, barrier.newLayout, buffer, 1, &copy);
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
				     0, 1, &host, 0, NULL, 0, NULL);
	}
	CHECK(vkEndCommandBuffer, cmd);
	VkProtectedSubmitInfo protection = {
		.sType = VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO, .protectedSubmit = secure,
	};
	VkSubmitInfo submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = secure ? &protection : NULL,
		.commandBufferCount = 1, .pCommandBuffers = &cmd,
	};
	CHECK(vkQueueSubmit, queue, 1, &submit, VK_NULL_HANDLE);
	CHECK(vkQueueWaitIdle, queue);
	if (!secure) {
		void *mapped;
		bool match = true;

		CHECK(vkMapMemory, device, staging, 0, VK_WHOLE_SIZE, 0, &mapped);
		for (uint32_t i = 0; i < SIDE * SIDE; i++) {
			unsigned x = i % SIDE, y = i / SIDE;
			bool center = x >= 16 && x < 48 && y >= 16 && y < 48;
			const uint8_t *p = (const uint8_t *)mapped + 4 * i;

			if (p[0] != (center ? 0 : 255) || p[1] != (center ? 255 : 0) ||
			    p[2] || p[3] != 255) {
				match = false;
				break;
			}
		}
		vkUnmapMemory(device, staging);
		if (!match) {
			printf("controlRender=mismatch\n");
			goto done;
		}
	}
	printf("%s\n", secure ? "protectedRender=submitted" : "controlRender=passed pixels=4096");
	error = 0;
done:
	if (device) {
		vkDestroyCommandPool(device, pool, NULL);
		vkDestroyFramebuffer(device, fb, NULL);
		vkDestroyRenderPass(device, pass, NULL);
		vkDestroyImageView(device, view, NULL);
		vkDestroyBuffer(device, buffer, NULL);
		vkDestroyImage(device, image, NULL);
		vkFreeMemory(device, staging, NULL);
		vkFreeMemory(device, pixels, NULL);
		vkDestroyDevice(device, NULL);
	}
	return error;
}

static int exercise(VkPhysicalDevice pd, bool control_only)
{
	VkPhysicalDeviceProperties props;
	VkPhysicalDeviceProtectedMemoryFeatures pm = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,
	};
	VkPhysicalDeviceFeatures2 features = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &pm,
	};
	VkQueueFamilyProperties queues[32];
	uint32_t n = 32, normal = UINT32_MAX, protected = UINT32_MAX;

	vkGetPhysicalDeviceProperties(pd, &props);
	printf("renderer=%s\n", props.deviceName);
	if (props.apiVersion < VK_API_VERSION_1_1)
		return 1;
	vkGetPhysicalDeviceFeatures2(pd, &features);
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, queues);
	for (uint32_t i = 0; i < n; i++) {
		if (!queues[i].queueCount || !(queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
			continue;
		if (normal == UINT32_MAX)
			normal = i;
		if (queues[i].queueFlags & VK_QUEUE_PROTECTED_BIT)
			protected = i;
	}
	if (normal == UINT32_MAX || render(pd, normal, false))
		return 1;
	if (control_only)
		return 0;
	int error = 0;
#ifdef __ANDROID__
	error = probe_android_buffers(pd, normal);
#endif
	if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
	    !pm.protectedMemory || protected == UINT32_MAX) {
		printf("protectedRender=unavailable protectedMemory=%u protectedGraphicsQueue=%d\n",
		       pm.protectedMemory, protected != UINT32_MAX);
		return 1;
	}
	return error | render(pd, protected, true);
}

int main(int argc, char **argv)
{
#ifdef HAVE_DMA_HEAP
	if (argc == 2 && !strcmp(argv[1], "--sid2-fill"))
		return probe_sid2_fill();
	if (argc == 2 && !strcmp(argv[1], "--heap"))
		return probe_pixel_heap();
#endif
	bool control_only = argc == 2 && !strcmp(argv[1], "--control");
	if (argc != 1 && !control_only)
		return 2;
	int error = 0;
	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1,
		.pApplicationName = "vermeer_gpu_render",
	};
	VkInstanceCreateInfo create = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
	};
	VkInstance instance;
	if (vkCreateInstance(&create, NULL, &instance) != VK_SUCCESS)
		return 1;
	uint32_t count = 1;
	VkPhysicalDevice pd;
	VkResult rc = vkEnumeratePhysicalDevices(instance, &count, &pd);
	if ((rc == VK_SUCCESS || rc == VK_INCOMPLETE) && count)
		error |= exercise(pd, control_only);
	else
		error = 1;
	vkDestroyInstance(instance, NULL);
	return error;
}

#ifdef __ANDROID__
#include "gpu_start.h"
#endif
