// SPDX-License-Identifier: GPL-2.0-only
/* Android nativewindow ABI. Only read exporter metadata, never map pixels. */
#include <vulkan/vulkan_android.h>

struct ahb_desc {
	uint32_t width, height, layers, format;
	uint64_t usage;
	uint32_t stride, rfu0;
	uint64_t rfu1;
};
struct native_handle {
	int version, num_fds, num_ints, data[];
};
struct AHardwareBuffer;
extern int AHardwareBuffer_allocate(const struct ahb_desc *, struct AHardwareBuffer **);
extern void AHardwareBuffer_describe(const struct AHardwareBuffer *, struct ahb_desc *);
extern void AHardwareBuffer_release(struct AHardwareBuffer *);
extern const struct native_handle *AHardwareBuffer_getNativeHandle(const struct AHardwareBuffer *);
extern int snprintf(char *, size_t, const char *, ...);
extern char *strstr(const char *, const char *);
extern int open(const char *, int, ...);
extern int close(int);
extern long read(int, void *, size_t);

enum {
	AHB_GPU_SAMPLED = 1u << 8,
	AHB_GPU_COLOR = 1u << 9,
	AHB_COMPOSER = 1u << 11,
	AHB_PROTECTED = 1u << 14,
};

/* The first fd holds the pixel plane on this allocator. A matching exporter
 * alone does not establish the VMID or imply GPU access.
 */
static int check_exporter(int data_fd, bool secure, const char *source)
{
	char path[64], metadata[2048];
	char *name, *end;
	long n;
	int fd;

	snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", data_fd);
	fd = open(path, 0);
	if (fd < 0)
		return 1;
	n = read(fd, metadata, sizeof(metadata) - 1);
	close(fd);
	if (n <= 0)
		return 1;
	metadata[n] = 0;
	name = strstr(metadata, "\nexp_name:");
	if (!name)
		return 1;
	name += sizeof("\nexp_name:") - 1;
	while (*name == ' ' || *name == '\t')
		name++;
	end = strstr(name, "\n");
	if (!end)
		return 1;
	*end = 0;
	printf("%s protected=%d exporter=%s\n", source, secure, name);
	return (!strcmp(name, "qcom,secure-pixel")) != secure;
}

static int probe_ahb(VkDevice device, PFN_vkGetAndroidHardwareBufferPropertiesANDROID query,
		     const VkPhysicalDeviceMemoryProperties *mem, bool secure, bool composer)
{
	const uint64_t usage = AHB_GPU_SAMPLED | AHB_GPU_COLOR | (secure ? AHB_PROTECTED : 0) |
			       (composer ? AHB_COMPOSER : 0);
	struct ahb_desc desc = { .width = 64, .height = 64, .layers = 1,
				 .format = 1, .usage = usage };
	struct AHardwareBuffer *buffer = NULL;
	int ret = AHardwareBuffer_allocate(&desc, &buffer);

	printf("ahb protected=%d allocation=%d composer=%d usage=%#llx\n", secure, ret,
	       composer, (unsigned long long)usage);
	if (ret || !buffer)
		return 1;
	AHardwareBuffer_describe(buffer, &desc);
	const struct native_handle *handle = AHardwareBuffer_getNativeHandle(buffer);
	int error = !handle || handle->num_fds < 1 || (desc.usage & usage) != usage ||
		    !!(desc.usage & AHB_PROTECTED) != secure || check_exporter(handle->data[0], secure, "ahb");

	if (query) {
		VkAndroidHardwareBufferPropertiesANDROID props = {
			.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
		};
		VkResult rc = query(device, buffer, &props);
		uint32_t types = rc == VK_SUCCESS ? props.memoryTypeBits : 0;
		uint32_t compatible = 0;

		for (uint32_t i = 0; i < mem->memoryTypeCount; i++) {
			VkMemoryPropertyFlags flags = mem->memoryTypes[i].propertyFlags;

			if (!!(flags & VK_MEMORY_PROPERTY_PROTECTED_BIT) != secure)
				continue;
			if (secure && (flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
						VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
						VK_MEMORY_PROPERTY_HOST_CACHED_BIT)))
				continue;
			compatible |= 1u << i;
		}
		printf("ahb protected=%d propertiesRc=%d typeBits=%#x compatibleBits=%#x\n",
		       secure, rc, types, types & compatible);
		error |= !types || (types & ~compatible) != 0;
	} else {
		error = 1;
	}
	AHardwareBuffer_release(buffer);
	return error;
}

/* Query metadata only. Do not import a protected fd into an ordinary device. */
static int probe_android_buffers(VkPhysicalDevice pd, uint32_t family)
{
	const char *extensions[] = {
		VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
		VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
	};
	float priority = 1;
	VkDeviceQueueCreateInfo queue = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
	};
	VkDeviceCreateInfo create = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
		.enabledExtensionCount = 2, .ppEnabledExtensionNames = extensions,
	};
	VkDevice device = VK_NULL_HANDLE;
	VkPhysicalDeviceMemoryProperties mem;
	PFN_vkGetAndroidHardwareBufferPropertiesANDROID query = NULL;
	VkResult rc = vkCreateDevice(pd, &create, NULL, &device);

	if (rc == VK_SUCCESS)
		query = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)
			vkGetDeviceProcAddr(device, "vkGetAndroidHardwareBufferPropertiesANDROID");
	if (!query)
		printf("ahb properties unavailable deviceRc=%d\n", rc);
	vkGetPhysicalDeviceMemoryProperties(pd, &mem);
	int error = probe_ahb(device, query, &mem, false, false);
	error |= probe_ahb(device, query, &mem, true, false);
	error |= probe_ahb(device, query, &mem, true, true);
	if (rc == VK_SUCCESS)
		vkDestroyDevice(device, NULL);
	return error;
}

#ifdef HAVE_DMA_HEAP
#include <linux/dma-heap.h>
#include <linux/fcntl.h>
extern int ioctl(int, unsigned int, ...);

/* This is a diagnostic producer, separate from Vulkan protected submit. */
static int probe_sid2_fill(void)
{
	uint32_t value = 0xff204060;
	int fd = open("/sys/kernel/debug/vermeer_gpu_fill", O_RDWR | O_CLOEXEC);
	int buffer, ret;

	if (fd < 0) {
		printf("sid2Fill=unavailable\n");
		return 1;
	}
	buffer = ioctl(fd, _IOW('V', 1, __u32), &value);
	close(fd);
	if (buffer < 0) {
		printf("sid2Fill=failed\n");
		return 1;
	}
	ret = check_exporter(buffer, true, "sid2Fill");
	close(buffer);
	if (!ret)
		printf("sid2Fill=completed\n");
	return ret;
}

/* The heap default requests CP_PIXEL. Check the resulting owners separately
 * on older kernels that can retry with a different ACL.
 */
static int probe_pixel_heap(void)
{
	struct dma_heap_allocation_data data = {
		.len = 64 * 64 * 4, .fd_flags = O_RDWR | O_CLOEXEC,
	};
	int fd = open("/dev/dma_heap/qcom,secure-pixel", O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return 1;
	int rc = ioctl(fd, DMA_HEAP_IOCTL_ALLOC, &data);
	close(fd);
	printf("pixelHeap defaultAllocation=%d\n", rc);
	if (rc)
		return 1;
	rc = check_exporter(data.fd, true, "pixelHeap");
	close(data.fd);
	return rc;
}
#endif
