// SPDX-License-Identifier: GPL-2.0-only
/* Vermeer Adreno secure stream. Never attach the ordinary GPU or LPAC here. */
#include <linux/capability.h>
#include <linux/completion.h>
#include <linux/debugfs.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/dma-mapping.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/highmem.h>
#include <linux/io-pgtable.h>
#include <linux/iommu.h>
#include <linux/mm.h>
#include <linux/moduleparam.h>
#include <linux/platform_device.h>
#include <linux/vermeer_display.h>
#include <linux/vermeer_gpu.h>

#define VMID_HLOS	3
#define VMID_CP_PIXEL	10
#define SECURE_START	(SZ_4G - SZ_256M)
#define SECURE_END	(SZ_4G - 1)

/*
 * Reserve the root, intermediate tables, scratch and optional record leaves.
 * These pages remain shared with CP_PIXEL for the lifetime of the board.
 * Never return them to the buddy allocator or retain a domain pointer.
 */
static DEFINE_MUTEX(reserve_lock);
static DEFINE_SPINLOCK(pt_lock);
static struct page *pt_pages[24];
static unsigned int pt_free;
static unsigned int pt_total;
static bool submit;

static void secure_pt_free(void *cookie, void *addr, size_t size)
{
	unsigned long flags;

	spin_lock_irqsave(&pt_lock, flags);
	pt_pages[pt_free++] = virt_to_page(addr);
	spin_unlock_irqrestore(&pt_lock, flags);
}

static void *secure_pt_alloc(void *cookie, size_t size, gfp_t gfp)
{
	struct page *page = NULL;
	unsigned long flags;

	if (size > PAGE_SIZE)
		return NULL;
	spin_lock_irqsave(&pt_lock, flags);
	if (pt_free)
		page = pt_pages[--pt_free];
	spin_unlock_irqrestore(&pt_lock, flags);
	if (!page)
		return NULL;

	clear_highpage(page);
	return page_address(page);
}

static int prepare_pt_pages(void)
{
	const struct qcom_scm_vmperm owners[] = {
		{ .vmid = VMID_HLOS, .perm = QCOM_SCM_PERM_RW },
		{ .vmid = VMID_CP_PIXEL, .perm = QCOM_SCM_PERM_READ },
	};

	guard(mutex)(&reserve_lock);
	while (pt_total < (submit ? ARRAY_SIZE(pt_pages) : 8)) {
		struct page *page = alloc_page(GFP_KERNEL | __GFP_ZERO);
		u64 src = BIT_ULL(VMID_HLOS);
		int ret;

		if (!page)
			return -ENOMEM;
		ret = qcom_scm_assign_mem(page_to_phys(page), PAGE_SIZE, &src,
					  owners, ARRAY_SIZE(owners));
		if (ret) {
			__free_page(page);
			return ret;
		}
		secure_pt_free(NULL, page_address(page), PAGE_SIZE);
		pt_total++;
	}
	return 0;
}

int vermeer_gpu_secure_init(struct device *dev, struct io_pgtable_cfg *cfg,
			    struct iommu_domain *domain, int cbndx)
{
	struct iommu_fwspec *spec = dev_iommu_fwspec_get(dev);
	struct device_node *np = cfg->iommu_dev->of_node;
	u32 vmid;
	int ret;

	if (!spec || spec->num_ids != 1 || spec->ids[0] != 2 || cbndx <= 0 ||
	    !of_device_is_compatible(np, "qcom,adreno-smmu") ||
	    !of_device_is_compatible(np, "qcom,sm8550-smmu-500") ||
	    of_property_read_u32(dev->of_node, "qcom,iommu-vmid", &vmid) ||
	    vmid != VMID_CP_PIXEL || cfg->alloc || cfg->free ||
	    (cfg->quirks & IO_PGTABLE_QUIRK_ARM_TTBR1) ||
	    domain->geometry.aperture_start > SECURE_START ||
	    domain->geometry.aperture_end < SECURE_END)
		return -EINVAL;
	if (!qcom_scm_is_available())
		return -EPROBE_DEFER;
	ret = prepare_pt_pages();
	if (ret)
		return dev_err_probe(dev, ret, "CP_PIXEL page table assignment failed\n");

	/* Use only the 32-bit part of KGSL's secure VA window, below TTBR0 VMs. */
	domain->geometry.aperture_start = SECURE_START;
	domain->geometry.aperture_end = SECURE_END;
	cfg->alloc = secure_pt_alloc;
	cfg->free = secure_pt_free;
	dev_info(dev, "SID 2 CP_PIXEL page tables configured on CB%d\n", cbndx);
	return 0;
}

static int check_member(struct device *member, void *data)
{
	return member == data ? 0 : -EBUSY;
}

struct pixel_mapping {
	struct iommu_domain *domain;
	struct dma_buf_attachment *attach;
	struct sg_table *sgt;
};

static int release_pixel_mapping(struct pixel_mapping *mapping)
{
	struct dma_buf_attachment *attach = mapping->attach;
	struct iommu_domain *domain = iommu_get_domain_for_dev(attach->dev);
	struct dma_buf *buf = attach->dmabuf;
	dma_addr_t addr = sg_dma_address(mapping->sgt->sgl);

	dma_buf_unmap_attachment_unlocked(attach, mapping->sgt, DMA_BIDIRECTIONAL);
	if (domain != mapping->domain || iommu_iova_to_phys(domain, addr)) {
		/* An outstanding translation must never reach a recycled page. */
		dev_err(attach->dev, "SID 2 stale mapping, quarantining page\n");
		return -EIO;
	}
	dma_buf_detach(buf, attach);
	dma_buf_put(buf);
	*mapping = (struct pixel_mapping){};
	return 0;
}

static int map_pixel_page(struct device *dev, struct iommu_domain *domain,
			  struct pixel_mapping *mapping)
{
	struct dma_buf_attachment *attach;
	struct dma_buf *buf;
	struct dma_heap *heap;
	struct sg_table *sgt;
	phys_addr_t phys;
	dma_addr_t addr;
	int ret;

	heap = dma_heap_find("qcom,secure-pixel");
	if (!heap)
		return -EPROBE_DEFER;
	buf = dma_heap_buffer_alloc(heap, PAGE_SIZE, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	phys = k70_dmabuf_secure_phys(buf);
	if (!phys || k70_dmabuf_is_secure_cam(buf)) {
		ret = -EPERM;
		goto put;
	}
	attach = dma_buf_attach(buf, dev);
	if (IS_ERR(attach)) {
		ret = PTR_ERR(attach);
		goto put;
	}
	sgt = dma_buf_map_attachment_unlocked(attach, DMA_BIDIRECTIONAL);
	if (IS_ERR(sgt)) {
		ret = PTR_ERR(sgt);
		goto detach;
	}
	addr = sg_dma_address(sgt->sgl);
	ret = 0;
	if (sgt->nents != 1 || sg_dma_len(sgt->sgl) != PAGE_SIZE ||
	    !IS_ALIGNED(addr, PAGE_SIZE) || addr < SECURE_START || addr > SECURE_END ||
	    iommu_iova_to_phys(domain, addr) != phys)
		ret = -EIO;
	mapping->domain = domain;
	mapping->attach = attach;
	mapping->sgt = sgt;
	if (ret)
		release_pixel_mapping(mapping);
	return ret;
detach:
	dma_buf_detach(buf, attach);
put:
	dma_buf_put(buf);
	return ret;
}

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_DRM_MSM)
/* Opt in at boot only. No writable parameter, user command stream or user VA. */
static bool test;
module_param(test, bool, 0);

static DEFINE_MUTEX(test_lock);
static struct pixel_mapping scratch;
static bool armed;
static bool attempted;
static bool faulted;

/*
 * The A740 record is 96 KiB larger than MAX_ORDER_NR_PAGES on this
 * board. Only join private, fixed-location secure heap allocations. The
 * command processor needs a continuous privileged IOVA for each ring.
 */
#define RECORD_CHUNK SZ_1M
#define RECORD_PARTS DIV_ROUND_UP(VERMEER_RECORD_SIZE, RECORD_CHUNK)
#define RECORD_ATTRS (DMA_ATTR_PRIVILEGED | DMA_ATTR_SKIP_CPU_SYNC)

struct record_bank {
	struct dma_buf_attachment *parts[VERMEER_GPU_RINGS * RECORD_PARTS];
	struct sg_table table;
	struct device *dev;
	struct iommu_domain *domain;
	u32 base;
	bool mapped;
};

static struct record_bank records;

static bool record_span(u64 addr, u64 size)
{
	return IS_ALIGNED(addr, PAGE_SIZE) && addr >= SECURE_START &&
	       addr <= SECURE_END && size && size <= SECURE_END - addr + 1;
}

static bool verify_records(struct record_bank *bank)
{
	struct scatterlist *sg;
	u64 addr = bank->base;
	unsigned int i, off;

	if (!bank->mapped || iommu_get_domain_for_dev(bank->dev) != bank->domain ||
	    !record_span(addr, VERMEER_BANK_SIZE))
		return false;

	for_each_sgtable_dma_sg(&bank->table, sg, i) {
		if (sg_dma_address(sg) != addr)
			return false;
		addr += sg_dma_len(sg);
	}
	if (addr != (u64)bank->base + VERMEER_BANK_SIZE)
		return false;

	addr = bank->base;
	for_each_sgtable_sg(&bank->table, sg, i) {
		for (off = 0; off < sg->length; off += PAGE_SIZE, addr += PAGE_SIZE)
			if (iommu_iova_to_phys(bank->domain, addr) != sg_phys(sg) + off)
				return false;
	}
	return addr == (u64)bank->base + VERMEER_BANK_SIZE;
}

static void free_records(struct record_bank *bank)
{
	unsigned int i;

	if (bank->mapped) {
		if (iommu_get_domain_for_dev(bank->dev) != bank->domain)
			goto quarantine;
		dma_unmap_sgtable(bank->dev, &bank->table, DMA_BIDIRECTIONAL, RECORD_ATTRS);
		for (i = 0; i < VERMEER_BANK_SIZE; i += PAGE_SIZE)
			if (iommu_iova_to_phys(bank->domain, (u64)bank->base + i))
				goto quarantine;
	}
	sg_free_table(&bank->table);
	for (i = 0; i < ARRAY_SIZE(bank->parts); i++) {
		struct dma_buf_attachment *a = bank->parts[i];
		struct dma_buf *buf;

		if (!a)
			break;
		buf = a->dmabuf;
		dma_buf_detach(buf, a);
		dma_buf_put(buf);
	}
	*bank = (struct record_bank){};
	return;
quarantine:
	dev_err(bank->dev, "SID 2 retaining stale preemption mappings\n");
}

static int alloc_records(struct device *dev, struct iommu_domain *domain,
			 struct record_bank *bank)
{
	struct dma_heap *heap;
	struct scatterlist *sg;
	unsigned int i;
	int ret;

	heap = dma_heap_find("qcom,secure-pixel");
	if (!heap)
		return -EPROBE_DEFER;

	ret = sg_alloc_table(&bank->table, ARRAY_SIZE(bank->parts), GFP_KERNEL);
	if (ret)
		goto put;
	bank->dev = dev;
	bank->domain = domain;
	for_each_sgtable_sg(&bank->table, sg, i) {
		struct dma_buf_attachment *a;
		struct dma_buf *buf;
		phys_addr_t phys;
		size_t off = (i % RECORD_PARTS) * RECORD_CHUNK;
		size_t len = min_t(size_t, RECORD_CHUNK, VERMEER_RECORD_SIZE - off);

		buf = dma_heap_buffer_alloc(heap, len, O_RDWR | O_CLOEXEC, 0);
		if (IS_ERR(buf)) {
			ret = PTR_ERR(buf);
			goto fail;
		}
		/* The exporter enforces exclusive CP_PIXEL RW on attachment. */
		a = dma_buf_attach(buf, dev);
		if (IS_ERR(a)) {
			ret = PTR_ERR(a);
			dma_buf_put(buf);
			goto fail;
		}
		bank->parts[i] = a;
		phys = k70_dmabuf_secure_phys(buf);
		if (!phys || buf->size != len || k70_dmabuf_is_secure_cam(buf)) {
			ret = -EPERM;
			goto fail;
		}
		sg_set_page(sg, pfn_to_page(PHYS_PFN(phys)), len, 0);
	}

	ret = dma_map_sgtable(dev, &bank->table, DMA_BIDIRECTIONAL, RECORD_ATTRS);
	if (ret)
		goto fail;
	bank->mapped = true;
	bank->base = sg_dma_address(bank->table.sgl);
	if (!verify_records(bank)) {
		ret = -EIO;
		goto fail;
	}
	goto put;
fail:
	free_records(bank);
put:
	dma_heap_put(heap);
	return ret;
}

/*
 * Opt-in diagnostic. The caller supplies only a fill word. The driver owns
 * every address and packet. Publish a fresh buffer only after synchronous
 * completion and removal of its SID 2 mapping. No import or command parser.
 */
#define VERMEER_FILL _IOW('V', 1, __u32)
module_param(submit, bool, 0);

static struct dentry *submit_file;
static DECLARE_COMPLETION(finished);
static DEFINE_MUTEX(submit_lock);
static u32 fill;
static int status;
static struct dma_buf *output;
static bool available;

static long submit_fill(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct dma_buf *buf;
	long waited;
	u32 value;
	int ret;

	if (cmd != VERMEER_FILL)
		return -ENOTTY;
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (get_user(value, (u32 __user *)arg))
		return -EFAULT;

	if (!mutex_trylock(&submit_lock))
		return -EBUSY;
	mutex_lock(&test_lock);
	if (!available || READ_ONCE(faulted)) {
		ret = -ENODEV;
		goto unlock;
	}
	reinit_completion(&finished);
	status = -EIO;
	fill = value;
	armed = true;
	mutex_unlock(&test_lock);

	/* Wait for an idle hardware init. Never wake or reset a busy GPU. */
	waited = wait_for_completion_interruptible_timeout(&finished, 5 * HZ);
	mutex_lock(&test_lock);
	if (armed) {
		armed = false;
		ret = waited < 0 ? waited : -ETIMEDOUT;
		goto unlock;
	}
	buf = output;
	output = NULL;
	ret = status;
	if (waited <= 0)
		ret = waited < 0 ? waited : -ETIMEDOUT;
	else if (READ_ONCE(faulted))
		ret = -EIO;
	if (!ret)
		ret = buf ? dma_buf_fd(buf, O_CLOEXEC) : -EIO;
	if (buf && ret < 0)
		dma_buf_put(buf);
unlock:
	mutex_unlock(&test_lock);
	mutex_unlock(&submit_lock);
	return ret;
}

static const struct file_operations submit_ops = {
	.unlocked_ioctl = submit_fill,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ptr_ioctl,
#endif
};

static int test_fault(struct iommu_domain *domain, struct device *dev,
		      unsigned long addr, int flags, void *token)
{
	WRITE_ONCE(faulted, true);
	pr_err_ratelimited("vermeer-gpu-secure: SID 2 fault during test\n");
	return -EIO;
}

static int arm_test(struct device *dev, struct iommu_domain *domain)
{
	int ret;

	if (!test && !submit)
		return 0;
	guard(mutex)(&test_lock);
	if (test && submit)
		return -EINVAL;
	if (attempted || domain->handler)
		return -EBUSY;
	ret = map_pixel_page(dev, domain, &scratch);
	if (ret)
		return ret;
	if (submit) {
		if (PAGE_SIZE != SZ_4K || !dev->dma_parms) {
			ret = -EOPNOTSUPP;
			goto release;
		}
		dma_set_max_seg_size(dev, VERMEER_BANK_SIZE);
		ret = alloc_records(dev, domain, &records);
		if (ret)
			goto release;
		submit_file = debugfs_create_file("vermeer_gpu_fill", 0600, NULL,
						  NULL, &submit_ops);
		if (IS_ERR(submit_file)) {
			ret = PTR_ERR(submit_file);
			free_records(&records);
			goto release;
		}
		available = true;
	}
	iommu_set_fault_handler(domain, test_fault, NULL);
	attempted = true;
	armed = test;
	dev_info(dev, "SID 2 secure command test armed\n");
	return 0;
release:
	release_pixel_mapping(&scratch);
	return ret;
}

/* Serialize a single attempt with device removal. Only the nonzero return
 * transfers the lock to the caller, which must finish before enabling IRQs.
 */
static u32 vermeer_gpu_test_begin(void)
{
	struct device *dev;
	struct iommu_domain *domain;
	dma_addr_t addr;

	if (!test && !submit)
		return 0;
	mutex_lock(&test_lock);
	if (!armed)
		goto skip;
	armed = false;
	dev = scratch.attach->dev;
	domain = iommu_get_domain_for_dev(dev);
	addr = sg_dma_address(scratch.sgt->sgl);
	if (domain != scratch.domain || domain->type != IOMMU_DOMAIN_DMA ||
	    domain->handler != test_fault || !addr || upper_32_bits(addr) ||
	    READ_ONCE(faulted) || iommu_iova_to_phys(domain, addr) !=
	    k70_dmabuf_secure_phys(scratch.attach->dmabuf)) {
		dev_err(dev, "SID 2 mapping changed, refusing secure command test\n");
		if (submit) {
			available = false;
			complete(&finished);
		}
		goto skip;
	}
	return addr;
skip:
	mutex_unlock(&test_lock);
	return 0;
}

bool vermeer_gpu_records_faulted(void)
{
	return READ_ONCE(faulted);
}

void vermeer_gpu_prepare(struct vermeer_gpu_job *job, unsigned int rings, size_t size)
{
	u32 addr = vermeer_gpu_test_begin();
	u64 end;

	if (!addr)
		return;
	if (submit) {
		available = false;
		if (rings != VERMEER_GPU_RINGS || size != VERMEER_RECORD_SIZE ||
		    !verify_records(&records) ||
		    ((u64)addr + PAGE_SIZE > records.base &&
		     addr < (u64)records.base + VERMEER_BANK_SIZE)) {
			status = -EIO;
			complete(&finished);
			mutex_unlock(&test_lock);
			return;
		}
		job->records = records.base;
	}
	job->addr = addr;
	job->value = submit ? fill : 0x53494432;
	job->base = submit ? min(addr, records.base) : addr;
	end = (u64)addr + PAGE_SIZE;
	if (submit)
		end = max(end, (u64)records.base + VERMEER_BANK_SIZE);
	job->size = end - job->base;
}

/* After GX shutdown, no saved address may survive into the next power cycle. */
void vermeer_gpu_records_stop(bool hung)
{
	guard(mutex)(&test_lock);
	if (!hung && !READ_ONCE(faulted) && !status)
		free_records(&records);
	else
		pr_err("vermeer-gpu-secure: retaining preemption records after fault\n");
}

int vermeer_gpu_test_end(int result)
{
	int ret = result;

	lockdep_assert_held(&test_lock);
	if (!ret && !READ_ONCE(faulted)) {
		if (submit) {
			output = scratch.attach->dmabuf;
			get_dma_buf(output);
		}
		ret = release_pixel_mapping(&scratch);
	}
	/* On timeout the CP may still be using this page. Keep the references
	 * and never retry a partially executed secure command after reset.
	 */
	if (READ_ONCE(faulted))
		ret = -EIO;
	if (ret)
		pr_err("vermeer-gpu-secure: SID 2 command test failed (%d)\n", ret);
	else
		pr_info("vermeer-gpu-secure: SID 2 command drained and unmapped\n");
	if (submit) {
		status = ret;
		complete(&finished);
	}
	mutex_unlock(&test_lock);
	return ret;
}

static void gpu_secure_remove(struct platform_device *pdev)
{
	debugfs_remove(submit_file);
	guard(mutex)(&test_lock);
	if (available) {
		available = false;
		free_records(&records);
		release_pixel_mapping(&scratch);
	} else if (armed && scratch.attach->dev == &pdev->dev) {
		armed = false;
		release_pixel_mapping(&scratch);
	}
}
#else
static int arm_test(struct device *dev, struct iommu_domain *domain) { return 0; }
#define gpu_secure_remove NULL
#endif

static int gpu_secure_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct iommu_domain *domain = iommu_get_domain_for_dev(dev);
	struct iommu_group *group;
	int ret;

	if (!vermeer_gpu_secure_device(dev) || !domain ||
	    domain->type != IOMMU_DOMAIN_DMA ||
	    domain->geometry.aperture_start != SECURE_START ||
	    domain->geometry.aperture_end != SECURE_END)
		return -ENODEV;
	group = iommu_group_get(dev);
	if (!group)
		return -ENODEV;
	ret = iommu_group_for_each_dev(group, dev, check_member);
	iommu_group_put(group);
	if (ret)
		return ret;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;
	if (IS_ENABLED(CONFIG_XIAOMI_VERMEER_DEBUG)) {
		struct pixel_mapping mapping;

		ret = map_pixel_page(dev, domain, &mapping);
		if (!ret)
			ret = release_pixel_mapping(&mapping);
		if (ret)
			return dev_err_probe(dev, ret, "SID 2 mapping test failed\n");
		dev_info(dev, "SID 2 CP_PIXEL map/unmap passed\n");
		return arm_test(dev, domain);
	}
	return 0;
}

static const struct of_device_id gpu_secure_match[] = {
	{ .compatible = "xiaomi,vermeer-gpu-secure" },
	{}
};

static struct platform_driver gpu_secure_driver = {
	.probe = gpu_secure_probe,
	.remove = gpu_secure_remove,
	.driver = {
		.name = "vermeer-gpu-secure",
		.suppress_bind_attrs = true,
		.of_match_table = gpu_secure_match,
	},
};
builtin_platform_driver(gpu_secure_driver);
