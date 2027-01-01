// SPDX-License-Identifier: GPL-2.0-only
/*
 * 6.18 compatibility layer for the Qualcomm smcinvoke driver.
 *
 * Matches stock SM8550 qcom-scm.ko (qtee_shmbridge_probe / allocate_shm):
 * allocates Normal Write-Back Cacheable (Inner-Shareable) memory via
 * __get_free_pages() backed by a gen_pool, and zeroes every allocation.
 * QTEE on SM8550 accesses HLOS shared buffers cache-coherently; using
 * dma_alloc_coherent() on a non-coherent device creates a Normal-NC vs
 * Normal-WB-WA attribute mismatch that breaks callback round-trips.
 */
#include <asm/barrier.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/errno.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/firmware/qcom/qcom_tzmem.h>
#include <linux/genalloc.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/refcount.h>
#include <linux/gfp.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/vermeer_display.h>

#include "smcinvoke_compat.h"
#include "compat/linux/qcom_scm.h"
#include "compat/linux/qtee_shmbridge.h"
#include "compat/linux/mem-buf.h"
#include "smcinvoke_object.h"

/* The default cached pool stays registered for the life of the system.
 * Never put the fixed guest image or its PIL metadata into this pool.
 */
static struct gen_pool *smcinvoke_shm_pool;
static u64 pool_handle;
static int bridge_rc = -ENODATA;
static int protection_rc = -ENODATA;

#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
void smcinvoke_bridge_status(int *bridge, int *protection)
{
	int rc = smp_load_acquire(&bridge_rc);

	WRITE_ONCE(*bridge, rc);
	WRITE_ONCE(*protection, rc ? -ENODATA : READ_ONCE(protection_rc));
}
#endif

static int register_default_pool(phys_addr_t addr, size_t size)
{
	int ret;

	if (!qcom_tzmem_shm_bridge_enabled()) {
		smp_store_release(&bridge_rc, -EOPNOTSUPP);
		return 0;
	}

	ret = qcom_tzmem_shm_bridge_create(addr, size, &pool_handle);
	if (!ret) {
		/* OS4 treats the service result as diagnostic, even on failure. */
		WRITE_ONCE(protection_rc, qcom_scm_mem_protection_init());
		pr_info("K70SHM: registered pool, memory protection rc=%d\n",
			protection_rc);
	}
	smp_store_release(&bridge_rc, ret);
	return ret > 0 ? -EIO : ret;
}

int smcinvoke_compat_init(struct device *dev)
{
	static DEFINE_MUTEX(pool_lock);
	static const size_t sizes[] = { SZ_4M, SZ_2M, SZ_1M };
	struct gen_pool *pool;
	unsigned long va;
	phys_addr_t pa;
	size_t sz;
	int i, ret;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return -ENODEV;
	guard(mutex)(&pool_lock);
	if (smcinvoke_shm_pool)
		return 0;

	for (i = 0; i < ARRAY_SIZE(sizes); i++) {
		sz = sizes[i];
		va = __get_free_pages(GFP_KERNEL | __GFP_COMP | __GFP_ZERO |
				      GFP_DMA32, get_order(sz));
		if (!va)
			va = __get_free_pages(GFP_KERNEL | __GFP_COMP |
					      __GFP_ZERO, get_order(sz));
		if (va)
			break;
	}
	if (!va)
		return -ENOMEM;

	pool = gen_pool_create(PAGE_SHIFT, -1);
	if (!pool) {
		free_pages(va, get_order(sz));
		return -ENOMEM;
	}
	gen_pool_set_algo(pool, gen_pool_best_fit, NULL);
	pa = virt_to_phys((void *)va);
	ret = gen_pool_add_virt(pool, va, pa, sz, -1);
	if (!ret)
		ret = register_default_pool(pa, sz);
	if (ret) {
		gen_pool_destroy(pool);
		free_pages(va, get_order(sz));
		return dev_err_probe(dev, ret, "QTEE pool registration failed\n");
	}
	smcinvoke_shm_pool = pool;
	return 0;
}

/* Keep the original exported ABI. The built-in probe checks the result. */
void smcinvoke_compat_set_device(struct device *dev)
{
	smcinvoke_compat_init(dev);
}
EXPORT_SYMBOL_GPL(smcinvoke_compat_set_device);

int qcom_scm_invoke_smc(phys_addr_t in_buf, size_t in_buf_size,
		phys_addr_t out_buf, size_t out_buf_size, int32_t *result,
		u64 *response_type, unsigned int *data)
{
	u64 res = 0, rsp = 0;
	int ret;

	dsb(ish);
	ret = qcom_scm_qtee_invoke_smc(in_buf, in_buf_size, out_buf,
				       out_buf_size, &res, &rsp);
	dsb(ish);
	if (result)
		*result = (int32_t)res;
	if (response_type)
		*response_type = rsp;
	if (data)
		*data = 0;
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_scm_invoke_smc);

int qcom_scm_invoke_smc_legacy(phys_addr_t in_buf, size_t in_buf_size,
		phys_addr_t out_buf, size_t out_buf_size, int32_t *result,
		u64 *response_type, unsigned int *data)
{
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL_GPL(qcom_scm_invoke_smc_legacy);

int qcom_scm_invoke_callback_response(phys_addr_t out_buf,
		size_t out_buf_size, int32_t *result, u64 *response_type,
		unsigned int *data)
{
	u64 res = 0, rsp = 0;
	int ret;

	dsb(ish);
	ret = qcom_scm_qtee_callback_response(out_buf, out_buf_size, &res, &rsp);
	dsb(ish);
	if (result)
		*result = (int32_t)res;
	if (response_type)
		*response_type = rsp;
	if (data)
		*data = 0;
	return ret;
}
EXPORT_SYMBOL_GPL(qcom_scm_invoke_callback_response);

/* The same contiguous DMA-BUF may be imported by multiple objects. Share
 * only identical ACL ranges and keep the last reference on delete failure.
 */
#define QCOM_SHM_BRIDGE_NUM_VM_SHIFT	9
#define QCOM_SHM_BRIDGE_MAX_VMS		4

struct smcinvoke_bridge {
	struct list_head node;
	phys_addr_t addr;
	size_t size;
	u64 ns_vmids;
	u64 ns_perms;
	uint32_t ns_vmid_num;
	uint32_t tz_perm;
	u64 handle;
	refcount_t refs;
};

static LIST_HEAD(bridges);
static DEFINE_MUTEX(bridges_lock);

static int pack_shmbridge_acl(const uint32_t *ns_vmid_list,
			      const uint32_t *ns_vm_perm_list,
			      uint32_t ns_vmid_num,
			      u64 *ns_vmids, u64 *ns_perms)
{
	u64 vmids = 0, perms = 0;
	uint32_t i;

	if (!ns_vmid_list || !ns_vm_perm_list ||
	    !ns_vmid_num || ns_vmid_num > QCOM_SHM_BRIDGE_MAX_VMS)
		return -EINVAL;

	for (i = 0; i < ns_vmid_num; i++) {
		if (ns_vmid_list[i] >= 64 || !ns_vm_perm_list[i] ||
		    (ns_vm_perm_list[i] & ~QCOM_SCM_PERM_RWX))
			return -EINVAL;
		perms = (perms << 3) | ns_vm_perm_list[i];
		vmids = (vmids << 16) | ns_vmid_list[i];
	}
	*ns_vmids = vmids;
	*ns_perms = perms;
	return 0;
}

bool qtee_shmbridge_is_enabled(void)
{
	return qcom_tzmem_shm_bridge_enabled();
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_is_enabled);

int32_t qtee_shmbridge_query(phys_addr_t paddr)
{
	struct smcinvoke_bridge *bridge;

	guard(mutex)(&bridges_lock);
	list_for_each_entry(bridge, &bridges, node)
		if (bridge->addr == paddr)
			return -EEXIST;
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_query);

int32_t qtee_shmbridge_register(phys_addr_t paddr, size_t size,
		uint32_t *ns_vmid_list, uint32_t *ns_vm_perm_list,
		uint32_t ns_vmid_num, uint32_t tz_perm, uint64_t *handle)
{
	struct smcinvoke_bridge *bridge;
	u64 vmids, perms;
	int ret;

	if (!qtee_shmbridge_is_enabled())
		return -EOPNOTSUPP;
	if (!paddr || !size || !IS_ALIGNED(paddr | size, PAGE_SIZE) ||
	    paddr + size < paddr || !handle || !tz_perm ||
	    (tz_perm & ~QCOM_SCM_PERM_RWX))
		return -EINVAL;
	ret = pack_shmbridge_acl(ns_vmid_list, ns_vm_perm_list, ns_vmid_num,
				 &vmids, &perms);
	if (ret)
		return ret;

	guard(mutex)(&bridges_lock);
	list_for_each_entry(bridge, &bridges, node) {
		if (bridge->addr >= paddr + size || paddr >= bridge->addr + bridge->size)
			continue;
		if (bridge->addr != paddr || bridge->size != size ||
		    bridge->ns_vmids != vmids || bridge->ns_perms != perms ||
		    bridge->ns_vmid_num != ns_vmid_num || bridge->tz_perm != tz_perm)
			return -EINVAL;
		refcount_inc(&bridge->refs);
		*handle = bridge->handle;
		return 0;
	}

	bridge = kzalloc(sizeof(*bridge), GFP_KERNEL);
	if (!bridge)
		return -ENOMEM;
	if (ns_vmid_num == 1 && ns_vmid_list[0] == QCOM_SCM_VMID_HLOS &&
	    ns_vm_perm_list[0] == QCOM_SCM_PERM_RW && tz_perm == QCOM_SCM_PERM_RW)
		ret = qcom_tzmem_shm_bridge_create(paddr, size, &bridge->handle);
	else
		ret = qcom_scm_shm_bridge_create(
			paddr | perms, paddr | tz_perm,
			size | ((u64)ns_vmid_num << QCOM_SHM_BRIDGE_NUM_VM_SHIFT),
			vmids, &bridge->handle);
	if (ret) {
		if (ns_vmid_num != 1 || ns_vmid_list[0] != QCOM_SCM_VMID_HLOS ||
		    ns_vm_perm_list[0] != QCOM_SCM_PERM_RW || tz_perm != QCOM_SCM_PERM_RW)
			pr_err_ratelimited("K70SHM: bridge create failed ret=%d pa=%pa size=%zu nr=%u vmids=0x%llx perms=0x%llx tz=%u\n",
					   ret, &paddr, size, ns_vmid_num,
					   vmids, perms, tz_perm);
		kfree(bridge);
		return ret > 0 ? -EIO : ret;
	}
	bridge->addr = paddr;
	bridge->size = size;
	bridge->ns_vmids = vmids;
	bridge->ns_perms = perms;
	bridge->ns_vmid_num = ns_vmid_num;
	bridge->tz_perm = tz_perm;
	refcount_set(&bridge->refs, 1);
	list_add(&bridge->node, &bridges);
	*handle = bridge->handle;
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_register);

int32_t qtee_shmbridge_deregister(uint64_t handle)
{
	struct smcinvoke_bridge *bridge;
	int ret;

	guard(mutex)(&bridges_lock);
	list_for_each_entry(bridge, &bridges, node) {
		if (bridge->handle != handle)
			continue;
		if (refcount_dec_not_one(&bridge->refs))
			return 0;
		ret = qcom_scm_shm_bridge_delete(handle);
		if (ret)
			return ret;
		list_del(&bridge->node);
		kfree(bridge);
		return 0;
	}
	return -ENOENT;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_deregister);

int32_t qtee_shmbridge_allocate_shm(size_t size, struct qtee_shm *shm)
{
	size_t aligned;
	unsigned long va;

	if (!smcinvoke_shm_pool || !shm || !size || size > SIZE_MAX - (PAGE_SIZE - 1))
		return -EINVAL;

	aligned = PAGE_ALIGN(size);
	va = gen_pool_alloc(smcinvoke_shm_pool, aligned);
	if (!va)
		return -ENOMEM;

	memset((void *)va, 0, aligned);
	shm->vaddr = (void *)va;
	shm->paddr = gen_pool_virt_to_phys(smcinvoke_shm_pool, va);
	shm->size = aligned;
	shm->from_pool = true;
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_allocate_shm);

void qtee_shmbridge_free_shm(struct qtee_shm *shm)
{
	if (!shm || !shm->vaddr)
		return;

	gen_pool_free(smcinvoke_shm_pool, (unsigned long)shm->vaddr, shm->size);
	*shm = (struct qtee_shm){};
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_free_shm);

void qtee_shmbridge_flush_shm_buf(struct qtee_shm *shm)
{
	dsb(ish);
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_flush_shm_buf);

void qtee_shmbridge_inv_shm_buf(struct qtee_shm *shm)
{
	dsb(ish);
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_inv_shm_buf);

bool mem_buf_dma_buf_exclusive_owner(struct dma_buf *dmabuf)
{
	return k70_dmabuf_is_exclusive_owner(dmabuf);
}
EXPORT_SYMBOL_GPL(mem_buf_dma_buf_exclusive_owner);

int mem_buf_dma_buf_copy_vmperm(struct dma_buf *dmabuf, int **vmids,
		int **perms, int *nr_acl_entries)
{
	int *v, *p, ret;

	ret = k70_dmabuf_copy_vmperm(dmabuf, vmids, perms, nr_acl_entries);
	if (ret != -ENOENT)
		return ret;

	v = kzalloc(sizeof(*v), GFP_KERNEL);
	p = kzalloc(sizeof(*p), GFP_KERNEL);
	if (!v || !p) {
		kfree(v);
		kfree(p);
		return -ENOMEM;
	}
	*v = QCOM_SCM_VMID_HLOS;
	*p = QCOM_SCM_PERM_RW;
	*vmids = v;
	*perms = p;
	*nr_acl_entries = 1;
	return 0;
}
EXPORT_SYMBOL_GPL(mem_buf_dma_buf_copy_vmperm);

int mem_buf_dma_buf_set_destructor(struct dma_buf *dmabuf,
		mem_buf_dma_buf_destructor dtor, void *dtor_data)
{
	return 0;
}
EXPORT_SYMBOL_GPL(mem_buf_dma_buf_set_destructor);

int get_root_obj(struct Object *rootObj)
{
	/* ADCI is optional; normal smcinvoke invokes do not need this thread. */
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL_GPL(get_root_obj);

MODULE_IMPORT_NS("DMA_BUF");
