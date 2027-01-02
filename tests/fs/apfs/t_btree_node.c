/*	$NetBSD$	*/

/*
 * Host-side test of the B-tree node writer of the APFS driver
 * (apfs_btree_write_node_entries and the table sizing it uses).
 *
 * run_t_btree_node.sh cuts the code out of sys/fs/apfs/apfs_btree.c (between
 * the APFS_BTN_* markers); this file includes the result.
 *
 * The rule under test comes from macOS's fsck_apfs 12.7.6, which rejects a
 * node whose table of contents is smaller than macOS reserves ("invalid
 * btn_table_space"). The sizes below were decoded from a disk formatted by
 * macOS: every object-map node (16 + 16 byte records) has a 448 byte table,
 * every free-queue node (16 + 8 byte records) 576 bytes, however few records
 * it holds. File-tree nodes (variable size records) grow in steps of eight
 * entries. A node that is full takes the room back for its records.
 */

#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs_internal.h"

#include "btn.inc"

static int failures;
static int checks;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

#define BS 4096

static struct apfsmount amp;
static uint8_t blk[BS];

struct rec {
	uint8_t key[256];
	uint8_t val[256];
};

static btree_info_t
mkinfo(uint32_t ksz, uint32_t vsz)
{
	btree_info_t i;

	memset(&i, 0, sizeof(i));
	i.bt_key_size = htole32(ksz);
	i.bt_val_size = htole32(vsz);
	return i;
}

/* Write n records of the given sizes and return the writer's result. */
static int
write_node(uint16_t flags, uint32_t n, uint32_t ksz, uint32_t vsz,
    const btree_info_t *info)
{
	static struct rec recs[200];
	static struct apfs_btree_entry_ref refs[200];

	for (uint32_t i = 0; i < n; i++) {
		memset(&recs[i], 0, sizeof(recs[i]));
		recs[i].key[0] = (uint8_t)i;
		recs[i].val[0] = (uint8_t)i;
		refs[i].key = recs[i].key;
		refs[i].key_len = ksz;
		refs[i].val = recs[i].val;
		refs[i].val_len = vsz;
	}
	return apfs_btree_write_node_entries(&amp, blk, flags, 0, refs, n, info);
}

#define NODE	((btree_node_phys_t *)blk)
#define TABLE	le16toh(NODE->btn_table_space_len)
#define FREE	le16toh(NODE->btn_free_space_len)

/*
 * The table, the keys, the free space and the values add up to the node
 * (less the btree_info_t of a root), which fsck_apfs checks.
 */
static bool
sums_up(uint16_t flags, uint32_t n, uint32_t ksz, uint32_t vsz)
{
	uint32_t room = BS - sizeof(btree_node_phys_t) -
	    ((flags & BTNODE_ROOT) ? sizeof(btree_info_t) : 0);

	return TABLE + n * ksz + FREE + n * vsz == room &&
	    le16toh(NODE->btn_free_space_off) == n * ksz;
}

int
main(void)
{
	const uint16_t omap_root = BTNODE_ROOT | BTNODE_LEAF |
	    BTNODE_FIXED_KV_SIZE;
	const uint16_t leaf = BTNODE_LEAF | BTNODE_FIXED_KV_SIZE;
	btree_info_t omap = mkinfo(16, 16), fq = mkinfo(16, 8);
	uint32_t room;

	amp.am_block_size = BS;
	CHECK(sizeof(btree_node_phys_t) == 56);

	/* newfs_apfs's object-map root at XID 1: one record, 448 bytes. */
	CHECK(write_node(omap_root, 1, 16, 16, &omap) == 0);
	CHECK(TABLE == 448);
	CHECK(FREE == 3520);
	CHECK(sums_up(omap_root, 1, 16, 16));
	CHECK(le32toh(NODE->btn_nkeys) == 1);
	CHECK(le16toh(NODE->btn_key_free_list_off) == BTOFF_INVALID);
	CHECK(le16toh(NODE->btn_val_free_list_off) == BTOFF_INVALID);

	/* The driver's later object-map roots (XID 2 and 3 had 8 and 12). */
	for (uint32_t n = 1; n <= 111; n++) {
		CHECK(write_node(omap_root, n, 16, 16, &omap) == 0);
		CHECK(TABLE == 448);
		CHECK(sums_up(omap_root, n, 16, 16));
	}
	/* 111 records fill the node exactly; a 112th does not fit. */
	CHECK(write_node(omap_root, 111, 16, 16, &omap) == 0 && FREE == 0);
	CHECK(write_node(omap_root, 112, 16, 16, &omap) == ENOSPC);

	/* Non-root fixed-size leaf: no info is passed, sizes come from the
	 * first record. */
	CHECK(write_node(leaf, 3, 16, 16, NULL) == 0);
	CHECK(TABLE == 448);
	CHECK(sums_up(leaf, 3, 16, 16));

	/* Free queue, empty and non-empty: 576 bytes. */
	CHECK(write_node(omap_root, 0, 16, 8, &fq) == 0);
	CHECK(TABLE == 576);
	CHECK(FREE == 3424);
	CHECK(sums_up(omap_root, 0, 16, 8));
	CHECK(write_node(omap_root, 9, 16, 8, &fq) == 0);
	CHECK(TABLE == 576);
	CHECK(sums_up(omap_root, 9, 16, 8));
	CHECK(write_node(leaf, 5, 16, 8, NULL) == 0);
	CHECK(TABLE == 576);
	CHECK(sums_up(leaf, 5, 16, 8));

	/* File tree: variable size records, eight entries at a time. */
	CHECK(write_node(BTNODE_LEAF, 0, 20, 30, NULL) == 0 && TABLE == 64);
	CHECK(write_node(BTNODE_LEAF, 4, 20, 30, NULL) == 0 && TABLE == 64);
	CHECK(write_node(BTNODE_LEAF, 8, 20, 30, NULL) == 0 && TABLE == 64);
	CHECK(write_node(BTNODE_LEAF, 9, 20, 30, NULL) == 0 && TABLE == 128);
	CHECK(write_node(BTNODE_LEAF, 17, 20, 30, NULL) == 0 && TABLE == 192);
	CHECK(le32toh(NODE->btn_nkeys) == 17);

	/*
	 * A nearly full node gives the table back to its records. One record
	 * that takes everything but the 8 byte table entry of a leaf.
	 */
	room = BS - sizeof(btree_node_phys_t) - sizeof(btree_toc_entry_t);
	CHECK(write_node(BTNODE_LEAF, 1, 20, room - 20, NULL) == 0);
	CHECK(TABLE == sizeof(btree_toc_entry_t));
	CHECK(FREE == 0);
	/* One byte more does not fit. */
	CHECK(write_node(BTNODE_LEAF, 1, 20, room - 19, NULL) == ENOSPC);

	/* Half full: the table keeps what the records leave. */
	CHECK(write_node(BTNODE_LEAF, 2, 20, 1000, NULL) == 0);
	CHECK(TABLE == 64);
	CHECK(FREE == BS - 56 - 64 - 2 * 1020);

	printf("%d checks, %d failure(s)\n", checks, failures);
	return failures ? 1 : 0;
}
