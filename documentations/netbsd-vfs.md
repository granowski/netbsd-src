# How APFS fits into NetBSD's VFS

NetBSD's Virtual File System (VFS) layer is the kernel interface between
filesystem-independent services and individual filesystem implementations.
System calls such as `open`, `stat`, and `getdents` do not parse APFS
structures themselves. The generic pathname and vnode code routes their work
to the mounted filesystem through VFS and vnode operations.

Linux and FreeBSD have analogous VFS abstractions; this is not a concept unique
to NetBSD. The details and interfaces differ. FreeBSD's vnode/VOP model is
structurally close to NetBSD's, but the kernel APIs and operation contracts are
not interchangeable. Linux uses its own VFS interfaces, including dentries,
inodes, and file operations, rather than NetBSD's vnode operation vectors.

## The request path

```mermaid
flowchart TD
    U["User process: open, stat, getdents, read, write"] --> S["System-call layer"]
    S --> N["Namei / generic kernel services"]
    N --> V["Vnode operation dispatch"]
    V -->|lookup, create, readdir, read, write| A["APFS vnode operations<br/>apfs_vnops.c"]
    V -->|mount, root, sync, unmount, vnode loading| F["APFS VFS operations<br/>apfs_vfsops.c"]
    A --> G["APFS metadata and transaction helpers<br/>apfs_subr.c"]
    G --> C["NetBSD buffer cache"]
    C --> D["Device vnode and device strategy"]
    D --> M["Block device"]
    A -. "generic operations where installed" .-> X["genfs helpers"]
    F --> Q["mount state: struct apfsmount"]
    A --> W["per-object vnode state: struct apfsnode"]
```

The diagram is a conceptual path, not a promise that every operation follows
every box. For example, a cache hit can avoid a device read, and some generic
operations are handled by `genfs` rather than APFS-specific code.

## Two operation interfaces

NetBSD separates operations on a mounted filesystem from operations on an
individual vnode:

- **VFS operations** apply to a mount. `apfs_vfsops` in
  `sys/fs/apfs/apfs_vfsops.c` registers operations such as mount, unmount,
  root-vnode lookup, sync, and vnode loading. The mount's APFS-specific state
  is held in `struct apfsmount` and associated with the generic `struct mount`.
- **Vnode operations (VOPs)** apply to files, directories, and other objects.
  The operation vector in `sys/fs/apfs/apfs_vnops.c` maps NetBSD operations
  such as `VOP_LOOKUP`, `VOP_READDIR`, `VOP_READ`, and `VOP_WRITE` to APFS
  handlers. The generic vnode represents the kernel's active object; APFS
  keeps its filesystem-specific identity and state in `struct apfsnode`
  (including the APFS object ID and inode metadata).

VOP dispatch is also where the filesystem meets generic pathname handling and
vnode locking. A filesystem handler must follow each operation's argument,
locking, reference-count, and return-value contract. For example,
`apfs_vop_lookup` searches a directory record and obtains the target vnode;
`apfs_vop_readdir` supplies directory entries to generic `getdents` handling.
The APFS handler does not choose the user-visible syscall semantics on its
own—the VFS and syscall layers participate in those semantics too.

## How file data reaches the device

APFS metadata helpers use NetBSD's buffer-cache interfaces rather than issuing
raw device requests from pathname or file-operation handlers. Metadata reads
go through `apfs_bread` in `apfs_subr.c`, which calls `bread` on the mounted
device vnode. File-data block mapping and I/O use the vnode `bmap` and
`strategy` paths; the APFS strategy handler forwards device I/O to the
underlying device vnode.

This boundary matters when diagnosing stalls. A request can be delayed in
generic vnode locking, APFS metadata traversal or transaction serialization,
the buffer cache, or device I/O. An image parser or direct metadata test can
exercise APFS on-disk logic without exercising NetBSD's vnode locks, VOP
dispatch, or buffer-cache waits. For the current APFS locking and trace
guidance, see [Locking and stall diagnosis](locking-and-stalls.md).

## Generic helpers and unsupported operations

The APFS vnode operation vector deliberately reuses `genfs` helpers for some
common behaviors, including vnode locking, access checks, mapping, seeking,
and paging. It also explicitly rejects or leaves unsupported operations such
as hard links and `fallocate`. The presence of a generic helper in the vector
does not mean all behavior of a mature filesystem is implemented; support
depends on the whole path and APFS's metadata semantics.

The implementation is a NetBSD filesystem module, not a userspace filesystem
server. It runs inside the kernel and participates in the same VFS,
vnode, buffer-cache, and device-I/O mechanisms as other in-kernel filesystems.
Its current support limits are listed in [Current feature coverage](features.md).
