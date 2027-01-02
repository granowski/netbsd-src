#!/bin/sh
#
# Static pre-check for the release "checkflist" step.
#
# checkflist fails when a path listed in distrib/sets/lists/*/mi has no
# matching install source (e.g. ./etc/rc.d.blueberry after its files moved).
# This script finds those stale entries without running a full build.
#
# Usage: check-sets-lists.sh [-a allowlist]
#   -a  file of known build-generated paths to skip (default: generated-paths.txt
#       next to this script). One path per line, with or without leading "./".
#
# Exit status: 0 if no stale entries, 1 if stale entries were found.

script_dir="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "${script_dir}/../../../.." && pwd)"
allowlist="${script_dir}/generated-paths.txt"

while getopts a: ch; do
	case ${ch} in
	a)
		allowlist="${OPTARG}"
		;;
	*)
		echo "Usage: $0 [-a allowlist]" 1>&2
		exit 2
		;;
	esac
done

lists_dir="${root}/distrib/sets/lists"
if [ ! -d "${lists_dir}" ]; then
	echo "lists directory not found: ${lists_dir}" 1>&2
	exit 2
fi

tmp="$(mktemp "${TMPDIR:-/tmp}/checkflist-stale.XXXXXX")" || exit 2
trap 'rm -f "${tmp}"' 0 2 3 13

# Collect "listfile path" pairs for non-obsolete entries of the etc set.
# The other sets describe the full NetBSD tree and are not checked here.
for mi in "${lists_dir}/etc/mi"; do
	awk -v f="${mi#${root}/}" '
		$1 ~ /^\.\// && $0 !~ /obsolete/ { print f, $1 }
	' "${mi}"
done > "${tmp}"

stale=0
while read -r listfile path; do
	rel="${path#./}"
	if [ -e "${root}/${rel}" ] || [ -L "${root}/${rel}" ]; then
		continue
	fi
	if [ -f "${allowlist}" ] && grep -qxF -e "${rel}" -e "./${rel}" "${allowlist}" 2>/dev/null; then
		continue
	fi
	echo "STALE ${listfile}: ${path}"
	stale=$((stale + 1))
done < "${tmp}"

if [ "${stale}" -gt 0 ]; then
	echo ""
	echo "${stale} list entries have no source in the tree."
	echo "Fix the list entry or the source path; if the file is build-generated, add it to ${allowlist}."
	exit 1
fi

echo "OK: every non-obsolete list entry has a source in the tree (or is allowlisted)."
exit 0
