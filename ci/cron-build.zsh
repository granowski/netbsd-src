#!/usr/bin/env zsh
#
# Cron-driven CI build for NetBSD release sets and kernels.
#
# The script keeps its own clone of one branch under $CI_ROOT/src. Each run
# fetches the branch and compares its head with the last commit it attempted.
# If the head moved, it creates $CI_ROOT/builds/<UTC time>-<short sha>/ and
# runs build.sh there. The objdir is shared between builds so rebuilds stay
# incremental. $CI_ROOT/src is owned by this script and is reset on every
# build, so do not point CI_ROOT at a working tree you edit by hand.
#
# Environment variables:
#   REPO_URL     git URL to clone (required)
#   BRANCH       branch to follow (default: blueberry-rebrand)
#   CI_ROOT      working root, made absolute (default: $HOME/netbsd-ci)
#   CONFIG_FILE  build matrix file (default: cron-build.conf next to this script)
#   TARGETS      build.sh operations, used only without a config file (default: "release kernels")
#   BUILD_ARGS   build.sh options, used only without a config file, e.g. "-m evbarm -a aarch64"
#   JOBS         parallel jobs (default: CPU count)
#   KEEP_BUILDS  build directories to keep (default: 10)
#
# The build matrix is a zsh array BUILD_CONFIGS with entries of the form
# name|build.sh options|build.sh targets. Each entry gets its own objdir
# under $CI_ROOT/obj/<name> and its own folder inside each commit's build
# directory. A failing entry does not stop the others. See
# cron-build.conf.example.
#
# Example crontab entry, checking every 15 minutes:
#   */15 * * * * REPO_URL=git@github.com:granowski/netbsd-src.git BRANCH=blueberry-rebrand /bin/zsh $HOME/netbsd-src/ci/cron-build.zsh >> $HOME/netbsd-ci/cron.log 2>&1

setopt pipefail

REPO_URL=${REPO_URL:?set REPO_URL to the git URL to build}
BRANCH=${BRANCH:-blueberry-rebrand}
CI_ROOT=${CI_ROOT:-$HOME/netbsd-ci}
CI_ROOT=${CI_ROOT:A}
TARGETS=${TARGETS:-release kernels}
BUILD_ARGS=${BUILD_ARGS:-}
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || print 4)}
KEEP_BUILDS=${KEEP_BUILDS:-10}
CONFIG_FILE=${CONFIG_FILE:-${0:A:h}/cron-build.conf}

if [[ -r $CONFIG_FILE ]]
then
	source $CONFIG_FILE
else
	BUILD_CONFIGS=("native|${BUILD_ARGS:-}|${TARGETS:-release kernels}")
fi

(( ${#BUILD_CONFIGS} > 0 )) || { print -r -- "ERROR: BUILD_CONFIGS is empty" >&2; exit 1; }

SRC_DIR=$CI_ROOT/src
OBJ_DIR=$CI_ROOT/obj
BUILDS_DIR=$CI_ROOT/builds
STATE_DIR=$CI_ROOT/state
LOCK_DIR=$CI_ROOT/lock

log() {
	print -r -- "$(date -u +%Y-%m-%dT%H:%M:%SZ) $*"
}

die() {
	log "ERROR: $*"
	exit 1
}

mkdir -p $BUILDS_DIR $STATE_DIR $OBJ_DIR || die "cannot create directories under $CI_ROOT"

# mkdir is atomic, so it works as a lock against overlapping cron runs.
if ! mkdir $LOCK_DIR 2>/dev/null
then
	log "another run holds $LOCK_DIR, exiting"
	exit 0
fi
trap 'rmdir $LOCK_DIR 2>/dev/null' EXIT

if [[ ! -d $SRC_DIR/.git ]]
then
	log "cloning $REPO_URL ($BRANCH) into $SRC_DIR"
	git clone --quiet --branch $BRANCH $REPO_URL $SRC_DIR || die "clone of $REPO_URL failed"
fi

git -C $SRC_DIR fetch --quiet origin $BRANCH || die "fetch of origin/$BRANCH failed"
head=$(git -C $SRC_DIR rev-parse FETCH_HEAD) || die "cannot resolve FETCH_HEAD"

last=
[[ -r $STATE_DIR/last-attempted ]] && last=$(<$STATE_DIR/last-attempted)

# Nothing new on the branch since the last attempt: stay quiet.
if [[ $head == $last ]]
then
	exit 0
fi

git -C $SRC_DIR reset --quiet --hard $head || die "cannot reset to $head"
git -C $SRC_DIR clean -qfd || die "cannot clean $SRC_DIR"

short=$(git -C $SRC_DIR rev-parse --short=12 $head)
stamp=$(date -u +%Y%m%dT%H%M%SZ)
build_dir=$BUILDS_DIR/$stamp-$short
mkdir -p $build_dir || die "cannot create $build_dir"
print -r -- $head > $build_dir/commit
print -r -- $head > $STATE_DIR/last-attempted

log "building $BRANCH at $short in $build_dir"

typeset -i failures=0
typeset -a cmd
for entry in $BUILD_CONFIGS
do
	name=${entry%%|*}
	rest=${entry#*|}
	cfg_opts=${rest%%|*}
	targets=${rest#*|}
	cfg_dir=$build_dir/$name
	cfg_obj=$OBJ_DIR/$name
	mkdir -p $cfg_dir/destdir $cfg_dir/release $cfg_obj || die "cannot create $cfg_dir"

	cmd=(./build.sh -U -u -j $JOBS -O $cfg_obj -D $cfg_dir/destdir -R $cfg_dir/release ${=cfg_opts} ${=targets})
	log "$name: running ${cmd[*]}"
	(
		cd $SRC_DIR && "${cmd[@]}"
	) > $cfg_dir/build.log 2>&1
	rc=$?

	if (( rc == 0 ))
	then
		result=success
	else
		result=failed
		(( failures++ ))
		log "$name failed with exit status $rc, last lines of $cfg_dir/build.log:"
		tail -n 20 $cfg_dir/build.log
	fi
	print -r -- "$result $rc" > $cfg_dir/status
	log "$name: $result"
done

if (( failures == 0 ))
then
	result=success
	print -r -- $head > $STATE_DIR/last-succeeded
else
	result=failed
fi
ln -sfn $build_dir $BUILDS_DIR/latest
log "$result: $short ($build_dir)"

# Keep the newest KEEP_BUILDS build directories. Names start with the UTC
# timestamp, so reverse name order is newest first.
typeset -a builds
builds=( $BUILDS_DIR/*(N/On) )
if (( ${#builds} > KEEP_BUILDS ))
then
	for old in ${builds[KEEP_BUILDS+1,-1]}
	do
		rm -rf -- $old
	done
fi

exit $(( failures ? 1 : 0 ))
