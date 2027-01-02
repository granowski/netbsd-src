/*	$NetBSD$	*/

/* Host-side tests of the production Space Manager range helpers. */
#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

#include "sm_range.inc"

static int checks;
static int failures;

#define CHECK(cond) do {                                                \
	checks++;                                                        \
	if (!(cond)) {                                                    \
		failures++;                                                \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
	}                                                               \
} while (0)

int
main(void)
{
	struct apfsmount amp;
	apfs_exclusion_table_t table;

	memset(&amp, 0, sizeof(amp));
	amp.am_nx.nx_block_count = htole64(100);
	amp.am_nx.nx_xp_desc_base = htole64(10);
	amp.am_nx.nx_xp_desc_blocks = htole32(2);
	amp.am_nx.nx_xp_data_base = htole64(20);
	amp.am_nx.nx_xp_data_blocks = htole32(4);
	amp.am_nx.nx_blocked_out_prange.pr_start_paddr = htole64(30);
	amp.am_nx.nx_blocked_out_prange.pr_block_count = htole64(2);

	CHECK(apfs_range_valid(&amp, 0, 0));
	CHECK(apfs_range_valid(&amp, 99, 1));
	CHECK(!apfs_range_valid(&amp, 99, 2));
	CHECK(!apfs_range_valid(&amp, UINT64_MAX, 2));
	CHECK(!apfs_range_valid(&amp, 0, (uint64_t)INT64_MAX + 1));

	CHECK(!apfs_range_overlaps(10, 2, 12, 1));
	CHECK(apfs_range_overlaps(10, 3, 12, 1));
	CHECK(!apfs_range_overlaps(10, 0, 10, 1));

	CHECK(apfs_build_container_exclusions(&amp, &table) == 0);
	CHECK(table.aet_count == 4);
	CHECK(apfs_spaceman_candidate_safe(&amp, &table, 5));
	CHECK(!apfs_spaceman_candidate_safe(&amp, &table, 0));
	CHECK(!apfs_spaceman_candidate_safe(&amp, &table, 10));
	CHECK(apfs_spaceman_candidate_safe(&amp, &table, 12));
	CHECK(!apfs_spaceman_candidate_safe(&amp, &table, 20));
	CHECK(apfs_spaceman_candidate_safe(&amp, &table, 24));
	CHECK(!apfs_spaceman_candidate_safe(&amp, &table, 30));
	CHECK(apfs_spaceman_candidate_safe(&amp, &table, 32));
	CHECK(!apfs_spaceman_candidate_safe(&amp, &table, 100));
	CHECK(apfs_exclusion_add(&amp, &table, 11, 1, "overlap") == EINVAL);

	for (uint64_t start = 40; start < 52; start++)
		CHECK(apfs_exclusion_add(&amp, &table, start, 1, "fill") == 0);
	CHECK(table.aet_count == APFS_EXCLUSION_MAX_RANGES);
	CHECK(apfs_exclusion_add(&amp, &table, 60, 1, "full") == EINVAL);

	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}

