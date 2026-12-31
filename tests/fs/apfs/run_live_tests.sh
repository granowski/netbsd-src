#!/bin/sh
# Read-only live checks; Python is also used for checked hashing and metadata.
set -u
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P) || exit 1
for python in python3 python3.14 python3.13 python3.12 python3.11 python3.10 python3.9 python3.8; do
    if command -v "$python" >/dev/null 2>&1; then
        exec "$python" "$here/live_read.py" "$@"
    fi
done
printf '%s\n' 'SKIP: pkgsrc Python 3 is required' 'SUMMARY: 0 passed, 0 failed, 1 skipped'
exit 2