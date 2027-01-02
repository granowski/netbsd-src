#!/bin/sh
#	$NetBSD$
#
# Build and run t_btree_node on a build host. The test code is cut out of the
# B-tree source, so the real node writer is tested. Set DRIVER_C to test a
# different copy of apfs_btree.c.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_btree.c"}
out=${TMPDIR:-/tmp}/t_btree_node.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_BTN_BEGIN/,/APFS_BTN_END/p' "$drv" > "$out/btn.inc"
test -s "$out/btn.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_btree_node" "$here/t_btree_node.c"
"$out/t_btree_node"
