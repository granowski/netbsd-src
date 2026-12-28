/*	$NetBSD$	*/

/*
 * Host-side test of the truncate and write rules of the driver.
 *
 * The decisions are made by three helpers in sys/fs/apfs/apfs_subr.c
 * (apfs_ext_trim_plan, apfs_block_data_end, apfs_tail_is_zero).
 * run_t_extent_trunc.sh cuts them out of the driver between the
 * APFS_EXT_* markers and this file includes the result, so the real code
 * is tested. The rest of this file is a small in-memory file (an extent
 * list over a block store) that applies the helpers in the same order as
 * apfs_truncate_file, apfs_zero_file_tail and apfs_vop_write do. It does
 * not run the kernel code that reads and writes the B-tree; the rump tests
 * in t_vfs_rw.c cover that wiring.
 *
 * The rules under test:
 *  - a kept extent ends on a block boundary (macOS writes whole-block
 *    extent lengths), blocks wholly past the new size are freed;
 *  - the bytes of the last block past the end of the file read as zero
 *    after the file grows again, by truncate or by a write past the end;
 *  - no block is freed while an extent still names it.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ext.inc"

#define BS	4096
#define NBLK	256
#define MAXEXT	32

static int failures;
static int checks;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

struct ext {
	uint64_t start, len, phys;
};

static uint8_t store[NBLK][BS];
static bool freed[NBLK];
static uint64_t next_blk;
static struct ext ext[MAXEXT];
static int next_ext_count;
static uint64_t fsize;

static void
model_reset(void)
{
	memset(store, 0, sizeof(store));
	memset(freed, 0, sizeof(freed));
	memset(ext, 0, sizeof(ext));
	next_ext_count = 0;
	next_blk = 8;
	fsize = 0;
}

static uint64_t
model_alloc(uint64_t n)
{
	uint64_t b = next_blk;

	next_blk += n;
	return b;
}

static void
model_free(uint64_t phys, uint64_t n)
{
	uint64_t i;

	for (i = 0; i < n; i++) {
		CHECK(!freed[phys + i]);	/* never freed twice */
		freed[phys + i] = true;
	}
}

static void
ext_insert(uint64_t start, uint64_t len, uint64_t phys)
{
	int i, j;

	for (i = 0; i < next_ext_count && ext[i].start < start; i++)
		;
	for (j = next_ext_count; j > i; j--)
		ext[j] = ext[j - 1];
	ext[i].start = start;
	ext[i].len = len;
	ext[i].phys = phys;
	next_ext_count++;
}

static void
ext_remove(int i)
{
	for (; i + 1 < next_ext_count; i++)
		ext[i] = ext[i + 1];
	next_ext_count--;
}

/* Like apfs_extent_replace: overlapped blocks are freed, the rest is kept */
static void
model_replace(uint64_t logical, uint64_t len, uint64_t phys)
{
	uint64_t range_end = logical + len;
	int i;

	for (i = 0; i < next_ext_count; ) {
		struct ext e = ext[i];
		uint64_t e_end = e.start + e.len;
		uint64_t ov_start, ov_end;

		if (e_end <= logical || e.start >= range_end) {
			i++;
			continue;
		}
		ov_start = e.start > logical ? e.start : logical;
		ov_end = e_end < range_end ? e_end : range_end;
		model_free(e.phys + (ov_start - e.start) / BS,
		    apfs_ext_blocks(BS, ov_end - ov_start));
		ext_remove(i);
		if (e.start < logical)
			ext_insert(e.start, logical - e.start, e.phys);
		if (e_end > range_end)
			ext_insert(range_end, e_end - range_end,
			    e.phys + (range_end - e.start) / BS);
		i = 0;
	}
	ext_insert(logical, len, phys);
}

static int
model_lookup(uint64_t logical, uint64_t *physp)
{
	int i;

	for (i = 0; i < next_ext_count; i++)
		if (logical >= ext[i].start &&
		    logical < ext[i].start + ext[i].len) {
			*physp = ext[i].phys + (logical - ext[i].start) / BS;
			return 0;
		}
	return -1;
}

/* Like apfs_zero_file_tail */
static void
model_zero_tail(uint64_t size)
{
	uint32_t off = (uint32_t)(size % BS);
	uint64_t phys, nb;

	if (off == 0 || model_lookup(size - off, &phys) != 0)
		return;
	if (apfs_tail_is_zero(store[phys], off, BS))
		return;
	nb = model_alloc(1);
	memcpy(store[nb], store[phys], off);
	memset(store[nb] + off, 0, BS - off);
	model_replace(size - off, BS, nb);
}

/* Like apfs_truncate_file */
static void
model_truncate(uint64_t new_size)
{
	int i;

	if (new_size < fsize) {
		for (i = 0; i < next_ext_count; ) {
			struct ext e = ext[i];
			struct apfs_ext_plan p;

			apfs_ext_trim_plan(BS, e.start, e.len, new_size, &p);
			if (p.ep_action == APFS_EXT_KEEP) {
				i++;
				continue;
			}
			if (p.ep_free_count != 0)
				model_free(e.phys + p.ep_free_off,
				    p.ep_free_count);
			ext_remove(i);
			if (p.ep_action == APFS_EXT_TRIM)
				ext_insert(e.start, p.ep_new_len, e.phys);
			else
				continue;
			i++;
		}
		model_zero_tail(new_size);
	} else if (new_size > fsize) {
		model_zero_tail(fsize);
	}
	fsize = new_size;
}

/* Like apfs_vop_write */
static void
model_write(uint64_t off, const void *data, uint64_t len)
{
	uint32_t head = (uint32_t)(off % BS);
	uint64_t first = off - head;
	uint64_t end = off + len;
	uint64_t nblocks = (end - first + BS - 1) / BS;
	uint64_t run = model_alloc(nblocks);
	uint64_t done = 0, i;

	for (i = 0; i < nblocks; i++) {
		uint64_t logical = first + i * BS;
		uint32_t in = i == 0 ? head : 0;
		uint32_t n = BS - in;
		uint64_t old;

		if (n > len - done)
			n = (uint32_t)(len - done);
		if ((in != 0 || n < BS) && model_lookup(logical, &old) == 0) {
			uint32_t keep = apfs_block_data_end(BS, fsize, logical);

			memcpy(store[run + i], store[old], keep);
			memset(store[run + i] + keep, 0, BS - keep);
		}
		memcpy(store[run + i] + in, (const uint8_t *)data + done, n);
		done += n;
	}
	model_replace(first, nblocks * BS, run);
	if (end > fsize)
		fsize = end;
}

/* Like apfs_vop_read: holes and the padding past the extent read as 0 */
static void
model_read(uint64_t off, uint8_t *buf, uint64_t len)
{
	uint64_t i;

	for (i = 0; i < len; i++) {
		uint64_t phys;
		uint64_t pos = off + i;

		if (pos >= fsize || model_lookup(pos - pos % BS, &phys) != 0)
			buf[i] = 0;
		else
			buf[i] = store[phys][pos % BS];
	}
}

/* Every extent is whole blocks, none overlaps, none names a freed block */
static void
check_invariants(void)
{
	int i;
	uint64_t b;

	for (i = 0; i < next_ext_count; i++) {
		CHECK(ext[i].len % BS == 0);
		CHECK(ext[i].len != 0);
		CHECK(ext[i].start % BS == 0);
		if (i + 1 < next_ext_count)
			CHECK(ext[i].start + ext[i].len <= ext[i + 1].start);
		for (b = 0; b < ext[i].len / BS; b++)
			CHECK(!freed[ext[i].phys + b]);
	}
}

static bool
all_zero(const uint8_t *p, uint64_t n)
{
	uint64_t i;

	for (i = 0; i < n; i++)
		if (p[i] != 0)
			return false;
	return true;
}

static void
test_plan(void)
{
	struct apfs_ext_plan p;

	/* 1 block extent at 0, keep: new size inside the block */
	apfs_ext_trim_plan(BS, 0, BS, 7, &p);
	CHECK(p.ep_action == APFS_EXT_KEEP);
	apfs_ext_trim_plan(BS, 0, BS, BS, &p);
	CHECK(p.ep_action == APFS_EXT_KEEP);
	/* new size 0 removes everything */
	apfs_ext_trim_plan(BS, 0, BS, 0, &p);
	CHECK(p.ep_action == APFS_EXT_REMOVE && p.ep_free_count == 1);
	/* extent wholly past the new size */
	apfs_ext_trim_plan(BS, 3 * BS, 2 * BS, BS + 1, &p);
	CHECK(p.ep_action == APFS_EXT_REMOVE && p.ep_free_count == 2);
	/* 4 block extent cut inside the second block: 2 blocks stay */
	apfs_ext_trim_plan(BS, 0, 4 * BS, BS + 10, &p);
	CHECK(p.ep_action == APFS_EXT_TRIM && p.ep_new_len == 2 * BS);
	CHECK(p.ep_free_off == 2 && p.ep_free_count == 2);
	/* cut exactly at a block boundary */
	apfs_ext_trim_plan(BS, 0, 4 * BS, 2 * BS, &p);
	CHECK(p.ep_action == APFS_EXT_TRIM && p.ep_new_len == 2 * BS);
	CHECK(p.ep_free_off == 2 && p.ep_free_count == 2);
	/* extent that starts below and ends above the new size, offset start */
	apfs_ext_trim_plan(BS, 2 * BS, 4 * BS, 3 * BS + 1, &p);
	CHECK(p.ep_action == APFS_EXT_TRIM && p.ep_new_len == 2 * BS);
	CHECK(p.ep_free_off == 2 && p.ep_free_count == 2);
	/* old driver: extent length 7 (not a block multiple) is rounded up */
	apfs_ext_trim_plan(BS, 0, 7, 7, &p);
	CHECK(p.ep_action == APFS_EXT_TRIM && p.ep_new_len == BS);
	CHECK(p.ep_free_count == 0);
	/* old driver: length 4100 owns 2 blocks; cut to 1 block */
	apfs_ext_trim_plan(BS, 0, BS + 4, 100, &p);
	CHECK(p.ep_action == APFS_EXT_TRIM && p.ep_new_len == BS);
	CHECK(p.ep_free_off == 1 && p.ep_free_count == 1);

	/* data end of a block */
	CHECK(apfs_block_data_end(BS, 5, 0) == 5);
	CHECK(apfs_block_data_end(BS, BS, 0) == BS);
	CHECK(apfs_block_data_end(BS, 5, BS) == 0);
	CHECK(apfs_block_data_end(BS, BS + 9, BS) == 9);
	CHECK(apfs_block_data_end(BS, 3 * BS, BS) == BS);
	CHECK(apfs_block_data_end(BS, 0, 0) == 0);

	/* tail zero check */
	{
		uint8_t blk[BS];

		memset(blk, 0, sizeof(blk));
		CHECK(apfs_tail_is_zero(blk, 10, BS));
		blk[BS - 1] = 1;
		CHECK(!apfs_tail_is_zero(blk, 10, BS));
		CHECK(apfs_tail_is_zero(blk, BS, BS));
		blk[3] = 1;
		CHECK(apfs_tail_is_zero(blk, 4, BS) == false);
		blk[BS - 1] = 0;
		CHECK(apfs_tail_is_zero(blk, 4, BS));
		CHECK(!apfs_tail_is_zero(blk, 3, BS));
	}
}

static void
test_shrink_then_grow(void)
{
	uint8_t buf[BS * 3];

	/* "hello" written, cut to 2 bytes, grown to 10: he + 8 zeros */
	model_reset();
	model_write(0, "hello", 5);
	CHECK(fsize == 5);
	model_truncate(2);
	check_invariants();
	model_truncate(10);
	check_invariants();
	model_read(0, buf, 10);
	CHECK(memcmp(buf, "he", 2) == 0);
	CHECK(all_zero(buf + 2, 8));
	CHECK(fsize == 10);

	/* cut to 0 and grown: only zeros, the extent is gone */
	model_truncate(0);
	check_invariants();
	CHECK(next_ext_count == 0);
	model_truncate(100);
	model_read(0, buf, 100);
	CHECK(all_zero(buf, 100));
}

static void
test_multiblock(void)
{
	static uint8_t data[3 * BS], buf[3 * BS];
	int i;

	model_reset();
	memset(data, 'A', sizeof(data));
	model_write(0, data, sizeof(data));
	check_invariants();
	CHECK(next_ext_count == 1 && ext[0].len == 3 * BS);

	/* cut to 5000: blocks 0 and 1 stay, block 2 is freed */
	model_truncate(5000);
	check_invariants();
	CHECK(next_ext_count == 1 || next_ext_count == 2);
	CHECK(freed[ext[0].phys + 2] == true || next_ext_count == 2);
	for (i = 0; i < next_ext_count; i++)
		CHECK(ext[i].len % BS == 0);

	/* grow to 12000: bytes 5000.. read as zero, the first 5000 stay A */
	model_truncate(12000);
	check_invariants();
	model_read(0, buf, 12000);
	CHECK(buf[0] == 'A' && buf[4999] == 'A');
	CHECK(all_zero(buf + 5000, 12000 - 5000));

	/* cut to exactly one block, then to a few bytes in the same block */
	model_truncate(BS);
	check_invariants();
	model_truncate(10);
	check_invariants();
	model_truncate(BS);
	model_read(0, buf, BS);
	CHECK(buf[9] == 'A' && all_zero(buf + 10, BS - 10));
}

static void
test_write_past_end(void)
{
	static uint8_t buf[3 * BS];

	/* a stale tail in the old last block must not come back */
	model_reset();
	model_write(0, "hello", 5);
	/* stale bytes beyond EOF in the block, as an old driver left them */
	{
		uint64_t phys;

		CHECK(model_lookup(0, &phys) == 0);
		memset(store[phys] + 5, 'Z', 100);
	}
	model_write(100, "X", 1);
	check_invariants();
	model_read(0, buf, 101);
	CHECK(memcmp(buf, "hello", 5) == 0);
	CHECK(all_zero(buf + 5, 95));
	CHECK(buf[100] == 'X');
	CHECK(fsize == 101);

	/* write into a hole several blocks past the end */
	model_write(2 * BS + 10, "Y", 1);
	check_invariants();
	model_read(BS, buf, 2 * BS + 11 - BS);
	CHECK(all_zero(buf, BS + 10));
	CHECK(buf[BS + 10] == 'Y');

	/* overwrite inside the file keeps the neighbours */
	model_write(2, "LL", 2);
	check_invariants();
	model_read(0, buf, 6);
	CHECK(memcmp(buf, "heLLo", 5) == 0 && buf[5] == 0);
}

int
main(void)
{
	test_plan();
	test_shrink_then_grow();
	test_multiblock();
	test_write_past_end();

	printf("%d checks, %d failure(s)\n", checks, failures);
	return failures != 0;
}
