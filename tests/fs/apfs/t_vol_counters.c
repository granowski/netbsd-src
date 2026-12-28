/*	$NetBSD$	*/

/*
 * Host-side test of the volume counters the driver keeps in the volume
 * superblock (apfs_sb_count_blocks and apfs_sb_count_object).
 *
 * The code under test is not copied here. run_t_vol_counters.sh cuts it out
 * of sys/fs/apfs/apfs_subr.c (between the APFS_VOL_CNT_* markers) and this
 * file includes the result. The kernel facilities it uses are replaced by
 * hoststub/hoststub.h.
 *
 * The rules under test:
 *  - apfs_fs_alloc_count is the number of blocks the volume owns (every
 *    volume block except the superblock, as macOS counts: 238 for the 239
 *    blocks of the macOS-formatted 2 GB disk, 5 on a fresh volume);
 *  - apfs_total_blocks_alloced and _freed only grow;
 *  - a file counts in apfs_num_files, a symlink in apfs_num_symlinks, a
 *    directory in apfs_num_directories, anything else in
 *    apfs_num_other_fsobjects, and no counter goes below 0;
 *  - an aborted transaction restores the superblock snapshot, so every
 *    counter returns to its old value (apfs_tx_abort does this copy).
 */

#include <sys/stat.h>

#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

#include "vol_cnt.inc"

static int failures;
static int checks;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

#define ALLOC(sb)	le64toh((sb)->apfs_fs_alloc_count)
#define TALLOC(sb)	le64toh((sb)->apfs_total_blocks_alloced)
#define TFREED(sb)	le64toh((sb)->apfs_total_blocks_freed)
#define FILES(sb)	le64toh((sb)->apfs_num_files)
#define DIRS(sb)	le64toh((sb)->apfs_num_directories)
#define LINKS(sb)	le64toh((sb)->apfs_num_symlinks)
#define OTHER(sb)	le64toh((sb)->apfs_num_other_fsobjects)

int
main(void)
{
	apfs_superblock_t sb, snap;

	/* A fresh newfs_apfs volume: five counted blocks, nothing freed. */
	memset(&sb, 0, sizeof(sb));
	sb.apfs_fs_alloc_count = htole64(5);
	sb.apfs_total_blocks_alloced = htole64(5);

	/*
	 * Create a file with 3 data blocks: the transaction allocates a new
	 * inode-tree leaf and the volume object map copy it replaces (2 new
	 * blocks, 2 old queued) and the 3 data blocks.
	 */
	CHECK(apfs_sb_count_blocks(&sb, 5, 2));
	apfs_sb_count_object(&sb, S_IFREG, 1);
	CHECK(ALLOC(&sb) == 8);
	CHECK(TALLOC(&sb) == 10);
	CHECK(TFREED(&sb) == 2);
	CHECK(FILES(&sb) == 1 && DIRS(&sb) == 0 && LINKS(&sb) == 0);

	/* Overwrite one block: one block in, one out, the count is stable. */
	CHECK(apfs_sb_count_blocks(&sb, 3, 3));
	CHECK(ALLOC(&sb) == 8);
	CHECK(TALLOC(&sb) == 13);
	CHECK(TFREED(&sb) == 5);

	/* mkdir and symlink: separate counters. */
	CHECK(apfs_sb_count_blocks(&sb, 4, 2));
	apfs_sb_count_object(&sb, S_IFDIR, 1);
	CHECK(apfs_sb_count_blocks(&sb, 3, 2));
	apfs_sb_count_object(&sb, S_IFLNK, 1);
	CHECK(FILES(&sb) == 1 && DIRS(&sb) == 1 && LINKS(&sb) == 1);
	CHECK(OTHER(&sb) == 0);
	CHECK(ALLOC(&sb) == 11);

	/* An object that is none of the three goes to the other counter. */
	apfs_sb_count_object(&sb, S_IFIFO, 1);
	CHECK(OTHER(&sb) == 1 && FILES(&sb) == 1);

	/* Unlink the symlink: the symlink counter drops, not the file one. */
	apfs_sb_count_object(&sb, S_IFLNK, -1);
	CHECK(LINKS(&sb) == 0 && FILES(&sb) == 1);
	apfs_sb_count_object(&sb, S_IFREG, -1);
	apfs_sb_count_object(&sb, S_IFDIR, -1);
	apfs_sb_count_object(&sb, S_IFIFO, -1);
	CHECK(FILES(&sb) == 0 && DIRS(&sb) == 0 && OTHER(&sb) == 0);

	/* A counter never goes below 0. */
	apfs_sb_count_object(&sb, S_IFREG, -1);
	apfs_sb_count_object(&sb, S_IFDIR, -1);
	CHECK(FILES(&sb) == 0 && DIRS(&sb) == 0);

	/* Delete everything the file owned: frees lower the count. */
	CHECK(apfs_sb_count_blocks(&sb, 1, 5));
	CHECK(ALLOC(&sb) == 7);

	/* An abort restores the snapshot taken at tx_begin. */
	memcpy(&snap, &sb, sizeof(sb));
	CHECK(apfs_sb_count_blocks(&sb, 9, 1));
	apfs_sb_count_object(&sb, S_IFREG, 1);
	CHECK(ALLOC(&sb) != ALLOC(&snap));
	memcpy(&sb, &snap, sizeof(sb));
	CHECK(ALLOC(&sb) == 7);
	CHECK(FILES(&sb) == 0);
	CHECK(memcmp(&sb, &snap, sizeof(sb)) == 0);

	/*
	 * More frees than the volume owned: the count is clamped to 0, the
	 * totals still add up, and the caller is told (and logs it).
	 */
	memset(&sb, 0, sizeof(sb));
	sb.apfs_fs_alloc_count = htole64(2);
	CHECK(!apfs_sb_count_blocks(&sb, 1, 10));
	CHECK(ALLOC(&sb) == 0);
	CHECK(TALLOC(&sb) == 1 && TFREED(&sb) == 10);

	/* The macOS reference disk: 238 counted blocks stay stable. */
	memset(&sb, 0, sizeof(sb));
	sb.apfs_fs_alloc_count = htole64(238);
	CHECK(apfs_sb_count_blocks(&sb, 0, 0));
	CHECK(ALLOC(&sb) == 238);

	printf("%d checks, %d failure(s)\n", checks, failures);
	return failures != 0;
}
