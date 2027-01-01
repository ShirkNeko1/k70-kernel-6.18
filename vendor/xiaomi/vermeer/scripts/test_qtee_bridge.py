# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual Vermeer QTEE registration paths with a simulated SCM."""
import unittest

from test_turbosched import ROOT, extract, run_c

SCM = ROOT / 'drivers/firmware/qcom/qcom_scm.c'
TZMEM = SCM.with_name('qcom_tzmem.c')
COMPAT = 'smcinvoke/compat.c'
COMMON = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
typedef uint64_t u64, phys_addr_t;
#define QCOM_SCM_PERM_RW 6
#define QCOM_SCM_PERM_RWX 7
#define QCOM_SCM_VMID_HLOS 3
#define EXPORT_SYMBOL_GPL(n)
#define pr_info(...)
#define pr_err_ratelimited(...)
#define dev_err(...)
static bool enabled;
static int creates, create_rc;
static u64 exp_pa = 0x100000 | 6, exp_ipa = 0x100000 | 6, exp_len = 0x400000 | 512, exp_vm = 3;
static u64 ret_handle = 37;
static bool qcom_tzmem_shm_bridge_enabled(void) { return enabled; }
static int qcom_scm_shm_bridge_create(u64 pa, u64 ipa, u64 len, u64 vm, u64 *handle)
{
    assert(enabled && pa == exp_pa && ipa == exp_ipa);
    assert(len == exp_len && vm == exp_vm);
    creates++;
    *handle = ret_handle;
    return create_rc;
}
#define QCOM_SHM_BRIDGE_NUM_VM_SHIFT 9
#define qcom_tzmem_using_shm_bridge enabled
''' + extract(TZMEM, 'int qcom_tzmem_shm_bridge_create(', 'EXPORT_SYMBOL_GPL(qcom_tzmem_shm_bridge_create)')


class QteeBridgeTests(unittest.TestCase):
    def test_default_bridge_and_protection(self):
        run_c(COMMON + r'''
#define CONFIG_XIAOMI_VERMEER_DEBUG 1
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,y) ((x) = (y))
#define smp_store_release(p,v) (*(p) = (v))
#define smp_load_acquire(p) (*(p))
#define ARM_SMCCC_OWNER_SIP 2
#define QCOM_SCM_ARGS(n) (n)
struct qcom_scm_desc { unsigned svc, cmd, owner, arginfo; u64 args[10]; };
struct qcom_scm_res { u64 result[3]; };
static struct { int dev; } scm, *__scm = &scm;
static int transport, service, calls;
static bool available, vermeer;
#define qcom_scm_is_available() available
#define of_machine_is_compatible(name) vermeer
static int qcom_scm_call(int dev, struct qcom_scm_desc *d, struct qcom_scm_res *r)
{
    assert(creates > calls && !create_rc && enabled);
    assert(d->svc == 0x19 && d->cmd == 7 && d->owner == 2 && d->arginfo == 2);
    assert(!d->args[0] && !d->args[1]);
    calls++;
    r->result[0] = service;
    return transport;
}
''' + extract(SCM, 'int qcom_scm_mem_protection_init(', 'EXPORT_SYMBOL_GPL(qcom_scm_mem_protection_init)') +
              extract(COMPAT, 'static u64 pool_handle;', 'int smcinvoke_compat_init(') + r'''
int main(void)
{
    int b, p;
    smcinvoke_bridge_status(&b, &p);
    assert(b == -ENODATA && p == -ENODATA);
    assert(qcom_scm_mem_protection_init() == -ENODEV);
    available = true;
    assert(qcom_scm_mem_protection_init() == -ENODEV);
    vermeer = true;
    assert(qcom_scm_mem_protection_init() == -EOPNOTSUPP);
    assert(register_default_pool(0x100000, 0x400000) == 0);
    smcinvoke_bridge_status(&b, &p);
    assert(b == -EOPNOTSUPP && p == -ENODATA && !creates && !calls);
    enabled = true;
    create_rc = 15;
    assert(register_default_pool(0x100000, 0x400000) == -EIO);
    smcinvoke_bridge_status(&b, &p);
    assert(b == 15 && p == -ENODATA && !calls);
    create_rc = -EBUSY;
    assert(register_default_pool(0x100000, 0x400000) == -EBUSY && !calls);
    create_rc = 0;
    service = 7;
    assert(!register_default_pool(0x100000, 0x400000));
    smcinvoke_bridge_status(&b, &p);
    assert(!b && p == 7 && calls == 1);
    transport = -EIO;
    assert(!register_default_pool(0x100000, 0x400000));
    smcinvoke_bridge_status(&b, &p);
    assert(!b && p == -EIO && calls == 2);
    transport = service = 0;
    assert(!register_default_pool(0x100000, 0x400000));
    smcinvoke_bridge_status(&b, &p);
    assert(!b && !p && calls == 3);
}
''')

    def test_shared_dma_buf_lifetime(self):
        run_c(COMMON + r'''
#define PAGE_SIZE 4096
#define IS_ALIGNED(v,a) (!((v) & ((a)-1)))
#define guard(lock) (void)
#define DEFINE_MUTEX(name) int name
#define kzalloc(n,g) calloc(1,n)
#define kfree(p) free(p)
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD(h) struct list_head h = {&h,&h}
#define list_for_each_entry(e,h,m) for (e = (void *)(h)->next; &e->m != h; e = (void *)e->m.next)
static void list_add(struct list_head *n, struct list_head *h) {
    n->prev = h; n->next = h->next; h->next->prev = n; h->next = n;
}
static void list_del(struct list_head *n) { n->prev->next = n->next; n->next->prev = n->prev; }
typedef unsigned refcount_t;
#define refcount_set(p,n) (*(p) = (n))
#define refcount_inc(p) (++*(p))
#define refcount_dec_not_one(p) (*(p) > 1 ? (--*(p), true) : false)
static int deletes, delete_rc;
static u64 exp_del_handle = 37;
static int qcom_scm_shm_bridge_delete(u64 h) { assert(h == exp_del_handle); deletes++; return delete_rc; }
''' + extract(COMPAT, '#define QCOM_SHM_BRIDGE_NUM_VM_SHIFT', 'int32_t qtee_shmbridge_allocate_shm(') + r'''
int main(void)
{
    uint32_t vm = 3, perm = 6;
    uint32_t cam_vms[2] = {13, 29}, cam_perms[2] = {6, 4};
    uint32_t five_vms[5] = {1, 2, 3, 4, 5}, five_perms[5] = {6, 6, 6, 6, 6};
    u64 h = 0, other = 0, cam_h = 0;
#define REG(a,s,p) qtee_shmbridge_register(a,s,&vm,&perm,1,6,p)
    assert(REG(0x100000,0x400000,&h) == -EOPNOTSUPP);
    enabled = true;
    assert(REG(0x100001,0x400000,&h) == -EINVAL);
    assert(REG(0x100000,13,&h) == -EINVAL);
    assert(qtee_shmbridge_register(0x100000,0x400000,cam_vms,cam_perms,0,6,&h) == -EINVAL);
    assert(qtee_shmbridge_register(0x100000,0x400000,five_vms,five_perms,5,6,&h) == -EINVAL);
    vm = 64;
    assert(REG(0x100000,0x400000,&h) == -EINVAL);
    vm = 3; perm = 8;
    assert(REG(0x100000,0x400000,&h) == -EINVAL && !creates);
    perm = 0;
    assert(REG(0x100000,0x400000,&h) == -EINVAL && !creates);
    perm = 6;
    assert(qtee_shmbridge_register(0x100000,0x400000,&vm,&perm,1,8,&h) == -EINVAL && !creates);
    create_rc = -EIO;
    assert(REG(0x100000,0x400000,&h) == -EIO && !h);
    assert(!qtee_shmbridge_query(0x100000));
    create_rc = 0;
    assert(!REG(0x100000,0x400000,&h) && h == 37);
    assert(qtee_shmbridge_query(0x100000) == -EEXIST);
    assert(REG(0x101000,0x1000,&other) == -EINVAL);
    /* Different ACL on identical range must be rejected instead of reused. */
    assert(qtee_shmbridge_register(0x100000,0x400000,cam_vms,cam_perms,2,6,&other) == -EINVAL);
    assert(!REG(0x100000,0x400000,&other) && h == other && creates == 2);
    assert(!qtee_shmbridge_deregister(h) && !deletes);
    delete_rc = -EBUSY;
    assert(qtee_shmbridge_deregister(other) == -EBUSY && deletes == 1);
    assert(qtee_shmbridge_query(0x100000) == -EEXIST);
    delete_rc = 0;
    assert(!qtee_shmbridge_deregister(h) && deletes == 2);
    assert(qtee_shmbridge_deregister(h) == -ENOENT && deletes == 2);
    /* Multi-VMID protected camera preview buffer uses stock bit-packing. */
    exp_pa = 0xe7d00000ULL | ((6ULL << 3) | 4ULL);
    exp_ipa = 0xe7d00000ULL | 6ULL;
    exp_len = 491520ULL | (2ULL << 9);
    exp_vm = (13ULL << 16) | 29ULL;
    ret_handle = 91;
    exp_del_handle = 91;
    assert(!qtee_shmbridge_register(0xe7d00000ULL,491520ULL,cam_vms,cam_perms,2,6,&cam_h) && cam_h == 91);
    assert(creates == 3);
    assert(qtee_shmbridge_register(0xe7d00000ULL,491520ULL,&vm,&perm,1,6,&other) == -EINVAL);
    assert(!qtee_shmbridge_register(0xe7d00000ULL,491520ULL,cam_vms,cam_perms,2,6,&other) && other == 91);
    assert(!qtee_shmbridge_deregister(cam_h) && deletes == 2);
    assert(!qtee_shmbridge_deregister(other) && deletes == 3);
}
''')

    def test_delete_before_unmap(self):
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
struct smcinvoke_mem_obj {
    bool bridged;
    unsigned long shmbridge_handle, p_addr, p_addr_len;
    void *buf_attach, *sgt, *dma_buf;
};
static int step, failure;
static int qtee_shmbridge_deregister(unsigned long h)
{
    assert(h == 0 && step == 0);
    if (!failure) step++;
    return failure;
}
#define DMA_BIDIRECTIONAL 0
#define dma_buf_unmap_attachment(a,s,d) assert((a) && (s) && step++ == 1)
#define dma_buf_detach(b,a) assert((a) && (b) && step++ == 2)
#define dma_buf_put(b) assert((b) && step++ == 3)
#define kfree(p) assert(step++ == 4)
''' + extract('smcinvoke/smcinvoke.c', 'static void smcinvoke_unmap(',
              'static void smcinvoke_shmbridge_post_process(') + r'''
int main(void)
{
    struct smcinvoke_mem_obj m = {true, 0, 0x1000, 4096, &step, &failure, &m};
    failure = -EBUSY;
    assert(smcinvoke_drop_buffer(&m) == failure && !step && m.sgt);
    failure = -EIO;
    assert(smcinvoke_drop_buffer(&m) == failure && !step && m.buf_attach);
    failure = 0;
    assert(!smcinvoke_drop_buffer(&m) && step == 5);
    assert(!m.sgt && !m.buf_attach && !m.p_addr && !m.p_addr_len);
}
''')

    def test_ice_buffers_use_tzmem_and_clear_on_error(self):
        run_c(r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
typedef unsigned char u8;
typedef uint32_t u32;
#define QCOM_SCM_SVC_ES 16
#define QCOM_SCM_ES_CONFIG_SET_ICE_KEY_V2 5
#define QCOM_SCM_ES_DERIVE_SW_SECRET 7
#define QCOM_SCM_ARGS(n,...) (n)
#define ARM_SMCCC_OWNER_SIP 2
struct qcom_scm_desc { int svc, cmd, owner, arginfo; uintptr_t args[10]; };
static struct { int dev; } scm, *__scm = &scm;
static u8 pool[2][32];
static int count, fail_alloc, response;
static void *alloc_buf(size_t n) {
    assert(n == 32 && count < 2);
    if (fail_alloc == count + 1) return NULL;
    return memset(pool[count++], 0xa5, n);
}
static void check_free(void **p) {
    if (*p) assert(!memcmp(*p, (u8[32]){0}, 32) || fail_alloc == 2);
}
#define __free(x) __attribute__((cleanup(check_free)))
#define qcom_tzmem_alloc(pool,n,gfp) alloc_buf(n)
#define qcom_tzmem_to_phys(p) ((uintptr_t)p)
#define memzero_explicit(p,n) memset(p,0,n)
static int qcom_scm_call(int dev, struct qcom_scm_desc *d, void *r) {
    assert(d->svc == 16 && d->owner == 2 && !r);
    if (d->cmd == 5) {
        assert(d->arginfo == 6 && d->args[0] == 9 && d->args[2] == 32);
        assert(d->args[1] == (uintptr_t)pool[0] && count == 1);
    } else {
        assert(d->cmd == 7 && d->arginfo == 4 && count == 2);
        assert(d->args[0] == (uintptr_t)pool[0] && d->args[1] == 32);
        assert(d->args[2] == (uintptr_t)pool[1] && d->args[3] == 32);
        assert(!memcmp(pool[1], (u8[32]){0}, 32));
        memset(pool[1], 42, 32);
    }
    return response;
}
''' + extract(SCM, 'int qcom_scm_config_set_ice_key_v2(', 'EXPORT_SYMBOL_GPL(qcom_scm_config_set_ice_key_v2)') +
              extract(SCM, 'int qcom_scm_derive_sw_secret(', 'EXPORT_SYMBOL_GPL(qcom_scm_derive_sw_secret)') + r'''
int main(void) {
    u8 input[32] = {1}, output[32] = {0};
    for (int i = 0; i < 2; i++) {
        count = 0;
        response = i ? 0 : -EIO;
        assert(qcom_scm_config_set_ice_key_v2(9,input,32) == response);
        count = 0;
        assert(qcom_scm_derive_sw_secret(input,32,output,32) == response);
        assert(output[0] == (i ? 42 : 0));
    }
    for (fail_alloc = 1; fail_alloc <= 2; fail_alloc++) {
        count = 0;
        assert(qcom_scm_derive_sw_secret(input,32,output,32) == -ENOMEM);
    }
}
''')
