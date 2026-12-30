/* Standalone APFS volume bootstrap. */
#ifndef _LIBSA_APFS_BOOT_VOLUME_H_
#define _LIBSA_APFS_BOOT_VOLUME_H_

#include "apfs_boot_omap.h"

enum apfs_boot_volume_status {
	APFS_BOOT_VOLUME_OK, APFS_BOOT_VOLUME_NOT_FOUND,
	APFS_BOOT_VOLUME_ARGUMENT, APFS_BOOT_VOLUME_IO,
	APFS_BOOT_VOLUME_CORRUPT, APFS_BOOT_VOLUME_UNSUPPORTED
};

struct apfs_boot_volume_info {
	uint64_t block_count, xid, volume_oid, volume_block;
	uint64_t omap_root, root_oid, root_block;
	uint32_t block_size;
};

/*
 * nx is the complete selected checkpoint superblock, not block zero unless
 * that is the selected checkpoint. extent is the container size in bytes;
 * index selects nx_fs_oid[index]. read fills one container-relative block.
 * scratch has at least length bytes and is distinct from nx, out and ctx.
 * The medium must remain stable. out is unchanged on failure.
 *
 * Supports container feature masks 0/0 and incompatibility bit 2; volume
 * feature bit 2, no read-only features, incompatibility bits 1 and 8, and
 * fs_flags exactly 1 (unencrypted). Only fixed-size physical object-map trees
 * and a virtual, unsealed filesystem root are supported. Map values must be
 * single-block, header-bearing objects. Only traversed map paths and the root
 * header are validated; no authenticity, full-tree or checkpoint selection is
 * implied. Filesystem tree lookups require a suitable name comparator.
 * Link with apfs_probe.c and apfs_boot_omap.c.
 */
enum apfs_boot_volume_status apfs_boot_volume_open(const void *, size_t,
    uint64_t, unsigned, apfs_boot_omap_read_fn, void *, void *,
    struct apfs_boot_volume_info *);

#endif