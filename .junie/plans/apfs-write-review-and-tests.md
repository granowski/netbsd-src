---
sessionId: session-261116-102052-ofng
---

# Requirements

### Overview & Goals
Review and complete read-write filesystem support in `sys/fs/apfs`, identify and eliminate the cause of process freezes/lock-ups during file writes, and build comprehensive unit and integration test coverage verifying read-write functionality against the Apple File System specification.

### Current Implementation Assessment
The codebase has implemented the foundational read-write architecture:
- **Space Manager & In-Memory Reservations:** Implemented in `sys/fs/apfs/apfs_subr.c` (`apfs_resv_alloc`, `apfs_resv_free`, `apfs_validate_spaceman`).
- **Transactions & COW Block Allocation:** Implemented in `apfs_tx_begin`, `apfs_tx_alloc_block`, `apfs_tx_commit`, `apfs_tx_abort`.
- **Space Manager Checkpoint Commit:** `apfs_spaceman_tx_update` updates CIBs, bitmap blocks, and top-level Space Manager metadata.
- **OMap & B-Tree Updates:** Single-node COW insertion/deletion (`apfs_btree_insert_record`, `apfs_btree_remove_record`, `apfs_omap_update`).
- **Basic File Creation & Extent Writes:** `apfs_create_file`, `apfs_write_file_extent`, `apfs_vop_create`, `apfs_vop_write`.

### Identified Lock-up Causes & Deficiencies
1. **Strategy Infinite Loop / Kernel Lock-up:** In `apfs_vop_strategy()`, if `bp->b_blkno != bp->b_lblkno`, the function calls `VOP_STRATEGY(vp, bp)` on `vp` (the file vnode) instead of redirecting the translated block I/O to the underlying device vnode (`amp->am_devvp`), causing infinite kernel recursion and hanging the thread in an uninterruptible state.
2. **Per-Block Transaction Thrashing & Lock Inversion:** `apfs_vop_write()` wraps every single block in an independent transaction (`apfs_tx_begin` / `apfs_tx_commit`), synchronously committing checkpoints, holding `amp->am_lock` while the vnode lock is held, and locking buffers on `amp->am_devvp`.
3. **Missing Inode and DStream Metadata Updates:** `apfs_vop_write()` inserts extent records but fails to update the inode record (`j_inode_val_t`), data stream xfield (`j_dstream_t`), or `uvm_vnp_setsize()`.
4. **B-Tree Node Splitting Missing:** When leaf nodes fill up, `apfs_btree_insert_record()` returns `ENOSPC` instead of splitting the node into sibling leaves and elevating a new root.
5. **Missing VFS Mutation Operations:** `rename`, `symlink`, and full truncation lifecycle need comprehensive implementation.

### Scope
- **In Scope:**
  - Fix `apfs_vop_strategy()` and refactor `apfs_vop_write()` to use batched transactions and proper UBC synchronization.
  - Implement B-Tree node splitting (`BTNODE_ROOT` and non-root leaves) with parent index updates.
  - Update inode and data stream metadata on disk upon write.
  - Complete truncation, rename, and symlink operations.
  - Add extensive unit tests in `tests/fs/apfs/t_spaceman.c` and ATF/RUMP integration tests.
- **Out of Scope:**
  - Encrypted APFS volume mutation (Keybag / MKB modifications).
  - Fusion Drive / multi-device tiering.
  - Snapshot rollback / creation.

# Technical Design

### Current Architecture & Flaws
- In `sys/fs/apfs/apfs_vnops.c`:
  - `apfs_vop_strategy()`:
    ```c
    if (bp->b_blkno == bp->b_lblkno) {
        error = VOP_BMAP(vp, bp->b_lblkno, &vp, &bp->b_blkno, NULL);
        ...
    }
    return VOP_STRATEGY(vp, bp);
    ```
    If `bp->b_blkno != bp->b_lblkno`, `vp` remains the regular file vnode, triggering recursive calls to `apfs_vop_strategy` and hanging the calling process.
  - `apfs_vop_write()` loops over `uio->uio_resid` executing `apfs_tx_begin()` and `apfs_tx_commit()` for every 4KB block, causing severe transaction churn, buffer lock contention, and failure to update inode metadata.

### Proposed Architecture & Solutions

#### 1. Fix Strategy and VFS Block I/O Dispatch
- In `apfs_vop_strategy()`: Ensure that `bp` is always dispatched to `amp->am_devvp` after address translation via `VOP_BMAP`, and never recursively dispatched to `vp`.
- In `apfs_vop_bmap()`: Properly map file logical offsets to physical disk blocks using extent lookups in the filesystem B-Tree.

#### 2. Batched Transaction Write Pipeline
- In `apfs_vop_write()`:
  - Allocate a single transaction for the entire write operation (or large chunk batches).
  - Allocate required contiguous/multi-block extents via `apfs_tx_alloc_block()`.
  - Copy user data to buffers and write out data blocks.
  - Insert/update extent records in the object map / root tree.
  - Update the file's `j_inode_val_t` and `j_dstream_t` with new sizes and timestamps.
  - Commit transaction atomically once at the end of the write.
  - Update NetBSD page cache state using `uvm_vnp_setsize(vp, apnode->a_ino.uncompressed_size)`.

#### 3. B-Tree Node Splitting & Rebalancing
- In `sys/fs/apfs/apfs_subr.c`:
  - Implement `apfs_btree_split_leaf()` and `apfs_btree_split_node()`:
    - When node Table of Contents (TOC) space or data area is exhausted, allocate two new sibling blocks via transaction.
    - Partition entries evenly across left and right nodes.
    - If the node is `BTNODE_ROOT`, create a new root node containing pointers to the left and right children and set `BTNODE_ROOT` on the new parent.
    - If the node is an internal node, propagate the split and insert key upwards.

#### 4. Architecture Diagram
```mermaid
graph TD
    UserWrite["VFS write() / VOP_WRITE"] --> TxBegin["Begin Single Transaction (apfs_tx_begin)"]
    TxBegin --> ExtentAlloc["Allocate Extents (apfs_tx_alloc_block)"]
    ExtentAlloc --> DataWrite["Write File Data Blocks (apfs_bwrite)"]
    DataWrite --> TreeInsert["Insert Extents & Update Inode (apfs_btree_insert_record)"]
    TreeInsert --> NodeSplitCheck{"Node Full?"}
    NodeSplitCheck -- Yes --> BTreeSplit["Split Node & Elevate Root (apfs_btree_split)"]
    NodeSplitCheck -- No --> TxCommit["Commit Transaction & Checkpoint (apfs_tx_commit)"]
    BTreeSplit --> TxCommit
    TxCommit --> UBCSync["Update UBC Size & Vnode State (uvm_vnp_setsize)"]
```

### Affected Files
- `sys/fs/apfs/apfs.h`: Add B-tree split declarations, extent management helpers, and updated function prototypes.
- `sys/fs/apfs/apfs_vnops.c`: Fix `apfs_vop_strategy()`, `apfs_vop_write()`, `apfs_vop_setattr()`, `apfs_vop_rename()`.
- `sys/fs/apfs/apfs_subr.c`: Implement B-tree node split logic, inode update helper, multi-block extent writer.
- `tests/fs/apfs/t_spaceman.c`: Add comprehensive write, overwrite, truncation, and B-tree split tests.

# Testing

### Validation Approach
Verification consists of standalone unit tests in `tests/fs/apfs/t_spaceman.c`, cross-validation against Python reference tools, and end-to-end VFS/RUMP tests.

### Key Scenarios
1. **Multi-Block Write & Append:** Write data spanning multiple blocks (4KB, 16KB, 64KB, 1MB), verify extent allocation and file content integrity.
2. **Overwriting & Sparse Writing:** Overwrite data at non-zero offsets, seek beyond EOF, and verify data stream size consistency.
3. **B-Tree Node Splitting:** Insert hundreds of file extents and directory entries to force node splits, verifying tree traversal and key ordering.
4. **File Truncation:** Truncate files to smaller and larger sizes, verifying delayed-free tracking in `sm_fq[0..2]`.
5. **Transaction Abort & Immutability:** Inject errors during write/split operations and verify disk image remains 100% bitwise unchanged.
6. **VFS Strategy & Concurrency:** Verify multi-threaded read/write workloads run without deadlock or infinite recursion.

### Test Changes
- Extend `tests/fs/apfs/t_spaceman.c` with:
  - `test_btree_node_split_and_elevation()`
  - `test_multiblock_file_writes()`
  - `test_file_overwrite_and_truncation()`
  - `test_atomic_rename_and_symlinks()`
- Add ATF test suite for APFS VFS mount and write operations.

# Delivery Steps

### ✓ Step 1: Fix VFS write path and strategy recursion hang
Resolve the uninterruptible kernel lock-up and strategy recursion in `sys/fs/apfs/apfs_vnops.c`.

- Fix the recursion bug in `apfs_vop_strategy()` where non-matching `b_blkno` repeatedly invokes strategy on `vp` instead of redirecting translated block I/O to `amp->am_devvp`.
- Refactor `apfs_vop_write()` to consolidate multi-block writes into a single transaction per write request rather than thrashing transaction begin/commit per block chunk.
- Synchronize NetBSD UVM/UBC state via `uvm_vnp_setsize()` and ensure proper page cache flushing/invalidation during write operations.
- Update the on-disk inode record (`j_inode_val_t`), data stream xfield (`j_dstream_t`), and modified/change timestamps in the B-Tree upon write completion.

### ✓ Step 2: Implement B-Tree node splitting and tree rebalancing
Implement B-Tree node splitting and multi-level tree rebalancing when leaf and index nodes fill up.

- Implement `apfs_btree_split_node()` to split overflowing leaf nodes into two sibling nodes and insert pivot keys into parent index nodes.
- Handle root node splits (`BTNODE_ROOT`) by allocating new children and converting the root into an internal index node.
- Update `apfs_btree_insert_record()` and `apfs_btree_remove_record()` to handle variable-length records and multi-level tree height elevation.
- Wire OMap tree updates for newly created internal B-tree nodes.

### ✓ Step 3: Complete file truncation, rename, and symlink operations
Complete full file mutation lifecycle operations in `sys/fs/apfs/apfs_vnops.c` and `apfs_subr.c`.

- Enhance `apfs_vop_setattr()` / `apfs_truncate_file()` for both extending (sparse/zero-fill) and shrinking file extents with proper delayed-free registration in `sm_fq[0..2]`.
- Implement robust atomic file rename (`apfs_vop_rename()`) handling directory moving, source unlinking, and destination overwriting.
- Wire symbolic links (`apfs_vop_symlink()`, `apfs_vop_readlink()`) storing fast symlink targets in inode xfields or dedicated extents.
- Ensure proper lock ordering between `vnode` locks, `amp->am_lock`, and buffer cache locks across all mutating VOPs to prevent deadlocks.

### ✓ Step 4: Implement comprehensive write unit tests in test harness
Expand unit tests in `tests/fs/apfs/t_spaceman.c` to validate write functionality, node splits, and large file I/O.

- Add unit test cases for multi-block file writes across varying offsets and append mode (`O_APPEND`).
- Add stress tests for B-Tree node overflowing and splitting with hundreds of entries.
- Add test cases verifying file size expansion, partial truncation, and extent deallocation consistency.
- Validate that aborted transactions leave no leaked reservations or corrupted extents.

### ✓ Step 5: Add ATF/RUMP integration test suite for read-write filesystem
Create end-to-end VFS/RUMP tests to verify filesystem write operations, unmount/remount, and compatibility.

- Create ATF/RUMP test cases testing `open()`, `write()`, `lseek()`, `ftruncate()`, `rename()`, and `unlink()` on live mounted APFS volumes.
- Verify read-write mount enforcement (`-o rw`) and reject mutations on read-only mounts (`MNT_RDONLY`).
- Add durability tests validating clean unmount, remount, and bitwise validation against reference APFS tooling.