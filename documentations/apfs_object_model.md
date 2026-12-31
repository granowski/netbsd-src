## obj_phys_t Breakdown
The `obj_phys_t` structure serves as the primary physical header for all metadata objects in APFS.
*   `o_cksum`: A checksum used for basic data integrity checks upon reading the object.
*   `o_oid`: The globally unique Object ID. This ID is a combination of the container's ID and the object's internal ID, ensuring global uniqueness across the volume. It is the primary key used by the metadata layer for object retrieval.
*   `o_xid`: The Transaction ID. This records the version of the object, tied to a specific commit point in time.
*   `o_type` / `o_subtype`: These fields classify the object, mapping it to a specific metadata type defined by the system constants.

## Object Types Reference
A comprehensive list of all defined object type constants is necessary, including their hexadecimal values and their function.
*   **Containers:** `OBJ_CONTAINER_SUPERBLOCK` (`0x1`): Defines the root container structure.
*   **Metadata:** `OBJ_BTREE` (`0x2`): Used for general B-Tree index structures (e.g., file allocation maps).
*   **Space Management:** `OBJ_SPACEMAN` (`0x5`): Manages free block space. Subtypes include:
    *   `OBJ_SPACEMAN_BITMAP` (`0x8`): Tracks which blocks are currently allocated.
    *   `OBJ_SPACEMAN_FREE_QUEUE` (`0x9`): A list of immediately available, unallocated blocks.
*   **Special Flags:** The `OBJ_EPHEMERAL` flag (`0x80000000`) marks objects that should not persist across reboots or significant structural changes.

## Metadata Structures
*   **`apfs_range_t`:** Defines a contiguous block range using a starting block and length, crucial for reserving metadata space.
*   **`apfs_exclusion_table_t`:** Lists ranges of blocks that must *not* be considered for allocation or use by specific parts of the filesystem, used for critical reserved metadata regions.
*   **`apfs_exclusion_table_t` usage:** These tables enforce physical layout boundaries, preventing writes from overlapping reserved space.