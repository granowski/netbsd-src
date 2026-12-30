/* Standalone, read-only APFS file records. */
#ifndef _LIBSA_APFS_BOOT_FILE_H_
#define _LIBSA_APFS_BOOT_FILE_H_

#include "apfs_boot_tree.h"

/*
 * Caller must establish an unencrypted, case-sensitive volume and provide
 * its exact filesystem-key comparator. Component keys include the APFS name
 * 22-bit hash supplied by the caller; only printable ASCII components are
 * accepted. Only hashed directory keys and directory values without extended
 * fields are supported. The caller handles traversal and verifies that parent
 * components are directories. Scratch is one block, disjoint from all other
 * inputs and outputs. Tree and data reads are not authenticated.
 * The caller supplies a comparator for the entire filesystem tree, safely
 * handling arbitrary nonempty malformed keys, ordering numeric object IDs,
 * record types, and extent logical offsets as little-endian integers, and
 * implementing the volume's directory-name collation and all other key types.
 * A bytewise comparator is not sufficient. apfs_boot_path_resolve's private
 * comparator is not exported and cannot be passed to these functions.
 * Holes, encrypted extents and non-block-aligned extents are not supported.
 */
struct apfs_boot_file_tree {
	apfs_boot_omap_read_fn read;
	void *context;
	void *scratch;
	size_t block_size;
	uint64_t blocks, omap_root, root_oid, xid;
	apfs_boot_tree_compare_fn compare;
	void *compare_context;
};

struct apfs_boot_file_inode {
	uint64_t stream_id, size;
};

struct apfs_boot_file_extent {
	uint64_t logical, length, physical;
};

enum apfs_boot_tree_status apfs_boot_file_component(
    const struct apfs_boot_file_tree *, uint64_t, const char *, size_t,
    uint32_t, uint64_t *);
enum apfs_boot_tree_status apfs_boot_file_inode(
    const struct apfs_boot_file_tree *, uint64_t, struct apfs_boot_file_inode *);
enum apfs_boot_tree_status apfs_boot_file_extent(
    const struct apfs_boot_file_tree *, uint64_t, uint64_t,
    struct apfs_boot_file_extent *);
/* Reads only within one validated extent and the inode's EOF. A short read
 * can indicate either limit. On I/O failure, *done is the number copied;
 * on argument failure it is unchanged. The output may be partially modified. */
enum apfs_boot_tree_status apfs_boot_file_read_extent(
    const struct apfs_boot_file_tree *, const struct apfs_boot_file_inode *,
    const struct apfs_boot_file_extent *, uint64_t, void *, size_t, size_t *);

/* Read across extents from offset, including offsets at or beyond EOF.
 * Missing extents and holes return NOT_FOUND; unsupported encodings fail
 * closed. On failure *done counts bytes copied, except for argument errors,
 * which leave it unchanged. The output may be partially modified. */
enum apfs_boot_tree_status apfs_boot_file_read(
    const struct apfs_boot_file_tree *, const struct apfs_boot_file_inode *,
    uint64_t, void *, size_t, size_t *);

#endif