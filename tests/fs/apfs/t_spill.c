/* Test extracted spill management with synthetic commit boundaries. */
#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

#include "spill.inc"

static unsigned int commits, seen[32];
static int begin_error, commit_error, retained;

static bool
ordered_prefix(const apfs_tx_t *tx)
{
	for (uint32_t i = 1; i < tx->tx_fq_total; i++) {
		if (tx->tx_fq_spans[i - 1].fs_paddr >=
		    tx->tx_fq_spans[i].fs_paddr)
			return false;
	}
	for (uint32_t i = 0; i < tx->tx_fq_in_tree; i++) {
		for (uint32_t j = tx->tx_fq_in_tree; j < tx->tx_fq_total; j++) {
			if (tx->tx_fq_spans[i].fs_paddr >= tx->tx_fq_spans[j].fs_paddr)
				return false;
		}
	}
	return true;
}

uint32_t
apfs_free_pending(struct apfsmount *amp)
{
	return amp->am_spill_count;
}

int
apfs_tx_begin(struct apfsmount *amp, apfs_tx_t *tx)
{
	if (begin_error != 0)
		return begin_error;
	memset(tx, 0, sizeof(*tx));
	tx->tx_amp = amp;
	return 0;
}

int
apfs_tx_commit(apfs_tx_t *tx)
{
	int error;

	commits++;
	if (commit_error != 0)
		return commit_error;
	error = apfs_spill_prepare(tx, 3, retained);
	if (error != 0)
		return error;
	if (!ordered_prefix(tx))
		abort();
	for (uint32_t i = 0; i < tx->tx_fq_in_tree; i++) {
		if (tx->tx_fq_spans[i].fs_paddr >= 32)
			abort();
		seen[tx->tx_fq_spans[i].fs_paddr] += tx->tx_fq_spans[i].fs_count;
	}
	apfs_spill_replace(tx);
	if (tx->tx_fq_spans != NULL)
		kmem_free(tx->tx_fq_spans, sizeof(*tx->tx_fq_spans) * tx->tx_fq_total);
	return 0;
}

#include "drain.inc"

#define CHECK(x) do { if (!(x)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; \
} } while (0)

int
main(void)
{
	struct apfsmount amp;
	apfs_tx_t tx;
	const unsigned int frees[] = { 8, 2, 10, 4, 7, 1, 9, 5 };

	memset(&amp, 0, sizeof(amp));
	memset(&tx, 0, sizeof(tx));
	tx.tx_amp = &amp;
	tx.tx_free_count = UINT32_MAX;
	amp.am_spill_count = 1;
	CHECK(apfs_spill_prepare(&tx, 3, false) == EOVERFLOW);
	CHECK(amp.am_spill_count == 1 && tx.tx_fq_spans == NULL);
	tx.tx_free_count = amp.am_spill_count = 0;
	CHECK(apfs_spill_drain(&amp, true) == 0);
	CHECK(commits == 1 && amp.am_spill_count == 0);
	commit_error = EIO;
	CHECK(apfs_spill_drain(&amp, true) == EIO);
	CHECK(commits == 2 && amp.am_spill_count == 0);
	commit_error = 0;
	commits = 0;
	for (unsigned int i = 0; i < sizeof(frees) / sizeof(frees[0]); i++)
		apfs_span_append(&tx.tx_frees, &tx.tx_free_count,
		    &tx.tx_free_cap, frees[i], frees[i]);
	apfs_span_append(&amp.am_spill, &amp.am_spill_count, &amp.am_spill_cap, 6, 6);
	apfs_span_append(&amp.am_spill, &amp.am_spill_count, &amp.am_spill_cap, 3, 3);
	CHECK(apfs_spill_prepare(&tx, 0, false) == EINVAL);
	CHECK(tx.tx_fq_spans == NULL && tx.tx_free_count == 8 && amp.am_spill_count == 2);
	CHECK(apfs_spill_prepare(&tx, 3, false) == 0);
	CHECK(tx.tx_fq_total == 10 && tx.tx_fq_in_tree == 3);
	CHECK(ordered_prefix(&tx));
	for (unsigned int i = 0; i < 10; i++)
		CHECK(tx.tx_fq_spans[i].fs_paddr == i + 1);
	CHECK(apfs_spill_prepare(&tx, 3, true) == 0);
	CHECK(tx.tx_fq_total == 10 && tx.tx_fq_in_tree == 0);
	CHECK(amp.am_spill_count == 2 && ordered_prefix(&tx));
	CHECK(apfs_spill_prepare(&tx, 3, false) == 0);
	CHECK(tx.tx_fq_total == 10 && tx.tx_fq_in_tree == 3);
	CHECK(ordered_prefix(&tx));
	for (unsigned int i = 0; i < 3; i++)
		seen[tx.tx_fq_spans[i].fs_paddr] += tx.tx_fq_spans[i].fs_count;
	apfs_spill_replace(&tx);
	CHECK(amp.am_spill_count == 7);
	kmem_free(tx.tx_fq_spans, sizeof(*tx.tx_fq_spans) * tx.tx_fq_total);
	kmem_free(tx.tx_frees, sizeof(*tx.tx_frees) * tx.tx_free_cap);
	memset(&tx, 0, sizeof(tx));
	tx.tx_amp = &amp;
	CHECK(apfs_spill_prepare(&tx, 3, false) == 0);
	CHECK(tx.tx_fq_total == 7 && tx.tx_fq_in_tree == 3);
	CHECK(ordered_prefix(&tx));
	CHECK(tx.tx_fq_spans[0].fs_paddr == 4 && tx.tx_fq_spans[2].fs_paddr == 6);
	kmem_free(tx.tx_fq_spans, sizeof(*tx.tx_fq_spans) * tx.tx_fq_total);
	CHECK(apfs_spill_drain(&amp, false) == 0);
	CHECK(commits == 3 && amp.am_spill_count == 0);
	for (unsigned int i = 1; i <= 10; i++)
		CHECK(seen[i] == i);
	apfs_span_append(&amp.am_spill, &amp.am_spill_count, &amp.am_spill_cap, 20, 2);
	retained = 1;
	CHECK(apfs_spill_drain(&amp, false) == ENOSPC);
	CHECK(amp.am_spill_count == 1 && amp.am_spill[0].fs_count == 2);
	retained = 0;
	begin_error = EIO;
	CHECK(apfs_spill_drain(&amp, false) == EIO && amp.am_spill_count == 1);
	begin_error = 0;
	commit_error = EIO;
	CHECK(apfs_spill_drain(&amp, false) == EIO && amp.am_spill_count == 1);
	commit_error = 0;
	CHECK(apfs_spill_drain(&amp, false) == 0 && seen[20] == 2);
	kmem_free(amp.am_spill, sizeof(*amp.am_spill) * amp.am_spill_cap);
	printf("spill tests passed\n");
	return 0;
}