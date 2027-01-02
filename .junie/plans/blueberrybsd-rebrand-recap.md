---
sessionId: session-261201-132211-4rzz
---

# Rebrand Recap

### Overview & Goals

Rebrand the NetBSD fork in `/Users/granowski/Repositories/src` as **BlueberryBSD 0.1.0** with a light-blue kernel console. Keep every NetBSD identifier that the ABI, the toolchain, or the BSD license depends on. This plan recaps what is done, what is still open, and what must stay unchanged.

### Scope

#### In Scope (done on branch `blueberry-rebrand`)

- `sys/conf/newvers.sh`: `ost="BlueberryBSD"` (drives `uname -s` and `ostype`). The version is pinned to `osr="0.1.0"`, so the banner reads `BlueberryBSD 0.1.0 (GENERIC)`.
- `sys/conf/newvers_stand.sh`: `bootprog_name` is `BlueberryBSD/${machine}`.
- `etc/rc.d/motd`: the three `sed` patterns match `NetBSD|BlueberryBSD`.
- `sys/conf/copyright`: adds `Copyright (c) 2026 Derrick Granowski`. The NetBSD Foundation and Regents of the University of California notices are kept, because the BSD license requires them to be retained.
- Console color `WS_KERNEL_FG=WSCOL_LIGHT_BLUE` in `sys/arch/evbarm/conf/GENERIC64`, `sys/arch/evbarm/conf/GENERIC` (earmv6/7), and `sys/arch/amd64/conf/GENERIC`.
- `sys/arch/evbarm/conf/GENERIC_BLUEBERRY`: console display block copied from `GENERIC64`, with light-blue kernel foreground. Committed as `71a297168d22`.

#### In Scope (still open)

- Build-system identity strings in `build.sh` (see Proposed Changes).
- Version consistency between the banner (`0.1.0`) and the build/bootloader version (`11.99.11` from `osrelease.sh`).
- Documentation prose (`share/mk/bsd.README`).
- Final grep audit and commit of any remaining edits.

#### Out of Scope

- Renaming the kernel file `netbsd` to `blueberry`. Bootloaders hard-code `/netbsd`, and the sets and config files depend on the name.
- Renaming distribution set names.
- Changing any ABI, ELF, or `__NetBSD_*` identifiers.
- Building a kernel or booting a VM. These were not run in earlier sessions and are not part of this plan.
- Committing `tests/fs/apfs/t_spaceman.c`. It is an unrelated change from another session.

### User Stories

- As a fork maintainer, I want `uname -s`, the kernel banner, and the bootloader banner to say BlueberryBSD, so users can tell the fork from stock NetBSD.
- As a fork maintainer, I want the license notices kept intact, so the fork stays compliant with the BSD licenses.
- As a developer, I want the build tooling to keep working, so the fork can still be built with `build.sh`.

### Functional Requirements

- Running system reports `BlueberryBSD` from `uname -s`.
- Kernel version banner reads `BlueberryBSD 0.1.0 (<config>)`.
- Bootloader banner reads `BlueberryBSD/<machine>`.
- Kernel console foreground is light blue on amd64, evbarm GENERIC, and evbarm GENERIC64. `GENERIC_BLUEBERRY` also uses light blue.
- Build-system messages and the default `BUILDSEED` use BlueberryBSD naming, unless a decision below says otherwise.

### Non-Functional Requirements

- The build must not break. Shell scripts must pass `sh -n`.
- ABI and ELF identifiers must not change, so existing NetBSD tools and binaries keep working.
- Changes stay minimal and are limited to branding strings and colors.

# Technical Design

### Current Implementation

- `sys/conf/osrelease.sh` does not set the OS name. It parses `__NetBSD_Version__` and its comment in `sys/sys/param.h` to produce `MM.mm.pp`.
- `BUILDID` only appends a suffix to the kernel identifier (`newvers.sh` lines 191-204). It does not set the name.
- `sys/conf/newvers.sh` sets `ost` (line 231) and `osr` (line 232, pinned to `0.1.0`). It writes `ostype`, `osrelease`, `sccs`, `version`, and `copyright` into the generated `vers.c`. The `.note.netbsd.ident` ELF note is also emitted here.
- `sys/conf/newvers_stand.sh` sets `bootprog_name` (line 77). Its `bootprog_kernrev` (line 80-82) still calls `osrelease.sh`, so it reports `11.99.11`.
- `build.sh` derives `DISTRIBVER` from `osrelease.sh` (line 629). It uses that value in the `BUILDSEED` default (lines 631-634), in the status messages (line 2502 `Building kernel modules for NetBSD/...`, line 2921 `NetBSD version:`), and in `CROSS_OS_VERSION` (line 2600).
- `build.sh` line 2599 `CROSS_OPSYS=NetBSD` and line 1587 `uname_s = NetBSD` are build-host and toolchain checks.

### Key Decisions

- **Pin the displayed version to `0.1.0` in `newvers.sh`, not in `osrelease.sh`.** `osrelease.sh` is read by `build.sh` and `newvers_stand.sh`, and changing it would alter `param.h` semantics. Rationale: the banner changes without touching the ABI-level version macro.
- **Keep `__NetBSD_Version__`, `NetBSD` macro, and `ELF_NOTE_NETBSD_*` unchanged.** Renaming them breaks `__NetBSD_Prereq__` checks across the tree.
- **Keep `kernel file = netbsd`.** Renaming it needs coordinated changes to `KERNIMAGES` (`sys/conf/Makefile.kern.inc` line 492), `distrib/sets/lists/base/mi`, `modules/mi`, all `config netbsd` lines, and `/netbsd` defaults in bootloaders.
- **Keep `sys/conf/copyright` NetBSD and Regents notices.** The BSD licenses require source redistributions to retain them.

### Proposed Changes

- `build.sh`: change the `BUILDSEED` default (lines 631-634) and the help text (line 1203) to `BlueberryBSD-<major>`. Change the status messages (lines 2502, 2921) to `BlueberryBSD`.
- `build.sh`: keep `uname_s = NetBSD` (line 1587) and `CROSS_OPSYS=NetBSD` (line 2599). Both are toolchain and host checks.
- `newvers_stand.sh`: decide whether `bootprog_kernrev` should show `0.1.0` (consistent with the banner) or stay as the `osrelease.sh` value. Recommendation: keep it as is, because it is a bootloader build revision and not the OS banner.
- `share/mk/bsd.README`: replace NetBSD prose with BlueberryBSD where it describes the fork. Leave references to the upstream project as they are.
- Build verification: run `sh -n` on every edited script and run `newvers.sh` / `newvers_stand.sh` in a scratch directory.

### Keep Unchanged (Do Not Rename)

- `sys/sys/param.h`: `__NetBSD_Version__`, `NetBSD` macro, comment field.
- `sys/sys/exec_elf.h`: `ELF_NOTE_NETBSD_NAME` and the `.note.netbsd.ident` section.
- `sys/conf/osrelease.sh`: its `read` line expects the literal `NetBSD` in `param.h`.
- `build.sh` host checks (`uname_s = NetBSD`) and `CROSS_OPSYS=NetBSD`.
- `$NetBSD$` RCS tags in source files.
- `mkrepro.NetBSD.org` in `newvers.sh` (reproducible-build host string only).
- The kernel file name `netbsd` and distribution set names (out of scope, see Requirements).
- `tests/fs/apfs/t_spaceman.c`, which is an unrelated change from another session.

### File Structure

Modified in this plan:

- `build.sh`
- `share/mk/bsd.README`
- `sys/conf/newvers_stand.sh` (only if the `bootprog_kernrev` decision changes)

Already modified on `blueberry-rebrand`:

- `sys/conf/newvers.sh`, `sys/conf/newvers_stand.sh`, `etc/rc.d/motd`, `sys/conf/copyright`
- `sys/arch/evbarm/conf/GENERIC`, `sys/arch/evbarm/conf/GENERIC64`, `sys/arch/evbarm/conf/GENERIC_BLUEBERRY`, `sys/arch/amd64/conf/GENERIC`

### Risks

- **Version mismatch.** The banner says `0.1.0` while `DISTRIBVER` and `bootprog_kernrev` still say `11.99.11`. Mitigation: document the split, or align `build.sh` in a later change.
- **Kernel name.** The system will not boot by default if `netbsd` is renamed without updating every bootloader. Mitigation: keep the name.
- **Copyright compliance.** Removing the NetBSD or Regents notices would breach the BSD license. Mitigation: keep them and add the new line above them.
- **Unverified builds.** No kernel build or boot test has run since the changes. Mitigation: run `sh -n`, the scratch-directory script runs, and a `config GENERIC_BLUEBERRY` check if the tool is available.

# Testing

### Validation Approach

- Static checks: `sh -n` on `sys/conf/newvers.sh`, `sys/conf/newvers_stand.sh`, `etc/rc.d/motd`, and `build.sh`.
- Script runs in a scratch directory: run `newvers.sh` and `newvers_stand.sh` and grep the generated `vers.c`.
- Grep audit: search for `NetBSD` in the edited files and confirm every remaining hit is in the keep-list.

### Key Scenarios

- `vers.c` contains `ostype[] = "BlueberryBSD"` and `version[] = "BlueberryBSD 0.1.0 (GENERIC)"`.
- `newvers_stand.sh` output contains `bootprog_name[] = "BlueberryBSD/<machine>"`.
- `build.sh -S` default and help text show `BlueberryBSD-<major>`.
- `sys/conf/copyright` contains the Derrick Granowski line plus the NetBSD Foundation and Regents notices.
- Each `WS_KERNEL_FG` in `GENERIC`, `GENERIC64`, and `GENERIC_BLUEBERRY` is `WSCOL_LIGHT_BLUE`.

### Edge Cases

- `newvers.sh -R` (reproducible mode) still produces a valid `vers.c`.
- The `etc/rc.d/motd` `sed` expressions still work when the first line is either `NetBSD` or `BlueberryBSD`.
- `osrelease.sh` still parses `param.h` after the change (no edits to it).
- `t_spaceman.c` stays unstaged and is not part of any commit.

### Test Changes

- No unit tests are added. Kernel builds and boot tests are skipped because they are not agent-verifiable in this environment.

# Delivery Steps

### ✓ Step 1: Align build-system identity strings with BlueberryBSD
The build.sh default BUILDSEED, help text, and status messages use BlueberryBSD naming.

- Change the `BUILDSEED` default in `build.sh` (lines 631-634) to `BlueberryBSD-<major>`.
- Update the `-S` help text (line 1203) to match.
- Change the status messages at lines 2502 (`Building kernel modules for BlueberryBSD/...`) and 2921 (`BlueberryBSD version:`).
- Keep `uname_s = NetBSD` (line 1587) and `CROSS_OPSYS=NetBSD` (line 2599) unchanged.
- Run `sh -n build.sh`.

### ✓ Step 2: Update fork documentation prose
share/mk/bsd.README describes the fork as BlueberryBSD where it refers to this tree.

- Replace fork-specific NetBSD prose in `share/mk/bsd.README` with BlueberryBSD.
- Leave references to upstream NetBSD history and the license notices unchanged.
- Confirm `sys/conf/copyright` still contains the NetBSD Foundation and Regents notices.

### ✓ Step 3: Verify the rebrand and commit remaining edits
All edited scripts pass static checks and generate the expected banners.

- Run `sh -n` on `sys/conf/newvers.sh`, `sys/conf/newvers_stand.sh`, `etc/rc.d/motd`, and `build.sh`.
- Run `newvers.sh` and `newvers_stand.sh` in a scratch directory and grep the generated `vers.c` for `BlueberryBSD` and `0.1.0`.
- Grep the edited files for `NetBSD` and confirm every hit is on the keep-list.
- Stage only the files changed in this plan. Exclude `tests/fs/apfs/t_spaceman.c`.
- Commit on `blueberry-rebrand`.