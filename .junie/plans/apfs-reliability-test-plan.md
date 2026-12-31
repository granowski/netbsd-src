---
sessionId: session-261230-163410-sxjc
---

# Requirements

### Goal
Provide independently runnable build-host tests and NetBSD live-volume scripts that produce reproducible evidence for basic APFS read/write correctness and data preservation. Tests cannot prove absence of all corruption or guarantee safety on arbitrary disks.

### Safety and acceptance
- Default to read-only checks; write, capacity, and recovery tests require explicit acknowledgement and a disposable, backed-up image or dedicated test disk. A test directory alone does not protect other data from a driver bug.
- Refuse ambiguous/non-APFS mounts, unexpected device identity, unsafe paths, missing prerequisites, and writes without consent. Keep logs and expected data outside the tested volume; never format or select a device automatically.
- Compare pre-existing fixture contents and metadata against an externally stored manifest before and after writes and clean remount. Audit an offline image before and after mutation; require no `LEAK`, `DANGLING`, `FREED-USED`, `DOUBLE-FREE`, or `ORPHAN-EPH` findings and investigate other reported errors.
- Record pass, fail, and skip separately; missing required checks or fixtures make the overall qualification inconclusive, not a pass. Clearly distinguish clean-remount durability from crash or power-loss durability.

# Technical Design

### Existing foundation
`tests/fs/apfs/Makefile` registers the rump ATF suite in `t_vfs_rw.c`, which already covers CRUD, truncation, zero filling, read-only rejection and remounts. `run_t_*.sh` compile extracted real driver helpers with host stubs. `tests/fs/common/fstest_apfs.c` expects a fixture at `/tmp/apfs_test_images/fresh_50m.dmg`; its fallback invokes `generate_test_images.py`, which relies on macOS `hdiutil` and currently hardcodes its output directory. `sys/fs/apfs/tools/apfs_audit.py` audits a selected checkpoint; `apfs_mac_test.sh` supplies optional independent macOS checks.

### Design
Keep host and target stages separate, exchanging explicit fixture paths, manifests, image copies and result directories. Use existing host-test and ATF patterns rather than duplicating coverage; add deterministic helper and failure-path tests for COW allocate/replace/free accounting, free-queue spill and drain, transaction abort, block boundary and extent cases wherever testable. Exercise actual driver paths; explicitly document where stubs or missing injection points prevent a claim.

Provide a portable NetBSD shell runner with read-only, write, and remount verification phases. Bind persistent run state to canonical mount/device identity, a unique run ID and external manifest; use a private created directory, reject symlinks or path escape, and preserve artifacts on failure. Never auto-remount or unmount an unspecified filesystem; provide an explicit controlled remount phase and verify the same device and fixture afterward. Offline audit must use a consistent unmounted image/copy, never a changing mounted device. The host runner executes all host suites, audit self-test and fixture-dependent checks with explicit prerequisite reporting; it must not silently regenerate or overwrite fixtures.

### Files
- Extend `tests/fs/apfs/t_*.c` and existing `run_t_*.sh` or add analogous focused host tests; extend `t_vfs_rw.c` and `Makefile` where appropriate.
- Add `tests/fs/apfs/run_host_tests.sh`, `run_live_tests.sh`, and `README.md`; add a small checked-I/O helper if standard shell tools cannot reliably exercise fsync, offsets or error handling.
- Adjust `tests/fs/common/fstest_apfs.c` or fixture tooling only as needed for explicit, safely supplied fixtures and actionable missing-fixture failures.

```mermaid
graph LR
H[Host unit tests] --> F[Fixture and manifest]
F --> T[NetBSD live phases]
T --> R[Remount verification]
R --> A[Offline accounting audit]
A --> M[Optional macOS validation]
```

### Limitations
Tests must surface unsupported features and failures rather than silently weakening expectations. Crash injection, hardware power loss, all APFS feature combinations and all historical checkpoints are not proven by a normal run; any intentionally untested allocate/replace/free paths must be recorded as follow-up. If a correctness bug is found, stop qualification and fix and retest it rather than accepting a leak or dangling reference.

# Testing

### Scenarios and evidence
- Host: run each existing and new helper suite, `apfs_audit.py --selftest`, available reference cross-validation, and rump tests using an explicitly supplied fixture. Verify missing inputs and deliberate test failures produce nonzero/inconclusive results.
- Target read-only: enumerate and hash known fixture files, verify sizes, directories and selected metadata; check read-only mutation rejection and confirm the offline image remains byte-identical where a stable before/after image is available.
- Target write: verify small, empty and multi-block files; partial overwrite, append, sparse/zero-fill and truncate; rename, unlink, nested directories, and supported metadata. Compare exact expected bytes and preserve unrelated sentinel data. Verify checked `fsync`/close results and contents after clean sync/unmount/remount.
- On disposable fixtures only, exercise bounded repeated COW updates, allocation/free reuse and near-full/error paths; require data and accounting checks after recovery. Keep crash/fault injection separate and explicitly mark unavailable coverage.
- Run audit on consistent offline before/after images, preserve full logs and exit statuses, and optionally run `apfs_mac_test.sh` and `fsck_apfs -n` on a copy. Document platform prerequisites, exact commands, fixture provenance, expected results and limitations.

# Delivery Steps

### ✓ Step 1: Establish host test and fixture baseline
Host tests run through one explicit entry point with reproducible fixture handling.
- Add `run_host_tests.sh` to execute existing helper suites and audit self-test, reporting failures and unavailable dependencies distinctly.
- Document fixture creation on macOS and explicit fixture handoff; avoid silently overwriting inputs.
- Make the rump fixture path configurable and failures actionable where needed; verify baseline ATF and fixture-dependent checks.

### ✓ Step 2: Cover accounting and failure paths on the host
Focused tests exercise driver helper and transaction invariants beyond the existing baseline.
- Extend host and rump tests for allocate, replacement, free, spill/drain and abort behavior, including boundary and injected failure cases where feasible.
- Check expected errors and accounting without discarding return values; document paths that cannot yet be unit tested.
- Run relevant suites and the audit self-test; fix discovered filesystem correctness defects and add regressions rather than accepting leaks.

### * Step 3: Implement safe live read and write phases
A NetBSD operator can run bounded read-only and explicitly authorized disposable-volume write checks.
- Add `run_live_tests.sh` with mount/device validation, private test-directory handling, external manifests and clear pass/fail/skip output.
- Exercise fixture reads and the basic file-operation matrix with checked I/O, preserving unrelated sentinel files.
- Test refusal paths and validate the runner against disposable fixtures; retain diagnostics on failure.

###   Step 4: Verify persistence and offline accounting
Controlled remount checks and offline audits establish the test run's preservation evidence.
- Add state-bound sync, unmount/remount verification and before/after manifest comparisons without automatic device selection.
- Document and validate offline image capture, audit gates and optional independent macOS checks; run near-full and repeated COW cases only on disposable copies.
- Publish exact commands, prerequisites, result interpretation and explicit crash-safety and coverage limitations in `tests/fs/apfs/README.md`.