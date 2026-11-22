# APFS create and write paths

## Empty-file creation

`touch something.txt` on a nonexistent path requests a name lookup with
`CREATE`, then creates an inode and directory record. It does not need to
allocate a file-data extent for the empty file. It does allocate physical
blocks for copy-on-write B-tree metadata and checkpoint/Space Manager metadata.

```mermaid
sequenceDiagram
    participant U as namei / open(O_CREAT)
    participant V as apfs_vop_lookup
    participant D as apfs_btree_search
    participant C as apfs_vop_create
    participant F as apfs_create_file
    participant T as transaction
    participant B as B-tree / OMap COW
    participant S as Space Manager
    participant K as checkpoint ring

    U->>V: lookup "something.txt", CREATE
    V->>D: search directory record
    D-->>V: ENOENT
    V-->>U: EJUSTRETURN for final create component
    U->>C: VOP_CREATE
    C->>F: create inode + directory record
    F->>T: apfs_tx_begin (takes am_lock)
    F->>B: insert inode record
    B->>S: apfs_tx_alloc_block for COW nodes
    F->>B: insert directory record
    B->>S: apfs_tx_alloc_block for COW nodes
    F->>T: apfs_tx_commit
    T->>S: update bitmap, CIB, and Space Manager mappings
    T->>K: write checkpoint map and container superblock
    T-->>C: commit complete; release am_lock
    C-->>U: vcache_get new inode
```

In the current implementation, `apfs_tx_begin()` serializes mutations with
`amp->am_lock`. `apfs_tx_alloc_block()` delegates to
`apfs_resv_alloc()`, which searches the Space Manager bitmap and records a
reservation. Commit turns those reservations into copy-on-write bitmap/CIB/
Space Manager objects and publishes their mappings in the checkpoint ring.

Directory-record keys store the name length including the terminating NUL.
Lookup and readdir use that encoded length, so create, remove, symlink, and
rename paths must encode `strlen(name) + 1` even though the hash is computed
over the name bytes without the terminator.

Earlier versions of this implementation encoded the directory-record length
without the NUL. Records already written by those builds will not match normal
lookup and are rejected by readdir; correcting the write paths does not repair
existing on-disk records. Preserve an offline copy of an affected volume before
attempting recovery, and avoid further read-write mounts in the meantime.

Checkpoint selection validates every mapping entry, including the object's
storage class. Checkpoint maps may contain both physical and ephemeral
objects; rejecting a physical OMap mapping invalidates the entire checkpoint.
An earlier validator accepted only ephemeral entries, which could make mount
fall back to the prior checkpoint and hide an otherwise committed change.

## Non-empty file write

Writing data follows `apfs_vop_write()`. It allocates a data block, writes it,
inserts an extent record through B-tree COW, updates the inode, and commits the
metadata transaction. The trace prefix `apfs_trace:` includes separate
`vop_write` and `tx_alloc` events to distinguish data-block allocation from
metadata allocation.

This UML sequence diagram shows the important distinction between an
in-memory reservation and a committed allocation: the bitmap is updated and
made visible by checkpoint publication, not by the allocator's search alone.

```mermaid
sequenceDiagram
    participant U as VOP caller
    participant V as apfs_vop_write
    participant T as transaction
    participant A as allocator
    participant D as device / buffers
    participant K as checkpoint

    U->>V: write(offset, data)
    V->>T: begin; acquire am_lock
    V->>T: find old extent / prepare new block
    T->>A: reserve data and COW blocks
    A->>D: read Space Manager, CIB, bitmap
    D-->>A: free block candidates
    A-->>T: reservation recorded in memory
    Note over A,D: Persistent allocation bitmap is unchanged so far
    V->>D: write data to reserved block
    V->>T: COW extent and inode records
    T->>A: stage bitmap, CIB, and Space Manager COW
    A->>D: write replacement allocator metadata
    T->>K: write checkpoint map
    T->>K: write container superblock (publish XID)
    K-->>T: checkpoint published
    T-->>V: release reservations and am_lock
    V-->>U: write completes
```

```mermaid
flowchart TD
    A["apfs_vop_write"] --> B["apfs_tx_begin: wait for / acquire am_lock"]
    B --> C["Find previous extent, if any"]
    C --> D["apfs_tx_alloc_block: reserve data block"]
    D --> E["Write data block"]
    E --> F["Insert extent record (B-tree COW allocations)"]
    F --> G["Update inode (B-tree COW allocations)"]
    G --> H["apfs_tx_commit"]
    H --> I["Stage volume superblock"]
    I --> J["apfs_spaceman_tx_update"]
    J --> K["Write checkpoint maps and container superblock"]
    K --> L["Release reservations and am_lock"]
```

## Relevant implementation

| Responsibility | Entry point |
|---|---|
| Name lookup and missing-final-component handling | `sys/fs/apfs/apfs_vnops.c:apfs_vop_lookup` |
| VOP file creation | `sys/fs/apfs/apfs_vnops.c:apfs_vop_create` |
| VOP data writes | `sys/fs/apfs/apfs_vnops.c:apfs_vop_write` |
| Inode and directory-record creation | `sys/fs/apfs/apfs_subr.c:apfs_create_file` |
| Transaction serialization and block reservation | `sys/fs/apfs/apfs_subr.c:apfs_tx_begin`, `apfs_tx_alloc_block`, `apfs_resv_alloc` |
| COW Space Manager metadata | `sys/fs/apfs/apfs_subr.c:apfs_spaceman_tx_update` |
| Checkpoint publication | `sys/fs/apfs/apfs_subr.c:apfs_tx_commit` |
