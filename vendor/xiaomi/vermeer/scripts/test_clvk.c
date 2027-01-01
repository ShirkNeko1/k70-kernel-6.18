// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef int cl_int;
typedef unsigned int cl_uint;
#define CL_INVALID_OPERATION -59
#define CL_PLATFORM_NOT_FOUND_KHR -1001
#define RTLD_NOW 2
#define dladdr test_dladdr
#define dlopen test_dlopen
#define dlsym test_dlsym
#define getuid test_getuid
struct dl_info { const char *dli_fname; };

static int scenario(const char *name)
{
	return !strcmp(getenv("TEST_CASE"), name);
}

unsigned int test_getuid(void) { return scenario("provider") ? 1047 : 2000; }
const char *getprogname(void) { return scenario("camera") ? "com.android.camera" : "gpu_probe"; }
static int kgsl_missing(void) { return !scenario("kgsl"); }
static int test_dladdr(void *pc, struct dl_info *info)
{
	info->dli_fname = "/vendor/lib64/libOpenCL.so";
	return 1;
}

static int loaded;
static void *test_dlopen(const char *path, int flags)
{
	assert(!strcmp(path, "/vendor/lib64/libclvk.so") && flags == RTLD_NOW);
	loaded++;
	return scenario("missing") ? NULL : &loaded;
}

static int camera_clGetPlatformIDs(void) { return 10; }
static int camera_clEnqueueNDRangeKernel(long a, long b, long c, long d, long e,
					 long f, long g, long h, long i, long j)
{
	return i + j;
}
static void *camera_clNewRecordingQCOM(void) { return &loaded; }
static int camera_clSetPerfHintQCOM(void) { return 0; }
static int camera_clIcdGetPlatformIDsKHR(cl_uint n, void **ids, cl_uint *count) { return 10; }
static int gpu_platform(void) { return 20; }
static int gpu_enqueue(long a, long b, long c, long d, long e,
		       long f, long g, long h, long i, long j)
{
	return a + b + c + d + e + f + g + h + i + j;
}

static void *test_dlsym(void *lib, const char *name)
{
	if (!strcmp(name, "clGetExtensionFunctionAddress"))
		return (void *)gpu_platform;
	if (!strcmp(name, "clGetPlatformIDs"))
		return (void *)gpu_platform;
	if (!strcmp(name, "clEnqueueNDRangeKernel") && !scenario("incomplete"))
		return (void *)gpu_enqueue;
	return NULL;
}

#include "../hal/camera/opencl_dispatch.c"

extern __typeof__(camera_clGetPlatformIDs) clGetPlatformIDs;
extern __typeof__(camera_clEnqueueNDRangeKernel) clEnqueueNDRangeKernel;
extern __typeof__(camera_clNewRecordingQCOM) clNewRecordingQCOM;
extern __typeof__(camera_clSetPerfHintQCOM) clSetPerfHintQCOM;
extern __typeof__(camera_clIcdGetPlatformIDsKHR) clIcdGetPlatformIDsKHR;

int main(void)
{
	int gpu = scenario("gpu");
	cl_uint count = 1;

	assert(loaded == (gpu || scenario("missing") || scenario("incomplete")));
	assert(clGetPlatformIDs() == (gpu ? 20 : 10));
	assert(clEnqueueNDRangeKernel(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == (gpu ? 55 : 19));
	assert(clNewRecordingQCOM() == (gpu ? NULL : &loaded));
	assert(clSetPerfHintQCOM() == (gpu ? CL_INVALID_OPERATION : 0));
	assert(clIcdGetPlatformIDsKHR(0, NULL, &count) == (gpu ? CL_PLATFORM_NOT_FOUND_KHR : 10));
	assert(count == !gpu);
	return 0;
}
