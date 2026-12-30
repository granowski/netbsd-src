#!/bin/sh
set -eu

cd "$(dirname "$0")/.."
. ./tools/diskimage_utils.sh

tmp=$(mktemp -d "./tests/apfs-image-utils.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
printf 'original\n' > "$tmp/image"
mkdir "$tmp/source"

if gpt_utility 10G "$tmp/image" 'APFS:1M:9G'; then
	printf '%s\n' 'GPT creation unexpectedly replaced an existing image' >&2
	exit 1
fi
if copy_fs_content "$tmp/source" "$tmp/image"; then
	printf '%s\n' 'mock population unexpectedly succeeded' >&2
	exit 1
fi
test "$(cat "$tmp/image")" = original

printf '#!/bin/sh\nprintf "%%s\\n" "$1" > "$FORMATTER_LOG"\nexit "${FORMATTER_STATUS:-0}"\n' > "$tmp/formatter"
chmod +x "$tmp/formatter"
APFS_NEWFS="$tmp/formatter"
FORMATTER_LOG="$tmp/log"
export APFS_NEWFS FORMATTER_LOG

newfs_apfs "$tmp/image" "$tmp/image"
test "$(cat "$tmp/log")" = "$tmp/image"
FORMATTER_STATUS=7
export FORMATTER_STATUS
if newfs_apfs "$tmp/image" "$tmp/image"; then
	printf '%s\n' 'formatter failure was ignored' >&2
	exit 1
fi
if newfs_apfs "$tmp/image" "$tmp/other"; then
	printf '%s\n' 'different formatter output unexpectedly accepted' >&2
	exit 1
fi
if newfs_apfs "$tmp/missing" "$tmp/missing"; then
	printf '%s\n' 'missing image unexpectedly accepted' >&2
	exit 1
fi
printf '%s\n' 'APFS image utility tests passed'