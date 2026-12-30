---
sessionId: session-261217-232009-qmbl
---

# Requirements

### Overview & Goals

Deliver a working demo: a disk formatted by `newfs_apfs` (or by macOS), written by the NetBSD driver, and then inserted into macOS, shows every file NetBSD created, in every later session, and the driver never corrupts a volume that already exists.

The priority is finding the faults in the write path that make macOS drop NetBSD's checkpoints. Unit tests are secondary and are only added where they are the cheapest way to prove a fix.

Where we stand (Mac run `~/Downloads/run-20261228-143157/`, macOS 26.6.2, fresh `newfs_apfs -s` 2 GB image at XID 1): the container, space manager and object maps load, `fsck_apfs -n` is clean, and the volume mounts. The only complaint is `apfs_fs_alloc_count` (expected 5, actual 6). So the formatter is now accepted. What has not been seen on this build is NetBSD writing to such a disk and macOS reading it back, nor a second NetBSD session after macOS touched the disk.

### Scope

**In Scope**
- A read-only code audit of every path a create, write, unlink and unmount takes through `sys/fs/apfs/apfs_subr.c`, looking for the faults that macOS rejects: object ids that do not follow the rules, stale or missing object-map records, wrong volume counters, tree metadata that does not add up.
- Fixes for the faults found, in the driver (`apfs_subr.c`, `apfs_vnops.c`, `apfs_vfsops.c`) and, if needed, the formatter (`sbin/newfs_apfs/newfs_apfs.c`).
- Making every driver commit on a macOS-formatted or `newfs_apfs` disk preserve what is already there (no volume-damaging write).
- A short, ordered live test script for the user: format, write, unmount, dump, then `fsck_apfs -n` and a mount on the Mac, with every step checked against `apfs_audit.py --macos-lint`.
- `TODO.md` and `documentations/macos-compat-testing.md` updates with the results.

**Out of Scope**
- New unit-test suites beyond what a fix needs (follow-ups stay in `TODO.md`).
- Boot-from-APFS work, case-sensitivity ordering of case variants, recovery of old test disks.
- Reproducing macOS's hidden checks beyond what `fsck_apfs` and the kernel log report.

### User Stories

- As a developer showing the filesystem, I want a file created on NetBSD to appear on macOS, so that the demo works.
- As a developer, I want a second NetBSD session on a disk macOS has mounted to keep both sides' files, so that disks are really shared.
- As a developer, I want the driver to refuse a write it cannot make safe (with a loud log line) rather than write a checkpoint macOS will discard.

### Functional Requirements

- After NetBSD creates and writes files, `fsck_apfs -n` on macOS reports the volume clean (including `apfs_fs_alloc_count` and the other volume counters) and the kernel log has no `wrong object`, `omap_recent_sanity`, `spaceman_sanity_check` or `failed to load checkpoint data` lines.
- NetBSD keeps `apfs_fs_alloc_count`, `apfs_total_blocks_alloced` and `apfs_total_blocks_freed` correct on every commit that allocates or frees blocks.
- Every object id the driver creates follows the spec: virtual object ids (tree nodes, the volume superblock) come from the container's `nx_next_oid`, file-system object ids (inodes, data streams) from `apfs_next_obj_id`, physical oids equal their block address, and no object-map record names an oid at or above `nx_next_oid` (macOS reference: `nx_next_oid` 1042, highest volume object-map oid 1041, `apfs_next_obj_id` 189).
- The newest valid checkpoint on disk always contains every file NetBSD has reported as written.
- The formatter writes counters that match what macOS counts.

### Non-Functional Requirements

- Disks are only read by tooling; the Mac test uses a shadow-file copy so the master image stays unchanged.
- No claim that macOS accepts a disk is made without a macOS result.

# Technical Design

### Current Implementation

#### Evidence: what is proven and what is not

- **Fresh format passes macOS 26 (observed).** `~/Downloads/run-20261228-143157/`: `fsck_apfs -n` checks the container superblock, space manager, free-queue trees, object maps, snapshot metadata, fsroot and extent-ref trees with no error. The kernel log shows `nx_mount ... best xid 1` and `mount-complete`. This is the first container of ours that macOS 26 loads without falling back. The two changes that landed since the last failure are the main free-queue node limit (`apfs_fq_limit_main`, `compute_layout`) and the B-tree table-of-contents sizes. Which one fixed it is not isolated.
- **One volume warning remains (observed).** `fsck_apfs`: `apfs_fs_alloc_count is not valid (expected 5, actual 6)`. The kernel logs `sanity_check_alloced_blocks: fs_alloc_count 6 != count 11` on mount and unmount. Both only warn; the mount succeeds.
- **The driver never maintains the volume block counters (read from code).** `apfs_fs_alloc_count`, `apfs_total_blocks_alloced` and `apfs_total_blocks_freed` appear only as field declarations in `sys/fs/apfs/apfs.h` (lines 187, 204, 205). `apfs_subr.c` has no writer. Every NetBSD commit that allocates or frees blocks leaves them stale, so the warning will grow with use.
- **Object counters are partly maintained (read from code).** `apfs_num_files` is incremented on create (`apfs_subr.c:6992`) and on symlink creation (`:7908`, which should use `apfs_num_symlinks`) and decremented on unlink (`:7659`); `apfs_num_directories` changes on mkdir (`:7525`) and rmdir (`:7628`). No code writes `apfs_num_symlinks`, `apfs_num_other_fsobjects`, `apfs_next_doc_id` or the write generation counter. `apfs_modified_by` and `apfs_last_mod_time` are stamped in `apfs_tx_stage_superblock` (`:6103-6117`).
- **B-tree root info is maintained in insert, split and remove (read from code):** key and node counts change in the insert and split paths (`:3125`, `:3343`, `:3532`, `:3653`), the key count in remove (`:3904`, `:4014`), and the longest key and value are raised by `apfs_btree_info_note`.
- **Success so far:** a NetBSD-formatted case-sensitive disk with a long-named file was shown by macOS after the node-oid fix (`apfs_btree_node_oid`, line 2872 of `apfs_subr.c`). That is a one-session result.
- **Failure not yet explained:** the second NetBSD session after macOS touched the disk. Recorded in `TODO.md` (lines 375-379) from a log that is no longer on disk: macOS rejected XIDs 98 to 90, `omap_recent_sanity_callback` returned 22 for object-map records such as oid 15303 at paddr 0x3bcc, `wrong object - wanted oid 0x3bd1 type 0x4000000b got 0x40000002:0xb`, and later the reaper (`0x80000011`) could not be loaded. Oid 15303 equals 0x3BC7, the size of a block address, not a volume object id (virtual object ids start at 1024 and `nx_next_oid` grows by one per new virtual object; `apfs_next_obj_id` is a separate counter, one per inode).
- **Earlier evidence:** `latest-test-log.txt` (1.8 GB `newfs_apfs` disk, `spaceman_sanity_check:279` on XIDs 1 to 7) was written before the free-queue limit fix. The newest run suggests that failure is fixed, but only the same 2 GB size has been retested.
- No test disk is attached now (only `sda` and `sdb` exist), and the images in `~/apfs-compat` are all pre-write images.

#### Code facts the plan relies on

- `apfs_btree_node_oid` (`apfs_subr.c:2872`) keeps the virtual oid for rewritten nodes of an object-map-mapped tree and uses the block address for physical trees. It is used by the insert (`:3148`) and remove (`:3930`) copy paths.
- Nodes created by splits and root splits in `apfs_btree_insert_record` are recorded in `TODO.md` as getting their block address as oid. That is not checked in this session and is the first audit target.
- New inodes take their oid from `amp->am_sb.apfs_next_obj_id` (`apfs_subr.c:6879`, `7454`, `7798`), which is the correct source for file-system object ids (inodes), a different namespace from the virtual oids of tree nodes.
- `apfs_vfsops.c` `apfs_unmount` and `apfs_flush_superblock` keep block 0 in step; the descriptor ring holds the newest checkpoint.

#### Existing tools to reuse

- `sys/fs/apfs/tools/apfs_audit.py` with `--macos-lint` (14 rules) and the block audit.
- `sys/fs/apfs/tools/apfs_mac_test.sh` (shadow-file attach, `fsck_apfs -n`, read-only mount, log capture, `-f` file check).
- Scratch decoders in `/tmp/junie-session-261217-232009-qmbl/` (`nxs.py`, `smx.py`).

### Key Decisions

- **Find faults by reading the write path, not by waiting for another log.** No disk is attached, so the first stage is a targeted code audit of each object id and each volume field a create writes, checked against the spec and against what macOS wrote on its own disks (`twogiga.img`, `2GIG-fresh-formatted-case-sensitive.img`).
- **Fix the volume counters first, under one rule: all metadata is updated inside the transaction.** The counters are a certain deviation, `fsck_apfs` already reports one, and a file system cannot carry inaccurate data. The driver and the formatter both change, and `apfs_tx_abort` must roll every new field back.
- **Never write what macOS cannot read.** If a transaction would stamp an object id that the volume's rules reject (for example a virtual oid at or above `nx_next_oid`), fail the operation with a `DATA NOT WRITTEN` log line instead of committing it.
- **One live test, many checks.** A single ordered test (format, mount, create several files and a directory, write, delete, unmount) is dumped once and judged by the audit, the lint and the Mac, so each run produces the maximum evidence.
- **Unit tests only where they prove a fix cheaply.** The existing host tests keep running; new ones are added only for the counter arithmetic.

### Proposed Changes

**A. Every piece of metadata a transaction changes is updated inside that transaction** (`apfs_subr.c`: `apfs_tx_alloc_block`, `apfs_free_queue_add`, `apfs_tx_stage_superblock`, `apfs_tx_abort`; `sbin/newfs_apfs/newfs_apfs.c`)
- Block counters: count the volume-owned blocks the transaction allocates and frees (file data, file-tree nodes, extent-ref nodes, volume object-map blocks) in the `apfs_tx_t` state, and apply them to `apfs_total_blocks_alloced`, `apfs_total_blocks_freed` and `apfs_fs_alloc_count` in the volume superblock the same transaction writes. A replaced block counts as one free and one allocation.
- Define from macOS numbers which blocks belong in `apfs_fs_alloc_count`: decode `twogiga.img` and the macOS reference disks, compare with `fsck_apfs` on the fresh image (expected 5, `newfs_apfs` writes 6, the kernel reports 11 including user data), and correct `newfs_apfs` to match.
- Object counters: today `apfs_create_file` and `apfs_create_symlink` both bump `apfs_num_files` (symlinks should bump `apfs_num_symlinks`), mkdir and rmdir adjust `apfs_num_directories`, and unlink decrements `apfs_num_files`. Nothing writes `apfs_num_symlinks`, `apfs_num_other_fsobjects`, `apfs_next_doc_id` or the write generation counter. Give each field its owner (create, symlink, mkdir, unlink, rmdir, rename) and update it in the same transaction.
- Parent directory and inode records: confirm every create, unlink, mkdir, rmdir and rename rewrites the parent `nchildren` and times and the child link count in the same transaction (`apfs_create_file` already rewrites the parent).
- B-tree root info: `bt_key_count`, `bt_node_count` and the longest key and value are updated in the insert, split and remove paths; check that removes that free or merge nodes lower `bt_node_count`.
- Container fields: `nx_next_oid`, `nx_next_xid` and the space manager counts change in the commit; confirm each is staged before the checkpoint is written.
- All of these live in the in-memory volume and container superblocks so that `apfs_tx_abort` restores them (it restores some today; extend it to every new field).
- Add an `apfs_audit.py` check (`VOL-COUNTERS`) that recomputes the file, directory, symlink and block counts from the trees and bitmaps and compares them with the superblock, so a stale counter is reported on the next dump.

**B. Audit the object ids the driver creates** (`sys/fs/apfs/apfs_subr.c`)
- Read the split and root-split branches of `apfs_btree_insert_record` and the parent-propagation paths of insert and remove. For each node created or replaced in an object-map-mapped tree (the file tree, extent-ref tree, snapshot tree), record which oid goes into the header and into the object-map record.
- Rule to enforce: a node of a virtual tree has a virtual oid that comes from `nx_next_oid` (incremented and persisted in the container superblock, rolled back by `apfs_tx_abort`), not a block address. A node of the object-map tree has `oid == paddr`.
- If the split paths use the block address, change them to allocate a virtual oid from `nx_next_oid`, record the object-map mapping at the commit XID, and update the parent's child pointer with the virtual oid (the parent already stores child oids for virtual trees).
- Check the same rule for extent records, data-stream ids and any other object the create or write path adds.


**C. Guard against writing unreadable checkpoints** (`apfs_subr.c`)
- Before `apfs_tx_commit` publishes the checkpoint, run a cheap self-check on the transaction: each new virtual oid is below `nx_next_oid`, every mapping recorded in the object map points at a block the transaction wrote, and the volume superblock names the object-map root written in this transaction. On failure abort with `apfs: DATA NOT WRITTEN: ...` and return `EIO` (this uses the existing loud-failure convention).

**D. The live test and the tooling** (`sys/fs/apfs/tools/`, `documentations/macos-compat-testing.md`)
- A numbered NetBSD-then-Mac run sheet: format with `newfs_apfs -s -v NAME`, dump (stage A), mount read-write, create 3 files with long names and one directory, write data, delete one file, unmount, dump (stage B), `apfs_audit.py --macos-lint` and the block audit on both dumps, then `apfs_mac_test.sh -f <names> -n run` on the stage B copy, then a second NetBSD session on the shadow copy (or on the disk after a Mac mount) creating more files, dump again (stage C).
- Add a counter check to `apfs_audit.py` (`VOL-COUNTERS`: recompute volume-owned blocks and compare with `apfs_fs_alloc_count`) so the next dump reports it immediately.

**E. Record results**
- Update `TODO.md` (tick the fresh-image run, add the counters fix and the split-oid result) and the Mac-run section of `documentations/macos-compat-testing.md`.

### Architecture Diagram

```mermaid
graph LR
  C[create/write VOP] --> T[apfs_tx_*]
  T --> I[oid allocation: nx_next_oid or paddr]
  T --> S[apfs_tx_stage_superblock: counters]
  I --> G[commit self-check]
  S --> G
  G -->|ok| K[checkpoint in ring]
  G -->|fail| X[abort + DATA NOT WRITTEN]
  K --> D[dump]
  D --> A[apfs_audit: lint, blocks, VOL-COUNTERS]
  D --> M[Mac: fsck_apfs -n, mount, log]
```

### Risks

- **The split-oid suspicion may be wrong.** The old log is gone, and oid 15303 could have another source. Mitigation: Step 2 is read-only and reports what the code does before anything changes; the live test decides.
- **Changing oid allocation in splits touches live metadata paths.** Mitigation: keep the change small, apply it to every split path in one commit (no mixed schemes), run the audit self-test and the existing host tests, and add the commit self-check so a mistake fails loudly instead of writing a bad checkpoint.
- **The counter formula is inferred.** macOS counts blocks its own way (the kernel says 11, `fsck_apfs` says 5, we write 6). Mitigation: derive it from macOS-written disks and treat `fsck_apfs` as the authority.
- **No kernel here.** Nothing can be built or booted in this environment, so every conclusion is labelled until the user's run confirms it.
- **More than one fault.** `fsck_apfs` stops at the first error. Mitigation: each live run is judged with all tools, and the next fault goes at the top of the next iteration.

### Alternatives Considered

- Wait for a new failing disk before touching the code. Rejected: the user needs progress now and the counter defect is certain.
- Revert the case-sensitive work. Rejected: the fresh-image run and the earlier long-name success show directory records are accepted.

# Testing

### Validation Approach

No kernel can be built or run here, and macOS is not available. Validation is offline checks plus the user's Mac runs.
- Syntax check of `apfs_subr.c`, `apfs_vnops.c` and `newfs_apfs.c` with the NetBSD cross compiler (`-fsyntax-only -Wall`, stub headers).
- `apfs_audit.py --selftest`, the existing host tests (`run_t_names.sh`, `run_t_btree_node.sh`, `run_t_omap_prune.sh`, `run_t_spaceman_fq.sh`) and the formatter ATF stand-in must keep passing.
- A fresh `newfs_apfs` image of 1, 2 and 15 GB must pass `--macos-lint`, the block audit and the new `VOL-COUNTERS` check.
- The live run sheet is the end-to-end check; the user runs it and sends the dumps and logs.

### Key Scenarios

- Fresh image: `fsck_apfs -n` clean with no `apfs_fs_alloc_count` warning.
- After NetBSD creates files: dump passes lint, audit and `VOL-COUNTERS`; macOS shows all names; no `wrong object` or `omap_recent_sanity` line.
- Second NetBSD session after a macOS mount: files from both sessions and from macOS are visible on macOS afterwards.

### Edge Cases

- A transaction that splits a file-tree leaf (many files in one directory) and one that splits the root.
- Delete followed by create in one session (counters go down then up).
- A transaction that aborts: every counter, `apfs_next_obj_id`, `apfs_next_doc_id` and the object counts roll back.
- Symlink create and unlink (counted as symlinks, not files), directory create and remove, and a rename across directories.
- Both volume kinds (case-sensitive and not) and two container sizes.

### Test Changes

- Only a small host test for the counter arithmetic and the new `VOL-COUNTERS` audit fixture are added. Further tests stay in `TODO.md`.

# Delivery Steps

### ✓ Step 1: Update every volume and container counter inside the transaction (counters first)
All block and object counters in the volume and container superblocks are changed by the transaction that changes the data, are rolled back on abort, and a fresh `newfs_apfs` volume passes `fsck_apfs` without the allocation warning.

- Derive which blocks count toward `apfs_fs_alloc_count` from the macOS reference disks (`~/Downloads/twogiga.img`) and the fresh-image `fsck_apfs` result (expected 5, we write 6); fix `sbin/newfs_apfs/newfs_apfs.c` accordingly.
- Add per-transaction counters for volume-owned blocks allocated and freed to `apfs_tx_t` (`apfs.h`), counted in `apfs_tx_alloc_block`, `apfs_free_queue_add` and the node free helpers; apply them to `apfs_total_blocks_alloced`, `apfs_total_blocks_freed` and `apfs_fs_alloc_count` in `apfs_tx_stage_superblock`.
- Fix the object counters: symlinks use `apfs_num_symlinks`, other object types use `apfs_num_other_fsobjects`, `apfs_next_doc_id` and the write generation counter advance where they are due, and unlink, rmdir and rename keep every count consistent.
- Extend `apfs_tx_abort` to restore every new field, and check that parent-directory `nchildren`, link counts and B-tree root counts change in the same transaction as the record they describe.
- Add `VOL-COUNTERS` (recompute file, directory, symlink and block counts from the trees and bitmaps) and a self-test fixture to `sys/fs/apfs/tools/apfs_audit.py`; add a small host test of the counter arithmetic (create, write, delete, symlink, abort).
- Run the cross-compiler syntax check, `apfs_audit.py --selftest`, the existing host tests and the formatter ATF stand-in; check every return value as `AGENTS.md` requires.

### ✓ Step 2: Audit the object ids the write path creates (the file disappearance hunt)
A written list says, for every object a create, write, unlink and split can add, which oid it gets, with each deviation from the spec marked.

- Read the split and root-split branches of `apfs_btree_insert_record` and the parent-propagation code of insert and remove in `sys/fs/apfs/apfs_subr.c`; note the header oid and the object-map record for every node they create.
- Check extent, data-stream, inode and directory-record creation (`apfs_create_file`, `apfs_extent_replace`, mkdir, symlink) against `apfs_next_obj_id` and the spec.
- Decode a macOS-written reference (`~/Downloads/twogiga.img`, the macOS-formatted 2 GB disk) to see what virtual oids and object-map records a macOS volume with a few files holds.
- Write the findings into `TODO.md` as a short table: object, oid source, correct or deviation.

### ✓ Step 3: Fix oid allocation for nodes created by splits
Every object the driver creates in a virtual tree has a virtual oid from `nx_next_oid`, and every node of the object-map tree has `oid == paddr`.

- In `apfs_btree_insert_record`, replace block-address oids on split and root-split nodes of object-map-mapped trees with oids from `nx_next_oid`, persisted in the container superblock and rolled back by `apfs_tx_abort`.
- Apply the same rule to every other path the Step 2 audit flags, in one change so there is only one naming scheme.
- Record each new object in the volume object map at the commit XID with `apfs_omap_update`, and make the parent's child pointer carry the virtual oid.
- Run the cross-compiler syntax check, `apfs_audit.py --selftest` and the existing host tests; if Step 2 finds no deviation, record that and skip the code change.

### ✓ Step 4: Make the commit refuse to publish an unreadable checkpoint
A transaction whose objects would fail macOS's checks aborts with a loud log line instead of writing a checkpoint macOS discards.

- Add a self-check before the checkpoint write in `apfs_tx_commit`: each new virtual oid is below `nx_next_oid`, each object-map record points at a block this transaction wrote, and the volume superblock names the object-map root written in this transaction.
- Also compare the block and object counters with the transaction's own allocated, freed and created counts, so a counter that was not updated in this transaction fails the commit.
- On failure log `apfs: DATA NOT WRITTEN: ...` with the XID and the failing rule, abort the transaction and return `EIO`.
- Keep success paths silent. Check every return value as `AGENTS.md` requires.
- Run the cross-compiler syntax check and the host tests.

### ✓ Step 5: Write the live test run sheet and hand it over
The user has one ordered test that produces every dump and log needed to confirm that NetBSD-created files survive on macOS, in several sessions.

- Update `documentations/macos-compat-testing.md` with the run sheet: format with `newfs_apfs -s -v NAME`, dump A; mount read-write, create several long-named files and a directory, write data, delete one file, unmount, dump B; audit and lint on both dumps; `apfs_mac_test.sh -f <names> -n run` on dump B; second NetBSD session after a macOS mount, dump C.
- Say what to send back: the dumps (or their `sha256`), `fsck.txt`, `apfs-log-*.txt`, `summary.txt` and the NetBSD kernel log.
- Update `TODO.md`: tick the fresh-image result of `run-20261228-143157`, list the split-oid and counter changes as unverified until the run, and keep the open items short.
- State in the summary that nothing was built or run in a kernel and that the Mac run decides.