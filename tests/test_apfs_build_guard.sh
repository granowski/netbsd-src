#!/bin/sh

set -eu
cd "$(dirname "$0")/.."

sh -n build.sh
sh -n the-build-command.sh

if output=$(sh ./the-build-command.sh 2>&1); then
	printf '%s\n' 'APFS build unexpectedly succeeded' >&2
	exit 1
fi
case "$output" in
*"APFS image creation is not implemented"*) ;;
*) printf '%s\n' "$output" >&2; exit 1 ;;
esac
printf '%s\n' 'APFS build rejected safely'