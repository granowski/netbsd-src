#!/bin/sh
#	$NetBSD$
#
# Build and run t_names on a build host. The test code is cut out of the
# driver sources, so the real helpers are tested.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv="$here/../../../sys/fs/apfs"
out=${TMPDIR:-/tmp}/t_names.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_NAME_HELPERS_BEGIN/,/APFS_NAME_HELPERS_END/p' \
    "$drv/apfs_name.c" > "$out/names_helpers.inc"
sed -n '/APFS_KEY_HELPERS_BEGIN/,/APFS_KEY_HELPERS_END/p' \
    "$drv/apfs_btree.c" > "$out/key_helpers.inc"
sed -n '/APFS_NAME_HASH_BEGIN/,/APFS_NAME_HASH_END/p' \
    "$drv/apfs_vnops.c" > "$out/names_hash.inc"
test -s "$out/names_helpers.inc"
test -s "$out/key_helpers.inc"
test -s "$out/names_hash.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_names" "$here/t_names.c"
"$out/t_names"
