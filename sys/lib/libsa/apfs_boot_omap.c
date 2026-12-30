/* Standalone, read-only APFS physical object-map B-tree search. */
#include "apfs_boot_omap.h"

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

static uint64_t
checksum(const uint8_t *p, size_t n)
{
	uint64_t a = 0, b = 0, c, d;
	size_t i;

	for (i = 8; i < n; i += 4) {
		a = (a + get32(p + i)) % UINT32_MAX;
		b = (b + a) % UINT32_MAX;
	}
	c = UINT32_MAX - (a + b) % UINT32_MAX;
	d = UINT32_MAX - (a + c) % UINT32_MAX;
	return c | d << 32;
}

struct key { uint64_t oid, xid; };

static int
compare(struct key a, struct key b)
{
	if (a.oid != b.oid)
		return a.oid < b.oid ? -1 : 1;
	return a.xid == b.xid ? 0 : (a.xid < b.xid ? -1 : 1);
}

enum apfs_boot_omap_status
apfs_boot_omap_lookup(apfs_boot_omap_read_fn read_block, void *ctx,
    void *scratch, size_t size, uint64_t blocks, uint64_t root,
    uint64_t oid, uint64_t xid, struct apfs_boot_omap_value *out)
{
	uint8_t *p = scratch;
	uint64_t addr = root, node_count = 0;
	struct key target = { oid, xid }, lower = { 0, 0 }, upper = { 0, 0 };
	int have_lower = 0, have_upper = 0, expected = -1;
	unsigned depth;

	if (read_block == NULL || p == NULL || out == NULL || blocks == 0 ||
	    root == 0 || root >= blocks || size < 4096 || size > 65536 ||
	    (size & (size - 1)) != 0)
		return APFS_BOOT_OMAP_ARGUMENT;
	for (depth = 0; depth < 16; depth++) {
		uint32_t n, i, table, len, end, base, vlen;
		uint16_t flags, level;
		struct key previous = { 0, 0 }, selected = { 0, 0 };
		struct key next = { 0, 0 };
		uint32_t selected_value = 0;
		int found = 0, have_next = 0;

		if (addr == 0 || addr >= blocks || addr > INT64_MAX)
			return APFS_BOOT_OMAP_CORRUPT;
		if (read_block(ctx, addr, p, size) != 0)
			return APFS_BOOT_OMAP_IO;
		if (get64(p) != checksum(p, size))
			return APFS_BOOT_OMAP_CORRUPT;
		flags = get16(p + 32);
		level = get16(p + 34);
		n = get32(p + 36);
		if ((flags & ~7U) != 0 || !(flags & 4))
			return APFS_BOOT_OMAP_UNSUPPORTED;
		if (((flags & 1) != 0) != (depth == 0) ||
		    ((flags & 2) != 0) != (level == 0) || level >= 16 ||
		    (expected >= 0 && level != (unsigned)expected) ||
		    get32(p + 24) != (0x40000000U | (depth ? 3U : 2U)) ||
		    get32(p + 28) != 11 || get64(p + 8) != addr)
			return APFS_BOOT_OMAP_CORRUPT;
		end = (uint32_t)size - (depth == 0 ? 40U : 0U);
		if (depth == 0) {
			uint32_t tf = get32(p + end);
			if ((tf & 0x10U) == 0 || (tf & ~0x52U) != 0 ||
			    get32(p + end + 8) != 16 || get32(p + end + 12) != 16)
				return APFS_BOOT_OMAP_UNSUPPORTED;
			node_count = get64(p + end + 32);
			if (get32(p + end + 4) != size || node_count == 0 ||
			    node_count > blocks || level + 1U > node_count)
				return APFS_BOOT_OMAP_CORRUPT;
		}
		if (depth >= node_count)
			return APFS_BOOT_OMAP_CORRUPT;
		table = 56U + get16(p + 40);
		len = get16(p + 42);
		if (table > end || len > end - table || n > len / 4)
			return APFS_BOOT_OMAP_CORRUPT;
		base = table + len;
		vlen = level ? 8 : 16;
		for (i = 0; i < n; i++) {
			uint32_t ko = get16(p + table + i * 4);
			uint32_t vo = get16(p + table + i * 4 + 2);
			struct key k;
			if (ko == 0xffff || vo == 0xffff || ko > end - base ||
			    16 > end - base - ko || vo < vlen || vo > end ||
			    end - vo < base + ko + 16)
				return APFS_BOOT_OMAP_CORRUPT;
			k.oid = get64(p + base + ko);
			k.xid = get64(p + base + ko + 8);
			if ((i && compare(previous, k) >= 0) ||
			    (have_lower && compare(k, lower) < 0) ||
			    (have_upper && compare(k, upper) >= 0))
				return APFS_BOOT_OMAP_CORRUPT;
			previous = k;
			if (compare(k, target) <= 0) {
				found = 1; selected = k;
				selected_value = end - vo;
			} else if (found && !have_next) {
				next = k; have_next = 1;
			}
		}
		if (!found)
			return APFS_BOOT_OMAP_NOT_FOUND;
		if (!level) {
			struct apfs_boot_omap_value value;
			if (selected.oid != oid)
				return APFS_BOOT_OMAP_NOT_FOUND;
			value.xid = selected.xid;
			value.flags = get32(p + selected_value);
			value.size = get32(p + selected_value + 4);
			value.paddr = get64(p + selected_value + 8);
			if (value.flags & ~3U)
				return APFS_BOOT_OMAP_UNSUPPORTED;
			if (!(value.flags & 1) && (value.size == 0 ||
			    value.paddr == 0 || value.paddr >= blocks ||
			    ((uint64_t)value.size + size - 1) / size > blocks - value.paddr))
				return APFS_BOOT_OMAP_CORRUPT;
			*out = value;
			return APFS_BOOT_OMAP_OK;
		}
		addr = get64(p + selected_value);
		lower = selected; have_lower = 1;
		if (have_next) { upper = next; have_upper = 1; }
		expected = level - 1;
	}
	return APFS_BOOT_OMAP_CORRUPT;
}