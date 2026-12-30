#!/bin/sh
#	$NetBSD$
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv="$here/../../../sys/fs/apfs"
out=${TMPDIR:-/tmp}/t_snapshot_decode.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT
sed -n '/APFS_SNAPSHOT_DECODE_BEGIN/,/APFS_SNAPSHOT_DECODE_END/p' \
    "$drv/apfs_subr.c" > "$out/snapshot_decode.inc"
test -s "$out/snapshot_decode.inc"
${CC:-cc} -Wall -Wextra -I"$out" -I"$here/hoststub" \
    -o "$out/t_snapshot_decode" "$here/t_snapshot_decode.c"
"$out/t_snapshot_decode"