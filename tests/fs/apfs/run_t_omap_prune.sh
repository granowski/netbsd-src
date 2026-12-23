#!/bin/sh
#	$NetBSD$
#
# Build and run t_omap_prune on a build host. The test code is cut out of the
# driver source, so the real helpers are tested. Set DRIVER_C to test a
# different copy of apfs_subr.c.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
out=${TMPDIR:-/tmp}/t_omap_prune.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_OMP_BEGIN/,/APFS_OMP_END/p' "$drv" > "$out/omp.inc"
test -s "$out/omp.inc"
grep -q apfs_omap_prune_old "$out/omp.inc"
grep -q apfs_btree_info_note "$out/omp.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_omap_prune" "$here/t_omap_prune.c"
"$out/t_omap_prune"
