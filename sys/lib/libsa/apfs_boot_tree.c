/* Standalone APFS virtual filesystem tree exact lookup. */
#include "apfs_boot_tree.h"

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
checksum(const uint8_t *p, size_t size)
{
	uint64_t a = 0, b = 0, c, d;
	size_t i;

	for (i = 8; i < size; i += 4) {
		a = (a + get32(p + i)) % UINT32_MAX;
		b = (b + a) % UINT32_MAX;
	}
	c = UINT32_MAX - (a + b) % UINT32_MAX;
	d = UINT32_MAX - (a + c) % UINT32_MAX;
	return c | d << 32;
}

static enum apfs_boot_tree_status
tree_lookup(apfs_boot_omap_read_fn read_block, void *ctx,
    void *scratch, size_t size, uint64_t blocks, uint64_t omap_root,
    uint64_t root_oid, uint64_t xid, apfs_boot_tree_compare_fn cmp,
    void *cmp_ctx, const void *key, size_t key_size,
    struct apfs_boot_tree_result *out, int predecessor)
{
	uint8_t *p = scratch;
	uint64_t oid = root_oid, node_count = 0;
	int expected = -1;
	unsigned depth;

	if (!read_block || !p || !cmp || !key || !key_size || !out ||
	    !blocks || !omap_root || omap_root >= blocks || !root_oid ||
	    size < 4096 || size > 65536 || (size & (size - 1)) ||
	    key_size > size)
		return APFS_BOOT_TREE_ARGUMENT;
	for (depth = 0; depth < 16; depth++) {
		struct apfs_boot_omap_value map;
		enum apfs_boot_omap_status status;
		uint32_t n, table, len, base, end, i;
		uint32_t prev_key = 0, prev_len = 0, keypos, keylen;
		uint32_t valpos, vallen, chosen_key = 0, chosen_len = 0;
		uint32_t chosen_val = 0, chosen_vlen = 0;
		uint16_t flags, level;
		int found = 0, exact = 0;

		status = apfs_boot_omap_lookup(read_block, ctx, scratch, size,
		    blocks, omap_root, oid, xid, &map);
		if (status == APFS_BOOT_OMAP_NOT_FOUND)
			return APFS_BOOT_TREE_CORRUPT;
		if (status != APFS_BOOT_OMAP_OK)
			return (enum apfs_boot_tree_status)status;
		if (map.flags & 1)
			return APFS_BOOT_TREE_CORRUPT;
		if ((map.flags & 2) || map.size != size)
			return APFS_BOOT_TREE_UNSUPPORTED;
		if (read_block(ctx, map.paddr, p, size) != 0)
			return APFS_BOOT_TREE_IO;
		if (get64(p) != checksum(p, size) || get64(p + 8) != oid ||
		    get64(p + 16) > map.xid ||
		    get32(p + 24) != (depth ? 3U : 2U) || get32(p + 28) != 14)
			return APFS_BOOT_TREE_CORRUPT;
		flags = get16(p + 32);
		level = get16(p + 34);
		n = get32(p + 36);
		if (flags & ~3U)
			return APFS_BOOT_TREE_UNSUPPORTED;
		if (((flags & 1) != 0) != (depth == 0) ||
		    ((flags & 2) != 0) != (level == 0) || level >= 16 ||
		    (expected >= 0 && level != (unsigned)expected))
			return APFS_BOOT_TREE_CORRUPT;
		end = (uint32_t)size - (depth == 0 ? 40U : 0U);
		if (!depth) {
			uint32_t tree_flags = get32(p + end);
			if (tree_flags & ~0x42U)
				return APFS_BOOT_TREE_UNSUPPORTED;
			if (get32(p + end + 4) != size ||
			    get32(p + end + 8) || get32(p + end + 12))
				return APFS_BOOT_TREE_CORRUPT;
			node_count = get64(p + end + 32);
			if (!node_count || node_count > blocks || level + 1U > node_count)
				return APFS_BOOT_TREE_CORRUPT;
		}
		if (depth >= node_count)
			return APFS_BOOT_TREE_CORRUPT;
		table = 56U + get16(p + 40);
		len = get16(p + 42);
		if (table > end || len > end - table || n > len / 8)
			return APFS_BOOT_TREE_CORRUPT;
		base = table + len;
		for (i = 0; i < n; i++) {
			uint32_t ko = get16(p + table + i * 8);
			uint32_t vo = get16(p + table + i * 8 + 4);
			int order;
			keylen = get16(p + table + i * 8 + 2);
			vallen = get16(p + table + i * 8 + 6);
			if (ko == 0xffff || vo == 0xffff || !keylen ||
			    ko > end - base || keylen > end - base - ko ||
			    vo > end || vallen > vo || (level && vallen != 8))
				return APFS_BOOT_TREE_CORRUPT;
			keypos = base + ko;
			valpos = end - vo;
			if (valpos < keypos + keylen)
				return APFS_BOOT_TREE_CORRUPT;
			if (i && cmp(cmp_ctx, p + prev_key, prev_len,
			    p + keypos, keylen) >= 0)
				return APFS_BOOT_TREE_CORRUPT;
			prev_key = keypos; prev_len = keylen;
			order = cmp(cmp_ctx, p + keypos, keylen, key, key_size);
			if (order <= 0) {
				found = 1; exact = order == 0;
				chosen_key = keypos; chosen_len = keylen;
				chosen_val = valpos; chosen_vlen = vallen;
			}
		}
		if (!found || (!level && !exact && !predecessor))
			return APFS_BOOT_TREE_NOT_FOUND;
		if (!level) {
			struct apfs_boot_tree_result result;
			result.key = p + chosen_key; result.key_size = chosen_len;
			result.value = p + chosen_val; result.value_size = chosen_vlen;
			*out = result;
			return APFS_BOOT_TREE_OK;
		}
		oid = get64(p + chosen_val);
		if (!oid)
			return APFS_BOOT_TREE_CORRUPT;
		expected = level - 1;
	}
	return APFS_BOOT_TREE_CORRUPT;
}

enum apfs_boot_tree_status
apfs_boot_tree_lookup(apfs_boot_omap_read_fn read_block, void *ctx,
    void *scratch, size_t size, uint64_t blocks, uint64_t omap_root,
    uint64_t root_oid, uint64_t xid, apfs_boot_tree_compare_fn cmp,
    void *cmp_ctx, const void *key, size_t key_size,
    struct apfs_boot_tree_result *out)
{
	return tree_lookup(read_block, ctx, scratch, size, blocks, omap_root,
	    root_oid, xid, cmp, cmp_ctx, key, key_size, out, 0);
}

enum apfs_boot_tree_status
apfs_boot_tree_predecessor(apfs_boot_omap_read_fn read_block, void *ctx,
    void *scratch, size_t size, uint64_t blocks, uint64_t omap_root,
    uint64_t root_oid, uint64_t xid, apfs_boot_tree_compare_fn cmp,
    void *cmp_ctx, const void *key, size_t key_size,
    struct apfs_boot_tree_result *out)
{
	return tree_lookup(read_block, ctx, scratch, size, blocks, omap_root,
	    root_oid, xid, cmp, cmp_ctx, key, key_size, out, 1);
}