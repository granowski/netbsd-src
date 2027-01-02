/*	$NetBSD$	*/

/*
 * Host-side test of the free-queue slots in the space manager block the
 * driver writes at every commit (apfs_sm_fq_slots_set).
 *
 * The code under test is not copied here. run_t_spaceman_fq.sh cuts it out
 * of sys/fs/apfs/apfs_spaceman.c (between the APFS_SM_FQ_* markers) and this
 * file includes the result. The kernel facilities it uses are replaced by
 * hoststub/hoststub.h.
 *
 * The rule under test: slots 0 (pool queue) and 1 (main queue) always name a
 * tree, whether or not the queue has entries, and keep their node limit. This
 * is what every macOS-written checkpoint shows (trees 1027 and 1029, node
 * limits 1 and 512). The first commit of an older driver wrote tree oid 0 and
 * node limit 0 in slot 0 (sdc2, XID 2 and 3), and apfs_audit.py
 * --macos-lint rule SM-FQ-TREES reports that.
 */

#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

#include "sm_fq.inc"

static int failures;
static int checks;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

static void
set_slot(spaceman_phys_t *sm, int k, uint64_t count, uint64_t tree,
    uint64_t oldest, uint16_t limit)
{
	sm->sm_fq[k].sfq_count = htole64(count);
	sm->sm_fq[k].sfq_tree_oid = htole64(tree);
	sm->sm_fq[k].sfq_oldest_xid = htole64(oldest);
	sm->sm_fq[k].sfq_tree_node_limit = htole16(limit);
}

#define COUNT(sm, k)	le64toh((sm)->sm_fq[k].sfq_count)
#define TREE(sm, k)	le64toh((sm)->sm_fq[k].sfq_tree_oid)
#define OLDEST(sm, k)	le64toh((sm)->sm_fq[k].sfq_oldest_xid)
#define LIMIT(sm, k)	le16toh((sm)->sm_fq[k].sfq_tree_node_limit)

/* The driver copies the previous block, then sets the slots. */
static spaceman_phys_t *
update(const spaceman_phys_t *old, const bool kept[3], oid_t fq0, oid_t fq1,
    uint64_t fq1_count, xid_t xid)
{
	spaceman_phys_t *nw = malloc(sizeof(*nw));

	if (nw == NULL)
		abort();
	memcpy(nw, old, sizeof(*nw));
	apfs_sm_fq_slots_set(nw, old, kept, fq0, fq1, fq1_count, xid);
	return nw;
}

int
main(void)
{
	static const bool none[3] = { false, false, false };
	spaceman_phys_t old, *nw;

	/* The audit tool reads the slots at byte 200 of the block. */
	CHECK(offsetof(spaceman_phys_t, sm_fq) == 200);
	CHECK(sizeof(old.sm_fq[0]) == 40);

	/* Stage A: newfs_apfs wrote two empty queues that keep their trees. */
	memset(&old, 0, sizeof(old));
	set_slot(&old, 0, 0, 1027, 0, 1);
	set_slot(&old, 1, 0, 1029, 0, 512);
	nw = update(&old, none, 2000, 2001, 0, 2);
	CHECK(TREE(nw, 0) == 2000 && TREE(nw, 1) == 2001);
	CHECK(COUNT(nw, 0) == 0 && COUNT(nw, 1) == 0);
	CHECK(OLDEST(nw, 0) == 0 && OLDEST(nw, 1) == 0);
	CHECK(LIMIT(nw, 0) == 1 && LIMIT(nw, 1) == 512);
	CHECK(TREE(nw, 2) == 0 && COUNT(nw, 2) == 0);
	free(nw);

	/* A commit with frees: the main queue's tree holds them. */
	nw = update(&old, none, 2000, 2001, 9, 3);
	CHECK(TREE(nw, 1) == 2001 && COUNT(nw, 1) == 9);
	CHECK(OLDEST(nw, 1) == 3);
	CHECK(TREE(nw, 0) == 2000 && COUNT(nw, 0) == 0);
	CHECK(LIMIT(nw, 0) == 1 && LIMIT(nw, 1) == 512);
	free(nw);

	/* A pool queue macOS left pending is reaped: slot 0 stays a tree. */
	set_slot(&old, 0, 93, 1027, 29, 1);
	set_slot(&old, 1, 338, 1029, 29, 512);
	nw = update(&old, none, 2000, 2001, 0, 62);
	CHECK(TREE(nw, 0) == 2000 && COUNT(nw, 0) == 0 && OLDEST(nw, 0) == 0);
	CHECK(TREE(nw, 1) == 2001 && COUNT(nw, 1) == 0);
	CHECK(LIMIT(nw, 0) == 1 && LIMIT(nw, 1) == 512);
	free(nw);

	/*
	 * A block written by the older driver (slot 0 with tree oid 0 and
	 * node limit 0, as at XID 3 of sdc2) heals at the next commit.
	 */
	memset(&old, 0, sizeof(old));
	set_slot(&old, 1, 9, 1031, 3, 512);
	nw = update(&old, none, 2000, 2001, 0, 4);
	CHECK(TREE(nw, 0) == 2000 && LIMIT(nw, 0) == APFS_FQ_LIMIT_POOL);
	CHECK(TREE(nw, 1) == 2001 && LIMIT(nw, 1) == 512);
	free(nw);

	/*
	 * A slot-1 limit of 0 (older driver) takes the macOS value for the
	 * container size: 15 at 2 chunks, 213 at 15, the 512 cap at 116.
	 */
	CHECK(apfs_fq_limit_main(2) == 15);
	CHECK(apfs_fq_limit_main(15) == 213);
	CHECK(apfs_fq_limit_main(116) == APFS_FQ_LIMIT_MAIN);
	CHECK(apfs_fq_limit_main(100000) == APFS_FQ_LIMIT_MAIN);
	memset(&old, 0, sizeof(old));
	old.sm_dev[0].sm_chunk_count = htole64(116);
	nw = update(&old, none, 2000, 2001, 0, 4);
	CHECK(LIMIT(nw, 0) == APFS_FQ_LIMIT_POOL);
	CHECK(LIMIT(nw, 1) == APFS_FQ_LIMIT_MAIN);
	free(nw);
	old.sm_dev[0].sm_chunk_count = htole64(15);
	nw = update(&old, none, 2000, 2001, 0, 4);
	CHECK(LIMIT(nw, 1) == 213);
	free(nw);
	/* An existing limit is carried forward whatever the size. */
	set_slot(&old, 1, 0, 1029, 0, 512);
	nw = update(&old, none, 2000, 2001, 0, 5);
	CHECK(LIMIT(nw, 1) == 512);
	free(nw);

	/* A queue that could not be released is kept exactly as it was. */
	{
		static const bool kept0[3] = { true, false, false };
		static const bool kept1[3] = { false, true, false };

		memset(&old, 0, sizeof(old));
		set_slot(&old, 0, 93, 1027, 29, 1);
		set_slot(&old, 1, 338, 1029, 29, 512);
		nw = update(&old, kept0, 2000, 2001, 5, 7);
		CHECK(TREE(nw, 0) == 1027 && COUNT(nw, 0) == 93 &&
		    OLDEST(nw, 0) == 29 && LIMIT(nw, 0) == 1);
		CHECK(TREE(nw, 1) == 2001 && COUNT(nw, 1) == 5);
		free(nw);
		nw = update(&old, kept1, 2000, 2001, 5, 7);
		CHECK(TREE(nw, 1) == 1029 && COUNT(nw, 1) == 338 &&
		    OLDEST(nw, 1) == 29 && LIMIT(nw, 1) == 512);
		CHECK(TREE(nw, 0) == 2000 && COUNT(nw, 0) == 0);
		free(nw);
	}

	/* Slot 2 is cleared when reaped and kept when it could not be. */
	{
		static const bool kept2[3] = { false, false, true };

		memset(&old, 0, sizeof(old));
		set_slot(&old, 2, 4, 1100, 5, 9);
		nw = update(&old, none, 2000, 2001, 0, 8);
		CHECK(TREE(nw, 2) == 0 && COUNT(nw, 2) == 0);
		free(nw);
		nw = update(&old, kept2, 2000, 2001, 0, 8);
		CHECK(TREE(nw, 2) == 1100 && COUNT(nw, 2) == 4);
		free(nw);
	}

	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
