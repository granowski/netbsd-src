### File: sys/fs/apfs/apfs.h

#### Overview
`apfs.h` is a primary header file defining core types, structures, and constants necessary for the Apple File System (APFS) implementation within the netBSD kernel. It acts as a central repository for metadata definitions, ensuring all components of the APFS subsystem use consistent data formats.

#### Key Structures
*   `prange_t`: Represents a physical address range. It contains a starting physical address (`pr_start_paddr`) and the count of blocks in that range (`pr_block_count`).
*   `apfs_range_t`: Defines a logical range using `ar_start` (starting block number) and `ar_len` (length in blocks).
*   `apfs_exclusion_table_t`: Used to track ranges that must be excluded from operations, consisting of an array of `apfs_range_t` structures and a count of exclusions.
*   `obj_phys_t`: The physical object header used across APFS. It contains crucial metadata like checksum (`o_cksum`), object ID (`o_oid`), generation ID (`o_xid`), and the object's type and subtype.

#### Key Enumerations and Constants
The header defines numerous constants and symbolic values that map to specific object types and functions within APFS:
*   **Object Types**: Defines macros like `OBJ_CONTAINER_SUPERBLOCK`, `OBJ_BTREE`, `OBJ_SPACEMAN`, `OBJ_OMAP`, etc., which use bit flags (`OBJECT_TYPE_MASK`, `OBJECT_TYPE_FLAGS_MASK`) to categorize stored data objects.
*   **APFS Feature Flags**: Includes constants like `APFS_VSB_LAST_XID_OFF` to indicate specific offsets within system superblocks.
*   **Magic Numbers**: `NX_MAGIC` (0x4253584e) is used to identify the structure as an N-X Superblock.

#### Functions and API Usage
The file defines several types and macros that facilitate logging and tracing (`APFS_TRACE(...)`). The structures guide the implementation of VFS operations and general file system logic by providing the necessary metadata hooks.

#### Usage Notes
This header is fundamental for compiling any component that interacts with APFS metadata, ensuring proper handling of pointers, IDs, and block allocations. Developers must strictly adhere to the defined object structure and type definitions.