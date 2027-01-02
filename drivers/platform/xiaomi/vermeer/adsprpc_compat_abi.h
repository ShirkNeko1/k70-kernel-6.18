/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef __VERMEER_ADSPRPC_COMPAT_ABI_H__
#define __VERMEER_ADSPRPC_COMPAT_ABI_H__

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <linux/ioctl.h>
#include <linux/types.h>
#include <stdbool.h>
#include <stddef.h>
#endif

/* Downstream SM8550 (OS4.0.2.0) libcdsprpc.so FastRPC ioctl ABI. */
#define ADSPRPC_DOMAIN_ADSP	0
#define ADSPRPC_DOMAIN_MDSP	1
#define ADSPRPC_DOMAIN_SDSP	2
#define ADSPRPC_DOMAIN_CDSP	3

#define ADSPRPC_INIT_ATTACH		0
#define ADSPRPC_INIT_CREATE		1
#define ADSPRPC_INIT_CREATE_STATIC	2
#define ADSPRPC_INIT_ATTACH_SNS		3

#define ADSPRPC_MMAP_ADD_PAGES		0x1000
#define ADSPRPC_INIT_FILELEN_MAX	(2 * 1024 * 1024)
#define ADSPRPC_MAX_DSP_ATTRIBUTES	256

#define ADSPRPC_SCALARS_LENGTH(sc) \
	((((sc) >> 16) & 0xffU) + (((sc) >> 8) & 0xffU) + \
	 (((sc) >> 4) & 0x0fU) + ((sc) & 0x0fU))

/* Matches downstream remote_arg_t (16 bytes, fd passed separately). */
struct adsprpc_remote_arg {
	__u64 pv;
	__u64 len;
};

struct adsprpc_ioctl_invoke {
	__u32 handle;
	__u32 sc;
	__u64 pra;
};

struct adsprpc_ioctl_invoke_fd {
	struct adsprpc_ioctl_invoke inv;
	__u64 fds;
};

struct adsprpc_ioctl_invoke_attrs {
	struct adsprpc_ioctl_invoke inv;
	__u64 fds;
	__u64 attrs;
};

struct adsprpc_ioctl_invoke_crc {
	struct adsprpc_ioctl_invoke inv;
	__u64 fds;
	__u64 attrs;
	__u64 crc;
};

struct adsprpc_ioctl_invoke_perf {
	struct adsprpc_ioctl_invoke inv;
	__u64 fds;
	__u64 attrs;
	__u64 crc;
	__u64 perf_kernel;
	__u64 perf_dsp;
};

struct adsprpc_ioctl_init {
	__u32 flags;
	__u32 pad;
	__u64 file;
	__s32 filelen;
	__s32 filefd;
	__u64 mem;
	__s32 memlen;
	__s32 memfd;
};

struct adsprpc_ioctl_init_attrs {
	struct adsprpc_ioctl_init init;
	__s32 attrs;
	__u32 siglen;
};

struct adsprpc_ioctl_mmap {
	__s32 fd;
	__u32 flags;
	__u64 vaddrin;
	__u64 size;
	__u64 vaddrout;
};

struct adsprpc_ioctl_munmap {
	__u64 vaddrout;
	__u64 size;
};

struct adsprpc_ioctl_munmap_fd {
	__s32 fd;
	__u32 flags;
	__u64 va;
	__s64 len;
};

struct adsprpc_ioctl_mem_map {
	__s32 version;
	__s32 fd;
	__s32 offset;
	__u32 flags;
	__u64 vaddrin;
	__u64 length;
	__u64 vaddrout;
	__s32 attrs;
	__s32 reserved[4];
};

struct adsprpc_ioctl_mem_unmap {
	__s32 version;
	__s32 fd;
	__u64 vaddr;
	__u64 length;
	__s32 reserved[5];
};

struct adsprpc_ioctl_control {
	__u32 req;
	__u32 data[2];
};

struct adsprpc_ioctl_dsp_info {
	__u32 domain;
	__u32 dsp_caps[7];
};

struct adsprpc_ioctl_dsp_cap {
	__u32 domain;
	__u32 attribute_id;
	__u32 capability;
};

struct adsprpc_ioctl_perf {
	__u64 keys;
	__u32 numkeys;
	__u32 max_len;
	__u64 data;
};

struct adsprpc_ioctl_invoke2 {
	__u32 req;
	__u32 pad;
	__u64 invparam;
	__u32 size;
	__u32 pad2;
};

#define ADSPRPC_IOCTL_INVOKE		_IOWR('R', 1, struct adsprpc_ioctl_invoke)
#define ADSPRPC_IOCTL_MMAP		_IOWR('R', 2, struct adsprpc_ioctl_mmap)
#define ADSPRPC_IOCTL_MUNMAP		_IOWR('R', 3, struct adsprpc_ioctl_munmap)
#define ADSPRPC_IOCTL_INVOKE_FD		_IOWR('R', 4, struct adsprpc_ioctl_invoke_fd)
#define ADSPRPC_IOCTL_SETMODE		_IOWR('R', 5, __u32)
#define ADSPRPC_IOCTL_INIT		_IOWR('R', 6, struct adsprpc_ioctl_init)
#define ADSPRPC_IOCTL_INVOKE_ATTRS	_IOWR('R', 7, struct adsprpc_ioctl_invoke_attrs)
#define ADSPRPC_IOCTL_GETINFO		_IOWR('R', 8, __u32)
#define ADSPRPC_IOCTL_GETPERF		_IOWR('R', 9, struct adsprpc_ioctl_perf)
#define ADSPRPC_IOCTL_INIT_ATTRS	_IOWR('R', 10, struct adsprpc_ioctl_init_attrs)
#define ADSPRPC_IOCTL_INVOKE_CRC	_IOWR('R', 11, struct adsprpc_ioctl_invoke_crc)
#define ADSPRPC_IOCTL_CONTROL		_IOWR('R', 12, struct adsprpc_ioctl_control)
#define ADSPRPC_IOCTL_MUNMAP_FD		_IOWR('R', 13, struct adsprpc_ioctl_munmap_fd)
#define ADSPRPC_IOCTL_MMAP_64		_IOWR('R', 14, struct adsprpc_ioctl_mmap)
#define ADSPRPC_IOCTL_MUNMAP_64		_IOWR('R', 15, struct adsprpc_ioctl_munmap)
#define ADSPRPC_IOCTL_GET_DSP_INFO	_IOWR('R', 16, struct adsprpc_ioctl_dsp_info)
#define ADSPRPC_IOCTL_GET_DSP_CAP	_IOWR('R', 17, struct adsprpc_ioctl_dsp_cap)
#define ADSPRPC_IOCTL_INVOKE2		_IOWR('R', 18, struct adsprpc_ioctl_invoke2)
#define ADSPRPC_IOCTL_MEM_MAP		_IOWR('R', 19, struct adsprpc_ioctl_mem_map)
#define ADSPRPC_IOCTL_MEM_UNMAP		_IOWR('R', 20, struct adsprpc_ioctl_mem_unmap)
#define ADSPRPC_IOCTL_INVOKE_PERF	_IOWR('R', 21, struct adsprpc_ioctl_invoke_perf)

_Static_assert(sizeof(struct adsprpc_remote_arg) == 16, "remote_arg size");
_Static_assert(ADSPRPC_IOCTL_INVOKE == 0xc0105201U, "INVOKE ioctl");
_Static_assert(ADSPRPC_IOCTL_MMAP == 0xc0205202U, "MMAP ioctl");
_Static_assert(ADSPRPC_IOCTL_MUNMAP == 0xc0105203U, "MUNMAP ioctl");
_Static_assert(ADSPRPC_IOCTL_INVOKE_FD == 0xc0185204U, "INVOKE_FD ioctl");
_Static_assert(ADSPRPC_IOCTL_SETMODE == 0xc0045205U, "SETMODE ioctl");
_Static_assert(ADSPRPC_IOCTL_INIT == 0xc0285206U, "INIT ioctl");
_Static_assert(ADSPRPC_IOCTL_INVOKE_ATTRS == 0xc0205207U, "INVOKE_ATTRS ioctl");
_Static_assert(ADSPRPC_IOCTL_GETINFO == 0xc0045208U, "GETINFO ioctl");
_Static_assert(ADSPRPC_IOCTL_GETPERF == 0xc0185209U, "GETPERF ioctl");
_Static_assert(ADSPRPC_IOCTL_INIT_ATTRS == 0xc030520aU, "INIT_ATTRS ioctl");
_Static_assert(ADSPRPC_IOCTL_INVOKE_CRC == 0xc028520bU, "INVOKE_CRC ioctl");
_Static_assert(ADSPRPC_IOCTL_CONTROL == 0xc00c520cU, "CONTROL ioctl");
_Static_assert(ADSPRPC_IOCTL_MUNMAP_FD == 0xc018520dU, "MUNMAP_FD ioctl");
_Static_assert(ADSPRPC_IOCTL_MMAP_64 == 0xc020520eU, "MMAP_64 ioctl");
_Static_assert(ADSPRPC_IOCTL_MUNMAP_64 == 0xc010520fU, "MUNMAP_64 ioctl");
_Static_assert(ADSPRPC_IOCTL_GET_DSP_INFO == 0xc0205210U, "GET_DSP_INFO ioctl");
_Static_assert(ADSPRPC_IOCTL_GET_DSP_CAP == 0xc00c5211U, "GET_DSP_CAP ioctl");
_Static_assert(ADSPRPC_IOCTL_INVOKE2 == 0xc0185212U, "INVOKE2 ioctl");
_Static_assert(ADSPRPC_IOCTL_MEM_MAP == 0xc0405213U, "MEM_MAP ioctl");
_Static_assert(ADSPRPC_IOCTL_MEM_UNMAP == 0xc0305214U, "MEM_UNMAP ioctl");
_Static_assert(ADSPRPC_IOCTL_INVOKE_PERF == 0xc0385215U, "INVOKE_PERF ioctl");

static inline bool adsprpc_domain_is_cdsp(__u32 domain)
{
	return domain == ADSPRPC_DOMAIN_CDSP;
}

static inline bool adsprpc_domain_is_supported(__u32 domain)
{
	return domain == ADSPRPC_DOMAIN_ADSP || domain == ADSPRPC_DOMAIN_CDSP;
}

/*
 * Downstream uses filefd == -1 to mean "read ELF from user buffer init.file".
 * Mainline fastrpc_init_create_process() checks (filelen && filefd) and would
 * treat -1 as a dma-buf fd (-EBADF), so normalize negative fds to 0.
 */
static inline __s32 adsprpc_sanitize_filefd(__s32 filefd)
{
	return filefd < 0 ? 0 : filefd;
}

static inline bool adsprpc_init_file_valid(__s32 filelen, __s32 filefd,
					   __u64 file)
{
	if (filelen < 0 || filelen > ADSPRPC_INIT_FILELEN_MAX)
		return false;
	if (filelen > 0 && filefd <= 0 && !file)
		return false;
	return true;
}

#endif /* __VERMEER_ADSPRPC_COMPAT_ABI_H__ */
