#!/bin/sh
# Build selected reservation and transaction routines directly from the
# driver. Set DRIVER_C to test a modified copy of apfs_subr.c.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
out=$(mktemp -d "${TMPDIR:-/tmp}/t_tx_accounting.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
# Range, exclusion, reservation allocate/abort/free helpers.
{
	printf 'static bool\n'
	sed -n '/^apfs_spaceman_paddr_valid(/,/^apfs_validate_spaceman(/p' "$drv" | sed '$d' | sed '$d'
} > "$out/resv.inc"
test -s "$out/resv.inc"
sed -n '/\/\* Make room for one more ephemeral mapping/,/\/\* Number of frees waiting/p' "$drv" | sed '$d' > "$out/tx.inc"
sed -n '/^apfs_free_queue_add(/,/\/\* True if paddr lies/p' "$drv" | sed '$d; 1i\
int
' >> "$out/tx.inc"
sed -n '/^apfs_tx_alloc_ephemeral(/,/\/\*$/p' "$drv" | sed '$d; 1i\
static int
' >> "$out/tx.inc"
sed -n '/^apfs_tx_abort(/,/^#define APFS_FQ_REAP_BATCH/p' "$drv" | sed '$d; 1i\
void
' >> "$out/tx.inc"
sed -n '/^apfs_btree_free_old_node(/,/\/\* APFS_OMP_BEGIN/p' "$drv" | sed '$d; 1i\
static int
' > "$out/cow.inc"
for f in resv.inc tx.inc cow.inc; do test -s "$out/$f"; done
${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    ${T_CFLAGS:-} -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_tx_accounting" "$here/t_tx_accounting.c"
"$out/t_tx_accounting"
