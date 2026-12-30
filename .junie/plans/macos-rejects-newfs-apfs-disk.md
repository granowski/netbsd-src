---
sessionId: session-261217-232009-qmbl
---

# Requirements

### Overview & Goals

Find out why macOS rejects an APFS disk that NetBSD formatted (`newfs_apfs`) and then mounted (kernel driver), fix the cause, and leave a repeatable test so the next failure is diagnosed from the right evidence.

The user suspects the case-insensitivity / case-sensitivity work broke macOS compatibility. That is unproven. The evidence so far points elsewhere (see Technical Design, Evidence).

### Scope

**In Scope**
- A controlled test on the attached disk (`/dev/sdc2`), taking a dump before macOS touches it.
- An offline checker that models macOS's space manager and checkpoint sanity rules, built into `sys/fs/apfs/tools/apfs_audit.py`.
- A bisection that separates a formatter fault (`sbin/newfs_apfs/newfs_apfs.c`) from a driver commit fault (`sys/fs/apfs/apfs_subr.c`, `apfs_spaceman_tx_update` and `apfs_tx_commit`) and from the name-handling changes.
- The fix for whichever fault is found, with host tests and `TODO.md` / documentation updates.

**Out of Scope**
- Rewriting the boot-from-APFS plan (kept in `.junie/plans/boot-from-apfs-how-to.md`).
- Recovering data on earlier test disks.
- Non-ASCII name ordering work (already in `TODO.md`).

### User Stories

- As a developer, I want a disk made by `newfs_apfs` to pass `fsck_apfs -n` on macOS, so that I can trust the formatter.
- As a developer, I want macOS to mount a disk after NetBSD wrote to it, so that disks are shared between the two systems.
- As a developer, I want each failed test to come with the matching macOS log and a disk dump, so that no one analyses logs of the wrong disk again.

### Functional Requirements

- A written test protocol with exact commands for the NetBSD side (dump) and the Mac side (`apfs_mac_test.sh`, `fsck_apfs -n`, log capture) and the files to send back.
- The offline checker reports each space manager and checkpoint rule it checks and whether the image passes, on `newfs_apfs` images, NetBSD-written images and the macOS-written reference `~/Downloads/apfs-disk.img`.
- The bisection states which stage first fails on macOS: formatter only, formatter plus the first driver commit, or later.
- The fix removes the cause with a host-level test that fails before and passes after.

### Non-Functional Requirements

- Disks are only read by tooling; the Mac test uses a shadow-file copy so the master image stays unchanged.
- No claim that macOS accepts a disk is made without a macOS result.

# Technical Design

### Current Implementation

#### Evidence: the macOS logs

- `~/Downloads/Junk.txt.rtf/Junk.txt.rtf` is a normal mount/unmount trace. The only errors are `apfs_keybag_init: failed to initialize volume keybag, err = 2` (a macOS volume without a keybag, not an on-disk fault).
- `Junk2.txt.rtf` has the real failure, twice (`disk3s2` and `disk5`): `nx_corruption_detected_int: Container corruption detected by spaceman_sanity_check:279`, then `nx_checkpoint_load_data: failed to load checkpoint data of type 0x80000005:0x0` (the space manager, error 92) for XIDs 886 and 885, then a fall-back to XID 884 as an unclean unmount.
- The failing check is about the **space manager** object. It does not involve directory keys, hashes or case folding.
- The log does **not** match the attached disk. It reports XIDs 884 to 886 and a 131072-block container; `/dev/sdc2` has 3,789,686 blocks and only XIDs 1 to 3. The user agrees the wrong logs may have been collected.

#### Evidence: the attached disk (`/dev/sdc`, read-only)

- `sdc1` is a 200 MB FAT32 EFI partition (made outside `newfs_apfs`, which writes no ESP). `sdc2` is the 15.5 GB Apple APFS partition.
- Block 0 and the ring: XID 1 (written by `newfs_apfs`, 4 ephemeral objects: space manager 1024, reaper 1025, free-queue trees 1027 and 1029), XIDs 2 and 3 (kernel driver commits, 3 ephemeral objects each). All checksums are valid; `nx_xp_desc_*` and `nx_xp_data_*` are consistent with the checkpoint maps.
- `apfs_audit.py` on `/dev/sdc2`: every block accounted for; internal pool copy 2 of 16; 9 blocks queued in the free queue; 3 directory hashes check out.
- Space manager, XID 1 vs XID 3: same geometry (116 chunks, 1 chunk-info block, pool of 351 blocks, ring of 16 bitmaps). XID 3 has `sm_fq[0]` emptied (tree oid 0, limit 0), `sm_fq[1]` holding 9 entries in tree 1031 (`oldest_xid` 3, limit 512), the device free count down by 10 and the pool-ring head/tail moved (3 and 1). These are the first things to compare with macOS's own rules.
- The disk has not been mounted by macOS (ring holds only XIDs 1 to 3).

#### Suspects (none proven)

- `4414358d322`: the `newfs_apfs` rewrite. Never seen by macOS. A fault here fails even at XID 1.
- Driver space manager commits on the formatted disk: `apfs_spaceman_tx_update` in `sys/fs/apfs/apfs_subr.c` (`7bdf9f77bb0` reaps `sm_fq[0]` like the others and drops its tree mapping; `2e8bd37aee4` pool allocation and bitmap ring).
- `f120a9ce0da`: case-sensitive support, name hashing and key builders. Touches directory keys, not the space manager, so it is a weak suspect for this log. It would still matter if macOS later fails on a directory record.

#### Existing tools to reuse

- `sys/fs/apfs/tools/apfs_audit.py` (checkpoint selection, bitmaps, free queue, pool ring, `CPM-ORDER`).
- `sys/fs/apfs/tools/apfs_mac_test.sh` (attach image with a shadow file, `fsck_apfs -n`, read-only mount, log capture, `-f` file checks, `-c` case check).
- Scratch decoders in the session scratch directory (`smdump.py` for the space manager fields).

### Key Decisions

- **Get the right evidence first.** The supplied log is about a different container state, so no fix is made from it. The plan starts with a controlled run on `sdc2` and macOS's own verdict (`fsck_apfs -n` plus the `apfs` kernel log) on a copy.
- **Bisect by stage, not by guess.** Test three images on the Mac: (A) `newfs_apfs` output at XID 1, (B) the same disk after a NetBSD mount and unmount (XID 3, the current `sdc2`), (C) B plus a created file. The first failing stage names the faulty component.
- **Model macOS's space manager rules offline.** Extend `apfs_audit.py` with a `--macos-lint` pass (space manager and checkpoint rules) and calibrate it on macOS-written checkpoints so it reports no false positives there before it is trusted on NetBSD images.
- **Fix in place and test at host level.** The fix goes in the code that writes the faulty structure (formatter or `apfs_spaceman_tx_update`) with a host test that parses the produced block. Kernel runs remain the user's job.

### Proposed Changes

**A. Controlled test protocol (no code)**
- Take a trimmed dump of `sdc2` now (XID 3, never mounted by macOS): the first ~120,000 blocks plus the chunk-info and bitmap area, or the full 15.5 GB if the user prefers, to a file outside the repository.
- Mac side, on a copy with a shadow file: `apfs_mac_test.sh run <image>`, which runs `fsck_apfs -n`, a read-only mount and the `apfs` log capture. Keep `fsck-*.txt`, `apfs-log-*.txt` and `apfs-show-*.txt` together with the image name and the NetBSD-side XID, so the log and the disk are always paired.
- Repeat for stage A (fresh `newfs_apfs`, no NetBSD mount) and stage C (file created).

**B. Offline macOS lint in `apfs_audit.py`**
- Space manager rules to check (names from the log: `spaceman_sanity_check`): `sm_dev[0]` free count equals the sum of chunk-info free counts; chunk and chunk-info counts match the block count; `sm_ip_*` geometry and the pool bitmap ring (`free_head`, `free_tail`, per-slot XIDs); `sm_fq[i]` `count`, `tree_oid` and `oldest_xid` match the free-queue tree contents; a non-empty queue must name a tree that is in the checkpoint map; datazone and `struct_size` fields.
- Checkpoint rules: checkpoint map entries cover exactly `nx_xp_data_len` blocks in ring order, every ephemeral object's `o_xid` equals the checkpoint XID, reaper present.
- Calibrate on `~/Downloads/apfs-disk.img`, `sdd`/`sdc` macOS checkpoints, and `newfs_apfs` images of several sizes; the pass must be silent on macOS-written checkpoints.

**C. Bisect and fix**
- If stage A fails: compare the `newfs_apfs` space manager, reaper and free-queue trees field by field with the oldest surviving macOS checkpoint (`apfs-disk.img`), fix `compute_layout` and the node builders in `sbin/newfs_apfs/newfs_apfs.c`.
- If only stage B fails: the first driver commit changes the space manager (e.g. `sm_fq[0]` tree dropped to oid 0, `sm_fq[1]` tree 1031 with a limit, pool ring state). Fix `apfs_spaceman_tx_update` in `sys/fs/apfs/apfs_subr.c`.
- If stage B passes and C fails: look at the file records and the new name helpers (`apfs_drec_key_build`, `apfs_name_hash`) and consider building a kernel with `f120a9ce0da` reverted to confirm.
- Add the host test and update `TODO.md` and the space-manager docs.

### Architecture Diagram

```mermaid
graph LR
  N[newfs_apfs] --> A[stage A: XID 1 image]
  A --> D[NetBSD mount and commit]
  D --> B[stage B: XID 3 image]
  B --> F[create file]
  F --> C[stage C: file image]
  A --> M[Mac: fsck_apfs -n + apfs log]
  B --> M
  C --> M
  A --> L[apfs_audit.py macos-lint]
  B --> L
  C --> L
  M --> V[first failing stage]
  L --> V
```

### Risks

- **The Mac's rule is invisible.** The lint models rules guessed from log names and from macOS-written disks. Mitigation: calibrate on macOS checkpoints, treat the Mac's `fsck_apfs` text as the final authority, and keep lint results labelled "model".
- **Wrong-pairing of logs and disks again.** Mitigation: the protocol records the container XID next to each log; the lint prints the XID it saw.
- **macOS overwrites NetBSD checkpoints on a read-write mount.** Mitigation: only ever mount copies with a shadow file, and dump before the first Mac attach.
- **More than one fault.** Fixing the first failing stage may expose a later one. Mitigation: repeat the protocol after each fix.

### Alternatives Considered

- Revert the case-sensitive commit first. Cheap to try but the log does not implicate directory names, so it is kept as a later bisect branch.
- Guess a fix from the log alone. Rejected, the log is for a different disk.

# Testing

### Validation Approach

No kernel can be built or run here, and macOS is not available. Validation is offline plus the user's Mac runs.
- `apfs_audit.py --selftest` must keep passing, and the new lint must be silent on macOS-written checkpoints.
- `apfs_audit.py` and `--macos-lint` on `/dev/sdc2` (XID 3) and on `newfs_apfs` images of 1 GB, 2 GB and 15 GB.
- Host test for the produced space manager block (`tests/fs/apfs/`, built like `run_t_names.sh`).
- Syntax check of `apfs_subr.c` and `newfs_apfs.c` with the NetBSD cross compiler against the stub headers.

### Key Scenarios

- Stage A, B and C images each get a lint report and a macOS `fsck_apfs -n` result; the first failure names a component.
- After the fix, the same three stages pass the lint, and the user's Mac run no longer prints `spaceman_sanity_check` or `failed to load checkpoint data of type 0x80000005`.

### Edge Cases

- Containers of different sizes (2 GB with a 48-block pool, 15 GB with 351 blocks).
- A commit that queues frees in both `sm_fq[0]` and `sm_fq[1]`, and one that drains them.
- Case-sensitive and case-insensitive volumes.

### Test Changes

- Add the space manager host test and the lint self-test fixtures.
- Kernel and macOS mounts stay manual, recorded as follow-up in `TODO.md`.

# Delivery Steps

### ✓ Step 1: Write the macOS test protocol and capture the stage B evidence
There is a written, repeatable protocol, and a copy of the current `sdc2` (XID 3, never mounted by macOS) is saved for the Mac test.

- Add `documentations/macos-compat-testing.md` with exact commands: NetBSD-side dump, Mac-side `apfs_mac_test.sh run <image>` (shadow file, `fsck_apfs -n`, read-only mount, `apfs` log capture), and the files to send back with the container XID noted next to each.
- Define stages A (fresh `newfs_apfs`, XID 1), B (after a NetBSD mount and unmount, XID 3, the current `sdc2`) and C (a created file), and say which logs go with which image.
- Save a read-only copy of `sdc2` (XID 3) outside the repository, record its SHA-256, and tell the user where it is.
- Link the page from `documentations/README.md`.

### ✓ Step 2: Add a macOS-rule lint to apfs_audit.py
`apfs_audit.py --macos-lint` reports the space manager and checkpoint rules macOS applies, and is silent on macOS-written checkpoints.

- Add checks in `sys/fs/apfs/tools/apfs_audit.py`: device free count versus chunk-info free counts, chunk and chunk-info counts, pool geometry and bitmap ring state, `sm_fq[i]` count, tree oid and oldest XID versus the tree contents, queue trees present in the checkpoint map, checkpoint-map coverage of `nx_xp_data_len` in ring order, ephemeral `o_xid` equals the checkpoint XID.
- Calibrate on `~/Downloads/apfs-disk.img` and other macOS-written checkpoints before trusting it on NetBSD images.
- Add lint fixtures to `--selftest`, then run the lint on `/dev/sdc2` and on `newfs_apfs` images of 1 GB, 2 GB and 15 GB, and report what differs between stage A and stage B.

### ✓ Step 3: Compare newfs_apfs and driver output with macOS field by field
The first stage that differs from macOS's own layout in a rule-relevant way is identified.

- Compare the stage A space manager, reaper and free-queue trees (`sbin/newfs_apfs/newfs_apfs.c`, `compute_layout`) with the oldest macOS checkpoint.
- Compare stage B against stage A and macOS: `sm_fq[0]` tree oid 0 and limit 0 after the first commit, `sm_fq[1]` tree 1031 and its entries, the free-count change, pool ring head and tail, from `apfs_spaceman_tx_update` in `sys/fs/apfs/apfs_subr.c`.
- Re-read the 4414358d322, 7bdf9f77bb0 and 2e8bd37aee4 changes for fields that were guessed.
- Write the findings into the new documentation page and `TODO.md`, and mark which are proven by the Mac's result and which are model-only.

### ✓ Step 4: Fix the faulty component and add a host test
The component identified in Step 3 writes a block that passes the lint, with a host test that fails before the fix and passes after it.

- Fix the formatter (`sbin/newfs_apfs/newfs_apfs.c`) or the commit path (`apfs_spaceman_tx_update`, `apfs_tx_commit`), whichever Step 3 and the user's Mac result name.
- Add a host test under `tests/fs/apfs/` that parses the produced space manager block and checks the rule.
- Run `apfs_audit.py --selftest`, the audit on fresh images, the host name test (`run_t_names.sh`) and the cross-compiler syntax check, and fix any leak or dangling-block report in the same change, as `AGENTS.md` requires.
- Update `TODO.md` and `documentations` space-manager pages, and state in the summary that the kernel and macOS runs are still the user's to do.

### ✓ Step 5: Hand over the retest and keep the name-handling branch ready
The user has a short checklist for the next Mac run, and a fallback bisect for the case-sensitive commit.

- Summarise what to rebuild, which stage images to produce and what to send back (image, `fsck_apfs -n` output, `apfs` log).
- If stage C fails on a directory record, prepare the bisect: build a kernel with `f120a9ce0da` reverted and compare `apfs_drec_key_build` keys with macOS-written ones.
- Record any remaining unknown (for example the hidden macOS rule) in `TODO.md`.