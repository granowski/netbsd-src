## Volume/Container Management
*   **Mounting/Inspection:** Detailed, step-by-step guide on using APFS-specific mount options (e.g., read-only flags, specific mount points) to safely inspect the container's live structure without modifying it.
*   **Modification:** Procedures for resizing, adding, or removing volumes/containers, including the associated metadata updates required to maintain filesystem consistency.

## Snapshotting
Snapshots are fundamental to APFS data protection and consistency.
*   **Snapshot Creation:** Document the function call/API to trigger a snapshot. Explain that a snapshot captures the complete state of the *metadata* (the object tree) at a specific `xid_t`.
*   **Immutability:** Emphasize that snapshots are immutable pointers to an `xid`. Any subsequent writes will only affect the *live* volume, leaving the snapshot intact.
*   **Pruning/Deletion:** Document the process for safe snapshot deletion, ensuring that no active data blocks or metadata references depend on the snapshot.

## Low-Level Utilities and Operations
These sections document utility functions that support core APFS operations (e.g., consistency checks, block I/O).

### Data Integrity Utilities
*   **Hashing (`apfs_hash_data`):** Describes the various supported cryptographic hashes (SHA-256, SHA-384, SHA-512, and combinations like SHA-512/256). This function is critical for generating stable object identifiers and validating metadata blocks.
*   **Checksumming (`apfs_fletcher64`):** Documents the use of the Fletcher-64 checksum to detect physical corruption of data blocks, often used in conjunction with the stored checksum (`o_cksum`).

### Block I/O Operations
*   **Reading Blocks (`apfs_bread`):** Provides a detailed walkthrough of the `bread` wrapper function, including its use with `apfs_paddr_t` to ensure blocks are read correctly and validated against block size constraints.