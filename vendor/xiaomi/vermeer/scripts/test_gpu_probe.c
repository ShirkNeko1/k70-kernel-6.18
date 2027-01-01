// SPDX-License-Identifier: GPL-2.0-only
/* Deterministic Vulkan loader and optional OpenCL library for gpu_probe. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int scenario(const char *name)
{
	return !strcmp(getenv("PROBE_CASE"), name);
}

#ifndef MOCK_CL
#include <vulkan/vulkan_core.h>

static int full(void)
{
	return !strncmp(getenv("PROBE_CASE"), "full", 4);
}

VkResult vkCreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a,
			  VkInstance *instance)
{
	assert(ci->pApplicationInfo->apiVersion >= VK_API_VERSION_1_1);
	*instance = (VkInstance)1;
	return VK_SUCCESS;
}

void vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *a) {}

VkResult vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *count, VkPhysicalDevice *pd)
{
	*count = 1;
	if (pd)
		*pd = (VkPhysicalDevice)1;
	return VK_SUCCESS;
}

void vkGetPhysicalDeviceProperties(VkPhysicalDevice pd, VkPhysicalDeviceProperties *p)
{
	*p = (VkPhysicalDeviceProperties){ .apiVersion = VK_API_VERSION_1_1, .deviceName = "mock",
		.deviceType = scenario("full_cpu") ? VK_PHYSICAL_DEVICE_TYPE_CPU :
			      VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU };
}

void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice pd, VkPhysicalDeviceFeatures2 *f)
{
	VkPhysicalDeviceProtectedMemoryFeatures *pm = f->pNext;

	assert(f->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
	assert(pm && pm->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES);
	pm->protectedMemory = !scenario("feature_off");
	f->features.shaderFloat64 = scenario("feature_off") || full();
	if (full()) {
		VkPhysicalDeviceRayQueryFeaturesKHR *query = pm->pNext;
		VkPhysicalDeviceRayTracingPipelineFeaturesKHR *pipeline = query->pNext;
		VkPhysicalDeviceMeshShaderFeaturesEXT *mesh = pipeline->pNext;

		assert(query->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR);
		assert(pipeline->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR);
		assert(mesh->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT);
		query->rayQuery = pipeline->rayTracingPipeline = VK_TRUE;
		mesh->meshShader = !scenario("full_no_mesh");
		pm->protectedMemory = !scenario("full_no_protection");
	}
}

void vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice pd, uint32_t *count,
					     VkQueueFamilyProperties *q)
{
	*count = 2;
	if (q) {
		q[0].queueCount = q[1].queueCount = 1;
		q[0].queueFlags = VK_QUEUE_GRAPHICS_BIT;
		q[1].queueFlags = VK_QUEUE_PROTECTED_BIT | VK_QUEUE_COMPUTE_BIT;
		if (full() && !scenario("full_no_decode"))
			q[0].queueFlags |= VK_QUEUE_VIDEO_DECODE_BIT_KHR;
		if (!scenario("split"))
			q[1].queueFlags |= VK_QUEUE_GRAPHICS_BIT;
	}
}

void vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties *m)
{
	m->memoryTypeCount = 1;
	m->memoryTypes[0].propertyFlags = scenario("no_memory") ? 0 : VK_MEMORY_PROPERTY_PROTECTED_BIT;
}

VkResult vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
			const VkAllocationCallbacks *a, VkDevice *device)
{
	const VkPhysicalDeviceProtectedMemoryFeatures *pm = ci->pNext;

	assert(!scenario("feature_off") && !scenario("split") && !scenario("no_memory"));
	assert(pm && pm->protectedMemory && ci->queueCreateInfoCount == 1);
	assert(ci->pQueueCreateInfos->flags == VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT);
	assert(ci->pQueueCreateInfos->queueFamilyIndex == 1);
	*device = (VkDevice)1;
	return scenario("create_error") ? VK_ERROR_FEATURE_NOT_PRESENT : VK_SUCCESS;
}

void vkGetDeviceQueue2(VkDevice d, const VkDeviceQueueInfo2 *info, VkQueue *queue)
{
	assert(info->flags == VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT);
	assert(info->queueFamilyIndex == 1 && info->queueIndex == 0);
	*queue = (VkQueue)1;
}

void vkDestroyDevice(VkDevice d, const VkAllocationCallbacks *a) {}

VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char *layer,
					     uint32_t *count, VkExtensionProperties *ext)
{
	*count = 1;
	if (full()) {
		static const char *const names[] = {
			"VK_EXT_mesh_shader", "VK_KHR_video_queue", "VK_KHR_video_decode_queue",
			"VK_KHR_ray_query", "VK_KHR_ray_tracing_pipeline",
			"VK_KHR_acceleration_structure", "VK_QCOM_render_pass_transform",
		};

		*count = sizeof(names) / sizeof(names[0]) - scenario("full_no_transform");
		if (ext)
			for (uint32_t i = 0; i < *count; i++)
				strcpy(ext[i].extensionName, names[i]);
	} else if (ext) {
		if (scenario("incomplete"))
			return VK_INCOMPLETE;
		strcpy(ext->extensionName, "VK_EXT_mesh_shader");
	}
	return VK_SUCCESS;
}
#else
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>

static cl_uint integers[16];
static cl_float floats[65536];
static int fp32;
static size_t bytes;
static void *data;

cl_int clGetPlatformIDs(cl_uint n, cl_platform_id *ids, cl_uint *count)
{
	if (count)
		*count = 2;
	if (ids) {
		assert(n == 2);
		ids[0] = (cl_platform_id)1;
		ids[1] = (cl_platform_id)2;
	}
	return CL_SUCCESS;
}

cl_int clGetDeviceIDs(cl_platform_id p, cl_device_type type, cl_uint n,
		      cl_device_id *ids, cl_uint *count)
{
	assert(type == CL_DEVICE_TYPE_GPU);
	if (p == (cl_platform_id)1)
		return CL_DEVICE_NOT_FOUND;
	if (count)
		*count = 1;
	if (ids)
		*ids = (cl_device_id)1;
	return CL_SUCCESS;
}

cl_int clGetDeviceInfo(cl_device_id d, cl_device_info param, size_t len, void *out, size_t *size)
{
	assert(param == CL_DEVICE_NAME && len >= 5);
	memcpy(out, "mock", 5);
	return CL_SUCCESS;
}

cl_context clCreateContext(const cl_context_properties *p, cl_uint n, const cl_device_id *ids,
			   void (*cb)(const char *, const void *, size_t, void *), void *arg, cl_int *rc)
{
	assert(p[0] == CL_CONTEXT_PLATFORM && p[1] == 2);
	*rc = CL_SUCCESS;
	return (cl_context)1;
}

cl_command_queue clCreateCommandQueue(cl_context c, cl_device_id d,
				      cl_command_queue_properties flags, cl_int *rc)
{
	*rc = CL_SUCCESS;
	return (cl_command_queue)1;
}

cl_program clCreateProgramWithSource(cl_context c, cl_uint n, const char **src,
				     const size_t *lengths, cl_int *rc)
{
	assert(n == 1 && strstr(*src, "__kernel void probe("));
	fp32 = strstr(*src, "fma(") != NULL;
	bytes = fp32 ? sizeof(floats) : sizeof(integers);
	data = fp32 ? (void *)floats : (void *)integers;
	*rc = CL_SUCCESS;
	return (cl_program)1;
}

cl_int clBuildProgram(cl_program p, cl_uint n, const cl_device_id *ids, const char *flags,
		      void (*cb)(cl_program, void *), void *arg)
{
	return scenario("build_error") ? CL_BUILD_PROGRAM_FAILURE : CL_SUCCESS;
}

cl_kernel clCreateKernel(cl_program p, const char *name, cl_int *rc)
{
	*rc = CL_SUCCESS;
	return (cl_kernel)1;
}

cl_mem clCreateBuffer(cl_context c, cl_mem_flags flags, size_t size, void *in, cl_int *rc)
{
	assert(size == bytes && (flags & CL_MEM_COPY_HOST_PTR));
	memcpy(data, in, size);
	*rc = CL_SUCCESS;
	return (cl_mem)1;
}

cl_int clSetKernelArg(cl_kernel k, cl_uint index, size_t size, const void *arg)
{
	assert(!index && size == sizeof(cl_mem) && *(const cl_mem *)arg == (cl_mem)1);
	return CL_SUCCESS;
}

cl_int clEnqueueNDRangeKernel(cl_command_queue q, cl_kernel k, cl_uint dim, const size_t *offset,
			      const size_t *global, const size_t *local, cl_uint n,
			      const cl_event *wait, cl_event *event)
{
	assert(dim == 1 && *global == (fp32 ? 65536 : 16));
	if (scenario("noop") || (fp32 && scenario("float_noop")))
		return CL_SUCCESS;
	for (size_t i = 0; i < *global; i++) {
		if (fp32)
			floats[i] = floats[i] * 1.5f + i * 0.25f;
		else
			integers[i] = integers[i] * 3 + i + 1;
	}
	return CL_SUCCESS;
}

cl_int clEnqueueReadBuffer(cl_command_queue q, cl_mem m, cl_bool block, size_t offset,
			   size_t size, void *out, cl_uint n, const cl_event *wait, cl_event *event)
{
	assert(block && !offset && size == bytes);
	memcpy(out, data, size);
	return CL_SUCCESS;
}

cl_int clReleaseMemObject(cl_mem m) { return CL_SUCCESS; }
cl_int clReleaseKernel(cl_kernel k) { return CL_SUCCESS; }
cl_int clReleaseProgram(cl_program p) { return CL_SUCCESS; }
cl_int clReleaseCommandQueue(cl_command_queue q) { return CL_SUCCESS; }
cl_int clReleaseContext(cl_context c) { return CL_SUCCESS; }
#endif
