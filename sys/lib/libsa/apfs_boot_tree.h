/* Read-only standalone APFS filesystem B-tree lookup. */
#ifndef _LIBSA_APFS_BOOT_TREE_H_
#define _LIBSA_APFS_BOOT_TREE_H_

#include "apfs_boot_omap.h"

enum apfs_boot_tree_status {
	APFS_BOOT_TREE_OK, APFS_BOOT_TREE_NOT_FOUND, APFS_BOOT_TREE_ARGUMENT,
	APFS_BOOT_TREE_IO, APFS_BOOT_TREE_CORRUPT, APFS_BOOT_TREE_UNSUPPORTED
};

/* Compare two complete on-disk keys in filesystem-tree order. */
typedef int (*apfs_boot_tree_compare_fn)(void *, const void *, size_t,
    const void *, size_t);

struct apfs_boot_tree_result {
	const void *key, *value;
	size_t key_size, value_size;
};

/*
 * Exact lookup in a virtual, unencrypted, non-hashed filesystem tree.
 * omap_root is the physical root of the volume OMAP B-tree; root_oid and
 * child pointers are virtual OIDs resolved at xid. read_block must fill a
 * complete block. scratch has block_size bytes and must not overlap inputs,
 * output, or callback contexts. Returned pointers refer to scratch and remain
 * valid until it is reused. out is unchanged on failure.
 *
 * The comparator must safely handle arbitrary nonempty on-disk key bytes,
 * implement the tree's total ordering (including name collation), and not
 * modify scratch. Only the search path and ordering within its nodes are
 * checked; this is not a full tree validator or an authenticity check.
 */
enum apfs_boot_tree_status apfs_boot_tree_lookup(apfs_boot_omap_read_fn,
    void *, void *, size_t, uint64_t, uint64_t, uint64_t, uint64_t,
    apfs_boot_tree_compare_fn, void *, const void *, size_t,
    struct apfs_boot_tree_result *);

/* Greatest key <= search key; same lifetime and comparator contract as above.
 * Assumes internal keys are lower bounds for their nonempty subtrees. */
enum apfs_boot_tree_status apfs_boot_tree_predecessor(apfs_boot_omap_read_fn,
    void *, void *, size_t, uint64_t, uint64_t, uint64_t, uint64_t,
    apfs_boot_tree_compare_fn, void *, const void *, size_t,
    struct apfs_boot_tree_result *);

#endif