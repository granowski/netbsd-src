/*	$NetBSD$	*/

/*
 * Host-side test of two small helpers of the APFS driver:
 *
 *  - apfs_omap_prune_old: after a new object-map record is inserted, the
 *    records of older XIDs for the same object are removed. The driver frees
 *    the block of every replaced object version, so a record left behind
 *    points at a free block, and fsck_apfs reports "underallocation
 *    detected" (seen on a NetBSD-written disk: oid 1026 at XID 1 -> block
 *    1976, oid 1028 at XID 1 -> block 1979).
 *  - apfs_btree_info_note: the longest key and value of a root only grow
 *    (fsck_apfs: "invalid btn_btree.bt_longest_key (expected 25, actual 24)").
 *
 * run_t_omap_prune.sh cuts the production helpers from apfs_omap.c,
 * apfs_btree.c, and the remaining private B-tree support in apfs_subr.c.
 * The B-tree is replaced by a sorted array with the same search rule (the
 * record at or below the key) and an exact remove.
 */

#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

static int failures;
static int checks;

/* The same layout as in apfs_subr.c (APFS_BTN block). */
struct apfs_btree_entry_ref {
	void *key;
	size_t key_len;
	void *val;
	size_t val_len;
};

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

struct rec {
	uint64_t oid, xid, paddr;
};

static struct rec tree[64];
static unsigned ntree;
static int fail_remove_after;	/* remove fails once this many succeeded */
static int removed;

static void
tree_reset(void)
{
	ntree = 0;
	fail_remove_after = -1;
	removed = 0;
}

static void
tree_add(uint64_t oid, uint64_t xid, uint64_t paddr)
{
	unsigned i = ntree++;

	while (i > 0 && (tree[i - 1].oid > oid ||
	    (tree[i - 1].oid == oid && tree[i - 1].xid > xid))) {
		tree[i] = tree[i - 1];
		i--;
	}
	tree[i].oid = oid;
	tree[i].xid = xid;
	tree[i].paddr = paddr;
}

/* The record at or below the key; ENOENT when there is none. */
int
apfs_btree_search(struct apfsmount *amp, oid_t omap_oid, oid_t tree_oid,
    void *key, size_t key_len, void *val, size_t val_size, void *found_key,
    size_t found_key_size, size_t *found_val_size)
{
	omap_key_t *k = key;
	omap_key_t *fk = found_key;
	omap_val_t *fv = val;
	uint64_t oid = le64toh(k->ok_oid), xid = le64toh(k->ok_xid);
	int best = -1;

	(void)amp; (void)omap_oid; (void)tree_oid; (void)key_len;
	(void)val_size; (void)found_key_size; (void)found_val_size;
	for (unsigned i = 0; i < ntree; i++) {
		if (tree[i].oid < oid ||
		    (tree[i].oid == oid && tree[i].xid <= xid))
			best = (int)i;
	}
	if (best < 0)
		return ENOENT;
	fk->ok_oid = htole64(tree[best].oid);
	fk->ok_xid = htole64(tree[best].xid);
	memset(fv, 0, sizeof(*fv));
	fv->ov_paddr = htole64(tree[best].paddr);
	return 0;
}

int
apfs_btree_remove_record(apfs_tx_t *tx, oid_t omap_oid, oid_t *tree_oid,
    const void *key, size_t key_len)
{
	const omap_key_t *k = key;
	uint64_t oid = le64toh(k->ok_oid), xid = le64toh(k->ok_xid);

	(void)tx; (void)omap_oid; (void)tree_oid; (void)key_len;
	if (fail_remove_after >= 0 && removed >= fail_remove_after)
		return EIO;
	for (unsigned i = 0; i < ntree; i++) {
		if (tree[i].oid == oid && tree[i].xid == xid) {
			memmove(&tree[i], &tree[i + 1],
			    (ntree - i - 1) * sizeof(tree[0]));
			ntree--;
			removed++;
			return 0;
		}
	}
	return ENOENT;
}

#include "omp.inc"

static bool
has(uint64_t oid, uint64_t xid)
{
	for (unsigned i = 0; i < ntree; i++)
		if (tree[i].oid == oid && tree[i].xid == xid)
			return true;
	return false;
}

int
main(void)
{
	struct apfsmount amp;
	apfs_tx_t tx;
	oid_t root = 1999;
	btree_info_t info;

	memset(&amp, 0, sizeof(amp));
	memset(&tx, 0, sizeof(tx));
	tx.tx_amp = &amp;

	/*
	 * The XID 3 object map of a NetBSD-formatted disk, after the commit
	 * inserted its new records: only the newest record of each object may
	 * stay.
	 */
	tree_reset();
	tx.tx_xid = 3;
	tree_add(1028, 1, 1979);
	tree_add(1028, 2, 1991);
	tree_add(1028, 3, 1998);
	tree_add(1026, 1, 1976);
	tree_add(1026, 2, 1994);
	tree_add(1026, 3, 2004);
	CHECK(apfs_omap_prune_old(&tx, &root, 1028) == 0);
	CHECK(!has(1028, 1) && !has(1028, 2) && has(1028, 3));
	CHECK(removed == 2);
	/* Other objects are not touched. */
	CHECK(has(1026, 1) && has(1026, 2) && has(1026, 3));
	CHECK(apfs_omap_prune_old(&tx, &root, 1026) == 0);
	CHECK(!has(1026, 1) && !has(1026, 2) && has(1026, 3));
	CHECK(ntree == 2);

	/* Pruning again changes nothing. */
	CHECK(apfs_omap_prune_old(&tx, &root, 1028) == 0);
	CHECK(removed == 4 && ntree == 2);

	/* A neighbouring oid below and above stays. */
	tree_reset();
	tx.tx_xid = 5;
	tree_add(1027, 1, 100);
	tree_add(1028, 2, 200);
	tree_add(1028, 5, 300);
	tree_add(1029, 1, 400);
	CHECK(apfs_omap_prune_old(&tx, &root, 1028) == 0);
	CHECK(has(1027, 1) && has(1029, 1) && has(1028, 5) && !has(1028, 2));

	/* An object with only its new record has nothing to prune. */
	tree_reset();
	tx.tx_xid = 2;
	tree_add(1030, 2, 500);
	CHECK(apfs_omap_prune_old(&tx, &root, 1030) == 0);
	CHECK(removed == 0 && ntree == 1);

	/* Nothing precedes XID 1. */
	tree_reset();
	tx.tx_xid = 1;
	tree_add(1030, 1, 500);
	CHECK(apfs_omap_prune_old(&tx, &root, 1030) == 0 && ntree == 1);

	/* A record of a later XID is never removed. */
	tree_reset();
	tx.tx_xid = 3;
	tree_add(1028, 2, 1991);
	tree_add(1028, 3, 1998);
	tree_add(1028, 4, 2001);
	CHECK(apfs_omap_prune_old(&tx, &root, 1028) == 0);
	CHECK(!has(1028, 2) && has(1028, 3) && has(1028, 4));

	/* A failing remove is returned, and nothing more is removed. */
	tree_reset();
	tx.tx_xid = 4;
	tree_add(1028, 1, 10);
	tree_add(1028, 2, 20);
	tree_add(1028, 4, 40);
	fail_remove_after = 1;
	CHECK(apfs_omap_prune_old(&tx, &root, 1028) == EIO);
	CHECK(removed == 1 && ntree == 2 && has(1028, 4));

	/*
	 * A node that loses its last record has no entries. The kernel
	 * asserts on kmem_alloc(0) and kmem_free(.., 0); the stand-ins
	 * abort, so reaching them fails this test.
	 */
	{
		struct apfs_btree_entry_ref *e;

		CHECK(apfs_btree_entries_alloc(0) == NULL);
		apfs_btree_free_entry_refs(NULL, 0);
		e = apfs_btree_entries_alloc(2);
		CHECK(e != NULL);
		e[0].key = kmem_alloc(16, KM_SLEEP);
		e[0].key_len = 16;
		e[0].val = kmem_alloc(8, KM_SLEEP);
		e[0].val_len = 8;
		e[1].key = NULL;
		e[1].key_len = 0;
		e[1].val = NULL;
		e[1].val_len = 0;
		apfs_btree_free_entry_refs(e, 2);
	}

	/*
	 * A rewritten node of a physical tree (the object map tree) takes the
	 * address of its new block as oid. The old remove path kept the old
	 * oid, so a node copied from block 0x3bc9 to 0x3bca still said
	 * 0x3bc9, and macOS refused the container with "wrong object - wanted
	 * oid 0x3bca ... got oid 0x3bc9". A tree mapped through an object map
	 * keeps its virtual oid.
	 */
	CHECK(apfs_btree_node_oid(BTREE_PHYSICAL, 0, 0x3bc9, 0x3bc9, 0x3bca)
	    == 0x3bca);
	CHECK(apfs_btree_node_oid(BTREE_PHYSICAL, 0x3bbd, 0x3bc9, 0x3bc9,
	    0x3bca) == 0x3bca);
	CHECK(apfs_btree_node_oid(0, 0x3bbd, 0x404, 0x404, 0x3bca) == 0x404);
	/* A tree with no object map is addressed physically too. */
	CHECK(apfs_btree_node_oid(0, 0, 0x404, 0x404, 0x3bca) == 0x3bca);
	/* The object map tree itself, reached through its own oid. */
	CHECK(apfs_btree_node_oid(0, 0x3bbd, 0x3bbd, 0x3bbd, 0x3bca)
	    == 0x3bca);

	/* The longest key and value only grow. */
	memset(&info, 0, sizeof(info));
	info.bt_longest_key = htole32(24);
	info.bt_longest_val = htole32(116);
	apfs_btree_info_note(&info, 25, 160);
	CHECK(le32toh(info.bt_longest_key) == 25);
	CHECK(le32toh(info.bt_longest_val) == 160);
	apfs_btree_info_note(&info, 17, 18);
	CHECK(le32toh(info.bt_longest_key) == 25);
	CHECK(le32toh(info.bt_longest_val) == 160);
	apfs_btree_info_note(&info, 25, 160);
	CHECK(le32toh(info.bt_longest_key) == 25);
	apfs_btree_info_note(&info, 26, 0);
	CHECK(le32toh(info.bt_longest_key) == 26);
	CHECK(le32toh(info.bt_longest_val) == 160);

	/*
	 * New nodes of a split. A node of a tree the object map maps gets a
	 * virtual oid from the container's nx_next_oid (macOS's twogiga.img:
	 * nx_next_oid 1042, volume object map oids 1028 to 1041), never its
	 * block address (the rejected oid 15303 was 0x3bc7, a block address).
	 * A node of a physical tree, or of the object map tree itself, is
	 * named by its block address and nx_next_oid is left alone.
	 */
	{
		oid_t oid = 0;

		amp.am_nx.nx_next_oid = htole64(1042);
		CHECK(apfs_btree_new_oid(&tx, 0x3bbd, 0, 1028, 0x3bc7, &oid)
		    == 0);
		CHECK(oid == 1042);
		CHECK(le64toh(amp.am_nx.nx_next_oid) == 1043);
		CHECK(apfs_btree_new_oid(&tx, 0x3bbd, 0, 1028, 0x3bc8, &oid)
		    == 0);
		CHECK(oid == 1043);
		CHECK(le64toh(amp.am_nx.nx_next_oid) == 1044);

		/* Physical tree flag, and the object map's own tree */
		CHECK(apfs_btree_new_oid(&tx, 0x3bbd, BTREE_PHYSICAL, 1980,
		    0x3bc9, &oid) == 0);
		CHECK(oid == 0x3bc9);
		CHECK(apfs_btree_new_oid(&tx, 0x3bbd, 0, 0x3bbd, 0x3bca, &oid)
		    == 0);
		CHECK(oid == 0x3bca);
		CHECK(apfs_btree_new_oid(&tx, 0, 0, 1028, 0x3bcb, &oid) == 0);
		CHECK(oid == 0x3bcb);
		CHECK(le64toh(amp.am_nx.nx_next_oid) == 1044);

		/* A counter in the reserved range is refused, not used */
		amp.am_nx.nx_next_oid = htole64(5);
		oid = 0;
		CHECK(apfs_btree_new_oid(&tx, 0x3bbd, 0, 1028, 0x3bc7, &oid)
		    == EINVAL);
		CHECK(oid == 0);
		CHECK(le64toh(amp.am_nx.nx_next_oid) == 5);
	}

	printf("%d checks, %d failure(s)\n", checks, failures);
	return failures ? 1 : 0;
}
