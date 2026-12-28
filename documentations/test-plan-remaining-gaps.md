# Test plan: the remaining gaps (truncate, write, split, delete, second session)

Written 2026-12-28. This is a run sheet. Do the steps in order, one at a time,
and save what each step says to capture. Send everything back in one go; the
"Send back" list at the end names the files.

Nothing in this plan has been run in a kernel. The truncate and write changes
it tests are compile-checked and host-tested only:

- `apfs_truncate_file` now keeps extent lengths at whole blocks, zeroes the
  part of the last block past the new end of file (copy-on-write), zeroes the
  stale tail before a file grows, restores the inode if the commit fails, and
  logs `apfs: DATA NOT WRITTEN: truncate ...` on failure.
- `apfs_vop_write` zeroes the bytes past the old end of file when it copies a
  block for a partial write.
- Host test: `tests/fs/apfs/run_t_extent_trunc.sh` (118 checks).
- Rump tests (not run here; no ATF): `apfs_truncate_shrink_grow_zeroes` and
  `apfs_write_past_end_zero_fill` in `tests/fs/apfs/t_vfs_rw.c`.

## What each test is for

| Gap | Test | What it can show |
|---|---|---|
| Truncate leaves stale bytes | T1a, T4, T5 | a grown file reads zeros where bytes were cut off, on both systems |
| Write past the end of a file | T1b, T4, T5 | the gap reads as zeros |
| Truncate wrote a length that is not a block multiple | T3 | the audit and the Mac accept the extents (`fsck_apfs` reads them) |
| Vim-style save (truncate, then rewrite) | T1c, T6 | no padding characters, size equals text length, same on the Mac |
| Directory split | T2, T5 | 60 long names split the file-tree leaf, macOS still lists all |
| Delete | T2, T3 | counters, free queue and bitmap stay correct (`apfs_audit.py`) |
| Second NetBSD session after a Mac write | T6, T7, T8 | both sides' files survive in every later session |
| Unexplained leak (block 3051; `apfs_fs_alloc_count` 379 against 378 owned) | T3, T7 | whether NetBSD or macOS makes it (compare the audits) |

## Before you start

- Build and boot a kernel from this tree. Build the host tools too: `newfs_apfs`.
- Use a fresh disk of about 2 GB. Replace `sdX` with its name and `dkN` with
  the wedge. Work in an empty directory on the NetBSD machine; every dump goes
  there.
- Keep the real disk away from macOS until step T6. A Mac mount rewrites the
  newest checkpoints and the NetBSD evidence is lost. T5 uses copies of the
  dumps only.
- Keep a console or `tail -f /var/log/messages | grep apfs` open all the time.
  Copy every line that contains `DATA NOT WRITTEN` or `rule failed`. If you see
  one, stop, note which command caused it, and carry on with the next test
  only if the disk still mounts.
- Note the time before each test (`date`), so I can match log lines to steps.

## T0: format and baseline dump

```sh
newfs_apfs -s -v TESTVOL /dev/rsdX
dd if=/dev/rsdX of=T0.img bs=1m conv=noerror,sync
python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint T0.img > T0-audit.txt 2>&1
```

Capture: `T0-audit.txt`. Expect every block accounted for, all lint rules
passing, and `apfs_fs_alloc_count` 5.

## T1: mount, truncate and write on the NetBSD side

```sh
mount -t apfs -o rw /dev/dkN /mnt
cd /mnt
date > /tmp/t1-start.txt

# a. shrink, then grow: the cut-off bytes must come back as zero
dd if=/dev/zero bs=4096 count=3 2>/dev/null | tr '\0' 'A' > shrink-grow.txt
ls -l shrink-grow.txt                 # 12288
truncate -s 5000 shrink-grow.txt
ls -l shrink-grow.txt                 # 5000
truncate -s 14000 shrink-grow.txt
ls -l shrink-grow.txt                 # 14000
od -A d -c shrink-grow.txt | tail -8
tail -c 9000 shrink-grow.txt | od -A d -c | head -4

# b. write past the end of a small file
printf 'hello' > gap.txt
truncate -s 100 gap.txt               # grow to 100: bytes 5..99 are a hole
printf 'X' | dd of=gap.txt bs=1 seek=100 conv=notrunc 2>/dev/null
ls -l gap.txt                         # 101
od -A d -c gap.txt

# c. truncate to zero and rewrite (what an editor's save does)
printf 'first version, long enough to be seen\n' > save.txt
: > save.txt
printf 'second\n' > save.txt
ls -l save.txt                        # 7
od -c save.txt

sync
cd /
```

Capture: the whole terminal output of this step (copy it into `T1-output.txt`).
In a, the `od` of the last 9000 bytes must show only `\0` bytes (`*` lines and
`\0`), never `A`. In b, bytes 5 to 99 must be `\0`. In c, the size is 7.

Do not unmount yet.
## T2: directory split and delete

```sh
cd /mnt
mkdir split
cd split
for i in $(jot 60 1); do
  echo "file $i" > "a-deliberately-long-file-name-to-fill-the-leaf-number-$i.txt"
done
ls | wc -l                            # 60
rm a-deliberately-long-file-name-to-fill-the-leaf-number-7.txt
rm a-deliberately-long-file-name-to-fill-the-leaf-number-33.txt
ls | wc -l                            # 58
mkdir sub-a sub-b
echo "inner" > sub-a/inner.txt
mv sub-a/inner.txt sub-b/moved.txt
rmdir sub-a
ln -s moved.txt link-to-moved
cd /
```

Capture: terminal output as `T2-output.txt`. The counts 60 and 58 must match.

## T3: unmount, dump, audit (before the Mac)

```sh
sync
umount /mnt
dd if=/dev/rsdX of=T3.img bs=1m conv=noerror,sync
sha256 T0.img T3.img > sums.txt
python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint T3.img > T3-audit.txt 2>&1
```

Capture: `T3-audit.txt`, `sums.txt`, and the part of `/var/log/messages` since
`/tmp/t1-start.txt` that contains `apfs`.

What I will look for in `T3-audit.txt`: any `PROBLEM` line, `VOL-COUNTERS`,
`BTN-INFO`, `BTN-TABLE`, `OMAP-OID`, `OMAP-STALE`, `LEAK`, `DANGLING`,
`FREED-USED`, `DOUBLE-FREE`. A leak after the delete is a driver bug.

## T4: remount on NetBSD and read everything back

```sh
mount -t apfs -o ro /dev/dkN /mnt
cd /mnt
ls -l shrink-grow.txt gap.txt save.txt
od -A d -c gap.txt | head -4
cat save.txt
ls split | wc -l                      # 58
ls -l split/link-to-moved split/sub-b
cd /
umount /mnt
```

Capture: terminal output as `T4-output.txt`. Everything must match T1 and T2.
This catches a commit that NetBSD believed but did not persist. The mount is
read-only, so the disk stays as dump T3 holds it.

## T5: macOS verdict on the untouched dump

Copy `T0.img`, `T3.img`, `sums.txt` and `sys/fs/apfs/tools/apfs_mac_test.sh`
to the Mac. Use the shadow-copy script, not the real disk.

```sh
shasum -a 256 T0.img T3.img           # compare with sums.txt
./apfs_mac_test.sh -n run T0.img
./apfs_mac_test.sh -c -f shrink-grow.txt -f gap.txt -f save.txt -f split \
    run T3.img
```

Capture: the two run directories (`~/apfs-test/run-*`), at least `fsck.txt`,
`apfs-log-*.txt`, `summary.txt` and the `ls` listings. Also on the Mac, for the
mounted copy of T3:

```sh
stat -f '%z %N' /Volumes/TESTVOL/shrink-grow.txt /Volumes/TESTVOL/gap.txt \
    /Volumes/TESTVOL/save.txt
xxd /Volumes/TESTVOL/gap.txt | head -8
xxd /Volumes/TESTVOL/save.txt
tail -c 9000 /Volumes/TESTVOL/shrink-grow.txt | xxd | head -6
ls /Volumes/TESTVOL/split | wc -l     # 58
```

Pass: `fsck_apfs -n` reports no error and no `apfs_fs_alloc_count` warning; sizes
14000, 101 and 7; `gap.txt` and the tail of `shrink-grow.txt` show only
zero bytes where NetBSD wrote none; 58 names under `split`; none of `wrong
object`, `omap_recent_sanity`, `spaceman_sanity_check`, `failed to load
checkpoint data`, `unexpected checkpoint map entry` in the log.

## T6: a Mac write, a vim save on the Mac, and eject

Plug the real disk (not the copy) into the Mac and mount it. Then:

```sh
cd /Volumes/TESTVOL
echo "written by the Mac" > from-the-mac.txt
printf 'edited on the Mac\n' > save.txt            # overwrite a NetBSD file
vim shrink-grow.txt      # type one letter at the top, save, quit
stat -f '%z %N' save.txt shrink-grow.txt
xxd shrink-grow.txt | tail -4
cd /; diskutil eject /Volumes/TESTVOL
```

Write down what vim shows for `shrink-grow.txt` (are there odd characters? at
the start, middle or end of the file? what are they, for example `^@`?). Take
a screenshot if they appear. Capture the terminal output as `T6-output.txt`.

Also capture the macOS log for the mount and the eject:

```sh
log show --last 10m --info --debug --predicate 'sender == "apfs"' > T6-apfs-log.txt
```

## T7: second NetBSD session on a disk the Mac has touched

Back on NetBSD, dump the disk before anything is mounted:

```sh
dd if=/dev/rsdX of=T7.img bs=1m conv=noerror,sync
python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint T7.img > T7-audit.txt 2>&1
```

Then mount and work:

```sh
mount -t apfs -o rw /dev/dkN /mnt
cd /mnt
ls -l                                 # both sides' files must be here
cat from-the-mac.txt save.txt
od -c shrink-grow.txt | tail -4
for i in $(jot 10 1); do echo "session two $i" > "session-two-long-name-number-$i.txt"; done
echo more >> save.txt
truncate -s 3 save.txt
sync
cd /
umount /mnt
dd if=/dev/rsdX of=T7b.img bs=1m conv=noerror,sync
python3 sys/fs/apfs/tools/apfs_audit.py --macos-lint T7b.img > T7b-audit.txt 2>&1
```

Capture: terminal output as `T7-output.txt`, the audits, and the kernel log
lines with `apfs`.

## T8: the Mac again

Plug the disk into the Mac. Every file from both NetBSD sessions and
`from-the-mac.txt` must be listed. Capture a listing and the log:

```sh
ls -l /Volumes/TESTVOL /Volumes/TESTVOL/split | head -80 > T8-listing.txt
log show --last 10m --info --debug --predicate 'sender == "apfs"' > T8-apfs-log.txt
```

Then eject and run `./apfs_mac_test.sh -n run` on a copy of `T7b.img` for a
`fsck_apfs -n` verdict.

## Send back

- Terminal outputs: `T1-output.txt`, `T2-output.txt`, `T4-output.txt`,
  `T6-output.txt`, `T7-output.txt`, `T8-listing.txt`.
- Audit outputs: `T0-audit.txt`, `T3-audit.txt`, `T7-audit.txt`,
  `T7b-audit.txt`.
- Mac outputs: the `apfs_mac_test.sh` run folders for `T0.img`, `T3.img` and
  `T7b.img` (`fsck.txt`, `apfs-log-*.txt`, `summary.txt`), `T6-apfs-log.txt`,
  `T8-apfs-log.txt`.
- NetBSD kernel log: every `apfs` line from `/var/log/messages` for the whole
  session, and any `DATA NOT WRITTEN` line, with the command that caused it.
- The dumps, or at least `sums.txt`. If you can send them, `T3.img` and `T7.img`
  are the most useful (the first 1 GiB of each is enough for the audit, say so).
- A line saying which step first failed, and what you saw: the odd characters
  from T6 (which file, which side, what they looked like).
- The disk's size and the NetBSD kernel build time.

## How I will read the result

- `PROBLEM` in `T3-audit.txt` but a clean `fsck_apfs`: a driver bug that macOS
  does not check yet; I fix it from the audit line.
- Clean on NetBSD, errors in `fsck.txt` or the log for `T3.img`: the log names the
  rule macOS applied; that is the next fix.
- Clean `T3.img` on the Mac, but files missing in T8: the second-session
  checkpoint is what macOS rejects; I compare `T7.img` with `T7b.img`.
- Odd characters only after T6: a macOS-side save path; I compare the inode and
  data stream records before and after the Mac write in `T7.img`.
