---
sessionId: session-261217-232009-qmbl
---

# Requirements

### Overview & Goals

Support case-sensitive APFS volumes end to end: the NetBSD driver (`sys/fs/apfs`) reads and writes them correctly, `newfs_apfs` can format them (`-s`), real Unicode name handling replaces the ASCII-only hash, and the audit tools understand them.

The reference disk (a 2 GB macOS-formatted case-sensitive volume, `/dev/sdc`) was decoded while planning. It shows that macOS uses the same hashed directory key layout on both volume kinds. A case-sensitive volume has incompatible-feature value `0x8` (the case-insensitive reference image has `0x1`), and its name hash is computed without case folding. So the driver already mounts such a disk and handles ASCII names. The missing parts are the formatter, non-ASCII names, name comparison on case-insensitive volumes, and the audit tools.

### Scope

**In Scope**
- Driver: derive the name-handling mode (case folding, NFD) once at mount from the volume's incompatible-feature flags, and use it in create, mkdir, unlink, rmdir, symlink, rename, lookup and readdir.
- Driver: replace the ASCII-only `apfs_name_hash` with the existing NFD and case-fold module (`apfs_unicode.c`), and make name comparison mode-aware.
- Formatter: a `-s` option in `sbin/newfs_apfs` (case-sensitive volume), with man page and ATF tests.
- Tools: `sys/fs/apfs/tools/apfs_audit.py` and `apfs_mac_test.sh` handle both volume kinds.
- Decoding the macOS-formatted case-sensitive disk (done while planning; results recorded below).
- Unit tests, documentation and `TODO.md` updates.

**Out of Scope**
- Encrypted, sealed or multi-volume containers.
- Changing the case-insensitive on-disk behaviour that macOS already accepts, other than fixing name comparison where it is wrong.
- An unhashed directory key layout (`j_drec_key_t` with a 16-bit length). macOS used the hashed layout on both volume kinds on the disks decoded, so it is not implemented.
- Hard links, xattr and other record types that do not carry names the volume kind affects.
- Testing the sort order of names that differ only in case. The reference disk has no such names, so this goes to `TODO.md` as an open item.

### User Stories

- As a NetBSD user, I want to mount a case-sensitive APFS volume formatted by macOS and create `Foo` and `foo` as two files, so that Unix software behaves normally.
- As a developer, I want `newfs_apfs -s` to produce a volume macOS accepts as case-sensitive, so that I can test both volume kinds without a Mac for formatting.
- As a developer, I want non-ASCII names to work, so that NFD and case-folding behave the way macOS expects.

### Functional Requirements

- The driver derives a name mode per volume. Case-sensitive volumes (no `0x1` flag) never fold case when hashing or comparing names. Case-insensitive volumes (`0x1`) fold case. All hashed volumes hash the NFD form of the name, as the Apple reference says.
- `Foo` and `foo` can coexist on a case-sensitive volume and both are found by lookup and listed by readdir. On a case-insensitive volume, creating `foo` when `Foo` exists fails with `EEXIST`, and lookup of `FOO` finds `Foo`.
- Non-ASCII names no longer fail with `EOPNOTSUPP`.
- `newfs_apfs -s` writes incompatible-feature value `0x8` (instead of `0x1`) and otherwise the same volume fields and root records macOS writes. Without `-s` the output is byte-identical to today's.
- `apfs_audit.py` reports no spurious errors on a case-sensitive image, and checks every stored directory-key hash against a recomputed one for the volume's mode.

### Non-Functional Requirements

- No change to the output of existing case-insensitive images, other than corrected name comparison.
- All new code follows `AGENTS.md`: every return value is checked, and block accounting is unchanged (the audit must stay clean).
- The kernel cannot be built or booted here, so verification is host-side tests and static compile checks, and is stated as such.

# Technical Design

### Current Implementation

- **Flags are read at each call.** `apfs.h` defines `APFS_INCOMPAT_CASE_INSENSITIVE` (0x1) and `APFS_INCOMPAT_NORMALIZATION_INSENSITIVE` (0x8). The only consumers are the `apfs_name_hash` calls (create, mkdir, unlink, symlink and rename in `apfs_subr.c`; lookup in `apfs_vnops.c`), each decoding the flags itself. The mount path (`apfs_vfsops.c`) only rejects sealed volumes, so a volume with flag `0x8` mounts today.
- **One key layout.** `j_drec_key_t` in `apfs.h` (lines 465-473) is the hashed form: `obj_id_and_type`, `name_len_and_hash`, then the name at offset 12. It is built by hand in six places in `apfs_subr.c` (around lines 6497, 7058, 7168, 7448, 7532, 7550), plus lookup in `apfs_vnops.c`. `apfs_readdir_cb` (`apfs_vnops.c`, around lines 893-990) parses the same layout. The directory-empty check in `apfs_subr.c` (around line 7148) builds a zeroed `j_drec_key_t` as a scan start key. This layout is correct for both volume kinds (see the decode below).
- **Ordering.** `apfs_key_compare` (`apfs_subr.c`, line 1806) orders drec keys by hash bits, then by name length and `memcmp` of the bytes. It takes no volume argument. This is a raw byte compare, so on a case-insensitive volume `FOO` and `foo` hash equal but compare unequal, and lookup would miss. This looks like an existing bug.
- **Hash.** `apfs_name_hash` (`apfs_vnops.c`, line 150) does CRC-32C over UTF-32 code points, low 22 bits, and lower-cases only ASCII. For any non-ASCII code point on a case- or normalization-insensitive volume it returns `EOPNOTSUPP`. On a volume with neither flag it hashes the raw code points with no NFD, whereas the Apple reference says the hash is computed over the NFD form.
- **Unused Unicode module.** `apfs_unicode.c`, `apfs_unicode.h` and `apfs_unicode_data.h` provide `apfs_unicode_transform(src, len, flags, &out, &outlen)` with `APFS_UNICODE_NFD` and `APFS_UNICODE_CASEFOLD`, but nothing calls it.
- **Formatter.** `sbin/newfs_apfs/newfs_apfs.c` hard-codes `APFS_INCOMPAT_CASE_INSENSITIVE` for the volume (line 1352), uses `drec_name_hash` (ASCII lower-casing only, line 897) and `build_drec_key` (hashed layout, line 1094), and orders the `root` and `private-dir` records by hash (around line 1435). `getopt` accepts only `-v`. The man page lists case-sensitive volumes as unsupported.
- **Apple reference.** It defines `j_drec_key_t` (header, 16-bit `name_len`, name; no hash) and `j_drec_hashed_key_t` (32-bit length and hash). It does not say which volume flags select which, and the text under `j_drec_key_t` contradicts its struct.
- **Decoded reference disk (`/dev/sdc`, XID 200, volume `2GIG`).** Incompatible features `0x8`, features `0x2`, read-only compatible `0`, `fs_flags` 1, role 0, the same wrapped crypto state and `cloneinfo_epoch` 16 as the case-insensitive reference image (`~/Downloads/apfs-disk.img`, incompatible `0x1`). Directory keys are hashed, with the name at offset 12. Stored hashes match a CRC-32C of the unfolded UTF-32 name: `.Spotlight-V100` stores `0x2cadf8`, which equals the unfolded hash and not the folded one (`0x8b785`); `.fseventsd` stores `0x272f85`. The hashes of `root` (`0xb671e405` key word) and `private-dir` (`0xaca68c0c`) are the same on both volume kinds because the names are lower case. The only volume-superblock difference found is the incompatible flag.

### Key Decisions

- **Keep the hashed key layout for both volume kinds.** The decode shows macOS does it, so no unhashed key is written or parsed.
- **Case sensitivity is the absence of `0x1`.** `case_insensitive = (incompat & 0x1)`. Folding is applied only then. NFD is applied to the hash input on every volume, as the reference states. The existing ASCII hash results are unchanged, because NFD of ASCII is the identity.
- **Volume mode lives in the mount.** Compute `am_name_casefold` and `am_name_nfd` once at mount in `struct apfsmount` (`apfs.h`), in `apfs_vfsops.c`. No per-call flag decoding.
- **One key helper, not six copies.** Add `apfs_drec_key_build()` and `apfs_drec_key_name()` so the six hand-built keys, lookup and readdir share one layout and the mode-aware hash. This is a refactor, not a new layout.
- **Comparison is mode-aware.** `apfs_key_compare` receives the mount's mode. It orders by hash, then by the name after the mode's transform (NFD, plus folding on case-insensitive volumes). This also fixes `FOO` versus `foo` on case-insensitive volumes.
- **Use the existing Unicode module.** `apfs_name_hash` and name comparison call `apfs_unicode_transform` with flags derived from the mode, instead of adding a second implementation.
- **No behaviour change for existing images.** Hashes of ASCII names stay identical, so records already on disk still resolve.

### Proposed Changes

- `apfs.h`: add `am_name_casefold` and `am_name_nfd` to `struct apfsmount`; declare the key helpers and the new `apfs_name_hash` signature.
- `apfs_vfsops.c`: set the mode fields from `apfs_incompatible_features` at mount. No change to which volumes are accepted.
- `apfs_subr.c`: add the key helpers; replace the six hand-built keys; make `apfs_key_compare` mode-aware; update the directory-empty scan start key.
- `apfs_vnops.c`: lookup uses the helpers; `apfs_readdir_cb` takes the name through `apfs_drec_key_name()`; `apfs_name_hash` moves to the Unicode pipeline and loses the `EOPNOTSUPP` branch. On case-insensitive volumes, create and rename check for an existing name that matches after folding.
- `newfs_apfs.c`: `-s` flag selects incompatible value `0x8` instead of `0x1` and the unfolded hash in `drec_name_hash`; usage text; man page updated.
- `apfs_audit.py`: read the volume's incompatible flags and recompute and compare every stored drec hash. `apfs_mac_test.sh`: optional collision check (`Foo` and `foo`) for case-sensitive images.

### Data Models / Contracts

```c
int apfs_drec_key_build(const struct apfsmount *, oid_t parent,
    const char *name, size_t namelen, void **keyp, size_t *keylenp);
int apfs_drec_key_name(const struct apfsmount *, const void *key,
    size_t keylen, const char **namep, size_t *namelenp);
int apfs_name_hash(const struct apfsmount *, const char *, size_t, uint32_t *);
int apfs_name_equal(const struct apfsmount *, const char *, size_t,
    const char *, size_t, bool *);
```

`apfs_drec_key_build` allocates with `kmem_zalloc` and the caller frees with the returned length. All return values are checked per `AGENTS.md`.

### Architecture Diagram

```mermaid
graph LR
  M[apfs_mount: incompat flags] --> F[am_name_casefold, am_name_nfd]
  F --> K[apfs_drec_key_build / _name]
  K --> C[create mkdir unlink symlink rename]
  K --> L[lookup readdir]
  F --> X[apfs_key_compare]
  U[apfs_unicode_transform] --> H[apfs_name_hash]
  U --> E[apfs_name_equal]
  H --> K
  E --> X
  N[newfs_apfs -s] --> D[on-disk volume]
  C --> D
  A[apfs_audit.py] --> D
```

### File Structure

- Modified: `sys/fs/apfs/apfs.h`, `apfs_subr.c`, `apfs_vnops.c`, `apfs_vfsops.c`; possibly `sys/fs/apfs/files.apfs` only if a new file is added (none planned).
- Modified: `sbin/newfs_apfs/newfs_apfs.c`, `newfs_apfs.8`; `tests/sbin/newfs_apfs/t_newfs_apfs.sh`.
- Modified: `sys/fs/apfs/tools/apfs_audit.py`, `apfs_mac_test.sh`.
- Added: a host-side test for the key and name helpers under `tests/fs/apfs/` (pattern of `t_spaceman.c` and `t_vfs_rw.c`).
- Modified: `TODO.md`, and the APFS driver docs under `documentations/web/apfs-driver/pages/`.

### Risks

- **Non-ASCII hash inputs are unverified against macOS.** The reference disk holds only ASCII names, so NFD handling and, for case-insensitive volumes, the exact fold table are checked against the Apple reference only. Mitigation: record it in `TODO.md` and ask for a macOS-written non-ASCII name test later.
- **Ordering within equal hashes and between case variants.** The sort order macOS uses is not in the reference, and the disk has no case-variant names. Mitigation: sort by the transformed name, and record the open item in `TODO.md` as requested.
- **Normalization flag semantics.** The case-sensitive volume has `0x8` and the case-insensitive reference has `0x1` without `0x8`. Mitigation: the driver keys folding on `0x1` only and hashes NFD everywhere, and the flag combinations are listed in `TODO.md` for a macOS check.
- **Unicode cost and memory.** `apfs_unicode_transform` allocates with `KM_SLEEP`, up to 12 times the name length. Mitigation: names are at most 255 bytes, so callers free the result on every path, and the transform is called outside tight loops where possible.
- **Compare function used in tree walks.** `apfs_key_compare` is also called during insert and delete. A wrong compare corrupts ordering. Mitigation: host tests of the compare with equal-hash and case-variant names; run the audit on images written by the new code.
- **Existing images.** A case-sensitive disk written by the old driver used the same hash without folding, so its records already match. Mitigation: the new audit hash check confirms this on a written image.

# Testing

### Validation Approach

- Host-side: compile the key and name helpers with the existing test pattern in `tests/fs/apfs` and run them on vectors. This runs here without a kernel.
- Formatter: build `newfs_apfs` on the host with the stub headers used earlier, run it with and without `-s`, and run `apfs_audit.py` and `--selftest` on the images.
- Static: `gcc -fsyntax-only -Wall` on `apfs_subr.c`, `apfs_vnops.c` and `apfs_vfsops.c` against the stub headers.
- Not verifiable here: a kernel build or boot, and a macOS mount. These are listed as follow-ups for the user.

### Key Scenarios

- Key build and parse round-trip, including the longest legal name (254 bytes plus NUL).
- Case-sensitive: `Foo` and `foo` compare unequal, sort deterministically, and both resolve.
- Case-insensitive: `FOO` finds `Foo`; creating `foo` reports an existing name.
- Hash vectors from the decoded disk: unfolded hashes `.Spotlight-V100` gives `0x2cadf8` (folding it would give `0x8b785`), `.fseventsd` gives `0x272f85`, `root` gives key word `0xb671e405`, `private-dir` gives `0xaca68c0c`.
- `newfs_apfs -s`: GPT valid, incompatible flag `0x8`, all other volume fields equal to the default image, audit clean. Without `-s`: output unchanged from today.

### Edge Cases

- Invalid UTF-8 and overlong sequences return `EILSEQ`.
- Names that expand under NFD or case-folding (the transform's 12x worst case).
- Names whose hashes collide on a case-insensitive volume but differ in bytes.
- Which volumes are accepted at mount does not change (only sealed-volume handling applies today).
- A read-only mount does not run any write path.

### Test Changes

- Add: host-side helper test under `tests/fs/apfs/` (key build and parse, compare, hash, name-equality).
- Add: ATF cases in `tests/sbin/newfs_apfs/t_newfs_apfs.sh` for `-s` (flag value, key layout, root records, reformat) and a regression case proving default output is still case-insensitive.
- Extend: `apfs_audit.py --selftest` with a case-sensitive fixture.
- Not added: kernel-level mount tests, because the kernel cannot be run here. `TODO.md` records them.

# Delivery Steps

### ✓ Step 1: Record the reference-disk findings and open items in TODO.md
The volume flags, key layout and hash vectors decoded from the macOS case-sensitive disk, and what remains unverified, are written down in `TODO.md`.

- The decode is already done, read-only, on `/dev/sdc` (XID 200): incompatible features `0x8`, hashed keys with the name at offset 12, hash computed over the unfolded name.
- Add a `TODO.md` section with those findings and the hash vectors (`.Spotlight-V100`, `.fseventsd`, `root`, `private-dir`).
- Add the open items as checkboxes: sort order of names that differ only in case (requested by the user; the disk has no such names), non-ASCII hashing against macOS, the `0x1` versus `0x8` flag semantics, and kernel and macOS verification.

### ✓ Step 2: Add the drec key helpers and mode-aware comparison to the driver
Every create, mkdir, unlink, rmdir, symlink, rename, lookup and readdir builds and parses directory keys through shared helpers that follow the volume's name mode.

- `apfs.h`: add `am_name_casefold` and `am_name_nfd` to `struct apfsmount` and the helper prototypes.
- `apfs_vfsops.c`: set the fields at mount from `apfs_incompatible_features`.
- `apfs_subr.c`: add `apfs_drec_key_build` and `apfs_drec_key_name`; replace the six hand-built keys and the directory-empty scan key; make `apfs_key_compare` and its callers mode-aware.
- `apfs_vnops.c`: switch lookup and `apfs_readdir_cb` to the helpers.
- Check every return value and free every allocation on all paths.
- Add the host-side key build, parse and compare tests under `tests/fs/apfs/` and run the syntax check on the three driver files.

### ✓ Step 3: Replace the ASCII hash with the Unicode pipeline
Non-ASCII names work on every volume kind, and name equality follows the volume's case and normalization rules.

- Rewrite `apfs_name_hash` in `apfs_vnops.c` to call `apfs_unicode_transform` with NFD, and case-fold when the volume requires it; remove the `EOPNOTSUPP` branch.
- Add `apfs_name_equal` and use it in the key compare for equal hashes, which also fixes `FOO` versus `foo` on case-insensitive volumes.
- Make create and rename return `EEXIST` when a folded match already exists on a case-insensitive volume.
- Add the hash and equality vectors to the host-side test: the ASCII vectors decoded from the reference disk, plus non-ASCII cases checked only against the Apple reference (NFD and fold rules), marked unverified against macOS. Confirm the ASCII results still equal `0xb671e405` and `0xaca68c0c`.

### ✓ Step 4: Add `newfs_apfs -s` for case-sensitive volumes
The formatter can create a case-sensitive volume that matches what macOS writes, and the default output is unchanged.

- `newfs_apfs.c`: accept `-s`; write incompatible-feature value `0x8` instead of `0x1`, and make `drec_name_hash` skip case folding; update `usage()`.
- Keep the root and private-dir records, inode records and crypto state identical to the current output. Their hashes do not change because the names are lower case.
- `newfs_apfs.8`: document `-s` and remove case-sensitive from the unsupported list.
- `t_newfs_apfs.sh`: add ATF cases for `-s` and a regression case for the default.
- Build the formatter with the host stubs, run it at several sizes with `-s`, and run `apfs_audit.py` on each image.

### ✓ Step 5: Teach the audit and macOS test tools about volume kinds
The audit and the macOS test script give correct results on case-sensitive images.

- `apfs_audit.py`: read the volume's incompatible flags, recompute each stored drec hash (folding only when `0x1` is set) and report mismatches; add the `.Spotlight-V100` and `.fseventsd` vectors as a case-sensitive fixture to `--selftest`.
- Run the new check on `/dev/sdc` (XID 200) as a read-only validation.
- `apfs_mac_test.sh`: add an optional check that creates nothing but reports whether names that differ only in case are both visible on a case-sensitive volume.
- Run `--selftest` and the audit on the `-s` images from Step 4 and on `~/Downloads/apfs-disk.img`.

### ✓ Step 6: Document the change and record the follow-up work
The docs and `TODO.md` state what is done, what is only host-tested, and what still needs a kernel and a Mac.

- Add a page under `documentations/web/apfs-driver/pages/` on volume kinds, the drec key layout and name handling (with a diagram of the key layout and the mode selection), linked from `index.html` and `README.md`.
- Update `TODO.md`: kernel build and boot, macOS mount of a `-s` volume, a read-write run on a macOS-formatted case-sensitive disk, the sort order of names that differ only in case (the reference disk has none), non-ASCII hash verification against macOS, the `0x1` versus `0x8` flag semantics, and kernel-level tests.
- Add a note to `AGENTS.md` only if a new rule came out of the work; otherwise leave it unchanged.