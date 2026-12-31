// SPDX-License-Identifier: GPL-2.0-only
/* The stock OS4 tz_log driver reads the RM log descriptor from qcom,tz-log. */
#include <linux/io.h>
#include <linux/libfdt.h>
#include <linux/sizes.h>
#include <linux/slab.h>

#include "../../../virt/gunyah/rsc_mgr.h"
#include "guest_log.h"

#define RM_LOG_HEADER_SIZE 8
#define RM_LOG_SCAN_SIZE SZ_4K

static bool hyp_reserved __ro_after_init;
static bool tz_reserved __ro_after_init;
static bool hyp_log_enabled __ro_after_init;
static u32 log_addr __ro_after_init;
static u32 log_size __ro_after_init;
static const char *log_status __ro_after_init = "absent";

static bool __init reserved_region(const void *tree, const char *path, u32 addr, u32 size)
{
	const fdt32_t *reg;
	int node = fdt_path_offset(tree, path);
	int len;

	if (node < 0 || !fdt_getprop(tree, node, "no-map", NULL))
		return false;
	reg = fdt_getprop(tree, node, "reg", &len);
	return reg && len == 4 * sizeof(*reg) && !reg[0] && !reg[2] &&
	       fdt32_to_cpu(reg[1]) == addr && fdt32_to_cpu(reg[3]) == size;
}

/* OS4 tz_log_dlkm reads two IMEM words for the separate hypervisor log. */
#define TZ_LOG_BASE	0x146aa720
#define HYP_LOG_ADDR	0x410
#define HYP_LOG_SIZE	0x414

static bool __init hyp_descriptor(const void *tree, int node)
{
	const fdt32_t *reg, *addr, *size;
	int len, alen, slen;

	if (!fdt_getprop(tree, node, "qcom,hyplog-enabled", NULL) ||
	    node != fdt_path_offset(tree, "/soc/tz-log@146AA720"))
		return false;
	reg = fdt_getprop(tree, node, "reg", &len);
	addr = fdt_getprop(tree, node, "hyplog-address-offset", &alen);
	size = fdt_getprop(tree, node, "hyplog-size-offset", &slen);
	return reg && len == 8 && fdt32_to_cpu(reg[0]) == TZ_LOG_BASE &&
	       fdt32_to_cpu(reg[1]) == 0x3000 &&
	       addr && alen == 4 && fdt32_to_cpu(*addr) == HYP_LOG_ADDR &&
	       size && slen == 4 && fdt32_to_cpu(*size) == HYP_LOG_SIZE;
}

void __init vermeer_guest_log_init(const void *abl, const void *target)
{
	const fdt32_t *addr, *size;
	int node, alen, slen;
	u32 start, bytes;

	hyp_reserved = reserved_region(abl, "/reserved-memory/gunyah_hyp_region@80000000",
				       0x80000000, 0xa00000) &&
		       reserved_region(target, "/reserved-memory/hyp-region@80000000",
				       0x80000000, 0xa00000);
	tz_reserved = reserved_region(abl, "/reserved-memory/tz_stat_region@82700000",
				      0x82700000, 0x100000) &&
		      reserved_region(target, "/reserved-memory/tz-stat-region@82700000",
				      0x82700000, 0x100000);
	node = fdt_node_offset_by_compatible(abl, -1, "qcom,tz-log");
	if (node < 0)
		return;
	if (fdt_getprop(abl, node, "status", NULL) &&
	    fdt_stringlist_search(abl, node, "status", "okay") != 0) {
		log_status = "invalid";
		return;
	}
	hyp_log_enabled = hyp_descriptor(abl, node);
	addr = fdt_getprop(abl, node, "rmlog-address", &alen);
	size = fdt_getprop(abl, node, "rmlog-size", &slen);
	if (!addr && !size)
		return;
	log_status = "invalid";
	if (!addr || !size || alen != sizeof(*addr) || slen != sizeof(*size))
		return;
	start = fdt32_to_cpu(*addr);
	bytes = fdt32_to_cpu(*size);
	if (!IS_ALIGNED(start, SZ_4K) || bytes <= RM_LOG_HEADER_SIZE || bytes > SZ_256K)
		return;
	log_status = "outside";
	if (start < 0x80000000 || start > 0x80a00000 - bytes ||
	    !hyp_reserved)
		return;
	log_addr = start;
	log_size = bytes;
}

/* The fixed guest has one worker and a single authentication attempt. */
static void __iomem *log;
static u32 initial_length;

void vermeer_guest_log_begin(void)
{
	if (!log_size)
		return;
	log = ioremap(log_addr, log_size);
	if (log)
		initial_length = readl(log + sizeof(u32));
}

/* Only return fixed categories. Firmware messages can include addresses. */
static void terminate_log(char *buf, u32 len)
{
	u32 i;

	for (i = 0; i < len; i++)
		if (!buf[i])
			buf[i] = ' ';
	buf[len] = 0;
}

static const char *classify_log(char *buf, u32 len)
{
	terminate_log(buf, len);
	if (strstr(buf, "pil_auth failed"))
		return "pil";
	if (strstr(buf, "VM_AUTH_IMAGE:") && strstr(buf, "truncated, length"))
		return "request";
	if (strstr(buf, "image memparcel") || strstr(buf, "memparcel phys address"))
		return "parcel";
	if (strstr(buf, "Error: phdr") || strstr(buf, "unexpected value in PIL image ehdr") ||
	    strstr(buf, "overlaps image area") || strstr(buf, "no or invalid segments"))
		return "elf";
	if (strstr(buf, "dtb segment") || strstr(buf, "DTB segment") ||
	    strstr(buf, "select dtb") || strstr(buf, "invalid dtb header"))
		return "dtb";
	if (strstr(buf, "failed to map PIL image"))
		return "map";
	return "other";
}

const char *vermeer_guest_log_end(void)
{
	const char *status = "header";
	u32 length, start, count;
	char *buf;

	if (!log)
		return log_size ? "unmapped" : log_status;

	/* The second word is the readable payload length in the stock driver. */
	length = readl(log + sizeof(u32));
	if (length > log_size - RM_LOG_HEADER_SIZE ||
	    initial_length > log_size - RM_LOG_HEADER_SIZE)
		goto out;

	status = "quiet";
	if (length <= initial_length)
		goto out;
	count = min_t(u32, length - initial_length, RM_LOG_SCAN_SIZE);
	start = length - count;
	status = "nomem";
	buf = kmalloc(count + 1, GFP_KERNEL);
	if (!buf)
		goto out;
	memcpy_fromio(buf, log + RM_LOG_HEADER_SIZE + start, count);
	status = readl(log + sizeof(u32)) == length ? classify_log(buf, count) : "busy";
	kfree_sensitive(buf);
out:
	iounmap(log);
	log = NULL;
	return status;
}

/* GET_LOG uses the ACK circular buffer, unlike the boot DT's linear log.
 * Keep only a category from the last matching authentication attempt.
 */
static const char *classify_ring(char *buf, u32 len)
{
	char *last = NULL, *p, *vm;

	terminate_log(buf, len);
	p = buf;
	while ((p = strstr(p, "VM_AUTH_IMAGE: from:"))) {
		last = p;
		p++;
	}
	if (!last)
		return "unrelated";
	vm = strstr(last, " vmid:50");
	if (!vm || vm - last > 40 || (vm[8] >= '0' && vm[8] <= '9'))
		return "unrelated";
	return classify_log(last, len - (last - buf));
}

static void copy_ring_tail(char *buf, void __iomem *ring, u32 capacity, u32 end, u32 count)
{
	u32 tail;

	tail = min_t(u32, count, end);
	if (count > tail)
		memcpy_fromio(buf, ring + capacity - (count - tail), count - tail);
	if (tail)
		memcpy_fromio(buf + count - tail, ring + end - tail, tail);
}

const char *vermeer_guest_log_query(struct gunyah_rm *rm)
{
	const char *status = "header";
	u32 index, size, count;
	void __iomem *base, *ring;
	u64 addr, bytes;
	char *buf;
	int ret;

	if (!hyp_reserved)
		return "outside";
	ret = gunyah_rm_get_log(rm, 0, &addr, &bytes);
	if (ret == -EOPNOTSUPP)
		return "unsupported";
	if (ret == -ETIMEDOUT)
		return "timeout";
	if (ret)
		return ret == -EPROTO ? "invalid" : "error";
	if (!IS_ALIGNED(addr, SZ_4K) || bytes <= RM_LOG_HEADER_SIZE ||
	    bytes > SZ_256K || addr < 0x80000000 || addr > 0x80a00000 - bytes)
		return "outside";

	base = ioremap(addr, bytes);
	if (!base)
		return "unmapped";
	index = readl(base);
	size = readl(base + sizeof(u32));
	if (!size || size > bytes - RM_LOG_HEADER_SIZE || index >= size)
		goto out;
	count = min_t(u32, size, RM_LOG_SCAN_SIZE);
	buf = kmalloc(count + 1, GFP_KERNEL);
	if (!buf) {
		status = "nomem";
		goto out;
	}
	ring = base + RM_LOG_HEADER_SIZE;
	copy_ring_tail(buf, ring, size, index, count);
	if (index != readl(base) || size != readl(base + sizeof(u32)))
		status = "busy";
	else
		status = classify_ring(buf, count);
	kfree_sensitive(buf);
out:
	iounmap(base);
	return status;
}

/*
 * OS4 hyp_log uses a 32-bit ring offset at +8 followed by a pair of
 * little-endian 16-bit fields (wrap count, write offset). Sample only
 * bytes appended during VM_AUTH_IMAGE. Other PIL clients may log too.
 */
static void __iomem *hyp_base;
static u32 ring_offset, ring_size, initial_pos;
static const char *hyp_status = "absent";

void vermeer_hyp_log_begin(void)
{
	void __iomem *desc;
	u32 addr, bytes;

	if (!hyp_log_enabled || (!tz_reserved && !hyp_reserved))
		return;
	hyp_status = "unmapped";
	desc = ioremap(TZ_LOG_BASE + HYP_LOG_ADDR, 8);
	if (!desc)
		return;
	addr = readl(desc);
	bytes = readl(desc + (HYP_LOG_SIZE - HYP_LOG_ADDR));
	iounmap(desc);
	if (!IS_ALIGNED(addr, sizeof(u32)) || bytes <= 16 || bytes > SZ_256K ||
	    !((tz_reserved && addr >= 0x82700000 && addr <= 0x82800000 - bytes) ||
	      (hyp_reserved && addr >= 0x80000000 && addr <= 0x80a00000 - bytes))) {
		hyp_status = "outside";
		return;
	}
	hyp_base = ioremap(addr, bytes);
	if (!hyp_base)
		return;
	ring_offset = readl(hyp_base + 8);
	initial_pos = readl(hyp_base + 12);
	ring_size = bytes - ring_offset;
	if (ring_offset < 16 || ring_offset >= bytes || ring_size > 0x10000 ||
	    (initial_pos >> 16) >= ring_size) {
		iounmap(hyp_base);
		hyp_base = NULL;
		hyp_status = "header";
	}
}

static const char *classify_hyp(char *buf, u32 len)
{
	terminate_log(buf, len);
	if (strstr(buf, "bridge create metadata_phys failed"))
		return "metadata_bridge";
	if (strstr(buf, "bridge create image_phys failed"))
		return "image_bridge";
	if (strstr(buf, "failed to map pil segment"))
		return "segment_map";
	if (strstr(buf, "No DT_TABLE_MAGIC/DTB_MAGIC segment"))
		return "dtb";
	if (strstr(buf, "TZ_PIL_AUTH_RESET_ID:"))
		return "pil_auth";
	if (strstr(buf, "TZ_PIL_INIT_ID:"))
		return "pil_init";
	if (strstr(buf, "hyp_pil_auth_id"))
		return "pil";
	return "other";
}

const char *vermeer_hyp_log_end(void)
{
	const char *status = "busy";
	u32 pos, wraps, start, end, count;
	void __iomem *ring;
	char *buf;

	if (!hyp_base)
		return hyp_status;
	pos = readl(hyp_base + 12);
	start = initial_pos >> 16;
	end = pos >> 16;
	wraps = (pos - initial_pos) & 0xffff;
	if (end >= ring_size || wraps > 1 || (wraps ? end > start : end < start))
		goto out;
	count = min_t(u32, wraps * ring_size + end - start, RM_LOG_SCAN_SIZE);
	if (!count) {
		status = "quiet";
		goto out;
	}
	buf = kmalloc(count + 1, GFP_KERNEL);
	if (!buf) {
		status = "nomem";
		goto out;
	}
	ring = hyp_base + ring_offset;
	copy_ring_tail(buf, ring, ring_size, end, count);
	if (readl(hyp_base + 12) == pos && readl(hyp_base + 8) == ring_offset)
		status = classify_hyp(buf, count);
	kfree_sensitive(buf);
out:
	iounmap(hyp_base);
	hyp_base = NULL;
	return status;
}
