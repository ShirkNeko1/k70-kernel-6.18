# SPDX-License-Identifier: GPL-2.0-only
"""Build a single-instance forwarding library for an isolated clvk + HAL test."""
import argparse
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET

# Android's system loader does not select a HAL from the probe's directory.
# Keep the test in one process, with one live instance and no layer emulation.
DISPATCH = r'''
#include <hardware/hwvulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static hwvulkan_device_t *hal;
static VkInstance live_instance;

static void __attribute__((constructor)) load_hal(void)
{
    void *handle = dlopen("./vulkan.freedreno.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        fprintf(stderr, "HAL load failed %s\n", dlerror());
        exit(2);
    }
    hw_module_t *m = dlsym(handle, HAL_MODULE_INFO_SYM_AS_STR);
    hw_device_t *raw = NULL;
    if (!m || m->tag != HARDWARE_MODULE_TAG || !m->id ||
        strcmp(m->id, HWVULKAN_HARDWARE_MODULE_ID) || !m->methods || !m->methods->open ||
        m->methods->open(m, HWVULKAN_DEVICE_0, &raw) || !raw)
        exit(2);
    hal = (hwvulkan_device_t *)raw;
    if (!hal->GetInstanceProcAddr || !hal->CreateInstance)
        exit(2);
    fprintf(stderr, "clvk test using local %s\n", m->name);
}

static PFN_vkVoidFunction resolve(const char *name)
{
    if (!strcmp(name, "vkGetInstanceProcAddr"))
        return (PFN_vkVoidFunction)hal->GetInstanceProcAddr;
    if (!strcmp(name, "vkCreateInstance"))
        return (PFN_vkVoidFunction)hal->CreateInstance;
    if (!strcmp(name, "vkEnumerateInstanceExtensionProperties") &&
        hal->EnumerateInstanceExtensionProperties)
        return (PFN_vkVoidFunction)hal->EnumerateInstanceExtensionProperties;
    PFN_vkVoidFunction fn = hal->GetInstanceProcAddr(
        strstr(name, "EnumerateInstance") ? VK_NULL_HANDLE : live_instance, name);
    if (!fn) {
        fprintf(stderr, "HAL missing %s\n", name);
        exit(3);
    }
    return fn;
}
'''


def generate(registry, symbols):
    yield DISPATCH
    for cmd in ET.parse(registry).findall('commands/command'):
        name = cmd.findtext('proto/name')
        if name not in symbols:
            continue
        symbols.remove(name)
        params = [p for p in cmd.findall('param') if 'vulkan' in p.get('api', 'vulkan').split(',')]
        args = ', '.join(p.findtext('name') for p in params)
        signature = ', '.join(''.join(p.itertext()) for p in params)
        yield f"{cmd.findtext('proto/type')} {name}({signature}) {{"
        yield f'    PFN_{name} fn = (PFN_{name})resolve("{name}");'
        if name == 'vkCreateInstance':
            yield '    if (live_instance) return VK_ERROR_INITIALIZATION_FAILED;'
            yield f'    VkResult rc = fn({args});'
            yield '    if (rc == VK_SUCCESS) live_instance = *pInstance;'
            yield '    return rc;'
        elif name == 'vkDestroyInstance':
            yield f'    fn({args});'
            yield '    live_instance = VK_NULL_HANDLE;'
        else:
            yield f'    return fn({args});'
        yield '}'
    if symbols:
        raise ValueError(f'Unknown Vulkan symbols {sorted(symbols)}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ndk', type=Path)
    parser.add_argument('build', type=Path)
    parser.add_argument('clvk', type=Path)
    parser.add_argument('probe', type=Path)
    args = parser.parse_args()
    tools = args.ndk / 'toolchains/llvm/prebuilt/linux-x86_64/bin'
    mesa = args.build / 'mesa'
    imports = subprocess.check_output([tools / 'llvm-nm', '-D', '--undefined-only',
                                       args.clvk, args.probe], text=True)
    names = {line.split()[-1] for line in imports.splitlines() if ' U vk' in line}
    if 'vkCreateInstance' not in names or 'vkCmdDispatch' not in names:
        raise ValueError('Expected clvk and the standalone system-loader probe')
    source = '\n'.join(generate(mesa / 'src/vulkan/registry/vk.xml', names))
    dest = args.build / 'clvk-test'
    dest.mkdir(exist_ok=True)
    subprocess.run([tools / 'aarch64-linux-android35-clang', '-shared', '-fPIC', '-O2',
                    '-I', mesa / 'include/android_stub', '-I', mesa / 'include',
                    '-Wl,-soname,libvulkan.so', '-o', dest / 'libvulkan.so', '-x', 'c',
                    '-', '-ldl'], input=source, text=True, check=True)


if __name__ == '__main__':
    main()
