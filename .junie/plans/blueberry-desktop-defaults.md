---
sessionId: session-261203-232605-1765
---

# Requirements

### Overview & Goals
Make a fresh BlueberryBSD install come up with a usable desktop and login without manual setup:
- Explain how NetBSD currently chooses ctwm as the default window manager.
- Make openbox the default window manager, with ctwm as fallback.
- Set a default wallpaper.
- Create a default `blueberry` user with password `pancakes`, similar to the Raspberry Pi `pi` user.
- Turn on four ttys by default.

### Scope

**In Scope**
- Window manager default via the X session startup (`xinitrc`).
- Default wallpaper via `xsetwallpaper`.
- Pre-created `blueberry` account in the base `master.passwd`.
- Four ttys on for `aarch64`, `amd64`, `earmv6` and `earmv7`.

**Out of Scope**
- Installing openbox itself (it comes from pkgsrc via `pkgin`).
- Changing the kernel, sysinst, or the pkgsrc packaging of openbox.
- Redesigning the ctwm config (`system.ctwmrc`).

### User Stories
- As a new user, I want a fresh install to boot into openbox with a wallpaper so that I can start working immediately.
- As a new user, I want a `blueberry` account with a known password so that I can log in on the first boot.
- As an admin, I want ctwm to remain the fallback so that the desktop still works if openbox is missing.

### Functional Requirements
- A fresh X session starts openbox when it is installed, and ctwm otherwise.
- The root window shows the default wallpaper at session start.
- `blueberry` can log in with `pancakes` on the first boot.
- Four ttys are `on` in the default ttys files (`ttyE0` to `ttyE3`, or `constty` plus `ttyE1` to `ttyE3`; see Key Decisions).

### Non-Functional Requirements
- Security: a shipped default password is weak. The account should be forced to change its password on first login (see Risks).
- Compatibility: the change must not break installs that already have a `.xinitrc` in the user home directory.

# Technical Design

### Current Implementation
- Default X session: `xsrc/external/mit/xinit/dist/xinitrc.cpp`. It sets the root background with `xsetroot -solid 'rgb:00/22/44'`, sources `$xinitdir/xinitrc.d/?*.sh` drop-ins (executable only), and ends with `exec $ctwm -W`. This is why ctwm is the default. `$ctwm` is set from the build-time `CTWM` substitution.
- ctwm system config: `src/external/mit/ctwm/etc/system.ctwmrc`, installed to `X11ETCDIR/ctwm` by `src/external/mit/ctwm/etc/Makefile`. It is a per-user-independent menu/keys config.
- Wallpaper helper: `xsrc/local/programs/xsetwallpaper/xsetwallpaper.c` exists, but nothing in the session startup calls it yet.
- Terminals: per-architecture files `src/etc/etc.<arch>/ttys`. `etc.amd64/ttys` and `etc.aarch64/ttys` have `constty` on and `ttyE0` to `ttyE3` off. `etc.earmv6` and `etc.earmv7` have no `ttys`, and the fallback `etc.${MACHINE_CPU}/ttys` (`etc.arm`) does not exist.
- Accounts: `src/etc/master.passwd` holds only system pseudo-users (`root`, `daemon`, `_httpd`, ...). No regular user exists.
- File lists: `src/distrib/sets/lists/xetc/mi` installs `./etc/X11/xinit/xinitrc` as `xetc-xinit-etc`. `src/etc/mtree/NetBSD.dist.base` declares `./etc/X11/xinit`.

### Key Decisions
- Window manager: ship a drop-in `etc/X11/xinit/xinitrc.d/<name>.sh` (added to `xetc-xinit-etc`) rather than editing the stock template. The drop-in execs openbox if `openbox` is on `PATH`, and otherwise falls back to ctwm. It is sourced before the template's final `exec`, so the template must stop running ctwm when the drop-in takes over. Rationale: no change to the stock template behavior for other users.
- Wallpaper: the drop-in calls `xsetwallpaper` with a default image before starting the window manager. Rationale: reuses the existing helper, with no new daemon.
- Account: pre-hashed `blueberry` line in base `master.passwd`, with the password `pancakes` hashed beforehand. Rationale: exists on every fresh install with no first-boot logic.
- Ttys: turn on `ttyE1`, `ttyE2`, `ttyE3` in `etc.amd64/ttys` and `etc.aarch64/ttys`. `constty` is already `on`, so together that gives four. Create `etc.earmv6/ttys` and `etc.earmv7/ttys` with the same set, copied from the `etc.amd64` layout. Rationale: the user chose `ttyE1` to `ttyE3` because `ttyE0` clashes with their usual console.

### Proposed Changes
- The drop-in starts openbox when present, otherwise ctwm, and applies the wallpaper first.
- The `blueberry` account is added to base `master.passwd` with a home directory and a login shell.
- Ttys are switched on as decided above.

### Data Models / Contracts
```sh

# etc/X11/xinit/xinitrc.d/<name>.sh (sourced, not executed)

if command -v openbox >/dev/null 2>&1; then
    xsetwallpaper /usr/share/backgrounds/blueberry.png   # default wallpaper
    exec openbox
fi

# else: fall through to the template's ctwm launch

```
```

# master.passwd (format: name:hash:uid:gid:class:change:expire:gecos:home:shell)

blueberry:<pre-hashed pancakes>:1000:100::0:0:Blueberry User:/home/blueberry:/bin/sh
```

### File Structure
- Modified: `src/etc/etc.amd64/ttys`, `src/etc/etc.aarch64/ttys`.
- Added: `src/etc/etc.earmv6/ttys`, `src/etc/etc.earmv7/ttys`.
- Modified: `src/etc/master.passwd`.
- Added: `xsrc/external/mit/xinit/dist/` drop-in (or the xinit Makefile install entry), plus the wallpaper image under `src/share/` or the xsetwallpaper install path.
- Modified: `src/distrib/sets/lists/xetc/mi` (new drop-in path), and `src/etc/mtree/NetBSD.dist.base` if the drop-in directory is new.

### Architecture Diagram
```mermaid
graph LR
  A[xinitrc template] --> B[xinitrc.d drop-in]
  B --> C[xsetwallpaper]
  B --> D[openbox]
  A --> E[ctwm fallback]
```

### Risks
- A shipped password is a security issue. Mitigation: set the password-change field in `master.passwd` so `blueberry` must change it on first login, and say so in the release notes.
- `earmv6` and `earmv7` have no per-machine `ttys` file, and `etc.arm` does not exist. Mitigation: create the two new `ttys` files and confirm the install step picks them up.
- The drop-in must not run `exec` twice or ctwm will also start. Mitigation: exactly one `exec` path per branch.
- The wallpaper image must be shipped in a set, or `xsetwallpaper` will fail silently. Mitigation: add the image to the sets list and check the path at runtime.
- Openbox is not in base. Mitigation: the fallback to ctwm covers installs without pkgin.

# Testing

### Validation Approach
All checks are file-level and can be run by the agent without booting a machine:
- Confirm the ttys diff: `ttyE1` to `ttyE3` are `on`, `ttyE0` is unchanged, and `constty` is `on`.
- Run `sh -n` on the new drop-in to check its syntax.
- Run the template through `cpp` to confirm it still expands with the new drop-in in place.
- Check that the `master.passwd` line has 10 colon-separated fields and that the hash verifies against `pancakes`.

### Key Scenarios
- Drop-in with openbox present: the wallpaper command runs, then openbox is `exec`'d.
- Drop-in without openbox: nothing is executed, and the template falls through to ctwm.
- `blueberry` login: name and password check against `master.passwd` (static check).

### Edge Cases
- An existing user `.xinitrc` overrides the system session. The drop-in must not change that behavior.
- The wallpaper file is missing: the session still starts (no error exit).
- `earmv6` and `earmv7` get the same tty list as the other arches.

### Test Changes
- No automated test files exist for these config changes. Validation is the static checks above.

# Delivery Steps

### ✓ Step 1: Switch on four default ttys
Four ttys are `on` by default on amd64, aarch64, earmv6, and earmv7.

- Set `ttyE1`, `ttyE2`, and `ttyE3` to `on` in `src/etc/etc.amd64/ttys` and `src/etc/etc.aarch64/ttys`, leaving `ttyE0` off.
- Create `src/etc/etc.earmv6/ttys` and `src/etc/etc.earmv7/ttys` with the same four-tty layout, since neither has a ttys file today.
- Confirm `constty` stays `on` so the total reaches four.
- Verify with a diff against the original files.

### ✓ Step 2: Add blueberry user account to master.passwd
A `blueberry` account with password `pancakes` exists on every fresh install.

- Add a `blueberry` line to `src/etc/master.passwd` with a pre-hashed `pancakes`, UID and GID 1000, home `/home/blueberry`, and shell `/bin/sh`.
- Set the password-expiry field so the password must be changed on first login.
- Check that the line has 10 colon-separated fields and that the hash verifies against `pancakes`.

### ✓ Step 3: Add openbox-first xinitrc.d drop-in with ctwm fallback
A fresh X session starts openbox when it is installed, otherwise ctwm.

- Add `etc/X11/xinit/xinitrc.d/<name>.sh` to the xinit tree in `xsrc/external/mit/xinit/`.
- The script runs `exec openbox` when `openbox` is on `PATH`, and otherwise returns so the template's `exec $ctwm -W` runs.
- Add the new file to `src/distrib/sets/lists/xetc/mi` and the directory to `src/etc/mtree/NetBSD.dist.base` if needed.
- Check with `sh -n` and confirm the template still expands with `cpp`.

### ✓ Step 4: Set default wallpaper via xsetwallpaper
The root window shows a default wallpaper at session start.

- Call `xsetwallpaper /usr/share/backgrounds/blueberry.png` from the drop-in before starting the window manager.
- Ship the wallpaper image through the sets lists, and confirm `xsetwallpaper` is built and installed from `xsrc/local/programs/xsetwallpaper`.
- Verify the script branches: with a missing image or helper, the session still starts.