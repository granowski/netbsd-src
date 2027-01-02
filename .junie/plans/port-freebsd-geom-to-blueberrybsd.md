---
sessionId: session-261203-235710-1soq
---

# Requirements

### Overview & Goals

Port FreeBSD's GEOM disk-management framework (`sys/geom/` from `~/Repositories/freebsd-src`) and its userland `geom` command into BlueberryBSD (the NetBSD-based tree at `/Users/granowski/Repositories/src`), so that disks and partitions are exposed as GEOM providers and can be inspected and transformed with the familiar `geom` CLI.

### Scope

**In Scope**
- Full kernel port of the GEOM core (`geom_subr.c`, `geom_io.c`, `geom_event.c`, `geom_kern.c`, `geom_disk.c`, `geom_dev.c`, `geom_slice.c`, `geom_ctl.c`).
- Platform shim layer that supplies the FreeBSD kernel APIs GEOM depends on but NetBSD lacks (string buffers, devstat, kobj-style method tables, bio/buf translation, locking names).
- Read-only inspection commands (`list`, `status`, `providers`, `disk`, `conf`).
- Partition classes: `part` (MBR, GPT, BSD, EBR, APM) and `label` (disk ident, GPT labels, UFS labels).
- Stacking classes: `mirror`, `stripe`, `concat`.
- Userland `geom` CLI and `libgeom` ported from `sbin/geom/` and `lib/libgeom/`.

**Out of Scope**
- `eli`, `gate`, `journal`, `uzip`, `virstor`, `raid3`, `shsec`, `multipath`, `cache`, `ccd`, `linux_lvm`, `flashmap`, `zoned`, `union`, and the mountver/nop/zero test classes (may be added later).
- Replacing NetBSD's existing `dkwedge`, `dm`, or RAIDframe subsystems.
- Booting from GEOM-managed disks.

### User Stories

- As a BlueberryBSD user, I want to run `geom list` and see all disks and partitions so that I can understand my storage layout.
- As a BlueberryBSD user, I want to create a mirror or stripe with `geom mirror label` / `geom stripe label` so that I can build software RAID volumes.
- As a developer, I want the port to be staged so that each milestone is buildable and testable on its own.

### Functional Requirements

- Kernel option `GEOM` enables the framework; a kernel without it must build and behave exactly as today.
- Every `struct disk` registered by the NetBSD disk drivers appears as a GEOM provider (`disk` class) with correct `mediasize` and `sectorsize`.
- `geom list` and `geom status` produce output in the same format as FreeBSD for the supported classes.
- Partition classes expose partitions as providers; mirror/stripe/concat create providers that can be opened and read/written.
- Existing NetBSD `dkwedge` behavior is unchanged for disks that are not claimed by GEOM.

### Non-Functional Requirements

- Licensing: FreeBSD GEOM sources are BSD-3-Clause; keep the original copyright headers and add an entry in the relevant NetBSD license/notes location.
- No regression in existing disk I/O paths when the `GEOM` option is absent.
- Build must succeed for at least one reference architecture (e.g. amd64) via `build.sh`.

# Technical Design

### Current Implementation

- **Disk layer:** `struct disk` and disk ioctls are declared in `sys/sys/disk.h`; I/O queues use `sys/sys/bufq.h` and `struct buf` from `sys/sys/buf.h`.
- **Partitions today:** `sys/dev/dkwedge/dk.c` creates wedges (pseudo-devices per partition) and the parsers `dkwedge_mbr.c`, `dkwedge_gpt.c`, `dkwedge_bsdlabel.c`, `dkwedge_apple.c`, `dkwedge_rdb.c`, `dkwedge_tos.c` run at attach time via `sys/kern/subr_disk_mbr.c`.
- **Existing stacking:** `sys/dev/dm/` (device-mapper) and `sys/dev/raidframe/` already provide volume management; they are not replaced.
- **Locking / stats:** NetBSD uses `sys/sys/mutex.h`, `sys/sys/rwlock.h`, and `sys/sys/iostat.h`.
- **FreeBSD source (to be ported):** `sys/geom/geom.h` defines `g_class`, `g_geom`, `g_provider`, `g_consumer`, and `g_bioq`; `sys/geom/geom_int.h` holds internal state; `sys/geom/part/g_part_if.m` is a kobj interface file; `sys/geom/geom_disk.c` wraps disks.
- **Missing on NetBSD:** no `sys/sys/sbuf.h` / `kern/subr_sbuf.c`; FreeBSD `devstat` and kobj method dispatch have no direct equivalent.
- **Userland (to be ported):** `sbin/geom/core` and `sbin/geom/misc` (CLI), `lib/libgeom/geom_ctl.c`, `geom_getxml.c`, `geom_xml2tree.c`, `geom_stats.c`.

### Key Decisions

- **Full kernel port with shims:** port `sys/geom/` largely verbatim, and implement a thin `sys/geom/shim/` (or `sys/kern/subr_geom_compat.c`) layer for sbuf, devstat (mapped to `iostat`), kobj (replaced by plain function-pointer tables generated from `g_part_if.m`), and bio (`g_bio` translated to/from `struct buf`). Rationale: keeps diffs against FreeBSD auditable and lets later classes be imported unchanged.
- **Control channel:** replace FreeBSD's gctl device with a NetBSD character device node (cdevsw entry in `sys/sys/conf.h` terms) plus an ioctl that carries the same request structure used by `lib/libgeom/geom_ctl.c`.
- **Partition coexistence:** GEOM `part` classes and `dkwedge` must not both claim the same disk. Default: dkwedge keeps claiming disks; GEOM partition providers are opt-in per disk via a `geom` sysctl/ioctl flag. Rationale: avoids double-attaching partitions and preserves existing behavior.
- **Stacking classes stay separate from dm/RAIDframe:** `mirror`, `stripe`, `concat` are ported as GEOM classes and do not modify `sys/dev/dm/` or `sys/dev/raidframe/`.

### Data Models / Contracts

```c
/* shim: bio translation */
struct g_bio *g_bio_from_buf(struct buf *bp);
void          g_bio_complete(struct g_bio *bp, int error);

/* shim: kobj replacement for g_part_if.m */
struct g_part_ops {
	int (*probe)(struct g_part_table *, struct g_consumer *);
	int (*read)(struct g_part_table *, struct g_consumer *);
	/* ... remaining methods from g_part_if.m ... */
};
```

- The `g_bio` shape is kept identical to FreeBSD's so classes compile unchanged; only the translation to `struct buf` lives in the shim.

### Proposed Changes

- Add `sys/geom/` (ported core and classes) and `sys/geom/shim/` (compat layer).
- Add `GEOM` option to the kernel configuration (`sys/conf/files`, `sys/conf/options`) and wire `geom_disk` to the existing `struct disk` registration path.
- Add `sbin/geom/` and `lib/libgeom/` userland components and register them in the relevant `Makefile`s.
- Keep dkwedge code paths untouched; add a single check in the attach path so GEOM-claimed disks skip wedge scanning.

### File Structure

**Added**
- `sys/geom/` — core (`geom_*.c`, `geom.h`, `geom_int.h`, `geom_disk.h`, `geom_slice.h`, `geom_ctl.h`), `part/`, `label/`, `mirror/`, `stripe/`, `concat/`.
- `sys/geom/shim/` — `sbuf`, devstat, kobj, bio translation.
- `sbin/geom/` — CLI (`core/`, `misc/`).
- `lib/libgeom/` — userland library.

**Modified**
- `sys/conf/files`, `sys/conf/options` — `GEOM` option and file list.
- `sys/dev/dkwedge/dk.c` (or its attach caller) — skip wedge scan for GEOM-claimed disks.
- `sys/kern/subr_disk.c` — hook for disk registration into GEOM.
- `sys/sys/conf.h` / device switch — control node registration.

### Architecture Diagram

```mermaid
graph LR
  T[geom CLI] --> L[libgeom]
  L --> C[GEOM control node]
  C --> G[GEOM core]
  G --> P[part and label classes]
  G --> S[mirror stripe concat]
  P --> B[bio shim]
  S --> B
  B --> D[struct disk and bufq]
  D --> DR[disk drivers]
```

### Risks

- **Size of the port:** `sys/geom` is about 16k lines in the parts examined (`part/g_part.c` alone is 2420 lines). Mitigation: staged delivery, and port only the classes in scope.
- **kobj replacement:** `g_part_if.m` must be translated by hand into function tables; errors here are silent. Mitigation: compile-time checks and tests that exercise every partition scheme.
- **Double-claiming disks with dkwedge:** duplicate partition devices or corrupted labels. Mitigation: explicit per-disk opt-in and a test that verifies the wedge scan is skipped.
- **Locking semantics:** `mtx`/`sx` in FreeBSD vs NetBSD `kmutex`/`krwlock`; incorrect lock order can deadlock during taste/orphan events. Mitigation: map lock types one-to-one and keep the FreeBSD lock order documented in `geom_int.h`.
- **I/O completion:** `g_bio` completion must run in a context NetBSD allows (`biodone` path). Mitigation: keep translation in the shim only.
- **Scope creep into dm/RAIDframe:** explicitly out of scope.

# Testing

### Validation Approach

- Build verification with `./build.sh` for the target architecture with and without the `GEOM` kernel option after each stage.
- ATF tests added under `tests/` (e.g. `tests/sys/geom/`) for CLI output and provider presence.
- Read-back checks: data written through a mirror/stripe/concat provider must match the source after read-back.

### Key Scenarios

- Kernel with `GEOM` boots; `geom list` shows a `disk` provider per attached disk with correct `mediasize` and `sectorsize`.
- `geom status` and `geom providers` produce non-empty, well-formed output.
- A GPT or MBR disk image attached as a memory/file-backed disk shows partition providers under the `part` class.
- `geom mirror label` over two providers creates a mirror provider; writes to it are readable from both members.
- `geom stripe` and `geom concat` create providers with the expected total size.

### Edge Cases

- Kernel built without `GEOM`: builds and boots unchanged; dkwedge wedges still appear.
- Disk claimed by GEOM does not gain dkwedge wedges (no double partitions).
- Corrupt partition table: class rejects it without panicking.
- Destroying a geom while a provider is open returns an error instead of crashing.
- Unsupported classes (e.g. `eli`) are absent from the build and produce a clear error in the CLI.

### Test Changes

- Add `tests/sys/geom/` ATF tests for each stage.
- Existing dkwedge and disk tests are run unchanged to confirm no regression.
- Skip `eli`, `gate`, and other out-of-scope class tests.

# Delivery Steps

###   Step 1: Build the GEOM platform shim layer
The shim layer provides every FreeBSD kernel API GEOM needs, so the ported core compiles on NetBSD.

- Add `sys/geom/shim/` with a string-buffer implementation (replacing FreeBSD `sbuf`, which NetBSD lacks).
- Map FreeBSD `devstat` calls onto NetBSD `sys/sys/iostat.h`.
- Implement `g_bio` <-> `struct buf` translation (`g_bio_from_buf`, `g_bio_complete`) against `sys/sys/buf.h`.
- Map `mtx`/`sx` lock names to `sys/sys/mutex.h` and `sys/sys/rwlock.h`.
- Add the `GEOM` option to `sys/conf/options` and `sys/conf/files`.
- Verify: kernel builds with `GEOM` enabled and without it, using `./build.sh`.

###   Step 2: Port the GEOM core and disk provider
Every registered `struct disk` appears as a GEOM `disk` provider with correct size and sector information.

- Copy `sys/geom/geom.h`, `geom_int.h`, `geom_subr.c`, `geom_io.c`, `geom_event.c`, `geom_kern.c`, `geom_disk.c`, `geom_disk.h`, and `geom_dev.c` into `sys/geom/`.
- Hook `geom_disk` into the disk registration path in `sys/kern/subr_disk.c`.
- Add the GEOM control node and ioctl interface, mirroring the request format used by `lib/libgeom/geom_ctl.c`.
- Verify: an ATF test in `tests/sys/geom/` confirms disk providers exist with matching `mediasize` and `sectorsize`.

###   Step 3: Add userland geom CLI and libgeom with read-only inspection
Users can run `geom list`, `geom status`, `geom providers`, `geom disk`, and `geom conf` on BlueberryBSD.

- Port `lib/libgeom/` (`geom_ctl.c`, `geom_getxml.c`, `geom_xml2tree.c`, `geom_stats.c`, `geom_util.c`) and register it in the library build.
- Port `sbin/geom/core` and `sbin/geom/misc` as the `geom` binary.
- Confirm output format matches FreeBSD for the read-only subcommands.
- Verify: ATF tests in `tests/sys/geom/` check `geom list` and `geom status` output on a running system.

###   Step 4: Port partition classes with dkwedge coexistence
Partitions on opted-in disks appear as GEOM providers, and dkwedge does not claim the same disk.

- Port `sys/geom/part/` (`g_part.c`, `g_part.h`, `g_part_mbr.c`, `g_part_gpt.c`, `g_part_bsd.c`, `g_part_ebr.c`, `g_part_apm.c`) and `label/` (`g_label.c`, `g_label_gpt.c`, `g_label_ufs.c`, `g_label_disk_ident.c`).
- Replace `g_part_if.m` with a hand-written function-pointer table (`struct g_part_ops`) because NetBSD has no kobj.
- Add a per-disk GEOM opt-in flag; have the dkwedge attach path skip wedge scanning for GEOM-claimed disks in `sys/dev/dkwedge/dk.c`.
- Verify: ATF tests attach MBR and GPT file-backed images and check partition providers, plus a test that dkwedge wedges are not created for the same disk.

###   Step 5: Port stacking classes mirror, stripe, and concat
Software mirror, stripe, and concat volumes can be created with `geom` and read and written through their providers.

- Port `sys/geom/mirror/`, `stripe/`, and `concat/`.
- Wire their control commands through the GEOM control node and `sbin/geom` subcommands (`geom mirror label`, `geom stripe label`, `geom concat label`).
- Keep them independent of `sys/dev/dm/` and `sys/dev/raidframe/`.
- Verify: ATF tests create a mirror over two file-backed disks, write data, read it back from each member, and check stripe/concat provider sizes.