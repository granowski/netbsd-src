/* Restricted standalone APFS path resolution. */
#include "apfs_boot_path.h"

#define ID_MASK UINT64_C(0x0fffffffffffffff)

static uint16_t
get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t
get32(const uint8_t *p)
{
	return (uint32_t)get16(p) | (uint32_t)get16(p + 2) << 16;
}

static uint64_t
get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

int
apfs_boot_path_compare(void *ctx, const void *av, size_t al, const void *bv, size_t bl)
{
	const uint8_t *a = av, *b = bv;
	uint64_t x, y;
	uint32_t type, ah, bh;
	size_t i, an, bn, n;
	int *unsupported = ctx;

	if (al < 8 || bl < 8) goto bad;
	x = get64(a); y = get64(b);
	if ((x & ID_MASK) != (y & ID_MASK))
		return (x & ID_MASK) < (y & ID_MASK) ? -1 : 1;
	if (x >> 60 != y >> 60) return x >> 60 < y >> 60 ? -1 : 1;
	type = (uint32_t)(x >> 60);
	if (type == 3 || type == 6) {
		if (al != 8 || bl != 8) goto bad;
		return 0;
	}
	if (type == 8) {
		if (al != 16 || bl != 16) goto bad;
		x = get64(a + 8); y = get64(b + 8);
		return (x > y) - (x < y);
	}
	if (type != 9 || al < 13 || bl < 13) goto bad;
	ah = get32(a + 8); bh = get32(b + 8);
	an = ah & 1023; bn = bh & 1023;
	if (!an || !bn || an != al - 12 || bn != bl - 12 ||
	    a[al - 1] || b[bl - 1]) goto bad;
	if ((ah >> 10) != (bh >> 10))
		return (ah >> 10) < (bh >> 10) ? -1 : 1;
	/* Unicode collation is unknown here, including on hash collisions. */
	for (i = 0; i + 1 < an; i++)
		if (a[12 + i] < 0x20 || a[12 + i] > 0x7e) goto bad;
	for (i = 0; i + 1 < bn; i++)
		if (b[12 + i] < 0x20 || b[12 + i] > 0x7e) goto bad;
	n = an < bn ? an : bn;
	for (i = 0; i + 1 < n; i++)
		if (a[12 + i] != b[12 + i])
			return a[12 + i] < b[12 + i] ? -1 : 1;
	return (an > bn) - (an < bn);
bad:
	*unsupported = 1;
	return 0;
}

static uint32_t
hash(const char *name, size_t len)
{
	uint32_t crc = UINT32_MAX;
	size_t i;
	unsigned j, bit;

	for (i = 0; i < len; i++) {
		for (j = 0; j < 4; j++) {
			crc ^= j == 0 ? (uint8_t)name[i] : 0;
			for (bit = 0; bit < 8; bit++)
				crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1));
		}
	}
	return crc & 0x3fffff;
}

static enum apfs_boot_tree_status
directory(const struct apfs_boot_file_tree *t, uint64_t oid)
{
	uint8_t key[8];
	struct apfs_boot_tree_result r;
	enum apfs_boot_tree_status s;
	unsigned i;

	for (i = 0; i < 8; i++)
		key[i] = (uint8_t)((oid | (UINT64_C(3) << 60)) >> (8 * i));
	s = apfs_boot_tree_lookup(t->read, t->context, t->scratch, t->block_size,
	    t->blocks, t->omap_root, t->root_oid, t->xid, t->compare,
	    t->compare_context, key, sizeof(key), &r);
	if (s != APFS_BOOT_TREE_OK) return s;
	if (r.key_size != 8 || get64(r.key) != get64(key) || r.value_size < 92)
		return APFS_BOOT_TREE_CORRUPT;
	if ((get16((const uint8_t *)r.value + 80) & 0170000) != 0040000)
		return APFS_BOOT_TREE_UNSUPPORTED;
	return APFS_BOOT_TREE_OK;
}

enum apfs_boot_tree_status
apfs_boot_path_resolve(const struct apfs_boot_file_tree *tree, uint64_t root,
    const char *path, size_t len, uint64_t *out, struct apfs_boot_file_inode *inode)
{
	struct apfs_boot_file_tree t;
	struct apfs_boot_file_inode result;
	enum apfs_boot_tree_status s;
	uint64_t oid = root, next;
	size_t pos = 0, start, i;
	int unsupported = 0;

	if (!tree || !path || !out || !inode || !root || root > ID_MASK || !len)
		return APFS_BOOT_TREE_ARGUMENT;
	if (path[0] == '/') pos++;
	if (pos == len) return APFS_BOOT_TREE_UNSUPPORTED;
	t = *tree; t.compare = apfs_boot_path_compare; t.compare_context = &unsupported;
	while (pos < len) {
		start = pos;
		while (pos < len && path[pos] != '/') pos++;
		if (pos == start || pos - start > 255 ||
		    (pos - start == 1 && path[start] == '.') ||
		    (pos - start == 2 && path[start] == '.' && path[start + 1] == '.'))
			return APFS_BOOT_TREE_UNSUPPORTED;
		for (i = start; i < pos; i++)
			if ((uint8_t)path[i] < 0x20 || (uint8_t)path[i] > 0x7e)
				return APFS_BOOT_TREE_UNSUPPORTED;
		s = directory(&t, oid);
		if (unsupported) return APFS_BOOT_TREE_UNSUPPORTED;
		if (s != APFS_BOOT_TREE_OK) return s;
		s = apfs_boot_file_component(&t, oid, path + start, pos - start,
		    hash(path + start, pos - start), &next);
		if (unsupported) return APFS_BOOT_TREE_UNSUPPORTED;
		if (s != APFS_BOOT_TREE_OK) return s;
		oid = next;
		if (pos < len && ++pos == len) return APFS_BOOT_TREE_UNSUPPORTED;
	}
	s = apfs_boot_file_inode(&t, oid, &result);
	if (unsupported) return APFS_BOOT_TREE_UNSUPPORTED;
	if (s != APFS_BOOT_TREE_OK) return s;
	*out = oid; *inode = result;
	return APFS_BOOT_TREE_OK;
}