### File: sys/fs/apfs/apfs_vfsops.c

#### Overview
`apfs_vfsops.c` implements the Virtual File System (VFS) operations required for the APFS to integrate with the netBSD kernel's file system framework. It defines the structure `struct vfsops apfs_vfsops`, which maps standard VFS system calls (like mounting, reading, and statting) to APFS-specific functions. This file is the primary interface layer between the generic kernel VFS and the specialized APFS metadata structures.

#### Key Components
*   **`apfs_vfsops` Structure**: This structure is the central point of entry for VFS operations. It defines function pointers for:
    *   `vfs_mount`: The initial mount routine for the APFS volume.
    *   `vfs_start`: Handles the initialization phase of the filesystem.
    *   `vfs_unmount`: Manages the clean unmounting of the volume.
    *   `vfs_root`: Provides information about the filesystem root directory.
    *   `vfs_statvfs`: Implements the retrieval of disk usage statistics for the mounted volume.
    *   `vfs_loadvnode`: Responsible for loading the Vnode object corresponding to a given file path.
*   **`apfs_modcmd`**: This function handles module control commands (e.g., `MODULE_CMD_INIT`, `MODULE_CMD_FINI`). It ensures that the VFS operations structure is correctly attached to the kernel during initialization and detached upon shutdown.
*   **`apfs_load_integrity`**: This sophisticated function is responsible for reading and validating the volume's integrity metadata. It performs several critical steps:
    1.  Checks if the volume is sealed using the `apfs_omap_lookup` function.
    2.  Uses `apfs_bread` to retrieve the raw integrity metadata block.
    3.  Validates the checksum and structure of the metadata.
    4.  If valid, it initializes the mount point's integrity tracking (implicitly, by successful operation).

#### Dependencies and Flow
This file requires integration with several other subsystems, including object map lookups (`apfs_omap_lookup`), physical block reading (`apfs_bread`), and core kernel VFS services. It represents the system's point of contact with the operating system kernel, making its functionality vital for volume readiness and stability.

#### Usage Notes
The functions within this file are not typically called directly by application code; rather, they are invoked internally by the kernel when the VFS layer needs to perform a specific file system operation on an APFS mount point.
