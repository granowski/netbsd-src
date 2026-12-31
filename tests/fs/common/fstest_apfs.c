/*	$NetBSD$	*/

#include <sys/mount.h>
#include <sys/stat.h>

#include <atf-c.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ufs/ufs/ufsmount.h>

#include <rump/rump.h>
#include <rump/rump_syscallshotgun.h>
#include <rump/rump_syscalls.h>

#include "h_fsmacros.h"

struct apfstestargs {
	struct ufs_args ta_uargs;
	char ta_devpath[MAXPATHLEN];
	char ta_imgpath[MAXPATHLEN];
};

static int
apfs_copy_fixture(const char *source, const char *image)
{
	char buffer[65536];
	struct stat st;
	ssize_t n, written, offset;
	int in, out, error = 0;

	in = open(source, O_RDONLY | O_NONBLOCK);
	if (in == -1)
		return -1;
	if (fstat(in, &st) == -1)
		error = errno;
	else if (!S_ISREG(st.st_mode))
		error = EINVAL;
	if (error != 0) {
		if (close(in) == -1)
			fprintf(stderr, "close fixture: %s\n", strerror(errno));
		errno = error;
		return -1;
	}
	out = open(image, O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (out == -1) {
		error = errno;
		if (close(in) == -1)
			fprintf(stderr, "close fixture: %s\n", strerror(errno));
		errno = error;
		return -1;
	}
	while ((n = read(in, buffer, sizeof(buffer))) > 0) {
		for (offset = 0; offset < n; offset += written) {
			written = write(out, buffer + offset, (size_t)(n - offset));
			if (written <= 0) {
				error = written == 0 ? EIO : errno;
				break;
			}
		}
		if (error != 0)
			break;
	}
	if (n == -1 && error == 0)
		error = errno;
	if (close(in) == -1) {
		if (error == 0)
			error = errno;
		else
			fprintf(stderr, "close fixture: %s\n", strerror(errno));
	}
	if (close(out) == -1) {
		if (error == 0)
			error = errno;
		else
			fprintf(stderr, "close %s: %s\n", image, strerror(errno));
	}
	if (error != 0) {
		if (unlink(image) == -1)
			fprintf(stderr, "unlink %s: %s\n", image, strerror(errno));
		errno = error;
		return -1;
	}
	return 0;
}

int
apfs_fstest_newfs(const atf_tc_t *tc, void **buf, const char *image,
    off_t size, void *fspriv)
{
	int res;
	static unsigned int num = 0;
	struct apfstestargs *args;
	const char *fixture;

	fixture = getenv("APFS_TEST_IMAGE");
	if (fixture == NULL || fixture[0] != '/') {
		fprintf(stderr, "Set APFS_TEST_IMAGE to an absolute path to a readable APFS fixture\n");
		errno = EINVAL;
		return -1;
	}
	if (apfs_copy_fixture(fixture, image) != 0) {
		fprintf(stderr, "Cannot copy APFS fixture %s to %s: %s\n",
		    fixture, image, strerror(errno));
		return -1;
	}

	res = rump_init();
	if (res != 0)
		return res;

	args = calloc(1, sizeof(*args));
	if (args == NULL)
		return -1;

	snprintf(args->ta_devpath, MAXPATHLEN, "/dev/device%d.apfs", num);
	snprintf(args->ta_imgpath, MAXPATHLEN, "%s", image);
	args->ta_uargs.fspec = args->ta_devpath;

	res = rump_pub_etfs_register(args->ta_devpath, image, RUMP_ETFS_BLK);
	if (res != 0) {
		free(args);
		return res;
	}

	*buf = args;
	num++;

	return 0;
}

int
apfs_fstest_delfs(const atf_tc_t *tc, void *buf)
{
	int res;
	struct apfstestargs *args = buf;

	res = rump_pub_etfs_remove(args->ta_devpath);
	if (res != 0)
		return res;

	res = unlink(args->ta_imgpath);
	if (res != 0)
		return res;

	free(args);

	return 0;
}

int
apfs_fstest_mount(const atf_tc_t *tc, void *buf, const char *path, int flags)
{
	int res;
	struct apfstestargs *args = buf;

	res = rump_sys_mkdir(path, 0777);
	if (res == -1)
		return res;

	res = rump_sys_mount(MOUNT_APFS, path, flags, &args->ta_uargs,
	    sizeof(args->ta_uargs));
	return res;
}

int
apfs_fstest_unmount(const atf_tc_t *tc, const char *path, int flags)
{
	int res;

	res = rump_sys_unmount(path, flags);
	if (res == -1)
		return res;

	res = rump_sys_rmdir(path);
	return res;
}
