# NETBSD AArch64 APFS Boot Integration Plan

## 🎯 Goal
To successfully build a bootable NetBSD AArch64 disk image that utilizes APFS as the filesystem, properly encapsulated within a GUID Partition Table (GPT) container. This completes the end-to-end feature integration for modern hardware compatibility.

## Status

The APFS image workflow is not implemented. `build.sh` rejects filesystem
selection rather than executing the preserved simulated prototype. The helper
script can create and validate GPT images, rejects population, and can invoke the
standalone `sbin/newfs_apfs` formatter on an existing image. Fresh 64 MiB
regular-file images formatted on Linux using test compatibility headers passed
the accounting audit in both case modes, including a run through the wrapper.
The formatter created a GPT on each blank file; integration must account for
that behavior. NetBSD disk devices, population and booting remain unverified;
the old disk-image test uses mocks.

`GENERIC_BLUEBERRY` includes APFS and GPT wedge discovery, but
`apfs_mountroot` returns `EOPNOTSUPP`. The EFI loader has no native APFS
filesystem reader; a separate supported boot filesystem could provide the
kernel, but APFS root mounting still needs implementation and verification.

The EFI loader tries kernel names in `sys/stand/efiboot/boot.c`; `exec.c`
passes them to `loadfile()`, and `sys/lib/libsa/open.c` tries the filesystem
operations registered in `sys/stand/efiboot/conf.c`. A native APFS reader
must implement those operations, resolve the selected checkpoint and volume,
traverse the object map and filesystem trees to find the kernel, and read its
extents. It must reject unsupported encryption, compression, and metadata
rather than return incorrect data. The EFI GPT scanner in `efiblock.c` also
skips the Apple APFS partition type; discovery and default-device selection
need updating when the reader is ready. Firmware filesystem access is separate
and depends on firmware support. `sys/lib/libsa/apfs_probe.c` provides a
tested read-only container-superblock probe; it is not linked into the loader
and does not perform checkpoint selection or filesystem traversal.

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