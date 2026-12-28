# APFS implementation notes

These pages describe the current NetBSD APFS implementation and provide a
workflow for investigating a stalled create or write. They are implementation
notes, not an APFS format specification.

- [Current feature coverage](features.md): implemented code paths, current
  limitations, and features that are not supported.
- [How APFS fits into NetBSD's VFS](netbsd-vfs.md): the boundary between
  system calls, VFS, vnode operations, APFS, generic helpers, and device I/O.
- [Space Manager, bitmaps, and filesystem operations](spaceman-and-filesystem.md):
  how block accounting and filesystem mutations fit together.
- [Create and write paths](write-path.md): VOP entry points, transaction flow,
  copy-on-write metadata, and the difference between creating an empty file
  and writing file data.
- [Locking and stall diagnosis](locking-and-stalls.md): lock ownership,
  allocation flow, known wait points, and how to interpret the traces.
- [macOS compatibility test protocol](macos-compat-testing.md): the stages
  (A, B, C), the NetBSD-side dump, the Mac-side `apfs_mac_test.sh` run and
  the files to send back, so each macOS log is paired with its disk image.
- [Test plan: truncate, write, split, delete, second session](test-plan-remaining-gaps.md):
  an ordered run sheet (T0 to T8) that lists what to capture at each step.
- [Browser guide](web/guide/index.html): standalone HTML pages with UML-style
  object and sequence diagrams for learning the implementation in a browser.
- [Implementation objects](web/guide/objects.html): browser guide to kernel
  structures and on-disk metadata, with object-organization and write
  swimlane diagrams.
- [mkfs.apfs beginner's guide](web/mkfs-apfs/index.html): how to run `mkfs.apfs`,
  its options and examples, error messages, and the layout it writes.

`APFS_DEBUG` defaults to enabled in `sys/fs/apfs/apfs.h` while this
implementation is under active development. APFS trace messages use the
`apfs_trace:` prefix. Set `APFS_DEBUG` to `0` to compile those calls away.
