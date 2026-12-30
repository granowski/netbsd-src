# APFS data-integrity risks: filesystem implementor handoff

These are unresolved findings from source review, not demonstrated fixes or a
complete audit. Do not rely on the current writer to populate valuable images
until the relevant issues are resolved and verified. Rump reuse does not remove
the driver's correctness requirements.

## Block accounting and crash recovery

- [ ] **Persist overflow frees across crashes.** `apfs_tx_commit` places
  overflow frees on the in-memory `am_spill` list after checkpoint publication;
  a crash before a later transaction drains it can lose those frees and leak
  blocks. `apfs_free_spill_destroy` reports remaining leaked blocks, and forced
  unmount can proceed after sync failure. See `sys/fs/apfs/apfs_subr.c`
  (`apfs_tx_commit`, `apfs_free_spill_destroy`) and
  `sys/fs/apfs/apfs_vfsops.c` (unmount and sync). Design durable accounting
  before publication, including error paths; do not drop overflow or merely log
  a leak. Test overflow, sync and unmount failures, and crash recovery around
  publication and subsequent drain.
- [ ] **Protect shared extents and snapshots.** `apfs_extent_replace` queues
  overlapping physical blocks for freeing without consulting extent-reference
  or snapshot ownership. A shared block may therefore be freed while still
  referenced. See `sys/fs/apfs/apfs_subr.c` (`apfs_extent_replace`) and
  `sys/fs/apfs/apfs.h` (extent-reference and snapshot metadata). Implement
  ownership accounting or reliably reject every affected volume and file
  before mutation. Test replacement and deletion with shared data and snapshots.
- [ ] **Account for every copy-on-write outcome.** Check replaced blocks and
  blocks allocated but not used, including transaction aborts and tree updates.
  Blocks must remain referenced, free, or durably queued until safe to free;
  allocation failures and transaction size limits must not abandon blocks.

## Checkpoint and error handling

- [ ] **Fail closed on incomplete checkpoint metadata.** `apfs_tx_begin` skips
  failed reads and invalid inherited checkpoint map blocks; `apfs_tx_commit`
  can continue after a previous superblock read failure and zero its tail. See
  `sys/fs/apfs/apfs_subr.c` (`apfs_tx_begin`, `apfs_tx_commit`). Validate required
  inherited maps and the previous superblock before publishing; test read errors,
  invalid metadata and recovery without publication of incomplete state.
- [ ] **Resolve post-publication error ambiguity.** A flush failure after the
  checkpoint write can return an error despite advancing mount state, while
  `apfs_vop_write` restores cached inode fields on commit error. See
  `sys/fs/apfs/apfs_subr.c` (`apfs_tx_commit`) and
  `sys/fs/apfs/apfs_vnops.c` (`apfs_vop_write`). Define and handle the
  committed-but-durability-unknown outcome, reconcile cached state, and avoid
  unsafe retries. Inject write and flush failures before and after checkpoint
  publication and verify both immediate and recovered state.
- [ ] **Preserve write ordering and report I/O errors.** Any userspace adapter
  must preserve the existing pre- and post-superblock flush ordering, handle
  partial I/O, propagate failures, serialize transactions and enforce exclusive
  image access. Verify failure handling on write, sync and close; do not treat
  successful mounting or ordinary shutdown as crash-safety evidence.

## Capacity and validation

- [ ] **Handle limits without corruption.** Interior B-tree splits can return
  `ENOSPC`, and writes currently require a contiguous allocation; see
  `sys/fs/apfs/apfs_subr.c` and `sys/fs/apfs/apfs_vnops.c`. Test these failure
  paths for complete rollback and block accounting, including fragmented space
  and tree growth.
- [ ] **Add targeted tests.** Cover allocation, replacement and freeing for
  each changed tree update, unused allocations, aborts, shared extents, spill
  overflow, corrupted metadata and injected I/O failures. Test recovery from
  interruptions at both flush boundaries on disposable images.
- [ ] **Audit real images.** Run `python3 sys/fs/apfs/tools/apfs_audit.py
  --selftest` and audit images after allocation, freeing, tree, space-manager or
  checkpoint changes, including recovered and populated images. Any `LEAK`,
  `DANGLING`, `FREED-USED`, `DOUBLE-FREE`, or `ORPHAN-EPH` finding blocks
  completion. Verify contents independently as well; accounting alone does not
  establish data correctness.

The Linux population API, CLI and APFS live image remain unimplemented; see
`NEXT-STEPS-BOOTING.md` for integration and boot work. No risk above is marked
resolved by this document.

## Validation follow-up

- [ ] Provide disposable APFS images with snapshots and cloned extents and a
  NetBSD kernel or rump environment with device I/O fault injection. Exercise
  checkpoint read failures and corruption, replacement and deletion, recovery,
  independent content checks, and accounting audits before completing the first
  integrity task. The host helper tests do not exercise kernel recovery.
