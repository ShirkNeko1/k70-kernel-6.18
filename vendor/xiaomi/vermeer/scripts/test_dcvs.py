# SPDX-License-Identifier: GPL-2.0-only
"""Run the early board selector on the shipped FDT with host libfdt."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
ASSETS = ROOT / 'vermeer-assets'


class DcvsTest(unittest.TestCase):
    def test_bwmon_platform_names(self):
        soc = ROOT / 'drivers/soc/qcom'
        mainline = (soc / 'icc-bwmon.c').read_text()
        stock = (soc / 'dcvs/bwmon.c').read_text()
        self.assertRegex(mainline, r'\.name\s*=\s*"qcom-bwmon"')
        self.assertRegex(stock, r'\.name\s*=\s*"qcom-dcvs-bwmon"')
        self.assertNotRegex(stock, r'\.name\s*=\s*"qcom-bwmon"')

    def test_board_tree(self):
        blob = subprocess.check_output(['dtc', '-q', '-I', 'dts', '-O', 'dtb',
                                        ASSETS / 'vermeer.dts'])
        self.assertEqual(blob, (ASSETS / 'vermeer.dtb').read_bytes())

    def test_dcvs_selection(self):
        source = (ROOT / 'drivers/platform/xiaomi/vermeer/boot.c').read_text()
        selector = source[source.index('#define DCVS_BUS'):
                          source.index('static void __init vermeer_merge_scm_irq')]
        code = r'''
#include <assert.h>
#include <stdio.h>
#include <libfdt.h>
#define __init
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define IS_ENABLED(a) (a)
typedef uint32_t u32;
static int CONFIG_XIAOMI_VERMEER_DCVS;
static int CONFIG_XIAOMI_VERMEER_BWMON, CONFIG_QCOM_DCVS_FP;
''' + selector + r'''
static unsigned char blob[256*1024] __attribute__((aligned(8)));
static int node(const char *path)
{
	int n = fdt_path_offset(blob, path);
	assert(n >= 0);
	return n;
}
static bool active(const char *path)
{
	const char *s = fdt_getprop(blob, node(path), "status", NULL);
	return !s || !strcmp(s, "okay");
}
static void check_path(const char *group, const char *path)
{
	const fdt32_t *ref = fdt_getprop(blob, node(group), "qcom,sampling-path", NULL);
	assert(ref && fdt_node_offset_by_phandle(blob, fdt32_to_cpu(*ref)) == node(path));
	assert(active(path));
}
int main(int argc, char **argv)
{
	unsigned char abl[1024] __attribute__((aligned(8)));
	assert(argc == 4);
	assert(!fdt_create_empty_tree(abl, sizeof(abl)));
	fdt32_t id[] = { cpu_to_fdt32(0x207), cpu_to_fdt32(atoi(argv[3]) << 16) };
	assert(!fdt_setprop(abl, 0, "qcom,msm-id", id, sizeof(id)));
	CONFIG_XIAOMI_VERMEER_BWMON = atoi(argv[1]);
	CONFIG_QCOM_DCVS_FP = atoi(argv[2]);
	int len;
	assert(fread(blob, 1, sizeof(blob), stdin) > 0);
	assert(!fdt_open_into(blob, blob, sizeof(blob)));
	assert(!vermeer_select_dcvs(blob, abl));
	assert(!active(DCVS_BUS));
	assert(active("/soc/pmu@24091000") && active("/soc/pmu@240b6400"));
	CONFIG_XIAOMI_VERMEER_DCVS = 1;
	assert(!vermeer_select_dcvs(blob, abl));
	assert(active(DCVS_BUS));
	assert(active("/soc/pmu@24091000") == !CONFIG_XIAOMI_VERMEER_BWMON);
	assert(active("/soc/pmu@240b6400") == !CONFIG_XIAOMI_VERMEER_BWMON);
	assert(active(DCVS_BUS "/qcom,bwmon-ddr@24091000") == CONFIG_XIAOMI_VERMEER_BWMON);
	assert(active(DCVS_BUS "/qcom,bwmon-llcc@240b6300") == CONFIG_XIAOMI_VERMEER_BWMON);
	assert(active("/soc/rsc@17a00000/qcom,dcvs-fp") == CONFIG_QCOM_DCVS_FP);
	assert(fdt_getprop(blob, node("/soc/rsc@17a00000"), "qcom,tcs-config", &len));
	assert(len == 8 * sizeof(fdt32_t));
	check_path(DCVS_BUS "/qcom,memlat/ddr", CONFIG_QCOM_DCVS_FP ?
		   DCVS_BUS "/qcom,dcvs/ddr/fp" : DCVS_BUS "/qcom,dcvs/ddr/sp");
	check_path(DCVS_BUS "/qcom,memlat/llcc", CONFIG_QCOM_DCVS_FP ?
		   DCVS_BUS "/qcom,dcvs/llcc/fp" : DCVS_BUS "/qcom,dcvs/llcc/sp");
	check_path(DCVS_BUS "/qcom,memlat/l3", DCVS_BUS "/qcom,dcvs/l3/sp");
	check_path(DCVS_BUS "/qcom,memlat/ddrqos", DCVS_BUS "/qcom,dcvs/ddrqos/sp");
	int n = -1, count = 0;
	while ((n = fdt_node_offset_by_compatible(blob, n, "qcom,memlat-mon")) >= 0) {
		const fdt32_t *cpus = fdt_getprop(blob, n, "qcom,cpulist", &len);
		assert(cpus && len > 0);
		if (atoi(argv[3]) == 1) {
			int a, b;
			const void *map = fdt_getprop(blob, n, "qcom,cpufreq-memfreq-tbl", &a);
			const void *v1 = fdt_getprop(blob, n, "xiaomi,kalama-v1-freq-table", &b);
			assert(map && v1 && a == b && !memcmp(map, v1, a));
		}
		for (int i = 0; i < len / 4; i++) {
			int cpu = fdt_node_offset_by_phandle(blob, fdt32_to_cpu(cpus[i]));
			assert(cpu >= 0 && fdt_parent_offset(blob, cpu) == node("/cpus"));
		}
		count++;
	}
	assert(count == 15);
	return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'select'
            lib = ROOT / 'scripts/dtc/libfdt'
            subprocess.run(['cc', '-Wall', '-Werror', '-I', lib, *[lib / (name + '.c') for name in
                            ('fdt', 'fdt_ro', 'fdt_rw', 'fdt_wip', 'fdt_sw', 'fdt_empty_tree')],
                            '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            for bwmon in ('0', '1'):
                for fast in ('0', '1'):
                    for rev in ('1', '2'):
                        subprocess.run([exe, bwmon, fast, rev], cwd=tmp, check=True,
                                       input=(ASSETS / 'vermeer.dtb').read_bytes())

    def test_fast_slot(self):
        source = (ROOT / 'drivers/soc/qcom/rpmh-rsc.c').read_text()
        start = source.index('int vermeer_rpmh_fast(')
        fast = source[start:source.index('#endif', start)]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
typedef unsigned int u32;
enum { RSC_DRV_STATUS, RSC_DRV_CMD_ENABLE, RSC_DRV_CMD_DATA, RPMH_ACTIVE_ONLY_STATE };
struct device { void *parent; };
struct tcs_cmd { u32 data; };
struct tcs_request { int state, num_cmds; struct tcs_cmd *cmds; };
struct rsc_drv { int vermeer_fast_slot; };
static int busy, init, triggered, writes, locked, irq_disabled;
#define BIT(n) (1U << (n))
#define GENMASK(h, l) (BIT((h)+1) - BIT(l))
#define dev_get_drvdata(p) (p)
#define spin_lock_irqsave(lock, flags) do { flags = 1; locked++; } while (0)
#define spin_unlock_irqrestore(lock, flags) do { locked -= flags; } while (0)
#define readl_poll_timeout_atomic(addr, status, check, delay, timeout) \
	((status = !busy) ? 0 : -ETIMEDOUT)
#define enable_tcs_irq(d, s, on) do { assert(s == 7 && !on); irq_disabled++; } while (0)
#define write_tcs_reg_sync(d, r, s, v) assert(locked && s == 7 && v == 0)
#define __tcs_buffer_write(d, s, i, m) do { assert(irq_disabled && s == 7); init++; } while (0)
#define write_tcs_cmd(d, r, s, i, v) do { assert(locked && s == 7); writes |= BIT(i); } while (0)
#define __tcs_set_trigger(d, s, on) do { assert(locked && s == 7 && on); triggered++; } while (0)
''' + fast + r'''
int main(void)
{
	struct rsc_drv drv = {};
	struct device dev = { &drv };
	struct tcs_cmd cmds[2] = {};
	assert(vermeer_rpmh_fast(&dev, cmds, 0) == -ENODEV);
	drv.vermeer_fast_slot = 7;
	assert(vermeer_rpmh_fast(&dev, cmds, 4) == -ENODEV);
	assert(!vermeer_rpmh_fast(&dev, cmds, 0));
	assert(init == 1 && !triggered && !writes && !locked);
	busy = 1;
	assert(vermeer_rpmh_fast(&dev, cmds, 3) == -ETIMEDOUT);
	assert(!triggered && !writes && !locked);
	busy = 0;
	for (int mask = 1; mask < 4; mask++) {
		writes = 0;
		assert(!vermeer_rpmh_fast(&dev, cmds, mask));
		assert(writes == mask && triggered == mask && !locked);
	}
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'fast'
            subprocess.run(['cc', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True, cwd=tmp)

    def test_cpucp_transfers(self):
        core = ROOT / 'drivers/firmware/arm_scmi'

        def part(name, first, last):
            src = (core / (name + '_vendor.c')).read_text()
            self.assertIn('#include "protocols.h"', src)
            self.assertNotIn('#include "common.h"', src)
            return src[src.index(first):src.index(last)]

        code = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
typedef uint32_t u32;
typedef uint64_t u64;
#define MAX_NUM_CPUS 8
#define MAX_CPUCP_EVT 9
#define num_possible_cpus() 8
#define cpu_to_le32(x) (x)
#define MEMLAT_GET_TIMESTAMP 100
struct buffer { void *buf; size_t len; };
struct scmi_xfer { struct buffer tx, rx; };
struct scmi_protocol_handle;
static uint8_t tx[104], rx[104];
static struct scmi_xfer xfer;
static int result, releases;
static int get(const struct scmi_protocol_handle *ph, u32 id, size_t a, size_t b,
	       struct scmi_xfer **out)
{
	assert(a <= sizeof(tx) && b <= sizeof(rx));
	xfer.tx = (struct buffer){tx, a};
	xfer.rx.buf = rx;
	*out = &xfer;
	return 0;
}
static int send(const struct scmi_protocol_handle *ph, struct scmi_xfer *t)
{
	return result;
}
static void put(const struct scmi_protocol_handle *ph, struct scmi_xfer *t)
{
	releases++;
}
static struct ops {
	typeof(get) *xfer_get_init;
	typeof(send) *do_xfer;
	typeof(put) *xfer_put;
} ops = {get, send, put};
struct scmi_protocol_handle { struct ops *xops; };
''' + part('pmu', 'struct pmu_map_msg', 'static int scmi_send_tunable_pmu') + \
            part('c1dcvs', '#define SCMI_MAX_RX_SIZE', 'static int scmi_send_tunable_c1dcvs') + \
            part('c1dcvs', 'static int scmi_get_tunable_c1dcvs', 'static int scmi_send_thresh') + \
            part('memlat', 'static int scmi_get_timestamp', 'static int scmi_get_freq') + r'''
int main(void)
{
	struct scmi_protocol_handle ph = {&ops};
	uint8_t counters[72];
	for (int i = 0; i < 72; i++) counters[i] = i;
	assert(!scmi_send_pmu_map(&ph, counters, 11));
	assert(xfer.tx.len == 72 && !memcmp(tx, counters, 72));
	u32 words[8] = {};
	u64 stamp = 0;
	memset(rx, 1, sizeof(rx));
	xfer.rx.len = 104;
	assert(scmi_get_tunable_c1dcvs(&ph, words, GET_ENABLE_TRACE) == -EMSGSIZE);
	assert(scmi_get_tunable_c1dcvs(&ph, words, GET_IPC_THRESH) == -EMSGSIZE);
	assert(scmi_get_timestamp(&ph, &stamp) == -EMSGSIZE);
	assert(!words[0] && !stamp);
	xfer.rx.len = 8;
	assert(!scmi_get_timestamp(&ph, &stamp) && stamp);
	assert(!scmi_get_tunable_c1dcvs(&ph, words, GET_IPC_THRESH));
	assert(words[0] && words[1] && !words[2]);
	result = -ETIMEDOUT;
	xfer.rx.len = 4;
	assert(scmi_get_tunable_c1dcvs(&ph, &words[2], GET_ENABLE_TRACE) == result);
	assert(!words[2] && releases == 7);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'protocols'
            subprocess.run(['cc', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True, cwd=tmp)
