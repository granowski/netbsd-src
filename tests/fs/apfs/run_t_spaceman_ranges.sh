#!/bin/sh
#	$NetBSD$
#
# Build and run the host test for the production Space Manager range helpers.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_spaceman.c"}
out=${TMPDIR:-/tmp}/t_spaceman_ranges.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_SM_RANGE_BEGIN/,/APFS_SM_RANGE_END/p' "$drv" > "$out/sm_range.inc"
test -s "$out/sm_range.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_spaceman_ranges" "$here/t_spaceman_ranges.c"
"$out/t_spaceman_ranges"

