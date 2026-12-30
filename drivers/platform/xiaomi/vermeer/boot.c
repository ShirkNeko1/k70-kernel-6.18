// SPDX-License-Identifier: GPL-2.0-only
#include <linux/cache.h>
#include <linux/ctype.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/libfdt.h>
#include <asm/memory.h>
#include <asm/setup.h>

#include "guest_log.h"

#ifdef CONFIG_XIAOMI_VERMEER_VENDOR_BOOT
/* The selected FDT must outlive init memory. */
static u8 vermeer_ufs_fdt[SZ_256K] __aligned(8);
#else
asm(".pushsection .data..ro_after_init,\"aw\"\n"
    ".balign 8\n"
    ".global vermeer_ufs_fdt\n"
    "vermeer_ufs_fdt:\n"
    ".incbin \"vermeer-assets/vermeer.dtb\"\n"
    ".space 16384\n"
    "vermeer_ufs_fdt_end:\n"
    ".popsection\n");
extern char vermeer_ufs_fdt[], vermeer_ufs_fdt_end[];
#endif

static bool __init vermeer_abl_performance_governor(const char *arg, size_t len)
{
	static const char param[] __initconst = "cpufreq.default_governor=";
	size_t key_len = sizeof(param) - 1;

	if (len >= 2 && arg[0] == '"' && arg[len - 1] == '"') {
		arg++;
		len -= 2;
	}
	if (len <= key_len || !parameqn(arg, param, key_len))
		return false;
	arg += key_len;
	len -= key_len;
	if (len >= 2 && arg[0] == '"' && arg[len - 1] == '"') {
		arg++;
		len -= 2;
	}
	return len == sizeof("performance") - 1 && !memcmp(arg, "performance", len);
}

/*
 * The stock kernel supplied by Vermeer's firmware uses a different DMA
 * layout. Keep low memory and bounce buffering available to this kernel:
 * Qualcomm SCM and remoteproc use 32-bit DMA addresses.
 */
static void __init vermeer_filter_bootargs(char *args)
{
	static const char loglevel[] __initconst = "loglevel=";
	unsigned int filtered = 0, kasan_filtered = 0, loglevel_filtered = 0;
	bool governor_filtered = false;

	while (*args) {
		char *start;
		bool quoted = false;
		size_t len;

		while (isspace(*args))
			args++;
		start = args;
		while (*args && (quoted || !isspace(*args))) {
			if (*args == '"')
				quoted = !quoted;
			args++;
		}
		len = args - start;
		if (len == 2 && !memcmp(start, "--", 2))
			break;
		if ((len == sizeof("disable_dma32=on") - 1 &&
		     (!memcmp(start, "disable_dma32=on", len) ||
		      !memcmp(start, "disable-dma32=on", len))) ||
		    (len == sizeof("swiotlb=noforce") - 1 &&
		     !memcmp(start, "swiotlb=noforce", len))) {
			memset(start, ' ', len);
			filtered++;
		} else if (IS_ENABLED(CONFIG_CPU_FREQ_DEFAULT_GOV_WALT) &&
			   vermeer_abl_performance_governor(start, len)) {
			/* Use the configured governor in place of ABL's stock default. */
			memset(start, ' ', len);
			governor_filtered = true;
		} else if (len >= sizeof("kasan=") - 1 &&
			   (!memcmp(start, "kasan=", sizeof("kasan=") - 1) ||
			    !memcmp(start, "kasan.", sizeof("kasan.") - 1))) {
			/*
			 * ABL appends kasan=off after CONFIG_CMDLINE, which would
			 * override VERMEER_KASAN=1. The built-in command line is the
			 * single source of truth for KASAN state and mode.
			 */
			memset(start, ' ', len);
			kasan_filtered++;
		} else if (len >= sizeof(loglevel) - 1 &&
			   parameqn(start, loglevel, sizeof(loglevel) - 1)) {
			/*
			 * ABL passes loglevel=6. Writing every normal log line to
			 * the synchronous 115200 ttyMSM0 console blocks resume and
			 * display commits after wake. Keep the UART for panic/oops
			 * output (panic raises console_verbose()) while using the
			 * critical-only default during normal operation.
			 */
			memset(start, ' ', len);
			loglevel_filtered++;
		}
	}

	if (filtered)
		pr_info("Vermeer: ignored %u incompatible ABL DMA boot arguments\n",
			filtered);
	if (governor_filtered)
		pr_info("Vermeer: ignored ABL performance governor override\n");
	if (kasan_filtered)
		pr_info("Vermeer: ignored %u ABL KASAN boot arguments\n",
			kasan_filtered);
	if (loglevel_filtered)
		pr_info("Vermeer: ignored %u ABL console loglevel arguments\n",
			 loglevel_filtered);
}

#define DCVS_BUS "/soc/vermeer-dcvs"

/* Keep an older DTB usable and never expose both owners of either monitor. */
static int __init vermeer_select_dcvs(void *fdt, const void *abl)
{
	static const struct {
		const char *path;
		bool enable;
	} monitors[] = {
		{ "/soc/pmu@24091000", false },
		{ "/soc/pmu@240b6400", false },
		{ DCVS_BUS "/qcom,bwmon-ddr@24091000", true },
		{ DCVS_BUS "/qcom,bwmon-llcc@240b6300", true },
	};
	static const char * const paths[] = {
		DCVS_BUS "/qcom,dcvs/ddr/fp", DCVS_BUS "/qcom,dcvs/llcc/fp",
	};
	static const char * const groups[] = {
		DCVS_BUS "/qcom,memlat/ddr", DCVS_BUS "/qcom,memlat/llcc",
	};
	const fdt32_t *id;
	int node, ret, i, len;
	u32 phandle;

	if (!IS_ENABLED(CONFIG_XIAOMI_VERMEER_DCVS) ||
	    fdt_path_offset(fdt, DCVS_BUS) < 0)
		return 0;

	/* ABL selects a single Kalama revision. Only the monitor maps differ. */
	id = fdt_getprop(abl, 0, "qcom,msm-id", &len);
	if (id && len == 2 * sizeof(*id) && fdt32_to_cpu(id[1]) == 0x10000 &&
	    (fdt32_to_cpu(id[0]) == 0x207 || fdt32_to_cpu(id[0]) == 0x218)) {
		int mon = -1;

		while ((mon = fdt_node_offset_by_compatible(fdt, mon, "qcom,memlat-mon")) >= 0) {
			const fdt32_t *map;
			fdt32_t tmp[32];

			map = fdt_getprop(fdt, mon, "xiaomi,kalama-v1-freq-table", &len);
			if (!map || len <= 0 || len > sizeof(tmp) || len % 8)
				return -FDT_ERR_BADVALUE;
			/* Resizing a property may relocate the original map. */
			memcpy(tmp, map, len);
			ret = fdt_setprop(fdt, mon, "qcom,cpufreq-memfreq-tbl", tmp, len);
			if (ret)
				return ret;
		}
	}

	if (IS_ENABLED(CONFIG_XIAOMI_VERMEER_BWMON)) {
		for (i = 0; i < ARRAY_SIZE(monitors); i++) {
			node = fdt_path_offset(fdt, monitors[i].path);
			ret = fdt_setprop_string(fdt, node, "status",
						 monitors[i].enable ? "okay" : "disabled");
			if (ret)
				return ret;
		}
	}

	if (IS_ENABLED(CONFIG_QCOM_DCVS_FP)) {
		node = fdt_path_offset(fdt, "/soc/rsc@17a00000/qcom,dcvs-fp");
		ret = fdt_setprop_string(fdt, node, "status", "okay");
		if (ret)
			return ret;
		for (i = 0; i < ARRAY_SIZE(paths); i++) {
			node = fdt_path_offset(fdt, paths[i]);
			phandle = fdt_get_phandle(fdt, node);
			if (!phandle)
				return -FDT_ERR_BADPHANDLE;
			ret = fdt_setprop_string(fdt, node, "status", "okay");
			if (ret)
				return ret;
			node = fdt_path_offset(fdt, groups[i]);
			ret = fdt_setprop_u32(fdt, node, "qcom,sampling-path", phandle);
			if (ret)
				return ret;
		}
	}

	return fdt_setprop_string(fdt, fdt_path_offset(fdt, DCVS_BUS), "status", "okay");
}

static void __init vermeer_merge_scm_irq(void *target, const void *abl);

/* ABL assigns queue capabilities and IRQs at boot. Never transplant handles
 * to nodes in the outer tree, or use fixed capabilities from another boot.
 */

static void __init vermeer_merge_rm(void *target, const void *abl)
{
	const fdt32_t *reg, *ints;
	fdt32_t irq[8] = {};
	const char *status;
	int src, hyp, rm, len, stride, i;
	bool legacy;

	src = fdt_node_offset_by_compatible(abl, -1, "qcom,resource-manager-1-0");
	legacy = src >= 0;
	if (!legacy)
		src = fdt_node_offset_by_compatible(abl, -1, "gunyah-resource-manager");
	if (src < 0 || fdt_path_offset(target, "/hypervisor") >= 0)
		return;
	status = fdt_getprop(abl, src, "status", &len);
	if (status && !((len == 5 && !memcmp(status, "okay", 5)) ||
			(len == 3 && !memcmp(status, "ok", 3))))
		return;
	if (legacy && !fdt_getprop(abl, src, "qcom,is-full-duplex", NULL) &&
	    !(fdt_getprop(abl, src, "qcom,is-sender", NULL) &&
	      fdt_getprop(abl, src, "qcom,is-receiver", NULL)))
		return;
	reg = fdt_getprop(abl, src, "reg", &len);
	if (!reg || len != 16 || !memcmp(reg, reg + 2, 8))
		return;
	ints = fdt_getprop(abl, src, "interrupts", &len);
	if (!ints || (len != 24 && len != 32))
		return;
	stride = len / 8;
	for (i = 0; i < 2; i++) {
		const fdt32_t *spi = ints + i * stride;

		if (spi[0] || fdt32_to_cpu(spi[1]) >= 988 ||
		    (fdt32_to_cpu(spi[2]) != 1 && fdt32_to_cpu(spi[2]) != 4) ||
		    (stride == 4 && spi[3]))
			return;
		memcpy(irq + i * 4, spi, 3 * sizeof(*spi));
	}
	if (irq[1] == irq[5])
		return;

	/* The inner SM8550 tree inherits a four-cell GIC from the root. */
	hyp = fdt_add_subnode(target, 0, "hypervisor");
	if (hyp < 0)
		return;
	if (fdt_setprop_u32(target, hyp, "#address-cells", 2) ||
	    fdt_setprop_u32(target, hyp, "#size-cells", 0))
		goto undo;
	rm = fdt_add_subnode(target, hyp, "resource-manager");
	if (rm < 0 || fdt_setprop(target, rm, "reg", reg, 16) ||
	    fdt_setprop(target, rm, "interrupts", irq, sizeof(irq)) ||
	    fdt_setprop_empty(target, rm, "xiaomi,vermeer-legacy-rm") ||
	    fdt_setprop_string(target, rm, "compatible", "gunyah-resource-manager"))
		goto undo;
	return;
undo:
	fdt_del_node(target, hyp);
}

static int __init vermeer_merge_boot_params(void *target, int capacity, const void *abl)
{
	static const char * const properties[] __initconst = {
		"bootargs", "linux,initrd-start", "linux,initrd-end",
		"rng-seed", "kaslr-seed", "linux,usable-memory-range",
	};
	int source, chosen, count, ret;
	u64 base, size;
	int bootargs_len;
	char *bootargs;

	source = fdt_path_offset(abl, "/chosen");
	if (source < 0)
		return source;

	ret = fdt_open_into(target, target, capacity);
	if (ret)
		return ret;
	chosen = fdt_path_offset(target, "/chosen");
	if (chosen == -FDT_ERR_NOTFOUND)
		chosen = fdt_add_subnode(target, 0, "chosen");
	if (chosen < 0)
		return chosen;

	/* ABL supplies the selected slot, initrd and Android bootconfig. */
	for (size_t i = 0; i < ARRAY_SIZE(properties); i++) {
		const void *property;
		int len;

		property = fdt_getprop(abl, source, properties[i], &len);
		if (!property) {
			if (len == -FDT_ERR_NOTFOUND)
				continue;
			return len;
		}
		ret = fdt_setprop(target, chosen, properties[i], property, len);
		if (ret)
			return ret;
	}

	bootargs = fdt_getprop_w(target, chosen, "bootargs", &bootargs_len);
	if (bootargs) {
		if (bootargs_len <= 0 || bootargs[bootargs_len - 1])
			return -FDT_ERR_BADVALUE;
		vermeer_filter_bootargs(bootargs);
	}

	count = fdt_num_mem_rsv(abl);
	if (count < 0)
		return count;
	for (int i = 0; i < count; i++) {
		ret = fdt_get_mem_rsv(abl, i, &base, &size);
		if (ret)
			return ret;
		ret = fdt_add_mem_rsv(target, base, size);
		if (ret)
			return ret;
	}

	vermeer_merge_scm_irq(target, abl);
	if (IS_BUILTIN(CONFIG_GUNYAH))
		vermeer_merge_rm(target, abl);
	ret = vermeer_select_dcvs(target, abl);
	return ret ?: fdt_pack(target);
}

/*
 * ABL patches the SCM WAITQ interrupt into /firmware/qcom_scm in its own DTB.
 * Our embedded board DTB names the node /firmware/scm and omits interrupts, so
 * carry the validated GIC specifier over before switching the kernel to it.
 * Keep outside the vermeer_merge_rm..vermeer_merge_boot_params unit-test slice.
 */
static void __init vermeer_merge_scm_irq(void *target, const void *abl)
{
	const fdt32_t *ints;
	fdt32_t irq_prop[4];
	u32 spi, flags;
	int src, dst, len;

	src = fdt_path_offset(abl, "/firmware/qcom_scm");
	if (src < 0)
		src = fdt_node_offset_by_compatible(abl, -1, "qcom,scm");
	if (src < 0) {
		pr_warn("Vermeer: SCM node missing in ABL DT (%d), no IRQ copy\n", src);
		return;
	}
	ints = fdt_getprop(abl, src, "interrupts", &len);
	/* ABL writes standard 3-cell GIC <type spi flags>, while board GIC DT uses
	 * #interrupt-cells = <4> with a trailing zero cell ignored by gic-v3 driver.
	 */
	if (!ints || len < 12) {
		pr_warn("Vermeer: ABL SCM node has invalid interrupts length (len=%d)\n",
			len);
		return;
	}
	if (fdt32_to_cpu(ints[0]) != 0) {
		pr_warn("Vermeer: ABL SCM interrupts not GIC_SPI: %u\n",
			fdt32_to_cpu(ints[0]));
		return;
	}
	spi = fdt32_to_cpu(ints[1]);
	flags = fdt32_to_cpu(ints[2]);
	if (spi >= 1020 || (flags != 1 && flags != 4)) {
		pr_warn("Vermeer: ABL SCM interrupts out of range spi=%u flags=%u\n",
			spi, flags);
		return;
	}
	irq_prop[0] = cpu_to_fdt32(0);
	irq_prop[1] = cpu_to_fdt32(spi);
	irq_prop[2] = cpu_to_fdt32(flags);
	irq_prop[3] = cpu_to_fdt32(0);

	dst = fdt_path_offset(target, "/firmware/scm");
	if (dst < 0)
		dst = fdt_path_offset(target, "/firmware/qcom_scm");
	if (dst < 0)
		dst = fdt_node_offset_by_compatible(target, -1, "qcom,scm");
	if (dst < 0 || fdt_setprop(target, dst, "interrupts", irq_prop, sizeof(irq_prop))) {
		pr_warn("Vermeer: failed to set SCM interrupts on board DT\n");
		return;
	}
	pr_info("Vermeer: copied ABL SCM WAITQ GIC SPI %u flags %u into board DT\n",
		spi, flags);
}

static bool __init vermeer_select_ufs_fdt(const void *abl)
{
	int ret;
#ifdef CONFIG_XIAOMI_VERMEER_VENDOR_BOOT
	const int capacity = sizeof(vermeer_ufs_fdt);
	const void *dtb;
	int len;
#else
	int capacity = (unsigned long)vermeer_ufs_fdt_end - (unsigned long)vermeer_ufs_fdt;
#endif

	if (!abl || fdt_check_header(abl))
		return false;
#ifdef CONFIG_XIAOMI_VERMEER_VENDOR_BOOT
	/* ABL selects and applies stock DTBOs to the outer board tree. */
	dtb = fdt_getprop(abl, 0, "xiaomi,vermeer-kernel-dtb", &len);
	if (!dtb || len < (int)sizeof(struct fdt_header) || len > capacity - SZ_16K)
		return false;
	memcpy(vermeer_ufs_fdt, dtb, len);
	if (fdt_totalsize(vermeer_ufs_fdt) != len)
		return false;
#endif
	if (fdt_check_header(vermeer_ufs_fdt) ||
	    fdt_node_check_compatible(vermeer_ufs_fdt, 0, "xiaomi,vermeer"))
		return false;

	ret = vermeer_merge_boot_params(vermeer_ufs_fdt, capacity, abl);
	if (ret)
		pr_warn("Vermeer: cannot preserve ABL boot parameters (%d)\n", ret);
	return !ret;
}

bool __init arm64_override_fdt(void **virt, phys_addr_t *phys)
{
	if (!vermeer_select_ufs_fdt(*virt)) {
		pr_warn("Vermeer: board DTB rejected, using ABL DTB\n");
		return false;
	}

	vermeer_guest_log_init(*virt, vermeer_ufs_fdt);
	*virt = vermeer_ufs_fdt;
	*phys = __pa_symbol(vermeer_ufs_fdt);
	pr_info("Vermeer: using Vermeer board DTB\n");
	return true;
}
