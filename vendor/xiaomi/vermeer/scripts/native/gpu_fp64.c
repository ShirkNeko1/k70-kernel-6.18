// SPDX-License-Identifier: GPL-2.0-only
/* Isolated Vulkan compute test. The host only fills inputs and checks results. */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "fp64_spv.h"

#define COUNT 4096
#define WORDS 34
#define CHECK(fn, ...) \
	do { \
		VkResult rc = vk##fn(__VA_ARGS__); \
		if (rc != VK_SUCCESS) { \
			printf(#fn " rc=%d\n", rc); \
			return 1; \
		} \
	} while (0)
#define LOAD(fn) \
	PFN_vk##fn vk##fn = (PFN_vk##fn)vkGetDeviceProcAddr(dev, "vk" #fn); \
	if (!vk##fn) { \
		printf("missing vk" #fn "\n"); \
		return 1; \
	}

static double input(unsigned i)
{
	static const double values[] = {1.0 + 0x1p-48,
					0x1p+260,
					0x1p-280,
					0x1.123456789abcdp+4,
					0x1.fffffffffffffp-1,
					0x1p52 + 3.0,
					25.0,
					0x1p-52,
					1.0,
					1.0 + 0x1p-52,
					0x1.0000000000003p-1022};
	if (i < sizeof(values) / sizeof(values[0]))
		return values[i];
	uint64_t mantissa = ((uint64_t)i * 0xd1342543de82ef95ULL) >> 12;
	return ldexp(1.0 + (double)mantissa * 0x1p-52, (int)(i % 901) - 450);
}

static double factor(unsigned i)
{
	if (i == 0)
		return -1.0;
	if (i == 8 || i == 9)
		return 0x1p-53;
	if (i == 10)
		return 0.5;
	if (i == 11)
		return -2.5;
	if (i == 12)
		return 3.5;
	return (i & 1 ? -1.0 : 1.0) * (1.5 + i * 0x1.0abcafe054321p-7);
}

static uint64_t ulps(double a, double b)
{
	uint64_t x, y;
	memcpy(&x, &a, sizeof(x));
	memcpy(&y, &b, sizeof(y));
	return x > y ? x - y : y - x;
}

static int validate(const double *data)
{
	unsigned errors[WORDS - 2] = {};
	uint64_t max_ulps = 0;
	for (unsigned i = 0; i < COUNT; i++) {
		double x = input(i), y = factor(i);
		int e;
		double m = frexp(x, &e);
		double expect[] = {x + y,
				   x - y,
				   x * y,
				   x / y,
				   sqrt(x),
				   1.0 / sqrt(x),
				   floor(y),
				   x < y ? (double)(int)y : -y,
				   ceil(y),
				   y - floor(y),
				   trunc(y),
				   nearbyint(y),
				   y - 2 * floor(y / 2),
				   (double)(float)y,
				   fmin(x, y) + 0.5,
				   fmin(x, y) + 1.0,
				   m,
				   e,
				   x,
				   2 * x + y,
				   2 * x + y,
				   fabs(y),
				   y > 0 ? 1.0 : -1.0,
				   fmax(x, y),
				   y - trunc(y),
				   trunc(y),
				   fmin(fmax(-2, y), 2),
				   (double)(unsigned)fabs(y),
				   1.0 / y,
				   y > 0 ? y : x,
				   0,
				   0};
		_Static_assert(sizeof(expect) / sizeof(expect[0]) == WORDS - 2, "output count");
		for (unsigned j = 0; j < WORDS - 2; j++) {
			double v = data[i * WORDS + 2 + j], ref = expect[j];
			unsigned limit = ((j >= 3 && j <= 5) || j == 28) ? 2 : 0;
			uint64_t distance = v == ref ? 0 : ulps(v, ref);
			if (distance > max_ulps)
				max_ulps = distance;
			if (!isfinite(v) || distance > limit) {
				if (!errors[j]++)
					printf("mismatch op=%u index=%u got=%a expected=%a\n", j, i, v,
					       ref);
			}
		}
	}
	unsigned count = 0;
	for (unsigned j = 0; j < WORDS - 2; j++)
		count += errors[j];
	printf("fp64 results=%u errors=%u cancellation=%a max_ulps=%llu\n", COUNT * (WORDS - 2), count,
	       data[2], (unsigned long long)max_ulps);
	return count != 0;
}

int main(void)
{
	setbuf(stdout, NULL);
	VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
				 .apiVersion = VK_API_VERSION_1_1};
	VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
				   .pApplicationInfo = &app};
	VkInstance instance;
	CHECK(CreateInstance, &ci, NULL, &instance);
	uint32_t count = 1;
	VkPhysicalDevice pd;
	CHECK(EnumeratePhysicalDevices, instance, &count, &pd);
	if (!count)
		return 1;
	VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(pd, &props);
	vkGetPhysicalDeviceFeatures2(pd, &f);
	printf("renderer=%s shaderFloat64=%d\n", props.deviceName, f.features.shaderFloat64);
	if (!f.features.shaderFloat64 || props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
		return 1;
	VkQueueFamilyProperties families[16];
	count = 16;
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, families);
	uint32_t family = 0;
	while (family < count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
		family++;
	if (family == count)
		return 1;
	float priority = 1;
	VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
				      .queueFamilyIndex = family,
				      .queueCount = 1,
				      .pQueuePriorities = &priority};
	VkPhysicalDeviceFeatures features = {.shaderFloat64 = VK_TRUE};
	VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
				 .queueCreateInfoCount = 1,
				 .pQueueCreateInfos = &qi,
				 .pEnabledFeatures = &features};
	VkDevice dev;
	CHECK(CreateDevice, pd, &di, NULL, &dev);
	LOAD(CreateShaderModule)
	LOAD(CreateDescriptorSetLayout)
	LOAD(CreatePipelineLayout)
	LOAD(CreateComputePipelines)
	LOAD(CreateDescriptorPool)
	LOAD(AllocateDescriptorSets)
	LOAD(UpdateDescriptorSets)
	LOAD(CmdBindDescriptorSets)
	LOAD(CmdBindPipeline)
	LOAD(CmdDispatch)
	LOAD(DestroyPipeline)
	LOAD(DestroyPipelineLayout)
	LOAD(DestroyShaderModule)
	LOAD(DestroyDescriptorPool)
	LOAD(DestroyDescriptorSetLayout)
	VkDeviceQueueInfo2 q = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
				.queueFamilyIndex = family};
	VkQueue queue;
	vkGetDeviceQueue2(dev, &q, &queue);
	VkShaderModuleCreateInfo sm = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
				       .codeSize = sizeof(fp64_spv),
				       .pCode = fp64_spv};
	VkShaderModule shader;
	CHECK(CreateShaderModule, dev, &sm, NULL, &shader);
	VkDescriptorSetLayoutBinding binding = {.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
						.descriptorCount = 1,
						.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
	VkDescriptorSetLayoutCreateInfo dl = {.sType =
						  VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
					      .bindingCount = 1,
					      .pBindings = &binding};
	VkDescriptorSetLayout setlayout;
	CHECK(CreateDescriptorSetLayout, dev, &dl, NULL, &setlayout);
	VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
					 .setLayoutCount = 1,
					 .pSetLayouts = &setlayout};
	VkPipelineLayout layout;
	CHECK(CreatePipelineLayout, dev, &pl, NULL, &layout);
	VkComputePipelineCreateInfo cp = {
	    .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
	    .layout = layout,
	    .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
		      .module = shader,
		      .pName = "main",
		      .stage = VK_SHADER_STAGE_COMPUTE_BIT}};
	VkPipeline pipeline;
	CHECK(CreateComputePipelines, dev, VK_NULL_HANDLE, 1, &cp, NULL, &pipeline);
	VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
				 .size = sizeof(double) * COUNT * WORDS,
				 .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
	VkBuffer buffer;
	CHECK(CreateBuffer, dev, &bi, NULL, &buffer);
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(dev, buffer, &req);
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(pd, &mp);
	uint32_t type = 0;
	VkMemoryPropertyFlags need =
	    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (; type < mp.memoryTypeCount; type++)
		if ((req.memoryTypeBits & (1u << type)) &&
		    (mp.memoryTypes[type].propertyFlags & need) == need)
			break;
	if (type == mp.memoryTypeCount)
		return 1;
	VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
				   .allocationSize = req.size,
				   .memoryTypeIndex = type};
	VkDeviceMemory memory;
	CHECK(AllocateMemory, dev, &ai, NULL, &memory);
	CHECK(BindBufferMemory, dev, buffer, memory, 0);
	double *data;
	CHECK(MapMemory, dev, memory, 0, bi.size, 0, (void **)&data);
	memset(data, 0xff, bi.size);
	for (unsigned i = 0; i < COUNT; i++) {
		data[i * WORDS] = input(i);
		data[i * WORDS + 1] = factor(i);
	}
	VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
	VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
					 .maxSets = 1,
					 .poolSizeCount = 1,
					 .pPoolSizes = &size};
	VkDescriptorPool pool;
	CHECK(CreateDescriptorPool, dev, &pi, NULL, &pool);
	VkDescriptorSetAllocateInfo si = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
					  .descriptorPool = pool,
					  .descriptorSetCount = 1,
					  .pSetLayouts = &setlayout};
	VkDescriptorSet set;
	CHECK(AllocateDescriptorSets, dev, &si, &set);
	VkDescriptorBufferInfo info = {buffer, 0, bi.size};
	VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				      .dstSet = set,
				      .descriptorCount = 1,
				      .descriptorType = size.type,
				      .pBufferInfo = &info};
	vkUpdateDescriptorSets(dev, 1, &write, 0, NULL);
	VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
				       .queueFamilyIndex = family};
	VkCommandPool commands;
	CHECK(CreateCommandPool, dev, &pci, NULL, &commands);
	VkCommandBufferAllocateInfo ca = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
					  .commandPool = commands,
					  .commandBufferCount = 1};
	VkCommandBuffer cmd;
	CHECK(AllocateCommandBuffers, dev, &ca, &cmd);
	VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	CHECK(BeginCommandBuffer, cmd, &begin);
	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
	vkCmdDispatch(cmd, COUNT / 16, 1, 1);
	VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
				   .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
				   .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
			     &barrier, 0, NULL, 0, NULL);
	CHECK(EndCommandBuffer, cmd);
	VkSubmitInfo submit = {
	    .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
	CHECK(QueueSubmit, queue, 1, &submit, VK_NULL_HANDLE);
	CHECK(QueueWaitIdle, queue);
	int result = validate(data);
	vkUnmapMemory(dev, memory);
	vkDestroyCommandPool(dev, commands, NULL);
	vkDestroyDescriptorPool(dev, pool, NULL);
	vkDestroyPipeline(dev, pipeline, NULL);
	vkDestroyPipelineLayout(dev, layout, NULL);
	vkDestroyDescriptorSetLayout(dev, setlayout, NULL);
	vkDestroyShaderModule(dev, shader, NULL);
	vkDestroyBuffer(dev, buffer, NULL);
	vkFreeMemory(dev, memory, NULL);
	vkDestroyDevice(dev, NULL);
	vkDestroyInstance(instance, NULL);
	return result;
}
