# SPDX-License-Identifier: GPL-2.0-only
"""Build the standalone Android arm64 GPU probe with ACK Clang."""
import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from build_bt_hal import TARGET, build_stub


def build(headers, output, render=False, uapi=None):
    source = Path(__file__).with_name("native") / ("gpu_render.c" if render else "gpu_probe.c")
    required = ["vulkan/vulkan_core.h"]
    required.append("vulkan/vulkan_android.h" if render else "CL/cl_ext.h")
    for name in required:
        if not (headers / name).is_file():
            raise SystemExit(f"missing {headers / name}, install libvulkan-dev and opencl-c-headers")
    libs = {
        "libc.so": ("LIBC", "__libc_init __stack_chk_fail printf strcmp calloc free memset memcpy"),
        "libdl.so": ("LIBC", "dlopen dlsym dlerror"),
        "libvulkan.so": ("", "vkCreateInstance vkDestroyInstance vkEnumeratePhysicalDevices "
                         "vkGetPhysicalDeviceProperties vkGetPhysicalDeviceFeatures2 "
                         "vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceMemoryProperties "
                         "vkEnumerateDeviceExtensionProperties vkCreateDevice vkGetDeviceQueue2 "
                         "vkDestroyDevice"),
    }
    if render:
        del libs["libdl.so"]
        libs["libnativewindow.so"] = (
            "LIBNATIVEWINDOW", "AHardwareBuffer_allocate AHardwareBuffer_describe "
            "AHardwareBuffer_release AHardwareBuffer_getNativeHandle")
        libs["libc.so"] = ("LIBC", libs["libc.so"][1] + " snprintf strstr open read close")
        libs["libvulkan.so"] = ("", libs["libvulkan.so"][1] + (
            " vkGetDeviceProcAddr vkGetPhysicalDeviceImageFormatProperties vkCreateImage"
            " vkGetImageMemoryRequirements"
            " vkAllocateMemory vkBindImageMemory vkCreateBuffer vkGetBufferMemoryRequirements"
            " vkBindBufferMemory vkCreateImageView vkCreateRenderPass vkCreateFramebuffer"
            " vkCreateCommandPool vkAllocateCommandBuffers vkBeginCommandBuffer vkCmdBeginRenderPass"
            " vkCmdClearAttachments vkCmdEndRenderPass vkCmdPipelineBarrier vkCmdCopyImageToBuffer"
            " vkEndCommandBuffer vkQueueSubmit vkQueueWaitIdle vkMapMemory vkUnmapMemory"
            " vkDestroyCommandPool vkDestroyFramebuffer vkDestroyRenderPass vkDestroyImageView"
            " vkDestroyBuffer vkDestroyImage vkFreeMemory"))
    extra = []
    if uapi:
        if not render or not (uapi / "linux/dma-heap.h").is_file():
            raise SystemExit("--uapi requires --render and an exported kernel include directory")
        extra = ["-DHAVE_DMA_HEAP", "-idirafter", uapi]
        libs["libc.so"] = ("LIBC", libs["libc.so"][1] + " ioctl")
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as tmp:
        for name, (version, symbols) in libs.items():
            build_stub(Path(tmp), name, version, symbols.split())
        subprocess.run([
            "clang", f"--target={TARGET}", "-ffreestanding", "-idirafter", headers, *extra,
            "-fPIE", "-pie", "-Wall", "-Wextra", "-Werror", "-O2", "-fstack-protector-strong",
            "-nostdlib", "-fuse-ld=lld", "-Wl,-z,now,-z,relro,-z,max-page-size=16384",
            source, *(Path(tmp) / name for name in libs), "-o", output,
        ], check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, default=Path("/usr/include"))
    parser.add_argument("--render", action="store_true", help="build the separate Vulkan render test")
    parser.add_argument("--uapi", type=Path, help="enable --heap and --sid2-fill using arm64 UAPI")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    build(args.headers, args.output, args.render, args.uapi)
