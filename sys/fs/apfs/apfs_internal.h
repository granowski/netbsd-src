/*	$NetBSD$	*/

#ifndef _FS_APFS_APFS_INTERNAL_H_
#define _FS_APFS_APFS_INTERNAL_H_

#include "apfs.h"

/* Address validation shared by Space Manager and reservation paths. */
bool apfs_spaceman_paddr_valid(struct apfsmount *, uint64_t);

/* Transaction services consumed by Space Manager and spill management. */
void apfs_span_append(apfs_free_span_t **, uint32_t *, uint32_t *,
	apfs_paddr_t, uint64_t);
bool apfs_paddr_in_xp_data(struct apfsmount *, uint64_t);
int apfs_tx_alloc_ephemeral(apfs_tx_t *, apfs_paddr_t *);
void apfs_spill_replace(apfs_tx_t *);
void apfs_resv_commit(struct apfsmount *, apfs_resv_tx_t *);

/* B-tree entry view shared with the Space Manager's free-queue writer. */
struct apfs_btree_entry_ref {
	void *key;
	size_t key_len;
	void *val;
	size_t val_len;
};

/* B-tree traversal and mutation state is private to the implementation. */
#define APFS_BTREE_MAX_DEPTH 16
typedef struct apfs_btree_path_entry {
	apfs_paddr_t    pe_paddr;
	oid_t           pe_oid;
	uint32_t        pe_idx;
	uint32_t        pe_flags;
} apfs_btree_path_entry_t;

typedef struct apfs_btree_path {
	uint32_t                bp_depth;
	apfs_btree_path_entry_t bp_entries[APFS_BTREE_MAX_DEPTH];
} apfs_btree_path_t;

/* Transaction-aware OMap lookup used while resolving B-tree node OIDs. */
int apfs_omap_lookup_internal(struct apfsmount *, apfs_tx_t *, oid_t, oid_t,
    xid_t, apfs_paddr_t *);
bool apfs_tx_owns_block(apfs_tx_t *, apfs_paddr_t);
void apfs_tx_remove_mapping(apfs_tx_t *, oid_t, oid_t);

/* B-tree traversal entry point into the private key validator/comparator. */
int apfs_btree_key_compare(const struct apfsmount *, uint32_t, const void *,
	size_t, const void *, size_t, unsigned, int *);
void apfs_btree_info_note(btree_info_t *, size_t, size_t);

/* Build a B-tree node from entries; caller supplies a block-sized buffer. */
int apfs_btree_write_node_entries(struct apfsmount *, void *, uint16_t,
    uint16_t, const struct apfs_btree_entry_ref *, uint32_t,
    const btree_info_t *);

#endif /* _FS_APFS_APFS_INTERNAL_H_ */


