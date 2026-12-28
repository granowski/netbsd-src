# macOS compatibility test protocol

This page is the repeatable procedure for finding out why macOS rejects an
APFS disk that NetBSD formatted (`newfs_apfs`) or wrote to (kernel driver).
It exists because a macOS log was once analysed against the wrong disk. The
rule is: **every macOS log is stored next to the image it was made from, with
the container XID written down.**

No claim that macOS accepts a disk may be made without a macOS result
(`fsck_apfs -n` plus the `apfs` kernel log). Results from `apfs_audit.py`
(including `--macos-lint`) are a model of macOS's rules and are labelled so.

## Stages

Test three images. The first one that macOS rejects names the faulty
component.

| Stage | How the image is made | Container XID | What it tests |
|-------|-----------------------|---------------|---------------|
| A | `newfs_apfs` on a fresh disk. Never mounted by NetBSD. | 1 | The formatter alone. |
| B | Stage A, then a NetBSD read-write mount and unmount with no file created. | 3 | The formatter plus the driver's first commits (`apfs_spaceman_tx_update`, `apfs_tx_commit`). |
| C | Stage B, then one file created and written, then unmount. | 4 or higher | File records and name handling (`apfs_drec_key_build`, `apfs_name_hash`). |

If A fails, the formatter (`sbin/newfs_apfs/newfs_apfs.c`) is at fault. If A
passes and B fails, the first driver commit is at fault. If B passes and C
fails, look at the file records and the name helpers.

## Reference image: stage B, taken 2026-12-22

- Source: `/dev/sdc2` (GPT partition 2, type Apple APFS, 15,522,553,856 bytes,
  3,789,686 blocks of 4096 bytes).
- History on the disk: XID 1 written by `newfs_apfs`, XIDs 2 and 3 are kernel
  driver commits. The disk was **never mounted by macOS** (the checkpoint ring
  holds only XIDs 1 to 3).
- Image: `~/apfs-compat/sdc2-xid3-stageB.img` (outside the repository, mode
  read-only).
- SHA-256: `71e4906050fcfdab82ae7b40067c1ea5ac77716ecb401e25933cc9e797c61750`
  (also in `~/apfs-compat/sdc2-xid3-stageB.img.sha256`).
- The image holds the **first 1 GiB** of the partition. The rest of the file is
  a hole (reads as zeros) so the file has the full partition size. All
  checkpoint, space manager, object map and tree blocks are inside the first
  1 GiB. The first 1 GiB of the image and of the device have the same SHA-256
  (`f5b61e9a92820f42b14a5fa6b2a712986277068186797d5a763b1b26ffd0931b`).
  `apfs_audit.py` on the image reports every block accounted for, the same as
  on the device. A full 15.5 GB copy did not fit on the host disk.
- Layout note: this image is the partition only, not the whole disk. A bare
  partition image usually will not attach on macOS, because there is no GPT.
  For the Mac run, dump the **whole disk** (`/dev/sdc`) as shown below. The
  partition image is for offline analysis here.

## NetBSD side: make an image

Do this right after the NetBSD unmount, before macOS ever sees the disk.

```sh
# 1. unmount, then note the container XID of the newest checkpoint
umount /mnt
python3 sys/fs/apfs/tools/apfs_audit.py /dev/rsdXd   # prints "checkpoint: xid N"

# 2. dump the whole disk (the Mac needs the GPT)
dd if=/dev/rsdX of=stageB-disk.img bs=1m conv=noerror,sync
sha256 stageB-disk.img > stageB-disk.img.sha256     # sha256sum on Linux
chmod a-w stageB-disk.img

# 3. record the XID in the file name or a note next to the image
echo "container xid: N, stage: B" > stageB-disk.img.txt
```

On a Linux host with read access (`sudo setfacl -m u:$USER:r /dev/sdX`) the
same dump works with `dd ... bs=1M status=progress`. If the host disk is too
small for the whole device, dump the first 1 GiB of the whole disk and extend
the file with `truncate -s <disk size>`. Check that the audit of the dump gives
the same answer as the audit of the device.

Never mount the master image. Only copies of it are mounted.

## Mac side: run the test

Copy the image, its `.sha256` file and `.txt` note to the Mac. Copy
`sys/fs/apfs/tools/apfs_mac_test.sh` too. Then:

```sh
chmod +x apfs_mac_test.sh
./apfs_mac_test.sh run stageB-disk.img
```

`run` does this, on a copy of the image:

1. Verifies the SHA-256 if a `.sha256` file sits next to the image.
2. Attaches the copy with `-nomount` and a **shadow file**, so every macOS
   write goes to the shadow file and the master never changes.
3. Runs `fsck_apfs -n` (read-only check).
4. Mounts each volume read-only, lists it, unmounts it.
5. Collects the macOS `apfs` kernel log for the run.
6. Detaches and builds a `.tar.gz` of the results under `~/apfs-test/run-<time>/`.

Useful options: `-f NAME` (report whether a named file is visible), `-c` (case
check), `-w` (read-write mount, writes still go to the shadow file), `-k`
(keep the working copy).

To follow the log live, in a second terminal:

```sh
log stream --info --debug --predicate 'sender == "apfs"'
```

If attaching fails on your macOS version, send `hdiutil-attach.txt` and
`diskutil-apfs-list.txt` from the run directory.

## What to send back

For each image, one folder containing:

| File | Why |
|------|-----|
| the image's name, its SHA-256 and the container XID | pairs the log with the disk |
| `summary.txt` | what the script found |
| `fsck.txt` | `fsck_apfs -n` output, exactly as printed |
| `apfs-log-*.txt` and `apfs-show-*.txt` | the macOS `apfs` kernel log for the run |
| the `.tar.gz` that `run` builds | everything above in one file |

Keep the image itself (or at least its first 1 GiB) so the log can be checked
against the disk. Do not send a log without the image name and XID.

## What each result means

Signs in the `apfs` log to look for:

- `spaceman_sanity_check` or `failed to load checkpoint data of type
  0x80000005`: macOS rejected the space manager object in a checkpoint.
- `failed to load checkpoint data of type 0x80000011`: the reaper.
- `unexpected checkpoint map entry address`: checkpoint map entries are not in
  data-ring order.
- `reloading after unclean unmount, checkpoint xid N, superblock xid M` with
  N lower than M: macOS fell back to an older checkpoint, so it rejected the
  newer ones.
- `apfs_keybag_init: failed to initialize volume keybag, err = 2` is a
  macOS volume without a keybag. It is not an on-disk fault.

## Past evidence (do not reuse)

`Junk2.txt.rtf` (2026-12-22) reported `spaceman_sanity_check:279` for XIDs 885
and 886 of a 131072-block container. It does not match the `sdc2` disk above
(3,789,686 blocks, XIDs 1 to 3), so no fix is made from it. The stage A, B and
C runs replace it.

## Offline model

`sys/fs/apfs/tools/apfs_audit.py` checks block accounting. Add `--macos-lint`
to also check the space manager and checkpoint rules macOS applies. Each rule
prints `pass` or `FAIL`:

```sh
python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint [--xid N] IMAGE
```

| Rule | What it checks |
|------|----------------|
| `SM-OBJECT` | space manager header: type 0x80000005, oid, `o_xid` equals the checkpoint XID, checksum |
| `SM-GEOMETRY` | block, chunk and chunk-info counts match the container size |
| `SM-CHUNKS` | chunk records: count, address, size, free count, XID, bitmap address |
| `SM-FREE` | device free count equals the sum of chunk free counts |
| `SM-POOL` | internal pool geometry and bitmap ring state |
| `SM-FQ` | free queue count, tree present in the checkpoint map, oldest XID, node limit |
| `SM-FQ-TREES` | slots 0 and 1 have free-queue trees (every macOS checkpoint seen does; an empty queue was never seen) |
| `CP-ORDER` | checkpoint map entry k is data ring slot `nx_xp_data_index + k` |
| `CP-COVER` | map covers exactly `nx_xp_data_len` blocks; ring indexes agree |
| `CP-EPH` | each ephemeral object: checksum, `o_xid` equals the checkpoint XID, oid and type match the map |
| `CP-REQUIRED` | space manager and reaper are in the checkpoint map |

These rules are a **model**, inferred from macOS log messages and from
macOS-written checkpoints. `fsck_apfs -n` on a Mac stays the final authority.

### Calibration (2026-12-22)

- Silent (all 11 rules pass) on the 35 macOS-written checkpoints XID 27 to 61
  of `apfs-disk.img`, on `sdc.img` (macOS, XID 258) and on `sdd-master.img` at
  XID 670.
- Silent on `2gig.img` at XID 98 (NetBSD-written, macOS later accepted it).
- Flags `CP-ORDER` and `CP-EPH` on `sdd-master.img` XIDs 671 and 672, the two
  checkpoints macOS rejected with `unexpected checkpoint map entry address`.
- `SM-FQ-TREES` and the XID 1 versus XID 3 difference are in the next section.

### Stage A versus stage B (model result)

| Image | XID | Lint |
|-------|-----|------|
| `newfs_apfs` 1 GB, 2 GB, 15 GB (stage A) | 1 | all 11 rules pass |
| `sdc2` stage B | 1 | all 11 rules pass |
| `sdc2` stage B | 2 and 3 | `SM-FQ-TREES` fails: slot 0 has tree oid 0 |

At XID 1 both free queues hold trees 1027 (node limit 1) and 1029 (node limit
512), as on every macOS checkpoint. After the driver's first commits, slot 0
holds tree oid 0 and limit 0. This is a model result only, until a Mac
confirms it.

## Field-by-field comparison (2026-12-22)

Each finding is marked **proven** (a macOS result decided it), **observed**
(seen on macOS-written disks, no macOS verdict) or **model** (a guess from
the lint).

### Stage A (`newfs_apfs`, XID 1) against macOS (`apfs-disk.img`, XID 27)

- Reaper block (oid 1025): identical except the object XID and address.
  Observed.
- Space manager: same geometry fields, same `sm_ip_*` layout, ring of 16
  bitmap copies, versions and `struct_size`. All 11 lint rules pass at 1, 2
  and 15 GB. Observed.
- Free-queue trees (oids 1027 and 1029): same object type
  (`0x80000002`, subtype `0x9`) and node limits. macOS's carry 30 or more
  pending entries, the formatter's carry none. That is the only difference,
  and it is expected at XID 1. Observed.
- Whether macOS accepts stage A is **not yet known**. No macOS result for a
  `newfs_apfs` disk exists.

### Stage B (after the driver's first commits, XIDs 2 and 3) against stage A and macOS

- Slot 0 (pool queue): stage A and every macOS checkpoint hold tree oid
  1027 and node limit 1. At XID 2 and 3 the driver writes tree oid 0, count 0,
  node limit 0. Observed.
- Slot 1 (main queue): the tree oid changes every commit (1030, then 1031)
  and holds the 15 and 9 frees of that commit; macOS keeps a long-lived
  queue of 300 to 700 entries with oldest XID about 30 commits back.
  Observed.
- Cause in the code (before the fix): `apfs_spaceman_tx_update` reaps every
  queue older than the committing XID (so slot 0 empties at once), then
  zeroed all three slots and wrote a tree only for slot 1, and only when
  frees were pending. Only slot 1's node limit was carried forward.
- Fix (2026-12-22, not yet run in a kernel): `apfs_sm_fq_slots_set` and
  `apfs_fq_write_tree` in `sys/fs/apfs/apfs_subr.c`. Every commit now writes
  a tree for slot 0 (node limit 1) and slot 1 (node limit 512), empty or
  not, and carries each limit forward. Host test:
  `tests/fs/apfs/run_t_spaceman_fq.sh` (24 checks; 13 fail against the old
  logic, 0 against the fix). A disk written by the old driver heals at its
  next commit.
- Free count drops by 10 and the pool ring head and tail move (3 and 1):
  normal commit bookkeeping, passes every lint rule. Observed.

### What is proven and what is not

- **Proven** by a macOS result (earlier runs): checkpoint-map entries must be
  in data-ring order, and copied ephemeral objects must carry the checkpoint
  XID. Both are fixed in `apfs_tx_commit` and
  `apfs_tx_stage_ephemerals`.
- **Observed, not proven**: macOS keeps two free-queue trees; macOS delays
  frees by about 30 commits. Whether `spaceman_sanity_check` rejects a
  tree-less queue is unknown. The failing log (`Junk2.txt.rtf`) is for a
  different disk, so it cannot decide this.
- **Model only**: `SM-FQ-TREES`.

## Retest checklist (after the free-queue tree fix)

1. Rebuild the kernel from the current tree and `newfs_apfs` (`sbin/newfs_apfs`).
2. **Stage A.** Format a fresh disk with `newfs_apfs`. Do not mount it on
   NetBSD. Dump the whole disk, record the XID (1) and SHA-256, and run
   `python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint` on the dump.
3. **Stage B.** Format a second fresh disk, mount it read-write on NetBSD,
   unmount without creating a file, dump it. XID is 3 or higher. The lint
   must now pass `SM-FQ-TREES` (it failed on the old driver).
4. **Stage C.** Repeat stage B, creating and writing one file (for example
   `echo x > c.txt`) before the unmount. Dump it.
5. Copy each dump, its `.sha256` and its XID note to the Mac and run
   `./apfs_mac_test.sh -f c.txt run <dump>` once per stage.
6. Send back, per stage: the image name, SHA-256 and XID, `summary.txt`,
   `fsck.txt` (the `fsck_apfs -n` output) and the `apfs-log-*.txt` and
   `apfs-show-*.txt` files, or the `.tar.gz` that `run` builds. Keep the
   dumps so logs and disks stay paired.
7. Do not mount any dump read-write on the Mac outside the shadow-file run.

What a result tells us: stage A fails, the formatter is at fault. A passes
and B fails, the first driver commit is at fault (check that the log no
longer mentions `spaceman_sanity_check` or `0x80000005`). B passes and C
fails, go to the fallback below.

## Fallback: bisecting the name handling (`f120a9ce0da`)

Only needed if stage C fails and the macOS log or `fsck_apfs -n` names a
directory record, a name hash or a B-tree key (and not the space manager or a
checkpoint object).

1. Check the directory record offline first. `apfs_audit.py` already
   recomputes every directory hash and prints `directory record hash(es)
   checked`; a mismatch is reported as a problem. A name the audit passes was
   built with the same hash macOS stores.
2. Compare the keys: dump the stage C file's directory record key
   (`apfs_drec_key_build` output, 12 byte header then the name and a NUL) with
   one macOS wrote for the same name on a disk of the same volume kind. The
   word at offset 8 is `(hash << 10) | (name length + 1)`.
3. If the keys match, build a kernel with the case-sensitive commit
   reverted and repeat stage C:

   ```sh
   git revert --no-commit f120a9ce0da   # or check out its parent's sys/fs/apfs
   # rebuild the kernel, format a fresh disk with the pre-f120a9ce0da newfs_apfs
   ```

   The commit also changes `newfs_apfs` and the audit tools. For a driver-only
   test, revert just `sys/fs/apfs/apfs_subr.c`, `apfs_vnops.c`, `apfs_vfsops.c`
   and `apfs.h`, and keep the formatter.
4. If the reverted kernel passes and the current one fails, the fault is in
   the key builder, the hash or the comparison (`apfs_drec_key_build`,
   `apfs_name_hash`, `apfs_key_compare`).

Open unknowns kept in `TODO.md`: the macOS ordering of equal-hash names,
non-ASCII hashing, and what the incompatible flag `0x8` means.

## Remaining unknowns (also in `TODO.md`)

- Whether macOS needs a free-queue tree for an empty queue (model rule
  `SM-FQ-TREES`, observed only on queues with pending entries).
- Whether macOS accepts the driver reaping the pool queue at once, where macOS
  keeps its pool frees for about 30 commits.
- Whether macOS accepts `newfs_apfs` output (stage A); no Mac has loaded one.
- The hidden rule behind `spaceman_sanity_check:279` in the old log, which is
  for a disk we do not have.

## Result of the first Mac run (2026-12-23, macOS 12.7.6): proven

Images: `2GIG-netbsd-formatted-no-mount.img` (stage A, XID 1),
`2GIG-netbsd-mounted-no-file-create-and-unmounted.img` (stage B; SHA-256 equal
to stage A, so the NetBSD mount wrote no commit when nothing was created) and
`2GIG-netbsd-mounted-file-created-and-unmounted.img` (stage C, XIDs 2 and 3).

**`fsck_apfs -n` rejected every checkpoint of all three, including stage A.**
The container never loaded (`diskutil apfs list` shows "Container ERROR
-69808" and "No Volumes"). The error is the same at every XID:

```
error: btn: oid (1975), xid (1), type (0x40000002), subtype (0xb), flags (0x7) level (0)
error: btn: invalid btn_table_space (0, 64), given btn_flags (0x7)
warning: checkpoint 1 (xid 1) failed consistency check
```

XID 2 and 3 (driver commits) fail the same way with table lengths 8 and 12.
So the fault is **not** the case-sensitive work, the space manager or the
first driver commit; the formatter itself is rejected, and so are the driver's
nodes.

Cause, decoded from a macOS-formatted disk (`2GIG-fresh-formatted-case-sensitive.img`,
XID 277) and `sdd-master.img` XID 670: macOS reserves the table of contents
of a B-tree node for a **full** node, however few records it holds.

| Node | Records | macOS table | `newfs_apfs` before | driver before |
|---|---|---|---|---|
| object map (16 + 16 byte) | fixed | 448 bytes (112 entries) | 64 | 4 per record |
| free queue (16 + 8 byte) | fixed | 576 bytes (144 entries) | 64 | 4 per record |
| file tree and others | variable | multiple of 64, at least 64 | 64 | 8 per record |

The fixed-size value equals (node size - 56) / (key + value + 4) entries of 4
bytes, which gives 448 and 576 for 4096-byte nodes (158 object-map nodes and
the free-queue nodes all match; the variable-size rule is observed only).

Fix: `build_node` in `sbin/newfs_apfs/newfs_apfs.c` and
`apfs_btree_table_len` (used by `apfs_btree_write_node_entries`) in
`sys/fs/apfs/apfs_subr.c`. A node that is full gives the room back to its
records. Host test: `tests/fs/apfs/run_t_btree_node.sh` (369 checks, 125 fail
against the old exact-size logic). Lint rule: `BTN-TABLE` in
`apfs_audit.py --macos-lint` is silent on the macOS-formatted disk and on
macOS's own XID 670, fails on the three NetBSD images, and passes on fresh
`newfs_apfs` images of 1, 2 and 15 GB and a case-sensitive 2 GB one.

`fsck_apfs` stops at the first bad node of a checkpoint, so other defects
behind it may still exist. Repeat stages A, B and C with the fixed build.

### What the Mac run did not show

- Runs 1 to 3 of `apfs_mac_test.sh` listed and mounted the Mac's own volume
  `disk2s1` (hence `apfs-disk.img` in `ls-disk2s1.txt`), because the script
  did not recognise the unloadable "Container ERROR" heading. Only their
  `fsck.txt` is evidence about the NetBSD images. Fixed in the script.
- Run 4 (a macOS-written disk, XID 277) is a calibration of the audit tool:
  `fsck_apfs` warns about over-allocation at blocks 2005 and 2021 to 2022,
  which is exactly the audit's three LEAK blocks. It also reports under-
  allocation at blocks 2000 (an older volume superblock, oid 1083 XID 240) and
  3300, which the audit does not flag: it does not walk the snapshot metadata
  tree or snapshot extents. So macOS's own writer leaves over-allocated
  blocks, and the audit has a gap for snapshots.

## Second Mac run (2026-12-23): Disk Utility shows "AppleAPFSMedia" and "APFS Physical Store"

Screenshots: `~/Downloads/weird-disk-macos/`. After the B-tree table fix, a
2 GB disk formatted by `newfs_apfs` still does not mount. Disk Utility lists:

- `APFS Physical Store disk3s1` (1.98 GB, "USB External APFS Physical Store",
  not mounted): macOS read the GPT and recognised partition 1 as APFS.
- `AppleAPFSMedia disk5` ("Uninitialized", "Partition Map: Not Supported",
  child count 0): the disk macOS synthesises for the container. It exists, but
  the container behind it has no volumes. `diskutil apfs list` shows the same
  thing as "Container ERROR -69808".
- "Could not mount disk3s1 ... error -119930868" is Disk Utility trying to
  mount the physical store itself.

So the weird objects are not a second fault. They are what macOS shows when
the GPT and the APFS partition type are accepted and the container fails to
load. This is observed, not proven by a macOS log; the log or `fsck_apfs -n`
output is still needed.

State of the disk (`/dev/sdc`, read offline, copy saved as
`~/apfs-compat/sdc-2g-xid3-stageC.img`, SHA-256 in the `.sha256` next to it):
one partition (GPT entry 1, sectors 40 to 3862487, no EFI partition), a
container at XID 3 (format, mount with a file create), never mounted by macOS.

Offline results (model, not macOS's verdict):

- `apfs_audit.py --macos-lint`: 12 of 12 rules pass, including `BTN-TABLE`.
  Every block is accounted for. So this build contains the table fix, and
  macOS still rejects the container: there is another fault behind the first.
- Node check: for all 7 nodes of the checkpoint (two free queues, two object
  maps, file tree root, extent-reference tree, snapshot tree) the table, keys,
  free space and values add up to the node size, free-space offset equals the
  end of the keys, both free lists are empty (`0xffff`), and the `btree_info_t`
  fields match the macOS-formatted 2 GB disk.
- Field diff against the macOS-formatted 2 GB disk
  (`2GIG-fresh-formatted-case-sensitive.img`): container superblock, object map,
  volume superblock, reaper and space manager differ only in UUIDs, XIDs, oids,
  counters and the case flag. The differences that are not just state:
  - container superblock offset 984 (macOS 0x1451, here 0), not in the spec;
  - volume superblock offsets 1056 and 1064 hold the commit XID here, macOS
    keeps other values, not in the spec;
  - volume counters (`apfs_fs_alloc_count`, blocks allocated and freed,
    `apfs_num_directories` 0 against 15) are not maintained;
  - reaper: no reap list entries and `nr_xid` 0 (macOS 4);
  - space manager `sm_fq[0]` is empty but has a tree (macOS had 46 entries; an
    empty queue is never seen on a macOS disk).
- Leftovers from an earlier macOS format of the same USB disk: the checkpoint
  data ring (blocks 25 to 1909) still holds checksum-valid macOS objects up to
  XID 318 outside the live range. The descriptor ring is clean (XIDs 1 to 3,
  other slots zero). Nothing references the leftovers; whether macOS cares is
  unknown. Test it by formatting a zeroed image as well as a reused disk.

Next test (yours): run the saved image through the Mac script, which attaches
a copy with a shadow file and keeps the master unchanged:

```
./apfs_mac_test.sh -n run sdc-2g-xid3-stageC.img     # fsck_apfs -n only, no mount
./apfs_mac_test.sh -f hello.txt run sdc-2g-xid3-stageC.img
```

Send `fsck.txt`, `apfs-log-*.txt` and `summary.txt`. `fsck_apfs -n` stops at
the first bad object, so its first error names the next thing to fix.

## Third Mac run (2026-12-23): the container loads, `fsck_apfs` finds two volume faults

Evidence: `~/Downloads/run-20261223-122649/` (`fsck.txt`, `summary.txt`,
`diskutil-apfs-list.txt`), macOS 12.7.6, image `sdc-2g-xid3-stageC.img`
(SHA-256 verified), attached with a shadow file.

### Proven by macOS's output

- The container now loads. `fsck_apfs -n` passes the container superblock
  (checkpoint XID 3), the space manager, the free queue trees, the container
  object map, the volume superblock (it reports "formatted by newfs_apfs
  (NetBSD) and last modified by NetBSD apfs"), the volume object map and the
  snapshot metadata. The B-tree table-of-contents fix removed the earlier
  rejection of the whole container.
- Two faults remain, both in the volume, both after the driver's commits:
  1. `fsroot tree is invalid`: `btn: oid (1028), xid (3) ... invalid
     btn_btree.bt_longest_key (expected 25, actual 24)`.
  2. `underallocation detected on Main device: (0x7b8+1)` and `(0x7bb+1)`,
     bitmap address 0x78b. These are blocks 1976 and 1979.

### Cause (decoded from the image; the Mac names the blocks, the decode names the records)

1. The file tree root says its longest key is 24 bytes (set by `newfs_apfs`
   for `private-dir`). The driver added `nerdrope.txt` (a 25 byte directory
   key) and never raised `bt_longest_key` (or `bt_longest_val`: the tree holds
   a 160 byte inode value and records 116). The spec defines both as the
   longest ever stored.
2. The volume and container object maps still hold the records of the first
   version of each object: oid 1026 at XID 1 maps to block 1976 (old volume
   superblock) and oid 1028 at XID 1 maps to block 1979 (old file tree root).
   The driver queues every replaced version for freeing, and the space manager
   released these two blocks at the XID 3 commit, so the records point at free
   blocks. macOS counts an object map record as a reference. It keeps one
   record per object when there are no snapshots. The driver never removed the
   older ones.

### Fixes (compile-checked, host-tested, not run in a kernel or on a Mac)

- `apfs_btree_info_note` raises the root's longest key and value on every
  insert path of `apfs_btree_insert_record` and in
  `apfs_btree_root_adjust_key`. (It also corrects a 32-bit update of the
  64-bit `bt_key_count` in the physical-tree parent path.)
- `apfs_omap_prune_old` (called from `apfs_omap_update` when the object map
  has no snapshots) removes the records of older XIDs of the object whose
  record it just inserted. An omap with snapshots is left alone.
- Host test: `tests/fs/apfs/run_t_omap_prune.sh` (25 checks, 16 fail on a copy
  of the driver without the two fixes).
- `apfs_audit.py` has two new problems, `BTN-INFO` and `OMAP-STALE`. On the
  stage C image they report exactly what `fsck_apfs` reported (24 against 25,
  blocks 1976 and 1979). They are silent on `apfs-disk.img`, `2gig.img` and a
  fresh `newfs_apfs` image. On the macOS-formatted case-sensitive disk
  (`2GIG-fresh-formatted-case-sensitive.img`) `OMAP-STALE` reports block 3300,
  one of the two blocks `fsck_apfs` called under-allocated there earlier.

### Not proven

- That these are the last faults. `fsck_apfs` stops at the first bad tree, and
  the space verification only covers what it can walk.
- The saved image cannot show the fixes: it was written by the old driver.
  Rebuild the kernel, format a fresh disk with `newfs_apfs`, mount it on
  NetBSD, create a file, unmount, dump it and run `apfs_mac_test.sh -n run`
  again. Also run `apfs_audit.py` on the dump: it must print no `BTN-INFO` or
  `OMAP-STALE`.


## Reference disks and the main free-queue node limit (2026-12-28)

The user supplied three macOS-formatted disks (`twogiga.img` from modern macOS, `2GIG-fresh-formatted-case-sensitive.img` from an older macOS, `wristband-mac-formatted-initial-mounted.img`, 64,086 blocks) and an older `newfs_apfs` 2 GB image. Both 2 GB macOS disks write `sfq_tree_node_limit` 213 for the main free queue; the wristband disk writes 15; the 14.5 GB disk writes 512. `newfs_apfs` wrote 512 for every size. A byte diff of the space manager shows no other static difference at 2 GB.

| Status | Statement |
|---|---|
| Observed on disk | macOS writes 15, 213 and 512 at 2, 15 and 116 chunks. `newfs_apfs` wrote 512 everywhere. |
| Observed in the log | The macOS kernel rejected `spaceman_sanity_check:279` on a 15 chunk `newfs_apfs` disk (limit 512) and accepted a 116 chunk one (limit 512). |
| Model | The check compares the limit with a value derived from the container size. The formula is a line fitted to two points (`apfs_fq_limit_main`, `compute_layout`, `fq_limit_model`). |
| Not proven | That this is the rule behind line 279. Only a Mac mount of a freshly formatted 2 GB image tells. |

Test image: `~/apfs-compat/2gig-newfs-fqlimit213-fresh.img` (SHA-256 beside it). Run `apfs_mac_test.sh -n run` on it and compare with the earlier 512 result on the same size. See `TODO.md` for the follow-ups.

## Fourth Mac run (2026-12-28, macOS 26.6.2): a fresh `newfs_apfs -s` image is accepted

Evidence: `~/Downloads/run-20261228-143157/` (`fsck.txt`, `apfs-log-disk25s1.txt`, `summary.txt`), image of 1,977,614,336 bytes (2 GB, case-sensitive, XID 1, never mounted by NetBSD).

| Status | Statement |
|---|---|
| Observed on the Mac | `fsck_apfs -n` exits 0. It checks the container superblock, space manager, free-queue trees, object maps, snapshot metadata, fsroot and extent-ref trees without error. The kernel log shows `nx_mount ... best xid 1` and mount-complete; the read-only mount lists an empty volume. |
| Observed on the Mac | One warning: `apfs_fs_alloc_count is not valid (expected 5, actual 6)`. The kernel also logs `sanity_check_alloced_blocks: fs_alloc_count 6 != count 11` (the 11 includes blocks outside the volume's own five). |
| Read from macOS's reference disk | `twogiga.img` (macOS-formatted, XID 30) owns 239 volume blocks and stores `apfs_fs_alloc_count` 238: every volume block except the volume superblock. A fresh volume owns 5. `apfs_num_directories` leaves out the root and private directory. |
| Changed (not yet run on a Mac) | `newfs_apfs` writes 5. The driver keeps `apfs_fs_alloc_count`, `apfs_total_blocks_alloced` and `apfs_total_blocks_freed` inside every commit; `apfs_audit.py` has `VOL-COUNTERS` and `OMAP-OID`. |
| Not shown | NetBSD writing to this disk and macOS reading it back, and a second NetBSD session after macOS touched the disk. The run sheet below produces both. |

## Run sheet: format, write, unmount, dump, check, then a second session

This is one ordered test. Every step has a check; do not skip the dumps, they
are the evidence. Replace `sdX` with the disk's name. Names of the files are
chosen so that the file tree has long keys and enough records for the root leaf
to split.

### On NetBSD (session 1)

1. Format. Use a case-sensitive volume to match the earlier runs.

   ```sh
   newfs_apfs -s -v TESTVOL /dev/rsdX
   ```

2. Dump A, straight after the format (before any mount):

   ```sh
   dd if=/dev/rsdX of=A-disk.img bs=1m conv=noerror,sync
   python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint A-disk.img
   ```

   Expect `RESULT: every block is accounted for` and `LINT RESULT: 0 of 14`.
   `apfs_fs_alloc_count` must be 5.

3. Mount read-write (see `DISK-MOUNTING.md`), then create the files. Watch the
   console or `/var/log/messages` for any line with `DATA NOT WRITTEN`; one means
   the driver refused a write, and the line names the rule. Send that line.

   ```sh
   mount -t apfs -o rw /dev/dkN /mnt
   cd /mnt
   mkdir subdir
   for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45 46 47 48 49 50; do
       echo "session one file $i" > "netbsd-session-one-long-file-name-number-$i.txt"
   done
   echo "data in the subdirectory" > subdir/inner.txt
   ln -s netbsd-session-one-long-file-name-number-1.txt a-symlink
   rm netbsd-session-one-long-file-name-number-7.txt
   sync
   cd /; umount /mnt
   ```

   Fifty long names put more than 4 KB of directory records in one directory,
   which splits the root leaf of the file tree (the code path that used to name
   new nodes after block addresses).

4. Dump B, unmounted and before the Mac sees the disk:

   ```sh
   dd if=/dev/rsdX of=B-disk.img bs=1m conv=noerror,sync
   sha256 A-disk.img B-disk.img > sums.txt
   python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint B-disk.img
   ```

   Expect no `PROBLEM` line. In particular none of `VOL-COUNTERS`, `OMAP-OID`,
   `OMAP-STALE`, `PHYS-OID`, `BTN-INFO`, `BTN-TABLE`, and all 14 lint rules
   pass. Any `PROBLEM` line is a driver fault: send it with the dump.

### On the Mac (read-only evidence first)

5. Copy `A-disk.img`, `B-disk.img`, `sums.txt` and `apfs_mac_test.sh` to the Mac
   and run each on a shadow copy:

   ```sh
   ./apfs_mac_test.sh -n run A-disk.img
   ./apfs_mac_test.sh -f netbsd-session-one-long-file-name-number-1.txt \
       -f netbsd-session-one-long-file-name-number-50.txt -f a-symlink \
       -f subdir -c run B-disk.img
   ```

   Pass means: `fsck_apfs -n` reports no error and no `apfs_fs_alloc_count`
   warning, every `-f` name is FOUND (and
   `netbsd-session-one-long-file-name-number-7.txt` is not), and the `apfs` log
   has none of `wrong object`, `omap_recent_sanity`, `spaceman_sanity_check`,
   `failed to load checkpoint data`, `unexpected checkpoint map entry`.

6. Then the real disk. Plug the disk into the Mac, let it mount, create a file
   there (`echo mac > from-the-mac.txt`), eject it.

### On NetBSD (session 2)

7. Dump C (the disk exactly as the Mac left it), then mount and write more:

   ```sh
   dd if=/dev/rsdX of=C-disk.img bs=1m conv=noerror,sync
   mount -t apfs -o rw /dev/dkN /mnt
   ls /mnt                      # both sessions' files and from-the-mac.txt
   cd /mnt
   for i in 1 2 3 4 5 6 7 8 9 10; do
       echo "session two file $i" > "netbsd-session-two-long-file-name-number-$i.txt"
   done
   sync
   cd /; umount /mnt
   dd if=/dev/rsdX of=D-disk.img bs=1m conv=noerror,sync
   python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint C-disk.img
   python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint D-disk.img
   ```

8. Last, plug the disk into the Mac again. Every file of both NetBSD sessions
   and `from-the-mac.txt` must be listed. Run `apfs_mac_test.sh -n run
   D-disk.img` on a copy of dump D first if you want the `fsck_apfs` verdict.

### What to send back

- `sums.txt` (or the `sha256` of each dump) and, if sizes allow, the dumps
  A to D (the first 1 GiB of each is enough for the audit; say so);
- from each Mac run directory: `fsck.txt`, `apfs-log-*.txt`, `summary.txt`;
- the NetBSD kernel log of session 1 and 2 (`/var/log/messages`, everything
  with `apfs`), and the output of the `apfs_audit.py` runs;
- which step first failed, and what macOS showed.

### How to read the result

| First failing step | Where to look |
|---|---|
| 2 (dump A) | the formatter, `sbin/newfs_apfs/newfs_apfs.c` |
| 3 (a `DATA NOT WRITTEN` line) | the rule named in the line; `apfs_commit_rules` and `apfs_omap_update` in `sys/fs/apfs/apfs_subr.c` |
| 4 (audit of dump B) | the problem named; its section in `TODO.md` |
| 5 (Mac `fsck_apfs` or log on B) | the first error it prints; `fsck_apfs -n` stops at the first one |
| 7 (audit of C or D) | a macOS write the driver did not preserve, or a driver fault in session 2 |
| 8 (files missing on the Mac) | send dump D and the Mac log; compare the newest checkpoint XIDs |

Nothing in this sheet has been run yet. The changes it tests were built and
checked offline only (cross-compiler syntax check, the host tests, the audit
self-test); the Mac run decides.
