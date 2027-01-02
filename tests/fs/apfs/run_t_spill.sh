#!/bin/sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
subr=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_subr.c"}
spaceman=${DRIVER_SPACEMAN_C:-"$here/../../../sys/fs/apfs/apfs_spaceman.c"}
vfs=${VFS_C:-"$here/../../../sys/fs/apfs/apfs_vfsops.c"}
out=$(mktemp -d "${TMPDIR:-/tmp}/t_spill.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
sed -n '/\/\* Append a span to a growable span array/,/^}/p' "$subr" > "$out/spill.inc"
sed -n '/Sort spans by address/,/APFS_SPILL_HELPERS_END/p' "$spaceman" >> "$out/spill.inc"
sed -n '/APFS_SPILL_DRAIN_BEGIN/,/APFS_SPILL_DRAIN_END/p' "$vfs" > "$out/drain.inc"
test -s "$out/spill.inc"
test -s "$out/drain.inc"
${CC:-cc} -Wall -Wextra -Wno-unused-parameter -I"$out" -I"$here/hoststub" -I"$here" -o "$out/t_spill" "$here/t_spill.c"
"$out/t_spill"