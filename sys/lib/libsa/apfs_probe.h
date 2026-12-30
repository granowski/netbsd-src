/* Standalone, read-only APFS container superblock inspection. */
#ifndef _LIBSA_APFS_PROBE_H_
#define _LIBSA_APFS_PROBE_H_

#include <stddef.h>
#include <stdint.h>

enum apfs_probe_result {
	APFS_PROBE_OK = 0,
	APFS_PROBE_BAD_ARGUMENT,
	APFS_PROBE_TRUNCATED,
	APFS_PROBE_BAD_MAGIC,
	APFS_PROBE_BAD_BLOCK_SIZE,
	APFS_PROBE_BAD_CHECKSUM,
	APFS_PROBE_BAD_OBJECT,
	APFS_PROBE_BAD_GEOMETRY,
	APFS_PROBE_UNSUPPORTED_FEATURE
};

struct apfs_probe_info {
	uint32_t block_size;
	uint64_t block_count;
	uint64_t features;
	uint64_t readonly_compatible_features;
	uint64_t incompatible_features;
};

/*
 * Inspect a complete superblock starting at buffer[0].  The caller supplies
 * the available container extent in bytes, not the size of the buffer.
 * The output must not overlap the input; it is changed only on success.
 * A successful probe is not a promise
 * that a container, checkpoint, volume, or filesystem can be read or booted.
 * Unknown incompatible features are rejected; read-only compatible features
 * are reported but do not prevent this read-only inspection.
 */
enum apfs_probe_result apfs_probe(const void *, size_t, uint64_t,
    struct apfs_probe_info *);

#endif