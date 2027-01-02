---
sessionId: session-261102-204506-46h5
---

# Requirements

### Overview & Goals
This plan defines the sequential implementation and qualification roadmap for the remaining milestones of the NetBSD APFS read-write driver:
1. **Milestone 8 (Delayed Frees, Deletion Queues, and Mutation Lifecycle):** Implement B-tree record deletion, directory creation/removal (`mkdir`, `rmdir`), unlinking (`remove`), file truncation/shrink, and delayed free queues / reaper mechanisms to safely recycle released blocks without risking premature reuse by active checkpoints.
2. **Milestone 9 (Explicit Opt-In Read-Write Mounting & VFS Synchronization):** Enforce strict read-only default mounting, enable read-write mode only with explicit user opt-in (`-o rw`), manage underlying device write permissions, and wire up `sync`, `fsync`, and clean unmount transaction flushes.
3. **Milestone 10 (Durability, High-Load Qualification, and Compatibility):** Subject the driver to intensive mutation workloads, power-loss/crash simulations, near-full capacity tests, and independent cross-platform verification to ensure rock-solid data integrity and compliance.

### Scope
- **In Scope:**
  - **B-Tree Record Deletion & Tree Compaction (Milestone 8):**
    - `apfs_btree_remove()`: Path-based record search, COW leaf node copying, Table of Contents (TOC) entry removal and compaction, key/value space reclaiming, and parent index key adjustments.
    - Node underflow, collapse, and sibling rebalancing mechanics.
  - **Filesystem Deletion & Directory Operations (Milestone 8):**
    - `apfs_vop_mkdir()` and `apfs_vop_rmdir()`: Directory inode creation, directory entry records (`j_drec_key_t` / `j_drec_val_t`), directory link count management, and directory emptiness validation.
    - `apfs_vop_remove()`: Unlinking file directory entries, decrementing inode link counts, retiring inodes when link count reaches zero, and freeing file data extents.
    - `apfs_vop_setattr()` & `apfs_truncate()`: File shrinking and expansion, freeing extents past EOF, and partial-block zeroing.
  - **Delayed Free Queues & Reaper Mechanism (Milestone 8):**
    - Space Manager free queues (`sm_fq[0..2]`): Staging freed block spans across transaction boundaries so blocks are not reused while older checkpoints remain active.
    - Generational queue rotation and bitmap bit clearing (`0` = free) upon checkpoint retirement.
    - Reaper object (`OBJ_REAPER`, `reaper_phys_t`) handling for asynchronous bulk deletion tracking.
  - **Explicit Opt-In Read-Write Mount & VFS Lifecycle (Milestone 9):**
    - Default read-only mounting (`MNT_RDONLY`); require explicit `-o rw` flag for read-write access.
    - Device write permission management: opening device vnode with `FWRITE` only when mounted read-write on validated single-device containers.
    - `apfs_vfsops_sync()` and `apfs_vop_fsync()`: Flushing active transaction buffers, advancing checkpoint descriptors, and writing container superblocks on demand.
    - Clean unmount sequence: flushing pending queues, draining in-memory reservation pools, and closing device buffers.
  - **Durability, Stress & Compatibility Qualification (Milestone 10):**
    - Multi-generation create/write/truncate/delete stress cycles across fresh, populated, and multi-chunk test images.
    - Simulated crash/power-failure injection at critical transaction stages (e.g. extent write vs. checkpoint publication) to verify 100% crash recovery.
    - Near-full filesystem capacity tests verifying `ENOSPC` handling and rollback.
    - Cross-validation against independent APFS reference tools.
- **Out of Scope:**
  - Multi-device Fusion drives and Tiered Storage (Write-Back Cache / migration trees).
  - Cryptographic keybag decryption/encryption (`keylocker` / `MKB`).
  - Sealed system volume root hash mutations and APFS snapshot creation/rollback.

### User Stories
- As a system administrator, I want APFS filesystems to mount read-only by default and require explicit `-o rw` opt-in, ensuring existing volumes cannot be accidentally modified or corrupted.
- As a user, I want full filesystem mutation capabilities—including creating directories (`mkdir`), removing files and directories (`rm`, `rmdir`), and truncating files—with atomic transactional guarantees.
- As a storage reliability engineer, I want deallocated blocks managed through delayed free queues so that no block is recycled while an active or prior checkpoint still points to it.
- As a developer, I want sync, fsync, and clean unmount operations to persist all staged metadata to disk, and interrupted writes to recover cleanly to the previous checkpoint without data corruption.

### Functional Requirements
1. **COW B-Tree Removal (`apfs_btree_remove`):**
   - Locate the target record via path traversal stack (`apfs_btree_path_t`).
   - Copy the leaf node out-of-place (COW), remove the TOC entry, shift subsequent TOC entries, compact data space, update `btn_free_space` and `btn_nkeys`, and recompute checksums.
   - Propagate updated boundary keys up to parent internal nodes.
2. **Directory & File Removal Operations:**
   - `apfs_vop_mkdir()`: Allocate inode OID, insert inode record with directory flag, create parent directory entry (`j_drec_val_t`), and increment parent link count.
   - `apfs_vop_rmdir()`: Verify directory has no child entries (excluding `.` and `..`), remove directory entry from parent, decrement parent link count, and release directory inode.
   - `apfs_vop_remove()`: Remove directory entry record, decrement target inode `nlink`. When `nlink == 0`, iterate and remove all extent records (`j_phys_ext_val_t`) and free associated physical data blocks.
3. **File Truncation:**
   - When truncating a file to a smaller size, remove extent records beyond the new EOF, update data stream `uncompressed_size` and `size`, and zero partial block tail bytes if truncated mid-block.
4. **Delayed Free Queues & Block Recycling:**
   - Deallocated physical blocks must be appended to the active transaction free queue (`sm_fq[0]`).
   - As new checkpoints commit, rotate `sm_fq[0] -> sm_fq[1] -> sm_fq[2]`.
   - Blocks shifted out of `sm_fq[2]` (or past the oldest active checkpoint) are returned to the allocation bitmap by clearing their bits (`0`) in Space Manager COW updates.
5. **VFS Read-Write Control & Synchronization:**
   - Reject write operations with `EROFS` unless the mount structure has `MNT_RDONLY` cleared and read-write mode explicitly enabled.
   - `apfs_vfsops_sync()` and `apfs_vop_fsync()` must flush any dirty in-memory reservations/transactions, commit the checkpoint ring, and sync device buffers.
   - `apfs_unmount()` must ensure all pending queues are committed and the reservation pool is cleanly destroyed.

### Exit Criteria
- Complete POSIX file lifecycle (`create`, `write`, `setattr`/`truncate`, `remove`, `mkdir`, `rmdir`) operates reliably on APFS containers.
- Delayed free queues prevent premature reuse of freed blocks across transaction checkpoints.
- Filesystems mount read-only by default and allow read-write only when explicitly specified.
- Crash and power-loss simulations at arbitrary transaction points leave on-disk images 100% mountable and consistent with the last committed transaction.
- 100% agreement between in-kernel driver operations and independent APFS reference tools across all test images.

# Technical Design

### Current Implementation
- `sys/fs/apfs/apfs.h`:
  - Contains core APFS on-disk definitions, Space Manager structures (`spaceman_phys_t`, `chunk_info_phys_t`), B-tree structures (`btree_node_phys_t`, `btree_toc_entry_t`, `btree_info_t`), transaction structs (`apfs_tx_t`), and reservation pools (`apfs_resv_pool_t`).
  - Prototypes exist for `apfs_btree_insert_record()`, `apfs_create_file()`, `apfs_write_file_extent()`, `apfs_spaceman_tx_update()`, and `apfs_tx_commit()`.
- `sys/fs/apfs/apfs_subr.c`:
  - Milestones 1–7 implemented: Space Manager decoding, exclusion tables, in-memory reservations, transaction lifecycle, COW bitmap updates, B-tree record insertion, and file write extent handling.
  - `apfs_btree_remove()` and delayed free queue recycling are currently stubs.
- `sys/fs/apfs/apfs_vnops.c`:
  - `apfs_vop_create()` and `apfs_vop_write()` implemented.
  - `apfs_vop_remove()`, `apfs_vop_mkdir()`, `apfs_vop_rmdir()`, and `apfs_vop_setattr()` return `EROFS` or `EOPNOTSUPP`.
- `sys/fs/apfs/apfs_vfsops.c`:
  - Mounts currently default to read-only; device write open and `sync`/`fsync` write-back are not fully connected.

### Key Decisions
1. **Transactional B-Tree Deletion (`apfs_btree_remove_record`):**
   Use path stack traversal (`apfs_btree_path_t`) to locate the exact record. Allocate a new block for the modified leaf node (COW), excise the target TOC entry, compact key/value data payloads toward their respective boundaries, and recalculate checksum. Propagate updated low keys to parent nodes up the path stack.
2. **Generational Delayed Free Queues (`sm_fq`):**
   Deallocated block ranges are recorded in an in-memory pending free list and queued into `sm_fq[0]` in the Space Manager. During subsequent transaction checkpoints, queues advance (`sm_fq[0] -> sm_fq[1] -> sm_fq[2]`). Blocks leaving the delayed window are committed back to the chunk allocation bitmaps (cleared to `0`), guaranteeing no race between active references and new allocations.
3. **Atomic VFS Vnode Mutation Pipeline:**
   Every structural change (`mkdir`, `rmdir`, `remove`, `truncate`) executes inside an explicit `apfs_tx_begin()` / `apfs_tx_commit()` block. If any step fails (e.g. `ENOSPC` or I/O error), `apfs_tx_abort()` rolls back all block reservations and discards dirty buffers, maintaining container consistency.
4. **Strict Opt-In Read-Write Policy:**
   Read-only mode remains the safe default. Only when `MNT_RDONLY` is absent (explicit `-o rw`) does the driver open the device with `FWRITE` and allow write transactions. Unsupported or corrupt volumes immediately fail closed.
5. **Periodic and On-Demand Checkpoint Sync:**
   `apfs_vfsops_sync()` commits open transactions and publishes a clean container checkpoint, ensuring user data is safely flushed to persistent storage.

### Architecture Diagram
```mermaid
graph TD
    subgraph VFS_Vnode_Operations [VFS & Vnode Operations (Milestones 8 & 9)]
        VOP_MKDIR[apfs_vop_mkdir: Directory Inode & Drec]
        VOP_RMDIR[apfs_vop_rmdir: Validate Empty & Delete Drec]
        VOP_REMOVE[apfs_vop_remove: Unlink Drec & Inode Extents]
        VOP_TRUNC[apfs_vop_setattr: Truncate / Extent Reclamation]
        VFS_SYNC[apfs_vfsops_sync / apfs_vop_fsync]
    end

    subgraph BTree_Engine [B-Tree Mutation & Compaction (Milestone 8)]
        BT_INSERT[apfs_btree_insert_record: COW Node & Split]
        BT_REMOVE[apfs_btree_remove_record: COW Node & Compact TOC]
        OMAP_SYNC[apfs_omap_update: Object Map (oid, xid) -> paddr]
    end

    subgraph Free_Queue_Reaper [Delayed Free Queue & Reaper (Milestone 8)]
        FQ_STAGE[Stage Freed Blocks into sm_fq[0]]
        FQ_ROTATE[Rotate Generational Queues sm_fq[0..2]]
        FQ_RECLAIM[Reclaim Safe Blocks to Bitmaps: clear bit to 0]
    end

    subgraph SpaceMan_Tx_Core [Space Manager & Transaction Core (Milestones 4, 5, 9)]
        TX_BEGIN[apfs_tx_begin]
        TX_ALLOC[apfs_tx_alloc_block / apfs_resv_alloc]
        SM_UPDATE[apfs_spaceman_tx_update: COW Bitmaps & CIBs]
        TX_COMMIT[apfs_tx_commit: Checkpoint Publish & Ring Advance]
        TX_ABORT[apfs_tx_abort: Rollback Reservations]
    end

    VOP_MKDIR --> TX_BEGIN
    VOP_RMDIR --> TX_BEGIN
    VOP_REMOVE --> TX_BEGIN
    VOP_TRUNC --> TX_BEGIN
    VFS_SYNC --> TX_COMMIT

    VOP_MKDIR --> BT_INSERT
    VOP_RMDIR --> BT_REMOVE
    VOP_REMOVE --> BT_REMOVE
    VOP_REMOVE --> FQ_STAGE
    VOP_TRUNC --> BT_REMOVE
    VOP_TRUNC --> FQ_STAGE

    BT_INSERT --> OMAP_SYNC
    BT_REMOVE --> OMAP_SYNC
    BT_INSERT --> TX_ALLOC

    FQ_STAGE --> FQ_ROTATE
    FQ_ROTATE --> FQ_RECLAIM
    FQ_RECLAIM --> SM_UPDATE

    TX_COMMIT --> SM_UPDATE
    TX_COMMIT --> FQ_ROTATE
```

### Data Models / Contracts
```c
/* B-Tree Record Removal Prototype */
int apfs_btree_remove_record(apfs_tx_t *tx, oid_t omap_oid, oid_t *tree_oid,
    const void *key, size_t key_len);

/* Directory and File Lifecycle Helpers */
int apfs_create_dir(struct apfsmount *amp, oid_t parent_oid, const char *name,
    mode_t mode, uid_t uid, gid_t gid, oid_t *new_ino_oid);
int apfs_remove_file(struct apfsmount *amp, oid_t parent_oid, const char *name,
    oid_t target_oid);
int apfs_remove_dir(struct apfsmount *amp, oid_t parent_oid, const char *name,
    oid_t target_oid);
int apfs_truncate_file(struct apfsmount *amp, struct apfsnode *apnode,
    uint64_t new_size);

/* Delayed Free Queue & Reaper */
int apfs_free_queue_add(apfs_tx_t *tx, apfs_paddr_t paddr, uint64_t count);
int apfs_free_queue_rotate(struct apfsmount *amp);
int apfs_free_queue_reclaim(apfs_tx_t *tx);

/* VFS Operations */
int apfs_vfsops_sync(struct mount *mp, int waitfor, kauth_cred_t cred);
int apfs_vop_fsync(void *v);
int apfs_vop_mkdir(void *v);
int apfs_vop_rmdir(void *v);
int apfs_vop_remove(void *v);
int apfs_vop_setattr(void *v);
```

### Components & Affected Files
- `sys/fs/apfs/apfs.h`: Struct definitions, error constants, and prototypes for deletion, directory ops, delayed free queues, and VFS sync.
- `sys/fs/apfs/apfs_subr.c`:
  - Implement `apfs_btree_remove_record()` with TOC compaction and path unwinding.
  - Implement delayed free queue management (`apfs_free_queue_add`, `apfs_free_queue_rotate`, `apfs_free_queue_reclaim`).
  - Implement `apfs_create_dir()`, `apfs_remove_file()`, `apfs_remove_dir()`, and `apfs_truncate_file()`.
- `sys/fs/apfs/apfs_vnops.c`:
  - Wire up `apfs_vop_mkdir()`, `apfs_vop_rmdir()`, `apfs_vop_remove()`, `apfs_vop_setattr()`, and `apfs_vop_fsync()`.
- `sys/fs/apfs/apfs_vfsops.c`:
  - Implement `apfs_vfsops_sync()`, opt-in read-write mount logic, and clean device unmount teardown.
- `tests/fs/apfs/t_spaceman.c` & `tests/fs/apfs/cross_validate.py`:
  - Test suites for directory lifecycle, unlinking, truncation, delayed frees, opt-in read-write mounting, crash simulations, and durability qualification.

### Risks & Mitigations
- **Premature Block Reuse Across Checkpoints:**
  *Mitigation:* Generational delayed free queues (`sm_fq[0..2]`) ensure freed blocks are aged across multiple transaction boundaries before allocation bitmap bits are cleared.
- **Dangling Inodes or Orphaned Extents on Crash:**
  *Mitigation:* All inode, directory entry, extent removals, and size updates commit atomically in single checkpoint transactions; uncommitted deletions cleanly roll back.
- **Directory Inconsistency on Non-Empty `rmdir`:**
  *Mitigation:* `apfs_remove_dir()` iterates the volume tree to confirm no active directory entries exist before allowing directory deletion.

# Testing

### Validation Approach
Verify Milestones 8, 9, and 10 using C unit tests (`tests/fs/apfs/t_spaceman.c`), automated Python cross-validators (`tests/fs/apfs/cross_validate.py`), and multi-scenario stress test runs across disposable APFS disk images.

### Key Scenarios
1. **Milestone 8 (Deletion & Mutation Lifecycle):**
   - Create directories (`mkdir`) and files; verify inode records, directory entries, and parent link counts.
   - Remove files (`unlink` / `rm`); verify directory entry removal, inode decrement, extent deallocation, and delayed free queue enlistment.
   - Remove empty directories (`rmdir`) and verify rejection of non-empty directory removal (`ENOTEMPTY`).
   - Truncate files to smaller and larger sizes; verify extent release and EOF adjustment.
   - Verify delayed free queues rotate across checkpoints and reclaim free blocks into bitmaps accurately.
2. **Milestone 9 (Opt-In Read-Write Mounting & Sync):**
   - Mount image without write flags; verify write operations return `EROFS`.
   - Mount with explicit read-write opt-in; perform mutations and call `sync()` / `fsync()`.
   - Unmount cleanly and verify all pending transactions are published and reservations drained.
3. **Milestone 10 (Durability & Qualification):**
   - Execute intensive mutation loops (1,000+ file creates, writes, truncates, unlinks).
   - Inject power-loss/kernel crash simulations at intermediate transaction steps; confirm zero filesystem corruption and 100% rollback to the prior valid checkpoint.
   - Fill volume near capacity to verify clean `ENOSPC` handling without metadata damage.
   - Independent verification of mutated images using the Python APFS reference parser.

# Delivery Steps

### ✓ Step 1: Implement B-Tree record removal, directory lifecycle, unlinking, and file truncation (Milestone 8)
The B-tree engine and VFS layer support atomic record deletion, directory creation/removal, file unlinking, and file truncation.

- Implement `apfs_btree_remove_record()` in `sys/fs/apfs/apfs_subr.c` with path stack traversal, COW leaf node cloning, TOC entry compaction, and parent key adjustment.
- Implement `apfs_vop_mkdir()` and `apfs_vop_rmdir()` in `sys/fs/apfs/apfs_vnops.c` creating and deleting directory inodes, validating directory emptiness, and managing parent link counts.
- Implement `apfs_vop_remove()` in `sys/fs/apfs/apfs_vnops.c` to unlink directory entries, decrement inode link counts, and deallocate data extents when `nlink == 0`.
- Implement `apfs_vop_setattr()` file truncation handling, releasing extent records beyond EOF and updating data stream size attributes.

### ✓ Step 2: Implement delayed free queues and reaper state machine for safe block reclamation (Milestone 8)
Deallocated blocks are aged across transaction boundaries in Space Manager free queues before being recycled into allocation bitmaps.

- Implement in-memory freed block staging and Space Manager queue insertion into `sm_fq[0]` in `sys/fs/apfs/apfs_subr.c`.
- Implement generational queue rotation (`sm_fq[0] -> sm_fq[1] -> sm_fq[2]`) in `apfs_tx_commit()`.
- Implement bitmap bit clearing (`0` = free) and CIB / Space Manager free count increments during `apfs_spaceman_tx_update()` for aged blocks retired from the delayed window.
- Add Reaper object (`OBJ_REAPER`) state tracking for asynchronous multi-transaction deletions.

### ✓ Step 3: Implement explicit opt-in read-write mounting and VFS synchronization (Milestone 9)
APFS mounts enforce read-only protection by default and allow write operations only when explicitly requested, with robust sync/fsync support.

- Update `apfs_mount()` in `sys/fs/apfs/apfs_vfsops.c` to require explicit `-o rw` opt-in, opening the underlying device vnode with `FWRITE` only when safe.
- Reject all write and mutation operations with `EROFS` when mounted read-only.
- Implement `apfs_vfsops_sync()` and `apfs_vop_fsync()` to flush dirty buffers, advance the checkpoint ring, and commit container superblocks on demand.
- Implement clean `apfs_unmount()` draining in-memory reservation pools and ensuring zero pending unwritten blocks.

### ✓ Step 4: Execute durability stress tests, crash recovery injection, and compatibility qualification (Milestone 10)
Extensive mutation stress testing, crash injection, and cross-platform verification confirm 100% data integrity and compliance.

- Extend `tests/fs/apfs/t_spaceman.c` with multi-generation create/write/truncate/delete stress loops and near-full capacity tests.
- Extend `tests/fs/apfs/cross_validate.py` with simulated power-loss/abort injection across transaction boundaries, verifying 100% rollback to prior valid checkpoints.
- Verify that modified APFS disk images pass independent Python reference validation and mount cleanly.
- Update `NEXT-STEPS.md` documenting completion of all read-write milestones (Milestones 8–10).