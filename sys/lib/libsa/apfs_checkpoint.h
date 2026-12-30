/* Conservative standalone, read-only APFS checkpoint selection. */
#ifndef _LIBSA_APFS_CHECKPOINT_H_
#define _LIBSA_APFS_CHECKPOINT_H_

#include <stddef.h>
#include <stdint.h>

/* Return zero only after reading exactly one whole block. */
typedef int (*apfs_checkpoint_read_fn)(void *, uint64_t, void *, size_t);

struct apfs_checkpoint_info {
	uint64_t block;
	uint64_t xid;
};

/*
 * block0 is a complete, immutable block-zero superblock.  work1 and work2
 * are distinct, non-overlapping buffers of at least block_size bytes; neither
 * may overlap block0 or out. extent is the container size in bytes.  read
 * receives a container-relative block number. The medium must remain stable.
 * Returns zero on success, nonzero otherwise; out changes only on success.
 * This validates only the restricted checkpoint layout implemented here,
 * not the filesystem or its bootability.
 */
int apfs_checkpoint_select(const void *, size_t, uint64_t,
    apfs_checkpoint_read_fn, void *, void *, void *, size_t,
    struct apfs_checkpoint_info *);

#endif