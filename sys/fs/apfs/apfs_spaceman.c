/*	$NetBSD$	*/
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/endian.h>
#include <fs/apfs/apfs.h>
#include "apfs_internal.h"

/* APFS_SM_RANGE_BEGIN: extracted by tests/fs/apfs/run_t_spaceman_ranges.sh */
bool
apfs_spaceman_paddr_valid(struct apfsmount *amp, uint64_t paddr)
{
	uint64_t block_count = le64toh(amp->am_nx.nx_block_count);

	return paddr != 0 && paddr < block_count && paddr <= INT64_MAX;
}

bool
apfs_range_valid(struct apfsmount *amp, uint64_t start, uint64_t len)
{
	uint64_t block_count = le64toh(amp->am_nx.nx_block_count);

	if (len == 0)
		return true;
	if (start > INT64_MAX || len > INT64_MAX)
		return false;
	if (start + len < start || start + len > block_count)
		return false;
	return true;
}

bool
apfs_range_overlaps(uint64_t s1, uint64_t l1, uint64_t s2, uint64_t l2)
{
	if (l1 == 0 || l2 == 0)
		return false;
	return s1 < (s2 + l2) && s2 < (s1 + l1);
}

int
apfs_exclusion_add(struct apfsmount *amp, apfs_exclusion_table_t *table,
    uint64_t start, uint64_t len, const char *desc)
{
	if (len == 0)
		return 0;

	if (!apfs_range_valid(amp, start, len)) {
		printf("apfs_spaceman: invalid exclusion range for %s "
		    "(start %llu, len %llu, container blocks %llu)\n",
		    desc, (unsigned long long)start, (unsigned long long)len,
		    (unsigned long long)le64toh(amp->am_nx.nx_block_count));
		return EINVAL;
	}

	for (uint32_t i = 0; i < table->aet_count; i++) {
		if (apfs_range_overlaps(start, len,
		    table->aet_ranges[i].ar_start,
		    table->aet_ranges[i].ar_len)) {
			printf("apfs_spaceman: exclusion range overlap: %s "
			    "(%llu..%llu) overlaps with range %u (%llu..%llu)\n",
			    desc, (unsigned long long)start,
			    (unsigned long long)(start + len - 1), i,
			    (unsigned long long)table->aet_ranges[i].ar_start,
			    (unsigned long long)(table->aet_ranges[i].ar_start +
			    table->aet_ranges[i].ar_len - 1));
			return EINVAL;
		}
	}

	if (table->aet_count >= APFS_EXCLUSION_MAX_RANGES) {
		printf("apfs_spaceman: exclusion table full\n");
		return EINVAL;
	}

	table->aet_ranges[table->aet_count].ar_start = start;
	table->aet_ranges[table->aet_count].ar_len = len;
	table->aet_count++;
	return 0;
}

int
apfs_build_container_exclusions(struct apfsmount *amp,
    apfs_exclusion_table_t *table)
{
	int error;

	memset(table, 0, sizeof(*table));

	/* Block 0: Container Superblock */
	error = apfs_exclusion_add(amp, table, 0, 1, "container superblock");
	if (error != 0)
		return error;

	/* Checkpoint Descriptor Ring */
	error = apfs_exclusion_add(amp, table,
	    (uint64_t)le64toh((uint64_t)amp->am_nx.nx_xp_desc_base),
	    (uint64_t)le32toh(amp->am_nx.nx_xp_desc_blocks),
	    "checkpoint descriptor ring");
	if (error != 0)
		return error;

	/* Checkpoint Data Ring */
	error = apfs_exclusion_add(amp, table,
	    (uint64_t)le64toh((uint64_t)amp->am_nx.nx_xp_data_base),
	    (uint64_t)le32toh(amp->am_nx.nx_xp_data_blocks),
	    "checkpoint data ring");
	if (error != 0)
		return error;

	/* Blocked out prange (if specified) */
	if (le64toh(amp->am_nx.nx_blocked_out_prange.pr_block_count) > 0) {
		error = apfs_exclusion_add(amp, table,
		    (uint64_t)le64toh((uint64_t)amp->am_nx.nx_blocked_out_prange.pr_start_paddr),
		    le64toh(amp->am_nx.nx_blocked_out_prange.pr_block_count),
		    "blocked out prange");
		if (error != 0)
			return error;
	}

	return 0;
}

bool
apfs_spaceman_candidate_safe(struct apfsmount *amp,
    const apfs_exclusion_table_t *table, uint64_t paddr)
{
	if (!apfs_spaceman_paddr_valid(amp, paddr))
		return false;

	if (table != NULL) {
		for (uint32_t i = 0; i < table->aet_count; i++) {
			uint64_t start = table->aet_ranges[i].ar_start;
			uint64_t len = table->aet_ranges[i].ar_len;
			if (paddr >= start && paddr < start + len)
				return false;
		}
	}

	return true;
}
/* APFS_SM_RANGE_END */



