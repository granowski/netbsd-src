#!/bin/sh
#	$NetBSD$
#
# Build and run t_vol_counters on a build host. The test code is cut out of
# the driver source, so the real functions are tested. Set DRIVER_C to test a
# different copy of apfs_subr.c.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
out=${TMPDIR:-/tmp}/t_vol_counters.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_VOL_CNT_BEGIN/,/APFS_VOL_CNT_END/p' "$drv" > "$out/vol_cnt.inc"
test -s "$out/vol_cnt.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_vol_counters" "$here/t_vol_counters.c"
"$out/t_vol_counters"
