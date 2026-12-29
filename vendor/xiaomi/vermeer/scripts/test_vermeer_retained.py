# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the board's retained panic record with simulated I/O and reset."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class RetainedLog(unittest.TestCase):
    def test_recovery(self):
        root = Path(__file__).resolve().parents[4]
        src = (root / 'drivers/platform/xiaomi/vermeer/bootlog.c').read_text()
        body = src[src.index('#define VERMEER_PM_TAG'):src.index('static int bootlog_append_panic')]
        harness = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32;
typedef uint8_t u8;
typedef int atomic_t;
#define module_param(name,type,mode) _Static_assert(sizeof(name) == 4 && mode == 0400, "phase")
#define __iomem
#define SZ_256K (256 * 1024)
#undef static_assert
#define static_assert(x) _Static_assert(x, #x)
#define ATOMIC_INIT(v) (v)
#define READ_ONCE(v) (v)
#define readl(p) (*(p))
#define writel(v,p) (*(p) = (v))
#define memcpy_toio memcpy
#define memcpy_fromio memcpy
#define atomic_set(p,v) (*(p) = (v))
#define atomic_read readl
#define kvmalloc(n,f) malloc(n)
#define kvfree free
static int atomic_cmpxchg(int *p, int old, int val)
{
    int before = *p;
    if (before == old) *p = val;
    return before;
}
static u32 crc32_le(u32 v, const char *p, size_t len)
{
    while (len--) {
        v ^= (u8)*p++;
        for (int i = 0; i < 8; i++)
            v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0);
    }
    return v;
}
static int alt_pstore_dumping, fail, writes;
struct file { char data[SZ_256K + 8]; size_t size; };
static long kernel_write(struct file *f, char *buf, size_t len, loff_t *off)
{
    assert(!*off && f->size + len <= sizeof(f->data));
    writes++;
    memcpy(f->data + f->size, buf, len);
    return fail == 1 ? len - 1 : len;
}
#define vfs_fsync(f,d) (fail == 2)
""" + body + r"""
int main(void)
{
    static struct vermeer_retained ram;
    static struct file f = { .data = "boot", .size = 4 };
    static char log[SZ_256K];
    strcpy(log + sizeof(log) - 5, "tail");
    assert(!alt_pstore_recover(&f));
    retained = &ram;
    ram.phase = VERMEER_PM_TAG | 5;
    alt_pstore_backup(log, sizeof(log));
    assert(ram.len == sizeof(ram.data));
    assert(ram.phase == (VERMEER_PM_TAG | 5));
    ram.len++;
    assert(!alt_pstore_recover(&f));
    ram.len--;
    ram.data[0] ^= 1;
    assert(!alt_pstore_recover(&f));
    ram.data[0] ^= 1;
    alt_pstore_dumping = 1;
    assert(!alt_pstore_recover(&f) && !writes);
    alt_pstore_dumping = 0;
    for (fail = 2; fail; fail--)
        assert(!alt_pstore_recover(&f) && ram.magic && !recovering);
    assert(alt_pstore_recover(&f) && !ram.magic);
    assert(!memcmp(f.data, "boot", 4));
    assert(!strcmp(f.data + f.size + ram.len - 5, "tail"));
    assert(!alt_pstore_recover(&f) && writes == 3);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'retained'
            subprocess.run(['cc', '-Wall', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=harness, text=True, check=True)
            subprocess.run([exe], check=True)
