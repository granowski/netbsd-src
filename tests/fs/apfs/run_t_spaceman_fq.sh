#!/bin/sh
#	$NetBSD$
#
# Build and run t_spaceman_fq on a build host. The test code is cut out of
# the driver source, so the real function is tested. Set DRIVER_C to test a
# different copy of apfs_spaceman.c.
#
set -eu

here=$(cd "$(dirname "$0")" && pwd)
drv=${DRIVER_C:-"$here/../../../sys/fs/apfs/apfs_spaceman.c"}
out=${TMPDIR:-/tmp}/t_spaceman_fq.$$
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT

sed -n '/APFS_SM_FQ_BEGIN/,/APFS_SM_FQ_END/p' "$drv" > "$out/sm_fq.inc"
test -s "$out/sm_fq.inc"

${CC:-cc} -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
    -I"$out" -I"$here/hoststub" -I"$here" \
    -o "$out/t_spaceman_fq" "$here/t_spaceman_fq.c"
"$out/t_spaceman_fq"
