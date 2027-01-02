#!/bin/sh
#	$NetBSD$
#
# Build and run t_omap_prune on a build host. The test code is cut out of the
# production OMap and B-tree modules. Set DRIVER_OMAP_C and DRIVER_BTREE_C to
# test different source copies.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
omap=${DRIVER_OMAP_C:-"$here/../../../sys/fs/apfs/apfs_omap.c"}
btree=${DRIVER_BTREE_C:-"$here/../../../sys/fs/apfs/apfs_btree.c"}
support=${DRIVER_SUPPORT_C:-"$here/../../../sys/fs/apfs/apfs_btree.c"}
out=${TMPDIR:-/tmp}/t_omap_prune.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_OMP_BEGIN/,/APFS_OMP_END/p' "$support" > "$out/omp.inc"
sed -n '/APFS_OMP_BEGIN/,/APFS_OMP_END/p' "$omap" >> "$out/omp.inc"
sed -n '/APFS_BTREE_INFO_BEGIN/,/APFS_BTREE_INFO_END/p' "$btree" >> "$out/omp.inc"
test -s "$out/omp.inc"
grep -q apfs_omap_prune_old "$out/omp.inc"
grep -q apfs_btree_info_note "$out/omp.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_omap_prune" "$here/t_omap_prune.c"
"$out/t_omap_prune"
