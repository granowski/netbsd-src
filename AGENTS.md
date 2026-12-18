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

Bad (counter-example, do not copy): in `apfs_vfsops_sync` (`sys/fs/apfs/apfs_vfsops.c`, line 719), the result of `VOP_FSYNC` is discarded. A failed sync is silently treated as success.

```c
VOP_FSYNC(amp->am_devvp, cred, FSYNC_WAIT, 0, 0);
```
