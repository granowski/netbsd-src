/* Standalone, restricted APFS path resolution. */
#ifndef _LIBSA_APFS_BOOT_PATH_H_
#define _LIBSA_APFS_BOOT_PATH_H_

#include "apfs_boot_file.h"

/* ctx points to an int, set nonzero if a key cannot be compared safely. */
int apfs_boot_path_compare(void *, const void *, size_t, const void *, size_t);

/*
 * Resolve a nonempty relative path, or an absolute path, from root_oid.
 * The caller must establish an unencrypted case-sensitive volume with hashed
 * directory keys. Only printable ASCII components are supported; empty,
 * dot, dot-dot and trailing components are rejected. No symlinks are
 * followed. The final inode must be a regular file supported by boot_file.
 * Tree reads are not authenticated. Scratch and outputs must not overlap
 * the path or other inputs. Outputs are unchanged on failure.
 * The supplied tree's comparator is replaced for this operation.
 */
enum apfs_boot_tree_status apfs_boot_path_resolve(
    const struct apfs_boot_file_tree *, uint64_t, const char *, size_t,
    uint64_t *, struct apfs_boot_file_inode *);

#endif