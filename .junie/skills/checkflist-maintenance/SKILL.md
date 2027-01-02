---
name: checkflist-maintenance
description: Checks whether the distrib/sets install lists (checkflist inputs) need updating after files are added, removed, or moved in the repo, so the release build's checkflist step does not fail on missing or unlisted paths such as ./etc/rc.d.blueberry. TRIGGER when files or directories under etc/, bin/, usr/, sbin/, libexec/, or rescue/ were created, removed, renamed, or moved, or when a build fails in checkflist. DO NOT TRIGGER for edits that only change file contents.
---

# Checkflist Maintenance

Use this skill after creating, removing, or moving files so the release `checkflist` step still passes.

## Background

- The top-level `Makefile` runs `make distrib/sets checkflist` after the install step.
- `distrib/sets/checkflist` compares the installed `DESTDIR` tree with the output of `distrib/sets/makeflist`, which is built from the `distrib/sets/lists/*/mi` files.
- Each list line is a destination path (`./etc/rc.d.blueberry`) followed by a set tag. A path that is listed but not installed, or installed but not listed, fails the check.
- A list entry can stay valid when its source directory moves, as long as a Makefile still installs it to the same destination. Example: `etc/blueberry/rc.d/Makefile` installs to `/etc/rc.d.blueberry`, and `etc/Makefile` includes `blueberry/rc.d` in its `SUBDIR` list.

## Workflow

1. **Collect the changed paths.** Use `git status --short` (or the list of files the task created, removed, or moved). Keep only paths that are installed, typically under `etc/`, `bin/`, `usr/`, `sbin/`, `libexec/`, or `rescue/`.

2. **Run the static triage checker.**
   ```bash
   sh .junie/skills/checkflist-maintenance/scripts/check-sets-lists.sh
   ```
   It scans `distrib/sets/lists/etc/mi` for entries with no matching path in the source tree. Build-generated paths listed in `scripts/generated-paths.txt` are skipped. Expect false positives: entries such as `var/log/*`, `root/*`, and `etc/passwd` are created by the build, and moved sources (like `etc/rc.d.blueberry`) may still install correctly. Treat the output as a list of candidates to triage, not as proof of failure.

3. **Triage each flagged entry.**
   - If the path was removed on purpose, delete its line from the matching `distrib/sets/lists/<set>/mi` file.
   - If the path moved, confirm a Makefile still installs it to that destination (`grep` for `FILESDIR`, `CONFIGFILES`, `CONFIGSYMLINKS`, or `SUBDIR` in `etc/`). Update the list only if the destination changed.
   - If the path is build-generated, add it to `scripts/generated-paths.txt`.

4. **Check added files.** For each new installed file, make sure a matching line exists in the right `distrib/sets/lists/<set>/mi` file with a valid tag, and that its install Makefile is included in the build (`SUBDIR` or `.include`).

5. **Confirm with the real check when a build is possible.** The static check cannot prove success. After the install step has populated `DESTDIR`, run:
   ```bash
   make distrib/sets checkflist
   ```
   Read the `SETS.*` reports it writes into `DESTDIR` (`SETS.destdir.missing`, `SETS.destdir.extra`, `SETS.metalog.missing`, `SETS.metalog.extra`) to see the exact paths. A missing entry means the list or the install is wrong; an extra entry means a file is installed but not listed.

## Notes

- Do not edit `distrib/sets/checkflist`, `makeflist`, or `sets.subr` to silence failures.
- Keep list edits minimal and limited to the paths the change affected.
- Report which entries were fixed, which were allowlisted, and which remain unverified because no build was run.
