# Agent Guidelines

## Return Values Must Be Checked

Every value returned by a function or method must be checked, stored, or propagated. This includes error codes, return values, pointers, and booleans. Do not call a function and throw its result away.

When a call fails, do one of these:

- Propagate the error to the caller.
- Clean up the state you created so far, then propagate or stop.
- Log the failure with enough context to find it later.

Silently ignoring a failure is not allowed.

## Intentional Discards

If you really mean to discard a value, cast it to `void` and add a one-line reason comment on the same line or the line above. The snippet below is illustrative and is not taken from the tree:

```c
(void)VOP_UNLOCK(vp); /* error ignored: vnode is being reclaimed */
```

This form is the only accepted way to discard a value on purpose. It is greppable, so accidental discards stand out in review. Use it sparingly.

## File Systems Must Be Correct

A file system cannot be allowed to fail. A lost write, a dangling reference or a leaked block corrupts a user's data, so correctness comes before speed and convenience.

- Every disk block must be accounted for. A block is either free in the space manager, or referenced by live metadata, or queued in the free queue until the checkpoint that still uses it is gone. No block may be unaccounted for.
- A block that is allocated and never freed, or freed while still referenced, or referenced but never written, is a bug. Fix it in the change that finds it. Do not defer it, work around it, or note it as a known limitation.
- Every copy-on-write update must account for the block it replaces and for any block it allocated but did not use.
- No leaks are allowed. A leak is a block that is allocated in the bitmap and that nothing references and no free queue entry covers. Do not log a leak and carry on, do not cap a list or a tree and drop the excess, and do not accept an error path that abandons a block. A free that does not fit in one transaction must be carried to the next one (the mount's spill list), and `sync` and unmount must drain it. Fixed-size arrays and per-transaction caps may not decide whether a block is freed.
- Run the accounting audit, `sys/fs/apfs/tools/apfs_audit.py`, on an image after any change to allocation, freeing, tree updates, the space manager or the checkpoint code. It builds the set of blocks a checkpoint can reach and compares it with the bitmaps and the free queue. A result with a LEAK, DANGLING, FREED-USED or DOUBLE-FREE line, or an ORPHAN-EPH note, means the change is not finished. `apfs_audit.py --selftest` must pass.
- Logic must be shown to work by a unit test. If none exists for the code you change, add one, or if that is not yet possible, say so in the summary and record it as follow-up work. A test for the allocate, replace and free paths of each tree update is needed at some point.

## Scope

- Functions declared `void` are not affected by this rule, because they return nothing to check.
- The rule covers project-authored code in this repository.
- Vendored upstream code is not covered. This includes `external/` and `crypto/external/**/dist`. Do not change those trees to satisfy this rule.

## Examples From `sys/fs/apfs`

Good: in `apfs_tx_commit` (`sys/fs/apfs/apfs_subr.c`, around lines 4695-4699), the result of `apfs_getblk` is checked. On failure the transaction is aborted and the error is returned.

```c
error = apfs_getblk(amp, sb_paddr, &bp);
if (error != 0) {
	apfs_tx_abort(tx);
	return error;
}
```

Bad (counter-example, do not copy; this was the code in `apfs_vfsops_sync` before it was fixed, and the snippet is illustrative, no longer in the tree): the result of `VOP_FSYNC` is discarded. A failed sync is silently treated as success.

```c
VOP_FSYNC(amp->am_devvp, cred, FSYNC_WAIT, 0, 0);
```
