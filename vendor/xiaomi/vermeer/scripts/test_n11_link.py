# SPDX-License-Identifier: GPL-2.0-only
"""Exercise N11 link selection and MSM clock requests without a recovery rootfs."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]


class N11LinkTest(unittest.TestCase):
    def test_command_link(self):
        board = (ROOT / 'drivers/platform/xiaomi/vermeer/display.c').read_text()
        host = (ROOT / 'drivers/gpu/drm/msm/dsi/dsi_host.c').read_text()
        header = (ROOT / 'include/linux/vermeer_display.h').read_text()
        code = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
enum mipi_dsi_pixel_format { MIPI_DSI_FMT_RGB888, OTHER };
#define MIPI_DSI_MODE_VIDEO 1
#define mipi_dsi_pixel_format_to_bpp(f) ((f) == MIPI_DSI_FMT_RGB888 ? 24 : 16)
#define drm_dsc_get_bpp_int(d) ((d)->bpp)
#define DIV_ROUND_UP(x, y) (((x) + (y) - 1) / (y))
#define mult_frac(x, n, d) ((uint64_t)(x) * (n) / (d))
#define DBG(...)
#define pr_err(...)
static const char *machine = "xiaomi,vermeer";
#define of_machine_is_compatible(s) (!strcmp(machine, s))
#define of_device_is_compatible(node, s) (!strcmp(node, s))
struct device { const char *of_node; };
struct drm_display_mode { int clock, hdisplay, htotal; };
struct drm_dsc_config { int bits_per_component, bpp; };
struct mipi_dsi_host { int unused; };
struct msm_dsi_host {
    struct mipi_dsi_host base;
    struct device dev;
    struct drm_display_mode *mode;
    struct drm_dsc_config *dsc;
    enum mipi_dsi_pixel_format format;
    int mode_flags, lanes;
    bool cphy_mode;
    const struct vermeer_dsi_link *fixed_link;
    unsigned long pixel_clk_rate, byte_clk_rate;
};
#define to_msm_dsi_host(h) ((struct msm_dsi_host *)(h))
""" + header[header.index('struct vermeer_dsi_link {'):header.index('struct drm_device;')] + board[
            board.index('const struct vermeer_dsi_link *vermeer_dsi_link('):
            board.index('EXPORT_SYMBOL_GPL(vermeer_dsi_link)')] + host[
            host.index('static unsigned long\ndsi_adjust_pclk_for_compression('):
            host.index('int dsi_calc_clk_rate_6g(')] + r"""
static void attach(struct msm_dsi_host *msm_host)
{
    struct msm_dsi_host *dsi = msm_host;
""" + host[host.index('msm_host->fixed_link = NULL;'):
           host.index('msm_host->dsc_slices_per_packet = slices_per_packet;')] + r"""
}
int main(void)
{
    /* OS4.0.2.0.XNKCNXM DTBO 53/54, all three N11 timings. */
    const u8 timing[] = { 0, 0x27, 10, 10, 0x1b, 0x25, 10, 11, 10, 2, 4, 0, 32, 15 };
    struct drm_display_mode mode = { 1468 * 3236 * 120 / 1000, 1440, 1468 };
    struct drm_dsc_config dsc = { 10, 8 };
    struct msm_dsi_host h = { .dev.of_node = "xiaomi,vermeer-n11-42-02-0a",
        .mode = &mode, .dsc = &dsc, .format = MIPI_DSI_FMT_RGB888, .lanes = 4 };

    dsi_calc_pclk(&h, false);
    assert(h.pixel_clk_rate == 197266297 && h.byte_clk_rate * 8 == 1183597776);
    attach(&h);
    assert(h.fixed_link && !memcmp(h.fixed_link->timing, timing, sizeof(timing)));
    dsi_calc_pclk(&h, false);
    assert(h.pixel_clk_rate == 200000000 && h.byte_clk_rate * 8 == 1200000000);
    dsi_calc_pclk(&h, true);
    assert(h.pixel_clk_rate == 197266297 / 2);
    h.cphy_mode = true; attach(&h); assert(!h.fixed_link);
    h.cphy_mode = false;
    h.mode_flags = MIPI_DSI_MODE_VIDEO; attach(&h); assert(!h.fixed_link);
    h.mode_flags = 0;
    h.lanes = 2; attach(&h); assert(!h.fixed_link);
    h.lanes = 4;
    h.format = OTHER; attach(&h); assert(!h.fixed_link);
    h.format = MIPI_DSI_FMT_RGB888;
    h.dsc = NULL; attach(&h); assert(!h.fixed_link);
    h.dsc = &dsc;
    machine = "other"; attach(&h); assert(!h.fixed_link);
    machine = "xiaomi,vermeer";
    h.dev.of_node = "other"; attach(&h); assert(!h.fixed_link);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'n11_link'
            subprocess.run(['cc', '-Wall', '-Werror', '-O2', '-x', 'c', '-',
                            '-o', binary], input=code, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_mi_display_attrs(self):
        panel = (ROOT / 'drivers/gpu/drm/panel/panel-xiaomi-vermeer-n11.c').read_text()
        helper = panel[panel.index('static u32 n11_scale_brightness_clone('):
                       panel.index('static ssize_t brightness_clone_show(')]
        attrs = panel[panel.index('static struct attribute *mi_dsi0_attrs[] = {'):
                      panel.index('ATTRIBUTE_GROUPS(mi_dsi0);')]
        for name in ('brightness_clone', 'max_brightness_clone', 'dynamic_fps'):
            self.assertIn(f'&dev_attr_{name}.attr,', attrs)
        self.assertIn('DEVICE_ATTR_RO(max_brightness_clone);', panel)
        self.assertIn('DEVICE_ATTR_RO(dynamic_fps);', panel)
        self.assertIn('n11_scale_brightness_clone(4095)', panel)
        self.assertIn('sysfs_emit(buf, "%u\\n", READ_ONCE(ctx->refresh_rate));', panel)
        code = r"""
#include <assert.h>
#include <stdint.h>
typedef uint32_t u32;
#define DIV_ROUND_CLOSEST(x, divisor) (((x) + ((divisor) / 2)) / (divisor))
""" + helper + r"""
int main(void)
{
    assert(n11_scale_brightness_clone(0) == 0);
    assert(n11_scale_brightness_clone(2047) == 8191);
    assert(n11_scale_brightness_clone(2048) == 8192);
    assert(n11_scale_brightness_clone(4095) == 16383);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'n11_clone'
            subprocess.run(['cc', '-Wall', '-Werror', '-O2', '-x', 'c', '-',
                            '-o', binary], input=code, text=True, check=True)
            subprocess.run([binary], check=True)
