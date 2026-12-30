---
sessionId: session-261217-232009-qmbl
---

# Requirements

### Overview & Goals

Write a step-by-step "how to implement" document, `documentations/booting-from-apfs.md`, that tells a developer how to make a NetBSD system load its `netbsd` kernel from an APFS partition instead of a UFS partition, and then mount APFS as `/`.

The user's picture of the boot chain is right, with one addition. Firmware loads `boot.efi` from the EFI System Partition (ESP), and `boot.efi` reads the kernel from a UFS partition through its built-in filesystem readers. Two things are missing for APFS:

- **Loader side:** `boot.efi` has no APFS reader. Its table of disk filesystems (`file_system_disk[]` in `sys/arch/i386/stand/efiboot/conf.c`) lists FFS, LFS, ext2fs, DOS FS and CD9660 only.
- **Kernel side:** `apfs_mountroot()` in `sys/fs/apfs/apfs_vfsops.c` (line 1006) is a stub that returns `EOPNOTSUPP`, so the kernel cannot mount APFS as the root filesystem even if the loader hands it over.

The ESP stays FAT. UEFI firmware can only read FAT, so `boot.efi` and its config always live there. Only the kernel (and `boot.cfg`, optionally) move to APFS.

### Scope

**In Scope**
- A document that explains the current boot chain with file and function references.
- A design for a read-only APFS reader in the standalone library (`sys/lib/libsa`) and how to wire it into the EFI loader (`sys/arch/i386/stand/efiboot`).
- A design for the kernel root mount: split `apfs_mount` into a reusable `apfs_mountfs`, implement `apfs_mountroot`, and select the root device and type.
- Disk layout, how to populate the APFS partition with a kernel, and a test procedure in QEMU with OVMF.
- Risks, limits and an alternatives section.

**Out of Scope**
- Writing the loader reader or the kernel change itself. This task produces the document only.
- BIOS/MBR booting (`sys/arch/i386/stand/boot`, `bootxx`). It has tight memory limits and is listed as follow-up only.
- Booting on macOS firmware, FileVault or encrypted volumes, sealed volumes, snapshots, and compressed files (decmpfs).
- Making `makefs` or `newfs_apfs` able to put files into an image.

### User Stories

- As a NetBSD developer, I want a numbered procedure with exact file names, so that I can add APFS boot support without re-discovering the boot code.
- As a reviewer, I want each step to say what to verify and how, so that I can tell when it is done.
- As a user with a Mac-formatted disk, I want to know which parts can live on APFS and which must stay FAT, so that I lay out the disk correctly.

### Functional Requirements

- The document opens with the boot chain as it works today and a diagram of the proposed chain.
- It states the key constraint plainly: the ESP is FAT; the kernel is the only thing loaded from APFS.
- Each implementation part has numbered steps with: the files to change, the functions or tables involved, what to write, and a check that proves the step.
- It describes the read algorithm the loader needs, in order: block 0 and checkpoint selection, container object map, volume superblock, volume object map, file-system tree walk, directory record lookup, inode, extents, data read.
- It lists what the loader may skip (hashed-name collisions beyond ASCII, snapshots, compression) and what it must reject with a clear message.
- It points out the kernel-side blockers found during investigation, including the `MNT_UPDATE` limit below.
- Every claim about existing code cites a file and, where stable, a function name. Claims not checked against code are marked "to confirm".

### Non-Functional Requirements

- Written in Markdown, in the style of the other files in `documentations/` (`write-path.md`, `spaceman-and-filesystem.md`), with Mermaid or SVG diagrams as the HTML pages use.
- Concise enough to follow; no code dumps beyond short signatures and pseudocode.
- Linked from `documentations/README.md` and recorded in `TODO.md`.

# Technical Design

### Current Implementation

- **Loader tables.** `sys/arch/i386/stand/efiboot/conf.c` holds `file_system[]` (working copy) and `file_system_disk[]`, with a `__CTASSERT` that the two have equal length (line 109). `devopen()` in `efiboot/devopen.c` copies `file_system_disk` into `file_system` and opens the device; libsa then tries each `fs_ops` entry until one `open` succeeds (to confirm in `sys/lib/libsa/open.c`).
- **Per-filesystem switches.** `efiboot/Makefile.efiboot` sets `-DSUPPORT_EXT2FS`, `-DSUPPORT_DOSFS`, `-DSUPPORT_CD9660` and links `libsa`. libsa sources are listed in `sys/lib/libsa/Makefile` (`ffsv1.c ffsv2.c`, `ext2fs.c`, `dosfs.c`, `cd9660.c`).
- **Reader interface.** `struct fs_ops` in `sys/lib/libsa/stand.h` has `open`, `close`, `read`, `write`, `seek`, `stat` and, with `LIBSA_ENABLE_LS_OP`, `ls`. `FS_DEF(name)` and `FS_OPS(name)` declare and build entries. `ext2fs.c` (1021 lines) is the closest small model; it reads blocks through `DEV_STRATEGY(f->f_dev)(f->f_devdata, F_READ, ...)`.
- **Partitions.** The loader finds partitions through GPT in `sys/arch/i386/stand/lib/biosdisk.c` (`biosdisk_findpartition`, `biosdisk_open_name`) and accepts `NAME=<gpt label>` as the device. `boot.c` and `devopen.c` default the filesystem name to `"ufs"`. `sys/sys/disklabel_gpt.h` already defines `GPT_ENT_TYPE_APPLE_APFS`; `sys/sys/disklabel.h` defines `FS_APFS` as 35.
- **Kernel root mount.** `vfs_mountroot()` in `sys/kern/vfs_mount.c` (line 1237) opens `rootdev`, then calls `vfs_mountroot` of the filesystem named by `rootfstype`, or tries every configured filesystem. `ffs_mountroot` in `sys/ufs/ffs/ffs_vfsops.c` (line 376) is the model: `vfs_rootmountalloc`, `MNT_FORCE`, call `ffs_mountfs(rootvp, mp, l)`, `mountlist_append`, `setrootfstime`.
- **APFS mount.** `apfs_mount()` (`apfs_vfsops.c`, line 223) resolves and opens the device from `apfs_args`, then finds the APFS partition with `apfs_gpt_find_apfs()` (GPT type GUID), sets `am_part_sectors`, reads block 0 and calls `apfs_select_checkpoint()` (`apfs_subr.c`, line 418). It returns `EOPNOTSUPP` for `MNT_UPDATE`.
- **Reusable read logic.** Checkpoint selection, object-map lookup (`apfs_omap_lookup_internal`), `apfs_btree_search`, `apfs_key_compare`, the drec key helpers and the NFD/case-fold code in `apfs_unicode.c` already implement the read path, but they depend on kernel services (`bread`, `kmem_*`, `struct apfsmount`).

### Key Decisions

- **ESP stays FAT; only the kernel moves to APFS.** UEFI firmware cannot read APFS, so `boot.efi` must be on FAT. This is the central framing of the document.
- **Add a native read-only reader to libsa (`sys/lib/libsa/apfs.c`).** The document recommends this over loading an EFI filesystem driver, because NetBSD cannot ship Apple's driver, and the libsa model is what FFS, ext2fs and DOS FS use. The alternative is described under Alternatives.
- **EFI first, BIOS later.** `boot.efi` allocates from the EFI heap (`HEAP_VARIABLE`), so a reader that caches a few B-tree nodes is fine. The BIOS loader has a ~64 KB data limit, so it is follow-up work.
- **Do not link kernel code into the loader.** Write a small standalone reader that re-implements only: Fletcher-64 checksum, checkpoint scan, object-map lookup, B-tree search, drec/inode/extent decode. Copy the proven logic and constants from `sys/fs/apfs/apfs.h` and `apfs_subr.c`, and the name hash from the `apfs_name_hash` helpers (ASCII-only with an exact-match fallback in v1).
- **Mount root through a shared `apfs_mountfs`.** Split the body of `apfs_mount` after the device is open into `apfs_mountfs(devvp, mp, l)`; `apfs_mount` and `apfs_mountroot` both call it. This mirrors `ffs_mountfs`.
- **Mount root read-write from the start, or support remount.** Because `apfs_mount` rejects `MNT_UPDATE`, the usual `mount -u -o rw /` done by `rc` would fail on a read-only root. The document lists two options: mount rw at root (the driver commits through its own transaction code), or implement `MNT_UPDATE` for ro to rw. It recommends the second for safety, and states this as a decision for the implementer.
- **Root device is a wedge.** With a GPT disk the kernel exposes the partition as `dkN`, so `apfs_gpt_find_apfs` sees no GPT and uses offset 0 (to confirm). The document tells the implementer to boot with `root=NAME=<label>` or `root=dkN` and `rootfstype=apfs`.

### Proposed Changes (what the document will instruct)

**Part A, loader (`boot.efi`)**
- Add `sys/lib/libsa/apfs.h` (`FS_DEF(apfs)`) and `apfs.c` implementing `apfs_open`, `apfs_close`, `apfs_read`, `apfs_write` (returns `EROFS`), `apfs_seek`, `apfs_stat`, and `apfs_ls` under `LIBSA_ENABLE_LS_OP`.
- Add `apfs.c` to `SRCS` in `sys/lib/libsa/Makefile` under a `SA_INCLUDE_APFS`-style switch, and add `-DSUPPORT_APFS` to `efiboot/Makefile.efiboot`.
- In `efiboot/conf.c`, add `FS_OPS(null)` to `file_system[]`, `FS_OPS(apfs)` to `file_system_disk[]`, and the include, all under `#ifdef SUPPORT_APFS`, keeping the array lengths equal.
- Reader algorithm: read block 0 for `nx_block_size` and the descriptor ring; scan the ring for the valid container superblock with the highest XID; look up `nx_fs_oid[0]` in the container object map at that XID; read the volume superblock; look up the volume object map and `apfs_root_tree_oid`; resolve a path one component at a time with a hashed drec key; read the inode for size; read extents; copy data to the caller.
- Resolve a partition by GPT type GUID or by `NAME=` label through the existing `biosdisk` code; add a probe that fails fast when block 0 does not hold `NXSB`, so the other readers still get their turn.

**Part B, kernel**
- Refactor `apfs_mount` into `apfs_mountfs` and add the root-mount wrapper modeled on `ffs_mountroot`.
- Replace the `apfs_mountroot` stub. Handle `MNT_UPDATE`, as decided above.
- Reduce per-lookup `printf` noise in `apfs_vnops.c` and `apfs_loadvnode`, which would flood the console on a root filesystem.
- Add `file-system APFS` to the kernel config in use (already in `GENERIC_BLUEBERRY`) and pass the root spec from the loader through the bootinfo path (`BTINFO_BOOTPATH`).

**Part C, disk layout and install**
- Layout: GPT with an ESP (FAT, `bootx64.efi` = `boot.efi`, optional `boot.cfg`) plus an APFS partition holding `/netbsd` and the root tree.
- Populating: `newfs_apfs` makes an empty volume and there is no `makefs` for APFS. The document describes bootstrapping by booting once from FFS or a live image, mounting the APFS partition with the kernel driver, and copying `/netbsd`, `/etc` and the system sets, then running `sync` and unmounting.
- `installboot` and `efiboot` installation steps for the ESP.

### Architecture Diagram

```mermaid
graph LR
  FW[UEFI firmware] --> ESP[ESP FAT: boot.efi]
  ESP --> L[efiboot: devopen]
  L --> T[file_system_disk table]
  T --> A[libsa apfs.c reader]
  A --> P[APFS partition on GPT]
  A --> K[netbsd kernel image]
  K --> E[kernel starts]
  E --> R[vfs_mountroot]
  R --> M[apfs_mountroot / apfs_mountfs]
  M --> P
```

### Data Models / Contracts

```c
/* sys/lib/libsa/apfs.h */
FS_DEF(apfs);

/* sys/fs/apfs/apfs.h */
int apfs_mountfs(struct vnode *devvp, struct mount *mp, struct lwp *l);
int apfs_mountroot(void);
```

### Risks

- **Reader correctness is unproven on real firmware.** Mitigation: test in QEMU with OVMF first, and host-test the reader against images from `newfs_apfs` and the kernel driver.
- **Checkpoint selection errors.** A loader that reads block 0 only (instead of the newest ring checkpoint) will see stale data, as the earlier disk dumps showed. The document makes the ring scan mandatory.
- **Loader and kernel disagree on a half-written commit.** Both must pick the same newest valid checkpoint. Mitigation: share the rule and test with images taken mid-sequence.
- **Root mount read-write on an untested driver.** The write path is not built or run in a kernel in this tree. Mitigation: mount root read-only first.
- **Memory in the loader.** Mitigation: bound the node cache and reject files above a size limit with a clear message.
- **Unverified claims.** Several items (libsa open loop, wedge offset, bootinfo path) are marked "to confirm" in the document and are verified in the last delivery step.

### Alternatives Considered

- Load a third-party EFI APFS driver (as rEFInd does). It needs a binary NetBSD cannot ship and gives the kernel nothing, so a native reader is preferred.
- Keep the kernel on the ESP (FAT) and only mount root from APFS. This needs only the kernel half and is the lowest-risk first milestone; the document recommends it as Milestone 0.

# Testing

### Validation Approach

The task produces a document, so validation is checking that it is accurate and complete. No kernel or loader is built here.
- Re-open each cited file and function and confirm the name, line range and behavior quoted.
- Run `grep` for each symbol mentioned (`file_system_disk`, `FS_OPS`, `apfs_mountroot`, `ffs_mountroot`, `GPT_ENT_TYPE_APPLE_APFS`) and confirm it exists.
- Check that every "to confirm" item is either confirmed against code or left marked.

### Key Scenarios

- A reader can follow Part A to the point of having a compiled `boot.efi` that lists `/` of an APFS volume with the `ls` command.
- A reader can follow Part B to the point of the kernel mounting APFS as `/`.
- The document's QEMU procedure names the OVMF firmware, the disk image layout and the expected console output.

### Edge Cases

- Disk with no ESP, with two APFS partitions, or with a stale block 0 and a newer checkpoint in the ring.
- Kernel path with a mixed-case name on a case-insensitive volume.
- A kernel file with more than one extent.

### Test Changes

- None to code. The document lists the host test, QEMU test and `apfs_audit.py` runs an implementer should add.

# Delivery Steps

###   Step 1: Write the boot chain, constraints and design overview
`documentations/booting-from-apfs.md` exists and explains today's chain, why the ESP stays FAT, and the proposed chain with a diagram.

- Create the file with sections: Overview, How booting works today, What is missing, Decisions, Milestones (Milestone 0 is kernel on ESP with APFS root).
- Cite `efiboot/conf.c`, `devopen.c`, `Makefile.efiboot`, `libsa/stand.h`, `vfs_mount.c` and `apfs_vfsops.c` with the line facts found during investigation.
- Add the Mermaid diagram from the Technical Design.

###   Step 2: Write Part A, the libsa APFS reader and loader wiring
A developer can follow numbered steps to add a read-only APFS reader and register it in `boot.efi`.

- Describe the `fs_ops` functions to implement, modeled on `ext2fs.c`, and the file and Makefile changes (`libsa/Makefile`, `Makefile.efiboot`, `efiboot/conf.c`).
- Give the read algorithm in order, with the structures and constants to copy from `sys/fs/apfs/apfs.h` and `apfs_subr.c`.
- State limits (no compression, snapshots, encryption, non-ASCII hashes in v1) and the error messages to print.
- Include a verify check per step (for example `ls` of `/` at the boot prompt).

###   Step 3: Write Part B and Part C, the kernel root mount and install procedure
A developer can follow numbered steps to mount APFS as root and to build a bootable disk.

- Describe the `apfs_mountfs` split, `apfs_mountroot` modeled on `ffs_mountroot`, the `MNT_UPDATE` decision, root spec and `rootfstype`, and removal of the noisy `printf` calls.
- Describe the GPT layout, ESP contents, and the bootstrap procedure to populate the APFS partition, including `sync` and unmount.
- Note that `newfs_apfs` and `makefs` cannot add files, and why the bootstrap step is needed.

###   Step 4: Add the test plan, risks and links, then verify the document
The document is complete, linked, and every citation has been re-checked against the tree.

- Write the QEMU and OVMF procedure, the host reader test, `apfs_audit.py` runs, risks and alternatives.
- Link the document from `documentations/README.md` and add follow-up items (BIOS boot, non-ASCII names, compression) to `TODO.md`.
- Re-open each cited file, resolve or keep the "to confirm" markers (libsa open loop, wedge offset, bootinfo path), and fix any wrong citation.
