#!/bin/sh
# Build selected reservation and transaction routines directly from the
# driver. DRIVER_C selects apfs_subr.c; DRIVER_SPACEMAN_C selects its
# Space Manager module.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
btree=${DRIVER_BTREE_C:-"$here/../../../sys/fs/apfs/apfs_btree.c"}
spaceman=${DRIVER_SPACEMAN_C:-"$here/../../../sys/fs/apfs/apfs_spaceman.c"}
out=$(mktemp -d "${TMPDIR:-/tmp}/t_tx_accounting.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
# Range, exclusion, reservation allocate/abort/free helpers.
{
	sed -n '/APFS_SM_RANGE_BEGIN/,/APFS_SM_RANGE_END/p' "$spaceman"
	printf '\nint\n'
	sed -n '/^apfs_resv_init(/,/^apfs_validate_spaceman(/p' "$spaceman" | sed '$d' | sed '$d'
} > "$out/resv.inc"
test -s "$out/resv.inc"
sed -n '/\/\* Make room for one more ephemeral mapping/,/^apfs_tx_begin(/p' "$drv" | sed '$d' | sed '$d' > "$out/tx.inc"
sed -n '/^apfs_free_queue_add(/,/\/\* True if paddr lies/p' "$drv" | sed '$d; 1i\
int
' >> "$out/tx.inc"
sed -n '/^apfs_tx_alloc_ephemeral(/,/\/\*$/p' "$drv" | sed '$d; 1i\
int
' >> "$out/tx.inc"
sed -n '/^apfs_tx_abort(/,/^\/\* APFS_VOL_CNT_BEGIN/p' "$drv" | sed '$d; 1i\
void
' >> "$out/tx.inc"
sed -n '/^apfs_btree_free_old_node(/,/\/\* APFS_OMP_BEGIN/p' "$btree" | sed '$d; 1i\
static int
' > "$out/cow.inc"
for f in resv.inc tx.inc cow.inc; do test -s "$out/$f"; done
${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    ${T_CFLAGS:-} -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_tx_accounting" "$here/t_tx_accounting.c"
"$out/t_tx_accounting"
