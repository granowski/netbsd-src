#!/bin/sh
# Run host checks; exit 1 for failures, 2 for missing required checks.
set -u
PYTHONDONTWRITEBYTECODE=1
export PYTHONDONTWRITEBYTECODE
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 1
root=$(CDPATH= cd -- "$here/../../.." && pwd) || exit 1
pass=0 fail=0 skip=0
passed() { printf 'PASS: %s\n' "$1"; pass=$((pass + 1)); }
failed() { printf 'FAIL: %s\n' "$1"; fail=$((fail + 1)); }
skipped() { printf 'SKIP: %s\n' "$1"; skip=$((skip + 1)); }
run() { name=$1; shift; if "$@"; then passed "$name"; else failed "$name"; fi; }

tmp=$(mktemp -d "${TMPDIR:-/tmp}/apfs-host.XXXXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
if command -v "${CC:-cc}" >/dev/null 2>&1; then
    for script in "$here"/run_t_*.sh; do
        run "$(basename "$script")" sh "$script"
    done
else
    skipped "helper suites: compiler ${CC:-cc} unavailable"
fi
if command -v python3 >/dev/null 2>&1; then
    run 'audit self-test' python3 "$root/sys/fs/apfs/tools/apfs_audit.py" --selftest
    run 'live read unit tests' python3 "$here/test_live_read.py"
else
    skipped 'audit self-test: python3 unavailable'
    skipped 'live read unit tests: python3 unavailable'
fi

fixture=${APFS_TEST_IMAGE:-}
case "$fixture" in
    /*) if [ ! -f "$fixture" ] || [ ! -r "$fixture" ]; then
            skipped "fixture is not a readable regular file: $fixture"; fixture=
        fi ;;
    *) skipped 'set APFS_TEST_IMAGE to an absolute path to a readable offline fixture'; fixture= ;;
esac
decoder=
if command -v "${CC:-cc}" >/dev/null 2>&1; then
    case $(uname -s) in
        NetBSD|Darwin)
            if "${CC:-cc}" -Wall -Wextra "$here/t_spaceman.c" -o "$tmp/t_spaceman" -lpthread; then
                decoder=$tmp/t_spaceman
                if [ -z "$fixture" ]; then
                    skipped 'synthetic spaceman tests: fixture unavailable'
                elif ! command -v python3 >/dev/null 2>&1; then
                    skipped 'synthetic spaceman tests: python3 required for fixture SHA-256'
                else
                    hash_command='import hashlib,sys
h=hashlib.sha256()
with open(sys.argv[1], "rb") as f:
    for block in iter(lambda: f.read(1048576), b""):
        h.update(block)
print(h.hexdigest())'
                    if before=$(python3 -c "$hash_command" "$fixture"); then
                        run 'synthetic spaceman tests' "$decoder" --fixture "$fixture"
                        if after=$(python3 -c "$hash_command" "$fixture") && [ "$before" = "$after" ]; then
                            passed 'synthetic fixture SHA-256 unchanged'
                        else
                            failed 'synthetic fixture SHA-256 changed or could not be read'
                        fi
                    else
                        failed 'cannot hash synthetic fixture before tests'
                    fi
                fi
            else
                failed 'compile t_spaceman'
            fi ;;
        *) skipped 'synthetic spaceman tests: t_spaceman requires NetBSD or macOS headers' ;;
    esac
else
    skipped 'synthetic spaceman tests: compiler unavailable'
fi
if [ -n "$fixture" ] && [ -n "$decoder" ] && command -v python3 >/dev/null 2>&1; then
    run 'reference cross-validation' python3 "$here/cross_validate.py" --decoder "$decoder" "$fixture"
else
    skipped 'reference cross-validation: fixture, python3 or compiler unavailable'
fi

if [ -z "$fixture" ]; then
    skipped 'rump ATF: fixture unavailable'
elif [ -z "${APFS_KYUAFILE:-}" ] || [ ! -f "$APFS_KYUAFILE" ] || ! command -v kyua >/dev/null 2>&1; then
    skipped 'rump ATF: set APFS_KYUAFILE to an installed APFS Kyuafile and install kyua'
else
    if artifacts=$(mktemp -d "${APFS_RESULTS_DIR:-${TMPDIR:-/tmp}}/apfs-kyua.XXXXXXXX"); then
    printf 'Kyua artifacts: %s\n' "$artifacts"
    if kyua test -k "$APFS_KYUAFILE" -s "$artifacts/results.db" t_vfs_rw; then
        if kyua report -s "$artifacts/results.db" > "$artifacts/report"; then
            if cat "$artifacts/report"; then :; else failed 'reading kyua report'; fi
            # Kyua's human report is deliberately conservative: any abnormal
            # result or unrecognised summary is inconclusive, never a pass.
            if awk '/[1-9][0-9]* total/ { total=1 } /[1-9][0-9]* (skipped|expected failures|broken|failed)/ { bad=1 } END { exit !(total && !bad) }' "$artifacts/report"; then
                passed 'rump ATF'
            else
                skipped 'rump ATF: non-passing cases or unrecognised report'
            fi
        else
            failed 'kyua report'
        fi
    else
        failed 'rump ATF'
        if kyua report --verbose -s "$artifacts/results.db" > "$artifacts/verbose-report" 2>&1; then
            if cat "$artifacts/verbose-report"; then :; else failed 'reading kyua verbose report'; fi
        else
            failed "kyua verbose report (see $artifacts/verbose-report)"
        fi
    fi
    else
        failed "cannot create kyua artifacts in ${APFS_RESULTS_DIR:-${TMPDIR:-/tmp}}"
    fi
fi
printf 'SUMMARY: %s passed, %s failed, %s skipped\n' "$pass" "$fail" "$skip"
if [ "$fail" -ne 0 ]; then exit 1; fi
if [ "$skip" -ne 0 ]; then exit 2; fi
exit 0