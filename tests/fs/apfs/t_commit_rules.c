/*	$NetBSD$	*/

/*
 * Host-side test of the rules a commit must satisfy before its checkpoint is
 * published (apfs_commit_rules, apfs_tx_owns_block).
 *
 * run_t_commit_rules.sh cuts the code out of sys/fs/apfs/apfs_subr.c
 * (between the APFS_COMMIT_CHECK_* markers); this file includes the result.
 *
 * The rules are the faults macOS rejects: an object map oid at or above
 * nx_next_oid (omap_recent_sanity_callback), counters that were not moved by
 * what the transaction did (fsck_apfs: apfs_fs_alloc_count is not valid), an
 * object map block the superblocks do not name, and mappings of blocks the
 * transaction did not write.
 */

#include <sys/queue.h>

#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

#include "commit_check.inc"

static int failures;
static int checks;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

static const char *
rules(const apfs_superblock_t *b, const apfs_superblock_t *a,
    uint64_t oid_b, uint64_t oid_a, uint64_t nx_omap, const apfs_tx_t *tx)
{
	return apfs_commit_rules(b, a, oid_b, oid_a, nx_omap, tx);
}

static void
sb_set(apfs_superblock_t *sb, uint64_t alloc, uint64_t talloc, uint64_t tfreed,
    uint64_t next_obj, uint64_t omap)
{
	sb->apfs_fs_alloc_count = htole64(alloc);
	sb->apfs_total_blocks_alloced = htole64(talloc);
	sb->apfs_total_blocks_freed = htole64(tfreed);
	sb->apfs_next_obj_id = htole64(next_obj);
	sb->apfs_omap_oid = htole64(omap);
}

int
main(void)
{
	apfs_superblock_t before, after;
	apfs_tx_t tx;
	apfs_resv_entry_t e1, e2;

	/*
	 * A create on the fresh 2 GB volume: 5 blocks allocated and 2 freed,
	 * a new volume object map copy at block 9000, a new container object
	 * map copy at 9001, one split node (oid 1030) and nx_next_oid 1030 ->
	 * 1031.
	 */
	memset(&before, 0, sizeof(before));
	memset(&after, 0, sizeof(after));
	memset(&tx, 0, sizeof(tx));
	sb_set(&before, 5, 5, 0, 16, 1977);
	sb_set(&after, 8, 10, 2, 17, 9000);
	tx.tx_vol_alloced = 5;
	tx.tx_vol_freed = 2;
	tx.tx_max_omap_oid = 1030;
	tx.tx_vol_omap_paddr = 9000;
	tx.tx_cont_omap_paddr = 9001;
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) == NULL);

	/* No change at all passes. */
	{
		apfs_tx_t none;

		memset(&none, 0, sizeof(none));
		CHECK(rules(&before, &before, 1030, 1030, 1974, &none) == NULL);
	}

	/* An oid taken from the block address (15303) is refused. */
	tx.tx_max_omap_oid = 15303;
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	tx.tx_max_omap_oid = 1031;		/* equal to nx_next_oid */
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	tx.tx_max_omap_oid = 1030;
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) == NULL);

	/* The id counters never go back. */
	CHECK(rules(&before, &after, 1030, 1029, 9001, &tx) != NULL);
	after.apfs_next_obj_id = htole64(15);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	after.apfs_next_obj_id = htole64(17);

	/* A counter that was not updated in this transaction is refused. */
	after.apfs_fs_alloc_count = htole64(5);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	after.apfs_fs_alloc_count = htole64(8);
	after.apfs_total_blocks_alloced = htole64(5);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	after.apfs_total_blocks_alloced = htole64(10);
	after.apfs_total_blocks_freed = htole64(0);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	after.apfs_total_blocks_freed = htole64(2);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) == NULL);

	/* More frees than the volume owned: the count is 0 (clamped). */
	{
		apfs_superblock_t b2, a2;
		apfs_tx_t t2;

		memset(&b2, 0, sizeof(b2));
		memset(&a2, 0, sizeof(a2));
		memset(&t2, 0, sizeof(t2));
		sb_set(&b2, 2, 2, 0, 16, 1977);
		sb_set(&a2, 0, 3, 10, 16, 1977);
		t2.tx_vol_alloced = 1;
		t2.tx_vol_freed = 10;
		CHECK(rules(&b2, &a2, 1030, 1030, 1974, &t2) == NULL);
		sb_set(&a2, 5, 3, 10, 16, 1977);
		CHECK(rules(&b2, &a2, 1030, 1030, 1974, &t2) != NULL);
	}

	/* The superblocks must name the object maps this transaction wrote. */
	after.apfs_omap_oid = htole64(1977);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) != NULL);
	after.apfs_omap_oid = htole64(9000);
	CHECK(rules(&before, &after, 1030, 1031, 1974, &tx) != NULL);
	CHECK(rules(&before, &after, 1030, 1031, 9001, &tx) == NULL);

	/* A transaction that wrote no object map does not constrain them. */
	tx.tx_vol_omap_paddr = 0;
	tx.tx_cont_omap_paddr = 0;
	after.apfs_omap_oid = htole64(1977);
	CHECK(rules(&before, &after, 1030, 1031, 1974, &tx) == NULL);

	/* Block ownership: only reserved ranges count. */
	LIST_INIT(&tx.tx_resv.rt_entries);
	CHECK(!apfs_tx_owns_block(&tx, 9000));
	e1.re_paddr = 9000;
	e1.re_block_count = 1;
	e2.re_paddr = 9100;
	e2.re_block_count = 8;
	LIST_INSERT_HEAD(&tx.tx_resv.rt_entries, &e1, re_link);
	LIST_INSERT_HEAD(&tx.tx_resv.rt_entries, &e2, re_link);
	CHECK(apfs_tx_owns_block(&tx, 9000));
	CHECK(!apfs_tx_owns_block(&tx, 9001));
	CHECK(apfs_tx_owns_block(&tx, 9100));
	CHECK(apfs_tx_owns_block(&tx, 9107));
	CHECK(!apfs_tx_owns_block(&tx, 9108));
	CHECK(!apfs_tx_owns_block(&tx, 1976));	/* an old checkpoint's block */

	printf("%d checks, %d failure(s)\n", checks, failures);
	return failures != 0;
}
