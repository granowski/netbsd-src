# TODO

Outstanding work noted during the APFS write-path investigation. Items are grouped by area. `AGENTS.md` says a leaked or dangling block must be fixed in the change that finds it, so the block-accounting items below are bugs and not optional follow-ups.

## Not yet verified

None of the recent `sys/fs/apfs/apfs_subr.c` changes has been built into a kernel, booted, or run. Only `gcc -fsyntax-only -Wall` against stub headers was run.

- [ ] Build the kernel and mount a fresh image read-write.
- [ ] Create and write files, sync, unmount, then dump the device and decode it offline.
- [ ] Check that `nx_omap_oid` in the newest container superblock equals the block address of the latest container omap copy.
- [ ] Check that `apfs_omap_oid` in the newest volume superblock equals the block address of the latest volume omap copy.
- [ ] Check that omap and omap-tree nodes have a header oid equal to their block address.
- [ ] Check that the root `bt_key_count` matches the leaf key count after inserts.
- [ ] Check that the parent directory `nchildren` matches its entry count after create.
- [ ] Mount the resulting image in macOS and confirm the files are visible. If they are not, check the checkpoint map, space manager validity and other fsck-level checks.
- [ ] Mount an existing image with a stale `nx_omap_oid` and confirm the first transaction repairs it.
- [ ] Confirm the replaced omap and tree-node blocks are released by the space manager one checkpoint after they are queued.

- [ ] Checkpoint data ring: after a NetBSD commit on a Mac-formatted disk, check that every `cpm_paddr` of an ephemeral object lies in `[nx_xp_data_base, +nx_xp_data_blocks)`, that `nx_xp_data_index`/`len`/`next` cover exactly the objects of that checkpoint, and that macOS then accepts the checkpoint and shows the files.
- [ ] Unit test for the ring allocator (`apfs_tx_alloc_ephemeral`) and the two-pass `apfs_tx_stage_ephemerals`: wrap-around, ring-full `ENOSPC`, legacy out-of-ring objects queued for freeing.
- [ ] Ephemeral objects other than the Space Manager and the free-queue trees are only copied forward byte for byte. Nothing in the driver edits them yet. If one is ever edited, its new block must come from `apfs_tx_alloc_ephemeral`.

- [ ] Superblock tails: `apfs_tx_commit` and `apfs_tx_stage_superblock` now start each new container and volume superblock from a copy of the previous full block, so macOS-written bytes past `nx_superblock_t` (offsets 1312 and 1384 on the test disk) and past `apfs_superblock_t` (offsets 1056 and 1064) are carried forward. Verify on a dump that those bytes match the previous checkpoint and that macOS accepts the NetBSD checkpoint. This is not shown to be why macOS rejects NetBSD's checkpoints: the container superblocks of the `poop.txt` transactions (XIDs 191 and 192) were overwritten by macOS and could not be inspected.
- [ ] Unit test for the superblock tail carry-forward, including the fallback when the previous block cannot be read.
- [ ] Modification history: `apfs_tx_stage_superblock` now puts `NetBSD apfs` (with timestamp and commit XID) at index 0 of `apfs_modified_by` and updates `apfs_last_mod_time`, as the spec requires of every writer. Verify on a dump, and unit test the shift and the in-place refresh. Note: `apfs_cloneinfo_xid` is left alone, so it will differ from `apfs_modified_by[0].last_xid`; the spec says that tells readers a different implementation modified the volume and that the clone flags are then not trusted.
- [ ] Find what the undocumented volume superblock fields at offsets 1056 and 1064 (macOS writes the XID of its last commit and `0x200000000` there) mean. The spec does not describe them. They are carried forward as written, not maintained.

- [ ] Container superblock type and `nx_xp_desc_next`: `apfs_tx_commit` now writes the checkpoint copy as an ephemeral object (`OBJ_EPHEMERAL`, as macOS does and as OID_NX_SUPERBLOCK implies) and sets `nx_xp_desc_next` to (desc index + desc len) mod ring size. Found on `~/disk-testing/sdd.img`: NetBSD XIDs 192-194 had type `0x40000001` and a stale `nx_xp_desc_next` of 70, while every macOS superblock has `0x80000001` and a correct next slot. Verify on a fresh dump that both fields match macOS and that macOS accepts the checkpoint. Not shown yet to be why macOS ignores NetBSD's checkpoints.
- [ ] Unit test for the container superblock fields written by `apfs_tx_commit` (type, `nx_xp_desc_index/len/next`, `nx_xp_data_*`), including ring wrap-around.
- [ ] Orphaned free-queue tree: the space manager written by NetBSD has an empty `sm_fq[1]` (main queue) where macOS had 461 entries (tree oid 1029). The checkpoint map still maps oid 1029 and its nodes (1043, 1068, 1074), so they are copied into every checkpoint and use ring slots (8 objects per checkpoint instead of 4). Decide whether `apfs_spaceman_tx_update` should keep the main queue tree or drop the mappings of the trees it no longer references, and check that the delayed-free entries it reaped are safe to release.
- [ ] Block 0 is only rewritten by macOS. On `sdd.img` it still says XID 191 after NetBSD wrote XIDs 192-194. Check in the spec whether macOS must be able to find newer checkpoints by scanning the descriptor area, and whether block 0 must be updated.

## Block accounting (leaks and dangling references)

Changed in the orphan pass (compiles with `gcc -fsyntax-only -Wall`, not run in a kernel):

- `apfs_free_queue_add` no longer has a cap. The free list of a transaction and its mapping table grow on demand. Frees that do not fit in one free-queue tree node (about 140 entries on 4 KiB blocks) go to the mount's spill list after a successful commit and are written by the next commit. An aborted commit leaves the spill list untouched. `apfs_vfsops_sync` keeps committing until the list is empty, and it reports an error if a round makes no progress.
- `apfs_btree_remove_record` now queues the replaced leaf (object-map-mapped tree) or every replaced node of the path (physical tree), and keeps the root key count right as a 64-bit value.
- The space manager now queues the bitmap blocks and chunk-info blocks it replaces on each commit. Before, they were never freed.
- The space manager now reaps `sm_fq[1]` and `sm_fq[2]` (queues written by another writer) and drops the mappings of reaped free-queue nodes. Before, it zeroed them and their blocks leaked. A legacy queue that cannot be read is kept for the next commit.
- `apfs_audit.py` (in `sys/fs/apfs/tools`) measured the old behaviour on `~/Downloads/sdc2.img` (XID 90): 435 leaked blocks in 33 ranges and 5 orphaned ephemeral objects.

Still open:

- [ ] Verify the changes above on a real kernel: format on macOS, write, delete, truncate and rename on NetBSD, unmount, then run `apfs_audit.py` on the dump. Every category must be empty.
- [ ] The spill list is in memory. A crash after a commit that left a spill leaks the spilled blocks, because the on-disk free queue never listed them. Make the overflow durable: write a multi-node free-queue tree (and lift the mapping limits that this needs), or write the spill list to the checkpoint.
- [ ] `apfs_audit.py` does not yet walk the integrity metadata or file extent trees (`apfs_integrity_meta_oid`, `apfs_fext_tree_oid`), the reaper's lists, or the Fusion second device. Blocks they own would show as leaks.
- [ ] Audit the remaining tree-copy and free paths for unqueued old blocks: `apfs_unlink_entry_tx`, `apfs_rename_file`, `apfs_create_symlink` (allocates a block), and the `apfs_extent_replace` free.
- [ ] Interior-node splits of a non-root parent are not implemented. They fail with `ENOSPC`. A tree must not be capped by its depth, so implement the split.
- [ ] `APFS_TX_MAX_OMAPS` (8) still caps the omap alias table of one transaction. It fails the operation with `ENOSPC` instead of leaking, but it is a cap. Make it grow.
- [ ] Find any remaining allocate-but-unused blocks on error paths in `apfs_btree_insert_record` and the omap update.
- [ ] Check that the space manager's own fields stay consistent when the spill list holds entries: `sfq_count` counts only entries in the tree, and the commit moves the rest to the spill list.

## Tests

- [ ] Add a unit test for the allocate, replace and free paths of each tree update. `AGENTS.md` requires this and none exists. The audit tool is the check for the result; the kernel code needs a test that drives it.
- [ ] Unit test for the free-list spill: more frees than one node holds, abort keeps the spill list, a commit moves the excess, and sync drains it.
- [ ] Extend `apfs_audit.py --selftest` with a synthetic container image (superblock, checkpoint map, space manager, one volume) so the walkers are tested and not only the comparison.
- [ ] Add a test for the omap update: new copy oid, `nx_omap_oid` repoint, old block queued for free, same-transaction rewrite in place.
- [ ] Add an offline decoder check that follows `nx_omap_oid` (the spec order) and not the driver's checkpoint-map order. The earlier "file tree reachable" result used the driver's order and was wrong.
- [ ] Add a regression test for multi-block checkpoint maps (more mappings than one block holds).

## Correctness issues found

- [ ] Inode id allocator: NetBSD ids 170 to 173 collided with macOS Spotlight ids 171 and 172, because the allocator worked from a stale view. Make the allocator read the current next-id state.
- [ ] Review other discarded return values in `sys/fs/apfs` against `AGENTS.md`.
- [ ] Find out why macOS skipped NetBSD's XIDs 85 to 90 and wrote its own XIDs over the ring slots. The stale `nx_omap_oid` is a sufficient explanation, but another check may also have failed.
- [ ] Check the ring-slot reuse rules so another writer's commits cannot take slots that hold unpublished NetBSD checkpoints.
- [ ] Verify the delete fix on a kernel: `rm` of a file on a NetBSD-written APFS volume must commit, release the vnode (`vput` in `apfs_vop_remove` and `apfs_vop_rmdir`), and leave no vnode lock held. The failed delete in `disk-testing-messages3.txt` (XID 0x18d) was aborted by an object-map lookup at the committed XID, after the transaction had already rewritten the volume omap.
- [ ] Add a unit test for `apfs_omap_lookup_internal` with `am_tx_xid` set: a transaction must resolve objects it wrote at its own XID, and readers that do not hold `am_lock` must keep using the committed XID.
- [ ] Review the other `apfs_btree_iterate` and `apfs_btree_search` callers that run inside a transaction with the committed XID (`apfs_unlink_entry_tx`, `apfs_truncate_file_extents`, `apfs_extent_replace`). They now see the transaction's own writes, so check that none depends on the old view.
- [ ] Audit every VOP that consumes a vnode (`WILLPUT` in `sys/kern/vnode_if.src`), such as rename, for a missing `vput` or `vrele` on error paths.
- [ ] Verify the free-queue fixes on a kernel, on a fresh macOS-formatted disk with files written on NetBSD: `apfs_btree_entry` now returns a zero-length value for a ghost entry (`BTOFF_INVALID` in a tree with `BTREE_ALLOW_GHOSTS`), `apfs_fq_reap_tree` walks a legacy queue before freeing it, and `apfs_tx_stage_superblock` queues the replaced volume superblock. `apfs_audit.py` must report no LEAK, DANGLING or DOUBLE-FREE line at every XID. Before these fixes, XIDs 393 to 396 on the disk with `netbsd.txt` showed 206 DANGLING blocks, 469 DOUBLE-FREE blocks and, from XID 396, 3 LEAK blocks (9969, 10002, 10039).
- [ ] Add a unit test for the ghost-entry reader: a fixed-size leaf with ghost and valued entries must return the right key and value length for each, and the free-queue reap must free exactly the queued blocks.
- [ ] Add a unit test that a legacy free queue that cannot be read frees none of its blocks, and that one that can be read is freed completely.
- [ ] Queue slots (changed, not run in a kernel): the driver used to write its pending frees into `sm_fq[0]` (`SFQ_IP`) and to reap the whole of macOS's `sm_fq[0]` into the chunk bitmaps. macOS keeps only internal pool blocks in `sm_fq[0]` and main-area blocks in `sm_fq[1]` (`SFQ_MAIN`). Evidence from `/dev/sdc2` (macOS XID 509, then NetBSD XIDs 510 and 511, overwritten by macOS XID 510): NetBSD's chunk 0 bitmap had 96 pool blocks (9875 to 9971, the exact entries of macOS's `sm_fq[0]` tree 1027) cleared at XID 510, and the chunk 0 free count rose from 22546 to 22616, although macOS never touches chunk 0. The 560 blocks cleared in chunks 0 to 2 were exactly the entries of macOS's two queues, no more and no fewer. `apfs_spaceman_tx_update` now walks `sm_fq[0]` first. That first version kept a pool-only queue as found; that rule is superseded by the pool-queue reaping item below, and every slot is now reaped the same way. The driver's own queue goes to `sm_fq[1]`. The mount-time scan no longer lets slot 0 hold back ring-slot reuse. This is the best concrete spec mismatch found in NetBSD's own commit, not a proven reason for macOS to reject it, because macOS overwrote NetBSD's container superblocks and checkpoint maps.
- [ ] Verify the queue-slot change on a kernel: format on macOS, write on NetBSD, unmount, dump before macOS touches the disk. Expect `sm_fq[0]` unchanged from macOS's, `sm_fq[1]` holding NetBSD's frees, chunk 0's free count unchanged, and `apfs_audit.py` reporting no POOL-FREE or WRONG-QUEUE line.
- [ ] Unit test for the queue-slot rules: every slot is reaped the same way, a pool entry is cleared in the pool bitmap and any other entry in the chunk bitmaps, an unreadable queue is kept with its mapping and frees none of its blocks, an unreadable `sm_fq[1]` sends the frees to the spill list, and the oldest-XID scan ignores slot 0.
- [x] Superseded by the next item: a preserved pool queue used to stay marked used until macOS released it, and a pool queue tree with interior nodes kept all free-queue mappings.
- [ ] Reap macOS's pool queue (changed, compiles with `gcc -fsyntax-only -Wall`, not run in a kernel): `apfs_spaceman_tx_update` no longer classifies `sm_fq[0]`. All three slots go through the same walk-then-free path, and `apfs_sm_stage_blocks` clears a pool block in the new pool bitmap and any other block in a chunk bitmap. The mappings of every reaped queue tree, including `sm_fq[0]`, are dropped. `apfs_fq_tree_pool_only` and its callback are removed. Reason: on the 2 GB disk (`2gig.img`, XID 98) `sm_fq[0]` held 46 of the 48 pool blocks, so every commit fell back to the main area ("internal pool is full").
- [ ] Verify on a kernel with a small container (the 2 GB image): the "internal pool is full" line must disappear after the first commit, `apfs_audit.py` must report no POOL-LEAK and no POOL-DANGLING, and `sm_fq[0]` must be empty in the new space manager. Then mount the result on macOS and check that it accepts a pool bitmap whose freed blocks are not in any queue.
- [ ] Unit test for pool reaping: a queue of only pool blocks clears them in `st_pool_new`, never touches a chunk bitmap, and is dropped with its mapping. A queue holding both pool and main blocks is split correctly. A pool block in the queue that is not marked used in the pool bitmap logs a line and does not fail.
- [ ] Reaping uses the same rule as the main queue: every entry with an XID below the committing XID is released at once. macOS delays its own pool frees by about 30 checkpoints. The allocator reuses a released pool block only after two more commits, so the last two checkpoints stay intact, but an older checkpoint in the ring could still reference a pool block that has been reused. Check the real invariant before relying on a fallback to an older checkpoint (see also the ring-gate item).
- [ ] `apfs_audit.py` gained POOL-FREE (a pool block free in the chunk bitmaps) and WRONG-QUEUE (slot 0 entry outside the pool, slot 1 entry inside it). On the older NetBSD image `~/Downloads/sdc2.img` (XID 90) POOL-FREE reports 94 blocks. Add the two checks to `--selftest`.
- [x] Superseded by the pool pass below: chunk-info blocks and chunk bitmaps are now allocated from the internal pool, falling back to the main area only when no pool block is safe to hand out.
- [ ] NetBSD writes a bitmap for every chunk it touches (chunks 0 to 20 at XID 393), whereas macOS leaves an all-free chunk with `ci_bitmap_addr` 0. Check whether macOS accepts an explicit all-free bitmap.
- [ ] The volume superblock counters `apfs_fs_alloc_count`, `apfs_total_blocks_alloced` and `apfs_total_blocks_freed` stay at the macOS values (212, 353, 157) across NetBSD commits that allocate and free blocks. Maintain them, since `fsck_apfs` checks them.
- [ ] The disk with `netbsd.txt` (`/dev/sdc2`, XIDs 393 to 396) already has bitmaps that mark live blocks free (chunk 4 is empty, chunk 2 has 15 used blocks). Writing more files to it from NetBSD can overwrite the macOS files. Reformat it before further tests.
- [ ] Result of the `rawr.txt` / `deleteme.txt` run (`disk-testing-messages4.txt`, `/dev/sdc2`, XIDs 463 to 467, never mounted by macOS): all five NetBSD commits (create, write, create, write, delete) returned `error=0`, and `apfs_audit.py` reports every block accounted for at XIDs 462 to 467. The container superblock differs from macOS's XID 462 only in XID, next oid, ring indexes and omap pointer. Open on that disk: NetBSD's space manager keeps all frees in `sm_fq[0]` with `sm_fq[1]` empty, and each checkpoint carries 4 ephemeral objects where macOS's carried 8.
- [ ] Node free-space bookkeeping: `apfs_btree_write_node_entries` used to leave `btn_free_space_*` at zero and both free lists at offset 0. On the XID 463 to 467 disk, 49 of 58 NetBSD nodes declared no free space despite gaps of up to 3500 bytes, and none used the `BTOFF_INVALID` empty-list marker that macOS writes. The writer now sets the gap (offset from the key area start, length up to the lowest value) and both lists to `BTOFF_INVALID`, length 0. Verify on a fresh dump that table + keys + free space + values equals the node size for every NetBSD-written node, and that macOS accepts the checkpoint. Not shown to be why macOS rejects NetBSD checkpoints.
- [ ] Unit test for `apfs_btree_write_node_entries`: for root and non-root, fixed and variable layouts, assert that the declared free space plus the used areas equals the node size and that both free lists are invalid and empty. Add the same check to `apfs_audit.py`.
- [ ] `apfs_btree_insert_record` increments `bt_key_count` with a 32-bit read and write in the parent-propagation path (near the in-place parent edit), though the field is 64-bit. Make it 64-bit.
- [ ] File record sizes now follow macOS (found by comparing `apple.txt` on a macOS-written and a NetBSD-written disk): directory entry value 18 bytes (`j_drec_val_t` lost its `xfields_len`), file extent value 24 bytes (`j_phys_ext_val_t` gained `crypto_id`; 16-byte records from older builds are still read, and are rewritten as 24 bytes when truncated), inode with name (type 4) and data-stream (type 8) extended fields, `INODE_NO_RSRC_FORK` (0x8000), inode `uncompressed_size` 0 for regular files (the size is in the data-stream field), and a data-stream id record (type 6, refcount 1) created with the file, ensured on every inode update and removed on the last unlink. Verify on a kernel: create, write, truncate, delete and rename on a macOS-formatted disk, then mount it on macOS and run `apfs_audit.py`. Files written by older builds are converted on their next write.
- [ ] Unit tests for the record changes: `apfs_inode_xf_set` and `apfs_inode_xf_parse` (insert in type order, replace, padding to 8 bytes, malformed blob rejected, more than `APFS_XF_MAX` fields), `apfs_dstream_fill` (allocated size rounds up to the block size, `total_bytes_written` never drops), `apfs_dstream_id_ensure`, a 16-byte and a 24-byte extent read through `apfs_collect_extents_cb`, and the delete path removing the data-stream id record for a file that has none.
- [ ] `apfs_audit.py` does not check the new record shapes. Add checks for the directory entry value size (18 without extended fields), the extent value size (24), the data-stream id record of every file with a data-stream field, and the inode flag.
- [ ] `apfs_btree_search` copied the whole stored value into the caller's buffer when no value length pointer was given, which overran the buffer for a value longer than the buffer. It now copies at most `val_size` bytes. Add a test that a directory entry with extended fields is read through a buffer of the base size.
- [ ] Volume superblock field at offset 1056: `apfs_tx_stage_superblock` now writes the commit XID there (`APFS_VSB_LAST_XID_OFF`) whenever the previous volume superblock was read, as macOS does. The field is not in the reference and its meaning is still unknown. Offset 1064 (`0x200000000`) is still only carried forward.
- [ ] Block 0: `apfs_flush_superblock` (called from `apfs_unmount` for a read-write mount after `vflush`) copies the newest checkpoint container superblock into block 0 after checking its XID, as macOS does. Commits still write only the ring. A crash leaves block 0 stale, which is safe because the mount reads the ring. Verify on a dump that block 0 equals the newest ring superblock except the counter at offset 984. Add a unit test for the XID check.
- [ ] Container superblock counter at offset 984: macOS changes it on some commits (it differs between consecutive macOS checkpoints, and between block 0 and the ring copy). Find out what it counts.
- [ ] Space manager layout. The chunk-info blocks and chunk bitmaps now follow macOS into the internal pool (see the pool pass below). Still different from macOS: the free-queue nodes (they stay ephemeral objects in the data ring on both sides, as far as the dumps show), and the checkpoint carries 4 ephemeral objects where macOS's carries 7 to 8.
- [ ] NetBSD checkpoints carry 4 ephemeral objects where macOS's carry 7 to 8 (the two free-queue trees and their nodes are missing). Follow-up to the space manager item above.
- [ ] `apfs_vfsops.c` was not compile-checked with the stub headers in this round because `sys/device.h` needs `prop_type_t`. The two files that changed (`apfs_subr.c`, `apfs_vnops.c`) compile with `gcc -fsyntax-only -Wall`; the `apfs_unmount` change is small but unbuilt.

## Logging

- [ ] Implement the loud-failure logging plan in `.junie/plans/loud-transaction-failure-logging.md`. It adds an always-on `apfs: DATA NOT WRITTEN:` line at each failed write, commit, abort, sync, fsync and forced unmount. Nothing from it exists in the tree yet.
- [ ] Add the mapping count to the traces in `apfs_tx_stage_superblock` and `apfs_tx_add_mapping`. The plan asked for it and it was skipped by choice.
- [ ] Confirm the `APFS_TRACE` output reaches `/var/log/messages` on a booted kernel.

## Documentation

- [ ] Link `documentations/web/apfs-driver/pages/checkpoint-file-tree.html` from `documentations/web/apfs-driver/index.html` and from the related-pages list in `commit-path.html`. No link to it exists yet.
- [ ] Update the checkpoint file-tree and commit-path pages for the omap changes: physical oids for omap objects, `nx_omap_oid` repointing, and the dropped checkpoint-map entry for the omap.
- [ ] Update `how-to-fix-the-flush.txt` or remove it. `apfs_flush_superblock` no longer exists in the tree, and the commit path already flushes the ring.
- [ ] Record the macOS dump procedure (`diskutil`, `dd` on `/dev/rdiskN`) in `DISK-MOUNTING.md`.

## Recovery (optional)

- [ ] The files written to the test disk before the macOS write (`qwer.txt`, `zxcv.txt`, `sdfg.txt`, `poiu.txt`, `QWER.txt`) are intact in blocks that no checkpoint references. Write a recovery script if the data is needed. The disk itself is not to be repaired.


## Two-disk comparison (sdc2 mounted by macOS, sdd2 never mounted by macOS)

- [ ] Evidence. `sdd2` (never seen by macOS): macOS's last checkpoint is XID 670, NetBSD's XIDs 671 and 672 (`netbsd.txt`) follow it intact. `sdc2` (mounted by macOS): NetBSD's XIDs 623 and 624 (volume superblocks at blocks 10241 and 10257, stamped `NetBSD apfs`) are on disk, but the ring holds macOS's own XIDs 623 and 624 and none contains `netbsd.txt`. So macOS resumed from its XID 622 and ignored both NetBSD checkpoints, as on every earlier disk. On `sdd2` the container superblock (type, ring indexes, `nx_xp_desc_next`, data-ring index and length, omap pointer), the reaper and the reap list match macOS's. Block 0 and the checkpoint map header match too.
- [ ] Changed, not run in a kernel: the free-queue tree is written with `bt_flags` 0xe (`BTREE_SEQUENTIAL_INSERT | BTREE_ALLOW_GHOSTS | BTREE_EPHEMERAL`) like macOS's, where it was 0x8. `sfq_tree_node_limit` of `sm_fq[1]` is carried forward from the previous space manager (macOS has 512), where it was zeroed. Neither is shown to be why macOS ignores the checkpoint. The reference only mentions `sfq_tree_node_limit` for sizing the checkpoint data area of small containers. Add a unit test that the new space manager keeps the node limit and that the tree root carries 0xe.
- [x] Chunk-info block and chunk bitmaps in the internal pool: done in `apfs_subr.c` (`apfs_sm_pool_init`, `apfs_sm_pool_alloc`, `apfs_sm_pool_free`, `apfs_sm_alloc_meta`, `apfs_sm_pool_commit`). See the pool pass below.
- [x] `apfs_audit.py` POOL-RING, POOL-DANGLING, POOL-LEAK and POOL-DOUBLE-FREE: done. The self-test replays the macOS ring rotation of XIDs 668 to 670 (decoded from `sdd2`). The audit reports `sdc2` and `sdd2` at XID 670 (macOS) clean, and `sdd2` at XID 672 (NetBSD, old driver) with POOL-FREE 4, POOL-RING (pool bitmap still says XID 670) and POOL-LEAK 4 (blocks 9700, 9722 to 9724).

## Internal pool pass (changed, compiles with `gcc -fsyntax-only -Wall`, not run in a kernel)

- `apfs_spaceman_tx_update` loads the pool bitmap ring (`apfs_sm_pool_init`) before it stages anything. The ring is `sm_ip_bm_block_count / sm_ip_bm_size_in_blocks` copies; the space manager holds the current XID (`sm_ip_bm_xid_offset`), the current copy index (`sm_ip_bitmap_offset`) and a free-next array (`sm_ip_bm_free_next_offset`), plus `sm_ip_bm_free_head` and `sm_ip_bm_free_tail`.
- New chunk-info blocks and chunk bitmaps come from the pool (`apfs_sm_alloc_meta`): next-fit, and only a block that is free in the current copy and in the one before it (the tail), so the last two checkpoints keep a bitmap that matches what they reference. A full pool falls back to the main area with a log line.
- A replaced pool block is cleared in the new pool bitmap and is not queued in `sm_fq[1]`. Frees of a legacy queue that land in the pool (for example from an old driver) go to the pool bitmap as well, and a pool block can never be set in a chunk bitmap.
- Every commit that runs the space manager update writes the new pool bitmap to the copy at the head of the free list, makes it current, appends the old current copy to the tail, and records the XID, as macOS does.
- A pool whose ring state is invalid fails the commit with `apfs: DATA NOT WRITTEN: internal pool bitmap is unusable`, rather than guess.

- [ ] Verify on a kernel: format on macOS, write and delete on NetBSD, unmount, dump before macOS touches the disk. Expect `apfs_audit.py` clean, chunk-info block and bitmaps inside `[sm_ip_base, +sm_ip_block_count)`, the ring turning one copy per commit, and `nx` and pool XIDs equal. Then mount on macOS. Not shown to be why macOS ignores NetBSD's checkpoints.
- [ ] Unit test for the pool code: `apfs_sm_pool_init` rejects a bad ring (head equal to the current copy, a copy missing from the list, offsets outside the block), `apfs_sm_pool_alloc` skips blocks used in the current or the previous copy and wraps, a replaced block is not reused for two commits, a full pool falls back to the main area, and `apfs_sm_pool_commit` reproduces the macOS rotation. The Python model (`pool_ring_advance` in `apfs_audit.py`) is tested, the C code is not.
- [ ] Disks written by the old driver (for example `sdd2` at XID 672) hold pool blocks that the old driver freed into the chunk bitmaps (9700, 9722 to 9724). The pool bitmap still marks them used, and the chunk bitmaps mark them free. The new driver does not repair either. Pool blocks that sit in a legacy `sm_fq[1]` queue are released into the pool bitmap when that queue is reaped, but blocks already reaped are leaked until the disk is reformatted. Decide whether to repair these on mount.
- [ ] A pool allocation advances through the pool in order and macOS delays its own pool frees by about 30 checkpoints (`sm_fq[0]` holds about 95 entries). This driver frees pool blocks at once and reuses them after two checkpoints. Check on a real disk that macOS accepts a pool bitmap whose freed blocks are not in `sm_fq[0]`.
- [ ] The pool bitmap and the chunk bitmaps cover the pool differently: the chunk bitmaps always mark the whole pool used. Add an audit check that a macOS-formatted container's chunk bitmaps mark the pool used, and keep POOL-FREE as the failure case.

## macOS verdict on the NetBSD checkpoint (`sdd-master.img`, `apfs_mac_test.sh` run, 2026-12-20)

macOS 12.7.6 mounted the never-mounted `sdd` image read-only and logged why it did not use NetBSD's XIDs 672 and 671: `nx_checkpoint_load_data: unexpected checkpoint map entry address: 0x1372, expected 0x1370` (and `0x136d`, expected `0x136b`). It then used XID 670 ("reloading after unclean unmount") and showed only `apple.txt`. `fsck_apfs` did not run: macOS 12's `fsck_apfs` has no `-v` option, so `apfs_mac_test.sh` needs `-n` only.

Cause: macOS requires checkpoint map entry k to describe the object in data ring slot `nx_xp_data_index + k`. NetBSD wrote the entries in `tx_mappings` order (oid order), while the slots are handed out in staging order. Changed: `apfs_tx_sort_mappings` in `apfs_tx_commit` orders the mappings by ring position before the maps are written. `apfs_audit.py` has a new `CPM-ORDER` check. It fires on every entry of XIDs 671 and 672 of the image and is clean on macOS's XID 670 and on `apfs-disk.img`.

- [ ] Build the kernel, write a file on a Mac-formatted disk, unmount, and mount it on the Mac with `apfs_mac_test.sh`. The log should show no `unexpected checkpoint map entry address` line and the NetBSD file should be listed. Run `apfs_audit.py` on the dump: no `CPM-ORDER`.
- [ ] Unit test for `apfs_tx_sort_mappings` and `apfs_tx_mapping_ring_pos`: ring wrap-around, entries outside the range kept at the end, the sort stable.
- [ ] `apfs_checkpoint_maps_valid` (mount-time check) does not enforce the slot order. Decide whether NetBSD's own mount should reject an out-of-order map like macOS does.
- [ ] macOS maps 7 to 8 ephemeral objects per checkpoint and NetBSD 5 (oids 1029 and 1041 are gone). macOS accepted the checkpoint at XID 670 with 7. Check on the next test that it also accepts 5.
- [ ] `apfs_mac_test.sh`: drop `-v` from the `fsck_apfs` call (macOS 12 rejects it), so the fsck verdict is collected.
- [ ] The audit reports POOL-LEAK 4 on XID 672 of this image. It was written by the older driver, before the internal pool change.

## `ENOSPC` on a wrapped checkpoint ring (2 GB disk, 2026-12-20)

On a 2 GB macOS-formatted disk the first NetBSD commit failed with `error=28` ("filesystem full") although the disk was nearly empty. The descriptor ring has 24 blocks, so macOS had already wrapped it (slot 2 held XID 0x1a). The mount read macOS's pending free queue with oldest XID 0x5 into `am_fq_oldest_xid`. The reclaim gate in `apfs_tx_commit` refuses to overwrite a slot whose XID is at or above that value, so slot 2 was refused. The same commit would have reaped that queue. The 16 GB disks have a 100-block ring that was never wrapped, so every slot read XID 0, below the queue's XID, and the gate passed.

Changed: `apfs_spaceman_tx_update` now sets `tx->tx_fq_oldest` from the queues the new space manager keeps (slots 1 and 2). `apfs_tx_commit` uses it for the gate and for `am_fq_oldest_xid`. A gate failure now logs `apfs: DATA NOT WRITTEN`.

- [ ] Build, mount the 2 GB macOS-formatted disk read-write, create and write a file. The commit must succeed and `apfs_audit.py` must stay clean.
- [ ] Unit test for the gate: ring wrapped, mount-time queue older than every slot, first commit succeeds. Also a legacy queue that cannot be released must still block reuse of newer slots.
- [ ] Decide the real invariant. The gate protects "checkpoints that could read blocks the queue frees", but the reaper frees entries one commit after they are queued, while older checkpoints stay in the ring. macOS delays its frees by about 30 checkpoints. Check whether a fallback to an older checkpoint can read a reused block, and fix it if so.
- [ ] A ring of 12 checkpoints is small. Check `apfs_checkpoint_maps_valid` and the mount-time ring scan on other small containers.

## sdc, `netbsd.txt` ignored by macOS (2026-12-20, kernel build #36)

`/dev/sdc2`: `netbsd.txt` is in leaves 9956 to 9984 and NetBSD's volume superblocks for XIDs 712 and 713 are at blocks 9975 and 9987. Their differences from macOS's XID 711 superblock are the expected ones. macOS resumed from XID 711 and wrote its own 712 to 715 over the same ring slots, so NetBSD's container superblocks and checkpoint maps are gone. NetBSD's XID 712 checkpoint held 5 ephemeral objects (macOS's had 7: oids 1029, 1041 and 1196 were the reaped free queue). The build (16:43 EST) came after the map-ordering fix, so this was the first test of it. The disk cannot show whether macOS accepted the ordering.

- [ ] On the Mac, read the apfs kernel log for the mount: `log show --last 1d --info --debug --predicate 'sender == "apfs"' | grep -i -E "checkpoint|nx_|unexpected|corrupt"`. It names the check that rejected XIDs 712 and 713.
- [ ] Next sdc test: dump the partition after NetBSD unmounts and before the Mac mounts it, so NetBSD's container superblock and map survive. Run `apfs_audit.py` and `apfs_mac_test.sh` on the dump.

## macOS rejects the reaper in NetBSD's checkpoint (2026-12-20, `logjunk.txt`)

The macOS kernel log for sdc (XIDs 712 and 713, build #36) no longer reports "unexpected checkpoint map entry address", so the map-ordering fix passed that check. The next failure is `nx_checkpoint_load_data: failed to load checkpoint data of type 0x80000011 (the reaper) @ 5296`, from `obj_checkpoint_get` (error 92), for XID 713, then the same at 5291 for XID 712. macOS then falls back to the older superblock ("checkpoint superblock has a lower XID 712 than the main superblock 713").

Finding: in every macOS checkpoint on sdc (XIDs 710, 711, 714, 715) all ephemeral objects, including the unchanged reaper (oid 1025) and reap list (oid 1044), have `o_xid` equal to the checkpoint XID. `apfs_tx_stage_ephemerals` copied them byte for byte, so the reaper kept its old XID and checksum.

Changed: `apfs_tx_stage_ephemerals` now sets `o_xid` to `tx_xid` and recomputes the checksum on every copied object.

- [ ] Build, format a disk on the Mac, write a file on NetBSD, then mount on the Mac. The apfs log must show no `nx_checkpoint_load_data` error. This is a hypothesis: the failing check inside `obj_checkpoint_get` is not visible, so it may be a different field.
- [ ] If macOS still fails on the reaper, dump the disk before the Mac mounts it, and compare the NetBSD reaper block with macOS's byte by byte (`nr_*` fields, flags, size).
- [ ] Unit test: after a commit, every ephemeral object in the checkpoint range has `o_xid == nx_o.o_xid`, a valid checksum, and `cpm_size` equal to the block size. Add it as a `CPM-XID` check in `apfs_audit.py`.

## `newfs_apfs` rewritten to the macOS layout (2026-12-22)

The formatter wrote a thin container that macOS had no reason to accept: no reaper, no internal pool, no free queues, no extent-reference or snapshot trees, physical block numbers used as object ids, a volume object map flagged as manually managed, and a root directory with a single inode. `format_apfs` in `sbin/newfs_apfs/newfs_apfs.c` now writes what macOS writes (decoded from `~/Downloads/apfs-disk.img`):

- Container: descriptor ring (8, 24 or 100 blocks), data ring, 16-slot pool bitmap ring, internal pool of 3 x (chunks + CIBs) blocks, main area. Ephemeral oids 1024 (space manager), 1025 (reaper), 1027 and 1029 (empty free-queue trees); the volume is virtual oid 1026 and its root tree is 1028. Container superblock type `0x80000001`, incompat `2`, `nx_ephemeral_info[0]` `0x800040001`, `nx_max_file_systems` from the size, UUIDs in network byte order.
- Space manager: chunk-info blocks and the chunk 0 bitmap in the pool, no bitmap for all-free chunks, ring state at offsets 2520 to 2568.
- Volume: case-insensitive (incompat 1), features 2, wrapped crypto state as macOS writes it, extent-reference and snapshot trees (physical, empty), volume object map flags 0, `formatted_by` and `modified_by[0]`, `apfs_cloneinfo_id_epoch` 16, fields at 1040 to 1068 copied in shape.
- Root tree: directory records `root` and `private-dir` under parent 1 (hash and key bytes identical to macOS's), inodes 2 and 3 with the name field.
- GPT: GUIDs are written in the on-disk mixed-endian order, the volume name is checked before any write, and `apfs_audit.py` had the GPT type GUID in the wrong byte order (fixed).
- Tests: `tests/sbin/newfs_apfs/t_newfs_apfs.sh` was written for the old non-GPT format and is rewritten for the GPT layout. It was run through a stand-in for `atf-sh` on a Linux host (15 of 15 pass); it has not been run under real ATF.

Checked here: the host build of the formatter on images from 265 blocks to 20 GB (two CIBs); `apfs_audit.py` reports every block accounted for at each size; `sgdisk -v` finds no GPT problems; the root records and crypto state are byte-identical to macOS's; the driver's checkpoint-map and iterator checks accept the layout when read.

- [ ] Format a disk with the new `newfs_apfs` on NetBSD, then on the Mac run `sudo fsck_apfs -n /dev/rdiskNsM` and `apfs_mac_test.sh` on a dump. This is the only real test of "usable on macOS"; nothing here has been seen by macOS.
- [ ] Mount the new disk on NetBSD read-write, create and write a file, unmount, run `apfs_audit.py`, then mount it on the Mac. The first NetBSD commit walks the empty free-queue trees and the pool ring; that path has not been run on a formatter-made disk.
- [ ] Unverified guesses: `apfs_fs_alloc_count` and `total_blocks_alloced` are set to 6 (the volume's own blocks); `nx_newest_mounted_version` is left 0; the container is formatted at XID 1 where macOS ends its format at XID 2; `apfs_next_doc_id` is 3 and `write_generation_counter` is 1. Compare them with a fresh macOS format and with `fsck_apfs` output.
- [ ] Ring and pool sizes are an approximation of macOS's (data ring blocks/256 clamped to 32..16384, pool 3 x (chunks + CIBs)). macOS's own rule for the data ring is unknown; it gave 1892 blocks on a 2 GB disk and 9488 on a 14.5 GB one.
- [ ] No EFI system partition is created. I believe macOS mounts an external APFS partition without one, but I have not tested it; a disk formatted by Disk Utility has one.
- [ ] Containers larger than about 3 TiB (they need a chunk-info address block tier) are not supported. Case-sensitive volumes are now made with `newfs_apfs -s` (see the case-sensitive section below).
- [ ] Unit test in C for the formatter's layout (`compute_layout`) and node builder: free-space fields add up, key and value areas do not overlap, and every checksum is valid.


## Case-sensitive volumes: what macOS writes (2026-12-22, `/dev/sdc`, read-only decode)

A 2 GB disk formatted case-sensitive by macOS (volume `2GIG`, XID 200, GPT APFS partition from LBA 40, no files on it) was decoded before the case-sensitive work started. Findings:

- Volume incompatible features are `0x8` (`APFS_INCOMPAT_NORMALIZATION_INSENSITIVE` in `apfs.h`). The case-insensitive reference image (`~/Downloads/apfs-disk.img`) has `0x1`. Features `0x2`, read-only compatible `0`, `fs_flags` 1, role 0, the same wrapped crypto state, and `cloneinfo_epoch` 16 are the same on both. The only volume-superblock difference found is the incompatible flag.
- Directory keys use the hashed layout on both volume kinds: `obj_id_and_type`, then `name_len_and_hash`, then the name at offset 12. No unhashed key (`j_drec_key_t` with a 16-bit length) was found, so none is implemented.
- The stored hash is CRC-32C of the unfolded UTF-32 name, low 22 bits. Vectors from this disk:
  - `.Spotlight-V100`: key word `0xb2b7e010`, hash `0x2cadf8`, name length 16. Folding the name would give `0x8b785`, so no folding is applied.
  - `.fseventsd`: key word `0x9cbe140b`, hash `0x272f85`.
  - `root`: key word `0xb671e405`. `private-dir`: key word `0xaca68c0c`. Both are the same on the case-insensitive volume because the names are lower case.
- Volume `apfs_modified_by` names `apfs_kext (1934.141.2.701.1)`.

Open items (not verifiable here):

- [ ] Sort order of names that differ only in case on a case-sensitive volume. The reference disk has no files, so the order macOS uses between equal-hash names that differ in case is not known. The driver sorts equal hashes by the name after the mode's transform (so `Foo` and `foo` sort by bytes on a case-sensitive volume). Ask for a macOS-written disk holding `Foo` and `foo` (and, for case-insensitive, names that collide after folding) and compare the B-tree order.
- [ ] Non-ASCII hashing against macOS. The decoded disk holds only ASCII names, so NFD handling of the hash input, and the fold table on case-insensitive volumes, are checked against the Apple reference only. Ask for a macOS-written disk with non-ASCII names (for example `e` + combining acute, precomposed `é`, `ß`, Turkish `İ`) and compare the stored hashes.
- [ ] Incompatible-flag semantics. The case-sensitive disk has `0x8` and the case-insensitive one has `0x1` without `0x8`. The driver keys folding on `0x1` only and hashes the NFD form everywhere. Check which combinations macOS writes (`0x1|0x8`, `0x0`, `0x8`) and what `0x8` means for hashing and compare.
- [ ] Kernel build and boot with the name-mode changes, then mount a macOS-formatted case-sensitive disk read-write, create `Foo` and `foo`, list both, unmount, run `apfs_audit.py`, and mount it on the Mac.
- [ ] Mount a `newfs_apfs -s` disk on the Mac and run `fsck_apfs -n` on it.
- [ ] Kernel run of the new existence checks, which only compile here: `apfs_create_file`, `apfs_create_dir` and `apfs_create_symlink` return `EEXIST` when a matching name exists (before this, an equal key was replaced by the insert), and `apfs_rename_file` treats a destination that is the same file as a case-only rename (the record is replaced, not unlinked) and returns `EEXIST` for another file the VFS did not find. Check `foo` then `Foo` on a case-insensitive volume, `mv foo Foo`, `mv foo foo` and `mv a b` with `b` present.
- [ ] `apfs_key_compare` falls back to a byte compare for a stored name that is not valid UTF-8 (it cannot be transformed). Decide whether macOS volumes can hold such names and what order it uses.
- [ ] Hard links: `apfs_rename_file` returns success without change when the destination is another name of the same inode. Hard links are out of scope, but a macOS-written disk can hold them; test it.
- [ ] Kernel-level tests for the name modes (mount, create, lookup, readdir, rename on both volume kinds). Only host-side helper tests are planned here, because the kernel cannot be run in this environment.

Audit results on the macOS-written volumes (2026-12-22):

- The new directory-record hash check is clean on both: 92 hashes on the case-sensitive `/dev/sdc` (XID 200) and 105 on `~/Downloads/apfs-disk.img` (XID 61), with no mismatch.
- On `/dev/sdc` the accounting part of `apfs_audit.py` reports 3 LEAK blocks (2005, 2021-2022), 2 DANGLING (3288, 3290) and 1 DOUBLE-FREE (3247) at XID 200. The 3 LEAK blocks are the same in every checkpoint tried (XIDs 190, 198, 199, 200), including ones macOS alone wrote, so this is not NetBSD's work and not the hash check. Block 2021 holds a stale spaceman chunk-info block (xid 98) and block 2022 is filled with `0xff`; the disk held an earlier container before macOS reformatted it. The DANGLING and DOUBLE-FREE blocks change from checkpoint to checkpoint.
- [ ] Decide whether this is something the audit does not model (blocks macOS keeps reserved, or stale bits macOS leaves in a bitmap after a reformat) or a real macOS quirk. Compare with `fsck_apfs -n` on the same disk on the Mac. Until then the audit cannot give a clean result on this particular disk, so the "no spurious errors" check was made on the hash check and on freshly formatted images, which are clean.
- [ ] `apfs_audit.py` treats a hash mismatch on a non-ASCII name as a note, because Python's `unicodedata` and `casefold` tables may differ from the ones macOS used. Once a macOS-written disk with non-ASCII names exists, compare and make it a problem.
- [ ] `newfs_apfs -s` output has not been mounted on a Mac or checked with `fsck_apfs -n`. Host checks only: `apfs_audit.py` reports every block accounted for at sizes from 1 MB to 20 GB, and the volume differs from the default image only in the incompatible flag, checksums, UUIDs and timestamps.
- [ ] `t_names.c` is a host program, not an ATF test. Turn it into an ATF test or a rump test when the tree can build it, and add the kernel-level tests listed above.
- [ ] `tests/sbin/newfs_apfs/t_newfs_apfs.sh` (20 cases, 5 of them for `-s`) was run through a stand-in for `atf-sh` on a Linux host, not under real ATF.

## Merge of trunk into `apfs-ai-driver` (2026-12-22)

Trunk added Amiga PFS (`amigapfs`) in the same places this branch registers APFS, and both claimed disklabel filesystem type 34. Amiga PFS keeps 34 (it is trunk's). APFS is now type 35 in `sys/sys/disklabel.h` (`FS_APFS`, via the `x(APFS, 35, ...)` entry), so its `DKW_PTYPE_APFS` mapping in `getfstypename.c` follows.

- [ ] Check outside this tree for anything that assumed `FS_APFS` is 34 (disklabel images, partition tools). Nothing in this tree does.
- [ ] Build a kernel and the release sets from the merged tree (the set lists, `MKAPFS` and `MKAMIGAPFS` in `share/mk/bsd.own.mk`, `sys/fs/Makefile`). Only the APFS driver files were compile-checked on the host.

## macOS compatibility bisect: stage A and stage B findings (2026-12-22)

Protocol and results: `documentations/macos-compat-testing.md`. Image: `~/apfs-compat/sdc2-xid3-stageB.img` (first 1 GiB of `sdc2`, XID 3, never mounted by macOS, SHA-256 in the page).

Found offline (`apfs_audit.py --macos-lint`, 11 rules, silent on 35 macOS checkpoints of `apfs-disk.img`, on `sdc.img` XID 258 and on `sdd-master.img` XID 670):

- Stage A (`newfs_apfs` XID 1, 1/2/15 GB) passes all rules. Its reaper block equals macOS's. Observed only; no Mac has loaded it.
- Stage B (XIDs 2 and 3, kernel driver commits) fails `SM-FQ-TREES`: `sm_fq[0]` has tree oid 0 and node limit 0, where stage A and every macOS checkpoint keep tree 1027 with node limit 1. Cause: `apfs_spaceman_tx_update` zeroes every queue slot after reaping and writes a tree only for slot 1.
- macOS's queues are never empty (about 90 pool entries, 300 to 700 main entries, oldest XID about 30 commits back), so the empty case is unobserved.

Open items:

- [ ] Run stage A, B and C on a Mac (`apfs_mac_test.sh run`, `fsck_apfs -n`, `apfs` log) and send back the files listed in the protocol page. Until then every finding above is "observed" or "model", not proven.
- [ ] Decide whether `sm_fq[0]` and `sm_fq[1]` must always have a tree. Check a macOS checkpoint whose pool queue is empty, if one exists, or ask the Mac (`fsck_apfs -n`).
- [ ] `spaceman_sanity_check:279` in `Junk2.txt.rtf` is for a 131072-block container that is not on the disk we hold. Repeat the test to get a log that matches an image.
- [ ] The `SM-FQ-TREES` rule is a guess from observation; keep it labelled as a model until a Mac confirms it.

### Fix for the dropped pool-queue tree (2026-12-22, compiles, host-tested, not run in a kernel)

`apfs_spaceman_tx_update` now writes a free-queue tree for both slot 0 (pool queue, node limit 1) and slot 1 (main queue, node limit 512) at every commit, empty or not, through `apfs_fq_write_tree`, and sets the slots in `apfs_sm_fq_slots_set`. Host test: `tests/fs/apfs/run_t_spaceman_fq.sh` (24 checks, 13 fail on the old logic).

- [ ] Kernel build, boot and a write/unmount on a fresh `newfs_apfs` disk, then `apfs_audit.py --macos-lint` on the dump. `SM-FQ-TREES` must pass at XID 2 and 3, and the audit must still say every block is accounted for (each commit now uses one more checkpoint data ring slot and one more oid per commit).
- [ ] Mac run of stage A, B and C (`documentations/macos-compat-testing.md`). Not a proof that this fix is the macOS rejection reason: it is a model finding.
- [ ] Each commit takes two new oids (`nx_next_oid`) for the two trees. macOS keeps the same tree oid (1027, 1029) for the life of the container. Decide whether to reuse the old oid, which would also stop `nx_next_oid` growing by two per commit.
- [ ] macOS delays pool frees by about 30 commits (its pool queue always holds about 90 entries). The driver reaps the pool queue at once. Whether `spaceman_sanity_check` cares is unknown.
- [ ] The host test cuts `apfs_sm_fq_slots_set` out of the driver. `apfs_fq_write_tree` (an empty tree, `n == 0`) has no host test; add one that builds the node and checks the free-space fields add up.
- [ ] `t_spaceman_fq.c` and `run_t_spaceman_fq.sh` are host programs, not ATF tests. Turn them into ATF tests when the tree can build them.

### Hand-over of the macOS retest (2026-12-22)

The retest checklist and the fallback bisect of `f120a9ce0da` are in `documentations/macos-compat-testing.md`.

- [ ] Run the stage A, B and C checklist on a Mac and send the files it lists.
- [ ] If stage C fails on a directory record: compare the key bytes with a macOS-written one, then bisect with the name-handling files of `f120a9ce0da` reverted, as written on that page.
- [ ] Hidden macOS rules still unknown: `spaceman_sanity_check:279` (for a disk we do not have), the empty free-queue case, the 30-commit delay of pool frees.

## Mac run 2026-12-23: B-tree table of contents (fixed, not run in a kernel or on a Mac)

Result and evidence: `documentations/macos-compat-testing.md`, section "Result of the first Mac run". `fsck_apfs -n` on `newfs_apfs` output and on driver commits fails with `invalid btn_table_space` (macOS reserves a full-node table of contents: 448 bytes object map, 576 bytes free queue). Fixed in `newfs_apfs.c` (`build_node`) and `apfs_subr.c` (`apfs_btree_table_len`). Host test `tests/fs/apfs/run_t_btree_node.sh`, lint rule `BTN-TABLE`.

- [ ] Rebuild the kernel and `newfs_apfs`, format a 2 GB disk, run `fsck_apfs -n` on it (stage A) and again after a NetBSD write (stages B and C). `fsck_apfs` stops at the first bad node, so more defects may be behind this one.
- [ ] The variable-size rule (file tree: multiple of 64 bytes, at least 64) is observed on macOS disks, not proven; check what `fsck_apfs` says about file-tree nodes.
- [ ] `apfs_btree_table_len` takes the key and value size of a fixed-size node from the first entry when no `btree_info_t` is passed. A non-root fixed node of an empty tree has no record to read; add a test for ghost entries (value length 0) in a free-queue leaf.
- [ ] ATF test for `newfs_apfs`: assert 448 and 576 byte tables in the object-map and free-queue roots (the host test covers only the driver writer; `apfs_audit.py --macos-lint` checks `newfs_apfs` output by hand).
- [ ] Nodes edited in place (parent child-pointer swaps) inherit the table of the copied node; nodes written by the old driver keep their old tables until rewritten. Decide whether to rewrite them at mount.
- [ ] `apfs_audit.py` does not walk the snapshot metadata tree or snapshot extents. On a macOS-written disk `fsck_apfs` reports under-allocation at blocks 2000 (old volume superblock) and 3300 that the audit misses. Add the walk, and check whether the 3 over-allocated blocks macOS itself leaves (2005, 2021 to 2022 on that disk) should be reported as a note rather than a LEAK.
- [x] `apfs_mac_test.sh` mounted the Mac's own volume when the image's container failed to load (`Container ERROR -69808`). Fixed; the script now reports no volume.

## Mac run 2026-12-23 (second): container still rejected after the table fix

Evidence and offline comparison: `documentations/macos-compat-testing.md`, section "Second Mac run". Disk copy: `~/apfs-compat/sdc-2g-xid3-stageC.img`. All lint rules pass, every block is accounted for, node bookkeeping matches macOS; no new structural fault found offline.

- [ ] Run `apfs_mac_test.sh -n run` on the saved image and send `fsck.txt` and the `apfs` log. The first `fsck_apfs` error names the next fault. Do not guess further until then.
- [ ] Format a zeroed image with the fixed `newfs_apfs` and run the same test, to rule out the leftover macOS objects in the data ring of a reused disk.
- [ ] `newfs_apfs` zeroes the descriptor ring but not the checkpoint data ring or the metadata area. Decide whether to zero the data ring (a reused disk keeps checksum-valid objects up to XID 318 there).
- [ ] Volume counters (`apfs_fs_alloc_count`, `apfs_total_blocks_alloced`, `apfs_num_directories`) on a fresh format are 6, 6 and 0 against macOS's values after use; compare with a macOS-formatted disk at XID 1 to see what macOS writes at format time (no such disk survives; format a new one).
- [ ] Reaper at format time has no reap list entry and `nr_xid` 0; macOS checkpoints have `nr_xid` equal to a past XID. Compare with a fresh macOS format.

## Mac run 2026-12-23 (third): container loads; longest key and stale omap records (fixed, not run in a kernel or on a Mac)

Evidence and analysis: `documentations/macos-compat-testing.md`, section "Third Mac run". `fsck_apfs -n` now accepts the container, space manager and object maps and reports two volume faults: `bt_longest_key (expected 25, actual 24)` in the fsroot, and under-allocated blocks 0x7b8 and 0x7bb (old volume superblock and file tree root, still referenced by XID 1 object map records after the driver freed them).

Changed: `apfs_btree_info_note` (root `bt_longest_key`/`bt_longest_val` only grow, in `apfs_btree_insert_record` and `apfs_btree_root_adjust_key`), `apfs_omap_prune_old` (called by `apfs_omap_update`), a 64-bit key count update in the physical-tree parent path. Tests: `tests/fs/apfs/run_t_omap_prune.sh`, audit self-test, audit rules `BTN-INFO` and `OMAP-STALE`.

- [ ] Rebuild the kernel, format a fresh disk with `newfs_apfs`, mount, create a file, unmount, dump, then run `apfs_audit.py` (no `BTN-INFO`, no `OMAP-STALE`, every block accounted for) and `apfs_mac_test.sh -n run` on the Mac.
- [ ] Prune only runs when an omap has no snapshots. A macOS volume with snapshots keeps every record; check what the driver does to such an omap, and that old versions it still needs for a snapshot are not freed.
- [ ] Records already left by the old driver are pruned only when the same object is updated again. Objects that are never updated keep nothing stale, but a disk written by the old driver keeps its stale records for oids the new commit does not touch. Decide whether to prune at mount.
- [ ] `apfs_omap_prune_old` removes one record per tree update (each removal copies the tree path and queues the old nodes). Measure the cost on an omap with many old records, and check the free-queue spill list handles the extra frees.
- [ ] The test cuts the helpers out of the driver and mocks the B-tree. Add a test of the whole omap path (`apfs_btree_remove_record` of a record in a multi-node physical tree) when a B-tree host harness exists.
- [ ] `bt_longest_val` is raised to the longest value written. `fsck_apfs` did not yet check it (it stops at the first error): confirm macOS agrees with "longest ever stored".
- [ ] `apfs_audit.py` still misses the old volume superblock block 2000 that `fsck_apfs` called under-allocated on the macOS-formatted disk; block 3300 is now found by `OMAP-STALE`.
- [ ] Deletes do not lower `bt_longest_key` (spec: longest ever stored). Check against a macOS tree after a delete.

## Kernel panic on the first create after `newfs_apfs` (2026-12-23, fixed, not run in a kernel)

Symptom: a fresh `newfs_apfs` disk (250 MB, case-sensitive, still at XID 1 afterwards), then writing `something-larger-than-normal.txt` crashed and rebooted the machine. No panic text or kernel log was available, so the cause is inferred from the code and the disk, not observed. The file name is not the trigger.

Cause: `apfs_omap_update` runs several times in one create. After `apfs_omap_prune_old` (added last session) the volume object map holds one record, the new one. The next `apfs_omap_update` in the same transaction removes that same-XID record before re-inserting it, so `apfs_btree_remove_record` rewrote a node with zero entries and called `kmem_alloc(0)`; `apfs_btree_free_entry_refs` then called `kmem_free(.., 0)`. The kernel asserts on both. Before the pruning the tree kept the XID 1 record, so the removal never emptied the node.

Changed: new `apfs_btree_entries_alloc` (NULL for a count of zero) used by `apfs_btree_remove_record`; the host test stand-ins (`hoststub.h`) now abort on a zero-size `kmem` request like the kernel; `t_omap_prune.c` checks the helpers.

- [ ] Rebuild the kernel, format a fresh disk, create a file with a long name, and confirm there is no panic. If it still panics, send the console panic line and backtrace.
- [ ] Check that `apfs_btree_insert_record` works on an empty root leaf (the state after the removal), on a real kernel. The host test does not cover it.
- [ ] `apfs_omap_update` removes and re-inserts the same-XID record on every call in a transaction. Replace this with the equal-key replace of `apfs_btree_insert_record` to save two block copies per call.
- [ ] Audit every other `kmem_alloc`/`kmem_free` whose size can be zero (for example sizes taken from a record length) and add a host test with the strict stand-ins.
- [ ] Test the whole omap path on a multi-record physical tree when a B-tree host harness exists.

## macOS rejected XIDs 2 and 3: physical node oid differs from its block (2026-12-23, fixed, not run in a kernel)

Symptom: the disk mounted on macOS, but the file with the 63 character name was missing. `~/Downloads/logstuff.txt` (15.5 GB container, 3,789,686 blocks, volume SIXTEEN): for XID 3 and XID 2 macOS logs `wrong object - wanted oid 0x3bca type 0x40000002:0xb xid 0 - got oid 0x3bc9 type 0x40000002:0xb xid 3` (and 0x3bbe / 0x3bbd for XID 2), then `failed to fix up checkpoint data: 92`, and falls back to XID 1, which is the freshly formatted state. The file name length is not involved. The mount worked only because macOS reloaded the XID 1 checkpoint as an unclean unmount.

Cause (read from the code and the log; the failing disk was not attached, so not seen on disk): `apfs_btree_remove_record` rewrote a node of a physical tree (the object map tree) into a new block but stamped it with the old oid (`leaf_oid`). The object map's `om_tree_oid` points at the new block (0x3bca) while the header says the old one (0x3bc9). The create path now removes and re-inserts a same-XID object map record (`apfs_omap_prune_old`, `apfs_omap_update`), so every create reaches that code. An older image (`sdc2-xid3-stageB.img`, old driver) shows the same shape in unreachable blocks: block 0x3bc3 holds oid 0x3bc0, block 0x3bb9 holds oid 0x3bb7.

Changed: new `apfs_btree_node_oid` (in the host-tested APFS_OMP block of `apfs_subr.c`) used by the insert and the remove paths; the remove path was the only one that did not re-stamp. `tests/fs/apfs/t_omap_prune.c` has 5 new checks, 4 of which fail on the old logic. `apfs_audit.py` has a new `PHYS-OID` problem and lint rule (13 rules now) with self-test fixtures; it is silent on `/dev/sdc`, `/dev/sdd` and the stage B image, none of which has the faulty node in a reachable checkpoint.

- [x] Rebuild the kernel, format a fresh disk, create a file with a long name, unmount, dump it and run `apfs_audit.py --macos-lint` (expect `PHYS-OID` to pass), then `apfs_mac_test.sh -f <name> -n run`. The apfs log should no longer show `wrong object` or `failed to fix up checkpoint data`.
  - Result (2026-12-23, user report): a disk formatted by `newfs_apfs` as a case-sensitive volume with a volume name mounts on macOS, macOS shows the volume name, and shows the NetBSD-created file `something-obnoxiously-exceptionally-long-for-a-file-name-to-try-and-break-things.txt`. Observed on a Mac mount only. Still open: the `fsck_apfs -n` result and the `apfs_audit.py --macos-lint` output of the dump taken before the Mac mounted it were not reported.
- [ ] The log also says `fs_alloc_count mismatch ... fs_alloc_count 6 != count 11` (sanity_check_alloced_blocks) on XID 1 of this disk. It came from the formatted disk, not from NetBSD's commits. Compare the volume's `apfs_fs_alloc_count` written by `newfs_apfs` with what macOS counts (root nodes, extent tree, omap, snapshot metadata, user data).
- [ ] The log also says `best valid checkpoint xid 1 is less than max free queue oldest xid 3 seen in checkpoint 3`. After the first driver commit the free queue's oldest XID is the commit's own XID. Compare with macOS, which keeps older XIDs.
- [ ] Add a host test for `apfs_btree_remove_record` on a physical tree with a mock B-tree (the test only covers the oid helper).
- [ ] Review every other place that copies a whole node with `memcpy` (parent propagation in insert and remove) for the same stamping rule. They call `apfs_obj_init` with the new block address today.

## macOS kernel rejects every checkpoint of a 1.8 GB `newfs_apfs` disk; checkpoint ring sizes (2026-12-27, open, nothing changed in the driver or formatter)

Evidence: `~/Downloads/latest-test-log.txt` (macOS 12, apfs 1934.141.2) and the live `/dev/sdc` (GPT partition 1, 482,806 blocks, XIDs 1 to 7, case-insensitive). For every XID from 7 down to 1 the kernel logs `Container corruption detected by spaceman_sanity_check:279` and `failed to load checkpoint data of type 0x80000005`, then `failed to find valid checkpoint: 2`. The same line rejected the formatted XID 1, so no driver commit is involved.

Offline results (a model, not macOS's verdict):

- `apfs_audit.py --macos-lint` passes all 13 rules at XID 1 and XID 7 and accounts for every block.
- At XID 1 and XID 3 the space manager block, the chunk-info block, the chunk bitmap, the pool bitmap ring and the container superblock of `/dev/sdc` match `~/apfs-compat/sdc-2g-xid3-stageC.img` byte for byte, apart from UUIDs, checksums and the free counts a file create changes. The third Mac run showed `fsck_apfs -n` accepting that layout (user-space check). The kernel check is stricter or different.
- The geometry itself is accepted by macOS: a macOS-formatted container with the same 482,806 blocks mounted at XID 200 in the 2026-12-22 log.
- Checked and ruled out as the difference: `nx_ephemeral_info[0]` (`0x800040001`, as the reference prescribes for containers over 128 MiB and as macOS wrote), the pool free list, the datazone area (zero on macOS-written disks too), the reserve counters (zero on macOS disks), the fq tree limits (1 and 512 as macOS).
- Not checked, because no copy survives: a freshly macOS-formatted 1.8 GB container. `~/Downloads/2GIGs/` is gone.

- [ ] Decisive test: format the same 1.8 GB disk once with macOS (`diskutil eraseDisk APFS`), dump it before any mount, and diff the space manager, chunk-info block, pool bitmaps and container superblock against `/dev/sdc` at XID 1 (`/tmp/.../smx.py`-style dump; keep the scripts in `sys/fs/apfs/tools`).
- [ ] Bisect on the same disk with the formatter: format at several sizes (for example by shrinking the GPT partition) and record which sizes the kernel accepts. The 14.5 GB case was accepted, the 1.8 GB case is not.
- [ ] Capture the whole kernel log of a failing mount (not only the apfs lines) and run `fsck_apfs -n` on the same disk. `fsck_apfs` and the kernel do not apply the same rules.

Checkpoint ring sizes (the new page `documentations/web/apfs-driver/pages/checkpoint-rings.html` explains the rings):

- [ ] `compute_layout` in `sbin/newfs_apfs/newfs_apfs.c` picks the descriptor ring by size band (8, 24 or 100 blocks) and the data ring as block count / 256 clamped to 32..16384. Both are calibration on two disk sizes, not a derivation. macOS uses 9,488 data blocks at 3,789,686 blocks where the formula gives 14,803. Replace both with a calculation from the requirements (fall-back checkpoints x blocks per checkpoint; two full sets of ephemeral objects including `sfq_tree_node_limit` nodes) with the disk size only capping the result. Check the result against `nx_ephemeral_info[0]`.
- [ ] Add a check to `apfs_audit.py --macos-lint` that the rings satisfy the requirements in the page (old and new checkpoint fit in each ring, no overlap with block 0, the pool or the main area).
- [ ] Unit test for `compute_layout`: for a range of block counts (from the smallest accepted size to the largest the formatter supports) the rings satisfy the requirements and do not overlap.
- [ ] Decide what the reclaim gate in `apfs_tx_commit` should guarantee, given a small descriptor ring (24 blocks keep about 12 checkpoints) and macOS's roughly 30-commit delay on its own frees.

Earlier log (`~/Downloads/logs-for-latest-cs-write-activity.txt`, a 14.5 GB disk, XIDs up to 98):

- macOS rejected XIDs 98 to 90 and mounted XID 89 or 94 as an unclean unmount, and later could not load the reaper (`0x80000011`) of XIDs 95 to 97. The failures are `omap_recent_sanity_callback` returning 22 for object map records (for example oid 15303 at XID 98, paddr 0x3bcc) and `obj_init: wrong object - wanted oid 0x3bd1 type 0x4000000b:0x0 xid 0 - got oid 0x3bd1 type 0x40000002:0xb xid 98`. The second one means an object expected to be an object map block (type `0xb`) is a B-tree root with the object-map subtype.
- Hypothesis, not shown: B-tree nodes created by a split get their block address as oid (`apfs_btree_insert_record`, root split and non-root split), where the spec gives a new virtual object an oid from `nx_next_oid`. A conversion of the root-split path was started and reverted because no evidence tied it to these records, and converting only one of the split paths would leave two naming schemes.
- [ ] Get `/dev/sdc2` of that disk (not attached now) and decode oid 15303 at XID 98 in the volume object map, and the object at 0x3bd1, to see which writer produced them. Check whether the kernel that wrote it included the `apfs_btree_node_oid` fix.

## Main free-queue node limit: macOS scales it, we wrote a fixed 512 (2026-12-28, fix made, not yet confirmed on a Mac)

Evidence (reference disks the user formatted on macOS, read offline): `~/Downloads/twogiga.img` (modern macOS, 482,806 blocks), `2GIG-fresh-formatted-case-sensitive.img` (older macOS, same size), `wristband-mac-formatted-initial-mounted.img` (older macOS, 64,086 blocks) and the earlier 14.5 GB `sdd-master.img`. Both 2 GB macOS disks have `sm_fq[1].sfq_tree_node_limit` 213. The wristband disk has 15. Only the 14.5 GB disk has 512.

| Container | Chunks | Main queue limit | Data ring | Descriptor ring | Pool blocks |
|---|---|---|---|---|---|
| 64,086 blocks (macOS) | 2 | 15 | 332 | 8 | 9 |
| 482,806 blocks (macOS, two disks) | 15 | 213 | 1,892 | 24 | 48 |
| 482,806 blocks (`newfs_apfs`) | 15 | 512 (was) | 1,885 | 24 | 48 |
| 3,789,686 blocks (macOS) | 116 | 512 | 9,488 | 100 | 351 |

A byte diff of the space manager block of `twogiga.img` (XID 30) and of the `newfs_apfs` image (XID 1) shows these differences only: counters and XIDs, the pool bitmap ring state, and the main queue limit (213 against 512). Nothing else static differs. `newfs_apfs` wrote 512 for every size. The macOS kernel rejected the space manager of every checkpoint of a 1.8 GB `newfs_apfs` disk (`spaceman_sanity_check:279`) and accepted a 14.5 GB one, which is the size where 512 is also what macOS writes. This is the first difference found that fits that split. It is not proven to be the cause.

Changed: `compute_layout` in `sbin/newfs_apfs/newfs_apfs.c` sets the limit from the chunk count (15 at 2 chunks or fewer, 213 at 15 chunks, cap 512; a line fitted to those two small sizes, not derived). `apfs_fq_limit_main` in `sys/fs/apfs/apfs_subr.c` uses the same rule when a disk's slot has no limit. An existing limit is always carried forward. `apfs_audit.py --macos-lint` has a new rule `SM-FQ-LIMIT` (14 rules now) and self-test fixtures. New tests: `fq_limit_scales` in `tests/sbin/newfs_apfs/t_newfs_apfs.sh` (fails against the old formatter) and extra checks in `tests/fs/apfs/t_spaceman_fq.c` (fails against the old fallback).

Test image for the Mac: `~/apfs-compat/2gig-newfs-fqlimit213-fresh.img` (fresh `newfs_apfs -s -v TWOGIG`, XID 1, passes all 14 lint rules and the block audit). `~/apfs-compat/2gig-netbsd-fqlimit213.img` is the user's older NetBSD image with only the limit patched. It still has the old B-tree table length, so `BTN-TABLE` fails there; use the fresh one.

- [ ] Mac test: run `apfs_mac_test.sh -n run 2gig-newfs-fqlimit213-fresh.img` and mount it. Compare with the earlier result for a 512 limit on the same size. Send `fsck.txt`, `apfs-log-*.txt` and `summary.txt`.
- [ ] If it still fails with `spaceman_sanity_check:279`, the limit was not the rule. Next candidates: the data ring (macOS 1,892 blocks, we write 1,885 at this size), and the 7 blocks that shift the pool bitmap ring and pool base.
- [ ] Format several sizes on macOS (for example 128 MiB, 256 MiB, 512 MiB, 1 GB, 4 GB, 8 GB), dump each before mounting and record the limit, data ring and descriptor ring. Two small points do not give a formula. Replace the fitted line in `compute_layout`, `apfs_fq_limit_main` and `fq_limit_model` in `apfs_audit.py` once the rule is known.
- [ ] macOS's data ring (332, 1,892, 9,488 blocks) is not `blocks / 256` (we write 1,885 at the middle size). Compare the three points with the limit to see whether the data ring is derived from the limit.
- [ ] `sdd-master.img` XID 672 was written by an old driver that zeroed the limit; a commit now heals it with the size-based value. Add a check of that on an image.


## Volume counters are maintained inside the transaction (2026-12-28, changed, not run in a kernel or on a Mac)

Evidence: Mac run `~/Downloads/run-20261228-143157/` (macOS 26.6.2, fresh `newfs_apfs -s` 2 GB image at XID 1): `fsck_apfs -n` is clean except `apfs_fs_alloc_count is not valid (expected 5, actual 6)`. The container, space manager, object maps and fsroot load, and the volume mounts. The driver never wrote the three volume block counters, so every commit left them stale.

What macOS counts (read offline from `~/Downloads/twogiga.img`, macOS-formatted, XID 30): the volume owns 239 blocks (222 file data, 12 file-tree nodes, 1 extent-ref node, 1 snapshot node, 1 object map, 1 object map node, 1 volume superblock) and stores `apfs_fs_alloc_count` 238. So every volume block except the superblock is counted. A fresh volume owns 5 of them, which is what `fsck_apfs` expected. `apfs_num_files` (92) matches a recount; `apfs_num_directories` (15) counts only user directories (17 directory inodes minus the root and private directory). `apfs_total_blocks_alloced` 351 minus `_freed` 129 is 222, not 238, so those two follow a rule not yet understood; the driver keeps them as running event totals.

Changed:
- `newfs_apfs.c`: `APFS_VOL_OWN_BLOCKS` is 5, written to `apfs_fs_alloc_count` and `apfs_total_blocks_alloced` (the alloced value is a guess; macOS's value at format time is not known).
- `apfs.h`, `apfs_subr.c`: `apfs_tx_t` has `tx_vol_alloced`, `tx_vol_freed` and `tx_uncounted`. `apfs_tx_alloc_block` and `apfs_free_queue_add` add to them, except for container-owned blocks (container object map in `apfs_omap_update`, and everything after `apfs_tx_stage_superblock` starts: volume superblock copy, space manager, checkpoint objects). `apfs_tx_stage_superblock` applies them with `apfs_sb_count_blocks` to the volume superblock it writes. `apfs_tx_abort` restores the superblock snapshot, so every counter rolls back.
- Object counters, `apfs_sb_count_object`: symlinks use `apfs_num_symlinks` (was `apfs_num_files`); unlink picks the counter from the removed inode's file type; mkdir and rmdir use `apfs_num_directories`.
- New `apfs_parent_adjust`: create, mkdir, symlink, unlink, rmdir and rename now update the parent directory's `nchildren`, `mod_time` and `change_time` in the same transaction (only create did before).
- `apfs_audit.py`: new `VOL-COUNTERS` check (blocks owned, files, directories, symlinks, other) with self-test fixtures. Clean on `twogiga.img` and on fresh `newfs_apfs` images of 1, 2 and 15 GB, case-sensitive and not.
- Tests: `tests/fs/apfs/run_t_vol_counters.sh` cuts `apfs_sb_count_blocks` and `apfs_sb_count_object` out of the driver (30 checks; 2 fail against a copy that counts symlinks as files).

- [ ] Mac run: format with the new `newfs_apfs`, run `fsck_apfs -n`; the `apfs_fs_alloc_count` warning must be gone. Then write on NetBSD, dump, and run `apfs_audit.py` (`VOL-COUNTERS` must pass) and `fsck_apfs -n` again.
- [ ] Disks written by older drivers keep stale counters. `VOL-COUNTERS` reports them; decide whether the driver should recompute at mount (needs a walk of the file tree) or only report.
- [ ] `apfs_total_blocks_alloced` and `_freed`: macOS's values at format time and the rule behind `alloced - freed` (351 - 129 = 222 against 238 owned) are unknown. Format a disk on macOS and dump XID 1 and a few later XIDs.
- [ ] `apfs_next_doc_id` and the inode write generation counter are not advanced. They are not due while the driver writes no document-id extended field; revisit if a macOS check names them.
- [ ] A directory inode's `nchildren` counts entries; macOS also keeps `nlink` of a directory equal to it. Check against macOS after an `rmdir`.
- [ ] `apfs_unlink_entry_tx` of a hard-linked inode (nlink above 1) only lowers `nlink`; the parent loses a child, the object counters stay. Confirm macOS counts a hard link once.
- [ ] Host test that drives `apfs_tx_alloc_block` / `apfs_free_queue_add` with `tx_uncounted` set (the helpers are tested, the call-site wiring is not).
- [ ] `apfs_btree_insert_record`, root split of a parent: three `apfs_tx_alloc_block` and three `apfs_getblk` results are discarded (lines near the parent split). Fixed in the split rework below.

## Object ids the write path creates: audit (2026-12-28, read from the code, not run)

| Object | Where | Oid source | Verdict |
|---|---|---|---|
| New inode, dstream id record, drec `file_id`, extent records | `apfs_create_file`, `apfs_create_dir`, `apfs_create_symlink` | `apfs_next_obj_id`, incremented in the same transaction, rolled back by `apfs_tx_abort` | correct |
| Rewritten leaf, no split, virtual tree (file tree) | `apfs_btree_insert_record`, `apfs_btree_remove_record` | keeps its virtual oid (`apfs_btree_node_oid`), mapping through `apfs_omap_update` (prunes older records) | correct |
| Rewritten root (key count, longest key) | `apfs_btree_root_adjust_key` | keeps the root's virtual oid, mapping through `apfs_omap_update` | correct |
| Rewritten node of a physical tree (object map tree) | insert and remove paths | its own block address | correct |
| Object map block copy | `apfs_omap_update` | its own block address; `nx_omap_oid` / `apfs_omap_oid` follow | correct |
| Volume superblock copy | `apfs_tx_stage_superblock` | the volume's virtual oid, mapped in the container object map at the commit XID | correct |
| Ephemeral objects | `apfs_tx_stage_ephemerals` | their own oids, stamped with the commit XID | correct |
| New left and right node on a root split, virtual tree | `apfs_btree_insert_record` | block address in the header, in the object map record and in the parent's child pointer | **deviation** |
| Left and right node on a non-root leaf split, virtual tree | same | block address; the old leaf's virtual oid is dropped, its object map record stays pointing at a freed block | **deviation** |
| Copied parent on the path of a split, virtual tree | same, parent loop | block address in header, mapping and grandparent pointer | **deviation** |
| Left, right and new root when a parent splits | same | block address | **deviation** |
| Non-root parent that overflows | same | not implemented, returns `ENOSPC` after the leaf was written | open (fails loudly) |

The deviations match the old macOS log (`~/Downloads/logs-for-latest-cs-write-activity.txt`, recorded above): object map records with oids such as 15303 (0x3BC7, a block address) were rejected by `omap_recent_sanity_callback`. A virtual oid must be below the container's `nx_next_oid`, and tree nodes take it from there: on macOS's `twogiga.img` `nx_next_oid` is 1042 and the volume object map holds oids 1028 to 1041, while `apfs_next_obj_id` (the inode counter) is 189, a separate namespace. Physical trees (object map tree, extent reference and snapshot trees if the volume declares them physical) correctly use the block address. The decisive test is a file-tree split on a real disk.

Fixed (2026-12-28, not run in a kernel or on a Mac): new `apfs_btree_new_oid` in `apfs_subr.c` (in the host-tested APFS_OMP block). Every split site of `apfs_btree_insert_record` now takes the oid of a *new* node of a virtual tree from the container's `nx_next_oid` (persisted by the commit's copy of `am_nx`, restored by `apfs_tx_abort`), keeps the old oid for a node that replaces another (left half of a leaf split, copied parents), stores oids, not block addresses, in the parents' child pointers, and records every mapping through `apfs_btree_update_mapping`. Physical trees still use the block address. The ignored return values in the parent split are now checked. `apfs_audit.py` has a new `OMAP-OID` problem (object map oid at or above `nx_next_oid`; reproduces the old macOS rejection, silent on `twogiga.img` and fresh `newfs_apfs` images); `t_omap_prune.c` checks `apfs_btree_new_oid` (48 checks).

- [ ] Real-disk test of a file-tree split: create enough long-named files in one directory to split the root leaf (a 4 KB node holds about 40 such records), unmount, dump, run `apfs_audit.py --macos-lint` (expect no `OMAP-OID`, `OMAP-STALE`, `PHYS-OID`), then `fsck_apfs -n` on the Mac.
- [ ] Interior (non-root) node splits are still not implemented and fail with `ENOSPC` after the leaf was written and mapped; the transaction aborts, so nothing is published. Implement them so tree depth never limits the file count (`AGENTS.md`).
- [ ] The root's `bt_node_count` is raised by 2 on a root split and by 1 per copied parent, but a split of a non-root leaf adds one node (the right half) and nothing updates the root count when the parent is not the root. `fsck_apfs` checks `bt_node_count`; verify on a disk with a depth-3 tree.
- [ ] A host test that drives `apfs_btree_insert_record` through a leaf split on a mock tree (the oid rules are tested, the splice of pointers is not).
- [ ] Extent-reference and snapshot trees: `newfs_apfs` writes them as physical trees. Confirm on a macOS disk, and that the driver never splits them.

## The commit refuses to publish a checkpoint macOS would discard (2026-12-28, changed, not run in a kernel or on a Mac)

New in `apfs_subr.c`: `apfs_tx_selfcheck` runs in `apfs_tx_commit` after the last staging step and before the checkpoint map is written. On a failed rule it logs `apfs: DATA NOT WRITTEN: tx_commit xid=... refused, rule failed: ...`, aborts the transaction and returns `EIO`; the previous checkpoint stays the newest. The rules are in `apfs_commit_rules` (host-tested, 24 checks, `tests/fs/apfs/run_t_commit_rules.sh`):

- `nx_next_oid` and `apfs_next_obj_id` never go backwards;
- every oid put in an object map by the transaction is below `nx_next_oid` (`tx_max_omap_oid`);
- `apfs_total_blocks_alloced`, `apfs_total_blocks_freed` and `apfs_fs_alloc_count` moved by exactly the blocks the transaction allocated and freed (`tx_vol_alloced`, `tx_vol_freed`);
- the volume and container superblocks name the object map copy this transaction wrote (`tx_vol_omap_paddr`, `tx_cont_omap_paddr`).

`apfs_omap_update` also refuses (`EIO`, same log prefix) to record a mapping of a block the transaction did not allocate (`apfs_tx_owns_block`).

- [ ] A false alarm would stop good writes, and none of this ran in a kernel. On the first write test watch the NetBSD log for `DATA NOT WRITTEN: tx_commit` and `omap_update ... did not write`; if one appears on a healthy disk, the rule is wrong, not the disk. Send the line.
- [ ] A disk written by the old driver can hold node oids at or above `nx_next_oid` (the old split code used block addresses). A commit that updates such a node is refused, so that disk becomes unwritable until repaired. Decide whether a mount-time repair should raise `nx_next_oid` above the highest oid in the object map (macOS has already rejected such checkpoints).
- [ ] Rules not checked yet: each object counter moved by the transaction's own created and removed object counts; every object map record points at a block that is still allocated at the commit; `bt_node_count` of every tree root.

## Next live test (2026-12-28)

- [x] Fresh `newfs_apfs -s` 2 GB image on macOS 26.6.2 (`~/Downloads/run-20261228-143157/`): `fsck_apfs -n` clean except `apfs_fs_alloc_count` (expected 5, actual 6); mounts. Recorded in `documentations/macos-compat-testing.md`, "Fourth Mac run".
- [ ] Run the run sheet in `documentations/macos-compat-testing.md` ("Run sheet: format, write, unmount, dump, check, then a second session"): format, 50 long-named files, mkdir, symlink, delete, unmount, dump B, audit and lint, Mac `fsck_apfs -n` and file check, Mac write, NetBSD session 2 (dump C, D), Mac again. It tests everything marked "not run in a kernel or on a Mac" in the three 2026-12-28 sections above (counters, split oids, commit self-check).
- [ ] Open after that run: interior node splits, mount-time repair of disks written by older drivers (stale counters, oids at or above `nx_next_oid`), the macOS rule for `apfs_total_blocks_alloced` and `_freed`, the spill list durability, and the unit tests listed in the sections above.

## Truncate and write keep file tails clean (2026-12-28, changed, not run in a kernel or on a Mac)

Found by reading the code after the Mac run `~/Downloads/result1/` (files created on NetBSD were visible and editable on macOS; odd characters seen in vim, not reproduced, on-disk sizes and data were clean):
- `apfs_truncate_file_extents` set the kept extent's length to the exact new size (not a block multiple; macOS writes whole blocks only) and never cleared the part of the last block past the new end of file. Growing the file again, or writing past the end, could show the old bytes.
- `apfs_truncate_file` did not store the extent tree root back into the volume superblock after the extents changed, did not restore the inode fields on a failed commit, and logged nothing on failure.

Changed:
- `apfs_subr.c`: helpers between `APFS_EXT_BEGIN` and `APFS_EXT_END` (`apfs_ext_trim_plan`, `apfs_block_data_end`, `apfs_tail_is_zero`). A kept extent ends on a block boundary, blocks wholly past the new size are queued as frees, and an extent from an older driver with a length that is not a block multiple is rounded up to the blocks it owns.
- New `apfs_zero_file_tail`: copy-on-write of the last partial block with the tail zeroed; the replaced block goes through `apfs_extent_replace` (queued as a free). A block whose tail is already zero, or a hole, costs nothing. It runs when a file shrinks (at the new size) and when it grows (at the old size).
- `apfs_truncate_file`: stores the new root, restores size and times if the update or the commit fails, logs `apfs: DATA NOT WRITTEN: truncate ...`.
- `apfs_vop_write` (`apfs_vnops.c`): a partial-block write copies only the bytes below the old end of file from the old block and zeroes the rest.
- Tests: `tests/fs/apfs/run_t_extent_trunc.sh` (118 checks on the real helpers plus an in-memory file; 3 and 6 checks fail against copies of the driver with the old trimming and the old block copy). Rump tests `apfs_truncate_shrink_grow_zeroes` and `apfs_write_past_end_zero_fill` in `t_vfs_rw.c`.
- Run sheet for the remaining gaps: `documentations/test-plan-remaining-gaps.md`.

- [ ] The rump tests were only syntax-checked with stub headers (no ATF or rump here). Run them: `cd tests/fs/apfs && make && atf-run t_vfs_rw`.
- [ ] Run `documentations/test-plan-remaining-gaps.md` (T0 to T8) and send back the files it lists.
- [ ] The host test models the extent tree and the block store; it does not drive the real B-tree. A kernel-side test that truncates a file whose extents span a leaf split is still missing.
- [ ] `apfs_truncate_file_extents`, `apfs_extent_replace` and `apfs_remove_file_extents` key the extents by the inode id (`a_oid`). A macOS version-history inode shares its data stream (`private_id`) with another inode (decoded on `sdc1`: inodes 240 and 251 share data streams 192 and 193). Truncating or overwriting such a file would free or rewrite extents the other inode still uses. Look the extents up by `private_id` and check the data stream's reference count before freeing.
- [ ] The extent value's `crypto_id` and the data stream's allocated size (`alloced_size` in the inode's data-stream field) are not updated by truncate; macOS records 4096 per block. Check `apfs_dstream_fill` after a shrink.
- [ ] A truncate that grows a file leaves a hole (no extent). macOS reads it as zeros; confirm `fsck_apfs -n` accepts a data-stream size larger than the extents.
- [ ] The odd characters seen in vim are not explained. T6 of the test plan asks for the side, the file and the bytes.
