#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
out=${TMPDIR:-/tmp}/t_btree_geometry.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT
sed -n '/^apfs_btree_entry(/,/^}/p' "$drv" > "$out/entry.body"
sed -n '/^apfs_btree_search(/,/^\/\* APFS_BTN_BEGIN/p' "$drv" | sed '$d' > "$out/traverse.body"
sed -n '/APFS_BTREE_GEOMETRY_BEGIN/,/APFS_BTREE_GEOMETRY_END/p' "$drv" > "$out/geometry.inc"
{ printf 'static int\n'; sed '$d' "$out/entry.body"; printf '}\n'; } > "$out/entry.inc"
{ printf 'int\n'; sed '$d' "$out/traverse.body"; } > "$out/traverse.inc"
${CC:-cc} -Wall -Wextra -Wno-unused-parameter -I"$out" -I"$here/hoststub" \
    -o "$out/test" "$here/t_btree_geometry.c"
"$out/test"