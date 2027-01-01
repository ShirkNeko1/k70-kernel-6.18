// SPDX-License-Identifier: GPL-2.0-only
/* Android hardware module entry point, isolated from the system Vulkan loader. */
#include <hardware/hwvulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define DEFINE(name) PFN_vk##name vk##name;
GPU_ENTRYPOINTS(DEFINE)
#undef DEFINE

VkResult vkCreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc,
			  VkInstance *instance)
{
	void *lib = dlopen("./vulkan.freedreno.so", RTLD_NOW | RTLD_LOCAL);
	if (!lib) {
		printf("HAL load failed %s\n", dlerror());
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	hw_module_t *module = dlsym(lib, HAL_MODULE_INFO_SYM_AS_STR);
	hw_device_t *raw = NULL;
	if (!module || module->tag != HARDWARE_MODULE_TAG || !module->id ||
	    strcmp(module->id, HWVULKAN_HARDWARE_MODULE_ID) ||
	    !module->methods || !module->methods->open ||
	    module->methods->open(module, HWVULKAN_DEVICE_0, &raw) || !raw)
		return VK_ERROR_INCOMPATIBLE_DRIVER;

	hwvulkan_device_t *hal = (hwvulkan_device_t *)raw;
	if (!hal->CreateInstance || !hal->GetInstanceProcAddr)
		return VK_ERROR_INCOMPATIBLE_DRIVER;
	printf("Vulkan HAL=%s\n", module->name);
	VkResult rc = hal->CreateInstance(info, alloc, instance);
	if (rc != VK_SUCCESS)
		return rc;
#define LOAD(name) do { \
	vk##name = (PFN_vk##name)hal->GetInstanceProcAddr(*instance, "vk" #name); \
	if (!vk##name) { \
		printf("HAL missing vk" #name "\n"); \
		return VK_ERROR_INCOMPATIBLE_DRIVER; \
	} \
} while (0);
	GPU_ENTRYPOINTS(LOAD)
#undef LOAD
	return VK_SUCCESS;
}
