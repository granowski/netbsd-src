# APFS host baseline

Run `tests/fs/apfs/run_host_tests.sh` from any directory. It runs the extracted
driver helper suites and audit self-test, then fixture-dependent reference and
rump checks when their prerequisites are supplied. Exit 0 means every check
ran and passed, 1 means a check failed, and 2 means at least one required check
was unavailable (inconclusive). Output distinguishes PASS, FAIL and SKIP.
Use a C compiler (`CC`, default `cc`), Python 3, and standard shell tools.
The standalone spaceman harness needs macOS or NetBSD headers; its C decoder
is a standalone harness, not a live driver test. Helper suites use stubs.
The spaceman synthetic suite uses the explicit fixture and checks its SHA-256
before and after; cross-validation invokes only the explicit image decoder path.
The harness's known-disabled 100-cycle durability stress test is not covered.

`run_t_tx_accounting.sh` extracts the driver's range and exclusion helpers,
`apfs_resv_alloc`/`apfs_resv_free`/`apfs_resv_abort`, `apfs_tx_alloc_block`,
the free-queue add, ephemeral ring and `apfs_tx_abort` routines. They run on a
synthetic 200-block container (4 chunks of 64 blocks, 2 chunk-info blocks,
real bitmaps) and test the bitmap scan, cursor wrap, chunk and container-end
boundaries, exclusion ranges, reserved-block skipping, ENOSPC, injected I/O and
metadata failures, pool/transaction accounting, abort and free. Every failed
allocation must leave the pool, the transaction counters, the lock and the
buffers unchanged. Only block I/O, the checkpoint lookup, the checksum (a
marker byte, not Fletcher) and the mutexes are stubs. A chunk-info or bitmap
read error is logged and returned if no other chunk satisfies the allocation.
Pool-only frees are supported; frees overlapping transaction-owned reservations
are rejected because their commit staging entries cannot safely be trimmed.
The commit-time
release of reservations (inside `apfs_tx_commit`) is not run, only the shared
`apfs_resv_pool_release` helper through abort. Use `T_CFLAGS="-fsanitize=address,undefined"`
to run it under sanitizers.
The extracted B-tree old-node and path queueing helpers are also tested with
an allocated replacement, an injected second-queue failure, and abort; actual
tree rewriting and checkpoint writes are not exercised by that injection.

`run_t_spill.sh` exercises the extracted spill merge,
replacement and drain helpers with synthetic commits; it does not exercise
actual checkpoint writes or unmount. The spill list is memory-resident, so a
crash before draining can leave freed blocks allocated in the bitmap but absent
from every on-disk free queue, producing LEAK findings. The current free queue
uses a single leaf; supporting larger queues remains follow-up work. B-tree
replacement and the real commit/sync/unmount remain untested; bitmap
reservation, rollback and abort are covered only against synthetic bitmaps. Those paths
require further driver-path failure injection and fixture-backed rump and
offline audit testing; passing these helpers is not accounting qualification.

## Explicit fixture handoff

On macOS, in a new private directory with no existing image, create a raw APFS
container (never use a real disk):

```sh
mkdir /path/to/new-fixtures
hdiutil create -size 50m -fs APFS -volname FreshAPFS -layout NONE -format UDRW /path/to/new-fixtures/fresh_50m.dmg
shasum -a 256 /path/to/new-fixtures/fresh_50m.dmg
```

Record the macOS version, command, image hash and provenance externally. Transfer
the unmounted image to the build host and verify its SHA-256 using a trusted
external record. Do not mount or change it while testing. The old
`generate_test_images.py` has a hardcoded output directory and **overwrites**
its inputs; do not use it for this handoff. No host runner or rump test
generates fixtures. The ATF tests write only a separate copy in their work
directory; use a disposable fixture, and retain an independent backup.

On a NetBSD host with the APFS rump test installed and kyua available:

```sh
export APFS_TEST_IMAGE=/absolute/path/to/fresh_50m.dmg
export APFS_KYUAFILE=/usr/tests/fs/apfs/Kyuafile
tests/fs/apfs/run_host_tests.sh
```

Build/install `tests/fs/apfs` and its APFS rump libraries first. The Kyuafile
must register `t_vfs_rw`. The test work filesystem needs space for a 50 MB copy
per active test. For direct kyua use, export `APFS_TEST_IMAGE` first and run
`kyua test -k /usr/tests/fs/apfs/Kyuafile t_vfs_rw`. A missing, non-absolute,
unreadable or invalid fixture fails or makes the run inconclusive; it is never
silently replaced. Results depend on fixture format and driver support.
Kyua results and failure reports are retained in a printed unique directory;
set `APFS_RESULTS_DIR` to an existing external directory to choose its parent.

`apfs_cow_reuse_remount` repeatedly overwrites, unlinks and recreates a file
on the fixture copy and checks its contents and a sentinel after remount.
The separate `apfs_bounded_enospc_recovery` case requires an explicitly
prepared near-full disposable fixture selected with `APFS_TEST_IMAGE` and
`APFS_TEST_NEAR_FULL=1`; it writes a 256 KiB reserve and at most 4 MiB of
fill data, checks successful writes, frees the files, and issues two checked
probe commits to advance deferred frees. A refill of at most 4.25 MiB must
recover the original fill plus the reserve, allowing 64 KiB for metadata
variation; every refill byte and the sentinel are checked after remount.
This capacity comparison can miss leaks within the slack. If ENOSPC is not
reached during the initial fill it skips, not passes.
The reserve and metadata operations need enough initial free space. These
cases have not been verified without a NetBSD rump environment and fixture;
they do not replace offline before/after accounting audits or prove reuse of
specific physical blocks.

Reference cross-validation accepts additional explicit, offline images:
compile `t_spaceman.c` with `cc -Wall -Wextra -o /path/to/t_spaceman
tests/fs/apfs/t_spaceman.c -lpthread`, then run `python3
tests/fs/apfs/cross_validate.py --decoder /path/to/t_spaceman /path/to/image`.
It checks each supplied image's SHA-256 before and after the checks.

These are baseline checks, not a guarantee of filesystem safety. They do not
prove crash or power-loss durability, or cover all APFS features. Live-volume
and offline accounting qualification require separate controlled procedures.

## Read-only live fixture verification

On NetBSD, install Python 3 from pkgsrc (not included in base); the shell
wrapper discovers `python3` or versioned `python3.8` through `python3.14` in
PATH. Python supplies checked JSON, hashing and file-descriptor operations;
without it the run is skipped. Mount an explicitly chosen APFS block
device read-only yourself. Keep an independent backup: even reads of a buggy
driver cannot guarantee disk safety. Do not change mounts, fixture files,
manifest or path components during a run; this tool does not defend against
concurrent path replacement or privileged mount changes. Paths must be
absolute, normalized and free of symlinks; mount output with whitespace in
device or mount names is rejected. Nested mounts are rejected. The supplied
device must exactly match the block device named by `/sbin/mount`.

The manifest covers one fixture subtree (for example `apfs-fixture`) created
at the volume root, not the whole volume. A browsable macOS mount creates
volatile root entries (`.fseventsd`, `.Spotlight-V100`, `.Trashes`, ...) that
change when the volume is detached, so the volume root is never compared, and
a subtree naming such an entry is refused. Everything inside the subtree must
be complete and stable: each directory's sorted child names, file sizes,
SHA-256, mode, uid and gid are recorded, and verification rejects any extra
or missing name. Keep Finder, Spotlight and other tools away from the subtree.
Extended attributes, ACLs, flags and timestamps are not compared.

Exact macOS sequence (the image must be a disposable copy; never a real disk):

```sh
# 1. Populate: attach writable, create /Volumes/Fixture/apfs-fixture, detach.
hdiutil attach -nobrowse /external/fixture.dmg
#    ... create and populate /Volumes/Fixture/apfs-fixture as a user
#    who will later be able to read every entry ...
hdiutil detach /Volumes/Fixture
# 2. Reattach read-only, honouring on-disk ownership (the NetBSD driver
#    reports raw on-disk uid/gid).
hdiutil attach -readonly -owners on -nobrowse /external/fixture.dmg
# 3. Generate the manifest to a new file on a different filesystem.
sh tests/fs/apfs/run_live_tests.sh --generate /Volumes/Fixture \
  --subtree apfs-fixture --manifest /external/fixture.json
# 4. Detach, then hash the final image and manifest and record them
#    externally with provenance.
hdiutil detach /Volumes/Fixture
shasum -a 256 /external/fixture.json /external/fixture.dmg
```

Generation reads `/sbin/mount` and refuses unless the source is exactly one
APFS mount point that is `read-only`, is not `noowners` and has no nested
mounts. It also refuses off-macOS use, combination with `--mount`,
`--device` or `--results`, a missing `--subtree`, symlinks, nested
filesystems, unsupported file types and an existing destination, which must
be outside the source and on another filesystem. The generated manifest is
immediately re-verified against the source. If the generating user cannot read
an entry, generation fails; it does not skip it. Transfer the image and
manifest independently and check both hashes on the NetBSD host. Generation
is never run against the NetBSD mount under test.

Version-3 manifests hold `subtree`, the subtree directory's mode/uid/gid, its
sorted children and one entry per file or directory below it. Supply an
existing private results directory on another filesystem:

```sh
sh tests/fs/apfs/run_live_tests.sh --mount /mnt/apfs --device /dev/dk1 \
  --manifest /external/fixture.json --results /external/results
```

After validating the mount path and external results directory, a unique log
is retained for subsequent refusals; earlier refusal diagnostics go to standard
output/error. Exit 1 indicates failure; exit 2 is inconclusive, including a
successful read check, because mutation rejection, offline image comparison,
writes and clean remount verification are not implemented here. Nothing is
written to the fixture intentionally. Tests use synthetic mount output and
temporary files: `python3 tests/fs/apfs/test_live_read.py`. This does not
replace real NetBSD fixture validation, an offline audit, or crash testing.