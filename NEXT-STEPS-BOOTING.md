# NETBSD AArch64 APFS Boot Integration Plan

## 🎯 Goal
To successfully build a bootable NetBSD AArch64 disk image that utilizes APFS as the filesystem, properly encapsulated within a GUID Partition Table (GPT) container. This completes the end-to-end feature integration for modern hardware compatibility.

## Status

The APFS image workflow is not implemented. `build.sh` accepts filesystem
selection but stops at APFS disk-image creation rather than producing an FFS
image or executing the preserved simulated prototype. The helper
script can create and validate GPT images, rejects population, and can invoke the
standalone `sbin/newfs_apfs` formatter on an existing image. Fresh 64 MiB
regular-file images formatted on Linux using test compatibility headers passed
the accounting audit in both case modes, including a run through the wrapper.
The formatter created a GPT on each blank file; integration must account for
that behavior. NetBSD disk devices, population and booting remain unverified;
the old disk-image test uses mocks.

`GENERIC_BLUEBERRY` includes APFS and GPT wedge discovery, but
`apfs_mountroot` returns `EOPNOTSUPP`. The EFI loader's experimental APFS
reader is opt-in; APFS root mounting still needs implementation and
verification, regardless of how the kernel is loaded.

The EFI loader tries kernel names in `sys/stand/efiboot/boot.c`; `exec.c`
passes them to `loadfile()`, and `sys/lib/libsa/open.c` tries the registered
filesystem operations. The EFI GPT scanner recognizes APFS partitions. An
experimental read-only reader is available with `EFIBOOT_APFS=yes`; it has
not been verified in a built EFI loader or in a boot.

Standalone read-only primitives include container probing, restricted
checkpoint selection, physical object-map lookup, and exact lookup in virtual
filesystem trees with caller-provided key ordering, restricted ASCII path
resolution, volume bootstrap, and multi-extent file reads.
Checkpoint selection is tested on freshly formatted images and supports a
single checkpoint map with single-block ephemeral mappings; it does not
validate all referenced metadata.
Filesystem-tree lookup and file reads have synthetic tests and validate the
search path only. The opt-in adapter has synthetic open, seek and read tests,
including a file spanning extents. It supports the first volume only, with
case-sensitive unencrypted files and restricted ASCII paths; it has no symlink
or directory-listing support. Loading a real kernel and boot verification remain
open. Unsupported encryption, compression, and metadata must be rejected.
Firmware filesystem access is separate and depends on firmware support.

The amd64 `GENERIC_BLUEBERRY` kernel and release completed via
`the-build-command.sh`; the subsequent APFS disk-image step failed because
population is not implemented. No populated image or boot has been verified.
The current image selection applies to `disk-image` only, not the existing
`install-image` or `live-image` operations.

Root-mount work needs shared mount initialization for the already-open root
device, balanced vnode ownership on failed probes, and validation of the root
directory before publishing the mount. Initially use a read-only mount and
test failure paths and device/volume selection; ordinary mounts' pathname
lookup cannot be used directly for the root device.

## Linux image population

`sys/rump/fs/lib/libapfs` is configured to build the existing kernel APFS
sources as a rump filesystem component. A POSIX-hosted rump build may reuse the
driver from a Linux library and CLI, but neither that build nor APFS mounting
and writing through it has been verified here. A population API must provide
exclusive image access, checked synchronization and error reporting, and a
defined policy for preserving the release tree's metadata and special files.

Before enabling writes, address and test crash-safe accounting of spill-list
frees, shared extent and snapshot ownership, ambiguous errors after checkpoint
publication, and incomplete checkpoint reads. Also account for the existing
interior B-tree split and contiguous allocation limits. Audit populated images
and exercise allocation, replacement, freeing and injected failures; a
successful mount alone does not establish block-accounting correctness.

Concrete blockers in the current writer:

See `DATA-INTEGRITY-RISKS-TODO.md` for the filesystem implementor handoff,
source references and required failure and recovery tests.

- [ ] Make overflow frees durable before publishing the checkpoint: the
  `am_spill` list in `apfs_tx_commit` exists only in memory and is lost on a
  crash before a later transaction drains it. Test spill overflow and crashes
  around checkpoint publication and audit the recovered image.
- [ ] Account for shared extents and snapshots before `apfs_extent_replace`
  frees replaced blocks, or reliably reject all affected volumes and files.
  Test replacement and deletion with shared data.
- [ ] Fail safely on incomplete checkpoint-map reads and an unreadable or
  invalid previous container superblock instead of publishing incomplete or
  zero-filled metadata. Exercise read failures and corrupted checkpoints.
- [ ] Resolve the ambiguous post-publication flush error: a committed
  checkpoint can coexist with an error return and restored cached inode state.
  Test failure and recovery at both flush boundaries.
- [ ] Build and test the rump APFS component on Linux before implementing a
  checked, exclusive-access population API and `cp_to_apfs` CLI. Verify
  metadata preservation, unsupported inputs, synchronization and failure paths.
- [ ] Produce the existing FFS live image and a separate `-apfs-live` image
  using independent intermediates; audit the populated APFS image and verify
  actual boot and root mounting before claiming it is bootable.

For amd64 live images, retain the existing FFS output and use separate work
directories for the APFS variant. The current live-image makefiles hard-code
FFS construction, root fstab, partition and boot choices; each requires an
APFS-specific implementation and boot validation before publishing that image.

## Remaining work

- [x] Implement and test a standalone GPT image helper that validates both headers and partition bounds.
- [ ] Replace the simulated GPT workflow in `build.sh` with real partition creation.
- [ ] Integrate the real APFS formatter and verify the resulting filesystem and block accounting.
- [ ] Populate the filesystem with the complete system tree, preserving required metadata, hard links and device nodes.
- [ ] Integrate the image workflow into `build.sh`, with checked failures and no simulated success.
- [ ] Replace the mock disk image test with tests of real image creation, population and failure paths.
- [ ] Establish bootloader access to the kernel and verify APFS root support and booting on AArch64.
- [ ] Run `the-build-command.sh` successfully and audit the resulting populated image with `sys/fs/apfs/tools/apfs_audit.py`; also pass its self-test.
- [ ] Remove the preserved placeholder prototype once real functionality replaces it.

## BOOTING-TODO

- [ ] Implement case-insensitive APFS name lookup.
- [ ] Implement APFS Unicode normalization and collation for name lookup.
- [ ] Implement lookup and reading of compressed files.
- [ ] Build and verify the EFI reader and APFS root mount on amd64.