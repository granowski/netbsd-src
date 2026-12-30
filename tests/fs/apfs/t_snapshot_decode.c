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

static int
test_record_pair(void)
{
	uint64_t metadata_key = htole64(APFS_KEY(42, APFS_TYPE_SNAP_METADATA));
	uint64_t name_key_word = htole64(APFS_KEY(OBJ_ID_MASK, APFS_TYPE_SNAP_NAME));
	uint64_t name_value = htole64(42);
	uint8_t metadata_value[55] = {0}, name_key[15] = {0};
	struct apfs_snapshot_metadata result;

	metadata_value[48] = 5;
	memcpy(metadata_value + 50, "test", 5);
	memcpy(name_key, &name_key_word, sizeof(name_key_word));
	name_key[8] = 5;
	memcpy(name_key + 10, "test", 5);
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, sizeof(name_key),
	    &name_value, sizeof(name_value), &result) == 0);
	CHECK(result.xid == 42 && strcmp(result.name, "test") == 0);
	name_value = htole64(43);
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, sizeof(name_key),
	    &name_value, sizeof(name_value), &result) == EINVAL);
	name_value = htole64(42);
	name_key[10] = 'b';
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, sizeof(name_key),
	    &name_value, sizeof(name_value), &result) == EINVAL);
	name_key[10] = 't';
	name_key[8] = 4;
	name_key[13] = 0;
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, sizeof(name_key),
	    &name_value, sizeof(name_value), &result) == EINVAL);
	name_key[8] = 5;
	name_key[13] = 't';
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, 9,
	    &name_value, sizeof(name_value), &result) == EINVAL);
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, sizeof(name_key),
	    &name_value, sizeof(name_value), NULL) == EINVAL);
	metadata_value[44] = 1;
	CHECK(apfs_snapshot_record_pair_decode(&metadata_key, sizeof(metadata_key),
	    metadata_value, sizeof(metadata_value), name_key, sizeof(name_key),
	    &name_value, sizeof(name_value), &result) == EOPNOTSUPP);
	return 0;
}

static int
test_name_record(void)
{
	uint8_t key[15] = {0};
	uint64_t raw = htole64(APFS_KEY(OBJ_ID_MASK, APFS_TYPE_SNAP_NAME));
	uint64_t value = htole64(42);
	struct apfs_snapshot_name result;
	size_t i;

	memcpy(key, &raw, sizeof(raw));
	key[8] = 5;
	memcpy(key + 10, "test", 5);
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value,
	    sizeof(value), &result) == 0);
	CHECK(result.xid == 42 && result.name_len == 5 &&
	    strcmp(result.name, "test") == 0);
	for (i = 0; i < sizeof(key); i++)
		CHECK(apfs_snapshot_name_decode(key, i, &value,
		    sizeof(value), &result) == EINVAL);
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value, 7,
	    &result) == EINVAL);
	CHECK(apfs_snapshot_name_decode(NULL, sizeof(key), &value,
	    sizeof(value), &result) == EINVAL);
	raw = htole64(APFS_KEY(1, APFS_TYPE_SNAP_NAME));
	memcpy(key, &raw, sizeof(raw));
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value,
	    sizeof(value), &result) == EINVAL);
	raw = htole64(APFS_KEY(OBJ_ID_MASK, APFS_TYPE_SNAP_NAME));
	memcpy(key, &raw, sizeof(raw));
	key[11] = 0;
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value,
	    sizeof(value), &result) == EINVAL);
	key[11] = 'e';
	key[10] = 0xc0;
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value,
	    sizeof(value), &result) == EINVAL);
	key[10] = 't';
	key[14] = 'x';
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value,
	    sizeof(value), &result) == EINVAL);
	key[14] = 0;
	value = 0;
	CHECK(apfs_snapshot_name_decode(key, sizeof(key), &value,
	    sizeof(value), &result) == EINVAL);
	return 0;
}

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
	CHECK(test_name_record() == 0);
	CHECK(test_record_pair() == 0);
	return 0;
}