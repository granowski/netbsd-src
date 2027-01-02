---
sessionId: session-261201-162537-1fn4
---

# Requirements

### Overview & Goals

Finish the NetBSD APFS write path (`sys/fs/apfs/`) so it is verified by tests that exercise the real kernel code, not copies of it. Read-write mounts are enabled with a documented known risk: the Space Manager validation refusal is overridden. Writes are tested on copies of macOS-formatted images and cross-checked with macOS `fsck_apfs -n`.

### Scope

**In Scope**
- Replacing the macOS harness copies of the commit path (`test_crash_each_commit_phase`, `test_multiblock_file_writes`, and the copied B-tree and create helpers) with kernel-level RUMP tests.
- A test-only commit fault hook, compiled only into the RUMP library.
- RUMP tests for crash injection at each commit phase, withheld frees, bounded free queue, ring `ENOSPC`, write larger than free space, and degraded-checkpoint refusal.
- A macOS-formatted baseline image created on this host with `hdiutil`, checked with `fsck_apfs -n`.
- A mount-and-write procedure on a copy of that baseline, run by the user on NetBSD, with results recorded.
- Documenting the Space Manager override as a known risk.
- Committing the remaining work.

**Out of Scope**
- mknod and hard links (remain `EOPNOTSUPP`).
- Encryption, snapshots, sealed volumes, compression writes, and case-insensitive names beyond read support.
- Restoring the Space Manager validation refusal. The override stays and is documented.
- Running RUMP tests on this macOS host. They need a NetBSD host, which the user runs.
- The Step 4 harness-copy tests, which the user waived.

### User Stories

- As a developer, I want a write to survive remount so that my copies of a macOS disk stay valid.
- As a developer, I want a failed commit to leave the last good checkpoint selectable.
- As a maintainer, I want tests that exercise the kernel commit path, so that the test results cannot drift from the shipped code.

### Functional Requirements

- A read-write mount on a copy of the macOS baseline succeeds. A write, then unmount and remount, reads back the same bytes and size.
- Blocks freed by an overwrite are not counted as free in the commit that frees them. They become free one commit later (reap at next commit).
- A commit that fails at the stage, spaceman, map-write, or superblock-write phase returns an error, leaves `am_nx`, `am_sb`, and file size unchanged, and the previous checkpoint is selected on remount.
- `ENOSPC` from a full checkpoint ring, or from a write larger than free space, leaves the previous checkpoint selectable and the file bytes unchanged.
- A degraded checkpoint mounts read-only and refuses read-write with `EROFS`.
- After a NetBSD write-and-remount sequence on a copy, `fsck_apfs -n` on macOS reports no errors.

### Non-Functional Requirements

- Test hooks are compiled only when `APFS_TEST_HOOKS` is defined. Only the RUMP library build defines it. The GENERIC64 kernel build has no hook.
- Known risk: read-write mounts proceed on a Space Manager whose bitmap semantics are not validated. The risk is documented, and users test on copies only.
- The macOS harness checks on-disk format only and runs without NetBSD kernel APIs.

# Technical Design

### Current Implementation

- `sys/fs/apfs/apfs_subr.c`: `apfs_tx_begin()` snapshots the mount state and `apfs_tx_abort()` restores it. `apfs_tx_commit()` runs stage, then `apfs_spaceman_tx_update()`, then writes the checkpoint map. `apfs_spaceman_tx_update()` reads the previous free-queue tree through the on-disk checkpoint map, clears bitmap bits only for entries with an older XID, and no longer clears bits for frees made in the same commit. `am_fq_oldest_xid` gates ring reuse.
- `sys/fs/apfs/apfs_vnops.c`: `apfs_vop_write()` allocates one run per write through `apfs_extent_replace()`, and updates size only after commit. Rename, setattr, and symlink use the shared transaction helpers. Every `apfs_free_queue_add()` return value is checked.
- `sys/fs/apfs/apfs_vfsops.c`: `apfs_mount()` refuses read-write only for degraded checkpoints (`EROFS`). The Space Manager refusal is now a warning.
- `tests/fs/apfs/t_spaceman.c`: macOS harness with its own copies of `apfs_btree_insert_record()`, `apfs_create_file()`, and the commit path. These copies have diverged from the kernel. The durability stress test is already removed from `main()`. `test_crash_each_commit_phase` and `test_multiblock_file_writes` depend on the copies, and `test_multiblock_file_writes` aborts at `assert(error == 0)`.
- `tests/fs/apfs/t_vfs_rw.c`: NetBSD RUMP tests. The five tests added in earlier steps (`apfs_overwrite_frees_old_run`, `apfs_partial_block_write_remount`, `apfs_rename_across_dirs_remount`, `apfs_setattr_persists_remount`, `apfs_symlink_persists_remount`) have not been run.
- `sys/rump/fs/lib/libapfs/Makefile`: the RUMP library build for the driver. Its source list must be checked before the hook is added.
- The macOS baseline image from the original Step 1 is missing from `/tmp/apfs_test_images/`.

### Key Decisions

- **Kernel-level tests over harness copies (chosen).** Commit-path behavior is tested only through the real `sys/fs/apfs` code, in RUMP tests. The copied B-tree, create, and commit helpers in `t_spaceman.c` are removed, not patched, so they cannot drift from the kernel.
- **Test-only fault hook (chosen).** `apfs_tx_commit()` gets phase checks that are compiled only under `APFS_TEST_HOOKS`. Only the RUMP library build defines it, so the GENERIC64 kernel has no hook.
- **Reap at next commit (chosen).** Freed blocks are recorded in the free queue with the commit XID, and the next commit clears their bitmap bits. Blocks freed in a commit become reusable one commit later. This is already implemented.
- **Space Manager override kept and documented (chosen).** Read-write mounts proceed when `am_spaceman_write_safe` is false, with a warning. The known risk is recorded in `DISK-MOUNTING.md`. The `EROFS` refusal for degraded checkpoints stays.
- **macOS cross-check with `hdiutil` and `fsck_apfs` (chosen).** The baseline image is created on this macOS host, and `fsck_apfs -n` checks each copy before and after NetBSD writes.

### Proposed Changes

- In `sys/fs/apfs/apfs_subr.c`, add the fault enum and selector under `#ifdef APFS_TEST_HOOKS`. Add a `APFS_TEST_FAULT(phase)` check before the stage, spaceman, map-write, and superblock-write phases of `apfs_tx_commit()`. The check returns `EIO` when that phase is selected, so the existing abort path runs. When the hook is off, the check compiles to nothing.
- In `sys/rump/fs/lib/libapfs/Makefile`, add `-DAPFS_TEST_HOOKS` to the RUMP build only.
- In `tests/fs/apfs/t_spaceman.c`, remove the copied commit-path helpers and the two tests that depend on them. Keep the format and read-side checks.
- Keep the Space Manager override in `apfs_vfsops.c` and document it in `DISK-MOUNTING.md`.

### Data Models / Contracts

```c
#ifdef APFS_TEST_HOOKS
enum apfs_test_fault_phase {
    APFS_FAULT_NONE,
    APFS_FAULT_STAGE,
    APFS_FAULT_SPACEMAN,
    APFS_FAULT_MAP,
    APFS_FAULT_SUPERBLOCK
};
extern enum apfs_test_fault_phase apfs_test_fail_phase;
#endif
```

- Free-queue key `spaceman_free_queue_key_t { xid, paddr }` and value block count, already defined in `sys/fs/apfs/apfs.h`.

### Architecture Diagram

```mermaid
graph LR
  R[RUMP tests t_vfs_rw.c] --> K[apfs_subr.c commit path]
  K --> H[APFS_TEST_FAULT hook]
  M[macOS harness t_spaceman.c] --> F[on-disk format checks]
  V[verify_macos.sh] --> I[copy of baseline image]
  I --> X[fsck_apfs -n]
```

### Risks

- Read-write on an unvalidated Space Manager can corrupt a copy. Mitigation: the override is documented, writes are restricted to copies, and `fsck_apfs -n` runs after every write-remount cycle.
- The fault hook could leak into the production kernel. Mitigation: all hook code sits under `#ifdef APFS_TEST_HOOKS`, and the GENERIC64 build is run without that define.
- The RUMP tests are unverified until the user runs them on NetBSD. Mitigation: each result is recorded only as the user reports it.
- Removing the copied harness logic leaves the macOS harness with format checks only. Mitigation: the kernel behavior is covered by the RUMP tests instead.

# Testing

### Validation Approach

- Kernel behavior: RUMP tests in `tests/fs/apfs/t_vfs_rw.c`, run on NetBSD by the user. The agent cannot run them here, and records their results only as the user reports them.
- On-disk format: `tests/fs/apfs/t_spaceman.c` on macOS against images in `/tmp/apfs_test_images`, with the PASS count recorded.
- External cross-check: `fsck_apfs -n` on macOS, run against a copy of each image before and after NetBSD writes.
- Build check: the GENERIC64 kernel built with `build.sh` exits 0 with no APFS warnings, and the build is run without `APFS_TEST_HOOKS`.

### Key Scenarios

- Write, remount, and read back identical bytes and size (RUMP, existing test).
- Overwrite, fsync, and remount: the replaced blocks are withheld until the next commit, and the new bytes read back (RUMP, `apfs_overwrite_frees_old_run` plus the new withheld-frees test).
- Rename across directories, setattr (truncate, chmod, chown, utimes), and symlink persist across remount (RUMP, existing tests).
- Baseline copy from macOS: write, overwrite, remove, rename, remount, then `fsck_apfs -n` reports clean (NetBSD run by the user, then macOS check).

### Edge Cases

- Commit fault at each phase (stage, spaceman, map write, superblock write): the commit returns an error, in-memory state is unchanged, and remount selects the previous checkpoint.
- `ENOSPC`: a write larger than free space fails, and the file bytes are unchanged after remount.
- Full checkpoint ring: commits fail with `ENOSPC`, and the previous checkpoint is still selectable after remount.
- Bounded free queue: 100 overwrites at one offset with reaping keep free capacity stable.
- Degraded checkpoint: the read-only mount succeeds, and the read-write mount returns `EROFS`.
- Withheld frees: after an overwrite commit, the free count excludes the replaced run until the next commit.

### Test Changes

- `tests/fs/apfs/t_vfs_rw.c` (RUMP, NetBSD only): add `apfs_crash_each_commit_phase`, `apfs_overwrite_withholds_frees_until_next_commit`, `apfs_bounded_free_queue_100_commits`, `apfs_ring_enospc_keeps_previous_checkpoint`, `apfs_write_larger_than_free_space`, and `apfs_degraded_checkpoint_rw_refused`. Register each in `ATF_TP_ADD_TCS`. Existing RUMP tests stay registered.
- `tests/fs/apfs/t_spaceman.c`: remove `test_crash_each_commit_phase`, `test_multiblock_file_writes`, and the copied commit-path helpers. Keep the format and read-side checks.
- `tests/fs/apfs/verify_macos.sh` (new, macOS only): attaches a copy with `hdiutil attach -nomount`, runs `fsck_apfs -n`, reports the exit status, and detaches. It never modifies the source image.
- Step 4 harness-copy tests stay waived, as the user decided.

# Delivery Steps

### * Step 1: Remove the harness copies of the commit path
`tests/fs/apfs/t_spaceman.c` contains no copy of the commit path, and its on-disk format checks still pass on macOS.

- Delete `test_crash_each_commit_phase`, `test_multiblock_file_writes`, and the copied `apfs_btree_insert_record()`, `apfs_create_file()`, and commit helpers.
- Remove their calls from `main()`, and keep the superblock, checkpoint-ring, and B-tree read checks.
- Compile with `cc -std=gnu99 -Wall` on macOS, run against `/tmp/apfs_test_images/fresh_50m.dmg`, and record the PASS count in the plan.

###   Step 2: Add the test-only commit fault hook
`apfs_tx_commit()` can fail at a chosen phase, but only in builds that define `APFS_TEST_HOOKS`.

- In `sys/fs/apfs/apfs_subr.c`, add `enum apfs_test_fault_phase` and `apfs_test_fail_phase` under `#ifdef APFS_TEST_HOOKS`.
- Add the `APFS_TEST_FAULT(phase)` check before the stage, spaceman, map-write, and superblock-write phases. It returns `EIO` when that phase is selected, and it expands to nothing when the hook is off.
- Check the source list in `sys/rump/fs/lib/libapfs/Makefile` first, then add `-DAPFS_TEST_HOOKS` to the RUMP build only.
- Build GENERIC64 with `build.sh` and confirm the build log has no `APFS_TEST_HOOKS` define and exits 0.

###   Step 3: Add kernel-level RUMP tests for commit safety and free space
`tests/fs/apfs/t_vfs_rw.c` covers fault injection, withheld frees, bounded free queue, `ENOSPC`, and degraded refusal, ready for the user to run on NetBSD.

- Add the six tests listed under Test Changes. Each one remounts after its scenario and checks bytes and size.
- Measure free capacity with `statvfs` before and after each commit. The withheld-frees test checks that the replaced run is excluded until the next commit.
- Register each test in `ATF_TP_ADD_TCS`. The agent cannot run them; the user runs them on NetBSD and reports the results.

###   Step 4: Create the macOS baseline image and the cross-check script
A macOS-formatted APFS baseline exists in `/tmp/apfs_test_images/`, and `fsck_apfs -n` reports it clean.

- On this macOS host, create a 256 MB APFS image with `hdiutil create`, write known files through macOS, and detach it. The exact flags are confirmed during this step.
- Run `fsck_apfs -n` on an attached copy, and record the result in the plan.
- Add `tests/fs/apfs/verify_macos.sh`. It attaches a copy with `hdiutil attach -nomount`, runs `fsck_apfs -n`, reports the status, and detaches.
- Write the NetBSD mount-and-write procedure into the plan: copy the baseline, mount read-write on NetBSD, write, overwrite, remove, rename, and remount, then run `verify_macos.sh` on the copy. The user runs this on NetBSD and records the results.

###   Step 5: Document the Space Manager override and commit the remaining work
The override is recorded as a known risk, the GENERIC64 build is verified, and all remaining write-path changes are committed.

- Add a Known Risks section to `DISK-MOUNTING.md`. It describes the read-write override, the copies-only rule, and the `fsck_apfs -n` check.
- Keep the warning in `apfs_vfsops.c`, and confirm `apfs_mount()` still refuses degraded checkpoints with `EROFS`.
- Run the GENERIC64 `build.sh` command and confirm exit 0.
- Stage `sys/fs/apfs/apfs_subr.c`, `sys/rump/fs/lib/libapfs/Makefile`, `tests/fs/apfs/t_spaceman.c`, `tests/fs/apfs/t_vfs_rw.c`, `tests/fs/apfs/verify_macos.sh`, and `DISK-MOUNTING.md`, then commit.
- The commit message lists what is verified (harness PASS count, GENERIC64 build) and what is not yet verified (RUMP tests, NetBSD mount-and-write, macOS `fsck_apfs` results from the user's run).
- Leave untracked build output, disk images, and `.junie/plans/` out of the commit.