/*	$NetBSD$	*/
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/endian.h>
#include <sys/buf.h>
#include <sys/kernel.h>
#include <sys/kmem.h>
#include <sys/mutex.h>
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




/*
 * The Space Manager implementation follows. It is kept in this translation
 * unit so the on-disk space-management code has a clear module boundary.
 */

int
apfs_resv_init(struct apfsmount *amp)
{
	mutex_init(&amp->am_resv_pool.rp_lock, MUTEX_DEFAULT, IPL_NONE);
	amp->am_resv_pool.rp_total_reserved = 0;
	amp->am_resv_pool.rp_last_chunk = 0;
	amp->am_resv_pool.rp_last_bit = 0;
	LIST_INIT(&amp->am_resv_pool.rp_entries);
	return 0;
}

void
apfs_resv_destroy(struct apfsmount *amp)
{
	apfs_resv_entry_t *entry, *tmp;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	entry = LIST_FIRST(&amp->am_resv_pool.rp_entries);
	while (entry != NULL) {
		tmp = LIST_NEXT(entry, re_link);
		LIST_REMOVE(entry, re_link);
		kmem_free(entry, sizeof(*entry));
		entry = tmp;
	}
	amp->am_resv_pool.rp_total_reserved = 0;
	mutex_exit(&amp->am_resv_pool.rp_lock);
	mutex_destroy(&amp->am_resv_pool.rp_lock);
	apfs_free_spill_destroy(amp);
}

static bool
apfs_resv_is_reserved_locked(struct apfsmount *amp, uint64_t paddr, uint64_t count)
{
	apfs_resv_entry_t *entry;

	if (count == 0)
		return false;

	LIST_FOREACH(entry, &amp->am_resv_pool.rp_entries, re_link) {
		if (apfs_range_overlaps(paddr, count,
		    entry->re_paddr, entry->re_block_count)) {
			return true;
		}
	}
	return false;
}

bool
apfs_resv_is_reserved(struct apfsmount *amp, uint64_t paddr, uint64_t count)
{
	bool reserved;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	reserved = apfs_resv_is_reserved_locked(amp, paddr, count);
	mutex_exit(&amp->am_resv_pool.rp_lock);

	return reserved;
}

int
apfs_resv_alloc(struct apfsmount *amp, apfs_resv_tx_t *tx, uint64_t count,
    apfs_paddr_t *paddrp)
{
	struct buf *smbp = NULL, *cibp = NULL, *bp = NULL;
	spaceman_phys_t *sm;
	spaceman_device_t *dev;
	apfs_exclusion_table_t excl_table;
	uint64_t block_count, chunk_count, ip_block_count;
	uint32_t blocks_per_chunk, chunks_per_cib, cib_count, addr_offset;
	uint32_t ip_bm_block_count;
	apfs_paddr_t spaceman_paddr, ip_base, ip_bm_base;
	const apfs_paddr_t *cib_addrs;
	int error, scan_error = 0;

	if (count == 0 || paddrp == NULL || count > INT64_MAX ||
	    (tx != NULL && tx->rt_tx_id == 0))
		return EINVAL;

	*paddrp = 0;

	if (le64toh(amp->am_nx.nx_spaceman_oid) == 0)
		return EINVAL;

	error = apfs_build_container_exclusions(amp, &excl_table);
	if (error != 0)
		return error;

	error = apfs_checkpoint_lookup(amp,
	    le64toh(amp->am_nx.nx_spaceman_oid), 0, &spaceman_paddr);
	if (error != 0)
		return error;

	if (!apfs_spaceman_paddr_valid(amp, spaceman_paddr))
		return EINVAL;

	APFS_TRACE("resv_alloc xid=0x%llx read spaceman paddr=%lld\n",
	    (unsigned long long)(tx != NULL ? tx->rt_tx_id : 0),
	    (long long)spaceman_paddr);
	error = apfs_bread(amp, spaceman_paddr, &smbp);
	APFS_TRACE("resv_alloc spaceman bread paddr=%lld error=%d\n",
	    (long long)spaceman_paddr, error);
	if (error != 0)
		return error;

	sm = (spaceman_phys_t *)smbp->b_data;
	if (!apfs_checksum_valid(amp, sm) ||
	    le64toh(sm->o.o_oid) != le64toh(amp->am_nx.nx_spaceman_oid) ||
	    le64toh(sm->o.o_xid) > amp->am_checkpoint_xid ||
	    (le32toh(sm->o.o_type) & OBJECT_TYPE_MASK) != OBJ_SPACEMAN) {
		brelse(smbp, 0);
		return EINVAL;
	}

	blocks_per_chunk = le32toh(sm->sm_blocks_per_chunk);
	chunks_per_cib = le32toh(sm->sm_chunks_per_cib);
	dev = &sm->sm_dev[0];
	block_count = le64toh(dev->sm_block_count);
	chunk_count = le64toh(dev->sm_chunk_count);
	cib_count = le32toh(dev->sm_cib_count);
	addr_offset = le32toh(dev->sm_addr_offset);

	if (blocks_per_chunk == 0 || chunks_per_cib == 0 ||
	    chunk_count == 0 || cib_count == 0 ||
	    addr_offset < sizeof(*sm) || addr_offset > amp->am_block_size ||
	    cib_count > (amp->am_block_size - addr_offset) / sizeof(apfs_paddr_t)) {
		brelse(smbp, 0);
		return EINVAL;
	}

	ip_block_count = le64toh(sm->sm_ip_block_count);
	ip_bm_block_count = le32toh(sm->sm_ip_bm_block_count);
	ip_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_base);
	ip_bm_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_bm_base);

	if (ip_block_count > 0 &&
	    apfs_range_valid(amp, (uint64_t)ip_base, ip_block_count)) {
		(void)apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_base,
		    ip_block_count, "internal pool data");
	}
	if (ip_bm_block_count > 0 &&
	    apfs_range_valid(amp, (uint64_t)ip_bm_base,
	    (uint64_t)ip_bm_block_count)) {
		(void)apfs_exclusion_add(amp, &excl_table,
		    (uint64_t)ip_bm_base, (uint64_t)ip_bm_block_count,
		    "internal pool bitmap");
	}

	cib_addrs = (const apfs_paddr_t *)((const uint8_t *)sm + addr_offset);

	APFS_TRACE("resv_alloc wait rp_lock xid=0x%llx\n",
	    (unsigned long long)(tx != NULL ? tx->rt_tx_id : 0));
	mutex_enter(&amp->am_resv_pool.rp_lock);
	APFS_TRACE("resv_alloc acquired rp_lock xid=0x%llx\n",
	    (unsigned long long)(tx != NULL ? tx->rt_tx_id : 0));

	uint64_t start_chunk = amp->am_resv_pool.rp_last_chunk % chunk_count;
	uint32_t start_bit = amp->am_resv_pool.rp_last_bit;
	bool found = false;
	uint64_t found_paddr = 0;

	for (uint64_t c_offset = 0; c_offset < chunk_count && !found; c_offset++) {
		uint64_t chunk_idx = (start_chunk + c_offset) % chunk_count;
		uint32_t cib_idx = chunk_idx / chunks_per_cib;
		uint32_t chunk_in_cib = chunk_idx % chunks_per_cib;

		if (cib_idx >= cib_count)
			continue;

		apfs_paddr_t cib_paddr = (apfs_paddr_t)le64toh(
		    (uint64_t)cib_addrs[cib_idx]);
		if (!apfs_spaceman_paddr_valid(amp, (uint64_t)cib_paddr))
			continue;

		APFS_TRACE("resv_alloc read CIB chunk=%llu paddr=%lld\n",
		    (unsigned long long)chunk_idx, (long long)cib_paddr);
		error = apfs_bread(amp, cib_paddr, &cibp);
		APFS_TRACE("resv_alloc CIB bread paddr=%lld error=%d\n",
		    (long long)cib_paddr, error);
		if (error != 0) {
			printf("apfs_resv_alloc: CIB chunk %llu block %lld: error %d\n",
			    (unsigned long long)chunk_idx, (long long)cib_paddr, error);
			if (scan_error == 0)
				scan_error = error;
			continue;
		}

		chunk_info_block_phys_t *cib = (chunk_info_block_phys_t *)cibp->b_data;
		if (!apfs_checksum_valid(amp, cib) ||
		    (le32toh(cib->cib_o.o_type) & OBJECT_TYPE_MASK) !=
		    OBJ_SPACEMAN_CIB) {
			brelse(cibp, 0);
			cibp = NULL;
			continue;
		}

		chunk_info_phys_t *chunk = &cib->cib_chunk_info[chunk_in_cib];
		uint32_t ci_free_count = le32toh(chunk->ci_free_count);
		apfs_paddr_t bitmap_paddr = (apfs_paddr_t)le64toh(
		    (uint64_t)chunk->ci_bitmap_addr);
		uint64_t chunk_start = (uint64_t)chunk_idx * blocks_per_chunk;
		uint32_t expected_blocks =
		    (chunk_start + blocks_per_chunk > block_count) ?
		    (uint32_t)(block_count - chunk_start) : blocks_per_chunk;

		if (ci_free_count < count || bitmap_paddr == 0 ||
		    !apfs_spaceman_paddr_valid(amp, (uint64_t)bitmap_paddr)) {
			brelse(cibp, 0);
			cibp = NULL;
			continue;
		}

		APFS_TRACE("resv_alloc read bitmap chunk=%llu paddr=%lld\n",
		    (unsigned long long)chunk_idx, (long long)bitmap_paddr);
		error = apfs_bread(amp, bitmap_paddr, &bp);
		APFS_TRACE("resv_alloc bitmap bread paddr=%lld error=%d\n",
		    (long long)bitmap_paddr, error);
		if (error != 0) {
			printf("apfs_resv_alloc: bitmap chunk %llu block %lld: error %d\n",
			    (unsigned long long)chunk_idx,
			    (long long)bitmap_paddr, error);
			if (scan_error == 0)
				scan_error = error;
			brelse(cibp, 0);
			cibp = NULL;
			continue;
		}

		const uint8_t *bitmap = (const uint8_t *)bp->b_data;
		uint32_t bit_start = (c_offset == 0) ? start_bit : 0;
		if (bit_start >= expected_blocks)
			bit_start = 0;

		for (uint32_t bit = bit_start; bit + count <= expected_blocks; bit++) {
			bool run_ok = true;
			for (uint64_t k = 0; k < count; k++) {
				uint32_t b = bit + (uint32_t)k;
				uint64_t blk = chunk_start + b;

				if ((bitmap[b >> 3] & (1U << (b & 7))) != 0) {
					run_ok = false;
					bit = b;
					break;
				}
				if (!apfs_spaceman_candidate_safe(amp, &excl_table,
				    blk)) {
					run_ok = false;
					break;
				}
				if (apfs_resv_is_reserved_locked(amp, blk, 1)) {
					run_ok = false;
					break;
				}
			}
			if (run_ok) {
				found_paddr = chunk_start + bit;
				amp->am_resv_pool.rp_last_chunk = chunk_idx;
				amp->am_resv_pool.rp_last_bit = bit + (uint32_t)count;
				found = true;
				break;
			}
		}

		if (!found && c_offset == 0 && bit_start > 0) {
			for (uint32_t bit = 0; bit + count <= bit_start &&
			    bit + count <= expected_blocks; bit++) {
				bool run_ok = true;
				for (uint64_t k = 0; k < count; k++) {
					uint32_t b = bit + (uint32_t)k;
					uint64_t blk = chunk_start + b;

					if ((bitmap[b >> 3] & (1U << (b & 7))) != 0) {
						run_ok = false;
						bit = b;
						break;
					}
					if (!apfs_spaceman_candidate_safe(amp,
					    &excl_table, blk)) {
						run_ok = false;
						break;
					}
					if (apfs_resv_is_reserved_locked(amp, blk, 1)) {
						run_ok = false;
						break;
					}
				}
				if (run_ok) {
					found_paddr = chunk_start + bit;
					amp->am_resv_pool.rp_last_chunk = chunk_idx;
					amp->am_resv_pool.rp_last_bit =
					    bit + (uint32_t)count;
					found = true;
					break;
				}
			}
		}

		brelse(bp, 0);
		bp = NULL;
		brelse(cibp, 0);
		cibp = NULL;
	}

	brelse(smbp, 0);
	smbp = NULL;

	if (!found) {
		APFS_TRACE("resv_alloc no block found; release rp_lock\n");
		mutex_exit(&amp->am_resv_pool.rp_lock);
		return scan_error != 0 ? scan_error : ENOSPC;
	}

	apfs_resv_entry_t *pool_entry = kmem_zalloc(sizeof(*pool_entry), KM_SLEEP);
	pool_entry->re_paddr = found_paddr;
	pool_entry->re_block_count = count;
	pool_entry->re_tx_id = (tx != NULL) ? tx->rt_tx_id : 0;
	LIST_INSERT_HEAD(&amp->am_resv_pool.rp_entries, pool_entry, re_link);
	amp->am_resv_pool.rp_total_reserved += count;

	if (tx != NULL) {
		apfs_resv_entry_t *tx_entry = kmem_zalloc(sizeof(*tx_entry), KM_SLEEP);
		tx_entry->re_paddr = found_paddr;
		tx_entry->re_block_count = count;
		tx_entry->re_tx_id = tx->rt_tx_id;
		LIST_INSERT_HEAD(&tx->rt_entries, tx_entry, re_link);
		tx->rt_count += count;
	}

	mutex_exit(&amp->am_resv_pool.rp_lock);

	*paddrp = (apfs_paddr_t)found_paddr;
	APFS_TRACE("resv_alloc success paddr=%llu count=%llu\n",
	    (unsigned long long)found_paddr, (unsigned long long)count);
	return 0;
}

/*
 * Drop the pool reservations that belong to one transaction reservation.
 * Match owner and range so another transaction's reservation is not released.
 * The caller holds rp_lock.
 */
static void
apfs_resv_pool_release(struct apfsmount *amp, const apfs_resv_entry_t *tx_entry)
{
	apfs_resv_entry_t *p_entry, *p_tmp;

	for (p_entry = LIST_FIRST(&amp->am_resv_pool.rp_entries);
	    p_entry != NULL; p_entry = p_tmp) {
		p_tmp = LIST_NEXT(p_entry, re_link);
		if (p_entry->re_tx_id != tx_entry->re_tx_id ||
		    p_entry->re_paddr < tx_entry->re_paddr ||
		    p_entry->re_block_count > tx_entry->re_block_count ||
		    p_entry->re_paddr - tx_entry->re_paddr >
		    tx_entry->re_block_count - p_entry->re_block_count)
			continue;
		LIST_REMOVE(p_entry, re_link);
		if (amp->am_resv_pool.rp_total_reserved >= p_entry->re_block_count)
			amp->am_resv_pool.rp_total_reserved -= p_entry->re_block_count;
		else
			amp->am_resv_pool.rp_total_reserved = 0;
		kmem_free(p_entry, sizeof(*p_entry));
	}
}

/* Release a committed transaction's reservations from the global pool. */
void
apfs_resv_commit(struct apfsmount *amp, apfs_resv_tx_t *tx)
{
	apfs_resv_entry_t *tx_entry, *tx_tmp;

	if (tx == NULL)
		return;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	tx_entry = LIST_FIRST(&tx->rt_entries);
	while (tx_entry != NULL) {
		tx_tmp = LIST_NEXT(tx_entry, re_link);
		apfs_resv_pool_release(amp, tx_entry);
		LIST_REMOVE(tx_entry, re_link);
		kmem_free(tx_entry, sizeof(*tx_entry));
		tx_entry = tx_tmp;
	}
	tx->rt_count = 0;
	mutex_exit(&amp->am_resv_pool.rp_lock);
}

void
apfs_resv_abort(struct apfsmount *amp, apfs_resv_tx_t *tx)
{
	apfs_resv_entry_t *tx_entry, *tx_tmp;

	if (tx == NULL)
		return;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	tx_entry = LIST_FIRST(&tx->rt_entries);
	while (tx_entry != NULL) {
		tx_tmp = LIST_NEXT(tx_entry, re_link);
		apfs_resv_pool_release(amp, tx_entry);
		LIST_REMOVE(tx_entry, re_link);
		kmem_free(tx_entry, sizeof(*tx_entry));
		tx_entry = tx_tmp;
	}
	tx->rt_count = 0;
	mutex_exit(&amp->am_resv_pool.rp_lock);
}

int
apfs_resv_free(struct apfsmount *amp, apfs_paddr_t paddr, uint64_t count)
{
	apfs_resv_entry_t *entry, *tmp;
	int error = ENOENT;

	if (count == 0 || paddr < 0 ||
	    !apfs_range_valid(amp, (uint64_t)paddr, count))
		return EINVAL;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	/* Transaction entries are staged at commit; they cannot be trimmed here. */
	LIST_FOREACH(entry, &amp->am_resv_pool.rp_entries, re_link) {
		if (entry->re_tx_id != 0 &&
		    apfs_range_overlaps(entry->re_paddr, entry->re_block_count,
		    (uint64_t)paddr, count)) {
			mutex_exit(&amp->am_resv_pool.rp_lock);
			return EBUSY;
		}
	}
	entry = LIST_FIRST(&amp->am_resv_pool.rp_entries);
	while (entry != NULL) {
		tmp = LIST_NEXT(entry, re_link);
		if (entry->re_paddr == (uint64_t)paddr &&
		    entry->re_block_count == count) {
			LIST_REMOVE(entry, re_link);
			if (amp->am_resv_pool.rp_total_reserved >= count)
				amp->am_resv_pool.rp_total_reserved -= count;
			else
				amp->am_resv_pool.rp_total_reserved = 0;
			kmem_free(entry, sizeof(*entry));
			error = 0;
			break;
		} else if (entry->re_paddr == (uint64_t)paddr && entry->re_block_count > count) {
			entry->re_paddr += count;
			entry->re_block_count -= count;
			if (amp->am_resv_pool.rp_total_reserved >= count)
				amp->am_resv_pool.rp_total_reserved -= count;
			else
				amp->am_resv_pool.rp_total_reserved = 0;
			error = 0;
			break;
		}
		entry = tmp;
	}
	mutex_exit(&amp->am_resv_pool.rp_lock);
	return error;
}

int
apfs_validate_spaceman(struct apfsmount *amp)
{
	struct buf *smbp, *cibp;
	spaceman_phys_t *sm;
	spaceman_device_t *dev;
	apfs_exclusion_table_t excl_table;
	uint64_t block_count, chunk_count, expected_cib_count;
	uint64_t total_free = 0;
	uint64_t first_clear_free = 0, first_set_free = 0;
	uint64_t first_clear_bitmap = 0, first_set_bitmap = 0;
	uint64_t first_clear_chunk = 0, first_set_chunk = 0;
	uint64_t ip_block_count, fs_reserve_block_count, fs_reserve_alloc_count;
	uint64_t active_fq_entries = 0;
	uint32_t first_clear_bit = 0, first_set_bit = 0;
	uint32_t blocks_per_chunk, chunks_per_cib, cib_count, addr_offset;
	uint32_t struct_size, ip_bm_block_count;
	apfs_paddr_t ip_bm_base, ip_base;
	int free_bit_value = -1;
	bool have_clear_candidate = false, have_set_candidate = false;
	bool have_bitmap = false, have_unmapped_chunk = false;
	apfs_paddr_t spaceman_paddr;
	int error;

	amp->am_spaceman_write_safe = false;
	amp->am_fq_oldest_xid = 0;

	if (le64toh(amp->am_nx.nx_spaceman_oid) == 0)
		return EINVAL;
	error = apfs_checkpoint_lookup(amp,
	    le64toh(amp->am_nx.nx_spaceman_oid), 0, &spaceman_paddr);
	if (error != 0) {
		printf("apfs_spaceman: checkpoint lookup for OID 0x%llx "
		    "failed: error %d\n",
		    (unsigned long long)le64toh(amp->am_nx.nx_spaceman_oid),
		    error);
		return error;
	}
	if (!apfs_spaceman_paddr_valid(amp, spaceman_paddr)) {
		printf("apfs_spaceman: OID 0x%llx maps outside the container "
		    "(block %lld)\n",
		    (unsigned long long)le64toh(amp->am_nx.nx_spaceman_oid),
		    (long long)spaceman_paddr);
		return EINVAL;
	}
	error = apfs_bread(amp, spaceman_paddr, &smbp);
	if (error != 0) {
		printf("apfs_spaceman: cannot read object at block %lld: "
		    "error %d\n", (long long)spaceman_paddr, error);
		return error;
	}

	sm = (spaceman_phys_t *)smbp->b_data;
	if (!apfs_checksum_valid(amp, sm) ||
	    le64toh(sm->o.o_oid) !=
	    le64toh(amp->am_nx.nx_spaceman_oid) ||
	    le64toh(sm->o.o_xid) > amp->am_checkpoint_xid ||
	    (le32toh(sm->o.o_type) & OBJECT_TYPE_MASK) != OBJ_SPACEMAN) {
		printf("apfs_spaceman: invalid object header at block %lld "
		    "(oid 0x%llx xid 0x%llx type 0x%x)\n",
		    (long long)spaceman_paddr,
		    (unsigned long long)le64toh(sm->o.o_oid),
		    (unsigned long long)le64toh(sm->o.o_xid),
		    le32toh(sm->o.o_type));
		brelse(smbp, 0);
		return EINVAL;
	}

	blocks_per_chunk = le32toh(sm->sm_blocks_per_chunk);
	chunks_per_cib = le32toh(sm->sm_chunks_per_cib);
	struct_size = le32toh(sm->sm_struct_size);
	dev = &sm->sm_dev[0];
	block_count = le64toh(dev->sm_block_count);
	chunk_count = le64toh(dev->sm_chunk_count);
	cib_count = le32toh(dev->sm_cib_count);
	addr_offset = le32toh(dev->sm_addr_offset);

	if (le32toh(sm->sm_block_size) != amp->am_block_size ||
	    blocks_per_chunk == 0 || chunks_per_cib == 0 ||
	    struct_size > amp->am_block_size ||
	    block_count != le64toh(amp->am_nx.nx_block_count) ||
	    chunk_count == 0 || cib_count == 0) {
		printf("apfs_spaceman: invalid geometry (block size %u/%u, "
		    "blocks %llu/%llu, chunks %llu, blocks/chunk %u, "
		    "chunks/CIB %u, CIBs %u, structure size %u)\n",
		    le32toh(sm->sm_block_size), amp->am_block_size,
		    (unsigned long long)block_count,
		    (unsigned long long)le64toh(amp->am_nx.nx_block_count),
		    (unsigned long long)chunk_count, blocks_per_chunk,
		    chunks_per_cib, cib_count, struct_size);
		brelse(smbp, 0);
		return EINVAL;
	}
	if (le32toh(dev->sm_cab_count) != 0 ||
	    le64toh(sm->sm_dev[1].sm_block_count) != 0 ||
	    le64toh(sm->sm_dev[1].sm_chunk_count) != 0 ||
	    le32toh(sm->sm_dev[1].sm_cib_count) != 0 ||
	    le32toh(sm->sm_dev[1].sm_cab_count) != 0) {
		printf("apfs_spaceman: CAB or secondary-device layout is not "
		    "supported by this validator\n");
		brelse(smbp, 0);
		return EOPNOTSUPP;
	}
	if (blocks_per_chunk > amp->am_block_size * 8U ||
	    chunks_per_cib >
	    (amp->am_block_size - sizeof(chunk_info_block_phys_t)) /
	    sizeof(chunk_info_phys_t) ||
	    addr_offset < sizeof(*sm) || addr_offset > amp->am_block_size ||
	    cib_count > (amp->am_block_size - addr_offset) / sizeof(uint64_t)) {
		printf("apfs_spaceman: invalid bitmap/CIB layout "
		    "(blocks/chunk %u, chunks/CIB %u, address offset %u, "
		    "CIB count %u, structure size %u)\n",
		    blocks_per_chunk, chunks_per_cib, addr_offset, cib_count,
		    struct_size);
		brelse(smbp, 0);
		return EINVAL;
	}
	expected_cib_count = chunk_count / chunks_per_cib +
	    (chunk_count % chunks_per_cib != 0);
	if (chunk_count != block_count / blocks_per_chunk +
	    (block_count % blocks_per_chunk != 0) ||
	    expected_cib_count != cib_count) {
		printf("apfs_spaceman: chunk geometry mismatch "
		    "(expected chunks %llu, CIBs %llu, found chunks %llu, "
		    "CIBs %u)\n",
		    (unsigned long long)(block_count / blocks_per_chunk +
		    (block_count % blocks_per_chunk != 0)),
		    (unsigned long long)expected_cib_count,
		    (unsigned long long)chunk_count, cib_count);
		brelse(smbp, 0);
		return EINVAL;
	}

	error = apfs_build_container_exclusions(amp, &excl_table);
	if (error != 0) {
		brelse(smbp, 0);
		return error;
	}

	ip_block_count = le64toh(sm->sm_ip_block_count);
	ip_bm_block_count = le32toh(sm->sm_ip_bm_block_count);
	ip_bm_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_bm_base);
	ip_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_base);
	fs_reserve_block_count = le64toh(sm->sm_fs_reserve_block_count);
	fs_reserve_alloc_count = le64toh(sm->sm_fs_reserve_alloc_count);

	if (ip_block_count > 0) {
		if (ip_base <= 0 || !apfs_range_valid(amp, (uint64_t)ip_base, ip_block_count)) {
			printf("apfs_spaceman: invalid internal pool range (base %lld, count %llu)\n",
			    (long long)ip_base, (unsigned long long)ip_block_count);
			brelse(smbp, 0);
			return EINVAL;
		}
		error = apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_base,
		    ip_block_count, "internal pool data");
		if (error != 0) {
			brelse(smbp, 0);
			return error;
		}
	}
	if (ip_bm_block_count > 0) {
		if (ip_bm_base <= 0 || !apfs_range_valid(amp, (uint64_t)ip_bm_base, (uint64_t)ip_bm_block_count)) {
			printf("apfs_spaceman: invalid internal pool bitmap range (base %lld, count %u)\n",
			    (long long)ip_bm_base, ip_bm_block_count);
			brelse(smbp, 0);
			return EINVAL;
		}
		error = apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_bm_base,
		    (uint64_t)ip_bm_block_count, "internal pool bitmap");
		if (error != 0) {
			brelse(smbp, 0);
			return error;
		}
	}
	if (fs_reserve_alloc_count > fs_reserve_block_count) {
		printf("apfs_spaceman: invalid fs reserve (alloc %llu > count %llu)\n",
		    (unsigned long long)fs_reserve_alloc_count,
		    (unsigned long long)fs_reserve_block_count);
		brelse(smbp, 0);
		return EINVAL;
	}

	for (int q = 0; q < 3; q++) {
		uint64_t sfq_count = le64toh(sm->sm_fq[q].sfq_count);
		oid_t sfq_tree_oid = le64toh(sm->sm_fq[q].sfq_tree_oid);
		xid_t sfq_oldest_xid = le64toh(sm->sm_fq[q].sfq_oldest_xid);

		if (sfq_count > 0) {
			active_fq_entries += sfq_count;
			/*
			 * Slot 0 is the internal-pool queue. Its blocks are
			 * never allocated by this driver, so it does not hold
			 * back reuse of checkpoint ring slots.
			 */
			if (q != 0 && (amp->am_fq_oldest_xid == 0 ||
			    sfq_oldest_xid < amp->am_fq_oldest_xid))
				amp->am_fq_oldest_xid = sfq_oldest_xid;
			if (sfq_tree_oid == 0 || sfq_oldest_xid > amp->am_checkpoint_xid) {
				printf("apfs_spaceman: invalid active free queue %d "
				    "(count %llu, tree OID 0x%llx, oldest xid 0x%llx)\n",
				    q, (unsigned long long)sfq_count,
				    (unsigned long long)sfq_tree_oid,
				    (unsigned long long)sfq_oldest_xid);
				brelse(smbp, 0);
				return EINVAL;
			}
		} else if (sfq_tree_oid != 0 && sfq_oldest_xid > amp->am_checkpoint_xid) {
			printf("apfs_spaceman: invalid free queue %d xid "
			    "(oldest xid 0x%llx > checkpoint xid 0x%llx)\n",
			    q, (unsigned long long)sfq_oldest_xid,
			    (unsigned long long)amp->am_checkpoint_xid);
			brelse(smbp, 0);
			return EINVAL;
		}
	}

	printf("apfs_spaceman: oid 0x%llx block size %u blocks %llu "
	    "chunks %llu blocks/chunk %u CIBs %u chunks/CIB %u\n",
	    (unsigned long long)le64toh(amp->am_nx.nx_spaceman_oid),
	    le32toh(sm->sm_block_size), (unsigned long long)block_count,
	    (unsigned long long)chunk_count, blocks_per_chunk, cib_count,
	    chunks_per_cib);

	for (uint32_t i = 0; i < cib_count; i++) {
		uint64_t cib_paddr_le;
		uint64_t cib_paddr;
		uint64_t first_chunk = (uint64_t)i * chunks_per_cib;
		uint64_t remaining_chunks = chunk_count - first_chunk;
		uint32_t expected_chunks = (uint32_t)MIN(
		    remaining_chunks, chunks_per_cib);
		chunk_info_block_phys_t *cib;

		memcpy(&cib_paddr_le, (uint8_t *)sm + addr_offset +
		    (size_t)i * sizeof(cib_paddr_le), sizeof(cib_paddr_le));
		cib_paddr = le64toh(cib_paddr_le);
		if (!apfs_spaceman_paddr_valid(amp, cib_paddr)) {
			printf("apfs_spaceman: CIB %u has invalid block address "
			    "%llu\n", i, (unsigned long long)cib_paddr);
			brelse(smbp, 0);
			return EINVAL;
		}
		error = apfs_bread(amp, (apfs_paddr_t)cib_paddr, &cibp);
		if (error != 0) {
			printf("apfs_spaceman: cannot read CIB %u at block %llu: "
			    "error %d\n", i, (unsigned long long)cib_paddr,
			    error);
			brelse(smbp, 0);
			return error;
		}
		cib = (chunk_info_block_phys_t *)cibp->b_data;
		if (!apfs_checksum_valid(amp, cib) ||
		    le64toh(cib->cib_o.o_oid) != cib_paddr ||
		    le64toh(cib->cib_o.o_xid) > amp->am_checkpoint_xid ||
		    (le32toh(cib->cib_o.o_type) & OBJECT_TYPE_MASK) !=
		    OBJ_SPACEMAN_CIB ||
		    le32toh(cib->cib_index) != i ||
		    le32toh(cib->cib_chunk_info_count) != expected_chunks) {
			printf("apfs_spaceman: invalid CIB %u at block %llu "
			    "(oid 0x%llx xid 0x%llx type 0x%x index %u "
			    "chunks %u, expected %u)\n",
			    i, (unsigned long long)cib_paddr,
			    (unsigned long long)le64toh(cib->cib_o.o_oid),
			    (unsigned long long)le64toh(cib->cib_o.o_xid),
			    le32toh(cib->cib_o.o_type),
			    le32toh(cib->cib_index),
			    le32toh(cib->cib_chunk_info_count),
			    expected_chunks);
			brelse(cibp, 0);
			brelse(smbp, 0);
			return EINVAL;
		}

		for (uint32_t j = 0; j < expected_chunks; j++) {
			chunk_info_phys_t ci;
			uint64_t chunk_index = first_chunk + j;
			uint64_t chunk_start = chunk_index * blocks_per_chunk;
			uint64_t blocks_remaining = block_count - chunk_start;
			uint32_t expected_blocks = (uint32_t)MIN(
			    blocks_remaining, blocks_per_chunk);
			uint32_t ci_block_count, ci_free_count;
			uint64_t bitmap_paddr;
			uint32_t free_blocks = 0;
			struct buf *bitmap_bp;

			memcpy(&ci, &cib->cib_chunk_info[j], sizeof(ci));
			ci_block_count = le32toh(ci.ci_block_count);
			ci_free_count = le32toh(ci.ci_free_count);
			bitmap_paddr = le64toh((uint64_t)ci.ci_bitmap_addr);
			if (le64toh(ci.ci_xid) > amp->am_checkpoint_xid ||
			    le64toh(ci.ci_addr) != chunk_start ||
			    ci_block_count != expected_blocks ||
			    ci_free_count > expected_blocks) {
				printf("apfs_spaceman: invalid chunk %llu "
				    "(xid 0x%llx address %llu/%llu blocks %u/%u "
				    "free %u)\n",
				    (unsigned long long)chunk_index,
				    (unsigned long long)le64toh(ci.ci_xid),
				    (unsigned long long)le64toh(ci.ci_addr),
				    (unsigned long long)chunk_start,
				    ci_block_count, expected_blocks, ci_free_count);
				brelse(cibp, 0);
				brelse(smbp, 0);
				return EINVAL;
			}
			if (bitmap_paddr == 0) {
				if (ci_free_count != expected_blocks) {
					printf("apfs_spaceman: chunk %llu has no "
					    "bitmap but reports %u/%u free blocks\n",
					    (unsigned long long)chunk_index,
					    ci_free_count, expected_blocks);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return EINVAL;
				}
				free_blocks = expected_blocks;
				have_unmapped_chunk = true;
			} else {
				if (!apfs_spaceman_paddr_valid(amp,
				    bitmap_paddr) ||
				    bitmap_paddr == cib_paddr) {
					printf("apfs_spaceman: chunk %llu has invalid "
					    "bitmap block %llu\n",
					    (unsigned long long)chunk_index,
					    (unsigned long long)bitmap_paddr);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return EINVAL;
				}
				error = apfs_bread(amp,
				    (apfs_paddr_t)bitmap_paddr, &bitmap_bp);
				if (error != 0) {
					printf("apfs_spaceman: cannot read bitmap for "
					    "chunk %llu at block %llu: error %d\n",
					    (unsigned long long)chunk_index,
					    (unsigned long long)bitmap_paddr,
					    error);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return error;
				}
				const uint8_t *bitmap =
				    (const uint8_t *)bitmap_bp->b_data;
				uint32_t clear_blocks = 0, set_blocks = 0;
				uint32_t first_clear = expected_blocks;
				uint32_t first_set = expected_blocks;

				have_bitmap = true;
				for (uint32_t bit = 0; bit < expected_blocks; bit++) {
					uint64_t block_paddr = chunk_start + bit;
					bool is_safe = apfs_spaceman_candidate_safe(amp,
					    &excl_table, block_paddr);

					/* APFS numbers bitmap bits from the LSB. */
					if ((bitmap[bit >> 3] &
					    (1U << (bit & 7))) == 0) {
						if (first_clear == expected_blocks && is_safe)
							first_clear = bit;
						clear_blocks++;
					} else {
						if (first_set == expected_blocks && is_safe)
							first_set = bit;
						set_blocks++;
					}
				}
				brelse(bitmap_bp, 0);
				if (first_clear < expected_blocks &&
				    !have_clear_candidate) {
					first_clear_free = chunk_start + first_clear;
					first_clear_bitmap = bitmap_paddr;
					first_clear_chunk = chunk_index;
					first_clear_bit = first_clear;
					have_clear_candidate = true;
				}
				if (first_set < expected_blocks &&
				    !have_set_candidate) {
					first_set_free = chunk_start + first_set;
					first_set_bitmap = bitmap_paddr;
					first_set_chunk = chunk_index;
					first_set_bit = first_set;
					have_set_candidate = true;
				}
				if (clear_blocks == ci_free_count &&
				    set_blocks != ci_free_count) {
					if (free_bit_value == 1) {
						printf("apfs_spaceman: bitmap polarity "
						    "conflicts at chunk %llu\n",
						    (unsigned long long)chunk_index);
						brelse(cibp, 0);
						brelse(smbp, 0);
						return EINVAL;
					}
					free_bit_value = 0;
				} else if (set_blocks == ci_free_count &&
				    clear_blocks != ci_free_count) {
					if (free_bit_value == 0) {
						printf("apfs_spaceman: bitmap polarity "
						    "conflicts at chunk %llu\n",
						    (unsigned long long)chunk_index);
						brelse(cibp, 0);
						brelse(smbp, 0);
						return EINVAL;
					}
					free_bit_value = 1;
				} else if (clear_blocks != ci_free_count ||
				    set_blocks != ci_free_count) {
					printf("apfs_spaceman: chunk %llu bitmap "
					    "counts clear=%u set=%u disagree with "
					    "CIB free count %u\n",
					    (unsigned long long)chunk_index,
					    clear_blocks, set_blocks, ci_free_count);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return EINVAL;
				}
				free_blocks = ci_free_count;
			}
			total_free += free_blocks;
		}
		brelse(cibp, 0);
	}

	if (total_free != le64toh(dev->sm_free_count)) {
		printf("apfs_spaceman: chunk free total %llu disagrees with "
		    "device free count %llu\n",
		    (unsigned long long)total_free,
		    (unsigned long long)le64toh(dev->sm_free_count));
		brelse(smbp, 0);
		return EINVAL;
	}

	printf("apfs_spaceman: validated %llu free blocks across %llu chunks\n",
	    (unsigned long long)total_free,
	    (unsigned long long)chunk_count);
	if (active_fq_entries > 0) {
		printf("apfs_spaceman: active free queues contain %llu delayed free entries\n",
		    (unsigned long long)active_fq_entries);
	}
	if (free_bit_value == 0 && have_clear_candidate) {
		printf("apfs_spaceman: bitmap semantics: clear bits are free; "
		    "read-only candidate %llu (chunk %llu, bitmap %llu, "
		    "bit %u; not reserved)\n",
		    (unsigned long long)first_clear_free,
		    (unsigned long long)first_clear_chunk,
		    (unsigned long long)first_clear_bitmap, first_clear_bit);
	} else if (free_bit_value == 1 && have_set_candidate) {
		printf("apfs_spaceman: bitmap semantics: set bits are free; "
		    "read-only candidate %llu (chunk %llu, bitmap %llu, "
		    "bit %u; not reserved)\n",
		    (unsigned long long)first_set_free,
		    (unsigned long long)first_set_chunk,
		    (unsigned long long)first_set_bitmap, first_set_bit);
	} else if (total_free == 0) {
		printf("apfs_spaceman: no free-block candidate found\n");
	} else if (have_bitmap) {
		printf("apfs_spaceman: free counts validate, but bitmap polarity "
		    "is ambiguous; no candidate reported\n");
	} else if (have_unmapped_chunk) {
		printf("apfs_spaceman: free chunks lack allocation bitmaps; "
		    "no safe candidate reported\n");
	}
	amp->am_spaceman_write_safe = free_bit_value == 0;
	brelse(smbp, 0);
	return 0;
}


/*
 * Space Manager: non-transactional allocation is not supported. A
 * reservation made without a transaction handle is never released by
 * apfs_tx_commit or apfs_resv_abort, so it would leak in rp_entries and
 * its block would never reach the on-disk bitmap. Use apfs_tx_alloc_block.
 */
int
apfs_alloc_block(struct apfsmount *amp, apfs_paddr_t *paddrp)
{
	if (paddrp != NULL)
		*paddrp = 0;
	return EINVAL;
}

int
apfs_free_block(struct apfsmount *amp, apfs_paddr_t paddr)
{
	return apfs_resv_free(amp, paddr, 1);
}


/* Sort spans by address (heapsort: no recursion, no extra memory). */
static void
apfs_span_sift(apfs_free_span_t *a, uint32_t root, uint32_t end)
{
	while (2 * root + 1 < end) {
		uint32_t child = 2 * root + 1;
		apfs_free_span_t tmp;

		if (child + 1 < end && a[child].fs_paddr < a[child + 1].fs_paddr)
			child++;
		if (a[root].fs_paddr >= a[child].fs_paddr)
			return;
		tmp = a[root];
		a[root] = a[child];
		a[child] = tmp;
		root = child;
	}
}

static void
apfs_span_sort(apfs_free_span_t *a, uint32_t n)
{
	if (n < 2)
		return;
	for (uint32_t i = n / 2; i > 0; i--)
		apfs_span_sift(a, i - 1, n);
	for (uint32_t end = n - 1; end > 0; end--) {
		apfs_free_span_t tmp = a[0];

		a[0] = a[end];
		a[end] = tmp;
		apfs_span_sift(a, 0, end);
	}
}

/* APFS_SPILL_HELPERS_BEGIN */
static int
apfs_spill_prepare(apfs_tx_t *tx, uint32_t capacity, bool legacy_kept)
{
	struct apfsmount *amp = tx->tx_amp;
	uint32_t total;

	if (tx->tx_fq_spans != NULL)
		kmem_free(tx->tx_fq_spans,
		    sizeof(*tx->tx_fq_spans) * tx->tx_fq_total);
	tx->tx_fq_spans = NULL;
	tx->tx_fq_total = tx->tx_fq_in_tree = 0;
	if (UINT32_MAX - tx->tx_free_count < amp->am_spill_count)
		return EOVERFLOW;
	total = tx->tx_free_count + amp->am_spill_count;
	if (total == 0)
		return 0;
	if (capacity == 0)
		return EINVAL;
	tx->tx_fq_spans = kmem_alloc(sizeof(*tx->tx_fq_spans) * total,
	    KM_SLEEP);
	tx->tx_fq_total = total;
	if (tx->tx_free_count != 0)
		memcpy(tx->tx_fq_spans, tx->tx_frees,
		    sizeof(*tx->tx_fq_spans) * tx->tx_free_count);
	if (amp->am_spill_count != 0)
		memcpy(tx->tx_fq_spans + tx->tx_free_count, amp->am_spill,
		    sizeof(*tx->tx_fq_spans) * amp->am_spill_count);
	apfs_span_sort(tx->tx_fq_spans, total);
	if (!legacy_kept)
		tx->tx_fq_in_tree = total < capacity ? total : capacity;
	return 0;
}

void
apfs_spill_replace(apfs_tx_t *tx)
{
	struct apfsmount *amp = tx->tx_amp;

	amp->am_spill_count = 0;
	for (uint32_t i = tx->tx_fq_in_tree; i < tx->tx_fq_total; i++)
		apfs_span_append(&amp->am_spill, &amp->am_spill_count,
		    &amp->am_spill_cap, tx->tx_fq_spans[i].fs_paddr,
		    tx->tx_fq_spans[i].fs_count);
}
/* APFS_SPILL_HELPERS_END */


/* Number of frees waiting in the spill list for a later commit. */
uint32_t
apfs_free_pending(struct apfsmount *amp)
{
	uint32_t pending;

	mutex_enter(&amp->am_lock);
	pending = amp->am_spill_count;
	mutex_exit(&amp->am_lock);
	return pending;
}

void
apfs_free_spill_destroy(struct apfsmount *amp)
{
	if (amp->am_spill_count > 0)
		printf("apfs: %u queued frees were never written, their "
		    "blocks are leaked\n", amp->am_spill_count);
	if (amp->am_spill != NULL)
		kmem_free(amp->am_spill, sizeof(*amp->am_spill) * amp->am_spill_cap);
	amp->am_spill = NULL;
	amp->am_spill_count = 0;
	amp->am_spill_cap = 0;
}


#define APFS_FQ_REAP_BATCH	64
#define APFS_FQ_REAP_BATCH_FULL	(-2)

struct apfs_sm_chunk_mod {
	uint64_t     cm_chunk_idx;
	uint32_t     cm_cib_idx;
	uint32_t     cm_chunk_in_cib;
	apfs_paddr_t cm_old_bm;
	apfs_paddr_t cm_new_bm;
	uint32_t     cm_alloc_count;
	uint32_t     cm_free_count;
	uint8_t     *cm_bitmap;
};

struct apfs_sm_cib_mod {
	uint32_t                 cibm_idx;
	apfs_paddr_t             cibm_old_paddr;
	apfs_paddr_t             cibm_new_paddr;
	chunk_info_block_phys_t *cibm_data;
};

struct apfs_sm_stage {
	struct apfsmount         *st_amp;
	apfs_tx_t                *st_tx;
	spaceman_phys_t          *st_sm;
	uint32_t                  st_blocks_per_chunk;
	uint32_t                  st_chunks_per_cib;
	uint32_t                  st_cib_count;
	uint32_t                  st_addr_offset;
	struct apfs_sm_chunk_mod *st_chunks;
	uint32_t                  st_num_chunks;
	uint32_t                  st_cap_chunks;
	struct apfs_sm_cib_mod   *st_cibs;
	uint32_t                  st_num_cibs;
	uint32_t                  st_cap_cibs;
	/*
	 * Internal pool (see apfs_sm_pool_init). The pool bitmap is a ring of
	 * st_pool_slots copies. st_pool_cur is the copy of the last checkpoint
	 * and st_pool_prev the one before it. st_pool_new is the copy this
	 * transaction builds, for slot st_pool_head.
	 */
	bool                      st_pool_on;
	uint64_t                  st_pool_base;
	uint64_t                  st_pool_count;
	uint64_t                  st_pool_cursor;
	uint64_t                  st_pool_bm_base;
	uint32_t                  st_pool_bm_blocks;
	uint32_t                  st_pool_slots;
	uint32_t                  st_pool_cur_slot;
	uint32_t                  st_pool_head;
	uint32_t                  st_pool_tail;
	uint32_t                  st_pool_xid_off;
	uint32_t                  st_pool_idx_off;
	uint32_t                  st_pool_next_off;
	uint16_t                 *st_pool_next;
	uint8_t                  *st_pool_new;
	uint8_t                  *st_pool_cur;
	uint8_t                  *st_pool_prev;
};

struct apfs_fq_reap {
	apfs_free_span_t          spans[APFS_FQ_REAP_BATCH];
	uint32_t                  count;
	xid_t                     xid;
	bool                      more;
	spaceman_free_queue_key_t resume_key;
};

#define APFS_IP_SLOT_NONE	0xffff

static bool
apfs_ip_test(const uint8_t *bm, uint64_t bit)
{
	return (bm[bit >> 3] & (1U << (bit & 7))) != 0;
}

static bool
apfs_sm_in_pool(const struct apfs_sm_stage *st, uint64_t paddr)
{
	return st->st_pool_on && paddr >= st->st_pool_base &&
	    paddr - st->st_pool_base < st->st_pool_count;
}

/* Read ring slot `slot` of the pool bitmap into dst. */
static int
apfs_sm_pool_read_slot(struct apfs_sm_stage *st, uint32_t slot, uint8_t *dst)
{
	struct apfsmount *amp = st->st_amp;
	struct buf *bp;
	int error;

	for (uint32_t b = 0; b < st->st_pool_bm_blocks; b++) {
		error = apfs_bread(amp, (apfs_paddr_t)(st->st_pool_bm_base +
		    (uint64_t)slot * st->st_pool_bm_blocks + b), &bp);
		if (error != 0)
			return error;
		memcpy(dst + (size_t)b * amp->am_block_size, bp->b_data,
		    amp->am_block_size);
		brelse(bp, 0);
	}
	return 0;
}

/*
 * The internal pool is a reserved range of blocks (sm_ip_base,
 * sm_ip_block_count) in which macOS keeps the space manager's own
 * metadata: the chunk-info blocks and the chunk bitmaps. The chunk bitmaps
 * always mark the whole pool as used, so ordinary allocation never hands a
 * pool block out. A separate pool bitmap says which pool blocks are in use.
 *
 * The pool bitmap is copy-on-write like everything else. It is a ring of
 * sm_ip_bm_block_count / sm_ip_bm_size_in_blocks copies, so that older
 * checkpoints keep a bitmap that matches the metadata they reference. The
 * space manager block holds the ring state at the offsets it names: the XID
 * of the current copy (sm_ip_bm_xid_offset), the index of the current copy
 * (sm_ip_bitmap_offset) and a free-next array linking the unused copies
 * (sm_ip_bm_free_next_offset), plus the head and tail of that list. A commit
 * builds the new bitmap, writes it to the copy at the head, makes that copy
 * current, and puts the previous current copy at the tail of the list.
 *
 * A pool block replaced by this transaction is cleared in the new bitmap.
 * It is still referenced by the previous checkpoint, so it must not be
 * handed out again until that checkpoint is gone. A block is therefore
 * allocated only if it is free in the current copy and in the one before,
 * which is the tail of the list. Allocation is next-fit, as on macOS.
 * Blocks that macOS itself queued for freeing are in sm_fq[0]. They stay
 * marked used until the commit that reaps that queue clears them in the
 * new pool bitmap (apfs_spaceman_tx_update), like any other writer would.
 */
static int
apfs_sm_pool_init(struct apfs_sm_stage *st)
{
	struct apfsmount *amp = st->st_amp;
	const spaceman_phys_t *sm = st->st_sm;
	const uint8_t *smb = (const uint8_t *)sm;
	uint64_t count = le64toh(sm->sm_ip_block_count);
	uint64_t base = (uint64_t)le64toh((uint64_t)sm->sm_ip_base);
	uint64_t bm_base = (uint64_t)le64toh((uint64_t)sm->sm_ip_bm_base);
	uint32_t bm_blocks = le32toh(sm->sm_ip_bm_size_in_blocks);
	uint32_t ring_blocks = le32toh(sm->sm_ip_bm_block_count);
	uint32_t bs = amp->am_block_size;
	uint32_t xid_off = le32toh(sm->sm_ip_bm_xid_offset);
	uint32_t idx_off = le32toh(sm->sm_ip_bitmap_offset);
	uint32_t next_off = le32toh(sm->sm_ip_bm_free_next_offset);
	uint32_t head = le16toh(sm->sm_ip_bm_free_head);
	uint32_t tail = le16toh(sm->sm_ip_bm_free_tail);
	uint32_t slots, s, steps;
	uint64_t cur;
	size_t bytes;
	int error;

	if (count == 0)
		return 0;	/* no pool: nothing to manage */

	if (bm_blocks == 0 || ring_blocks == 0 || ring_blocks % bm_blocks != 0)
		goto bad;
	slots = ring_blocks / bm_blocks;
	if (slots < 3 || slots >= APFS_IP_SLOT_NONE)
		goto bad;
	if (count > (uint64_t)bm_blocks * bs * 8)
		goto bad;
	if (!apfs_range_valid(amp, base, count) ||
	    !apfs_range_valid(amp, bm_base, ring_blocks))
		goto bad;
	if ((uint64_t)xid_off + 8 > bs || (uint64_t)idx_off + 8 > bs ||
	    (uint64_t)next_off + 2 * (uint64_t)slots > bs)
		goto bad;
	memcpy(&cur, smb + idx_off, sizeof(cur));
	cur = le64toh(cur);
	if (cur >= slots || head >= slots || tail >= slots || head == cur ||
	    tail == cur)
		goto bad;

	st->st_pool_base = base;
	st->st_pool_count = count;
	st->st_pool_bm_base = bm_base;
	st->st_pool_bm_blocks = bm_blocks;
	st->st_pool_slots = slots;
	st->st_pool_cur_slot = (uint32_t)cur;
	st->st_pool_head = head;
	st->st_pool_tail = tail;
	st->st_pool_xid_off = xid_off;
	st->st_pool_idx_off = idx_off;
	st->st_pool_next_off = next_off;

	bytes = (size_t)bm_blocks * bs;
	st->st_pool_next = kmem_alloc(sizeof(uint16_t) * slots, KM_SLEEP);
	st->st_pool_new = kmem_alloc(bytes, KM_SLEEP);
	st->st_pool_cur = kmem_alloc(bytes, KM_SLEEP);
	st->st_pool_prev = kmem_alloc(bytes, KM_SLEEP);
	for (s = 0; s < slots; s++) {
		uint16_t v;

		memcpy(&v, smb + next_off + 2 * s, sizeof(v));
		st->st_pool_next[s] = le16toh(v);
	}

	/* The free list must lead from the head to the tail without cur. */
	s = head;
	for (steps = 0; s != tail; steps++) {
		s = st->st_pool_next[s];
		if (s >= slots || s == cur || steps >= slots)
			goto bad;
	}

	error = apfs_sm_pool_read_slot(st, (uint32_t)cur, st->st_pool_cur);
	if (error != 0)
		return error;
	error = apfs_sm_pool_read_slot(st, tail, st->st_pool_prev);
	if (error != 0)
		return error;
	memcpy(st->st_pool_new, st->st_pool_cur, bytes);

	/* Next-fit: continue after the highest block in use. */
	st->st_pool_cursor = 0;
	for (uint64_t j = count; j > 0; j--) {
		if (apfs_ip_test(st->st_pool_cur, j - 1)) {
			st->st_pool_cursor = j % count;
			break;
		}
	}
	st->st_pool_on = true;
	return 0;

bad:
	printf("apfs: DATA NOT WRITTEN: internal pool bitmap is unusable "
	    "(blocks %llu, bitmap copies %u of %u blocks, head %u, tail %u)\n",
	    (unsigned long long)count, ring_blocks, bm_blocks, head, tail);
	return EINVAL;
}

/* Allocate one pool block, or ENOSPC if no block is safe to hand out. */
static int
apfs_sm_pool_alloc(struct apfs_sm_stage *st, apfs_paddr_t *paddrp)
{
	uint64_t n = st->st_pool_count, j;

	for (uint64_t i = 0; i < n; i++) {
		j = (st->st_pool_cursor + i) % n;
		if (apfs_ip_test(st->st_pool_new, j) ||
		    apfs_ip_test(st->st_pool_cur, j) ||
		    apfs_ip_test(st->st_pool_prev, j))
			continue;
		st->st_pool_new[j >> 3] |= (uint8_t)(1U << (j & 7));
		st->st_pool_cursor = (j + 1) % n;
		*paddrp = (apfs_paddr_t)(st->st_pool_base + j);
		return 0;
	}
	return ENOSPC;
}

/* Release a pool block in the bitmap this transaction builds. */
static void
apfs_sm_pool_free(struct apfs_sm_stage *st, uint64_t paddr)
{
	uint64_t j = paddr - st->st_pool_base;

	if (!apfs_ip_test(st->st_pool_new, j)) {
		printf("apfs: spaceman_update xid=0x%llx pool block %llu is "
		    "released but not marked used in the pool bitmap\n",
		    (unsigned long long)st->st_tx->tx_xid,
		    (unsigned long long)paddr);
		return;
	}
	st->st_pool_new[j >> 3] &= (uint8_t)~(1U << (j & 7));
}

/*
 * Allocate a block for a chunk-info block or a chunk bitmap: from the pool
 * when there is room, otherwise from the main area.
 */
static int
apfs_sm_alloc_meta(struct apfs_sm_stage *st, apfs_paddr_t *paddrp)
{
	int error;

	if (st->st_pool_on) {
		error = apfs_sm_pool_alloc(st, paddrp);
		if (error != ENOSPC)
			return error;
		printf("apfs: spaceman_update xid=0x%llx internal pool is full, "
		    "allocating space manager metadata from the main area\n",
		    (unsigned long long)st->st_tx->tx_xid);
	}
	return apfs_tx_alloc_block(st->st_tx, 1, paddrp);
}

/*
 * Write the pool bitmap built by this transaction to the copy at the head
 * of the free list and advance the ring state in the new space manager.
 */
static int
apfs_sm_pool_commit(struct apfs_sm_stage *st, spaceman_phys_t *new_sm)
{
	struct apfsmount *amp = st->st_amp;
	uint8_t *nb = (uint8_t *)new_sm;
	uint32_t slots = st->st_pool_slots;
	uint32_t old_cur = st->st_pool_cur_slot, old_head = st->st_pool_head;
	uint32_t old_tail = st->st_pool_tail, new_head, new_tail;
	uint64_t v64;
	struct buf *bp;
	int error;

	for (uint32_t b = 0; b < st->st_pool_bm_blocks; b++) {
		apfs_paddr_t paddr = (apfs_paddr_t)(st->st_pool_bm_base +
		    (uint64_t)old_head * st->st_pool_bm_blocks + b);

		error = apfs_getblk(amp, paddr, &bp);
		if (error != 0)
			return error;
		memcpy(bp->b_data, st->st_pool_new + (size_t)b * amp->am_block_size,
		    amp->am_block_size);
		error = apfs_bwrite(amp, paddr, bp);
		if (error != 0)
			return error;
	}

	/* The head copy becomes current; the old current one joins the tail. */
	if (old_head == old_tail) {
		new_head = old_cur;
		new_tail = old_cur;
	} else {
		new_head = st->st_pool_next[old_head];
		new_tail = old_cur;
		st->st_pool_next[old_tail] = (uint16_t)old_cur;
	}
	st->st_pool_next[old_cur] = APFS_IP_SLOT_NONE;
	/* The new current copy is in no list; macOS clears its entry too. */
	st->st_pool_next[old_head] = APFS_IP_SLOT_NONE;

	new_sm->sm_ip_bm_free_head = htole16((uint16_t)new_head);
	new_sm->sm_ip_bm_free_tail = htole16((uint16_t)new_tail);
	v64 = htole64(st->st_tx->tx_xid);
	memcpy(nb + st->st_pool_xid_off, &v64, sizeof(v64));
	v64 = htole64((uint64_t)old_head);
	memcpy(nb + st->st_pool_idx_off, &v64, sizeof(v64));
	for (uint32_t s = 0; s < slots; s++) {
		uint16_t v = htole16(st->st_pool_next[s]);

		memcpy(nb + st->st_pool_next_off + 2 * s, &v, sizeof(v));
	}
	return 0;
}

static int
apfs_sm_stage_chunk(struct apfs_sm_stage *st, uint64_t chk, uint32_t *idxp)
{
	struct apfsmount *amp = st->st_amp;
	struct apfs_sm_chunk_mod *cm;
	struct apfs_sm_cib_mod *cb;
	struct buf *cibbp = NULL, *bmbp = NULL;
	chunk_info_block_phys_t *cib;
	const uint64_t *cib_paddrs;
	apfs_paddr_t old_cib_paddr;
	uint32_t cib_idx, chunk_in_cib, i;
	int error;

	for (i = 0; i < st->st_num_chunks; i++) {
		if (st->st_chunks[i].cm_chunk_idx == chk) {
			*idxp = i;
			return 0;
		}
	}

	cib_idx = chk / st->st_chunks_per_cib;
	chunk_in_cib = chk % st->st_chunks_per_cib;
	if (cib_idx >= st->st_cib_count)
		return ERANGE;

	if (st->st_num_chunks == st->st_cap_chunks) {
		uint32_t new_cap = (st->st_cap_chunks == 0) ? 8 : st->st_cap_chunks * 2;
		struct apfs_sm_chunk_mod *grown;

		grown = kmem_zalloc(sizeof(*grown) * new_cap, KM_SLEEP);
		if (st->st_chunks != NULL) {
			memcpy(grown, st->st_chunks, sizeof(*grown) * st->st_num_chunks);
			kmem_free(st->st_chunks, sizeof(*grown) * st->st_cap_chunks);
		}
		st->st_chunks = grown;
		st->st_cap_chunks = new_cap;
	}

	*idxp = st->st_num_chunks;
	cm = &st->st_chunks[st->st_num_chunks++];
	memset(cm, 0, sizeof(*cm));
	cm->cm_chunk_idx = chk;
	cm->cm_cib_idx = cib_idx;
	cm->cm_chunk_in_cib = chunk_in_cib;
	cm->cm_bitmap = kmem_zalloc(amp->am_block_size, KM_SLEEP);

	cib_paddrs = (const uint64_t *)((const char *)st->st_sm + st->st_addr_offset);
	old_cib_paddr = (apfs_paddr_t)le64toh(cib_paddrs[cib_idx]);
	error = apfs_bread(amp, old_cib_paddr, &cibbp);
	if (error != 0)
		return error;

	cib = (chunk_info_block_phys_t *)cibbp->b_data;
	cm->cm_old_bm = (apfs_paddr_t)le64toh((uint64_t)cib->cib_chunk_info[chunk_in_cib].ci_bitmap_addr);
	if (cm->cm_old_bm != 0) {
		error = apfs_bread(amp, cm->cm_old_bm, &bmbp);
		if (error != 0) {
			brelse(cibbp, 0);
			return error;
		}
		memcpy(cm->cm_bitmap, bmbp->b_data, amp->am_block_size);
		brelse(bmbp, 0);
	}

	for (i = 0; i < st->st_num_cibs; i++) {
		if (st->st_cibs[i].cibm_idx == cib_idx)
			break;
	}
	if (i == st->st_num_cibs) {
		if (st->st_num_cibs == st->st_cap_cibs) {
			uint32_t new_cap = (st->st_cap_cibs == 0) ? 8 : st->st_cap_cibs * 2;
			struct apfs_sm_cib_mod *grown;

			grown = kmem_zalloc(sizeof(*grown) * new_cap, KM_SLEEP);
			if (st->st_cibs != NULL) {
				memcpy(grown, st->st_cibs, sizeof(*grown) * st->st_num_cibs);
				kmem_free(st->st_cibs, sizeof(*grown) * st->st_cap_cibs);
			}
			st->st_cibs = grown;
			st->st_cap_cibs = new_cap;
		}

		cb = &st->st_cibs[st->st_num_cibs++];
		memset(cb, 0, sizeof(*cb));
		cb->cibm_idx = cib_idx;
		cb->cibm_old_paddr = old_cib_paddr;
		cb->cibm_data = kmem_alloc(amp->am_block_size, KM_SLEEP);
		memcpy(cb->cibm_data, cib, amp->am_block_size);
		brelse(cibbp, 0);
		cibbp = NULL;

		error = apfs_sm_alloc_meta(st, &cb->cibm_new_paddr);
		if (error != 0)
			return error;
	}
	if (cibbp != NULL)
		brelse(cibbp, 0);

	error = apfs_sm_alloc_meta(st, &cm->cm_new_bm);
	return error;
}

static int
apfs_sm_stage_blocks(struct apfs_sm_stage *st, apfs_paddr_t paddr, uint64_t count, bool set)
{
	struct apfs_sm_chunk_mod *cm;
	uint32_t idx;
	int error;

	for (uint64_t b = 0; b < count; b++) {
		uint64_t p = paddr + b;
		uint64_t chk = p / st->st_blocks_per_chunk;
		uint32_t bit = p % st->st_blocks_per_chunk;

		/*
		 * Pool blocks are tracked by the pool bitmap. The chunk
		 * bitmaps keep them marked used for good.
		 */
		if (apfs_sm_in_pool(st, p)) {
			if (set) {
				printf("apfs: spaceman_update xid=0x%llx cannot "
				    "allocate pool block %llu from the main "
				    "area\n",
				    (unsigned long long)st->st_tx->tx_xid,
				    (unsigned long long)p);
				return EINVAL;
			}
			apfs_sm_pool_free(st, p);
			continue;
		}

		error = apfs_sm_stage_chunk(st, chk, &idx);
		if (error != 0)
			return error;

		cm = &st->st_chunks[idx];
		if (set) {
			if ((cm->cm_bitmap[bit >> 3] & (1U << (bit & 7))) == 0) {
				cm->cm_bitmap[bit >> 3] |= (1U << (bit & 7));
				cm->cm_alloc_count++;
			}
		} else {
			if ((cm->cm_bitmap[bit >> 3] & (1U << (bit & 7))) != 0) {
				cm->cm_bitmap[bit >> 3] &= ~(1U << (bit & 7));
				cm->cm_free_count++;
			}
		}
	}
	return 0;
}

static void
apfs_sm_stage_destroy(struct apfs_sm_stage *st, uint32_t block_size)
{
	for (uint32_t i = 0; i < st->st_num_chunks; i++) {
		if (st->st_chunks[i].cm_bitmap != NULL)
			kmem_free(st->st_chunks[i].cm_bitmap, block_size);
	}
	if (st->st_chunks != NULL)
		kmem_free(st->st_chunks, sizeof(*st->st_chunks) * st->st_cap_chunks);
	for (uint32_t j = 0; j < st->st_num_cibs; j++) {
		if (st->st_cibs[j].cibm_data != NULL)
			kmem_free(st->st_cibs[j].cibm_data, block_size);
	}
	if (st->st_cibs != NULL)
		kmem_free(st->st_cibs, sizeof(*st->st_cibs) * st->st_cap_cibs);
	if (st->st_pool_next != NULL)
		kmem_free(st->st_pool_next,
		    sizeof(uint16_t) * st->st_pool_slots);
	if (st->st_pool_new != NULL)
		kmem_free(st->st_pool_new,
		    (size_t)st->st_pool_bm_blocks * block_size);
	if (st->st_pool_cur != NULL)
		kmem_free(st->st_pool_cur,
		    (size_t)st->st_pool_bm_blocks * block_size);
	if (st->st_pool_prev != NULL)
		kmem_free(st->st_pool_prev,
		    (size_t)st->st_pool_bm_blocks * block_size);
	st->st_pool_next = NULL;
	st->st_pool_new = NULL;
	st->st_pool_cur = NULL;
	st->st_pool_prev = NULL;
	st->st_pool_on = false;
	st->st_chunks = NULL;
	st->st_cibs = NULL;
	st->st_num_chunks = 0;
	st->st_cap_chunks = 0;
	st->st_num_cibs = 0;
	st->st_cap_cibs = 0;
}

static int
apfs_fq_reap_cb(void *arg, const void *k, size_t klen, const void *v, size_t vlen)
{
	struct apfs_fq_reap *reap = arg;
	const spaceman_free_queue_key_t *key = k;
	uint64_t count;

	if (klen != sizeof(*key) || (vlen != sizeof(count) && vlen != 0))
		return EINVAL;
	if (vlen == 0)
		count = htole64(1);	/* ghost entry: one block, length implied */
	else
		memcpy(&count, v, sizeof(count));
	if (le64toh(key->sfqk_xid) >= reap->xid)
		return 0;
	if (reap->count == APFS_FQ_REAP_BATCH) {
		memcpy(&reap->resume_key, key, sizeof(reap->resume_key));
		reap->more = true;
		return APFS_FQ_REAP_BATCH_FULL;
	}
	reap->spans[reap->count].fs_paddr = le64toh(key->sfqk_paddr);
	reap->spans[reap->count].fs_count = le64toh(count);
	reap->count++;
	return 0;
}

/*
 * Release every entry of one free-queue tree that is older than this
 * transaction: clear its blocks in the staged bitmaps, then the tree's own
 * root block if it lives in bitmap space. The walk is done in batches and
 * resumes from the last unread key, so the number of entries is not limited.
 *
 * With stage false the tree is only walked and nothing is freed. A queue
 * written by another implementation is walked this way first, so a tree
 * that cannot be read frees none of its blocks. Freeing some of its
 * entries and keeping the tree would free them again at the next commit.
 */
static int
apfs_fq_reap_tree(struct apfsmount *amp, apfs_tx_t *tx,
    struct apfs_sm_stage *st, struct apfs_fq_reap *reap, oid_t tree_oid,
    bool stage)
{
	spaceman_free_queue_key_t start_key;
	apfs_paddr_t prev_fq_paddr;
	int error;

	memset(&start_key, 0, sizeof(start_key));
	error = apfs_checkpoint_lookup(amp, tree_oid, 0, &prev_fq_paddr);
	if (error != 0)
		return error;

	reap->xid = tx->tx_xid;
	reap->more = true;
	while (reap->more) {
		reap->count = 0;
		reap->more = false;
		error = apfs_btree_iterate(amp, 0, (oid_t)prev_fq_paddr,
		    &start_key, sizeof(start_key), apfs_fq_reap_cb, reap);
		if (error == APFS_FQ_REAP_BATCH_FULL)
			error = 0;
		if (error != 0)
			return error;

		for (uint32_t f = 0; stage && f < reap->count; f++) {
			error = apfs_sm_stage_blocks(st, reap->spans[f].fs_paddr,
			    reap->spans[f].fs_count, false);
			if (error != 0)
				return error;
		}
		if (reap->more)
			start_key = reap->resume_key;
	}

	/* A tree inside the checkpoint data ring is not bitmap space. */
	if (stage && !apfs_paddr_in_xp_data(amp, (uint64_t)prev_fq_paddr))
		error = apfs_sm_stage_blocks(st, prev_fq_paddr, 1, false);
	return error;
}

/*
 * The space manager has three free-queue slots: sm_fq[0] (SFQ_IP, frees of
 * internal-pool blocks), sm_fq[1] (SFQ_MAIN, frees of ordinary blocks) and
 * sm_fq[2]. They are separate because the two kinds of block are tracked
 * by different bitmaps: a pool block is cleared in the pool bitmap, an
 * ordinary block in a chunk bitmap. Every slot is released by the same walk
 * (apfs_fq_reap_tree), and apfs_sm_stage_blocks sends each block to the
 * right bitmap, so no slot needs special treatment. This driver writes its
 * own frees into sm_fq[1] only, because it frees pool blocks directly in
 * the pool bitmap and never queues them.
 */

/* Number of free-queue entries that fit in one fixed-size leaf root node. */
static uint32_t
apfs_fq_leaf_capacity(struct apfsmount *amp)
{
	uint32_t overhead = sizeof(btree_node_phys_t) + sizeof(btree_info_t);
	uint32_t per_entry = sizeof(btree_toc_fixed_entry_t) +
	    sizeof(spaceman_free_queue_key_t) + sizeof(uint64_t);

	if (amp->am_block_size <= overhead)
		return 0;
	return (amp->am_block_size - overhead) / per_entry;
}


/*
 * Write one free-queue tree, a single root leaf, at paddr as ephemeral object
 * oid. The tree may be empty (n == 0): macOS keeps a tree for each of the two
 * queue slots in every checkpoint it writes, and so does this driver, so a
 * queue never loses its tree object when it has no entries.
 */
static int
apfs_fq_write_tree(struct apfsmount *amp, apfs_tx_t *tx, apfs_paddr_t paddr,
    oid_t oid, const apfs_free_span_t *spans, uint32_t n)
{
	spaceman_free_queue_key_t *fq_keys = NULL;
	uint64_t *fq_vals = NULL;
	struct apfs_btree_entry_ref *fq_refs = NULL;
	struct buf *bp;
	btree_info_t fq_info;
	int error;

	if (n > 0) {
		fq_keys = kmem_alloc(sizeof(*fq_keys) * n, KM_SLEEP);
		fq_vals = kmem_alloc(sizeof(*fq_vals) * n, KM_SLEEP);
		fq_refs = kmem_alloc(sizeof(*fq_refs) * n, KM_SLEEP);
	}
	for (uint32_t i = 0; i < n; i++) {
		fq_keys[i].sfqk_xid = htole64(tx->tx_xid);
		fq_keys[i].sfqk_paddr =
		    (apfs_paddr_t)htole64((uint64_t)spans[i].fs_paddr);
		fq_vals[i] = htole64(spans[i].fs_count);
		fq_refs[i].key = &fq_keys[i];
		fq_refs[i].key_len = sizeof(fq_keys[i]);
		fq_refs[i].val = &fq_vals[i];
		fq_refs[i].val_len = sizeof(fq_vals[i]);
	}

	memset(&fq_info, 0, sizeof(fq_info));
	/*
	 * macOS writes its free-queue trees with these three flags (0xe).
	 * Entries here carry explicit lengths, which a tree that allows
	 * ghosts also holds.
	 */
	fq_info.bt_flags = htole32(BTREE_SEQUENTIAL_INSERT |
	    BTREE_ALLOW_GHOSTS | BTREE_EPHEMERAL);
	fq_info.bt_node_size = htole32(amp->am_block_size);
	fq_info.bt_key_size = htole32(sizeof(spaceman_free_queue_key_t));
	fq_info.bt_val_size = htole32(sizeof(uint64_t));
	fq_info.bt_longest_key = htole32(sizeof(spaceman_free_queue_key_t));
	fq_info.bt_longest_val = htole32(sizeof(uint64_t));
	fq_info.bt_key_count = htole64(n);
	fq_info.bt_node_count = htole64(1);

	error = apfs_getblk(amp, paddr, &bp);
	if (error == 0) {
		error = apfs_btree_write_node_entries(amp, bp->b_data,
		    BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE, 0,
		    fq_refs, n, &fq_info);
		if (error != 0) {
			brelse(bp, 0);
		} else {
			btree_node_phys_t *fq_node =
			    (btree_node_phys_t *)bp->b_data;

			apfs_obj_init(&fq_node->btn_o, oid, tx->tx_xid,
			    OBJ_BTREE | OBJ_EPHEMERAL,
			    OBJECT_TYPE_SPACEMAN_FREE_QUEUE);
			apfs_obj_set_cksum(amp, fq_node);
			error = apfs_bwrite(amp, paddr, bp);
		}
	}
	if (n > 0) {
		kmem_free(fq_keys, sizeof(*fq_keys) * n);
		kmem_free(fq_vals, sizeof(*fq_vals) * n);
		kmem_free(fq_refs, sizeof(*fq_refs) * n);
	}
	if (error != 0)
		printf("apfs: DATA NOT WRITTEN: xid=0x%llx cannot write "
		    "free-queue tree oid %llu at block %lld entries=%u "
		    "error=%d\n", (unsigned long long)tx->tx_xid,
		    (unsigned long long)oid, (long long)paddr, n, error);
	return error;
}

/* APFS_SM_FQ_BEGIN: extracted verbatim by tests/fs/apfs/t_spaceman_fq.c */
/*
 * Node limits macOS records for the two free-queue slots: the pool queue
 * (slot 0) and the main queue (slot 1). The limit belongs to the slot, so
 * it is carried forward from the previous space manager. A value of 0 means
 * the slot was never set (a space manager written by an older driver), and
 * the macOS value is used.
 */
#define APFS_FQ_LIMIT_POOL	1
#define APFS_FQ_LIMIT_MAIN	512

/*
 * The main queue's limit macOS writes grows with the container and is capped
 * at 512: 15 at 2 chunks, 213 at 15 chunks, 512 at 116 chunks. This line is
 * fitted to the two small sizes seen (it is not derived); a fixed 512 on a
 * 15 chunk container was rejected by the macOS kernel. Used only when a slot
 * has no limit; an existing limit is always carried forward.
 */
static uint16_t
apfs_fq_limit_main(uint64_t chunks)
{
	uint64_t limit;

	if (chunks <= 2)
		return 15;
	limit = 15 + ((chunks - 2) * 198 + 6) / 13;
	return limit > APFS_FQ_LIMIT_MAIN ? APFS_FQ_LIMIT_MAIN : (uint16_t)limit;
}

/*
 * Set the free-queue slots of the space manager block being written.
 *
 * Slots 0 (pool queue) and 1 (main queue) always name a tree, whether or
 * not they have entries, and keep their node limit. Every macOS-written
 * checkpoint examined has both trees. A slot that could not be released
 * (legacy_kept) is left as it was. fq1_count is the number of blocks held
 * by the main queue's tree in this checkpoint (0 when it is empty).
 */
static void
apfs_sm_fq_slots_set(spaceman_phys_t *new_sm, const spaceman_phys_t *old_sm,
    const bool legacy_kept[3], oid_t fq0_oid, oid_t fq1_oid,
    uint64_t fq1_count, xid_t xid)
{
	/*
	 * Reaped queues are cleared; a queue that could not be read is kept
	 * as it was, to be tried again at the next commit.
	 */
	for (int k = 0; k < 3; k++) {
		if (!legacy_kept[k])
			memset(&new_sm->sm_fq[k], 0, sizeof(new_sm->sm_fq[k]));
	}
	/*
	 * The node limit belongs to the queue slot, not to one tree, so carry
	 * it forward (or take macOS's value when the slot never had one).
	 */
	if (!legacy_kept[0]) {
		new_sm->sm_fq[0].sfq_tree_node_limit =
		    old_sm->sm_fq[0].sfq_tree_node_limit != 0 ?
		    old_sm->sm_fq[0].sfq_tree_node_limit :
		    htole16(APFS_FQ_LIMIT_POOL);
		new_sm->sm_fq[0].sfq_tree_oid = htole64(fq0_oid);
	}
	if (!legacy_kept[1]) {
		new_sm->sm_fq[1].sfq_tree_node_limit =
		    old_sm->sm_fq[1].sfq_tree_node_limit != 0 ?
		    old_sm->sm_fq[1].sfq_tree_node_limit :
		    htole16(apfs_fq_limit_main(
		    le64toh(old_sm->sm_dev[0].sm_chunk_count)));
		new_sm->sm_fq[1].sfq_tree_oid = htole64(fq1_oid);
		if (fq1_count > 0) {
			new_sm->sm_fq[1].sfq_count = htole64(fq1_count);
			new_sm->sm_fq[1].sfq_oldest_xid = htole64(xid);
		}
	}
}
/* APFS_SM_FQ_END */

int
apfs_spaceman_tx_update(apfs_tx_t *tx)
{
	struct apfsmount *amp;
	struct buf *smbp = NULL, *bp = NULL;
	spaceman_phys_t *sm, *sm_copy = NULL, *new_sm = NULL;
	apfs_paddr_t sm_paddr, new_sm_paddr;
	apfs_paddr_t fq_paddr = 0, fq0_paddr = 0;
	oid_t fq_oid = 0, fq0_oid = 0;
	struct apfs_sm_stage st;
	struct apfs_fq_reap *reap = NULL;
	bool legacy_kept[3] = { false, false, false };
	uint32_t blocks_per_chunk, chunks_per_cib, cib_count, addr_offset;
	int error = 0;

	if (tx == NULL || tx->tx_amp == NULL ||
	    (tx->tx_state != APFS_TX_STATE_ACTIVE && tx->tx_state != APFS_TX_STATE_COMMITTING))
		return EINVAL;

	memset(&st, 0, sizeof(st));
	amp = tx->tx_amp;
	APFS_TRACE("spaceman_update xid=0x%llx begin allocations=%llu frees=%u\n",
	    (unsigned long long)tx->tx_xid,
	    (unsigned long long)tx->tx_resv.rt_count, tx->tx_free_count);
	if (LIST_EMPTY(&tx->tx_resv.rt_entries) && tx->tx_free_count == 0 &&
	    amp->am_spill_count == 0 && amp->am_fq_oldest_xid == 0)
		return 0;

	if (le64toh(amp->am_nx.nx_spaceman_oid) == 0)
		return EINVAL;

	error = apfs_checkpoint_lookup(amp, le64toh(amp->am_nx.nx_spaceman_oid), 0, &sm_paddr);
	if (error != 0)
		return error;

	error = apfs_bread(amp, sm_paddr, &smbp);
	if (error != 0)
		return error;

	sm = (spaceman_phys_t *)smbp->b_data;
	blocks_per_chunk = le32toh(sm->sm_blocks_per_chunk);
	chunks_per_cib = le32toh(sm->sm_chunks_per_cib);
	cib_count = le32toh(sm->sm_dev[0].sm_cib_count);
	addr_offset = le32toh(sm->sm_dev[0].sm_addr_offset);

	if (blocks_per_chunk == 0 || chunks_per_cib == 0 || cib_count == 0) {
		brelse(smbp, 0);
		return EINVAL;
	}

	/* Allocation rereads the Space Manager block through the buffer cache. */
	sm_copy = kmem_alloc(amp->am_block_size, KM_SLEEP);
	memcpy(sm_copy, smbp->b_data, amp->am_block_size);
	brelse(smbp, 0);
	smbp = NULL;
	sm = sm_copy;

	st.st_amp = amp;
	st.st_tx = tx;
	st.st_sm = sm;
	st.st_blocks_per_chunk = blocks_per_chunk;
	st.st_chunks_per_cib = chunks_per_cib;
	st.st_cib_count = cib_count;
	st.st_addr_offset = addr_offset;

	/* Load the pool bitmap ring before anything is allocated or freed. */
	error = apfs_sm_pool_init(&st);
	if (error != 0)
		goto out;

	/*
	 * Phase 1: release the entries of the previous free-queue trees.
	 * All three slots are released the same way, whoever wrote them: an
	 * entry that lies in the internal pool is cleared in the pool bitmap
	 * (apfs_sm_stage_blocks), any other entry in the chunk bitmaps. That
	 * makes this driver behave like another macOS writer, which reaps
	 * its own pool queue as well. A queue that cannot be read is kept
	 * and tried again at the next commit, so no block is lost and the
	 * commit does not fail because of it.
	 */
	reap = kmem_zalloc(sizeof(*reap), KM_SLEEP);
	for (int k = 0; k < 3; k++) {
		oid_t legacy_oid = le64toh(sm->sm_fq[k].sfq_tree_oid);
		int legacy_error;

		if (legacy_oid == 0)
			continue;
		/* Walk first: an unreadable queue must free none of its blocks */
		legacy_error = apfs_fq_reap_tree(amp, tx, &st, reap,
		    legacy_oid, false);
		if (legacy_error == 0) {
			/* Readable: free it for real; a failure aborts the commit */
			error = apfs_fq_reap_tree(amp, tx, &st, reap,
			    legacy_oid, true);
			if (error != 0)
				goto out;
		}
		if (legacy_error != 0) {
			printf("apfs: spaceman_update xid=0x%llx free queue %d "
			    "(tree %llu) cannot be released error=%d, kept "
			    "for the next commit\n",
			    (unsigned long long)tx->tx_xid, k,
			    (unsigned long long)legacy_oid, legacy_error);
			legacy_kept[k] = true;
		}
	}

	/* The new Space Manager is an ephemeral object in the data ring. */
	error = apfs_tx_alloc_ephemeral(tx, &new_sm_paddr);
	if (error != 0)
		goto out;

	/*
	 * Phase 2: set the bits of every reservation. Staging a chunk may add
	 * new reservations for its bitmap and CIB, so repeat until a pass
	 * creates no new chunk or CIB.
	 */
	bool new_allocs = true;
	while (new_allocs) {
		apfs_resv_entry_t *re;
		uint32_t before = st.st_num_chunks + st.st_num_cibs;

		LIST_FOREACH(re, &tx->tx_resv.rt_entries, re_link) {
			error = apfs_sm_stage_blocks(&st, re->re_paddr, re->re_block_count, true);
			if (error != 0)
				goto out;
		}
		new_allocs = (st.st_num_chunks + st.st_num_cibs) != before;
	}

	/*
	 * Staging is complete. Every bitmap block and chunk-info block that was
	 * rewritten replaces a block of the previous checkpoint, so queue the
	 * old ones for freeing. Adding to the list allocates no blocks. A
	 * replaced block inside the internal pool is not queued: it is
	 * cleared in the new pool bitmap, and the allocator will not reuse it
	 * until the checkpoint that still references it is gone.
	 */
	for (uint32_t i = 0; i < st.st_num_chunks; i++) {
		if (st.st_chunks[i].cm_old_bm == 0)
			continue;
		if (apfs_sm_in_pool(&st, (uint64_t)st.st_chunks[i].cm_old_bm)) {
			apfs_sm_pool_free(&st,
			    (uint64_t)st.st_chunks[i].cm_old_bm);
			continue;
		}
		error = apfs_free_queue_add(tx, st.st_chunks[i].cm_old_bm, 1);
		if (error != 0)
			goto out;
	}
	for (uint32_t j = 0; j < st.st_num_cibs; j++) {
		if (st.st_cibs[j].cibm_old_paddr == 0)
			continue;
		if (apfs_sm_in_pool(&st,
		    (uint64_t)st.st_cibs[j].cibm_old_paddr)) {
			apfs_sm_pool_free(&st,
			    (uint64_t)st.st_cibs[j].cibm_old_paddr);
			continue;
		}
		error = apfs_free_queue_add(tx, st.st_cibs[j].cibm_old_paddr, 1);
		if (error != 0)
			goto out;
	}

	/*
	 * Everything waiting to be freed: this transaction's frees plus the
	 * mount's spill list. One free-queue tree node holds a fixed number of
	 * entries. The lowest addresses go into this checkpoint's tree. The
	 * rest is kept, and the commit moves it to the spill list once the
	 * checkpoint is on disk, so no free is ever dropped.
	 */
	/* A retained main queue leaves no slot for a new tree. */
	error = apfs_spill_prepare(tx, apfs_fq_leaf_capacity(amp), legacy_kept[1]);
	if (error != 0)
		goto out;

	/*
	 * Every checkpoint carries a tree for the pool queue (slot 0) and one
	 * for the main queue (slot 1), even when a queue is empty. This driver
	 * never queues pool frees (it clears pool blocks in the pool bitmap),
	 * so its slot 0 tree is always empty. A queue that could not be
	 * released stays as it is and gets no new tree.
	 */
	if (!legacy_kept[0]) {
		fq0_oid = le64toh(amp->am_nx.nx_next_oid);
		amp->am_nx.nx_next_oid = htole64(fq0_oid + 1);
		error = apfs_tx_alloc_ephemeral(tx, &fq0_paddr);
		if (error != 0)
			goto out;
	}
	if (!legacy_kept[1]) {
		fq_oid = le64toh(amp->am_nx.nx_next_oid);
		amp->am_nx.nx_next_oid = htole64(fq_oid + 1);
		error = apfs_tx_alloc_ephemeral(tx, &fq_paddr);
		if (error != 0)
			goto out;
	}

	/* Writes start only after the walk and all staging have completed. */

	/* 1. Write all modified bitmap blocks */
	for (uint32_t i = 0; i < st.st_num_chunks; i++) {
		error = apfs_getblk(amp, st.st_chunks[i].cm_new_bm, &bp);
		if (error != 0)
			goto out;
		memcpy(bp->b_data, st.st_chunks[i].cm_bitmap, amp->am_block_size);
		error = apfs_bwrite(amp, st.st_chunks[i].cm_new_bm, bp);
		if (error != 0)
			goto out;
	}

	/* 2. Write all modified CIB blocks */
	for (uint32_t j = 0; j < st.st_num_cibs; j++) {
		chunk_info_block_phys_t *cib = st.st_cibs[j].cibm_data;
		apfs_obj_init(cib, (oid_t)st.st_cibs[j].cibm_new_paddr, tx->tx_xid,
		    OBJ_SPACEMAN_CIB | OBJ_PHYSICAL, 0);

		for (uint32_t i = 0; i < st.st_num_chunks; i++) {
			if (st.st_chunks[i].cm_cib_idx == st.st_cibs[j].cibm_idx) {
				chunk_info_phys_t *ci = &cib->cib_chunk_info[st.st_chunks[i].cm_chunk_in_cib];
				uint32_t old_free = le32toh(ci->ci_free_count);
				uint32_t new_ci_free = old_free + st.st_chunks[i].cm_free_count;
				if (new_ci_free >= st.st_chunks[i].cm_alloc_count)
					new_ci_free -= st.st_chunks[i].cm_alloc_count;
				else
					new_ci_free = 0;
				ci->ci_xid = htole64(tx->tx_xid);
				ci->ci_free_count = htole32(new_ci_free);
				ci->ci_bitmap_addr = (apfs_paddr_t)htole64((uint64_t)st.st_chunks[i].cm_new_bm);
			}
		}
		apfs_obj_set_cksum(amp, cib);

		error = apfs_getblk(amp, st.st_cibs[j].cibm_new_paddr, &bp);
		if (error != 0)
			goto out;
		memcpy(bp->b_data, cib, amp->am_block_size);
		error = apfs_bwrite(amp, st.st_cibs[j].cibm_new_paddr, bp);
		if (error != 0)
			goto out;
	}

	/* 3. Write Space Manager block */
	new_sm = (spaceman_phys_t *)kmem_alloc(amp->am_block_size, KM_SLEEP);
	memcpy(new_sm, sm, amp->am_block_size);
	apfs_obj_init(new_sm, le64toh(amp->am_nx.nx_spaceman_oid), tx->tx_xid,
	    OBJ_SPACEMAN | OBJ_EPHEMERAL, 0);

	uint64_t total_freed = 0;
	for (uint32_t i = 0; i < st.st_num_chunks; i++)
		total_freed += st.st_chunks[i].cm_free_count;

	uint64_t old_sm_free = le64toh(new_sm->sm_dev[0].sm_free_count);
	uint64_t total_allocated = tx->tx_resv.rt_count;
	uint64_t new_sm_free_val = (old_sm_free + total_freed >= total_allocated) ?
	    (old_sm_free + total_freed - total_allocated) : 0;
	new_sm->sm_dev[0].sm_free_count = htole64(new_sm_free_val);

	uint64_t frees_sum = 0;
	for (uint32_t i = 0; i < tx->tx_fq_in_tree; i++)
		frees_sum += tx->tx_fq_spans[i].fs_count;
	apfs_sm_fq_slots_set(new_sm, sm, legacy_kept, fq0_oid, fq_oid,
	    frees_sum, tx->tx_xid);
	/*
	 * Oldest XID among the queues this checkpoint keeps. Slot 0 is the
	 * pool queue and does not hold back ring reuse (see mount).
	 */
	tx->tx_fq_oldest = 0;
	for (int k = 1; k < 3; k++) {
		xid_t q_oldest;

		if (le64toh(new_sm->sm_fq[k].sfq_count) == 0)
			continue;
		q_oldest = le64toh(new_sm->sm_fq[k].sfq_oldest_xid);
		if (tx->tx_fq_oldest == 0 || q_oldest < tx->tx_fq_oldest)
			tx->tx_fq_oldest = q_oldest;
	}

	uint64_t *sm_cib_paddrs = (uint64_t *)((char *)new_sm + addr_offset);
	for (uint32_t j = 0; j < st.st_num_cibs; j++) {
		sm_cib_paddrs[st.st_cibs[j].cibm_idx] = htole64((uint64_t)st.st_cibs[j].cibm_new_paddr);
	}

	/* The new pool bitmap goes to the next ring copy, and the ring turns. */
	if (st.st_pool_on) {
		error = apfs_sm_pool_commit(&st, new_sm);
		if (error != 0)
			goto out;
	}

	apfs_obj_set_cksum(amp, new_sm);

	error = apfs_getblk(amp, new_sm_paddr, &bp);
	if (error != 0)
		goto out;
	memcpy(bp->b_data, new_sm, amp->am_block_size);
	error = apfs_bwrite(amp, new_sm_paddr, bp);
	if (error != 0)
		goto out;

	/*
	 * 3b. Write the free-queue trees: the pool queue's (always empty here)
	 * and the main queue's, which holds this checkpoint's freed extents.
	 */
	if (!legacy_kept[0]) {
		error = apfs_fq_write_tree(amp, tx, fq0_paddr, fq0_oid, NULL, 0);
		if (error != 0)
			goto out;
	}
	if (!legacy_kept[1]) {
		error = apfs_fq_write_tree(amp, tx, fq_paddr, fq_oid,
		    tx->tx_fq_spans, tx->tx_fq_in_tree);
		if (error != 0)
			goto out;
	}

	/* 4. Register Space Manager mapping in transaction */
	error = apfs_tx_add_mapping(tx, OBJ_SPACEMAN | OBJ_EPHEMERAL, 0,
	    amp->am_block_size, 0, le64toh(amp->am_nx.nx_spaceman_oid), new_sm_paddr);
	if (error != 0)
		goto out;

	/*
	 * The previous free-queue tree was reaped above, so its mapping would
	 * only linger and fill the mapping table.
	 */
	for (int k = 0; k < 3; k++) {
		oid_t old_oid = le64toh(sm->sm_fq[k].sfq_tree_oid);

		if (old_oid != 0 && old_oid != fq_oid && old_oid != fq0_oid &&
		    !legacy_kept[k])
			apfs_tx_remove_mapping(tx, 0, old_oid);
	}
	/*
	 * The nodes of a reaped legacy tree are ephemeral objects too. Once
	 * every old queue is reaped, no mapping of a free-queue object other
	 * than the new tree may remain, or it would use a ring slot for good.
	 * If a queue was kept because it could not be read, its interior
	 * nodes are not known, so nothing is removed.
	 */
	if (!legacy_kept[0] && !legacy_kept[1] && !legacy_kept[2]) {
		for (uint32_t i = 0; i < tx->tx_map_count; ) {
			if (le32toh(tx->tx_mappings[i].cpm_subtype) ==
			    OBJECT_TYPE_SPACEMAN_FREE_QUEUE &&
			    le64toh(tx->tx_mappings[i].cpm_oid) != fq_oid &&
			    le64toh(tx->tx_mappings[i].cpm_oid) != fq0_oid) {
				for (uint32_t j = i + 1; j < tx->tx_map_count; j++)
					tx->tx_mappings[j - 1] = tx->tx_mappings[j];
				tx->tx_map_count--;
				continue;
			}
			i++;
		}
	}

	/* 5. Register the free-queue B-tree root mappings in the transaction */
	if (!legacy_kept[0]) {
		error = apfs_tx_add_mapping(tx, OBJ_BTREE | OBJ_EPHEMERAL,
		    OBJECT_TYPE_SPACEMAN_FREE_QUEUE, amp->am_block_size, 0,
		    fq0_oid, fq0_paddr);
		if (error != 0)
			goto out;
	}
	if (!legacy_kept[1]) {
		error = apfs_tx_add_mapping(tx, OBJ_BTREE | OBJ_EPHEMERAL,
		    OBJECT_TYPE_SPACEMAN_FREE_QUEUE, amp->am_block_size, 0,
		    fq_oid, fq_paddr);
	}

out:
	if (smbp != NULL)
		brelse(smbp, 0);
	if (sm_copy != NULL)
		kmem_free(sm_copy, amp->am_block_size);
	if (new_sm != NULL)
		kmem_free(new_sm, amp->am_block_size);
	if (reap != NULL)
		kmem_free(reap, sizeof(*reap));
	apfs_sm_stage_destroy(&st, amp->am_block_size);

	APFS_TRACE("spaceman_update xid=0x%llx complete error=%d chunks=%u cibs=%u\n",
	    (unsigned long long)tx->tx_xid, error, st.st_num_chunks, st.st_num_cibs);
	return error;
}

