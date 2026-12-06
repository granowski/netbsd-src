#!/usr/bin/env zsh
#
# Local build runner for NetBSD release sets and kernels on macOS.
#
# Runs build.sh once per entry in the build matrix, against the working tree
# this script lives in, so uncommitted changes are built. Each run gets a
# folder under $LOG_ROOT named with the UTC start time, holding one log and
# one status file per entry. $LOG_ROOT/latest points at the newest run.
#
# Usage:
#   zsh ci/build-macos.zsh                    build every entry in the config
#   zsh ci/build-macos.zsh amd64-blueberry    build only the named entries
#
# Environment variables:
#   CONFIG_FILE  build matrix file (default: build-macos.conf next to this script)
#   LOG_ROOT     run log directory (default: $HOME/netbsd-build-logs)
#   OBJ_ROOT     objdir parent for entries without -O (default: $HOME/netbsd-obj)
#   JOBS         default -j value (default: CPU count)
#
# The build matrix is a zsh array BUILD_CONFIGS with entries of the form
# name|build.sh options|build.sh targets. The script passes -U -u -j $JOBS,
# then -O $OBJ_ROOT/<name> unless the entry's options already contain -O, then
# the entry's own options and targets. Entry options come last, so they
# override the defaults. See build-macos.conf.example.

setopt pipefail

REPO_ROOT=${0:A:h:h}
CONFIG_FILE=${CONFIG_FILE:-${0:A:h}/build-macos.conf}
LOG_ROOT=${LOG_ROOT:-$HOME/netbsd-build-logs}
OBJ_ROOT=${OBJ_ROOT:-$HOME/netbsd-obj}
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || print 4)}

log() {
	print -r -- "$(date +%H:%M:%S) $*"
}

die() {
	log "ERROR: $*"
	exit 1
}

if [[ ! -r $CONFIG_FILE ]]
then
	die "no config at $CONFIG_FILE, copy build-macos.conf.example to build-macos.conf and edit it"
fi
source $CONFIG_FILE

(( ${#BUILD_CONFIGS} > 0 )) || die "BUILD_CONFIGS is empty in $CONFIG_FILE"
[[ -x $REPO_ROOT/build.sh ]] || die "no build.sh in $REPO_ROOT"

typeset -a names run
for entry in $BUILD_CONFIGS
do
	names+=(${entry%%|*})
done

for want in "$@"
do
	(( ${names[(Ie)$want]} )) || die "no entry named $want in $CONFIG_FILE (have: ${names[*]})"
done

for entry in $BUILD_CONFIGS
do
	name=${entry%%|*}
	if (( $# == 0 )) || (( ${@[(Ie)$name]} ))
	then
		run+=($entry)
	fi
done

stamp=$(date -u +%Y%m%dT%H%M%SZ)
run_dir=$LOG_ROOT/$stamp
mkdir -p $run_dir || die "cannot create $run_dir"
ln -sfn $run_dir $LOG_ROOT/latest

typeset -i failures=0
typeset -a cmd words objdir
for entry in $run
do
	name=${entry%%|*}
	rest=${entry#*|}
	cfg_opts=${rest%%|*}
	targets=${rest#*|}
	words=(${=cfg_opts})

	objdir=()
	if (( ${words[(Ie)-O]} == 0 ))
	then
		objdir=(-O $OBJ_ROOT/$name)
		mkdir -p $OBJ_ROOT/$name || die "cannot create $OBJ_ROOT/$name"
	fi

	cmd=(./build.sh -U -u -j $JOBS $objdir ${=cfg_opts} ${=targets})
	log_file=$run_dir/$name.log
	log "$name: running ${cmd[*]}"
	( cd $REPO_ROOT && "${cmd[@]}" ) 2>&1 | tee $log_file
	rc=${pipestatus[1]}

	if (( rc == 0 ))
	then
		result=success
	else
		result=failed
		(( failures++ ))
	fi
	print -r -- "$result $rc" > $run_dir/$name.status
	log "$name: $result, log at $log_file"
done

if (( failures == 0 ))
then
	log "all ${#run} entries succeeded ($run_dir)"
else
	log "$failures of ${#run} entries failed ($run_dir)"
fi
exit $(( failures ? 1 : 0 ))
