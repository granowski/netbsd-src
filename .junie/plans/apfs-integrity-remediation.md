---
sessionId: session-261230-122813-815x
---

# Requirements

### Goal and scope
Implement APFS-compatible snapshot creation, enumeration, read-only snapshot views and deletion, while allowing safe live-volume mutation. Expose a small portable core and NetBSD integration; do not implement writable snapshots, rollback, clone creation or Linux/BSD ports. Existing clones must never be corrupted, even though snapshots are not a substitute for clone tests.

### Safety and completion
- Fail closed for unsupported features, malformed metadata, unknown ownership, uncertain transaction outcomes and incomplete reclamation. Preserve every snapshot, clone, live checkpoint and shared extent until safe to reclaim.
- Repair the relevant integrity prerequisites in `DATA-INTEGRITY-RISKS-TODO.md` before enabling snapshot mutations, including durable free queues and checkpoint recovery; do not claim the existing writer is safe merely because snapshots work.
- Run focused unit and real filesystem recovery tests, `python3 sys/fs/apfs/tools/apfs_audit.py --selftest`, image accounting audits and independent content checks. Any `LEAK`, `DANGLING`, `FREED-USED`, `DOUBLE-FREE` or `ORPHAN-EPH` blocks completion. Missing environments or fixtures are explicit blockers, not passes.

# Technical Design

### Current implementation
`sys/fs/apfs/apfs.h` has snapshot counters and tree identifiers but no complete snapshot record model; `apfs_vfsops.c` sets `vfs_snapshot` to `eopnotsupp` and `struct apfs_args` only selects a device. `apfs_omap_lookup` in `apfs_subr.c` accepts an XID, but `apfs_omap_prune_old` is only safe without snapshots and `apfs_extent_replace` frees blocks without ownership checks. The existing transaction code has incomplete checkpoint validation, ambiguous publication errors and volatile free spill. `tests/fs/common/fstest_apfs.c` mounts images with rump; it has no fault injection. `tests/fs/apfs` host helper tests are not recovery tests; `t_spaceman.c` simulates rather than exercises kernel commits.

### Design
- Use `Apple-File-System-Reference.pdf` to implement initial snapshot metadata reading; verify semantics against independent images when provided, before completing the affected step or enabling snapshot mutations. Reject unsupported layouts and features. Implement bounded, checked parsing and XID-consistent traversal, with snapshot-specific object lookup and vnode/cache identity rather than relying on live mount state.
- Keep format and lifecycle logic independent of NetBSD control plumbing. Provide a small versioned, fixed-width APFS request interface for enumerate, create and delete, with explicit name lengths, stable identifiers and pagination; validate caller permissions, lengths and compatibility. Use NetBSD VFS hooks only where their semantics fit, not as an assumption that `vfs_snapshot` implements APFS snapshots. Add a versioned read-only snapshot selector without breaking existing mount arguments; resolve busy mounted views safely on deletion.
- Make snapshot creation atomic with a consistent live filesystem state. Preserve all object versions and physical extents required by snapshots and clones. Deletion must reclaim only unreachable ownership and be recoverable across interruptions; gate unsupported or unproven cases before mutation. Verify precise on-disk algorithms rather than inventing reference-count semantics.
- Preserve transaction flush ordering, fence ambiguous publication outcomes, validate inherited checkpoints and persist all free-queue overflow before publication. Update audits to include all snapshot roots and shared ownership before using results as an acceptance criterion.

### Files and interfaces
- `sys/fs/apfs/apfs.h`, `apfs_subr.c`: verified records, portable core, XID-aware trees, ownership, transaction and reclamation logic. Add focused core source files and update `Makefile` and `files.apfs` if separation is warranted.
- `sys/fs/apfs/apfs_vfsops.c`, `apfs_vnops.c`: portable-core adapters, mount selection, snapshot view isolation and mutation safety; provide public versioned control definitions in an appropriate installed header and a minimal userspace utility only if needed to exercise the API.
- `tests/fs/apfs/`, `tests/fs/common/fstest_apfs.c`: unit and rump/kernel integration with disposable fixtures and a fault-injecting block path. `sys/fs/apfs/tools/apfs_audit.py`: snapshot-aware reachability and accounting.

```mermaid
graph LR
Tools --> Controls[NetBSD controls]
Mount --> Views[Read-only snapshot views]
Controls --> Core[Portable snapshot core]
Views --> Core
Core --> Trees[Versioned trees and ownership]
Trees --> TX[Durable checkpoint and free queue]
TX --> Recovery
```

### Validation
Build the NetBSD kernel or rump components and establish an executable fault-injection path; a build alone is not recovery testing. Obtain or generate independent disposable APFS fixtures including snapshots, clones and unsupported/corrupt cases; macOS fixture generation and `apfs_mac_test.sh` require macOS. Check interoperability against an independent APFS implementation when available. Inject I/O and crash faults around snapshot metadata, checkpoint writes, both flush boundaries and interrupted deletion, then remount and verify contents and accounting. Treat missing fixtures, platform or independent verification as blockers.

# Delivery Steps

### ! Step 1: Read and inspect snapshot metadata
Existing snapshots can be safely enumerated without modifying the image.

- Verify record formats and XID rules against the reference, implement checked parsers and internal enumeration, and verify against real fixtures when provided before completing this step.
- Harden shared B-tree comparison paths against malformed keys and add regression tests before using them for enumeration.
- Add versioned read-only control plumbing and permission checks in NetBSD adapters, keeping filesystem format logic separate.
- Test empty, multiple, malformed and unsupported snapshots using helper tests and disposable images; audit unchanged images and report missing fixtures.

###   Step 2: Mount isolated snapshot views
A selected snapshot is exposed as a read-only, XID-consistent filesystem view.

- Add a backward-compatible versioned mount selector and per-view roots, XID and cache identity; route object and tree lookups through the selected view.
- Reject writes and unsupported snapshot variants; handle missing, stale and busy snapshot identities safely.
- Exercise read, lookup and remount of independent snapshots against live changes with rump or kernel tests and verify file contents.

###   Step 3: Establish safe transactional ownership
Mutations cannot publish incomplete checkpoints or release blocks still owned by snapshots or clones.

- Repair checkpoint validation, ambiguous publication handling and durable free-queue overflow, preserving both flush boundaries and rejecting unsupported states before mutation.
- Implement verified snapshot-aware object-version retention and shared-extent ownership across writes, deletes, aborts and checkpoint retirement; account for tree and queue allocations.
- Extend the auditor for snapshots and shared references; test corrupt metadata, cloned extents, overflow, interrupted I/O and recovery on disposable images with independent content checks.

###   Step 4: Create consistent snapshots
Authorized users can atomically create and subsequently read a persistent APFS snapshot.

- Implement portable creation and versioned NetBSD control handling, including name validation, duplicate handling, synchronization with live writes and on-disk metadata updates.
- Publish only once ownership and checkpoint state are safe; reject unsupported features and preserve snapshot immutability.
- Test concurrent writes, creation errors, capacity limits, crash boundaries, remount persistence, contents and snapshot-aware image audits.

###   Step 5: Delete snapshots and recover reclamation
Deleting a snapshot safely reclaims only blocks no remaining owner needs.

- Implement deletion, mounted-view busy handling and APFS-compatible recoverable reclamation, retaining blocks shared with live data, other snapshots or clones.
- Exercise multiple snapshots, deletion order, concurrent access, partial failures, interrupted reclamation and remount recovery; verify independent contents and accounting.
- Run kernel/rump fault-injection and interoperability checks where available; record all missing prerequisites as completion blockers.