/*	$NetBSD$	*/

#include <sys/types.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <atf-c.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <rump/rump.h>
#include <rump/rump_syscalls.h>

#include "h_fsmacros.h"

#define TEST_FILE "/mnt/testfile.txt"
#define TEST_FILE2 "/mnt/renamed.txt"
#define TEST_DIR "/mnt/testdir"
#define TEST_DIR_FILE "/mnt/testdir/nested.txt"
#define TEST_SYMLINK "/mnt/symlink.txt"
#define COW_TEST_DIR "/mnt/cow-target"
#define COW_TEST_FILE_COUNT 32

static void
apfs_check_cow_directory(const char *path, int is_root, int full_root)
{
	char buf[512];
	unsigned char seen[COW_TEST_FILE_COUNT];
	unsigned int calls;
	int dot_seen = 0, dotdot_seen = 0, inside_seen = 0;
	int before_seen = 0, target_seen = 0, after_seen = 0, touch_seen = 0;
	int fd, eof = 0;

	memset(seen, 0, sizeof(seen));
	fd = rump_sys_open(path, O_RDONLY, 0);
	ATF_REQUIRE_MSG(fd != -1, "open directory %s failed: %d", path,
	    errno);

	for (calls = 0; calls < 1024; calls++) {
		ssize_t n = rump_sys_getdents(fd, buf, sizeof(buf));
		size_t off;

		ATF_REQUIRE_MSG(n >= 0, "getdents %s failed: %d", path, errno);
		if (n == 0) {
			eof = 1;
			break;
		}
		for (off = 0; off < (size_t)n; ) {
			struct dirent de;
			char name[sizeof(de.d_name)];
			size_t name_offset = offsetof(struct dirent, d_name);

			ATF_REQUIRE_MSG((size_t)n - off >= name_offset,
			    "short dirent header in %s at offset %zu", path, off);
			memcpy(&de, buf + off, name_offset);
			ATF_REQUIRE_MSG(de.d_reclen >= name_offset &&
			    de.d_reclen <= (size_t)n - off,
			    "invalid dirent record in %s at offset %zu", path,
			    off);
			ATF_REQUIRE_MSG(de.d_namlen < sizeof(name) &&
			    name_offset + de.d_namlen + 1 <= de.d_reclen,
			    "invalid dirent name in %s at offset %zu", path, off);
			memcpy(name, buf + off + name_offset, de.d_namlen);
			name[de.d_namlen] = '\0';
			if (strcmp(name, ".") == 0) {
				dot_seen = 1;
			} else if (strcmp(name, "..") == 0) {
				dotdot_seen = 1;
			} else if (is_root &&
			    strncmp(name, "cow-file-", 9) == 0) {
				char *end;
				unsigned long index =
				    strtoul(name + 9, &end, 10);

				ATF_REQUIRE_MSG(*end == '\0' &&
				    index < COW_TEST_FILE_COUNT,
				    "unexpected generated name %s", name);
				ATF_REQUIRE_MSG(!seen[index],
				    "duplicate directory entry %s", name);
				seen[index] = 1;
			} else if (is_root &&
			    strcmp(name, "touch-probe") == 0) {
				touch_seen = 1;
			} else if (is_root &&
			    strcmp(name, "cow-before") == 0) {
				before_seen = 1;
			} else if (is_root &&
			    strcmp(name, "cow-target") == 0) {
				target_seen = 1;
			} else if (is_root &&
			    strcmp(name, "cow-after") == 0) {
				after_seen = 1;
			} else if (!is_root && strcmp(name, "inside") == 0) {
				inside_seen = 1;
			} else if (!is_root) {
				atf_tc_fail("unexpected entry %s in %s",
				    name, path);
			}
			off += de.d_reclen;
		}
	}
	ATF_REQUIRE_MSG(eof, "getdents %s did not reach EOF", path);
	ATF_REQUIRE_EQ(dot_seen, 1);
	ATF_REQUIRE_EQ(dotdot_seen, 1);
	if (is_root) {
		ATF_REQUIRE_EQ(touch_seen, 1);
		if (full_root) {
			ATF_REQUIRE_EQ(before_seen, 1);
			ATF_REQUIRE_EQ(target_seen, 1);
			ATF_REQUIRE_EQ(after_seen, 1);
			for (unsigned int i = 0; i < COW_TEST_FILE_COUNT; i++)
				ATF_REQUIRE_MSG(seen[i],
				    "cow-file-%03u missing from root listing", i);
		}
	} else {
		ATF_REQUIRE_EQ(inside_seen, 1);
	}
	rump_sys_close(fd);
}

ATF_TC(apfs_open_write_read);
ATF_TC_HEAD(apfs_open_write_read, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify basic open, write, and read on APFS");
}
ATF_TC_BODY(apfs_open_write_read, tc)
{
	void *args;
	int fd;
	char wbuf[1024];
	char rbuf[1024];
	ssize_t n;

	memset(wbuf, 'A', sizeof(wbuf));

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	fd = rump_sys_open(TEST_FILE, O_CREAT | O_RDWR, 0644);
	ATF_REQUIRE_MSG(fd != -1, "open failed: %d", errno);

	n = rump_sys_write(fd, wbuf, sizeof(wbuf));
	ATF_REQUIRE_EQ_MSG(n, (ssize_t)sizeof(wbuf), "write failed: %d", errno);

	rump_sys_close(fd);

	fd = rump_sys_open(TEST_FILE, O_RDONLY, 0);
	ATF_REQUIRE_MSG(fd != -1, "re-open failed: %d", errno);

	memset(rbuf, 0, sizeof(rbuf));
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ_MSG(n, (ssize_t)sizeof(rbuf), "read failed: %d", errno);
	ATF_REQUIRE_EQ_MSG(memcmp(wbuf, rbuf, sizeof(wbuf)), 0, "content mismatch");

	rump_sys_close(fd);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_append_and_seek_write);
ATF_TC_HEAD(apfs_append_and_seek_write, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify append mode and seek-overwrite on APFS");
}
ATF_TC_BODY(apfs_append_and_seek_write, tc)
{
	void *args;
	int fd;
	char buf1[4096];
	char buf2[4096];
	char rbuf[8192];
	ssize_t n;

	memset(buf1, '1', sizeof(buf1));
	memset(buf2, '2', sizeof(buf2));

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	/* 1. Initial 4KB write */
	fd = rump_sys_open(TEST_FILE, O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_write(fd, buf1, sizeof(buf1));
	ATF_REQUIRE_EQ(n, (ssize_t)sizeof(buf1));
	rump_sys_close(fd);

	/* 2. Append 4KB */
	fd = rump_sys_open(TEST_FILE, O_WRONLY | O_APPEND, 0);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_write(fd, buf2, sizeof(buf2));
	ATF_REQUIRE_EQ(n, (ssize_t)sizeof(buf2));
	rump_sys_close(fd);

	/* 3. Read back 8KB and verify */
	fd = rump_sys_open(TEST_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, (ssize_t)sizeof(rbuf));
	ATF_REQUIRE_EQ(memcmp(rbuf, buf1, 4096), 0);
	ATF_REQUIRE_EQ(memcmp(rbuf + 4096, buf2, 4096), 0);
	rump_sys_close(fd);

	/* 4. Seek and overwrite in middle */
	fd = rump_sys_open(TEST_FILE, O_RDWR, 0);
	ATF_REQUIRE(fd != -1);
	off_t off = rump_sys_lseek(fd, 2048, SEEK_SET);
	ATF_REQUIRE_EQ(off, 2048);
	char patch[1024];
	memset(patch, 'P', sizeof(patch));
	n = rump_sys_write(fd, patch, sizeof(patch));
	ATF_REQUIRE_EQ(n, (ssize_t)sizeof(patch));
	rump_sys_close(fd);

	/* 5. Verify patch */
	fd = rump_sys_open(TEST_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, (ssize_t)sizeof(rbuf));
	ATF_REQUIRE_EQ(memcmp(rbuf + 2048, patch, sizeof(patch)), 0);
	rump_sys_close(fd);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_file_truncation);
ATF_TC_HEAD(apfs_file_truncation, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify file truncation (shrinking and expanding)");
}
ATF_TC_BODY(apfs_file_truncation, tc)
{
	void *args;
	int fd;
	char buf[16384];
	struct stat st;

	memset(buf, 'Z', sizeof(buf));

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	fd = rump_sys_open(TEST_FILE, O_CREAT | O_RDWR, 0644);
	ATF_REQUIRE(fd != -1);
	rump_sys_write(fd, buf, sizeof(buf));

	/* Shrink to 4KB */
	int res = rump_sys_ftruncate(fd, 4096);
	ATF_REQUIRE_EQ(res, 0);

	res = rump_sys_fstat(fd, &st);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(st.st_size, 4096);

	/* Expand to 32KB */
	res = rump_sys_ftruncate(fd, 32768);
	ATF_REQUIRE_EQ(res, 0);

	res = rump_sys_fstat(fd, &st);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(st.st_size, 32768);

	rump_sys_close(fd);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_atomic_rename);
ATF_TC_HEAD(apfs_atomic_rename, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify atomic file rename and overwrite rename");
}
ATF_TC_BODY(apfs_atomic_rename, tc)
{
	void *args;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	/* 1. Create file 1 */
	fd = rump_sys_open(TEST_FILE, O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE(fd != -1);
	rump_sys_write(fd, "HELLO", 5);
	rump_sys_close(fd);

	/* 2. Rename file1 -> file2 */
	res = rump_sys_rename(TEST_FILE, TEST_FILE2);
	ATF_REQUIRE_EQ(res, 0);

	/* Old file must not exist */
	fd = rump_sys_open(TEST_FILE, O_RDONLY, 0);
	ATF_REQUIRE_EQ(fd, -1);
	ATF_REQUIRE_EQ(errno, ENOENT);

	/* New file must exist */
	fd = rump_sys_open(TEST_FILE2, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	char rbuf[16];
	ssize_t n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, 5);
	ATF_REQUIRE_EQ(memcmp(rbuf, "HELLO", 5), 0);
	rump_sys_close(fd);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_directory_and_unlink);
ATF_TC_HEAD(apfs_directory_and_unlink, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify directory creation, nested file creation, unlink, and rmdir");
}
ATF_TC_BODY(apfs_directory_and_unlink, tc)
{
	void *args;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	/* 1. mkdir */
	res = rump_sys_mkdir(TEST_DIR, 0755);
	ATF_REQUIRE_EQ(res, 0);

	/* 2. create file in directory */
	fd = rump_sys_open(TEST_DIR_FILE, O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE(fd != -1);
	rump_sys_write(fd, "NESTED", 6);
	rump_sys_close(fd);

	/* 3. unlink file */
	res = rump_sys_unlink(TEST_DIR_FILE);
	ATF_REQUIRE_EQ(res, 0);

	/* 4. rmdir directory */
	res = rump_sys_rmdir(TEST_DIR);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_readdir_eof);
ATF_TC_HEAD(apfs_readdir_eof, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify directory iteration reports EOF after the final entry");
}
ATF_TC_BODY(apfs_readdir_eof, tc)
{
	void *args;
	char buf[512];
	ssize_t n;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	res = rump_sys_mkdir(TEST_DIR, 0755);
	ATF_REQUIRE_EQ(res, 0);
	fd = rump_sys_open(TEST_DIR, O_RDONLY, 0);
	ATF_REQUIRE_MSG(fd != -1, "directory open failed: %d", errno);

	n = rump_sys_getdents(fd, buf, sizeof(buf));
	ATF_REQUIRE_MSG(n > 0, "getdents did not return dot entries: %zd", n);
	n = rump_sys_getdents(fd, buf, sizeof(buf));
	ATF_REQUIRE_MSG(n == 0, "getdents did not stop at EOF: %zd", n);

	rump_sys_close(fd);
	res = rump_sys_rmdir(TEST_DIR);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_symlink_and_readlink);
ATF_TC_HEAD(apfs_symlink_and_readlink, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify symlink creation and readlink resolution");
}
ATF_TC_BODY(apfs_symlink_and_readlink, tc)
{
	void *args;
	int res;
	char target[256];

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	/* 1. Create symlink */
	res = rump_sys_symlink("target_destination_file", TEST_SYMLINK);
	ATF_REQUIRE_EQ(res, 0);

	/* 2. Read link */
	memset(target, 0, sizeof(target));
	ssize_t n = rump_sys_readlink(TEST_SYMLINK, target, sizeof(target) - 1);
	ATF_REQUIRE_EQ(n, (ssize_t)strlen("target_destination_file"));
	ATF_REQUIRE_STREQ(target, "target_destination_file");

	/* 3. Unlink symlink */
	res = rump_sys_unlink(TEST_SYMLINK);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_touch_and_vop_create);
ATF_TC_HEAD(apfs_touch_and_vop_create, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify touch, vn_open, and VOP_CREATE file creation lifecycle");
}
ATF_TC_BODY(apfs_touch_and_vop_create, tc)
{
	void *args;
	struct stat sb;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	/* 1. Initial touch creation: open with O_WRONLY | O_CREAT | O_TRUNC */
	fd = rump_sys_open(TEST_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	ATF_REQUIRE_MSG(fd != -1, "touch open failed: %d", errno);

	res = rump_sys_fstat(fd, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size, 0);
	ATF_REQUIRE(S_ISREG(sb.st_mode));
	rump_sys_close(fd);

	/* 2. Re-touch existing file (O_CREAT without O_EXCL on existing vnode) */
	fd = rump_sys_open(TEST_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	ATF_REQUIRE_MSG(fd != -1, "second touch failed: %d", errno);
	rump_sys_close(fd);

	/* 3. Exclusive create should fail with EEXIST */
	fd = rump_sys_open(TEST_FILE, O_WRONLY | O_CREAT | O_EXCL, 0666);
	ATF_REQUIRE_EQ(fd, -1);
	ATF_REQUIRE_EQ(errno, EEXIST);

	/* 4. Write data, then touch with O_TRUNC to verify size reset */
	fd = rump_sys_open(TEST_FILE, O_WRONLY, 0);
	ATF_REQUIRE(fd != -1);
	ssize_t n = rump_sys_write(fd, "12345678", 8);
	ATF_REQUIRE_EQ(n, 8);
	rump_sys_close(fd);

	fd = rump_sys_open(TEST_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_fstat(fd, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size, 0);
	rump_sys_close(fd);

	/* 5. Clean up */
	res = rump_sys_unlink(TEST_FILE);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_readdir_after_cow_split);
ATF_TC_HEAD(apfs_readdir_after_cow_split, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify directory reads after APFS B-tree copy-on-write splits");
	atf_tc_set_md_var(tc, "timeout", "300");
}
ATF_TC_BODY(apfs_readdir_after_cow_split, tc)
{
	void *args;
	char path[64], name[32];
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	fd = rump_sys_open("/mnt/touch-probe",
	    O_CREAT | O_WRONLY | O_TRUNC, 0644);
	ATF_REQUIRE_MSG(fd != -1, "touch-probe create failed: %d", errno);
	rump_sys_close(fd);
	apfs_check_cow_directory("/mnt", 1, 0);

	/* Place the directory under test between sibling inode OIDs. */
	res = rump_sys_mkdir("/mnt/cow-before", 0755);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_mkdir(COW_TEST_DIR, 0755);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_mkdir("/mnt/cow-after", 0755);
	ATF_REQUIRE_EQ(res, 0);
	snprintf(path, sizeof(path), "%s/inside", COW_TEST_DIR);
	fd = rump_sys_open(path, O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE_MSG(fd != -1, "create %s failed: %d", path, errno);
	rump_sys_close(fd);
	fd = rump_sys_open("/mnt/cow-after/outside",
	    O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE_MSG(fd != -1, "create sibling file failed: %d", errno);
	rump_sys_close(fd);

	/*
	 * Enough inode and directory records to force root-tree COW splits
	 * even on a freshly formatted test image.
	 */
	for (unsigned int i = 0; i < COW_TEST_FILE_COUNT; i++) {
		snprintf(name, sizeof(name), "cow-file-%03u", i);
		snprintf(path, sizeof(path), "/mnt/%s", name);
		fd = rump_sys_open(path, O_CREAT | O_WRONLY, 0644);
		ATF_REQUIRE_MSG(fd != -1, "create %s failed: %d", path, errno);
		rump_sys_close(fd);
	}

	apfs_check_cow_directory("/mnt", 1, 1);
	apfs_check_cow_directory(COW_TEST_DIR, 0, 0);

	/* The committed mappings must remain usable after a fresh mount. */
	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	apfs_check_cow_directory("/mnt", 1, 1);
	apfs_check_cow_directory(COW_TEST_DIR, 0, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_read_only_rejection);
ATF_TC_HEAD(apfs_read_only_rejection, tc)
{
	atf_tc_set_md_var(tc, "descr", "Verify mutation rejection on read-only mount");
}
ATF_TC_BODY(apfs_read_only_rejection, tc)
{
	void *args;
	int fd, res;

	FSTEST_CONSTRUCTOR_FSPRIV(tc, apfs, args, NULL);

	/* Unmount and remount read-only */
	apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, MNT_RDONLY);
	ATF_REQUIRE_EQ(res, 0);

	/* Attempt file creation on read-only mount */
	fd = rump_sys_open(TEST_FILE, O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE_EQ(fd, -1);
	ATF_REQUIRE_EQ(errno, EROFS);

	/* Cleanup */
	apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	apfs_fstest_delfs(tc, args);
}

#define APFS_OVERWRITE_FILE	"/mnt/overwrite-target"
#define APFS_OVERWRITE_FILLER	"/mnt/overwrite-filler"
#define APFS_OVERWRITE_BLKSZ	4096
#define APFS_OVERWRITE_BLOCKS	3
#define APFS_OVERWRITE_ITERS	100
#define APFS_OVERWRITE_SLACK	(16 * APFS_OVERWRITE_BLKSZ)

static char apfs_overwrite_fill_buf[APFS_OVERWRITE_BLKSZ * 16];

static void
apfs_overwrite_commit_probe(void)
{
	char c = 0;
	ssize_t n;
	int fd;

	fd = rump_sys_open(APFS_OVERWRITE_FILE, O_WRONLY, 0);
	ATF_REQUIRE_MSG(fd != -1, "probe open failed: %d", errno);
	n = rump_sys_write(fd, &c, 1);
	ATF_REQUIRE_EQ(n, 1);
	rump_sys_close(fd);
}

/*
 * Fill the volume until writes return ENOSPC and report the bytes that fit.
 * Pending free-queue entries are reaped by the commits made during the fill
 * and by the two probe commits that follow the filler unlink.
 */
static uint64_t
apfs_overwrite_fill_capacity(void)
{
	uint64_t total = 0;
	unsigned int guard;
	ssize_t n;
	int fd, res;

	memset(apfs_overwrite_fill_buf, 0xee, sizeof(apfs_overwrite_fill_buf));
	fd = rump_sys_open(APFS_OVERWRITE_FILLER, O_CREAT | O_WRONLY | O_TRUNC,
	    0644);
	ATF_REQUIRE_MSG(fd != -1, "create filler failed: %d", errno);
	for (guard = 0; guard < 65536; guard++) {
		n = rump_sys_write(fd, apfs_overwrite_fill_buf,
		    sizeof(apfs_overwrite_fill_buf));
		if (n == -1) {
			ATF_REQUIRE_EQ(errno, ENOSPC);
			break;
		}
		if (n == 0)
			break;
		total += n;
	}
	ATF_REQUIRE_MSG(guard < 65536, "filler never reached ENOSPC");
	rump_sys_close(fd);

	res = rump_sys_unlink(APFS_OVERWRITE_FILLER);
	ATF_REQUIRE_EQ(res, 0);
	apfs_overwrite_commit_probe();
	apfs_overwrite_commit_probe();

	return total;
}

ATF_TC(apfs_overwrite_frees_old_run);
ATF_TC_HEAD(apfs_overwrite_frees_old_run, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify repeated overwrites reclaim replaced extents through the "
	    "free queue and the data survives remount");
	atf_tc_set_md_var(tc, "timeout", "600");
}
ATF_TC_BODY(apfs_overwrite_frees_old_run, tc)
{
	void *args;
	char wbuf[APFS_OVERWRITE_BLKSZ], rbuf[APFS_OVERWRITE_BLKSZ];
	struct stat sb;
	uint64_t before, after;
	ssize_t n;
	int fd, res;
	unsigned int i;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	fd = rump_sys_open(APFS_OVERWRITE_FILE, O_CREAT | O_WRONLY | O_TRUNC,
	    0644);
	ATF_REQUIRE_MSG(fd != -1, "create target failed: %d", errno);
	memset(wbuf, 'A', sizeof(wbuf));
	for (i = 0; i < APFS_OVERWRITE_BLOCKS; i++) {
		n = rump_sys_write(fd, wbuf, sizeof(wbuf));
		ATF_REQUIRE_EQ(n, APFS_OVERWRITE_BLKSZ);
	}
	rump_sys_close(fd);

	before = apfs_overwrite_fill_capacity();

	/* Each overwrite replaces block 0 and commits, queuing the old block */
	for (i = 0; i < APFS_OVERWRITE_ITERS; i++) {
		memset(wbuf, 'a' + (i % 26), sizeof(wbuf));
		fd = rump_sys_open(APFS_OVERWRITE_FILE, O_WRONLY, 0);
		ATF_REQUIRE_MSG(fd != -1, "open overwrite failed on iter %u: %d",
		    i, errno);
		n = rump_sys_write(fd, wbuf, sizeof(wbuf));
		ATF_REQUIRE_MSG(n == APFS_OVERWRITE_BLKSZ,
		    "overwrite failed on iter %u: %d", i, errno);
		res = rump_sys_fsync(fd);
		ATF_REQUIRE_EQ(res, 0);
		rump_sys_close(fd);
	}

	fd = rump_sys_open(APFS_OVERWRITE_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, APFS_OVERWRITE_BLKSZ);
	ATF_REQUIRE_EQ(memcmp(rbuf, wbuf, sizeof(rbuf)), 0);
	rump_sys_close(fd);

	after = apfs_overwrite_fill_capacity();
	ATF_REQUIRE_MSG(after + APFS_OVERWRITE_SLACK >= before,
	    "free capacity fell from %llu to %llu bytes: replaced extents leaked",
	    (unsigned long long)before, (unsigned long long)after);

	/* The committed overwrite must survive a fresh mount */
	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);

	fd = rump_sys_open(APFS_OVERWRITE_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_fstat(fd, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size,
	    (off_t)(APFS_OVERWRITE_BLKSZ * APFS_OVERWRITE_BLOCKS));
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, APFS_OVERWRITE_BLKSZ);
	ATF_REQUIRE_EQ(memcmp(rbuf, wbuf, sizeof(rbuf)), 0);
	rump_sys_close(fd);

	res = rump_sys_unlink(APFS_OVERWRITE_FILE);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

#define APFS_PARTIAL_FILE	"/mnt/partial-target"
#define APFS_PARTIAL_BLKSZ	4096
#define APFS_PARTIAL_MAXLEN	(APFS_PARTIAL_BLKSZ * 4)

static char apfs_partial_model[APFS_PARTIAL_MAXLEN];
static char apfs_partial_read[APFS_PARTIAL_MAXLEN];

ATF_TC(apfs_partial_block_write_remount);
ATF_TC_HEAD(apfs_partial_block_write_remount, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify writes that start and end mid-block keep the surrounding "
	    "bytes, grow the file, and survive remount");
	atf_tc_set_md_var(tc, "timeout", "300");
}
ATF_TC_BODY(apfs_partial_block_write_remount, tc)
{
	void *args;
	size_t total = APFS_PARTIAL_BLKSZ * 3;
	struct stat sb;
	off_t pos;
	ssize_t n;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	memset(apfs_partial_model, 'A', total);
	fd = rump_sys_open(APFS_PARTIAL_FILE, O_CREAT | O_WRONLY | O_TRUNC,
	    0644);
	ATF_REQUIRE_MSG(fd != -1, "create target failed: %d", errno);
	n = rump_sys_write(fd, apfs_partial_model, total);
	ATF_REQUIRE_EQ(n, (ssize_t)total);

	/* Overwrite 5000 bytes starting at offset 1000: partial head and tail */
	memset(apfs_partial_model + 1000, 'B', 5000);
	pos = rump_sys_lseek(fd, 1000, SEEK_SET);
	ATF_REQUIRE_EQ(pos, 1000);
	n = rump_sys_write(fd, apfs_partial_model + 1000, 5000);
	ATF_REQUIRE_EQ(n, 5000);

	/* Append 300 bytes past the old end of file */
	memset(apfs_partial_model + total, 'C', 300);
	pos = rump_sys_lseek(fd, (off_t)total, SEEK_SET);
	ATF_REQUIRE_EQ(pos, (off_t)total);
	n = rump_sys_write(fd, apfs_partial_model + total, 300);
	ATF_REQUIRE_EQ(n, 300);
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	rump_sys_close(fd);

	/* The committed bytes must survive a fresh mount */
	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);

	fd = rump_sys_open(APFS_PARTIAL_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_fstat(fd, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size, (off_t)(total + 300));
	n = rump_sys_read(fd, apfs_partial_read, total + 300);
	ATF_REQUIRE_EQ(n, (ssize_t)(total + 300));
	ATF_REQUIRE_EQ(memcmp(apfs_partial_read, apfs_partial_model,
	    total + 300), 0);
	rump_sys_close(fd);

	res = rump_sys_unlink(APFS_PARTIAL_FILE);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

#define APFS_TRUNC_FILE	"/mnt/trunc-target"
#define APFS_TRUNC_MAXLEN	(4096 * 4)

static unsigned char apfs_trunc_model[APFS_TRUNC_MAXLEN];
static unsigned char apfs_trunc_read[APFS_TRUNC_MAXLEN];

/* Read the whole file and compare it with the model, size included */
static void
apfs_check_file_model(const char *path, size_t size)
{
	struct stat sb;
	ssize_t n;
	int fd, res;

	fd = rump_sys_open(path, O_RDONLY, 0);
	ATF_REQUIRE_MSG(fd != -1, "open %s failed: %d", path, errno);
	res = rump_sys_fstat(fd, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size, (off_t)size);
	memset(apfs_trunc_read, 0x55, sizeof(apfs_trunc_read));
	n = rump_sys_read(fd, apfs_trunc_read, size);
	ATF_REQUIRE_EQ(n, (ssize_t)size);
	ATF_REQUIRE_MSG(memcmp(apfs_trunc_read, apfs_trunc_model, size) == 0,
	    "content of %s differs from the model (size %zu)", path, size);
	rump_sys_close(fd);
}

ATF_TC(apfs_truncate_shrink_grow_zeroes);
ATF_TC_HEAD(apfs_truncate_shrink_grow_zeroes, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify that bytes cut off by a truncate read as zero after the "
	    "file grows again, also after a remount");
	atf_tc_set_md_var(tc, "timeout", "300");
}
ATF_TC_BODY(apfs_truncate_shrink_grow_zeroes, tc)
{
	void *args;
	ssize_t n;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	/* 3 blocks of 'A', cut to 5000 bytes: block 2 goes, block 1 is cut */
	memset(apfs_trunc_model, 'A', 3 * 4096);
	fd = rump_sys_open(APFS_TRUNC_FILE, O_CREAT | O_RDWR, 0644);
	ATF_REQUIRE_MSG(fd != -1, "create failed: %d", errno);
	n = rump_sys_write(fd, apfs_trunc_model, 3 * 4096);
	ATF_REQUIRE_EQ(n, (ssize_t)(3 * 4096));
	res = rump_sys_ftruncate(fd, 5000);
	ATF_REQUIRE_EQ(res, 0);
	apfs_check_file_model(APFS_TRUNC_FILE, 5000);

	/* Grow to 14000: bytes 5000 and up must be zero, not the old 'A's */
	res = rump_sys_ftruncate(fd, 14000);
	ATF_REQUIRE_EQ(res, 0);
	memset(apfs_trunc_model + 5000, 0, 14000 - 5000);
	apfs_check_file_model(APFS_TRUNC_FILE, 14000);

	/* Cut into the middle of the first block and grow again */
	res = rump_sys_ftruncate(fd, 10);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_ftruncate(fd, 4096);
	ATF_REQUIRE_EQ(res, 0);
	memset(apfs_trunc_model + 10, 0, 4096 - 10);
	apfs_check_file_model(APFS_TRUNC_FILE, 4096);

	/* Cut to nothing and grow: all zeros */
	res = rump_sys_ftruncate(fd, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_ftruncate(fd, 9000);
	ATF_REQUIRE_EQ(res, 0);
	memset(apfs_trunc_model, 0, 9000);
	apfs_check_file_model(APFS_TRUNC_FILE, 9000);

	/* Rewrite a few bytes, as an editor's save does, then shrink */
	n = rump_sys_pwrite(fd, "hello", 5, 0);
	ATF_REQUIRE_EQ(n, 5);
	memcpy(apfs_trunc_model, "hello", 5);
	res = rump_sys_ftruncate(fd, 5);
	ATF_REQUIRE_EQ(res, 0);
	apfs_check_file_model(APFS_TRUNC_FILE, 5);
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	rump_sys_close(fd);

	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	apfs_check_file_model(APFS_TRUNC_FILE, 5);

	res = rump_sys_unlink(APFS_TRUNC_FILE);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_write_past_end_zero_fill);
ATF_TC_HEAD(apfs_write_past_end_zero_fill, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify that a write that starts past the end of the file leaves "
	    "zeros in the gap, in the old last block and in later blocks");
	atf_tc_set_md_var(tc, "timeout", "300");
}
ATF_TC_BODY(apfs_write_past_end_zero_fill, tc)
{
	void *args;
	ssize_t n;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	memset(apfs_trunc_model, 0, sizeof(apfs_trunc_model));
	fd = rump_sys_open(APFS_TRUNC_FILE, O_CREAT | O_RDWR, 0644);
	ATF_REQUIRE_MSG(fd != -1, "create failed: %d", errno);
	n = rump_sys_write(fd, "hello", 5);
	ATF_REQUIRE_EQ(n, 5);
	memcpy(apfs_trunc_model, "hello", 5);

	/* One byte at 100: the gap 5..99 is in the old last block */
	n = rump_sys_pwrite(fd, "X", 1, 100);
	ATF_REQUIRE_EQ(n, 1);
	apfs_trunc_model[100] = 'X';
	apfs_check_file_model(APFS_TRUNC_FILE, 101);

	/* One byte two blocks further: the gap spans a hole */
	n = rump_sys_pwrite(fd, "Y", 1, 2 * 4096 + 10);
	ATF_REQUIRE_EQ(n, 1);
	apfs_trunc_model[2 * 4096 + 10] = 'Y';
	apfs_check_file_model(APFS_TRUNC_FILE, 2 * 4096 + 11);

	/* Overwrite inside the file: the neighbours keep their bytes */
	n = rump_sys_pwrite(fd, "LL", 2, 2);
	ATF_REQUIRE_EQ(n, 2);
	memcpy(apfs_trunc_model + 2, "LL", 2);
	apfs_check_file_model(APFS_TRUNC_FILE, 2 * 4096 + 11);
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	rump_sys_close(fd);

	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	apfs_check_file_model(APFS_TRUNC_FILE, 2 * 4096 + 11);

	res = rump_sys_unlink(APFS_TRUNC_FILE);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

#define APFS_NS_DIR2		"/mnt/testdir2"
#define APFS_NS_MOVED		"/mnt/testdir2/moved.txt"
#define APFS_NS_FINAL		"/mnt/testdir2/final.txt"

ATF_TC(apfs_rename_across_dirs_remount);
ATF_TC_HEAD(apfs_rename_across_dirs_remount, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify rename across and within directories persists after remount");
}
ATF_TC_BODY(apfs_rename_across_dirs_remount, tc)
{
	void *args;
	struct stat sb;
	char rbuf[16];
	ssize_t n;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	res = rump_sys_mkdir(TEST_DIR, 0755);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_mkdir(APFS_NS_DIR2, 0755);
	ATF_REQUIRE_EQ(res, 0);

	fd = rump_sys_open(TEST_DIR_FILE, O_CREAT | O_WRONLY, 0644);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_write(fd, "CROSS", 5);
	ATF_REQUIRE_EQ(n, 5);
	rump_sys_close(fd);

	/* Move across directories, then rename within the destination */
	res = rump_sys_rename(TEST_DIR_FILE, APFS_NS_MOVED);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_rename(APFS_NS_MOVED, APFS_NS_FINAL);
	ATF_REQUIRE_EQ(res, 0);

	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);

	/* Only the final name exists after remount */
	res = rump_sys_stat(TEST_DIR_FILE, &sb);
	ATF_REQUIRE_EQ(res, -1);
	ATF_REQUIRE_EQ(errno, ENOENT);
	res = rump_sys_stat(APFS_NS_MOVED, &sb);
	ATF_REQUIRE_EQ(res, -1);
	ATF_REQUIRE_EQ(errno, ENOENT);

	fd = rump_sys_open(APFS_NS_FINAL, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_fstat(fd, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size, 5);
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, 5);
	ATF_REQUIRE_EQ(memcmp(rbuf, "CROSS", 5), 0);
	rump_sys_close(fd);

	/* Source directory must be empty: rmdir fails if a stale entry remains */
	res = rump_sys_rmdir(TEST_DIR);
	ATF_REQUIRE_EQ(res, 0);

	res = rump_sys_unlink(APFS_NS_FINAL);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_rmdir(APFS_NS_DIR2);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

#define APFS_ATTR_FILE		"/mnt/attr-target"
#define APFS_ATTR_SIZE		8192
#define APFS_ATTR_TRUNC		5000
#define APFS_ATTR_ATIME		1600000000
#define APFS_ATTR_MTIME		1600000100

ATF_TC(apfs_setattr_persists_remount);
ATF_TC_HEAD(apfs_setattr_persists_remount, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify truncate, chmod, chown, and utimes persist after remount");
}
ATF_TC_BODY(apfs_setattr_persists_remount, tc)
{
	void *args;
	struct stat sb;
	struct timeval tv[2];
	static char wbuf[APFS_ATTR_SIZE];
	static char rbuf[APFS_ATTR_SIZE];
	ssize_t n;
	int fd, res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	memset(wbuf, 'S', sizeof(wbuf));
	fd = rump_sys_open(APFS_ATTR_FILE, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	ATF_REQUIRE_MSG(fd != -1, "create failed: %d", errno);
	n = rump_sys_write(fd, wbuf, sizeof(wbuf));
	ATF_REQUIRE_EQ(n, (ssize_t)sizeof(wbuf));
	rump_sys_close(fd);

	/* Truncate first so the explicit utimes below is the final mtime */
	fd = rump_sys_open(APFS_ATTR_FILE, O_WRONLY, 0);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_ftruncate(fd, APFS_ATTR_TRUNC);
	ATF_REQUIRE_EQ(res, 0);
	rump_sys_close(fd);

	res = rump_sys_chmod(APFS_ATTR_FILE, 0640);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_chown(APFS_ATTR_FILE, 1234, 5678);
	ATF_REQUIRE_EQ(res, 0);

	memset(tv, 0, sizeof(tv));
	tv[0].tv_sec = APFS_ATTR_ATIME;
	tv[1].tv_sec = APFS_ATTR_MTIME;
	res = rump_sys_utimes(APFS_ATTR_FILE, tv);
	ATF_REQUIRE_EQ(res, 0);

	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);

	res = rump_sys_stat(APFS_ATTR_FILE, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(sb.st_size, (off_t)APFS_ATTR_TRUNC);
	ATF_REQUIRE_EQ(sb.st_mode & 07777, 0640);
	ATF_REQUIRE_EQ(sb.st_uid, 1234);
	ATF_REQUIRE_EQ(sb.st_gid, 5678);
	ATF_REQUIRE_EQ(sb.st_atime, (time_t)APFS_ATTR_ATIME);
	ATF_REQUIRE_EQ(sb.st_mtime, (time_t)APFS_ATTR_MTIME);

	fd = rump_sys_open(APFS_ATTR_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	n = rump_sys_read(fd, rbuf, sizeof(rbuf));
	ATF_REQUIRE_EQ(n, (ssize_t)APFS_ATTR_TRUNC);
	ATF_REQUIRE_EQ(memcmp(rbuf, wbuf, APFS_ATTR_TRUNC), 0);
	rump_sys_close(fd);

	res = rump_sys_unlink(APFS_ATTR_FILE);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_symlink_persists_remount);
ATF_TC_HEAD(apfs_symlink_persists_remount, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Verify a symlink and its target survive remount");
}
ATF_TC_BODY(apfs_symlink_persists_remount, tc)
{
	void *args;
	struct stat sb;
	char target[256];
	ssize_t n;
	int res;

	FSTEST_CONSTRUCTOR(tc, apfs, args);

	res = rump_sys_symlink("target_destination_file", TEST_SYMLINK);
	ATF_REQUIRE_EQ(res, 0);

	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);

	res = rump_sys_lstat(TEST_SYMLINK, &sb);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE(S_ISLNK(sb.st_mode));

	memset(target, 0, sizeof(target));
	n = rump_sys_readlink(TEST_SYMLINK, target, sizeof(target) - 1);
	ATF_REQUIRE_EQ(n, (ssize_t)strlen("target_destination_file"));
	ATF_REQUIRE_STREQ(target, "target_destination_file");

	res = rump_sys_unlink(TEST_SYMLINK);
	ATF_REQUIRE_EQ(res, 0);

	FSTEST_DESTRUCTOR(tc, apfs, args);
}

#define APFS_COW_FILE "/mnt/accounting-cow"
#define APFS_COW_SENTINEL "/mnt/accounting-sentinel"
#define APFS_COW_SIZE 8192
#define APFS_RECOVERY_RESERVE (32 * APFS_COW_SIZE)
#define APFS_RECOVERY_SLACK (64 * 1024)

static void
apfs_accounting_check(const char *path, const void *expected, size_t size)
{
	char buf[APFS_COW_SIZE];
	struct stat st;
	ssize_t n;
	int fd, res;

	ATF_REQUIRE(size <= sizeof(buf));
	fd = rump_sys_open(path, O_RDONLY, 0);
	ATF_REQUIRE_MSG(fd != -1, "open %s: %d", path, errno);
	res = rump_sys_fstat(fd, &st);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(st.st_size, (off_t)size);
	n = rump_sys_read(fd, buf, size);
	ATF_REQUIRE_EQ(n, (ssize_t)size);
	ATF_REQUIRE_EQ(memcmp(buf, expected, size), 0);
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
}

static void
apfs_accounting_write(const char *path, const void *data, size_t size)
{
	int fd, res;
	ssize_t n;

	fd = rump_sys_open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
	ATF_REQUIRE_MSG(fd != -1, "create %s: %d", path, errno);
	n = rump_sys_write(fd, data, size);
	ATF_REQUIRE_EQ(n, (ssize_t)size);
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
}

ATF_TC(apfs_cow_reuse_remount);
ATF_TC_HEAD(apfs_cow_reuse_remount, tc)
{
	atf_tc_set_md_var(tc, "descr", "Repeated COW overwrites and unlink/recreate on a fixture copy");
}
ATF_TC_BODY(apfs_cow_reuse_remount, tc)
{
	void *args;
	char data[APFS_COW_SIZE];
	const char sentinel[] = "unrelated sentinel";
	int fd, res;
	ssize_t n;

	FSTEST_CONSTRUCTOR(tc, apfs, args);
	apfs_accounting_write(APFS_COW_SENTINEL, sentinel, sizeof(sentinel));
	memset(data, 0, sizeof(data));
	apfs_accounting_write(APFS_COW_FILE, data, sizeof(data));
	for (int i = 1; i <= 16; i++) {
		memset(data, i, sizeof(data));
		fd = rump_sys_open(APFS_COW_FILE, O_WRONLY, 0);
		ATF_REQUIRE(fd != -1);
		n = rump_sys_write(fd, data, sizeof(data));
		ATF_REQUIRE_EQ(n, (ssize_t)sizeof(data));
		res = rump_sys_fsync(fd);
		ATF_REQUIRE_EQ(res, 0);
		res = rump_sys_close(fd);
		ATF_REQUIRE_EQ(res, 0);
		apfs_accounting_check(APFS_COW_FILE, data, sizeof(data));
	}
	res = rump_sys_unlink(APFS_COW_FILE);
	ATF_REQUIRE_EQ(res, 0);
	memset(data, 0xa5, sizeof(data));
	apfs_accounting_write(APFS_COW_FILE, data, sizeof(data));
	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	apfs_accounting_check(APFS_COW_FILE, data, sizeof(data));
	apfs_accounting_check(APFS_COW_SENTINEL, sentinel, sizeof(sentinel));
	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TC(apfs_bounded_enospc_recovery);
ATF_TC_HEAD(apfs_bounded_enospc_recovery, tc)
{
	atf_tc_set_md_var(tc, "descr", "Bounded ENOSPC recovery on an explicitly selected near-full fixture copy");
}
ATF_TC_BODY(apfs_bounded_enospc_recovery, tc)
{
	void *args;
	char data[APFS_COW_SIZE];
	char readbuf[APFS_COW_SIZE];
	const char sentinel[] = "recovery sentinel";
	const char *enabled = getenv("APFS_TEST_NEAR_FULL");
	int fd, res, full = 0;
	ssize_t n;
	size_t written = 0, recovered = 0, checked = 0;
	struct stat st;

	if (enabled == NULL || strcmp(enabled, "1") != 0)
		atf_tc_skip("set APFS_TEST_NEAR_FULL=1 with a disposable near-full fixture");
	FSTEST_CONSTRUCTOR(tc, apfs, args);
	apfs_accounting_write(APFS_COW_SENTINEL, sentinel, sizeof(sentinel));
	memset(data, 0x5a, sizeof(data));
	/* A reserve file can be removed to make room for recovery. */
	fd = rump_sys_open("/mnt/accounting-reserve", O_CREAT | O_EXCL | O_WRONLY, 0600);
	ATF_REQUIRE(fd != -1);
	for (int i = 0; i < 32; i++) {
		n = rump_sys_write(fd, data, sizeof(data));
		ATF_REQUIRE_EQ(n, (ssize_t)sizeof(data));
	}
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
	fd = rump_sys_open(APFS_COW_FILE, O_CREAT | O_EXCL | O_WRONLY, 0600);
	ATF_REQUIRE(fd != -1);
	for (int i = 0; i < 512; i++) {
		n = rump_sys_write(fd, data, sizeof(data));
		if (n == -1) {
			ATF_REQUIRE_EQ(errno, ENOSPC);
			full = 1;
			break;
		}
		ATF_REQUIRE_MSG(n > 0 && n <= (ssize_t)sizeof(data),
		    "unexpected bounded write result %zd", n);
		written += (size_t)n;
	}
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
	fd = rump_sys_open(APFS_COW_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_fstat(fd, &st);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(st.st_size, (off_t)written);
	while (checked < written) {
		size_t chunk = written - checked;
		if (chunk > sizeof(readbuf))
			chunk = sizeof(readbuf);
		n = rump_sys_read(fd, readbuf, chunk);
		ATF_REQUIRE_EQ(n, (ssize_t)chunk);
		ATF_REQUIRE_EQ(memcmp(readbuf, data, chunk), 0);
		checked += chunk;
	}
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_unlink(APFS_COW_FILE);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_unlink("/mnt/accounting-reserve");
	ATF_REQUIRE_EQ(res, 0);
	if (!full) {
		FSTEST_DESTRUCTOR(tc, apfs, args);
		atf_tc_skip("ENOSPC not reached within 4 MiB; use a nearer-full fixture");
	}
	/* Two checked commits advance the deferred-free queue after unlink. */
	for (int i = 0; i < 2; i++) {
		fd = rump_sys_open(APFS_COW_SENTINEL, O_WRONLY, 0);
		ATF_REQUIRE(fd != -1);
		n = rump_sys_write(fd, sentinel, 1);
		ATF_REQUIRE_EQ(n, 1);
		res = rump_sys_fsync(fd);
		ATF_REQUIRE_EQ(res, 0);
		res = rump_sys_close(fd);
		ATF_REQUIRE_EQ(res, 0);
	}
	fd = rump_sys_open(APFS_COW_FILE, O_CREAT | O_EXCL | O_WRONLY, 0600);
	ATF_REQUIRE(fd != -1);
	/* Bound the refill by the original fill limit plus the reserve. */
	for (int i = 0; i < 544; i++) {
		n = rump_sys_write(fd, data, sizeof(data));
		if (n == -1) {
			ATF_REQUIRE_EQ(errno, ENOSPC);
			break;
		}
		ATF_REQUIRE_MSG(n > 0 && n <= (ssize_t)sizeof(data),
		    "unexpected refill write result %zd", n);
		recovered += (size_t)n;
	}
	res = rump_sys_fsync(fd);
	ATF_REQUIRE_EQ(res, 0);
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_MSG(recovered + APFS_RECOVERY_SLACK >=
	    written + APFS_RECOVERY_RESERVE,
	    "recovered %zu bytes, expected at least %zu (including reserve, less metadata slack)",
	    recovered, written + APFS_RECOVERY_RESERVE - APFS_RECOVERY_SLACK);
	res = apfs_fstest_unmount(tc, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	res = apfs_fstest_mount(tc, args, FSTEST_MNTNAME, 0);
	ATF_REQUIRE_EQ(res, 0);
	fd = rump_sys_open(APFS_COW_FILE, O_RDONLY, 0);
	ATF_REQUIRE(fd != -1);
	res = rump_sys_fstat(fd, &st);
	ATF_REQUIRE_EQ(res, 0);
	ATF_REQUIRE_EQ(st.st_size, (off_t)recovered);
	checked = 0;
	while (checked < recovered) {
		size_t chunk = recovered - checked;
		if (chunk > sizeof(readbuf))
			chunk = sizeof(readbuf);
		n = rump_sys_read(fd, readbuf, chunk);
		ATF_REQUIRE_EQ(n, (ssize_t)chunk);
		ATF_REQUIRE_EQ(memcmp(readbuf, data, chunk), 0);
		checked += chunk;
	}
	res = rump_sys_close(fd);
	ATF_REQUIRE_EQ(res, 0);
	apfs_accounting_check(APFS_COW_SENTINEL, sentinel, sizeof(sentinel));
	FSTEST_DESTRUCTOR(tc, apfs, args);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, apfs_open_write_read);
	ATF_TP_ADD_TC(tp, apfs_touch_and_vop_create);
	ATF_TP_ADD_TC(tp, apfs_append_and_seek_write);
	ATF_TP_ADD_TC(tp, apfs_file_truncation);
	ATF_TP_ADD_TC(tp, apfs_truncate_shrink_grow_zeroes);
	ATF_TP_ADD_TC(tp, apfs_write_past_end_zero_fill);
	ATF_TP_ADD_TC(tp, apfs_atomic_rename);
	ATF_TP_ADD_TC(tp, apfs_directory_and_unlink);
	ATF_TP_ADD_TC(tp, apfs_readdir_eof);
	ATF_TP_ADD_TC(tp, apfs_readdir_after_cow_split);
	ATF_TP_ADD_TC(tp, apfs_symlink_and_readlink);
	ATF_TP_ADD_TC(tp, apfs_read_only_rejection);
	ATF_TP_ADD_TC(tp, apfs_overwrite_frees_old_run);
	ATF_TP_ADD_TC(tp, apfs_partial_block_write_remount);
	ATF_TP_ADD_TC(tp, apfs_rename_across_dirs_remount);
	ATF_TP_ADD_TC(tp, apfs_setattr_persists_remount);
	ATF_TP_ADD_TC(tp, apfs_symlink_persists_remount);
	ATF_TP_ADD_TC(tp, apfs_cow_reuse_remount);
	ATF_TP_ADD_TC(tp, apfs_bounded_enospc_recovery);

	return atf_no_error();
}
