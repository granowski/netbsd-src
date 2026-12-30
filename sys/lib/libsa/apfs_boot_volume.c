/* Standalone APFS volume bootstrap. */
#include "apfs_boot_volume.h"
#include "apfs_probe.h"

static uint32_t
get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
	    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t
get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

static int
valid_checksum(const uint8_t *p, size_t size)
{
	uint64_t a = 0, b = 0, c, d;
	size_t i;

	for (i = 8; i < size; i += 4) {
		a = (a + get32(p + i)) % UINT32_MAX;
		b = (b + a) % UINT32_MAX;
	}
	c = UINT32_MAX - (a + b) % UINT32_MAX;
	d = UINT32_MAX - (a + c) % UINT32_MAX;
	return get64(p) == (c | d << 32);
}

struct reader {
	apfs_boot_omap_read_fn read;
	void *ctx;
	uint64_t xid;
	int bad_xid;
};

static int
read_tree(void *arg, uint64_t block, void *buffer, size_t size)
{
	struct reader *r = arg;
	uint64_t xid;

	if (r->read(r->ctx, block, buffer, size) != 0)
		return -1;
	xid = get64((const uint8_t *)buffer + 16);
	if (xid == 0 || xid > r->xid) {
		r->bad_xid = 1;
		return -1;
	}
	return 0;
}

static enum apfs_boot_volume_status
map_lookup(struct reader *r, void *scratch, size_t size, uint64_t blocks,
    uint64_t tree, uint64_t oid, struct apfs_boot_omap_value *value)
{
	enum apfs_boot_omap_status s;

	r->bad_xid = 0;
	s = apfs_boot_omap_lookup(read_tree, r, scratch, size, blocks, tree,
	    oid, r->xid, value);
	if (r->bad_xid)
		return APFS_BOOT_VOLUME_CORRUPT;
	if (s != APFS_BOOT_OMAP_OK)
		return (enum apfs_boot_volume_status)s;
	if (value->xid == 0 || value->xid > get64((uint8_t *)scratch + 16))
		return APFS_BOOT_VOLUME_CORRUPT;
	if (value->flags & 1)
		return APFS_BOOT_VOLUME_NOT_FOUND;
	if (value->size != size || value->paddr > INT64_MAX)
		return APFS_BOOT_VOLUME_CORRUPT;
	return APFS_BOOT_VOLUME_OK;
}

static enum apfs_boot_volume_status
read_omap(struct reader *r, uint8_t *p, size_t size, uint64_t blocks,
    uint64_t addr, uint64_t *tree)
{
	uint64_t xid, root;

	if (addr == 0 || addr >= blocks || addr > INT64_MAX)
		return APFS_BOOT_VOLUME_CORRUPT;
	if (r->read(r->ctx, addr, p, size) != 0)
		return APFS_BOOT_VOLUME_IO;
	xid = get64(p + 16);
	root = get64(p + 48);
	if (!valid_checksum(p, size) || get64(p + 8) != addr || xid == 0 ||
	    xid > r->xid || get32(p + 24) != 0x4000000bU ||
	    get32(p + 28) != 0 || root == 0 || root >= blocks ||
	    root > INT64_MAX)
		return APFS_BOOT_VOLUME_CORRUPT;
	if ((get32(p + 32) & ~1U) != 0 || get32(p + 40) != 0x40000002U)
		return APFS_BOOT_VOLUME_UNSUPPORTED;
	*tree = root;
	return APFS_BOOT_VOLUME_OK;
}

enum apfs_boot_volume_status
apfs_boot_volume_open(const void *nx, size_t length, uint64_t extent,
    unsigned index, apfs_boot_omap_read_fn read_block, void *ctx,
    void *scratch, struct apfs_boot_volume_info *out)
{
	const uint8_t *n = nx;
	uint8_t *p = scratch;
	struct apfs_probe_info probe;
	struct apfs_boot_volume_info result;
	struct apfs_boot_omap_value value;
	struct reader r;
	enum apfs_probe_result ps;
	enum apfs_boot_volume_status s;
	uint64_t tree, vomap;

	if (n == NULL || p == NULL || out == NULL || read_block == NULL ||
	    n == p || index >= 100)
		return APFS_BOOT_VOLUME_ARGUMENT;
	ps = apfs_probe(nx, length, extent, &probe);
	if (ps != APFS_PROBE_OK)
		return ps == APFS_PROBE_UNSUPPORTED_FEATURE ?
		    APFS_BOOT_VOLUME_UNSUPPORTED : APFS_BOOT_VOLUME_CORRUPT;
	if (probe.features != 0 || probe.readonly_compatible_features != 0)
		return APFS_BOOT_VOLUME_UNSUPPORTED;
	if ((get32(n + 24) != 1 && get32(n + 24) != 0x80000001U) ||
	    get32(n + 28) != 0 ||
	    get64(n + 16) == 0 || get32(n + 180) > 100 ||
	    index >= get32(n + 180))
		return APFS_BOOT_VOLUME_CORRUPT;
	result.volume_oid = get64(n + 184 + 8 * index);
	if (result.volume_oid == 0)
		return APFS_BOOT_VOLUME_NOT_FOUND;
	result.xid = get64(n + 16);
	result.block_size = probe.block_size;
	result.block_count = probe.block_count;
	r.read = read_block; r.ctx = ctx; r.xid = result.xid; r.bad_xid = 0;
	s = read_omap(&r, p, probe.block_size, probe.block_count,
	    get64(n + 160), &tree);
	if (s != APFS_BOOT_VOLUME_OK)
		return s;
	s = map_lookup(&r, p, probe.block_size, probe.block_count, tree,
	    result.volume_oid, &value);
	if (s != APFS_BOOT_VOLUME_OK)
		return s;
	result.volume_block = value.paddr;
	if (read_block(ctx, value.paddr, p, probe.block_size) != 0)
		return APFS_BOOT_VOLUME_IO;
	if (!valid_checksum(p, probe.block_size) ||
	    get64(p + 8) != result.volume_oid || get64(p + 16) != value.xid ||
	    get32(p + 24) != 13 || get32(p + 28) != 0 ||
	    get32(p + 32) != 0x42535041U || get32(p + 36) != index)
		return APFS_BOOT_VOLUME_CORRUPT;
	if (get64(p + 264) != 1 ||
	    (get64(p + 40) & ~UINT64_C(2)) != 0 || get64(p + 48) != 0 ||
	    (get64(p + 56) & ~UINT64_C(9)) != 0 || get32(p + 116) != 2)
		return APFS_BOOT_VOLUME_UNSUPPORTED;
	vomap = get64(p + 128);
	result.root_oid = get64(p + 136);
	if (result.root_oid == 0)
		return APFS_BOOT_VOLUME_CORRUPT;
	s = read_omap(&r, p, probe.block_size, probe.block_count, vomap,
	    &result.omap_root);
	if (s != APFS_BOOT_VOLUME_OK)
		return s;
	s = map_lookup(&r, p, probe.block_size, probe.block_count,
	    result.omap_root, result.root_oid, &value);
	if (s != APFS_BOOT_VOLUME_OK)
		return s;
	result.root_block = value.paddr;
	if (read_block(ctx, value.paddr, p, probe.block_size) != 0)
		return APFS_BOOT_VOLUME_IO;
	if (!valid_checksum(p, probe.block_size) ||
	    get64(p + 8) != result.root_oid || get64(p + 16) != value.xid ||
	    get32(p + 24) != 2 || get32(p + 28) != 14)
		return APFS_BOOT_VOLUME_CORRUPT;
	*out = result;
	return APFS_BOOT_VOLUME_OK;
}