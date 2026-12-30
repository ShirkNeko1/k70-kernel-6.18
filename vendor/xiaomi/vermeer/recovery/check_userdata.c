// SPDX-License-Identifier: GPL-2.0-only
/* Read-only preflight for the Vermeer TWRP userdata formatter. */
#include <endian.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define MAPPER "/dev/block/mapper/userdata"
#define PHYSICAL "/dev/block/by-name/userdata"
#define BLOCK 4096U
#define ORIGINAL 0x1499U
#define COMPRESSED 0x3499U

static void require(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "userdata preflight failed: %s\n", what);
		exit(EXIT_FAILURE);
	}
}

static uint32_t get32(const unsigned char *data)
{
	uint32_t n;

	memcpy(&n, data, sizeof(n));
	return le32toh(n);
}

static int valid_superblocks(const unsigned char *blocks, uint64_t bytes,
			     uint32_t features)
{
	const unsigned char *sb = blocks + 1024;
	uint64_t count;

	memcpy(&count, sb + 36, sizeof(count));
	return !memcmp(sb, sb + BLOCK, BLOCK - 1024) &&
		get32(sb) == 0xf2f52010 && get32(sb + 16) == 12 &&
		get32(sb + 20) == 9 && le64toh(count) == bytes / BLOCK &&
		get32(sb + 2180) == features;
}

/* dm-default-key omits the key from STATUSTYPE_TABLE. Never log that table. */
static int valid_table(struct dm_ioctl *io, size_t capacity, dev_t mapper,
		       dev_t raw, uint64_t bytes)
{
	const struct dm_target_spec *target;
	char expected[160];
	size_t offset = io->data_start;
	int len;

	if (io->data_size > capacity || offset < sizeof(*io) ||
	    offset % 8 || offset + sizeof(*target) > io->data_size ||
	    io->dev != mapper || mapper == raw || io->target_count != 1 ||
	    !(io->flags & DM_ACTIVE_PRESENT_FLAG) ||
	    (io->flags & (DM_SUSPEND_FLAG | DM_READONLY_FLAG |
			  DM_INACTIVE_PRESENT_FLAG | DM_BUFFER_FULL_FLAG)))
		return 0;
	target = (const void *)((const char *)io + offset);
	if (target->sector_start || target->length != bytes / 512 ||
	    strncmp(target->target_type, "default-key", DM_MAX_TYPE_NAME))
		return 0;
	len = snprintf(expected, sizeof(expected),
		       "aes-xts-plain64 - 0 %u:%u 0 4 allow_discards "
		       "sector_size:4096 iv_large_sectors wrappedkey_v0",
		       major(raw), minor(raw));
	return len > 0 && (size_t)len < sizeof(expected) &&
		offset + sizeof(*target) + len + 1 <= io->data_size &&
		!memcmp(target + 1, expected, len + 1);
}

int main(int argc, char **argv)
{
	union {
		struct dm_ioctl io;
		unsigned char buffer[4096];
	} response = { .io = { .version = { 4, 0, 0 }, .name = "userdata",
		.data_size = sizeof(response), .data_start = sizeof(struct dm_ioctl),
		.flags = DM_STATUS_TABLE_FLAG } };
	struct stat raw, mapped;
	unsigned char blocks[2 * BLOCK];
	uint64_t bytes, raw_bytes;
	int sector, ro, control, fd, physical, check_new, exclusive;

	require(argc == 2 && (!strcmp(argv[1], "mounted") ||
		!strcmp(argv[1], "offline") || !strcmp(argv[1], "created")),
		"mode must be mounted, offline or created");
	check_new = !strcmp(argv[1], "created");
	exclusive = strcmp(argv[1], "mounted") != 0;
	control = open("/dev/device-mapper", O_RDONLY | O_CLOEXEC);
	require(control >= 0, "device-mapper control");
	physical = open(PHYSICAL, O_RDONLY | O_CLOEXEC);
	require(physical >= 0 && !fstat(physical, &raw) && S_ISBLK(raw.st_mode) &&
		!ioctl(physical, BLKGETSIZE64, &raw_bytes), "userdata block device");
	close(physical);
	fd = open(MAPPER, O_RDONLY | O_CLOEXEC | (exclusive ? O_EXCL : 0));
	require(fd >= 0 && !fstat(fd, &mapped) && S_ISBLK(mapped.st_mode),
		"mapped userdata missing or busy");
	require(!ioctl(fd, BLKGETSIZE64, &bytes) && bytes == raw_bytes &&
		bytes >= (1ULL << 30) && !(bytes % BLOCK) &&
		!ioctl(fd, BLKSSZGET, &sector) && sector == BLOCK &&
		!ioctl(fd, BLKROGET, &ro) && !ro, "geometry or read-only mapping");
	require(!ioctl(control, DM_TABLE_STATUS, &response.io), "read live DM table");
	require(valid_table(&response.io, sizeof(response), mapped.st_rdev, raw.st_rdev,
			    bytes), "unexpected live mapping or encryption policy");
	require(pread(fd, blocks, sizeof(blocks), 0) == sizeof(blocks) &&
		valid_superblocks(blocks, bytes, check_new ? COMPRESSED : ORIGINAL),
		"F2FS superblocks, size or features");
	close(fd);
	close(control);
	puts(check_new ? "Verified encrypted F2FS with compression" :
			 "Verified original encrypted F2FS");
	return 0;
}
