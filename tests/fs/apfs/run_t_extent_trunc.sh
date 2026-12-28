#!/bin/sh
#	$NetBSD$
#
# Build and run t_extent_trunc on a build host. The extent planning and
# tail helpers are cut out of the driver source (between the APFS_EXT_*
# markers), so the real functions are tested. Set DRIVER_C to test a
# different copy of apfs_subr.c.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
out=${TMPDIR:-/tmp}/t_extent_trunc.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_EXT_BEGIN/,/APFS_EXT_END/p' "$drv" > "$out/ext.inc"
test -s "$out/ext.inc"
grep -q apfs_ext_trim_plan "$out/ext.inc"
grep -q apfs_block_data_end "$out/ext.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here" \
    -o "$out/t_extent_trunc" "$here/t_extent_trunc.c"
"$out/t_extent_trunc"
