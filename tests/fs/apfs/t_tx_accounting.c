/*	$NetBSD$	*/
/*
 * Real driver code on a synthetic container: the range and exclusion
 * helpers, apfs_resv_alloc/free/abort (bitmap scan, reservation pool),
 * apfs_tx_alloc_block, apfs_free_queue_add, the ephemeral ring allocator and
 * apfs_tx_abort. Only the block I/O (apfs_bread/brelse), the checkpoint map
 * lookup, the object checksum and the mutexes are stubs. Everything the
 * stubs hide (checksum arithmetic, real device I/O, concurrency, tx commit)
 * is not covered here.
 *
 * Synthetic layout (4096 byte blocks, 200 blocks, 64 blocks per chunk, 4
 * chunks, 2 chunk-info blocks):
 *   0 superblock, 1-2 descriptor ring, 3-4 data ring, 5 free,
 *   6 space manager, 7-8 chunk-info blocks, 9-12 chunk bitmaps (one per
 *   chunk). Blocks 0 and 6-12 are set in the bitmap; 1-4 are deliberately
 *   clear so only the exclusion table keeps the allocator away from them.
 *   Chunk 3 has 8 real blocks (192-199); its bitmap bits 8-63 are clear, so
 *   only the allocator's block-count bound keeps it below 200.
 */
#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"
#include "../../../sys/fs/apfs/apfs_internal.h"

#define MUTEX_DEFAULT	0
#define IPL_NONE	0
#define NBLK		200
#define BS		4096
#define BPC		64
#define CPC		2
#define SM_BLK		6
#define CIB_BLK		7
#define BM_BLK		9

struct buf {
	void *b_data;
};

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Mutex stand-ins: the lock word is the held flag, misuse is counted. */
static int lock_errors;
static void mutex_init(kmutex_t *m, int type, int ipl) { *m = 0; }
static void mutex_destroy(kmutex_t *m)
{
	if (*m != 0)
		lock_errors++;
}
static void mutex_enter(kmutex_t *m)
{
	if (*m != 0)
		lock_errors++;
	*m = 1;
}
static void mutex_exit(kmutex_t *m)
{
	if (*m == 0)
		lock_errors++;
	*m = 0;
}

/* Block device stand-ins. */
static uint8_t img[NBLK][BS];
static int bufs_out, stub_errors, bread_calls, lookup_calls, lookup_error;
static int bread_error[NBLK], reads[NBLK];
static apfs_paddr_t lookup_paddr;

int
apfs_bread(struct apfsmount *amp, apfs_paddr_t paddr, struct buf **bpp)
{
	struct buf *bp;

	bread_calls++;
	if (paddr < 0 || paddr >= NBLK) {
		stub_errors++;
		return EIO;
	}
	reads[paddr]++;
	if (bread_error[paddr] != 0)
		return bread_error[paddr];
	bp = kmem_zalloc(sizeof(*bp), KM_SLEEP);
	bp->b_data = kmem_zalloc(BS, KM_SLEEP);
	memcpy(bp->b_data, img[paddr], BS);
	bufs_out++;
	*bpp = bp;
	return 0;
}

void
brelse(struct buf *bp, int flags)
{
	if (bp == NULL) {
		stub_errors++;
		return;
	}
	kmem_free(bp->b_data, BS);
	kmem_free(bp, sizeof(*bp));
	bufs_out--;
}

/* Stand-in for the Fletcher checksum: o_cksum[0] == 0xff marks a bad object. */
bool
apfs_checksum_valid(struct apfsmount *amp, const void *object)
{
	return ((const obj_phys_t *)object)->o_cksum[0] != 0xff;
}

int
apfs_checkpoint_lookup(struct apfsmount *amp, oid_t oid, oid_t fs_oid,
    apfs_paddr_t *paddrp)
{
	lookup_calls++;
	if (lookup_error != 0)
		return lookup_error;
	*paddrp = lookup_paddr;
	return 0;
}

void
apfs_free_spill_destroy(struct apfsmount *amp)
{
}

#include "resv.inc"
#include "tx.inc"

static int cow_queue_calls, cow_queue_fail_at;
static int
cow_queue_add(apfs_tx_t *tx, apfs_paddr_t paddr, uint64_t count)
{
	if (++cow_queue_calls == cow_queue_fail_at)
		return EIO;
	return apfs_free_queue_add(tx, paddr, count);
}
#define apfs_free_queue_add cow_queue_add
#include "cow.inc"
#undef apfs_free_queue_add

static struct apfsmount amp;

static spaceman_phys_t *
smp(void)
{
	return (spaceman_phys_t *)img[SM_BLK];
}

static chunk_info_block_phys_t *
cibp(int cib)
{
	return (chunk_info_block_phys_t *)img[CIB_BLK + cib];
}

static chunk_info_phys_t *
cip(int chunk)
{
	return &cibp(chunk / CPC)->cib_chunk_info[chunk % CPC];
}

static void
set_bit(int chunk, int bit, int used)
{
	uint8_t *bm = img[BM_BLK + chunk];

	if (used)
		bm[bit >> 3] |= (uint8_t)(1U << (bit & 7));
	else
		bm[bit >> 3] &= (uint8_t)~(1U << (bit & 7));
}

static void
set_range(int chunk, int from, int to, int used)
{
	for (int b = from; b <= to; b++)
		set_bit(chunk, b, used);
}

static void
setup(void)
{
	memset(img, 0, sizeof(img));
	memset(&amp, 0, sizeof(amp));
	memset(bread_error, 0, sizeof(bread_error));
	memset(reads, 0, sizeof(reads));
	bufs_out = stub_errors = bread_calls = lookup_calls = lookup_error = 0;
	lock_errors = 0;
	lookup_paddr = SM_BLK;

	amp.am_block_size = BS;
	amp.am_checkpoint_xid = 5;
	amp.am_nx.nx_block_count = htole64(NBLK);
	amp.am_nx.nx_spaceman_oid = htole64(1024);
	amp.am_nx.nx_xp_desc_base = (apfs_paddr_t)htole64(1);
	amp.am_nx.nx_xp_desc_blocks = htole32(2);
	amp.am_nx.nx_xp_data_base = (apfs_paddr_t)htole64(3);
	amp.am_nx.nx_xp_data_blocks = htole32(2);
	CHECK(apfs_resv_init(&amp) == 0);

	spaceman_phys_t *sm = smp();
	sm->o.o_oid = htole64(1024);
	sm->o.o_xid = htole64(4);
	sm->o.o_type = htole32(OBJ_SPACEMAN);
	sm->sm_block_size = htole32(BS);
	sm->sm_blocks_per_chunk = htole32(BPC);
	sm->sm_chunks_per_cib = htole32(CPC);
	sm->sm_dev[0].sm_block_count = htole64(NBLK);
	sm->sm_dev[0].sm_chunk_count = htole64(4);
	sm->sm_dev[0].sm_cib_count = htole32(2);
	sm->sm_dev[0].sm_addr_offset = htole32(sizeof(*sm));
	uint64_t *addrs = (uint64_t *)((uint8_t *)sm + sizeof(*sm));
	addrs[0] = htole64(CIB_BLK);
	addrs[1] = htole64(CIB_BLK + 1);
	for (int i = 0; i < 2; i++)
		cibp(i)->cib_o.o_type = htole32(OBJ_SPACEMAN_CIB);
	for (int c = 0; c < 4; c++) {
		cip(c)->ci_bitmap_addr = (apfs_paddr_t)htole64(BM_BLK + c);
		cip(c)->ci_block_count = htole32(c == 3 ? 8 : BPC);
		cip(c)->ci_free_count = htole32(c == 3 ? 8 : BPC);
	}
	set_bit(0, 0, 1);
	set_range(0, 6, 12, 1);
	cip(0)->ci_free_count = htole32(BPC - 8);
}

/* Pool invariants after every operation. */
static uint64_t
pool_sum(void)
{
	apfs_resv_entry_t *a, *b;
	uint64_t sum = 0;

	LIST_FOREACH(a, &amp.am_resv_pool.rp_entries, re_link) {
		sum += a->re_block_count;
		CHECK(a->re_block_count != 0);
		CHECK(a->re_paddr + a->re_block_count <= NBLK);
		LIST_FOREACH(b, &amp.am_resv_pool.rp_entries, re_link) {
			if (a != b)
				CHECK(!apfs_range_overlaps(a->re_paddr,
				    a->re_block_count, b->re_paddr,
				    b->re_block_count));
		}
	}
	return sum;
}

static uint32_t
pool_n(void)
{
	apfs_resv_entry_t *e;
	uint32_t n = 0;

	LIST_FOREACH(e, &amp.am_resv_pool.rp_entries, re_link)
		n++;
	return n;
}

static void
inv(void)
{
	CHECK(pool_sum() == amp.am_resv_pool.rp_total_reserved);
	CHECK(amp.am_resv_pool.rp_lock == 0);
	CHECK(bufs_out == 0);
	CHECK(lock_errors == 0);
	CHECK(stub_errors == 0);
}

static void
resv_tx_init(apfs_resv_tx_t *rt, uint64_t id)
{
	memset(rt, 0, sizeof(*rt));
	rt->rt_tx_id = id;
	LIST_INIT(&rt->rt_entries);
}

static uint64_t
rt_sum(apfs_resv_tx_t *rt)
{
	apfs_resv_entry_t *e;
	uint64_t sum = 0;

	LIST_FOREACH(e, &rt->rt_entries, re_link)
		sum += e->re_block_count;
	return sum;
}

static void
teardown(void)
{
	inv();
	apfs_resv_destroy(&amp);
	CHECK(lock_errors == 0);
}

/* End a scenario: hand the transaction's reservations back, then check. */
static void
finish(apfs_resv_tx_t *rt)
{
	apfs_resv_abort(&amp, rt);
	CHECK(rt->rt_count == 0 && LIST_EMPTY(&rt->rt_entries));
	teardown();
}

/* A failed allocation changes nothing and reports paddr 0. */
#define expect_fail(rt, count, want) expect_fail_at(__LINE__, rt, count, want)
static void
expect_fail_at(int line, apfs_resv_tx_t *rt, uint64_t count, int want)
{
	uint64_t total = amp.am_resv_pool.rp_total_reserved;
	uint32_t n = pool_n();
	uint64_t rc = rt != NULL ? rt->rt_count : 0;
	apfs_paddr_t p = 777;

	int got = apfs_resv_alloc(&amp, rt, count, &p);

	if (got != want || (p != 0 && want != EINVAL))
		printf("expect_fail called from line %d: got %d want %d p %lld\n",
		    line, got, want, (long long)p);
	CHECK(got == want);
	CHECK(p == 0 || want == EINVAL);
	CHECK(amp.am_resv_pool.rp_total_reserved == total);
	CHECK(pool_n() == n);
	CHECK(rt == NULL || rt->rt_count == rc);
	inv();
}

static apfs_paddr_t
alloc_ok(apfs_resv_tx_t *rt, uint64_t count)
{
	uint64_t total = amp.am_resv_pool.rp_total_reserved;
	uint32_t n = pool_n();
	uint64_t rc = rt != NULL ? rt->rt_count : 0;
	apfs_paddr_t p = 0;

	CHECK(apfs_resv_alloc(&amp, rt, count, &p) == 0);
	CHECK(p > 0 && p + (apfs_paddr_t)count <= NBLK);
	CHECK(amp.am_resv_pool.rp_total_reserved == total + count);
	CHECK(pool_n() == n + 1);
	CHECK(rt == NULL || rt->rt_count == rc + count);
	CHECK(apfs_resv_is_reserved(&amp, (uint64_t)p, count));
	inv();
	return p;
}

static void
test_arguments(void)
{
	apfs_resv_tx_t rt;
	apfs_paddr_t p = 777;

	setup();
	resv_tx_init(&rt, 7);
	CHECK(apfs_resv_alloc(&amp, &rt, 0, &p) == EINVAL && p == 777);
	CHECK(apfs_resv_alloc(&amp, &rt, 1, NULL) == EINVAL);
	CHECK(apfs_resv_alloc(&amp, &rt, (uint64_t)INT64_MAX + 1, &p) == EINVAL);
	rt.rt_tx_id = 0;
	CHECK(apfs_resv_alloc(&amp, &rt, 1, &p) == EINVAL);
	rt.rt_tx_id = 7;
	CHECK(bread_calls == 0 && lookup_calls == 0);
	amp.am_nx.nx_spaceman_oid = 0;
	CHECK(apfs_resv_alloc(&amp, &rt, 1, &p) == EINVAL && p == 0);
	CHECK(bread_calls == 0 && lookup_calls == 0);
	CHECK(rt.rt_count == 0 && pool_n() == 0);
	finish(&rt);
}

static void
test_allocation_walk(void)
{
	apfs_resv_tx_t rt;

	setup();
	resv_tx_init(&rt, 7);
	/* Excluded blocks 1-4 are clear in the bitmap but must be skipped. */
	CHECK(alloc_ok(&rt, 1) == 5);
	CHECK(alloc_ok(&rt, 1) == 13);
	CHECK(alloc_ok(&rt, 3) == 14);
	CHECK(alloc_ok(NULL, 2) == 17);
	CHECK(rt_sum(&rt) == rt.rt_count && rt.rt_count == 5);
	CHECK(amp.am_resv_pool.rp_total_reserved == 7);
	/* Rewind the cursor: reserved blocks must still be skipped. */
	amp.am_resv_pool.rp_last_chunk = 0;
	amp.am_resv_pool.rp_last_bit = 0;
	CHECK(alloc_ok(&rt, 1) == 19);
	CHECK(!apfs_resv_is_reserved(&amp, 20, 1));
	CHECK(!apfs_resv_is_reserved(&amp, 1, 4));
	CHECK(!apfs_resv_is_reserved(&amp, 0, 0));
	CHECK(apfs_resv_is_reserved(&amp, 4, 2));
	finish(&rt);

	/* A two-block run may not start at block 5 (block 6 is in use). */
	setup();
	resv_tx_init(&rt, 7);
	CHECK(alloc_ok(&rt, 2) == 13);
	finish(&rt);
}

static void
test_chunk_boundaries(void)
{
	apfs_resv_tx_t rt;

	/* Only blocks 5, 13, 62 and 63 are free in chunk 0. */
	setup();
	resv_tx_init(&rt, 7);
	set_range(0, 14, 61, 1);
	CHECK(alloc_ok(&rt, 2) == 62);	/* run ends exactly at the chunk end */
	CHECK(alloc_ok(&rt, 2) == 64);	/* cursor past the end: next chunk */
	CHECK(alloc_ok(&rt, 4) == 66);	/* run may not cross into chunk 1 */
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	set_range(0, 14, 61, 1);
	CHECK(alloc_ok(&rt, 4) == 64);	/* no 4-run in chunk 0 */
	finish(&rt);

	/* Cursor in the middle: scan to the end, then wrap to the front. */
	setup();
	resv_tx_init(&rt, 7);
	set_range(0, 40, 63, 1);
	amp.am_resv_pool.rp_last_chunk = 0;
	amp.am_resv_pool.rp_last_bit = 40;
	CHECK(alloc_ok(&rt, 1) == 5);
	finish(&rt);

	/* The wrap search stops at the cursor: only bit 13 is left. */
	setup();
	resv_tx_init(&rt, 7);
	set_bit(0, 5, 1);
	set_range(0, 14, 63, 1);
	for (int c = 1; c < 4; c++) {
		set_range(c, 0, c == 3 ? 7 : 63, 1);
		cip(c)->ci_free_count = 0;
	}
	amp.am_resv_pool.rp_last_chunk = 0;
	amp.am_resv_pool.rp_last_bit = 14;
	CHECK(alloc_ok(&rt, 1) == 13);
	expect_fail(&rt, 1, ENOSPC);
	finish(&rt);

	/* Wrap across chunks: cursor in the last chunk, space in chunk 0. */
	setup();
	resv_tx_init(&rt, 7);
	set_range(0, 6, 63, 1);
	set_range(1, 0, 63, 1);
	set_range(2, 0, 63, 1);
	cip(1)->ci_free_count = 0;
	cip(2)->ci_free_count = 0;
	amp.am_resv_pool.rp_last_chunk = 3;
	amp.am_resv_pool.rp_last_bit = 4;
	CHECK(alloc_ok(&rt, 1) == 192 + 4);
	finish(&rt);
}

static void
test_container_end(void)
{
	apfs_resv_tx_t rt;
	apfs_resv_entry_t *e;

	/*
	 * Chunks 0-2 full. Chunk 3 holds blocks 192-199; its bitmap bits for
	 * the non-existent blocks 200-255 are clear and must never be handed out.
	 */
	setup();
	resv_tx_init(&rt, 7);
	for (int c = 0; c < 3; c++) {
		set_range(c, 0, 63, 1);
		cip(c)->ci_free_count = 0;
	}
	expect_fail(&rt, 9, ENOSPC);
	CHECK(alloc_ok(&rt, 8) == 192);
	e = LIST_FIRST(&amp.am_resv_pool.rp_entries);
	CHECK(e != NULL && e->re_paddr + e->re_block_count == NBLK);
	expect_fail(&rt, 1, ENOSPC);
	expect_fail(NULL, 1, ENOSPC);
	CHECK(amp.am_resv_pool.rp_total_reserved == 8);
	finish(&rt);

	/* ci_free_count is trusted: a chunk that claims no space is skipped. */
	setup();
	resv_tx_init(&rt, 7);
	cip(0)->ci_free_count = 0;
	CHECK(alloc_ok(&rt, 1) == 64);
	for (int c = 1; c < 4; c++)
		cip(c)->ci_free_count = htole32(2);
	expect_fail(&rt, 3, ENOSPC);	/* no chunk claims 3 free, skip all */
	finish(&rt);
}

static void
test_failure_injection(void)
{
	apfs_resv_tx_t rt;
	apfs_paddr_t p;

	/* Failures before the lock is taken are propagated unchanged. */
	setup();
	resv_tx_init(&rt, 7);
	lookup_error = ENOENT;
	expect_fail(&rt, 1, ENOENT);
	CHECK(bread_calls == 0);
	lookup_error = 0;
	lookup_paddr = 0;
	expect_fail(&rt, 1, EINVAL);
	lookup_paddr = NBLK;
	expect_fail(&rt, 1, EINVAL);
	CHECK(bread_calls == 0);
	lookup_paddr = SM_BLK;
	bread_error[SM_BLK] = EIO;
	expect_fail(&rt, 1, EIO);
	bread_error[SM_BLK] = 0;
	CHECK(alloc_ok(&rt, 1) == 5);	/* recovers once the fault is gone */
	finish(&rt);

	/* Each malformed space manager is rejected and its buffer released. */
	for (int variant = 0; variant < 8; variant++) {
		setup();
		resv_tx_init(&rt, 7);
		switch (variant) {
		case 0: smp()->o.o_cksum[0] = 0xff; break;
		case 1: smp()->o.o_type = htole32(OBJ_BTREE); break;
		case 2: smp()->o.o_xid = htole64(6); break;
		case 3: smp()->o.o_oid = htole64(1025); break;
		case 4: smp()->sm_blocks_per_chunk = 0; break;
		case 5: smp()->sm_dev[0].sm_cib_count = htole32(100000); break;
		case 6: smp()->sm_dev[0].sm_addr_offset = htole32(8); break;
		case 7: smp()->sm_dev[0].sm_chunk_count = 0; break;
		}
		expect_fail(&rt, 1, EINVAL);
		CHECK(reads[CIB_BLK] == 0);
		finish(&rt);
	}

	/* Invalid exclusion tables stop the allocation before any I/O. */
	setup();
	resv_tx_init(&rt, 7);
	amp.am_nx.nx_xp_desc_base = (apfs_paddr_t)htole64(NBLK - 1);
	expect_fail(&rt, 1, EINVAL);
	CHECK(bread_calls == 0);
	finish(&rt);
	setup();
	resv_tx_init(&rt, 7);
	amp.am_nx.nx_xp_data_base = (apfs_paddr_t)htole64(2);	/* overlaps 1-2 */
	expect_fail(&rt, 1, EINVAL);
	CHECK(bread_calls == 0);
	finish(&rt);

	/* Read failures are remembered, but healthy chunks remain usable. */
	setup();
	resv_tx_init(&rt, 7);
	bread_error[CIB_BLK] = EIO;			/* chunks 0 and 1 */
	CHECK(alloc_ok(&rt, 1) == 128);
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	bread_error[CIB_BLK] = EIO;
	bread_error[CIB_BLK + 1] = EIO;
	expect_fail(&rt, 1, EIO);
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	bread_error[BM_BLK] = EIO;			/* bitmap of chunk 0 */
	CHECK(alloc_ok(&rt, 1) == 64);
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	for (int c = 0; c < 4; c++)
		bread_error[BM_BLK + c] = EIO;
	expect_fail(&rt, 1, EIO);
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	cibp(0)->cib_o.o_cksum[0] = 0xff;
	CHECK(alloc_ok(&rt, 1) == 128);
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	cibp(0)->cib_o.o_type = htole32(OBJ_BTREE);
	CHECK(alloc_ok(&rt, 1) == 128);
	finish(&rt);

	setup();
	resv_tx_init(&rt, 7);
	cip(0)->ci_bitmap_addr = 0;
	cip(1)->ci_bitmap_addr = (apfs_paddr_t)htole64(NBLK);
	CHECK(alloc_ok(&rt, 1) == 128);
	finish(&rt);

	/* A CIB address outside the container is skipped without reading it. */
	setup();
	resv_tx_init(&rt, 7);
	((uint64_t *)((uint8_t *)smp() + sizeof(spaceman_phys_t)))[0] = htole64(NBLK + 5);
	CHECK(alloc_ok(&rt, 1) == 128);
	CHECK(reads[CIB_BLK] == 0);
	finish(&rt);

	/* Exhaust the container with a transaction and a pool-only caller. */
	setup();
	resv_tx_init(&rt, 7);
	for (int i = 0; i < 20; i++) {
		p = alloc_ok(i % 2 ? &rt : NULL, 8);
		CHECK(p != 0);
	}
	finish(&rt);
}

/* Abort and free semantics of the reservation pool. */
static void
test_abort_and_free(void)
{
	apfs_resv_tx_t t1, t2;
	apfs_paddr_t a, b, c, d;

	setup();
	resv_tx_init(&t1, 1);
	resv_tx_init(&t2, 2);
	a = alloc_ok(&t1, 1);
	b = alloc_ok(&t1, 3);
	c = alloc_ok(NULL, 2);
	d = alloc_ok(&t2, 4);
	CHECK(t1.rt_count == 4 && rt_sum(&t1) == 4);
	apfs_resv_abort(&amp, NULL);	/* no handle: nothing to do */
	CHECK(pool_n() == 4);
	apfs_resv_abort(&amp, &t1);
	CHECK(t1.rt_count == 0 && LIST_EMPTY(&t1.rt_entries));
	CHECK(!apfs_resv_is_reserved(&amp, (uint64_t)a, 1));
	CHECK(!apfs_resv_is_reserved(&amp, (uint64_t)b, 3));
	CHECK(apfs_resv_is_reserved(&amp, (uint64_t)c, 2));
	CHECK(apfs_resv_is_reserved(&amp, (uint64_t)d, 4));
	CHECK(pool_n() == 2 && amp.am_resv_pool.rp_total_reserved == 6);
	CHECK(t2.rt_count == 4 && rt_sum(&t2) == 4);
	inv();
	apfs_resv_abort(&amp, &t1);	/* second abort is harmless */
	CHECK(pool_n() == 2 && amp.am_resv_pool.rp_total_reserved == 6);
	/* The aborted blocks can be allocated again. */
	amp.am_resv_pool.rp_last_chunk = 0;
	amp.am_resv_pool.rp_last_bit = 0;
	CHECK(alloc_ok(&t1, 1) == a);
	apfs_resv_abort(&amp, &t2);
	apfs_resv_abort(&amp, &t1);
	CHECK(pool_n() == 1 && amp.am_resv_pool.rp_total_reserved == 2);
	inv();
	teardown();

	/* apfs_resv_free: exact, front-trimming and non-matching frees. */
	setup();
	resv_tx_init(&t1, 1);
	a = alloc_ok(NULL, 4);
	CHECK(apfs_resv_free(&amp, a, 0) == EINVAL);
	CHECK(apfs_resv_free(&amp, -1, 1) == EINVAL);
	CHECK(apfs_resv_free(&amp, a, UINT64_MAX) == EINVAL);
	CHECK(apfs_resv_free(&amp, a + 1, 1) == ENOENT);
	CHECK(apfs_resv_free(&amp, 99, 1) == ENOENT);
	CHECK(apfs_resv_free(&amp, a, 5) == ENOENT);
	CHECK(pool_n() == 1 && amp.am_resv_pool.rp_total_reserved == 4);
	CHECK(apfs_resv_free(&amp, a, 1) == 0);
	CHECK(pool_n() == 1 && amp.am_resv_pool.rp_total_reserved == 3);
	CHECK(!apfs_resv_is_reserved(&amp, (uint64_t)a, 1));
	CHECK(apfs_resv_is_reserved(&amp, (uint64_t)a + 1, 3));
	inv();
	CHECK(apfs_resv_free(&amp, a + 1, 3) == 0);
	CHECK(pool_n() == 0 && amp.am_resv_pool.rp_total_reserved == 0);
	inv();
	b = alloc_ok(NULL, 1);
	amp.am_resv_pool.rp_total_reserved = 0;	/* corrupt: free must clamp */
	CHECK(apfs_resv_free(&amp, b, 1) == 0);
	CHECK(pool_n() == 0 && amp.am_resv_pool.rp_total_reserved == 0);
	teardown();

	/*
	 * Reject transaction-owned frees, including exact and interior ranges;
	 * the transaction's commit staging entries stay unchanged.
	 */
	setup();
	resv_tx_init(&t1, 1);
	a = alloc_ok(&t1, 4);
	CHECK(apfs_resv_free(&amp, a, 1) == EBUSY);
	CHECK(apfs_resv_free(&amp, a, 4) == EBUSY);
	CHECK(apfs_resv_free(&amp, a + 1, 1) == EBUSY);
	CHECK(t1.rt_count == 4 && rt_sum(&t1) == 4);
	CHECK(apfs_resv_is_reserved(&amp, (uint64_t)a, 4));
	apfs_resv_abort(&amp, &t1);
	CHECK(pool_n() == 0 && amp.am_resv_pool.rp_total_reserved == 0);
	CHECK(t1.rt_count == 0 && LIST_EMPTY(&t1.rt_entries));
	inv();
	teardown();

	/* Legacy overlapping pool entries must not be released by another owner. */
	setup();
	resv_tx_init(&t1, 1);
	a = alloc_ok(&t1, 4);
	apfs_resv_entry_t *owned = LIST_FIRST(&amp.am_resv_pool.rp_entries);
	owned->re_paddr += 2;
	owned->re_block_count -= 2;
	amp.am_resv_pool.rp_total_reserved -= 2;
	amp.am_resv_pool.rp_last_bit = (uint32_t)a;
	resv_tx_init(&t2, 2);
	CHECK(alloc_ok(&t2, 1) == a);
	CHECK(alloc_ok(NULL, 1) == a + 1);
	apfs_resv_abort(&amp, &t1);
	CHECK(pool_n() == 2 && amp.am_resv_pool.rp_total_reserved == 2);
	CHECK(apfs_resv_is_reserved(&amp, (uint64_t)a, 2));
	CHECK(t2.rt_count == 1 && rt_sum(&t2) == 1);
	apfs_resv_abort(&amp, &t2);
	teardown();
}

/* Replacement accounting with an injected queue error, followed by abort. */
static void
test_cow_path(void)
{
	apfs_tx_t tx;
	apfs_btree_path_t path;
	apfs_paddr_t allocated;

	setup();
	memset(&tx, 0, sizeof(tx));
	memset(&path, 0, sizeof(path));
	tx.tx_amp = &amp;
	tx.tx_state = APFS_TX_STATE_ACTIVE;
	tx.tx_xid = tx.tx_resv.rt_tx_id = 6;
	LIST_INIT(&tx.tx_resv.rt_entries);
	amp.am_lock = 1;
	amp.am_tx_xid = 6;
	CHECK(apfs_tx_alloc_block(&tx, 1, &allocated) == 0);
	CHECK(tx.tx_vol_alloced == 1 && tx.tx_resv.rt_count == 1);
	path.bp_entries[0].pe_paddr = 50;
	path.bp_entries[1].pe_paddr = 51;
	path.bp_entries[2].pe_paddr = 52;
	cow_queue_calls = 0;
	cow_queue_fail_at = 2;
	CHECK(apfs_btree_free_path_nodes(&tx, &path, 0, 2) == EIO);
	CHECK(cow_queue_calls == 2 && tx.tx_free_count == 1);
	CHECK(tx.tx_vol_freed == 1 && tx.tx_frees[0].fs_paddr == 50 &&
	    tx.tx_frees[0].fs_count == 1);
	CHECK(tx.tx_resv.rt_count == 1);
	apfs_tx_abort(&tx);
	CHECK(tx.tx_state == APFS_TX_STATE_ABORTED && tx.tx_free_count == 0);
	CHECK(pool_n() == 0 && amp.am_resv_pool.rp_total_reserved == 0);
	CHECK(!apfs_resv_is_reserved(&amp, (uint64_t)allocated, 1));
	teardown();

	setup();
	memset(&tx, 0, sizeof(tx));
	tx.tx_amp = &amp;
	tx.tx_state = APFS_TX_STATE_ACTIVE;
	tx.tx_xid = tx.tx_resv.rt_tx_id = 6;
	LIST_INIT(&tx.tx_resv.rt_entries);
	amp.am_lock = 1;
	amp.am_tx_xid = 6;
	cow_queue_calls = 0;
	cow_queue_fail_at = 0;
	CHECK(apfs_btree_free_old_node(&tx, 0) == 0 && cow_queue_calls == 0);
	CHECK(apfs_btree_free_path_nodes(&tx, &path, 1, 2) == 0);
	CHECK(cow_queue_calls == 2 && tx.tx_free_count == 2 &&
	    tx.tx_vol_freed == 2);
	CHECK(tx.tx_frees[0].fs_paddr == 51 && tx.tx_frees[1].fs_paddr == 52);
	apfs_tx_abort(&tx);
	teardown();
}

/* apfs_tx_alloc_block, apfs_free_queue_add and apfs_tx_abort end to end. */
static void
test_tx_paths(void)
{
	apfs_tx_t tx;
	apfs_paddr_t p, q;
	uint32_t i;

	setup();
	memset(&tx, 0, sizeof(tx));
	tx.tx_amp = &amp;
	tx.tx_state = APFS_TX_STATE_ACTIVE;
	tx.tx_xid = 6;
	tx.tx_resv.rt_tx_id = 6;
	LIST_INIT(&tx.tx_resv.rt_entries);
	amp.am_lock = 1;	/* held since apfs_tx_begin */
	amp.am_tx_xid = 6;

	CHECK(apfs_free_queue_add(NULL, 1, 1) == EINVAL);
	CHECK(apfs_free_queue_add(&tx, 0, 1) == EINVAL);
	CHECK(apfs_free_queue_add(&tx, 1, 0) == EINVAL);
	CHECK(tx.tx_free_count == 0 && tx.tx_vol_freed == 0);
	for (i = 0; i < 1000; i++)
		CHECK(apfs_free_queue_add(&tx, 1000 + i * 2, 2) == 0);
	CHECK(tx.tx_free_count == 1000 && tx.tx_vol_freed == 2000);
	for (i = 0; i < 1000; i++) {
		CHECK(tx.tx_frees[i].fs_paddr == 1000 + i * 2);
		CHECK(tx.tx_frees[i].fs_count == 2);
	}
	tx.tx_uncounted = 1;
	CHECK(apfs_free_queue_add(&tx, 5000, 3) == 0);
	CHECK(tx.tx_vol_freed == 2000 && tx.tx_free_count == 1001);
	tx.tx_uncounted = 0;

	CHECK(apfs_tx_alloc_block(NULL, 1, &p) == EINVAL);
	tx.tx_state = APFS_TX_STATE_COMMITTING;
	CHECK(apfs_tx_alloc_block(&tx, 1, &p) == EINVAL);
	CHECK(pool_n() == 0 && tx.tx_vol_alloced == 0);
	tx.tx_state = APFS_TX_STATE_ACTIVE;
	CHECK(apfs_tx_alloc_block(&tx, 0, &p) == EINVAL);
	CHECK(tx.tx_vol_alloced == 0);
	/* Counted allocations update the volume total, failures do not. */
	CHECK(apfs_tx_alloc_block(&tx, 3, &p) == 0 && p == 5 + 8);
	CHECK(tx.tx_vol_alloced == 3 && tx.tx_resv.rt_count == 3);
	CHECK(apfs_tx_alloc_block(&tx, 1000, &q) == ENOSPC && q == 0);
	CHECK(tx.tx_vol_alloced == 3 && tx.tx_resv.rt_count == 3);
	tx.tx_uncounted = 1;
	CHECK(apfs_tx_alloc_block(&tx, 2, &q) == 0);
	CHECK(tx.tx_vol_alloced == 3 && tx.tx_resv.rt_count == 5);
	tx.tx_uncounted = 0;
	inv();

	/* Ephemeral ring: slots, wrap, full and invalid ring. */
	amp.am_nx.nx_xp_data_base = htole64(100);
	amp.am_nx.nx_xp_data_blocks = htole32(4);
	amp.am_nx.nx_xp_data_next = htole32(3);
	amp.am_nx.nx_xp_data_len = htole32(2);
	CHECK(apfs_tx_alloc_ephemeral(&tx, &p) == 0 && p == 103);
	CHECK(apfs_tx_alloc_ephemeral(&tx, &p) == 0 && p == 100);
	CHECK(apfs_tx_alloc_ephemeral(&tx, &p) == ENOSPC);
	CHECK(tx.tx_eph_count == 2);
	amp.am_nx.nx_xp_data_next = htole32(4);
	CHECK(apfs_tx_alloc_ephemeral(&tx, &p) == EINVAL);
	CHECK(tx.tx_eph_count == 2);

	/* Back to the layout the bitmap was built for (ring at 3-4). */
	amp.am_nx.nx_xp_data_base = (apfs_paddr_t)htole64(3);
	amp.am_nx.nx_xp_data_blocks = htole32(2);

	/* Abort: everything the transaction took is given back. */
	tx.tx_sb_snapshot.apfs_next_obj_id = htole64(42);
	tx.tx_nx_next_oid_snapshot = 43;
	tx.tx_nx_omap_oid_snapshot = 44;
	tx.tx_checkpoint_xid_snapshot = 45;
	amp.am_sb.apfs_next_obj_id = htole64(99);
	amp.am_nx.nx_next_oid = htole64(98);
	amp.am_nx.nx_omap_oid = htole64(97);
	amp.am_checkpoint_xid = 96;
	amp.am_spill_count = 7;
	tx.tx_omap_count = 3;
	tx.tx_map_cap = 0;
	apfs_tx_map_reserve(&tx);
	tx.tx_map_count = 2;
	CHECK(tx.tx_mappings != NULL && tx.tx_map_cap > 0);
	tx.tx_fq_spans = kmem_zalloc(2 * sizeof(*tx.tx_fq_spans), KM_SLEEP);
	tx.tx_fq_total = 2;
	tx.tx_fq_in_tree = 1;
	CHECK(pool_n() == 2 && amp.am_resv_pool.rp_total_reserved == 5);
	apfs_tx_abort(&tx);
	CHECK(tx.tx_state == APFS_TX_STATE_ABORTED);
	CHECK(tx.tx_frees == NULL && tx.tx_free_count == 0 && tx.tx_free_cap == 0);
	CHECK(tx.tx_mappings == NULL && tx.tx_map_count == 0 && tx.tx_map_cap == 0);
	CHECK(tx.tx_fq_spans == NULL && tx.tx_fq_total == 0 && tx.tx_fq_in_tree == 0);
	CHECK(tx.tx_omap_count == 0);
	CHECK(LIST_EMPTY(&tx.tx_resv.rt_entries) && tx.tx_resv.rt_count == 0);
	CHECK(pool_n() == 0 && amp.am_resv_pool.rp_total_reserved == 0);
	CHECK(le64toh(amp.am_sb.apfs_next_obj_id) == 42);
	CHECK(le64toh(amp.am_nx.nx_next_oid) == 43);
	CHECK(le64toh(amp.am_nx.nx_omap_oid) == 44);
	CHECK(amp.am_checkpoint_xid == 45 && amp.am_tx_xid == 0);
	CHECK(amp.am_lock == 0);
	CHECK(amp.am_spill_count == 7);	/* spill list untouched by abort */
	inv();
	/* The aborted reservations are allocatable again. */
	amp.am_resv_pool.rp_last_chunk = 0;
	amp.am_resv_pool.rp_last_bit = 0;
	CHECK(alloc_ok(NULL, 3) == 13);
	/* A second abort does nothing, in particular no second unlock. */
	apfs_tx_abort(&tx);
	CHECK(lock_errors == 0 && pool_n() == 1);
	apfs_tx_abort(NULL);
	teardown();
}

int
main(void)
{
	test_arguments();
	test_allocation_walk();
	test_chunk_boundaries();
	test_container_end();
	test_failure_injection();
	test_abort_and_free();
	test_cow_path();
	test_tx_paths();
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
