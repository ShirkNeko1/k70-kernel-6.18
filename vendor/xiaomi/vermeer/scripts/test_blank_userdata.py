# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual early-init decision and read loop without disk access."""
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[4]


class BlankUserdata(unittest.TestCase):
    def test_guard(self):
        source = (ROOT / 'drivers/platform/xiaomi/vermeer/storage.c').read_text()
        policy = source[source.index('struct vermeer_key_scan {'):
                        source.index('\n}', source.index('bool vermeer_blank_userdata(')) + 2]
        mocks = r'''
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <fcntl.h>
typedef unsigned long sector_t;
typedef uint64_t u64;
struct device { int id; };
struct block_device { struct device bd_device; dev_t bd_dev; };
struct super_block { int s_magic; struct block_device *s_bdev; void *s_root; };
struct path { void *mnt, *dentry; };
struct file { struct path f_path; struct super_block *i_sb; };
struct dir_context {
    bool (*actor)(struct dir_context *, const char *, int, loff_t, u64, unsigned);
};
static struct block_device data = {{1},1}, metadata = {{2},2};
static struct super_block sb = {1,&metadata,0};
static struct file meta_file = {{0},&sb}, vold, keys, disk;
static bool vermeer_recovery, vermeer_android_ready, has_key, ro, guard = true;
static int meta_err, vold_err, key_err, iter_err, reads, fail, appear;
static long dirty = -1;
#define __free(x) __attribute__((cleanup(drop_##x)))
static void drop_fput(struct file **p) {}
static void drop_kfree(void *p) { free(*(void **)p); }
#define container_of(p,t,f) ((t *)(p))
#define F2FS_SUPER_MAGIC 1
#define filp_open(...) (meta_err ? (struct file *)(intptr_t)-meta_err : &meta_file)
#define file_inode(p) (p)
#define sb_rdonly(s) ro
#define IS_ERR(p) ((intptr_t)(p)<0)
#define PTR_ERR(p) ((intptr_t)(p))
#define vermeer_is_partition_named(d,n) ((d)->id == (!strcmp(n,"metadata") ? 2 : 1))
static struct file *file_open_root(struct path *p, const char *n, int flags, int mode) {
    int err = p == &meta_file.f_path ? vold_err : key_err;
    if (err) return (struct file *)(intptr_t)-err;
    return p == &meta_file.f_path ? &vold : &keys;
}
static int iterate_dir(struct file *f, struct dir_context *c) {
    assert(c->actor(c,".",1,0,0,0) && c->actor(c,"..",2,0,0,0));
    if (has_key || (appear && reads)) c->actor(c,"key_backup",10,0,0,0);
    return -iter_err;
}
#define SZ_4K 4096
#define SZ_64K 65536
#define SZ_1M (1UL << 20)
#define SZ_2M (2UL << 20)
#define SECTOR_SHIFT 9
#define kmalloc(n,g) malloc(n)
#define REQ_OP_READ 0
static sector_t sectors = 474176984UL;
#define bdev_nr_sectors(b) sectors
static void *memchr_inv(void *p, int v, size_t n) {
    unsigned char *s = p;
    for (size_t i=0; i<n; ++i) if (s[i]!=v) return s+i;
    return NULL;
}
static int bdev_rw_virt(struct block_device *dev, sector_t sector, void *buf,
                        size_t len, int op) {
    size_t pos = sector << SECTOR_SHIFT;
    assert(dev==&data && op==REQ_OP_READ && reads<18);
    assert(len==(reads<16 ? SZ_64K : SZ_4K));
    assert(pos==(reads<16 ? reads*SZ_64K : reads==16 ? SZ_2M : sectors*512-SZ_4K));
    memset(buf,0,len);
    if ((size_t)dirty >= pos && (size_t)dirty < pos+len)
        ((unsigned char *)buf)[dirty-pos]=1;
    return ++reads == fail ? -EIO : 0;
}
#define READ_ONCE(v) (v)
#define class_find_device(...) (&data.bd_device)
#define dev_to_bdev(d) (&data)
#define put_device(d)
#define bdev_file_open_by_dev(id,m,h,x) ((void)(h),(id)==1 ? &disk : NULL)
#define file_bdev(f) (&data)
#define BD_VERMEER_USERDATA 1
#define BD_READ_ONLY 2
#define bdev_test_flag(d,f) ((f)==1 ? guard : ro)
#define get_disk_ro(d) ro
#define pr_info(...)
#define pr_warn(...)
'''
        cases = r'''
static void check(bool want, int expected) {
    reads=0;
    assert(vermeer_blank_userdata()==want);
    assert(reads==expected);
}
int main(void) {
    check(true,18);
    vold_err=ENOENT; check(true,18); vold_err=EIO; check(false,0); vold_err=0;
    key_err=ENOENT; check(true,18); key_err=EACCES; check(false,0); key_err=0;
    meta_err=ENOENT; check(false,0); meta_err=0;
    iter_err=EIO; check(false,0); iter_err=0;
    has_key=true; check(false,0); has_key=false;
    appear=1; check(false,18); appear=0;
    vermeer_recovery=true; check(false,0); vermeer_recovery=false;
    vermeer_android_ready=true; check(false,0); vermeer_android_ready=false;
    ro=true; check(false,0); ro=false;
    guard=false; check(false,0); guard=true;
    sb.s_bdev=&data; check(false,0); sb.s_bdev=&metadata;
    dirty=1024; check(false,1);
    dirty=SZ_4K+1024; check(false,1);
    dirty=SZ_1M-1; check(false,16);
    dirty=SZ_2M; check(false,17);
    dirty=sectors*512-1; check(false,18); dirty=-1;
    for (fail=1;fail<=18;fail++) check(false,fail);
    sectors=4096; check(false,0);
    sectors=4107; check(false,0);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'blank'
            subprocess.run(['cc', '-Wall', '-Werror', '-std=gnu11', '-x', 'c', '-', '-o', exe],
                           input=mocks + policy + cases, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()
