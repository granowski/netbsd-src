#!/bin/sh
#	$NetBSD$
#
# Build and run t_commit_rules on a build host. The test code is cut out of
# the transaction and OMap modules, so the real functions are tested. Set
# DRIVER_C and DRIVER_OMAP_C to test different source copies.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
omap=${DRIVER_OMAP_C:-"$here/../../../sys/fs/apfs/apfs_omap.c"}
out=${TMPDIR:-/tmp}/t_commit_rules.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_COMMIT_CHECK_BEGIN/,/APFS_COMMIT_CHECK_END/p' "$drv" \
    > "$out/commit_check.inc"
sed -n '/APFS_OMAP_OWNS_BEGIN/,/APFS_OMAP_OWNS_END/p' "$omap" \
    >> "$out/commit_check.inc"
test -s "$out/commit_check.inc"
grep -q apfs_commit_rules "$out/commit_check.inc"
grep -q apfs_tx_owns_block "$out/commit_check.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_commit_rules" "$here/t_commit_rules.c"
"$out/t_commit_rules"
