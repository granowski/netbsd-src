### Architectural Overview
APFS is a modern file system designed to handle the complexity of modern flash storage, offering features like space sharing, snapshots, and cloning. It builds upon a core concept: the 'object'.

#### Block Management
*   **Physical Addressing:** APFS uses `apfs_paddr_t` (physical addresses) for addressing storage blocks, decoupling logical file structure from physical layout.
*   **Allocation Lifecycle:** Blocks are managed through a combination of reference counting and a global free queue. Allocation requires checking for sufficient free space and ensuring metadata consistency.
*   **Reference Counting:** The system strictly enforces reference counting to ensure data blocks are not prematurely reclaimed when multiple structures point to them.

#### The Object Model
APFS is built around a unified object model where every piece of metadata (from superblocks to inodes) is treated as an object.
*   **Object Structure:** An object has a physical header (`obj_phys_t`) containing:
    *   `o_oid`: Unique Object ID, globally identifying the object.
    *   `o_xid`: Transaction ID, tracking the object's version history.
    *   `o_type`/`o_subtype`: Classifying the object's purpose within the filesystem.
*   **Unification:** This model allows diverse filesystem components (like a simple directory or a complex volume structure) to share a common, versioned metadata framework.

#### Transactions and Consistency
### Developer Workflow and Contribution
This section serves as a practical guide for new contributors.
1. **Review Guidelines:** Start by reviewing the general NetBSD codebase guidelines for kernel module development, paying special attention to error handling and resource cleanup.
2. **Trace the Object ID:** When implementing any new feature, always ensure the Object ID (`oid_t`) is correctly generated and propagated. Use the existing APIs to calculate the new OID based on the parent container/volume.
3. **Resource Management:** New code must meticulously track and release all allocated resources (blocks, locks, etc.). Failure to do so will result in memory or block leaks.
4. **Testing Mandate:** Any new feature or modification to an existing path (especially block allocation or transaction logic) *must* include corresponding unit tests. Failure to provide test coverage is grounds for rejection.