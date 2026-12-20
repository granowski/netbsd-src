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
- [ ] Queue slots (changed, not run in a kernel): the driver used to write its pending frees into `sm_fq[0]` (`SFQ_IP`) and to reap the whole of macOS's `sm_fq[0]` into the chunk bitmaps. macOS keeps only internal pool blocks in `sm_fq[0]` and main-area blocks in `sm_fq[1]` (`SFQ_MAIN`). Evidence from `/dev/sdc2` (macOS XID 509, then NetBSD XIDs 510 and 511, overwritten by macOS XID 510): NetBSD's chunk 0 bitmap had 96 pool blocks (9875 to 9971, the exact entries of macOS's `sm_fq[0]` tree 1027) cleared at XID 510, and the chunk 0 free count rose from 22546 to 22616, although macOS never touches chunk 0. The 560 blocks cleared in chunks 0 to 2 were exactly the entries of macOS's two queues, no more and no fewer. `apfs_spaceman_tx_update` now walks `sm_fq[0]` first. A queue whose entries all lie in `[sm_ip_base, +sm_ip_block_count)` is kept as it is, with its tree mapping, and the driver's own queue goes to `sm_fq[1]`. A queue with entries outside the pool (written by an older build of this driver) is reaped as before. The mount-time scan no longer lets slot 0 hold back ring-slot reuse. This is the best concrete spec mismatch found in NetBSD's own commit, not a proven reason for macOS to reject it, because macOS overwrote NetBSD's container superblocks and checkpoint maps.
- [ ] Verify the queue-slot change on a kernel: format on macOS, write on NetBSD, unmount, dump before macOS touches the disk. Expect `sm_fq[0]` unchanged from macOS's, `sm_fq[1]` holding NetBSD's frees, chunk 0's free count unchanged, and `apfs_audit.py` reporting no POOL-FREE or WRONG-QUEUE line.
- [ ] Unit test for the queue-slot rules: a pool-only `sm_fq[0]` is preserved with its mapping, a mixed or main-area `sm_fq[0]` is reaped, an unreadable `sm_fq[1]` sends the frees to the spill list, and the oldest-XID scan ignores slot 0.
- [ ] A preserved pool queue is never reaped, so the pool bitmap and its free list are never advanced, and macOS's pending pool frees stay in the queue until macOS reaps them. A pool queue tree with interior nodes keeps all free-queue mappings, because the nodes are not enumerated. Decide whether the driver should maintain the pool bitmap (`sm_ip_bm_*`, 16 rotating copies, free head and tail), or keep leaving it to macOS.
- [ ] `apfs_audit.py` gained POOL-FREE (a pool block free in the chunk bitmaps) and WRONG-QUEUE (slot 0 entry outside the pool, slot 1 entry inside it). On the older NetBSD image `~/Downloads/sdc2.img` (XID 90) POOL-FREE reports 94 blocks. Add the two checks to `--selftest`.
- [ ] NetBSD writes the chunk-info block and chunk bitmaps into the main area (block 9972 and 9973 to 9992 at XID 393). macOS keeps them in the internal pool (`sm_ip_base` 9605, `sm_ip_block_count` 351), and the pool bitmap (`sm_ip_bm_*`) tracks them. NetBSD leaves the pool bitmap unchanged, so macOS may see pool blocks as in use that nothing references, and the new blocks as outside the pool. Decide whether to allocate these from the internal pool.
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
- [ ] Space manager layout, not changed. On a macOS-formatted disk the chunk-info blocks, the chunk bitmaps and the free-queue nodes live in the internal pool (`sm_ip_base`, `sm_ip_block_count`, tracked by the pool bitmap `sm_ip_bm_*`), and the main-area frees go to `sm_fq[SFQ_MAIN]`. NetBSD allocates them in the main area, leaves the pool bitmap and its free head and tail untouched, and queues frees in `sm_fq[SFQ_IP]`. The reference lists these fields but says nothing about how the pool is used, so the macOS behaviour is only known from disk dumps. Before changing it, decode the pool bitmap and its free list across several macOS commits, write the audit check, and only then change the allocator.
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
