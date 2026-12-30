/* Conservative standalone APFS checkpoint selector. */
#include "apfs_checkpoint.h"
#include "apfs_probe.h"

#include <string.h>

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
valid_checksum(const uint8_t *p, uint32_t size)
{
	uint64_t s1 = 0, s2 = 0, c1, c2;
	uint32_t i;

	for (i = 8; i < size; i += 4) {
		s1 = (s1 + get32(p + i)) % UINT32_MAX;
		s2 = (s2 + s1) % UINT32_MAX;
	}
	c1 = UINT32_MAX - ((s1 + s2) % UINT32_MAX);
	c2 = UINT32_MAX - ((s1 + c1) % UINT32_MAX);
	return get64(p) == (c1 | c2 << 32);
}

int
apfs_checkpoint_select(const void *block0, size_t length, uint64_t extent,
    apfs_checkpoint_read_fn read_block, void *ctx, void *work1, void *work2,
    size_t work_size, struct apfs_checkpoint_info *out)
{
	const uint8_t *base = block0;
	uint8_t *candidate = work1, *map = work2;
	struct apfs_probe_info info, ci;
	struct apfs_checkpoint_info selected = { 0, 0 };
	uint64_t desc_base, data_base, data_end, xid, addr, oid, ox, spaceman;
	uint32_t desc_count, data_count, i, index, len, count, j, type;
	int found = 0, valid, found_spaceman;

	if (base == NULL || read_block == NULL || candidate == NULL ||
	    map == NULL || out == NULL || candidate == map)
		return -1;
	if (apfs_probe(base, length, extent, &info) != APFS_PROBE_OK ||
	    work_size < info.block_size)
		return -1;
	desc_count = get32(base + 104);
	data_count = get32(base + 108);
	desc_base = get64(base + 112);
	data_base = get64(base + 120);
	if (desc_count < 2 || (desc_count & 0x80000000U) != 0 ||
	    data_count == 0 || (data_count & 0x80000000U) != 0 ||
	    desc_base == 0 || desc_base >= info.block_count ||
	    desc_count > info.block_count - desc_base || data_base == 0 ||
	    data_base >= info.block_count ||
	    data_count > info.block_count - data_base ||
	    (desc_base < data_base + data_count &&
	    data_base < desc_base + desc_count))
		return -1;
	data_end = data_base + data_count;
	for (i = 0; i < desc_count; i++) {
		if (read_block(ctx, desc_base + i, candidate, info.block_size) != 0)
			return -1;
		if ((get32(candidate + 24) & 0xffffU) != 1 ||
		    !valid_checksum(candidate, info.block_size))
			continue;
		xid = get64(candidate + 16);
		if (apfs_probe(candidate, info.block_size, extent, &ci) ==
		    APFS_PROBE_UNSUPPORTED_FEATURE)
			return -1;
		if (xid == 0 || apfs_probe(candidate, info.block_size, extent,
		    &ci) != APFS_PROBE_OK || ci.block_size != info.block_size ||
		    ci.block_count != info.block_count ||
		    memcmp(candidate + 72, base + 72, 16) != 0 ||
		    get32(candidate + 104) != desc_count ||
		    get32(candidate + 108) != data_count ||
		    get64(candidate + 112) != desc_base ||
		    get64(candidate + 120) != data_base)
			continue;
		index = get32(candidate + 136);
		len = get32(candidate + 140);
		spaceman = get64(candidate + 152);
		/* Only a single map followed by its superblock is supported. */
		if (len != 2)
			return -1;
		if (spaceman == 0 || index >= desc_count ||
		    ((uint64_t)index + 1) % desc_count != i)
			continue;
		if (read_block(ctx, desc_base + index, map, info.block_size) != 0)
			return -1;
		if (get32(map + 24) != 0x4000000cU || get32(map + 28) != 0 ||
		    get64(map + 8) != desc_base + index ||
		    get64(map + 16) != xid || !valid_checksum(map, info.block_size) ||
		    get32(map + 32) != 1)
			continue;
		count = get32(map + 36);
		if (count == 0 || count > (info.block_size - 40) / 40)
			continue;
		valid = 1;
		found_spaceman = 0;
		for (j = 0; j < count; j++) {
			const uint8_t *entry = map + 40 + j * 40;
			uint32_t k;

			type = get32(entry);
			oid = get64(entry + 24);
			addr = get64(entry + 32);
			if ((type & 0xc0000000U) != 0x80000000U ||
			    get32(entry + 8) != info.block_size ||
			    get32(entry + 12) != 0 || oid == 0 ||
			    addr < data_base || addr >= data_end) {
				valid = 0;
				break;
			}
			for (k = 0; k < j; k++) {
				const uint8_t *prev = map + 40 + k * 40;
				if (get64(prev + 32) == addr ||
				    (get64(prev + 24) == oid &&
				    get64(prev + 16) == get64(entry + 16)))
					valid = 0;
			}
			if (!valid)
				break;
			if (oid == spaceman && get64(entry + 16) == 0 &&
			    type == 0x80000005U)
				found_spaceman = 1;
			if (read_block(ctx, addr, candidate, info.block_size) != 0)
				return -1;
			ox = get64(candidate + 16);
			if (get64(candidate + 8) != oid || ox == 0 || ox > xid ||
			    get32(candidate + 24) != type ||
			    get32(candidate + 28) != get32(entry + 4) ||
			    !valid_checksum(candidate, info.block_size)) {
				valid = 0;
				break;
			}
		}
		if (valid && found_spaceman && (!found || xid > selected.xid)) {
			selected.block = desc_base + i;
			selected.xid = xid;
			found = 1;
		} else if (valid && found_spaceman && xid == selected.xid) {
			return -1;
		}
	}
	if (!found)
		return -1;
	*out = selected;
	return 0;
}