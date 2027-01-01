// SPDX-License-Identifier: GPL-2.0-only
/* Standalone arm64 shell probe. Never loaded by the camera or SurfaceFlinger. */
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl_ext.h>
#include <vulkan/vulkan_core.h>
#include <stdbool.h>

#ifdef __ANDROID__
/* Built with the ACK toolchain and link-only bionic stubs. */
extern int printf(const char *, ...) __attribute__((format(printf, 1, 2)));
extern int strcmp(const char *, const char *);
extern void *calloc(size_t, size_t);
extern void free(void *);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern char *dlerror(void);
#define RTLD_NOW 2
#define OPENCL_PATH "/vendor/lib64/libOpenCL.so"
#else
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define OPENCL_PATH "libOpenCL.so.1"
#endif

/* Require both bits in the same family. A compute-only queue cannot draw. */
static int probe_protected(VkPhysicalDevice pd, VkBool32 feature, bool *ready)
{
	VkPhysicalDeviceMemoryProperties mem;
	const VkQueueFlags needed = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_PROTECTED_BIT;
	uint32_t count = 0, family = UINT32_MAX, types = 0, decode = 0;

	vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, NULL);
	VkQueueFamilyProperties *queues = calloc(count, sizeof(*queues));

	if (!count || !queues) {
		free(queues);
		printf("queue family query failed\n");
		return 1;
	}
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, queues);
	for (uint32_t i = 0; i < count; i++) {
		if (!queues[i].queueCount)
			continue;
		if (family == UINT32_MAX && (queues[i].queueFlags & needed) == needed)
			family = i;
		if (queues[i].queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR)
			decode++;
	}
	free(queues);
	printf("videoDecodeQueueFamilies=%u\n", decode);
	vkGetPhysicalDeviceMemoryProperties(pd, &mem);
	for (uint32_t i = 0; i < mem.memoryTypeCount; i++)
		if (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_PROTECTED_BIT)
			types++;
	printf("protectedMemory=%u protectedGraphicsQueue=%d protectedMemoryTypes=%u\n",
	       feature, family != UINT32_MAX, types);
	if (!feature || family == UINT32_MAX || !types) {
		printf("protectedDevice=skipped\n");
		return 0;
	}

	float priority = 1.0f;
	VkDeviceQueueCreateInfo queue = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.flags = VK_DEVICE_QUEUE_CREATE_PROTECTED_BIT,
		.queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
	};
	VkPhysicalDeviceProtectedMemoryFeatures enable = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,
		.protectedMemory = VK_TRUE,
	};
	VkDeviceCreateInfo create = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &enable,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
	};
	VkDevice device;
	VkResult rc = vkCreateDevice(pd, &create, NULL, &device);

	if (rc != VK_SUCCESS) {
		printf("protectedDevice=failed vkCreateDevice rc=%d\n", rc);
		return 1;
	}
	VkDeviceQueueInfo2 info = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
		.flags = queue.flags, .queueFamilyIndex = family,
	};
	VkQueue handle = VK_NULL_HANDLE;

	vkGetDeviceQueue2(device, &info, &handle);
	printf("protectedDevice=%s family=%u\n", handle ? "created" : "no_queue", family);
	vkDestroyDevice(device, NULL);
	*ready = handle && decode;
	return !handle;
}

static int probe_extensions(VkPhysicalDevice pd, bool *ready)
{
	static const char *const names[] = {
		"VK_KHR_acceleration_structure", "VK_KHR_ray_query",
		"VK_KHR_ray_tracing_pipeline", "VK_EXT_mesh_shader", "VK_KHR_video_queue",
		"VK_QCOM_render_pass_transform", "VK_KHR_video_decode_queue",
	};
	uint32_t count = 0;
	VkResult rc = vkEnumerateDeviceExtensionProperties(pd, NULL, &count, NULL);
	VkExtensionProperties *ext = NULL;

	if (rc == VK_SUCCESS && count) {
		ext = calloc(count, sizeof(*ext));
		if (!ext) {
			printf("extension allocation failed\n");
			return 1;
		}
		rc = vkEnumerateDeviceExtensionProperties(pd, NULL, &count, ext);
	}
	/* An incomplete enumeration is not evidence that an extension is absent. */
	if (rc != VK_SUCCESS) {
		printf("vkEnumerateDeviceExtensionProperties rc=%d\n", rc);
		free(ext);
		return 1;
	}
	*ready = true;
	for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
		uint32_t j = 0;

		while (j < count && strcmp(ext[j].extensionName, names[i]))
			j++;
		printf("%s=%d\n", names[i], j < count);
		if (j == count)
			*ready = false;
	}
	free(ext);
	return 0;
}

static int probe_vulkan(bool required)
{
	bool ready = false;
	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1,
		.pApplicationName = "vermeer_gpu_probe",
	};
	VkInstanceCreateInfo create = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
	};
	VkInstance instance;
	VkResult rc = vkCreateInstance(&create, NULL, &instance);
	uint32_t count = 0;
	int error = 0;

	if (rc != VK_SUCCESS) {
		printf("vkCreateInstance rc=%d\n", rc);
		return 1;
	}
	rc = vkEnumeratePhysicalDevices(instance, &count, NULL);
	VkPhysicalDevice *devices = NULL;

	if (rc == VK_SUCCESS && count) {
		devices = calloc(count, sizeof(*devices));
		if (devices)
			rc = vkEnumeratePhysicalDevices(instance, &count, devices);
	}
	if (rc != VK_SUCCESS || !devices || !count) {
		printf("vkEnumeratePhysicalDevices rc=%d count=%u\n", rc, count);
		error = 1;
		goto done;
	}
	for (uint32_t i = 0; i < count; i++) {
		VkPhysicalDeviceProperties props;
		VkPhysicalDeviceMeshShaderFeaturesEXT mesh = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
		};
		VkPhysicalDeviceRayTracingPipelineFeaturesKHR pipeline = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
			.pNext = &mesh,
		};
		VkPhysicalDeviceRayQueryFeaturesKHR query = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
			.pNext = &pipeline,
		};
		VkPhysicalDeviceProtectedMemoryFeatures protected = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,
			.pNext = &query,
		};
		VkPhysicalDeviceFeatures2 features = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		};

		vkGetPhysicalDeviceProperties(devices[i], &props);
		if (props.apiVersion >= VK_API_VERSION_1_1)
			features.pNext = &protected;
		vkGetPhysicalDeviceFeatures2(devices[i], &features);
		printf("vk[%u] name=%s api=%u.%u.%u driver=0x%x shaderFloat64=%u\n",
		       i, props.deviceName, VK_VERSION_MAJOR(props.apiVersion),
		       VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion),
		       props.driverVersion, features.features.shaderFloat64);
		if (features.pNext)
			printf("rayQuery=%u rayTracingPipeline=%u meshShader=%u\n",
			       query.rayQuery, pipeline.rayTracingPipeline, mesh.meshShader);
		bool queues = false, extensions = false;

		error |= probe_protected(devices[i], protected.protectedMemory, &queues);
		error |= probe_extensions(devices[i], &extensions);
		/* Never combine features of different devices or accept a CPU ICD. */
		if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU &&
		    queues && extensions && features.features.shaderFloat64 &&
		    query.rayQuery && pipeline.rayTracingPipeline && mesh.meshShader)
			ready = true;
	}
done:
	free(devices);
	vkDestroyInstance(instance, NULL);
	if (required)
		printf("vulkanPrerequisites=%s\n", ready && !error ? "present" : "failed");
	return error || (required && !ready);
}

/* Resolve compute entry points only after a GPU is actually enumerated. */
#define LOAD_CL(fn) \
	__typeof__(&fn) p_##fn = dlsym(lib, #fn); \
	if (!p_##fn) { printf("missing %s\n", #fn); return 1; }

static int run_kernel(void *lib, cl_platform_id platform, cl_device_id device, bool fp32)
{
	LOAD_CL(clCreateContext)
	LOAD_CL(clCreateCommandQueue)
	LOAD_CL(clCreateProgramWithSource)
	LOAD_CL(clBuildProgram)
	LOAD_CL(clCreateKernel)
	LOAD_CL(clCreateBuffer)
	LOAD_CL(clSetKernelArg)
	LOAD_CL(clEnqueueNDRangeKernel)
	LOAD_CL(clEnqueueReadBuffer)
	LOAD_CL(clReleaseMemObject)
	LOAD_CL(clReleaseKernel)
	LOAD_CL(clReleaseProgram)
	LOAD_CL(clReleaseCommandQueue)
	LOAD_CL(clReleaseContext)
	const char *source = fp32 ?
		"__kernel void probe(__global float *x) { uint i = get_global_id(0);"
		"x[i] = fma(x[i], 1.5f, convert_float(i) * 0.25f); }" :
		"__kernel void probe(__global uint *x) {"
		"uint i = get_global_id(0); x[i] = x[i] * 3u + i + 1u; }";
	cl_context_properties props[] = { CL_CONTEXT_PLATFORM, (intptr_t)platform, 0 };
	const size_t n = fp32 ? 65536 : 16;
	const size_t bytes = n * sizeof(cl_uint);
	void *data = calloc(n, sizeof(cl_uint));
	cl_uint *integers = data;
	cl_float *floats = data;
	cl_command_queue queue = NULL;
	cl_program program = NULL;
	cl_kernel kernel = NULL;
	cl_mem buffer = NULL;
	cl_int rc;
	int error = 1;
	const char *step = "clCreateContext";
	if (!data)
		return 1;
	cl_context ctx = p_clCreateContext(props, 1, &device, NULL, NULL, &rc);

	if (!ctx || rc)
		goto done;
	step = "clCreateCommandQueue";
	queue = p_clCreateCommandQueue(ctx, device, 0, &rc);
	if (!queue || rc)
		goto done;
	step = "clCreateProgramWithSource";
	program = p_clCreateProgramWithSource(ctx, 1, &source, NULL, &rc);
	if (!program || rc)
		goto done;
	step = "clBuildProgram";
	rc = p_clBuildProgram(program, 1, &device, NULL, NULL, NULL);
	if (rc)
		goto done;
	step = "clCreateKernel";
	kernel = p_clCreateKernel(program, "probe", &rc);
	if (!kernel || rc)
		goto done;
	for (size_t i = 0; i < n; i++) {
		if (fp32)
			floats[i] = i + 17;
		else
			integers[i] = i + 17;
	}
	step = "clCreateBuffer";
	buffer = p_clCreateBuffer(ctx, CL_MEM_COPY_HOST_PTR | CL_MEM_READ_WRITE,
				  bytes, data, &rc);
	if (!buffer || rc)
		goto done;
	step = "clSetKernelArg";
	rc = p_clSetKernelArg(kernel, 0, sizeof(buffer), &buffer);
	if (rc)
		goto done;
	step = "clEnqueueNDRangeKernel";
	rc = p_clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &n, NULL, 0, NULL, NULL);
	if (rc)
		goto done;
	step = "clEnqueueReadBuffer";
	rc = p_clEnqueueReadBuffer(queue, buffer, CL_TRUE, 0, bytes, data, 0, NULL, NULL);
	if (rc)
		goto done;
	for (size_t i = 0; i < n; i++) {
		/* Every FP32 input and expected result is exactly representable. */
		if (fp32 ? floats[i] != (i + 17) * 1.5f + i * 0.25f :
			   integers[i] != (i + 17) * 3 + i + 1) {
			printf("openclKernel=mismatch type=%s index=%zu\n", fp32 ? "fp32" : "u32", i);
			step = NULL;
			goto done;
		}
	}
	printf("openclKernel=passed type=%s count=%zu\n", fp32 ? "fp32" : "u32", n);
	error = 0;
done:
	if (error && step)
		printf("openclKernel=failed %s rc=%d\n", step, rc);
	if (buffer)
		p_clReleaseMemObject(buffer);
	if (kernel)
		p_clReleaseKernel(kernel);
	if (program)
		p_clReleaseProgram(program);
	if (queue)
		p_clReleaseCommandQueue(queue);
	if (ctx)
		p_clReleaseContext(ctx);
	free(data);
	return error;
}

static int probe_devices(void *lib, cl_platform_id platform, bool *passed)
{
	LOAD_CL(clGetDeviceIDs)
	LOAD_CL(clGetDeviceInfo)
	cl_uint count = 0;
	cl_int rc = p_clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 0, NULL, &count);
	int error = 0;

	printf("clGetDeviceIDs(GPU) rc=%d ndev=%u\n", rc, count);
	if (rc == CL_DEVICE_NOT_FOUND && !count)
		return 0;
	if (rc || !count)
		return 1;
	cl_device_id *devices = calloc(count, sizeof(*devices));

	if (!devices)
		return 1;
	rc = p_clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, count, devices, NULL);
	if (rc) {
		printf("clGetDeviceIDs(list) rc=%d\n", rc);
		free(devices);
		return 1;
	}
	for (cl_uint i = 0; i < count; i++) {
		char name[256] = {0};

		rc = p_clGetDeviceInfo(devices[i], CL_DEVICE_NAME, sizeof(name), name, NULL);
		printf("clGPU[%u] name=%.255s rc=%d\n", i, name, rc);
		error |= rc != CL_SUCCESS;
		if (run_kernel(lib, platform, devices[i], false) ||
		    run_kernel(lib, platform, devices[i], true))
			error = 1;
		else
			*passed = true;
	}
	free(devices);
	return error;
}

static int probe_opencl(const char *path, bool require_gpu)
{
	bool passed = false;
	void *lib = dlopen(path, RTLD_NOW);

	if (!lib) {
		printf("dlopen %s failed: %s\n", path, dlerror());
		return 1;
	}
	LOAD_CL(clGetPlatformIDs)
	cl_uint count = 0;
	cl_int rc = p_clGetPlatformIDs(0, NULL, &count);
	int error = 0;

	printf("clGetPlatformIDs: rc=%d nplat=%u\n", rc, count);
	if (rc == CL_PLATFORM_NOT_FOUND_KHR && !count)
		return require_gpu;
	if (rc || !count)
		return 1;
	cl_platform_id *platforms = calloc(count, sizeof(*platforms));

	if (!platforms)
		return 1;
	rc = p_clGetPlatformIDs(count, platforms, NULL);
	if (rc) {
		printf("clGetPlatformIDs(list) rc=%d\n", rc);
		free(platforms);
		return 1;
	}
	for (cl_uint i = 0; i < count; i++) {
		printf("platform[%u] ", i);
		error |= probe_devices(lib, platforms[i], &passed);
	}
	free(platforms);
	return error || (require_gpu && !passed);
}

int main(int argc, char **argv)
{
	const char *path = OPENCL_PATH;
	bool require_gpu = false, require_vk = false;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--local-opencl"))
			path = "./libOpenCL.so";
		else if (!strcmp(argv[i], "--require-opencl"))
			require_gpu = true;
		else if (!strcmp(argv[i], "--require-vulkan"))
			require_vk = true;
		else {
			printf("Usage: gpu_probe [--local-opencl] [--require-opencl] [--require-vulkan]\n");
			return 2;
		}
	}
	printf("OpenCL library=%s\n", path);
	int error = probe_vulkan(require_vk);

	return error | probe_opencl(path, require_gpu);
}

#ifdef __ANDROID__
#include "gpu_start.h"
#endif
