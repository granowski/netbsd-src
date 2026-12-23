#!/bin/bash
#
# apfs_mac_test.sh - run the macOS side of the APFS "why does macOS reject
# the NetBSD checkpoint" test on a disk image. Run it on the Mac.
#
# The image is never modified. The script works on a copy, attaches it with
# -nomount and a shadow file (every write macOS makes goes to the shadow
# file), runs fsck_apfs -n, mounts each volume (read-only by default), looks
# for the files you name, collects macOS's own apfs log, then detaches.
#
# Usage:
#   apfs_mac_test.sh [options] run <master.img>   everything, start to end
#   apfs_mac_test.sh [options] attach <master.img> copy and attach only
#   apfs_mac_test.sh [options] fsck               fsck_apfs -n on the attached image
#   apfs_mac_test.sh [options] mount              mount, look, unmount, collect logs
#   apfs_mac_test.sh detach                       detach the attached image
#   apfs_mac_test.sh status                       show what is attached
#
# Options:
#   -f NAME   a file that must be visible, for example -f netbsd.txt
#             (repeatable). Reported FOUND or MISSING at the top level of
#             each volume.
#   -c        report what macOS says the volume kind is (case-sensitive or
#             not) and list any top-level names that differ only in case
#             and are all visible, for example Foo and foo. Creates nothing,
#             so the disk needs such names already, for example ones that
#             NetBSD created on a case-sensitive volume.
#   -w        mount read-write instead of read-only. macOS may then write its
#             own checkpoint, into the shadow file only.
#   -r        attach with -readonly instead of a shadow file. Nothing can be
#             written, so -w cannot work with it.
#   -n        skip the mount step (fsck only)
#   -k        keep the working copy of the image after run
#   -d DIR    output directory (default: $HOME/apfs-test)
#
# Output goes to DIR/run-<time>/. Send back summary.txt, fsck.txt,
# apfs-log-*.txt, apfs-show-*.txt and the .tar.gz that run builds, exactly
# as macOS printed them.
#
# Make the master image on the machine with the disk attached, from the
# whole disk (not the partition), right after the NetBSD unmount:
#   dd if=/dev/sdX of=master.img bs=1M conv=noerror,sync
#   sha256sum master.img > master.img.sha256
# If master.img.sha256 sits next to the image it is checked on the Mac.

PROG=$(basename "$0")
BASE=${APFS_TEST_DIR:-$HOME/apfs-test}
WANT_FILES=()
CASE_CHECK=0
RW=0
RO_ATTACH=0
SKIP_MOUNT=0
KEEP_IMAGE=0

RUN=""
WORK=""
SHADOW=""
IMGDISK=""
STORE=""
CONT=""
VOLS=""
ATTACHED=0
KEEPALIVE_PID=""

usage()
{
	sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//; s/^#$//'
	exit 2
}

die()
{
	echo "$PROG: $*" >&2
	exit 1
}

say()
{
	echo "$*"
	if [ -n "$RUN" ] && [ -d "$RUN" ]; then
		echo "$*" >> "$RUN/summary.txt"
	fi
}

need()
{
	command -v "$1" > /dev/null 2>&1 || die "$1 not found; run this on macOS"
}

state_file()
{
	echo "$BASE/state"
}

save_state()
{
	local v val
	mkdir -p "$BASE" || die "cannot create $BASE"
	{
		for v in RUN WORK SHADOW IMGDISK STORE CONT VOLS; do
			eval "val=\${$v}"
			printf '%s=%q\n' "$v" "$val"
		done
	} > "$(state_file)" || die "cannot write $(state_file)"
}

load_state()
{
	[ -f "$(state_file)" ] || die "nothing attached (no $(state_file))"
	# shellcheck disable=SC1090
	. "$(state_file)" || die "cannot read $(state_file)"
	[ -n "$IMGDISK" ] || die "state file has no attached disk"
	ATTACHED=1
}

start_sudo()
{
	sudo -v || die "sudo is needed for fsck_apfs, log and hdiutil"
	# keep the sudo timestamp fresh while a long fsck runs
	(
		while sleep 50; do
			sudo -n true 2> /dev/null || exit 0
			kill -0 "$$" 2> /dev/null || exit 0
		done
	) &
	KEEPALIVE_PID=$!
}

stop_sudo()
{
	if [ -n "$KEEPALIVE_PID" ]; then
		kill "$KEEPALIVE_PID" 2> /dev/null
		KEEPALIVE_PID=""
	fi
}

# ---- attach ----------------------------------------------------------

cmd_attach()
{
	local master=$1 want have out ts rc

	[ -n "$master" ] || usage
	[ -f "$master" ] || die "$master is not a file"
	[ -e "$(state_file)" ] && die "an image is already attached; run '$PROG detach' first"

	ts=$(date +%Y%m%d-%H%M%S)
	RUN=$BASE/run-$ts
	mkdir -p "$RUN" || die "cannot create $RUN"
	: > "$RUN/summary.txt"

	say "run directory: $RUN"
	say "macOS: $(sw_vers -productName) $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
	say "master image: $master ($(wc -c < "$master" | tr -d ' ') bytes)"

	if [ -f "$master.sha256" ]; then
		want=$(awk '{print $1; exit}' "$master.sha256")
		have=$(shasum -a 256 "$master" | awk '{print $1}')
		if [ "$want" = "$have" ]; then
			say "sha256: OK ($have)"
		else
			die "sha256 mismatch: expected $want, got $have (bad copy?)"
		fi
	else
		have=$(shasum -a 256 "$master" | awk '{print $1}')
		say "sha256: $have (no $master.sha256 to compare with)"
	fi

	WORK=$RUN/work.img
	SHADOW=$RUN/work.shadow
	# cp -c makes a cheap APFS clone; fall back to a real copy.
	if ! cp -c "$master" "$WORK" 2> /dev/null; then
		say "copying the image (no APFS clone available)..."
		cp "$master" "$WORK" || die "cannot copy $master to $WORK"
	fi
	chmod u+w "$WORK" || die "cannot make $WORK writable"

	if [ "$RO_ATTACH" = 1 ]; then
		out=$(hdiutil attach -nomount -readonly \
		    -imagekey diskimage-class=CRawDiskImage "$WORK" 2>&1)
	else
		out=$(hdiutil attach -nomount \
		    -imagekey diskimage-class=CRawDiskImage \
		    -shadow "$SHADOW" "$WORK" 2>&1)
	fi
	rc=$?
	echo "$out" > "$RUN/hdiutil-attach.txt"
	if [ $rc -ne 0 ]; then
		cat "$RUN/hdiutil-attach.txt" >&2
		die "hdiutil attach failed (a partition-only or truncated image will not attach; dump the whole disk)"
	fi

	IMGDISK=$(echo "$out" | awk '$1 ~ /^\/dev\/disk[0-9]+$/ {print $1; exit}')
	[ -n "$IMGDISK" ] || die "could not find the attached disk in hdiutil output (see $RUN/hdiutil-attach.txt)"
	ATTACHED=1
	STORE=$(echo "$out" | awk '$2 == "Apple_APFS" {print $1; exit}')
	if [ -z "$STORE" ]; then
		STORE=$IMGDISK
		say "no Apple_APFS partition in the image; treating $IMGDISK as a bare container"
	fi
	say "attached: $IMGDISK, APFS store: $STORE"
	save_state

	sleep 3
	diskutil list > "$RUN/diskutil-list.txt" 2>&1
	diskutil apfs list > "$RUN/diskutil-apfs-list.txt" 2>&1
	find_volumes
	say "container: ${CONT:-unknown}, volumes: ${VOLS:-none found}"
	save_state
	if [ -z "$VOLS" ]; then
		say "WARNING: macOS did not publish any volume for this image."
		say "That is itself a result; see diskutil-apfs-list.txt and fsck.txt."
	fi
}

# Find the container and volumes that sit on the attached image.
find_volumes()
{
	local disk line
	disk=${IMGDISK#/dev/}
	line=$(awk -v img="$disk" '
	# A container macOS cannot load is listed as "Container ERROR -69808",
	# with its disk in the "APFS Container Reference" line. Reset the name
	# at every container heading so a failed container is never mistaken
	# for the one listed before it.
	/^\+-- Container/ { cont = "" }
	match($0, /\+-- Container disk[0-9]+/) {
		split(substr($0, RSTART, RLENGTH), a, " "); cont = a[3]
	}
	match($0, /APFS Container Reference: +disk[0-9]+/) {
		split(substr($0, RSTART, RLENGTH), a, " ")
		if (cont == "") cont = a[4]
	}
	match($0, /\+-< Physical Store disk[0-9]+(s[0-9]+)?/) {
		split(substr($0, RSTART, RLENGTH), a, " "); st = a[4]
		if (st == img || st ~ ("^" img "s[0-9]+$")) mine[cont] = 1
	}
	match($0, /\+-> Volume disk[0-9]+s[0-9]+/) {
		split(substr($0, RSTART, RLENGTH), a, " ")
		vols[cont] = vols[cont] " " a[3]
	}
	END {
		for (c in mine) print c "|" vols[c]
	}' "$RUN/diskutil-apfs-list.txt" | head -n 1)
	CONT=${line%%|*}
	VOLS=${line#*|}
	[ "$line" = "$VOLS" ] && VOLS=""
	VOLS=$(echo "$VOLS" | sed 's/^ *//')
}

# ---- fsck ------------------------------------------------------------

cmd_fsck()
{
	local dev rc

	[ -n "$STORE" ] || die "no APFS store known"
	dev=/dev/r${STORE#/dev/}
	say "fsck_apfs -n $dev"
	sudo fsck_apfs -n "$dev" > "$RUN/fsck.txt" 2>&1
	rc=$?
	say "fsck_apfs exit status: $rc (0 means clean)"
	say "first problems reported:"
	grep -Ei 'error|fail|invalid|corrupt|bad|incorrect|warning|not ok|problem' \
	    "$RUN/fsck.txt" | head -n 15 | while IFS= read -r l; do
		say "    $l"
	done
	say "full output: $RUN/fsck.txt"
}

# ---- mount -----------------------------------------------------------

# Read only: report the volume kind and any top-level names that differ only
# in case and are all listed.
cmd_case_check()
{
	local vol=$1 mp=$2 kind dups line

	kind=$(diskutil info "$vol" 2> /dev/null |
	    awk -F': +' '/File System Personality/ {print $2; exit}')
	say "file system personality of $vol: ${kind:-unknown}"
	dups=$(ls -A "$mp" | awk '
		{ k = tolower($0); n[k]++; v[k] = v[k] " " $0 }
		END { for (k in n) if (n[k] > 1) print v[k] }')
	if [ -n "$dups" ]; then
		say "names that differ only in case and are all visible:"
		printf '%s\n' "$dups" | while IFS= read -r line; do
			say "  $line"
		done
	else
		say "no names that differ only in case at the top level"
	fi
}

cmd_mount_one()
{
	local vol=$1 ts logpid mp rc n verb found

	ts=$(date '+%Y-%m-%d %H:%M:%S')
	sudo log stream --info --debug --predicate 'sender == "apfs"' \
	    > "$RUN/apfs-log-$vol.txt" 2>&1 &
	logpid=$!
	sleep 2

	if [ "$RW" = 1 ]; then
		verb="mount"
	else
		verb="mount readOnly"
	fi
	say "diskutil $verb $vol"
	# shellcheck disable=SC2086
	diskutil $verb "$vol" > "$RUN/mount-$vol.txt" 2>&1
	rc=$?
	say "mount exit status: $rc ($(tr '\n' ' ' < "$RUN/mount-$vol.txt"))"

	mp=$(diskutil info "$vol" 2> /dev/null | awk -F': +' '/Mount Point/ {print $2; exit}')
	if [ $rc -eq 0 ] && [ -n "$mp" ] && [ -d "$mp" ]; then
		say "mounted at $mp"
		ls -laO "$mp" > "$RUN/ls-$vol.txt" 2>&1
		say "entries at the top level: $(ls -A "$mp" | wc -l | tr -d ' ') (see ls-$vol.txt)"
		for n in "${WANT_FILES[@]}"; do
			[ -n "$n" ] || continue
			found=MISSING
			ls -A "$mp" | grep -Fxq -- "$n" && found=FOUND
			say "  $n: $found"
		done
		if [ "$CASE_CHECK" = 1 ]; then
			cmd_case_check "$vol" "$mp"
		fi
		diskutil unmount "$vol" > "$RUN/unmount-$vol.txt" 2>&1
		rc=$?
		say "unmount exit status: $rc"
	else
		say "volume $vol did not mount"
	fi

	sleep 2
	sudo kill "$logpid" 2> /dev/null
	wait "$logpid" 2> /dev/null
	sudo log show --start "$ts" --info --debug \
	    --predicate 'sender == "apfs"' > "$RUN/apfs-show-$vol.txt" 2>&1
	say "apfs log: $(wc -l < "$RUN/apfs-show-$vol.txt" | tr -d ' ') line(s) in apfs-show-$vol.txt"
}

cmd_mount()
{
	local v

	[ -n "$VOLS" ] || die "no volume to mount (see $RUN/diskutil-apfs-list.txt)"
	for v in $VOLS; do
		cmd_mount_one "$v"
	done
}

# ---- detach ----------------------------------------------------------

cmd_detach()
{
	local rc=0

	if [ -z "$IMGDISK" ]; then
		load_state
	fi
	[ -n "$CONT" ] && diskutil unmountDisk force "$CONT" > /dev/null 2>&1
	diskutil unmountDisk force "$IMGDISK" > /dev/null 2>&1
	if ! hdiutil detach "$IMGDISK" > /dev/null 2>&1; then
		sleep 2
		hdiutil detach -force "$IMGDISK" > /dev/null 2>&1 || rc=$?
	fi
	if [ $rc -ne 0 ]; then
		echo "$PROG: could not detach $IMGDISK; try: hdiutil detach -force $IMGDISK" >&2
		return $rc
	fi
	ATTACHED=0
	rm -f "$(state_file)" || echo "$PROG: cannot remove $(state_file)" >&2
	if [ -n "$RUN" ]; then
		say "detached $IMGDISK"
	fi
	return 0
}

cmd_status()
{
	if [ -f "$(state_file)" ]; then
		cat "$(state_file)"
	else
		echo "nothing attached"
	fi
}

cleanup()
{
	local rc=$?

	stop_sudo
	if [ "$ATTACHED" = 1 ] && [ "${AUTO_DETACH:-0}" = 1 ]; then
		echo "$PROG: interrupted; detaching $IMGDISK" >&2
		cmd_detach
	fi
	exit $rc
}

cmd_run()
{
	local master=$1 tarball

	AUTO_DETACH=1
	cmd_attach "$master"
	cmd_fsck
	if [ "$SKIP_MOUNT" = 0 ]; then
		cmd_mount
	fi
	cmd_detach || say "WARNING: image still attached: $IMGDISK"
	AUTO_DETACH=0
	if [ "$KEEP_IMAGE" = 0 ]; then
		rm -f "$WORK" || say "WARNING: could not remove $WORK"
	fi
	tarball=$RUN.tar.gz
	say "results archive: $tarball"
	( cd "$RUN" && tar czf "$tarball" --exclude=work.img --exclude=work.shadow . ) \
	    || say "WARNING: could not build $tarball"
	if [ -f "$SHADOW" ]; then
		say "shadow file (macOS's writes, if any): $SHADOW"
	fi
	echo
	echo "Done. Send back $tarball"
}

# ---- main ------------------------------------------------------------

while getopts "f:cwrnkd:h" opt; do
	case $opt in
	f) WANT_FILES+=("$OPTARG") ;;
	c) CASE_CHECK=1 ;;
	w) RW=1 ;;
	r) RO_ATTACH=1 ;;
	n) SKIP_MOUNT=1 ;;
	k) KEEP_IMAGE=1 ;;
	d) BASE=$OPTARG ;;
	*) usage ;;
	esac
done
shift $((OPTIND - 1))

[ "$RW" = 1 ] && [ "$RO_ATTACH" = 1 ] && die "-w and -r cannot be combined"

cmd=${1:-}
[ -n "$cmd" ] || usage
shift

need hdiutil
need diskutil
need fsck_apfs
trap cleanup EXIT
trap 'exit 130' INT TERM

case $cmd in
run)
	start_sudo
	cmd_run "${1:-}"
	;;
attach)
	start_sudo
	cmd_attach "${1:-}"
	;;
fsck)
	load_state
	start_sudo
	cmd_fsck
	;;
mount)
	load_state
	start_sudo
	cmd_mount
	;;
detach)
	cmd_detach
	;;
status)
	cmd_status
	;;
*)
	usage
	;;
esac
