/*	$NetBSD$	*/
#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"
#include "snapshot_decode.inc"

#define CHECK(x) do { \
	if (!(x)) { \
		fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); \
		return 1; \
	} \
} while (0)

int
main(void)
{
	uint64_t key = htole64(APFS_KEY(42, APFS_TYPE_SNAP_METADATA));
	uint8_t value[55] = {0};
	uint64_t field = htole64(1234);
	struct apfs_snapshot_metadata result;
	size_t i;

	memcpy(value, &field, sizeof(field));
	value[48] = 5;
	memcpy(value + 50, "test", 5);
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == 0);
	CHECK(result.xid == 42 && result.extentref_tree_oid == 1234);
	CHECK(result.name_len == 5 && strcmp(result.name, "test") == 0);
	for (i = 0; i < sizeof(value); i++)
		CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value, i,
		    &result) == EINVAL);
	CHECK(apfs_snapshot_metadata_decode(&key, 7, value, sizeof(value),
	    &result) == EINVAL);
	value[44] = 1;
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == EOPNOTSUPP);
	value[44] = 0;
	value[51] = 0;
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == EINVAL);
	value[51] = 'e';
	value[54] = 'x';
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == EINVAL);
	value[54] = 0;
	value[50] = 0xc0;
	value[51] = 0xaf;
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == EINVAL);
	value[50] = 0xed;
	value[51] = 0xa0;
	value[52] = 0x80;
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == EINVAL);
	value[50] = 0xf0;
	value[51] = 0x9f;
	value[52] = 0x98;
	value[53] = 0x80;
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == 0);
	key = htole64(APFS_KEY(42, 2));
	CHECK(apfs_snapshot_metadata_decode(&key, sizeof(key), value,
	    sizeof(value), &result) == EINVAL);
	return 0;
}