/* Restricted read-only APFS standalone filesystem adapter. */
#include <sys/param.h>
#include <sys/stat.h>
#include <stdint.h>
#include <string.h>

#include "stand.h"
#include "apfs_probe.h"
#include "apfs_checkpoint.h"
#include "apfs_boot_volume.h"
#include "apfs_boot_path.h"

FS_DEF(apfs);

struct apfs_file {
	struct open_file *file;
	struct saio_geometry geometry;
	struct apfs_boot_file_tree tree;
	struct apfs_boot_file_inode inode;
	uint64_t extent, offset;
	uint32_t block_size;
	int unsupported;
	void *scratch;
};

static uint32_t
apfs_get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
	    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int
apfs_device_read(struct apfs_file *a, uint64_t byte, void *buf, size_t size)
{
	uint64_t sector;
	size_t done = 0;
	int error;

	if (byte > a->extent || size > a->extent - byte ||
	    byte % a->geometry.sector_size || size % a->geometry.sector_size)
		return EIO;
	sector = byte / a->geometry.sector_size;
	if (sector > INT64_MAX)
		return EIO;
	error = DEV_STRATEGY(a->file->f_dev)(a->file->f_devdata, F_READ,
	    (daddr_t)sector, size, buf, &done);
	return error != 0 ? error : done == size ? 0 : EIO;
}

static int
apfs_block_read(void *ctx, uint64_t block, void *buf, size_t size)
{
	struct apfs_file *a = ctx;

	if (size != a->block_size || block > UINT64_MAX / a->block_size)
		return EIO;
	return apfs_device_read(a, block * a->block_size, buf, size);
}

static int
apfs_tree_error(enum apfs_boot_tree_status s)
{
	switch (s) {
	case APFS_BOOT_TREE_OK: return 0;
	case APFS_BOOT_TREE_NOT_FOUND: return ENOENT;
	case APFS_BOOT_TREE_ARGUMENT: return EINVAL;
	case APFS_BOOT_TREE_UNSUPPORTED: return EOPNOTSUPP;
	default: return EIO;
	}
}

__compactcall int
apfs_open(const char *path, struct open_file *f)
{
	struct apfs_file *a;
	struct apfs_probe_info probe;
	struct apfs_checkpoint_info checkpoint;
	struct apfs_boot_volume_info volume;
	enum apfs_boot_volume_status vs;
	enum apfs_boot_tree_status ts;
	uint8_t *base = NULL, *work = NULL;
	uint64_t oid;
	uint32_t bs;
	int error = EIO;

	if (path == NULL || f == NULL || f->f_flags != F_READ)
		return EINVAL;
	a = alloc(sizeof(*a));
	if (a == NULL)
		return ENOMEM;
	*a = (struct apfs_file){ .file = f };
	if (DEV_IOCTL(f->f_dev)(f, SAIOGEOMETRY, &a->geometry) != 0 ||
	    a->geometry.sector_size == 0 || a->geometry.sector_size > 4096 ||
	    4096 % a->geometry.sector_size != 0 || a->geometry.sectors == 0 ||
	    a->geometry.sectors > UINT64_MAX / a->geometry.sector_size)
		goto out;
	a->extent = a->geometry.sectors * a->geometry.sector_size;
	base = alloc(65536);
	if (base == NULL) { error = ENOMEM; goto out; }
	if (apfs_device_read(a, 0, base, 4096) != 0)
		goto out;
	bs = apfs_get32(base + 36);
	if (bs < 4096 || bs > 65536 || (bs & (bs - 1)) != 0)
		goto out;
	a->block_size = bs;
	if (apfs_device_read(a, 0, base, bs) != 0 ||
	    apfs_probe(base, bs, a->extent, &probe) != APFS_PROBE_OK)
		goto out;
	work = alloc(bs * 2);
	a->scratch = alloc(bs);
	if (work == NULL || a->scratch == NULL) { error = ENOMEM; goto out; }
	if (apfs_checkpoint_select(base, bs, a->extent, apfs_block_read, a,
	    work, work + bs, bs, &checkpoint) != 0 ||
	    apfs_block_read(a, checkpoint.block, base, bs) != 0)
		goto out;
	vs = apfs_boot_volume_open(base, bs, a->extent, 0, apfs_block_read,
	    a, work, &volume);
	if (vs != APFS_BOOT_VOLUME_OK) {
		error = vs == APFS_BOOT_VOLUME_NOT_FOUND ? ENOENT :
		    vs == APFS_BOOT_VOLUME_UNSUPPORTED ? EOPNOTSUPP : EIO;
		goto out;
	}
	/* Case-insensitivity is incompatibility flag 1 in the volume. */
	if (apfs_block_read(a, volume.volume_block, work, bs) != 0)
		goto out;
	if ((apfs_get32(work + 56) & 1) != 0) {
		error = EOPNOTSUPP;
		goto out;
	}
	a->tree = (struct apfs_boot_file_tree){ apfs_block_read, a, a->scratch,
	    bs, volume.block_count, volume.omap_root, volume.root_oid,
	    volume.xid, apfs_boot_path_compare, &a->unsupported };
	ts = apfs_boot_path_resolve(&a->tree, 2, path, strlen(path), &oid,
	    &a->inode);
	error = apfs_tree_error(ts);
	if (error != 0)
		goto out;
	if (a->inode.size > INT64_MAX) { error = EFBIG; goto out; }
	f->f_fsdata = a;
	fsmod = "apfs";
out:
	if (base != NULL) dealloc(base, 65536);
	if (work != NULL) dealloc(work, a->block_size * 2);
	if (error != 0) {
		if (a->scratch != NULL) dealloc(a->scratch, a->block_size);
		dealloc(a, sizeof(*a));
	}
	return error;
}

__compactcall int
apfs_close(struct open_file *f)
{
	struct apfs_file *a = f->f_fsdata;

	dealloc(a->scratch, a->block_size);
	dealloc(a, sizeof(*a));
	f->f_fsdata = NULL;
	return 0;
}

__compactcall int
apfs_read(struct open_file *f, void *buf, size_t size, size_t *resid)
{
	struct apfs_file *a = f->f_fsdata;
	enum apfs_boot_tree_status s;
	size_t done = 0;

	if (resid == NULL || (buf == NULL && size != 0)) return EINVAL;
	*resid = size;
	if (size == 0) return 0;
	a->unsupported = 0;
	s = apfs_boot_file_read(&a->tree, &a->inode, a->offset, buf, size, &done);
	a->offset += done;
	*resid -= done;
	return a->unsupported ? EOPNOTSUPP : apfs_tree_error(s);
}

__compactcall int
apfs_write(struct open_file *f, void *buf, size_t size, size_t *resid)
{
	if (resid != NULL) *resid = size;
	return EROFS;
}

__compactcall off_t
apfs_seek(struct open_file *f, off_t offset, int where)
{
	struct apfs_file *a = f->f_fsdata;
	uint64_t base, delta;

	switch (where) {
	case SEEK_SET: base = 0; break;
	case SEEK_CUR: base = a->offset; break;
	case SEEK_END: base = a->inode.size; break;
	default: return -1;
	}
	if (offset < 0) {
		delta = (uint64_t)(-(offset + 1)) + 1;
		if (delta > base) return -1;
		base -= delta;
	} else {
		if ((uint64_t)offset > INT64_MAX - base) return -1;
		base += offset;
	}
	a->offset = base;
	return (off_t)base;
}

__compactcall int
apfs_stat(struct open_file *f, struct stat *sb)
{
	struct apfs_file *a = f->f_fsdata;

	if (sb == NULL) return EINVAL;
	(void)memset(sb, 0, sizeof(*sb)); /* result is the supplied buffer */
	sb->st_mode = S_IFREG | 0444;
	sb->st_size = a->inode.size;
	return 0;
}

#ifdef LIBSA_ENABLE_LS_OP
__compactcall void
apfs_ls(struct open_file *f, const char *pattern)
{
	printf("apfs: directory listing not supported\n");
}
#endif