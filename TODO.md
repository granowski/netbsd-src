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
