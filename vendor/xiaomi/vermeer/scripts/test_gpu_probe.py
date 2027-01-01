# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the standalone probe without Android, a GPU or a device."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
HEADERS = Path(os.environ.get("GPU_HEADERS", "/usr/include"))


class GpuProbeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not all((HEADERS / h).is_file() for h in ("vulkan/vulkan_core.h", "CL/cl_ext.h")):
            if "GPU_HEADERS" in os.environ:
                raise ValueError("GPU_HEADERS must contain the Vulkan and OpenCL headers")
            raise unittest.SkipTest("optional GPU probe requires libvulkan-dev and opencl-c-headers")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.root = Path(tmp.name)
        cc = ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-I", HEADERS]
        mock = HERE / "test_gpu_probe.c"
        subprocess.run([*cc, "-Wno-unused-parameter", HERE / "native/gpu_probe.c", mock,
                        "-ldl", "-o", cls.root / "probe"], check=True)
        subprocess.run([*cc, "-Wno-unused-parameter", "-shared", "-fPIC", "-DMOCK_CL",
                        mock, "-o", cls.root / "libOpenCL.so.1"], check=True)
        route_b = cls.root / "route_b"
        route_b.mkdir()
        # Make the absence of KGSL deterministic even on a host with a device node.
        subprocess.run([*cc, "-shared", "-fPIC", "-Daccess=probe_no_kgsl",
                        HERE.parent / "hal/camera/opencl_mfsr.c", "-x", "c", "-",
                        "-o", route_b / "libOpenCL.so.1"], check=True, text=True,
                       input="int probe_no_kgsl(const char *p, int m) {(void)p; (void)m; return -1;}")

    def probe(self, case, expected=0, *args):
        libs = self.root / "route_b" if case == "route_b" else self.root
        result = subprocess.run([self.root / "probe", *args], text=True, capture_output=True,
                                env=dict(os.environ, PROBE_CASE=case, LD_LIBRARY_PATH=str(libs)),
                                timeout=10)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result.stdout

    def test_route_b(self):
        output = self.probe("route_b")
        self.assertIn("clGetPlatformIDs: rc=-1001 nplat=0", output)
        self.assertNotIn("openclKernel=", output)

    def test_require_compute(self):
        self.probe("route_b", 1, "--require-opencl")
        self.probe("success", 0, "--require-opencl")
        self.probe("noop", 1, "--require-opencl")
        self.probe("success", 2, "--unknown")

    def test_require_vulkan(self):
        args = ("--require-opencl", "--require-vulkan")
        self.assertIn("vulkanPrerequisites=present", self.probe("full", 0, *args))
        for case in ("full_no_mesh", "full_no_decode", "full_no_protection",
                     "full_no_transform", "full_cpu", "success"):
            with self.subTest(case=case):
                output = self.probe(case, 1, *args)
                self.assertIn("vulkanPrerequisites=failed", output)
                self.assertIn("openclKernel=passed type=fp32 count=65536", output)

    def test_protected_and_compute(self):
        output = self.probe("success")
        self.assertIn("protectedDevice=created family=1", output)
        self.assertIn("VK_EXT_mesh_shader=1", output)
        self.assertIn("rayQuery=0 rayTracingPipeline=0 meshShader=0", output)
        self.assertIn("videoDecodeQueueFamilies=0", output)
        self.assertIn("openclKernel=passed type=u32 count=16", output)
        for name in ("VK_KHR_ray_tracing_pipeline", "VK_QCOM_render_pass_transform",
                     "VK_KHR_video_decode_queue"):
            self.assertIn(name + "=0", output)
        self.assertNotIn("VK_EXT_protected_memory", output)
        self.assertIn("platform[0] clGetDeviceIDs(GPU) rc=-1 ndev=0", output)
        self.assertIn("platform[1] clGetDeviceIDs(GPU) rc=0 ndev=1", output)
        self.assertIn("openclKernel=passed", output)

    def test_missing_prerequisites(self):
        for case, field in [("feature_off", "protectedMemory=0"), ("split", "protectedGraphicsQueue=0"),
                            ("no_memory", "protectedMemoryTypes=0")]:
            with self.subTest(case=case):
                output = self.probe(case)
                self.assertIn(field, output)
                self.assertIn("protectedDevice=skipped", output)
                self.assertIn(f"shaderFloat64={int(case == 'feature_off')}", output)

    def test_vulkan_errors(self):
        self.assertIn("protectedDevice=failed vkCreateDevice rc=-8", self.probe("create_error", 1))
        output = self.probe("incomplete", 1)
        self.assertIn("vkEnumerateDeviceExtensionProperties rc=5", output)
        self.assertNotIn("VK_EXT_mesh_shader=", output)
        self.assertIn("openclKernel=passed", output)

    def test_noop_and_build_failure(self):
        self.assertIn("openclKernel=mismatch type=u32", self.probe("noop", 1))
        self.assertIn("openclKernel=mismatch type=fp32", self.probe("float_noop", 1))
        self.assertIn("openclKernel=failed clBuildProgram rc=-11", self.probe("build_error", 1))
