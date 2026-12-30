/* Standalone APFS exact record lookups and bounded extent reads. */
#include "apfs_boot_file.h"

#define ID_MASK UINT64_C(0x0fffffffffffffff)
#define LEN_MASK UINT64_C(0x00ffffffffffffff)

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

static void
put64(uint8_t *p, uint64_t n)
{
	unsigned i;
	for (i = 0; i < 8; i++)
		p[i] = (uint8_t)(n >> (8 * i));
}

static enum apfs_boot_tree_status
lookup(const struct apfs_boot_file_tree *t, const void *key, size_t len,
    struct apfs_boot_tree_result *r)
{
	if (!t)
		return APFS_BOOT_TREE_ARGUMENT;
	return apfs_boot_tree_lookup(t->read, t->context, t->scratch,
	    t->block_size, t->blocks, t->omap_root, t->root_oid, t->xid,
	    t->compare, t->compare_context, key, len, r);
}

enum apfs_boot_tree_status
apfs_boot_file_component(const struct apfs_boot_file_tree *t, uint64_t parent,
    const char *name, size_t len, uint32_t hash, uint64_t *out)
{
	uint8_t key[12 + 256];
	struct apfs_boot_tree_result r;
	enum apfs_boot_tree_status status;
	const uint8_t *v;
	uint32_t nh;
	size_t i;

	if (!name || !out || !parent || parent > ID_MASK || !len || len > 255 ||
	    hash > 0x3fffff)
		return APFS_BOOT_TREE_ARGUMENT;
	for (i = 0; i < len; i++)
		if ((unsigned char)name[i] < 0x20 || (unsigned char)name[i] > 0x7e ||
		    name[i] == '/')
			return APFS_BOOT_TREE_UNSUPPORTED;
	if ((len == 1 && name[0] == '.') ||
	    (len == 2 && name[0] == '.' && name[1] == '.'))
		return APFS_BOOT_TREE_UNSUPPORTED;
	put64(key, parent | (UINT64_C(9) << 60));
	nh = hash << 10 | (uint32_t)(len + 1);
	for (i = 0; i < 4; i++)
		key[8 + i] = (uint8_t)(nh >> (8 * i));
	for (i = 0; i < len; i++)
		key[12 + i] = (uint8_t)name[i];
	key[12 + len] = 0;
	status = lookup(t, key, 13 + len, &r);
	if (status != APFS_BOOT_TREE_OK)
		return status;
	if (r.key_size != 13 + len || r.value_size != 18)
		return APFS_BOOT_TREE_UNSUPPORTED;
	for (i = 0; i < r.key_size; i++)
		if (((const uint8_t *)r.key)[i] != key[i])
			return APFS_BOOT_TREE_UNSUPPORTED;
	v = r.value;
	if (!get64(v) || get64(v) > ID_MASK)
		return APFS_BOOT_TREE_CORRUPT;
	if (get16(v + 16) & 0xfff0)
		return APFS_BOOT_TREE_UNSUPPORTED;
	*out = get64(v);
	return APFS_BOOT_TREE_OK;
}

enum apfs_boot_tree_status
apfs_boot_file_inode(const struct apfs_boot_file_tree *t, uint64_t oid,
    struct apfs_boot_file_inode *out)
{
	uint8_t key[8];
	const uint8_t *v, *ent, *data;
	struct apfs_boot_tree_result r;
	struct apfs_boot_file_inode result;
	enum apfs_boot_tree_status status;
	size_t n, used, off = 0, i, start;
	int found = 0;

	if (!out || !oid || oid > ID_MASK)
		return APFS_BOOT_TREE_ARGUMENT;
	put64(key, oid | (UINT64_C(3) << 60));
	status = lookup(t, key, sizeof(key), &r);
	if (status != APFS_BOOT_TREE_OK)
		return status;
	if (r.key_size != 8 || get64(r.key) != get64(key) || r.value_size < 92)
		return APFS_BOOT_TREE_CORRUPT;
	v = r.value;
	if ((get16(v + 80) & 0170000) != 0100000 ||
	    (get32(v + 68) & 0x20) || get64(v + 84) != 0)
		return APFS_BOOT_TREE_UNSUPPORTED;
	result.stream_id = get64(v + 8);
	if (!result.stream_id || result.stream_id > ID_MASK)
		return APFS_BOOT_TREE_CORRUPT;
	if (r.value_size == 92)
		return APFS_BOOT_TREE_UNSUPPORTED;
	if (r.value_size < 96)
		return APFS_BOOT_TREE_CORRUPT;
	n = get16(v + 92); used = get16(v + 94);
	if (n > (r.value_size - 96) / 4)
		return APFS_BOOT_TREE_CORRUPT;
	start = 96 + n * 4;
	if (used > r.value_size - start)
		return APFS_BOOT_TREE_CORRUPT;
	ent = v + 96; data = v + start;
	for (i = 0; i < n; i++) {
		size_t sz = get16(ent + i * 4 + 2), padded = (sz + 7) & ~(size_t)7;
		if (off > used || padded > used - off)
			return APFS_BOOT_TREE_CORRUPT;
		if (ent[i * 4] == 8) {
			if (found || sz != 40)
				return APFS_BOOT_TREE_CORRUPT;
			if (get64(data + off + 16))
				return APFS_BOOT_TREE_UNSUPPORTED;
			result.size = get64(data + off);
			found = 1;
		}
		off += padded;
	}
	if (!found)
		return APFS_BOOT_TREE_UNSUPPORTED;
	*out = result;
	return APFS_BOOT_TREE_OK;
}

static int
valid_extent(const struct apfs_boot_file_tree *t,
    const struct apfs_boot_file_extent *e)
{
	uint64_t count;
	if (!t || !e || t->block_size < 4096 || t->block_size > 65536 ||
	    (t->block_size & (t->block_size - 1)) || !e->length ||
	    e->logical % t->block_size || e->length % t->block_size ||
	    e->logical > UINT64_MAX - e->length || !e->physical ||
	    e->physical >= t->blocks)
		return 0;
	count = e->length / t->block_size;
	return count <= t->blocks - e->physical;
}

enum apfs_boot_tree_status
apfs_boot_file_extent(const struct apfs_boot_file_tree *t, uint64_t stream,
    uint64_t logical, struct apfs_boot_file_extent *out)
{
	uint8_t key[16];
	const uint8_t *v;
	struct apfs_boot_tree_result r;
	struct apfs_boot_file_extent result;
	enum apfs_boot_tree_status status;
	uint64_t flags;

	if (!out || !stream || stream > ID_MASK)
		return APFS_BOOT_TREE_ARGUMENT;
	put64(key, stream | (UINT64_C(8) << 60));
	put64(key + 8, logical);
	status = lookup(t, key, sizeof(key), &r);
	if (status != APFS_BOOT_TREE_OK)
		return status;
	if (r.key_size != 16 || get64(r.key) != get64(key) ||
	    get64((const uint8_t *)r.key + 8) != logical || r.value_size != 24)
		return APFS_BOOT_TREE_CORRUPT;
	v = r.value; flags = get64(v);
	if ((flags & ~LEN_MASK) || get64(v + 16))
		return APFS_BOOT_TREE_UNSUPPORTED;
	result.logical = logical; result.length = flags & LEN_MASK;
	result.physical = get64(v + 8);
	if (!valid_extent(t, &result))
		return APFS_BOOT_TREE_CORRUPT;
	*out = result;
	return APFS_BOOT_TREE_OK;
}

enum apfs_boot_tree_status
apfs_boot_file_read_extent(const struct apfs_boot_file_tree *t,
    const struct apfs_boot_file_inode *inode, const struct apfs_boot_file_extent *e,
    uint64_t offset, void *buffer, size_t length, size_t *done)
{
	uint8_t *dst = buffer, *scratch;
	uint64_t relative;
	size_t take, pos, i;

	if (!t || !inode || !e || !done || (!buffer && length) || !t->read ||
	    !t->scratch || !valid_extent(t, e) || offset < e->logical ||
	    offset > inode->size || offset - e->logical > e->length)
		return APFS_BOOT_TREE_ARGUMENT;
	*done = 0; scratch = t->scratch; relative = offset - e->logical;
	while (*done < length && offset < inode->size && relative < e->length) {
		pos = (size_t)(relative % t->block_size);
		take = t->block_size - pos;
		if (take > length - *done) take = length - *done;
		if (take > inode->size - offset) take = (size_t)(inode->size - offset);
		if (t->read(t->context, e->physical + relative / t->block_size,
		    scratch, t->block_size) != 0)
			return APFS_BOOT_TREE_IO;
		for (i = 0; i < take; i++) dst[*done + i] = scratch[pos + i];
		*done += take; offset += take; relative += take;
	}
	return APFS_BOOT_TREE_OK;
}

enum apfs_boot_tree_status
apfs_boot_file_read(const struct apfs_boot_file_tree *t,
    const struct apfs_boot_file_inode *inode, uint64_t offset, void *buffer,
    size_t length, size_t *done)
{
	uint8_t key[16];
	struct apfs_boot_tree_result r;
	struct apfs_boot_file_extent e;
	enum apfs_boot_tree_status status;
	uint64_t flags;
	size_t n;

	if (!t || !inode || !done || (!buffer && length) || !t->read ||
	    !t->scratch || !t->compare || !inode->stream_id ||
	    inode->stream_id > ID_MASK || t->block_size < 4096 ||
	    t->block_size > 65536 || (t->block_size & (t->block_size - 1)) ||
	    !t->blocks || !t->omap_root || t->omap_root >= t->blocks ||
	    !t->root_oid)
		return APFS_BOOT_TREE_ARGUMENT;
	*done = 0;
	while (*done < length && offset < inode->size) {
		put64(key, inode->stream_id | (UINT64_C(8) << 60));
		put64(key + 8, offset);
		status = apfs_boot_tree_predecessor(t->read, t->context,
		    t->scratch, t->block_size, t->blocks, t->omap_root,
		    t->root_oid, t->xid, t->compare, t->compare_context,
		    key, sizeof(key), &r);
		if (status != APFS_BOOT_TREE_OK)
			return status;
		if (r.key_size < 8)
			return APFS_BOOT_TREE_CORRUPT;
		if (get64(r.key) != get64(key))
			return APFS_BOOT_TREE_NOT_FOUND;
		if (r.key_size != 16 || r.value_size != 24)
			return APFS_BOOT_TREE_CORRUPT;
		e.logical = get64((const uint8_t *)r.key + 8);
		flags = get64(r.value);
		if ((flags & ~LEN_MASK) || get64((const uint8_t *)r.value + 16))
			return APFS_BOOT_TREE_UNSUPPORTED;
		e.length = flags & LEN_MASK;
		e.physical = get64((const uint8_t *)r.value + 8);
		if (!valid_extent(t, &e) || e.logical > offset)
			return APFS_BOOT_TREE_CORRUPT;
		if (offset - e.logical >= e.length)
			return APFS_BOOT_TREE_NOT_FOUND;
		n = 0;
		status = apfs_boot_file_read_extent(t, inode, &e, offset,
		    (uint8_t *)buffer + *done, length - *done, &n);
		*done += n;
		offset += n;
		if (status != APFS_BOOT_TREE_OK)
			return status;
	}
	return APFS_BOOT_TREE_OK;
}