/* Standalone physical APFS object-map B-tree lookup. */
#ifndef _LIBSA_APFS_BOOT_OMAP_H_
#define _LIBSA_APFS_BOOT_OMAP_H_

#include <stddef.h>
#include <stdint.h>

enum apfs_boot_omap_status {
	APFS_BOOT_OMAP_OK, APFS_BOOT_OMAP_NOT_FOUND,
	APFS_BOOT_OMAP_ARGUMENT, APFS_BOOT_OMAP_IO,
	APFS_BOOT_OMAP_CORRUPT, APFS_BOOT_OMAP_UNSUPPORTED
};

struct apfs_boot_omap_value {
	uint64_t xid;
	uint64_t paddr;
	uint32_t size;
	uint32_t flags;
};

/*
 * read_block returns zero only after filling exactly one complete block.
 * root and all child pointers are container-relative physical block numbers.
 * scratch has at least block_size bytes and must not overlap out or context.
 * The caller supplies a trusted container block count and selected tree root.
 * out is unchanged on failure; deleted records are returned with flag bit 0.
 * Only fixed-size, physical, unencrypted, non-hashed omap trees are supported.
 * This validates the search path, not the entire tree or mapped objects.
 */
typedef int (*apfs_boot_omap_read_fn)(void *, uint64_t, void *, size_t);
enum apfs_boot_omap_status apfs_boot_omap_lookup(apfs_boot_omap_read_fn,
    void *, void *, size_t, uint64_t, uint64_t, uint64_t, uint64_t,
    struct apfs_boot_omap_value *);

#endif