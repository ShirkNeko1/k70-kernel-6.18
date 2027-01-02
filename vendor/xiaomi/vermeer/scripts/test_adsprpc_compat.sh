#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Verify downstream SM8550 adsprpc ioctl ABI layout and sanitization helpers.
set -euo pipefail
cd "$(dirname "$0")/../../../.."
bin=$(mktemp)
trap 'rm -f -- "$bin"' EXIT
gcc -std=c11 -Wall -Wextra -Werror -x c - -o "$bin" <<'C'
#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include "drivers/platform/xiaomi/vermeer/adsprpc_compat_abi.h"

int main(void)
{
	/* Field offsets verified against OS4.0.2.0 libcdsprpc.so disassembly. */
	assert(sizeof(struct adsprpc_ioctl_invoke) == 16);
	assert(offsetof(struct adsprpc_ioctl_invoke, pra) == 8);
	assert(sizeof(struct adsprpc_ioctl_invoke_fd) == 24);
	assert(offsetof(struct adsprpc_ioctl_invoke_fd, fds) == 16);
	assert(sizeof(struct adsprpc_ioctl_invoke_attrs) == 32);
	assert(offsetof(struct adsprpc_ioctl_invoke_attrs, attrs) == 24);
	assert(sizeof(struct adsprpc_ioctl_invoke_crc) == 40);
	assert(offsetof(struct adsprpc_ioctl_invoke_crc, crc) == 32);
	assert(sizeof(struct adsprpc_ioctl_invoke_perf) == 56);
	assert(offsetof(struct adsprpc_ioctl_invoke_perf, perf_kernel) == 40);
	assert(offsetof(struct adsprpc_ioctl_invoke_perf, perf_dsp) == 48);

	assert(sizeof(struct adsprpc_ioctl_init) == 40);
	assert(offsetof(struct adsprpc_ioctl_init, file) == 8);
	assert(offsetof(struct adsprpc_ioctl_init, filelen) == 16);
	assert(offsetof(struct adsprpc_ioctl_init, filefd) == 20);
	assert(offsetof(struct adsprpc_ioctl_init, mem) == 24);
	assert(offsetof(struct adsprpc_ioctl_init, memlen) == 32);
	assert(offsetof(struct adsprpc_ioctl_init, memfd) == 36);
	assert(sizeof(struct adsprpc_ioctl_init_attrs) == 48);
	assert(offsetof(struct adsprpc_ioctl_init_attrs, attrs) == 40);
	assert(offsetof(struct adsprpc_ioctl_init_attrs, siglen) == 44);

	assert(sizeof(struct adsprpc_ioctl_mmap) == 32);
	assert(sizeof(struct adsprpc_ioctl_munmap) == 16);
	assert(sizeof(struct adsprpc_ioctl_munmap_fd) == 24);
	assert(offsetof(struct adsprpc_ioctl_munmap_fd, fd) == 0);
	assert(offsetof(struct adsprpc_ioctl_munmap_fd, flags) == 4);
	assert(offsetof(struct adsprpc_ioctl_munmap_fd, va) == 8);
	assert(offsetof(struct adsprpc_ioctl_munmap_fd, len) == 16);
	assert(sizeof(struct adsprpc_ioctl_mem_map) == 64);
	assert(sizeof(struct adsprpc_ioctl_mem_unmap) == 48);
	assert(sizeof(struct adsprpc_ioctl_dsp_info) == 32);
	assert(offsetof(struct adsprpc_ioctl_dsp_info, dsp_caps) == 4);
	assert(sizeof(struct adsprpc_ioctl_dsp_cap) == 12);
	assert(offsetof(struct adsprpc_ioctl_dsp_cap, attribute_id) == 4);
	assert(offsetof(struct adsprpc_ioctl_dsp_cap, capability) == 8);
	assert(sizeof(struct adsprpc_ioctl_control) == 12);
	assert(sizeof(struct adsprpc_ioctl_invoke2) == 24);

	assert(!adsprpc_domain_is_cdsp(ADSPRPC_DOMAIN_ADSP));
	assert(!adsprpc_domain_is_cdsp(ADSPRPC_DOMAIN_MDSP));
	assert(!adsprpc_domain_is_cdsp(ADSPRPC_DOMAIN_SDSP));
	assert(adsprpc_domain_is_cdsp(ADSPRPC_DOMAIN_CDSP));
	assert(!adsprpc_domain_is_cdsp(4));
	assert(!adsprpc_domain_is_cdsp(UINT_MAX));

	assert(adsprpc_domain_is_supported(ADSPRPC_DOMAIN_ADSP));
	assert(!adsprpc_domain_is_supported(ADSPRPC_DOMAIN_MDSP));
	assert(!adsprpc_domain_is_supported(ADSPRPC_DOMAIN_SDSP));
	assert(adsprpc_domain_is_supported(ADSPRPC_DOMAIN_CDSP));
	assert(!adsprpc_domain_is_supported(4));
	assert(!adsprpc_domain_is_supported(UINT_MAX));

	assert(adsprpc_sanitize_filefd(-1) == 0);
	assert(adsprpc_sanitize_filefd(-9) == 0);
	assert(adsprpc_sanitize_filefd(INT_MIN) == 0);
	assert(adsprpc_sanitize_filefd(0) == 0);
	assert(adsprpc_sanitize_filefd(7) == 7);

	assert(adsprpc_init_file_valid(0, 0, 0));
	assert(adsprpc_init_file_valid(1024, 0, 0x10000ULL));
	assert(adsprpc_init_file_valid(ADSPRPC_INIT_FILELEN_MAX, 5, 0));
	assert(!adsprpc_init_file_valid(-1, 5, 0x10000ULL));
	assert(!adsprpc_init_file_valid(ADSPRPC_INIT_FILELEN_MAX + 1, 5, 0x10000ULL));
	assert(!adsprpc_init_file_valid(1024, 0, 0));

	assert(ADSPRPC_SCALARS_LENGTH(0) == 0);
	assert(ADSPRPC_SCALARS_LENGTH(0x00ff00ffU) == 255 + 15 + 15);
	assert(ADSPRPC_SCALARS_LENGTH(0x00ffffffU) == 255 + 255 + 15 + 15);
	assert(ADSPRPC_SCALARS_LENGTH(0x04010213U) == 1 + 2 + 1 + 3);

	puts("adsprpc compat ABI test passed");
	return 0;
}
C
"$bin"
