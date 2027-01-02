---
sessionId: session-261206-160019-1dea
---

# Requirements

### Overview & Goals

`newfs_apfs` has no automated tests. The arbitrary-size change (round down to whole 4 KiB blocks, ignore the tail bytes) was checked only with a scratch arithmetic program. This plan adds a basic ATF test suite that runs the real `newfs_apfs` binary against regular-file images and checks the bytes it writes, so size behavior and error paths are covered by repeatable tests.

### Scope

**In Scope**
- A new ATF test directory for `newfs_apfs`, registered in `tests/sbin/Makefile`.
- Image-based checks: format regular-file images of known sizes, then read the resulting bytes back.
- Success cases: exact 1 MiB, 1 MiB + 1 byte, 1 MiB + 4095 bytes, 4 MiB + 512 bytes, and a custom `-v` volume name.
- Failure cases: 1 MiB - 1 byte, zero-length file, empty and overlong volume names, missing device argument, nonexistent device.
- Checks: NX superblock magic and `block_count` in block 0, tail bytes left unchanged, and rejected inputs leaving the image byte-identical.

**Out of Scope**
- Changing `sbin/newfs_apfs/newfs_apfs.c` or the APFS on-disk layout. The tests observe the tool; they do not refactor it.
- Real disks, device nodes, and whole-disk or partition selection. Only regular files are used, so no root access is needed.
- Mounting images and the rump-based mount tests in `tests/fs/apfs`.
- Full APFS semantic validation (object maps, Space Manager counts). That belongs to the cross-validation work in `NEXT-STEPS.md`.

### User Stories

- As a developer, I want `atf-run` to exercise `newfs_apfs` on image files, so that size regressions are caught without a real disk.
- As a developer, I want a rejected format to leave the image untouched, so that error paths are proven safe.
- As a maintainer, I want the tests to follow the existing NetBSD ATF layout, so they build and run with the normal test tree.

### Functional Requirements

- Each test creates its own image inside the ATF working directory.
- Success cases assert exit status 0, the success line with the block count, and the presence or absence of the trailing-bytes note.
- Failure cases assert a non-zero exit status, the expected stderr message, and an image that is byte-identical before and after the run.
- No test requires root privileges.

### Non-Functional Requirements

- Use only POSIX shell tools from the NetBSD base system: `dd`, `od`, `cmp`, `printf`, `tr`, `head`, `tail`.
- Byte checks are endianness-independent: expected little-endian values are built with `printf`, not read with host-order `od -t`.
- All images are at most a few MiB, so the suite runs quickly.

# Technical Design

### Current Implementation

- `sbin/newfs_apfs/newfs_apfs.c` (no tests and no `TESTS_*` hooks in `sbin/newfs_apfs/Makefile`)
  - `main()` (lines 755-798) accepts `-v`, opens the target `O_RDWR`, computes `block_count` and `tail_bytes`, and prints the success line plus the `ignoring N trailing bytes` note.
  - `format_apfs()` (lines 440-753) rejects a volume name of 0 or 256+ bytes (lines 455-459) and `block_count < 256` (lines 460-464) before any write. Block 0 is first zeroed at line 500, after those checks, so rejected runs leave the image untouched.
  - `nx_superblock_t` puts `magic` at byte offset 32, `block_size` at 36, and `block_count` at 40, all little-endian. Block 0 is rewritten last from the checkpoint copy (line 747).
- Existing test conventions:
  - `tests/sbin/Makefile` lists per-tool directories in `TESTS_SUBDIRS`. `tests/sbin/newfs/` is the shell-test example (`TESTS_SH+=`, `t_enable_quotas.sh`).
  - `tests/usr.sbin/fstyp/` contains an APFS ATF test (`t_apfs.c`), which is a C test and is not reused for the binary-level checks.
  - `tests/fs/apfs/` is a rump-based APFS suite. Its `generate_test_images.py` depends on the macOS `hdiutil` tool, so it is not reused.

### Key Decisions

- **ATF shell test that drives the installed binary, not a C test that links the formatter.** `newfs_apfs.c` has one `main()` and `static` formatter functions, so a C test would force a refactor of the tool. A shell test exercises the real binary end-to-end and matches `tests/sbin/newfs`.
- **Regular files only.** Images are created with `dd`, so no device node or root access is needed. Device and partition behavior stays out of scope.
- **Byte checks with `dd`, `od`, and `cmp`.** Expected values are built with `printf` as little-endian bytes.
- **Sentinel-filled images.** Each image is filled with a known byte pattern before formatting. After formatting, the tail bytes past `block_count * 4096` must still match the pattern, which proves the tool does not write past the container.

### File Structure

Added:
- `tests/sbin/newfs_apfs/Makefile` sets `TESTSDIR=${TESTSBASE}/sbin/newfs_apfs` and `TESTS_SH+=t_newfs_apfs`.
- `tests/sbin/newfs_apfs/t_newfs_apfs.sh` holds the helpers and the ATF test cases.

Modified:
- `tests/sbin/Makefile` adds `newfs_apfs` to `TESTS_SUBDIRS`.

### Components

- **Helpers in `t_newfs_apfs.sh`:**
  - `make_image <path> <bytes>` creates a file of the given size filled with the sentinel byte, using `dd` and `tr`.
  - `le_bytes <value> <count>` prints a value as little-endian hex bytes using `printf`.
  - `check_at <image> <offset> <hex>` compares bytes read with `od` at a given offset.
  - `check_tail <image> <offset> <length>` compares the tail with the sentinel pattern.

### Architecture Diagram

```mermaid
graph LR
  A[ATF runner] --> B[t_newfs_apfs.sh]
  B -->|make_image, atf_check| C[newfs_apfs binary]
  C -->|pwrite blocks| D[image file]
  B -->|dd, od, cmp read back| D
```

### Risks

- **Binary lookup.** The script calls `newfs_apfs` from `PATH`. Confirm in the first stage how the NetBSD test run finds the tool; if it does not, set the path explicitly in the Makefile.
- **No build on this host.** The macOS host cannot resolve the NetBSD headers, so the suite can only run in the NetBSD build environment. Locally, the script can be checked with `sh -n` and the offset arithmetic can be re-derived.
- **Shell portability.** Use only POSIX options. Confirm that `tr` accepts octal escapes on NetBSD.
- **Byte-only checks are shallow.** The suite does not verify the block 0 Fletcher-64 checksum or the Space Manager counts. A checksum check is a possible follow-up.

# Testing

### Validation Approach

Each case runs the installed `newfs_apfs` on a regular-file image created by the helpers. Assertions cover the exit status, the stdout or stderr text (matched with `atf_check`), and the bytes read back from the image. The suite runs under `atf-run` in the NetBSD build environment. On this host, the only checks are `sh -n` on the script and a re-derivation of the expected offsets and counts.

### Key Scenarios

- `exact_1mib`: a 1 MiB image formats. Stdout reports 256 blocks, there is no trailing note, bytes 32-35 of block 0 are `NXSB`, and bytes 40-47 are the little-endian value 256.
- `odd_size_1mib_plus_1`: a 1 MiB + 1 byte image formats. The note reports 1 trailing byte, `block_count` is 256, and the final byte still matches the sentinel.
- `odd_size_1mib_plus_4095`: a 1 MiB + 4095 byte image formats. The note reports 4095 trailing bytes, and the tail still matches the sentinel.
- `odd_size_4mib_plus_512`: a 4 MiB + 512 byte image formats. `block_count` is 1024, the note reports 512 trailing bytes, and the tail still matches the sentinel.
- `custom_volname`: `-v Test` is accepted, and the success line contains `"Test"`.

### Edge Cases

- `too_small_1mib_minus_1`: a 1 MiB - 1 byte image exits 1, stderr contains `target is too small: need at least 256 APFS blocks`, and the image is byte-identical to a saved copy.
- `zero_length`: a 0-byte file exits 1 with `target is too small`, and the file is still 0 bytes.
- `empty_volname`: `-v ""` on a valid 1 MiB image exits 1 with `volume name must contain 1 to 255 bytes`, and the image is unchanged.
- `overlong_volname`: a 256-character name exits 1 with the same message, and the image is unchanged.
- `missing_device`: no arguments exits 1 and stderr starts with `usage:`.
- `nonexistent_device`: a missing path exits 1 with `cannot open`.

### Test Changes

- Add `tests/sbin/newfs_apfs/Makefile` and `tests/sbin/newfs_apfs/t_newfs_apfs.sh`, and register the directory in `tests/sbin/Makefile`.
- Do not change `tests/fs/apfs` or `tests/usr.sbin/fstyp`.
- Skip a block 0 checksum assertion for now. It would need a Fletcher-64 implementation in shell, so it is recorded as a follow-up.

# Delivery Steps

### ✓ Step 1: Add the ATF test directory, helpers, and registration
The `newfs_apfs` ATF suite exists and is registered in the NetBSD test tree, with helper functions that create and inspect images.

- Create `tests/sbin/newfs_apfs/Makefile` with `TESTSDIR=${TESTSBASE}/sbin/newfs_apfs` and `TESTS_SH+=t_newfs_apfs`, following `tests/sbin/newfs/Makefile`.
- Add `newfs_apfs` to `TESTS_SUBDIRS` in `tests/sbin/Makefile`.
- Create `tests/sbin/newfs_apfs/t_newfs_apfs.sh` with the helpers `make_image`, `le_bytes`, `check_at`, and `check_tail`.
- Add the ATF `atf_test_case` and `atf_init_test_cases` boilerplate, plus the `head` and `body` functions for each case.
- Check the script with `sh -n` on this host.

### ✓ Step 2: Add success-path cases for exact and odd-sized images
The suite proves that `newfs_apfs` formats exact and odd-sized images with the correct block count, note, and untouched tail.

- Add `exact_1mib`, which checks the success line, the absence of the tail note, the `NXSB` magic at offset 32, and `block_count` 256 at offset 40.
- Add `odd_size_1mib_plus_1`, `odd_size_1mib_plus_4095`, and `odd_size_4mib_plus_512`, which check the reported block count, the trailing-bytes note, and the sentinel tail with `check_tail`.
- Add `custom_volname`, which passes `-v Test` and checks the quoted name in the success line.
- Confirm the new cases pass under `atf-run` in the NetBSD build environment.

### ✓ Step 3: Add failure-path cases that leave the image unchanged
The suite proves that rejected inputs fail with the expected message and do not modify the image.

- Add `too_small_1mib_minus_1` and `zero_length`, which expect exit 1, the `target is too small` message, and an image identical to a saved copy with `cmp`.
- Add `empty_volname` and `overlong_volname`, which expect the volume name message and an unchanged image.
- Add `missing_device` and `nonexistent_device`, which expect the `usage:` and `cannot open` messages.
- Confirm the full suite passes under `atf-run` in the NetBSD build environment.