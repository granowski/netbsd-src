/* Standalone APFS container superblock probe. */
#include "apfs_probe.h"

#define NX_MAGIC 0x4253584eU
#define NX_HEADER_SIZE 72U
#define NX_MIN_BLOCK_SIZE 4096U
#define NX_MAX_BLOCK_SIZE 65536U
/* Version 2 preserves the container header fields inspected here. */
#define NX_SUPPORTED_INCOMPAT UINT64_C(2)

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

static uint64_t
checksum(const uint8_t *p, uint32_t size)
{
	uint64_t sum1 = 0, sum2 = 0, c1, c2;
	uint32_t i;

	for (i = 8; i < size; i += 4) {
		sum1 = (sum1 + get32(p + i)) % UINT32_MAX;
		sum2 = (sum2 + sum1) % UINT32_MAX;
	}
	c1 = UINT32_MAX - ((sum1 + sum2) % UINT32_MAX);
	c2 = UINT32_MAX - ((sum1 + c1) % UINT32_MAX);
	return c1 | c2 << 32;
}

enum apfs_probe_result
apfs_probe(const void *buffer, size_t length, uint64_t extent,
    struct apfs_probe_info *out)
{
	const uint8_t *p = buffer;
	struct apfs_probe_info info;

	if (p == NULL || out == NULL)
		return APFS_PROBE_BAD_ARGUMENT;
	if (length < NX_HEADER_SIZE)
		return APFS_PROBE_TRUNCATED;
	if (get32(p + 32) != NX_MAGIC)
		return APFS_PROBE_BAD_MAGIC;
	info.block_size = get32(p + 36);
	if (info.block_size < NX_MIN_BLOCK_SIZE ||
	    info.block_size > NX_MAX_BLOCK_SIZE ||
	    (info.block_size & (info.block_size - 1)) != 0)
		return APFS_PROBE_BAD_BLOCK_SIZE;
	if (length < info.block_size)
		return APFS_PROBE_TRUNCATED;
	if (get64(p) != checksum(p, info.block_size))
		return APFS_PROBE_BAD_CHECKSUM;
	if ((get32(p + 24) & 0xffffU) != 1)
		return APFS_PROBE_BAD_OBJECT;
	info.block_count = get64(p + 40);
	if (info.block_count == 0 || info.block_count > extent / info.block_size)
		return APFS_PROBE_BAD_GEOMETRY;
	info.features = get64(p + 48);
	info.readonly_compatible_features = get64(p + 56);
	info.incompatible_features = get64(p + 64);
	if ((info.incompatible_features & ~NX_SUPPORTED_INCOMPAT) != 0)
		return APFS_PROBE_UNSUPPORTED_FEATURE;
	*out = info;
	return APFS_PROBE_OK;
}