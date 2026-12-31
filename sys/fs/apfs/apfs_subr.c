/*	$NetBSD$	*/
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/endian.h>
#include <sys/buf.h>
#include <sys/kmem.h>
#include <sys/sha2.h>
#include <sys/dirent.h>
#include <sys/dkio.h>
#include <sys/file.h>
#include <fs/apfs/apfs.h>
#include <fs/apfs/apfs_unicode.h>

/* APFS_SNAPSHOT_DECODE_BEGIN */
static bool
apfs_snapshot_name_valid(const unsigned char *name, size_t len)
{
	size_t i = 0;
	uint32_t code, minimum;
	unsigned int n, j;

	while (i < len) {
		unsigned char c = name[i++];

		if (c < 0x80)
			continue;
		if (c >= 0xc2 && c <= 0xdf) {
			code = c & 0x1f;
			n = 1;
			minimum = 0x80;
		} else if (c >= 0xe0 && c <= 0xef) {
			code = c & 0x0f;
			n = 2;
			minimum = 0x800;
		} else if (c >= 0xf0 && c <= 0xf4) {
			code = c & 0x07;
			n = 3;
			minimum = 0x10000;
		} else {
			return false;
		}
		if (n > len - i)
			return false;
		for (j = 0; j < n; j++) {
			c = name[i++];
			if ((c & 0xc0) != 0x80)
				return false;
			code = (code << 6) | (c & 0x3f);
		}
		if (code < minimum || code > 0x10ffff ||
		    (code >= 0xd800 && code <= 0xdfff))
			return false;
	}
	return true;
}

int
apfs_snapshot_metadata_decode(const void *key, size_t key_len,
    const void *value, size_t value_len, struct apfs_snapshot_metadata *out)
{
	struct snap_value {
		uint64_t extentref_tree_oid, sblock_oid;
		uint64_t create_time, change_time, inum;
		uint32_t extentref_tree_type, flags;
		uint16_t name_len;
	} __attribute__((packed)) disk;
	struct apfs_snapshot_metadata result;
	uint64_t raw_key;
	const char *name;
	uint16_t name_len;

	if (key == NULL || value == NULL || out == NULL ||
	    key_len != sizeof(raw_key) || value_len < sizeof(disk))
		return EINVAL;
	memcpy(&raw_key, key, sizeof(raw_key));
	raw_key = le64toh(raw_key);
	if ((raw_key >> OBJ_TYPE_SHIFT) != APFS_TYPE_SNAP_METADATA ||
	    (raw_key & OBJ_ID_MASK) == 0)
		return EINVAL;
	memcpy(&disk, value, sizeof(disk));
	if (le32toh(disk.flags) != 0)
		return EOPNOTSUPP;
	name_len = le16toh(disk.name_len);
	if (name_len < 2 || name_len > value_len - sizeof(disk))
		return EINVAL;
	name = (const char *)value + sizeof(disk);
	if (name[name_len - 1] != '\0' ||
	    memchr(name, '\0', name_len - 1) != NULL ||
	    !apfs_snapshot_name_valid((const unsigned char *)name, name_len - 1))
		return EINVAL;
	result.xid = raw_key & OBJ_ID_MASK;
	result.extentref_tree_oid = le64toh(disk.extentref_tree_oid);
	result.sblock_oid = le64toh(disk.sblock_oid);
	result.create_time = le64toh(disk.create_time);
	result.change_time = le64toh(disk.change_time);
	result.inum = le64toh(disk.inum);
	result.extentref_tree_type = le32toh(disk.extentref_tree_type);
	result.name = name;
	result.name_len = name_len;
	*out = result;
	return 0;
}

int
apfs_snapshot_name_decode(const void *key, size_t key_len,
    const void *value, size_t value_len, struct apfs_snapshot_name *out)
{
	struct apfs_snapshot_name result;
	uint64_t raw_key, xid;
	uint16_t name_len;
	const char *name;

	if (key == NULL || value == NULL || out == NULL ||
	    key_len < sizeof(raw_key) + sizeof(name_len) ||
	    value_len != sizeof(xid))
		return EINVAL;
	memcpy(&raw_key, key, sizeof(raw_key));
	raw_key = le64toh(raw_key);
	if (raw_key != APFS_KEY(OBJ_ID_MASK, APFS_TYPE_SNAP_NAME))
		return EINVAL;
	memcpy(&name_len, (const char *)key + sizeof(raw_key), sizeof(name_len));
	name_len = le16toh(name_len);
	if (name_len < 2 || name_len > key_len - sizeof(raw_key) - sizeof(name_len))
		return EINVAL;
	name = (const char *)key + sizeof(raw_key) + sizeof(name_len);
	if (name[name_len - 1] != '\0' ||
	    memchr(name, '\0', name_len - 1) != NULL ||
	    !apfs_snapshot_name_valid((const unsigned char *)name, name_len - 1))
		return EINVAL;
	memcpy(&xid, value, sizeof(xid));
	result.xid = le64toh(xid);
	if (result.xid == 0)
		return EINVAL;
	result.name = name;
	result.name_len = name_len;
	*out = result;
	return 0;
}

int
apfs_snapshot_record_pair_decode(const void *metadata_key, size_t metadata_key_len,
    const void *metadata_value, size_t metadata_value_len, const void *name_key,
    size_t name_key_len, const void *name_value, size_t name_value_len,
    struct apfs_snapshot_metadata *out)
{
	struct apfs_snapshot_metadata metadata;
	struct apfs_snapshot_name name;
	int error;

	if (out == NULL)
		return EINVAL;
	error = apfs_snapshot_metadata_decode(metadata_key, metadata_key_len,
	    metadata_value, metadata_value_len, &metadata);
	if (error != 0)
		return error;
	error = apfs_snapshot_name_decode(name_key, name_key_len, name_value,
	    name_value_len, &name);
	if (error != 0)
		return error;
	if (metadata.xid != name.xid || metadata.name_len != name.name_len ||
	    memcmp(metadata.name, name.name, name.name_len) != 0)
		return EINVAL;
	*out = metadata;
	return 0;
}
/* APFS_SNAPSHOT_DECODE_END */

int
apfs_hash_data(struct apfsmount *amp, const void *data, size_t len,
    uint8_t digest[BTREE_NODE_HASH_SIZE_MAX])
{
	uint8_t full_digest[SHA512_DIGEST_LENGTH];
	SHA256_CTX sha256;
	SHA384_CTX sha384;
	SHA512_CTX sha512;

	memset(digest, 0, BTREE_NODE_HASH_SIZE_MAX);
	switch (amp->am_hash_type) {
	case APFS_HASH_SHA256:
		SHA256_Init(&sha256);
		SHA256_Update(&sha256, data, len);
		SHA256_Final(digest, &sha256);
		explicit_memset(&sha256, 0, sizeof(sha256));
		return 0;
	case APFS_HASH_SHA512_256:
		/* SHA-512/256 uses the SHA-512 compression function with its own IV. */
		SHA512_Init(&sha512);
		sha512.state[0] = UINT64_C(0x22312194fc2bf72c);
		sha512.state[1] = UINT64_C(0x9f555fa3c84c64c2);
		sha512.state[2] = UINT64_C(0x2393b86b6f53b151);
		sha512.state[3] = UINT64_C(0x963877195940eabd);
		sha512.state[4] = UINT64_C(0x96283ee2a88effe3);
		sha512.state[5] = UINT64_C(0xbe5e1e2553863992);
		sha512.state[6] = UINT64_C(0x2b0199fc2c85b8aa);
		sha512.state[7] = UINT64_C(0x0eb72ddc81c52ca2);
		SHA512_Update(&sha512, data, len);
		SHA512_Final(full_digest, &sha512);
		memcpy(digest, full_digest, SHA256_DIGEST_LENGTH);
		explicit_memset(&sha512, 0, sizeof(sha512));
		explicit_memset(full_digest, 0, sizeof(full_digest));
		return 0;
	case APFS_HASH_SHA384:
		SHA384_Init(&sha384);
		SHA384_Update(&sha384, data, len);
		SHA384_Final(digest, &sha384);
		explicit_memset(&sha384, 0, sizeof(sha384));
		return 0;
	case APFS_HASH_SHA512:
		SHA512_Init(&sha512);
		SHA512_Update(&sha512, data, len);
		SHA512_Final(digest, &sha512);
		explicit_memset(&sha512, 0, sizeof(sha512));
		return 0;
	default:
		explicit_memset(full_digest, 0, sizeof(full_digest));
		return EOPNOTSUPP;
	}
}

/* Fletcher 64 checksum implementation for APFS */
uint64_t
apfs_fletcher64(const void *buf, size_t len)
{
    const uint32_t *data = buf;
    uint64_t sum1 = 0, sum2 = 0, c1, c2;
    size_t count = len / 4;

    /* Skip the first 8 bytes (checksum itself) */
    data += 2;
    count -= 2;

    for (size_t i = 0; i < count; i++) {
        sum1 += le32toh(data[i]);
        sum2 += sum1;
    }

    /* APFS stores the complemented Fletcher residues, not the raw sums. */
    c1 = UINT32_MAX - ((sum1 + sum2) % UINT32_MAX);
    c2 = UINT32_MAX - ((sum1 + c1) % UINT32_MAX);

    return (c2 << 32) | c1;
}

int
apfs_bread(struct apfsmount *amp, apfs_paddr_t paddr, struct buf **bpp)
{
	uint64_t sectors_per_block, blkno;

	if (paddr < 0 || amp->am_block_size < DEV_BSIZE ||
	    amp->am_block_size % DEV_BSIZE != 0)
		return EINVAL;

	sectors_per_block = amp->am_block_size / DEV_BSIZE;
	if ((uint64_t)paddr > (uint64_t)INT64_MAX / sectors_per_block)
		return EOVERFLOW;
	blkno = (uint64_t)paddr * sectors_per_block + amp->am_part_sectors;

	int error = bread(amp->am_devvp, (daddr_t)blkno, amp->am_block_size,
	    0, bpp);
	if (error != 0)
		printf("apfs_bread: paddr=%lld blkno=%lld error=%d\n",
		    (long long)paddr, (long long)blkno, error);
	return error;
}

int
apfs_getblk(struct apfsmount *amp, apfs_paddr_t paddr, struct buf **bpp)
{
	uint64_t sectors_per_block, blkno;
	struct buf *bp;

	if (paddr < 0 || amp == NULL || amp->am_block_size < DEV_BSIZE ||
	    amp->am_block_size % DEV_BSIZE != 0 || bpp == NULL)
		return EINVAL;

	sectors_per_block = amp->am_block_size / DEV_BSIZE;
	if ((uint64_t)paddr > (uint64_t)INT64_MAX / sectors_per_block)
		return EOVERFLOW;
	blkno = (uint64_t)paddr * sectors_per_block + amp->am_part_sectors;

	APFS_TRACE("getblk wait paddr=%lld blkno=%lld\n", (long long)paddr,
	    (long long)blkno);
	bp = getblk(amp->am_devvp, (daddr_t)blkno, amp->am_block_size, 0, 0);
	if (bp == NULL) {
		printf("apfs_getblk: paddr=%lld blkno=%lld failed\n",
		    (long long)paddr, (long long)blkno);
		return ENOMEM;
	}

	*bpp = bp;
	return 0;
}

int
apfs_bwrite(struct apfsmount *amp, apfs_paddr_t paddr, struct buf *bp)
{
	uint64_t sectors_per_block, blkno;

	if (paddr < 0 || amp == NULL || amp->am_block_size < DEV_BSIZE ||
	    amp->am_block_size % DEV_BSIZE != 0 || bp == NULL)
		return EINVAL;

	sectors_per_block = amp->am_block_size / DEV_BSIZE;
	if ((uint64_t)paddr > (uint64_t)INT64_MAX / sectors_per_block)
		return EOVERFLOW;
	blkno = (uint64_t)paddr * sectors_per_block + amp->am_part_sectors;

	bp->b_blkno = (daddr_t)blkno;
	bp->b_bcount = amp->am_block_size;
	APFS_TRACE("bwrite begin paddr=%lld blkno=%lld\n", (long long)paddr,
	    (long long)blkno);
	int error = bwrite(bp);
	if (error != 0)
		printf("apfs_bwrite: paddr=%lld blkno=%lld error=%d\n",
		    (long long)paddr, (long long)blkno, error);
	return error;
}

int
apfs_bwrite_cow(apfs_tx_t *tx, apfs_paddr_t paddr, struct buf *bp)
{
	if (tx == NULL || tx->tx_amp == NULL || tx->tx_state != APFS_TX_STATE_ACTIVE)
		return EINVAL;

	return apfs_bwrite(tx->tx_amp, paddr, bp);
}

int
apfs_cache_flush(struct apfsmount *amp)
{
	int error, force = 0;

	if (amp == NULL || amp->am_devvp == NULL)
		return EINVAL;

	error = VOP_IOCTL(amp->am_devvp, DIOCCACHESYNC, &force, FWRITE,
	    curlwp->l_cred);
	if (error != 0)
		printf("apfs_cache_flush: DIOCCACHESYNC error=%d\n", error);
	return error;
}

void
apfs_obj_init(void *object, oid_t oid, uint64_t xid, uint32_t type,
    uint32_t subtype)
{
	obj_phys_t *obj = (obj_phys_t *)object;

	if (obj == NULL)
		return;

	memset(obj->o_cksum, 0, sizeof(obj->o_cksum));
	obj->o_oid = htole64(oid);
	obj->o_xid = htole64(xid);
	obj->o_type = htole32(type);
	obj->o_subtype = htole32(subtype);
}

void
apfs_obj_set_cksum(struct apfsmount *amp, void *obj)
{
	obj_phys_t *o = (obj_phys_t *)obj;
	uint64_t cksum, le_cksum;

	if (amp == NULL || o == NULL)
		return;

	memset(o->o_cksum, 0, sizeof(o->o_cksum));
	cksum = apfs_fletcher64(obj, amp->am_block_size);
	le_cksum = htole64(cksum);
	memcpy(o->o_cksum, &le_cksum, sizeof(o->o_cksum));
}

bool
apfs_checksum_valid(struct apfsmount *amp, const void *object)
{
	const obj_phys_t *o = object;
	uint64_t stored;

	memcpy(&stored, o->o_cksum, sizeof(stored));
	return apfs_fletcher64(object, amp->am_block_size) == le64toh(stored);
}

static bool
apfs_checkpoint_maps_valid(struct apfsmount *amp, const nx_superblock_t *nx,
    uint32_t desc_blocks, uint32_t desc_slot, uint64_t xid, bool *degraded)
{
	struct buf *bp;
	checkpoint_map_phys_t *map;
	uint64_t desc_base, block_count;
	uint32_t desc_index, desc_len;
	uint32_t i, count, capacity;
	bool found_map = false, found_last = false;

	*degraded = false;

	desc_base = le64toh(nx->nx_xp_desc_base);
	block_count = le64toh(nx->nx_block_count);
	desc_index = le32toh(nx->nx_xp_desc_index);
	desc_len = le32toh(nx->nx_xp_desc_len);
	if (desc_index >= desc_blocks || desc_slot >= desc_blocks ||
	    desc_len == 0 ||
	    desc_len > desc_blocks || desc_base >= block_count ||
	    desc_base > INT64_MAX || block_count > INT64_MAX ||
	    desc_blocks > block_count - desc_base) {
		printf("apfs_checkpoint: XID 0x%llx invalid descriptor ring "
		    "(base %llu blocks %u index %u length %u slot %u, "
		    "container blocks %llu)\n",
		    (unsigned long long)xid, (unsigned long long)desc_base,
		    desc_blocks, desc_index, desc_len, desc_slot,
		    (unsigned long long)block_count);
		return false;
	}
	if (((uint64_t)desc_index + desc_len - 1) % desc_blocks !=
	    desc_slot) {
		printf("apfs_checkpoint: XID 0x%llx descriptor slot mismatch "
		    "(index %u length %u slot %u, expected %llu)\n",
		    (unsigned long long)xid, desc_index, desc_len, desc_slot,
		    (unsigned long long)(((uint64_t)desc_index + desc_len - 1) %
		    desc_blocks));
		return false;
	}

	capacity = (amp->am_block_size - sizeof(*map)) /
	    sizeof(checkpoint_mapping_t);
	for (i = 0; i < desc_len; i++) {
		uint32_t index = ((uint64_t)desc_index + i) % desc_blocks;
		apfs_paddr_t paddr = (apfs_paddr_t)(desc_base + index);
		uint32_t flags;
		int error = apfs_bread(amp, paddr, &bp);

		if (error != 0) {
			printf("apfs_checkpoint: XID 0x%llx cannot read "
			    "descriptor block %llu: error %d\n",
			    (unsigned long long)xid, (unsigned long long)paddr,
			    error);
			return false;
		}
		map = (checkpoint_map_phys_t *)bp->b_data;
		if ((le32toh(map->cpm_o.o_type) & OBJECT_TYPE_MASK) !=
		    OBJ_CHECKPOINT_MAP ||
		    le64toh(map->cpm_o.o_xid) != xid) {
			if ((le32toh(map->cpm_o.o_type) & OBJECT_TYPE_MASK) ==
			    OBJ_CHECKPOINT_MAP) {
				printf("apfs_checkpoint: descriptor block %llu has "
				    "checkpoint-map XID 0x%llx, expected 0x%llx\n",
				    (unsigned long long)paddr,
				    (unsigned long long)le64toh(map->cpm_o.o_xid),
				    (unsigned long long)xid);
			}
			brelse(bp, 0);
			continue;
		}
		if (le64toh(map->cpm_o.o_oid) != (uint64_t)paddr) {
			printf("apfs_checkpoint: XID 0x%llx checkpoint-map at "
			    "%llu has OID 0x%llx, expected 0x%llx\n",
			    (unsigned long long)xid, (unsigned long long)paddr,
			    (unsigned long long)le64toh(map->cpm_o.o_oid),
			    (unsigned long long)paddr);
			brelse(bp, 0);
			return false;
		}
		if (!apfs_checksum_valid(amp, map)) {
			printf("apfs_checkpoint: XID 0x%llx checkpoint-map at "
			    "%llu has invalid checksum\n",
			    (unsigned long long)xid, (unsigned long long)paddr);
			brelse(bp, 0);
			return false;
		}

		count = le32toh(map->cpm_count);
		flags = le32toh(map->cpm_flags);
		if (count > capacity) {
			printf("apfs_checkpoint: XID 0x%llx checkpoint-map at "
			    "%llu has invalid entry count %u (capacity %u)\n",
			    (unsigned long long)xid, (unsigned long long)paddr,
			    count, capacity);
			brelse(bp, 0);
			return false;
		}
		printf("apfs_checkpoint: XID 0x%llx checkpoint-map at %llu "
		    "has %u entries, flags 0x%x\n",
		    (unsigned long long)xid, (unsigned long long)paddr, count,
		    flags);
		for (uint32_t j = 0; j < count; j++) {
			checkpoint_mapping_t *entry = &map->cpm_map[j];
			uint32_t size = le32toh(entry->cpm_size);
			uint64_t oid = le64toh(entry->cpm_oid);
			uint64_t mapping_paddr = le64toh(
			    (uint64_t)entry->cpm_paddr);
			uint32_t storage = le32toh(entry->cpm_type) &
			    OBJ_STORAGE_MASK;
			uint64_t blocks;
			bool valid_storage = storage == OBJ_EPHEMERAL ||
			    storage == OBJ_PHYSICAL;

			if (oid == 0 || size == 0 || !valid_storage ||
			    mapping_paddr >= block_count) {
				printf("apfs_checkpoint: XID 0x%llx map block %llu "
				    "entry %u invalid (type 0x%x oid 0x%llx "
				    "size %u paddr %llu, container blocks %llu)\n",
				    (unsigned long long)xid,
				    (unsigned long long)paddr, j,
				    le32toh(entry->cpm_type),
				    (unsigned long long)oid, size,
				    (unsigned long long)mapping_paddr,
				    (unsigned long long)block_count);
				brelse(bp, 0);
				return false;
			}
			blocks = howmany(size, amp->am_block_size);
			if (blocks > block_count - mapping_paddr) {
				printf("apfs_checkpoint: XID 0x%llx map block %llu "
				    "entry %u extends past container "
				    "(size %u paddr %llu blocks %llu, "
				    "container blocks %llu)\n",
				    (unsigned long long)xid,
				    (unsigned long long)paddr, j, size,
				    (unsigned long long)mapping_paddr,
				    (unsigned long long)blocks,
				    (unsigned long long)block_count);
				brelse(bp, 0);
				return false;
			}

			/* Verify that mapped ephemeral object is present and valid */
			struct buf *mbp;
			int merror = apfs_bread(amp, (apfs_paddr_t)mapping_paddr, &mbp);
			if (merror != 0) {
				printf("apfs_checkpoint: warning: XID 0x%llx ephemeral "
				    "block %llu unreadable: error %d\n",
				    (unsigned long long)xid,
				    (unsigned long long)mapping_paddr, merror);
				*degraded = true;
				continue;
			}
			const obj_phys_t *obj = (const obj_phys_t *)mbp->b_data;
			if (le64toh(obj->o_oid) != oid || le64toh(obj->o_xid) > xid ||
			    le64toh(obj->o_xid) == 0 ||
			    (le32toh(obj->o_type) & OBJ_STORAGE_MASK) != storage ||
			    !apfs_checksum_valid(amp, obj)) {
				printf("apfs_checkpoint: warning: XID 0x%llx ephemeral block %llu "
				    "missing or invalid (oid 0x%llx xid 0x%llx type 0x%x, expected oid 0x%llx xid <= 0x%llx)\n",
				    (unsigned long long)xid,
				    (unsigned long long)mapping_paddr,
				    (unsigned long long)le64toh(obj->o_oid),
				    (unsigned long long)le64toh(obj->o_xid),
				    le32toh(obj->o_type),
				    (unsigned long long)oid, (unsigned long long)xid);
				*degraded = true;
				brelse(mbp, 0);
				continue;
			}
			brelse(mbp, 0);
		}
		found_map = true;
		found_last |= (flags & CHECKPOINT_MAP_LAST) != 0;
		brelse(bp, 0);
	}

	if (!found_map || !found_last) {
		printf("apfs_checkpoint: XID 0x%llx missing checkpoint map "
		    "(found map %u, found last %u)\n",
		    (unsigned long long)xid, found_map, found_last);
		return false;
	}
	return true;
}

int
apfs_select_checkpoint(struct apfsmount *amp)
{
	struct buf *bp;
	nx_superblock_t base, candidate, selected;
	uint64_t desc_base, block_count, selected_xid = 0;
	uint32_t desc_blocks;
	bool found = false;
	bool selected_degraded = false;
	int error;

	base = amp->am_nx;
	desc_base = le64toh(base.nx_xp_desc_base);
	block_count = le64toh(base.nx_block_count);
	desc_blocks = le32toh(base.nx_xp_desc_blocks);
	printf("apfs_checkpoint: scanning descriptor ring base %llu "
	    "blocks %u (next xid 0x%llx)\n",
	    (unsigned long long)desc_base, desc_blocks,
	    (unsigned long long)le64toh(base.nx_next_xid));
	if (desc_blocks == 0 || desc_base > INT64_MAX ||
	    block_count > INT64_MAX || desc_base >= block_count ||
	    desc_blocks > block_count - desc_base) {
		printf("apfs_checkpoint: invalid descriptor ring in block-zero "
		    "superblock (base %llu blocks %u, container blocks %llu)\n",
		    (unsigned long long)desc_base, desc_blocks,
		    (unsigned long long)block_count);
		return EINVAL;
	}

	for (uint32_t i = 0; i < desc_blocks; i++) {
		uint64_t xid;
		uint32_t type;
		bool checksum_valid;
		bool candidate_degraded;

		error = apfs_bread(amp, (apfs_paddr_t)(desc_base + i), &bp);
		if (error != 0) {
			printf("apfs_checkpoint: cannot read descriptor slot %u "
			    "(block %llu): error %d\n", i,
			    (unsigned long long)(desc_base + i), error);
			continue;
		}
		memcpy(&candidate, bp->b_data, sizeof(candidate));
		type = le32toh(candidate.nx_o.o_type) & OBJECT_TYPE_MASK;
		xid = le64toh(candidate.nx_o.o_xid);
		if (type != OBJ_CONTAINER_SUPERBLOCK) {
			if (xid > selected_xid) {
				printf("apfs_checkpoint: skipping descriptor slot %u "
				    "(block %llu): object type 0x%x XID 0x%llx, "
				    "not a container superblock\n",
				    i, (unsigned long long)(desc_base + i),
				    type, (unsigned long long)xid);
			}
			brelse(bp, 0);
			continue;
		}
		if (xid <= selected_xid) {
			brelse(bp, 0);
			continue;
		}
		if (le32toh(candidate.nx_magic) != NX_MAGIC) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: magic 0x%x, expected 0x%x\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid,
			    le32toh(candidate.nx_magic), NX_MAGIC);
			brelse(bp, 0);
			continue;
		}
		if (le32toh(candidate.nx_block_size) != amp->am_block_size) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: block size %u, expected %u\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid,
			    le32toh(candidate.nx_block_size), amp->am_block_size);
			brelse(bp, 0);
			continue;
		}
		checksum_valid = apfs_checksum_valid(amp, bp->b_data);
		if (!checksum_valid) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: invalid checksum\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid);
			brelse(bp, 0);
			continue;
		}
		brelse(bp, 0);

		if (le32toh(candidate.nx_max_file_systems) >
		    NX_MAX_FILE_SYSTEMS) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: filesystem limit %u exceeds %u\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid,
			    le32toh(candidate.nx_max_file_systems),
			    NX_MAX_FILE_SYSTEMS);
			continue;
		}
		if (le64toh(candidate.nx_block_count) != block_count) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: block count %llu, expected %llu\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid,
			    (unsigned long long)le64toh(candidate.nx_block_count),
			    (unsigned long long)block_count);
			continue;
		}
		if (le64toh(candidate.nx_xp_desc_base) != desc_base) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: descriptor base %llu, expected %llu\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid,
			    (unsigned long long)le64toh(candidate.nx_xp_desc_base),
			    (unsigned long long)desc_base);
			continue;
		}
		if (le32toh(candidate.nx_xp_desc_blocks) != desc_blocks) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: descriptor blocks %u, expected %u\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid,
			    le32toh(candidate.nx_xp_desc_blocks), desc_blocks);
			continue;
		}
		if (!apfs_checkpoint_maps_valid(amp, &candidate, desc_blocks, i,
		    xid, &candidate_degraded)) {
			printf("apfs_checkpoint: rejecting candidate at block "
			    "%llu XID 0x%llx: checkpoint maps invalid\n",
			    (unsigned long long)(desc_base + i),
			    (unsigned long long)xid);
			continue;
		}

		selected = candidate;
		selected_xid = xid;
		selected_degraded = candidate_degraded;
		found = true;
		printf("apfs_checkpoint: accepted candidate at block %llu "
		    "XID 0x%llx%s\n", (unsigned long long)(desc_base + i),
		    (unsigned long long)xid,
		    candidate_degraded ? " (degraded: missing ephemeral objects)" : "");
	}

	if (!found)
		return EINVAL;

	amp->am_nx = selected;
	amp->am_desc_blocks = desc_blocks;
	amp->am_checkpoint_xid = selected_xid;
	amp->am_checkpoint_degraded = selected_degraded;
	return 0;
}

int
apfs_checkpoint_lookup(struct apfsmount *amp, oid_t oid, oid_t fs_oid,
    apfs_paddr_t *paddrp)
{
	struct buf *bp;
	checkpoint_map_phys_t *map;
	uint64_t desc_base, block_count;
	uint32_t desc_index, desc_len, capacity;

	desc_base = le64toh(amp->am_nx.nx_xp_desc_base);
	block_count = le64toh(amp->am_nx.nx_block_count);
	desc_index = le32toh(amp->am_nx.nx_xp_desc_index);
	desc_len = le32toh(amp->am_nx.nx_xp_desc_len);
	if (amp->am_desc_blocks == 0 || desc_index >= amp->am_desc_blocks ||
	    desc_len > amp->am_desc_blocks || desc_base >= block_count ||
	    amp->am_desc_blocks > block_count - desc_base)
		return EINVAL;

	capacity = (amp->am_block_size - sizeof(*map)) /
	    sizeof(checkpoint_mapping_t);
	for (uint32_t i = 0; i < desc_len; i++) {
		uint32_t index = ((uint64_t)desc_index + i) %
		    amp->am_desc_blocks;
		int error = apfs_bread(amp,
		    (apfs_paddr_t)(desc_base + index), &bp);
		if (error != 0)
			return error;
		map = (checkpoint_map_phys_t *)bp->b_data;
		if ((le32toh(map->cpm_o.o_type) & OBJECT_TYPE_MASK) !=
		    OBJ_CHECKPOINT_MAP ||
		    le64toh(map->cpm_o.o_xid) != amp->am_checkpoint_xid) {
			brelse(bp, 0);
			continue;
		}
		if (!apfs_checksum_valid(amp, map)) {
			brelse(bp, 0);
			return EINVAL;
		}
		uint32_t count = le32toh(map->cpm_count);
		if (count > capacity) {
			brelse(bp, 0);
			return EINVAL;
		}
		for (uint32_t j = 0; j < count; j++) {
			checkpoint_mapping_t *entry = &map->cpm_map[j];
			if (le64toh(entry->cpm_oid) == oid &&
			    le64toh(entry->cpm_fs_oid) == fs_oid) {
				*paddrp = (apfs_paddr_t)le64toh(
				    (uint64_t)entry->cpm_paddr);
				brelse(bp, 0);
				return 0;
			}
		}
		brelse(bp, 0);
	}
	return ENOENT;
}

static bool
apfs_spaceman_paddr_valid(struct apfsmount *amp, uint64_t paddr)
{
	uint64_t block_count = le64toh(amp->am_nx.nx_block_count);

	return paddr != 0 && paddr < block_count && paddr <= INT64_MAX;
}

bool
apfs_range_valid(struct apfsmount *amp, uint64_t start, uint64_t len)
{
	uint64_t block_count = le64toh(amp->am_nx.nx_block_count);

	if (len == 0)
		return true;
	if (start > INT64_MAX || len > INT64_MAX)
		return false;
	if (start + len < start || start + len > block_count)
		return false;
	return true;
}

bool
apfs_range_overlaps(uint64_t s1, uint64_t l1, uint64_t s2, uint64_t l2)
{
	if (l1 == 0 || l2 == 0)
		return false;
	return s1 < (s2 + l2) && s2 < (s1 + l1);
}

int
apfs_exclusion_add(struct apfsmount *amp, apfs_exclusion_table_t *table,
    uint64_t start, uint64_t len, const char *desc)
{
	if (len == 0)
		return 0;

	if (!apfs_range_valid(amp, start, len)) {
		printf("apfs_spaceman: invalid exclusion range for %s "
		    "(start %llu, len %llu, container blocks %llu)\n",
		    desc, (unsigned long long)start, (unsigned long long)len,
		    (unsigned long long)le64toh(amp->am_nx.nx_block_count));
		return EINVAL;
	}

	for (uint32_t i = 0; i < table->aet_count; i++) {
		if (apfs_range_overlaps(start, len,
		    table->aet_ranges[i].ar_start,
		    table->aet_ranges[i].ar_len)) {
			printf("apfs_spaceman: exclusion range overlap: %s "
			    "(%llu..%llu) overlaps with range %u (%llu..%llu)\n",
			    desc, (unsigned long long)start,
			    (unsigned long long)(start + len - 1), i,
			    (unsigned long long)table->aet_ranges[i].ar_start,
			    (unsigned long long)(table->aet_ranges[i].ar_start +
			    table->aet_ranges[i].ar_len - 1));
			return EINVAL;
		}
	}

	if (table->aet_count >= APFS_EXCLUSION_MAX_RANGES) {
		printf("apfs_spaceman: exclusion table full\n");
		return EINVAL;
	}

	table->aet_ranges[table->aet_count].ar_start = start;
	table->aet_ranges[table->aet_count].ar_len = len;
	table->aet_count++;
	return 0;
}

int
apfs_build_container_exclusions(struct apfsmount *amp,
    apfs_exclusion_table_t *table)
{
	int error;

	memset(table, 0, sizeof(*table));

	/* Block 0: Container Superblock */
	error = apfs_exclusion_add(amp, table, 0, 1, "container superblock");
	if (error != 0)
		return error;

	/* Checkpoint Descriptor Ring */
	error = apfs_exclusion_add(amp, table,
	    (uint64_t)le64toh((uint64_t)amp->am_nx.nx_xp_desc_base),
	    (uint64_t)le32toh(amp->am_nx.nx_xp_desc_blocks),
	    "checkpoint descriptor ring");
	if (error != 0)
		return error;

	/* Checkpoint Data Ring */
	error = apfs_exclusion_add(amp, table,
	    (uint64_t)le64toh((uint64_t)amp->am_nx.nx_xp_data_base),
	    (uint64_t)le32toh(amp->am_nx.nx_xp_data_blocks),
	    "checkpoint data ring");
	if (error != 0)
		return error;

	/* Blocked out prange (if specified) */
	if (le64toh(amp->am_nx.nx_blocked_out_prange.pr_block_count) > 0) {
		error = apfs_exclusion_add(amp, table,
		    (uint64_t)le64toh((uint64_t)amp->am_nx.nx_blocked_out_prange.pr_start_paddr),
		    le64toh(amp->am_nx.nx_blocked_out_prange.pr_block_count),
		    "blocked out prange");
		if (error != 0)
			return error;
	}

	return 0;
}

bool
apfs_spaceman_candidate_safe(struct apfsmount *amp,
    const apfs_exclusion_table_t *table, uint64_t paddr)
{
	if (!apfs_spaceman_paddr_valid(amp, paddr))
		return false;

	if (table != NULL) {
		for (uint32_t i = 0; i < table->aet_count; i++) {
			uint64_t start = table->aet_ranges[i].ar_start;
			uint64_t len = table->aet_ranges[i].ar_len;
			if (paddr >= start && paddr < start + len)
				return false;
		}
	}

	return true;
}

int
apfs_resv_init(struct apfsmount *amp)
{
	mutex_init(&amp->am_resv_pool.rp_lock, MUTEX_DEFAULT, IPL_NONE);
	amp->am_resv_pool.rp_total_reserved = 0;
	amp->am_resv_pool.rp_last_chunk = 0;
	amp->am_resv_pool.rp_last_bit = 0;
	LIST_INIT(&amp->am_resv_pool.rp_entries);
	return 0;
}

void
apfs_resv_destroy(struct apfsmount *amp)
{
	apfs_resv_entry_t *entry, *tmp;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	entry = LIST_FIRST(&amp->am_resv_pool.rp_entries);
	while (entry != NULL) {
		tmp = LIST_NEXT(entry, re_link);
		LIST_REMOVE(entry, re_link);
		kmem_free(entry, sizeof(*entry));
		entry = tmp;
	}
	amp->am_resv_pool.rp_total_reserved = 0;
	mutex_exit(&amp->am_resv_pool.rp_lock);
	mutex_destroy(&amp->am_resv_pool.rp_lock);
	apfs_free_spill_destroy(amp);
}

static bool
apfs_resv_is_reserved_locked(struct apfsmount *amp, uint64_t paddr, uint64_t count)
{
	apfs_resv_entry_t *entry;

	if (count == 0)
		return false;

	LIST_FOREACH(entry, &amp->am_resv_pool.rp_entries, re_link) {
		if (apfs_range_overlaps(paddr, count,
		    entry->re_paddr, entry->re_block_count)) {
			return true;
		}
	}
	return false;
}

bool
apfs_resv_is_reserved(struct apfsmount *amp, uint64_t paddr, uint64_t count)
{
	bool reserved;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	reserved = apfs_resv_is_reserved_locked(amp, paddr, count);
	mutex_exit(&amp->am_resv_pool.rp_lock);

	return reserved;
}

int
apfs_resv_alloc(struct apfsmount *amp, apfs_resv_tx_t *tx, uint64_t count,
    apfs_paddr_t *paddrp)
{
	struct buf *smbp = NULL, *cibp = NULL, *bp = NULL;
	spaceman_phys_t *sm;
	spaceman_device_t *dev;
	apfs_exclusion_table_t excl_table;
	uint64_t block_count, chunk_count, ip_block_count;
	uint32_t blocks_per_chunk, chunks_per_cib, cib_count, addr_offset;
	uint32_t ip_bm_block_count;
	apfs_paddr_t spaceman_paddr, ip_base, ip_bm_base;
	const apfs_paddr_t *cib_addrs;
	int error, scan_error = 0;

	if (count == 0 || paddrp == NULL || count > INT64_MAX ||
	    (tx != NULL && tx->rt_tx_id == 0))
		return EINVAL;

	*paddrp = 0;

	if (le64toh(amp->am_nx.nx_spaceman_oid) == 0)
		return EINVAL;

	error = apfs_build_container_exclusions(amp, &excl_table);
	if (error != 0)
		return error;

	error = apfs_checkpoint_lookup(amp,
	    le64toh(amp->am_nx.nx_spaceman_oid), 0, &spaceman_paddr);
	if (error != 0)
		return error;

	if (!apfs_spaceman_paddr_valid(amp, spaceman_paddr))
		return EINVAL;

	APFS_TRACE("resv_alloc xid=0x%llx read spaceman paddr=%lld\n",
	    (unsigned long long)(tx != NULL ? tx->rt_tx_id : 0),
	    (long long)spaceman_paddr);
	error = apfs_bread(amp, spaceman_paddr, &smbp);
	APFS_TRACE("resv_alloc spaceman bread paddr=%lld error=%d\n",
	    (long long)spaceman_paddr, error);
	if (error != 0)
		return error;

	sm = (spaceman_phys_t *)smbp->b_data;
	if (!apfs_checksum_valid(amp, sm) ||
	    le64toh(sm->o.o_oid) != le64toh(amp->am_nx.nx_spaceman_oid) ||
	    le64toh(sm->o.o_xid) > amp->am_checkpoint_xid ||
	    (le32toh(sm->o.o_type) & OBJECT_TYPE_MASK) != OBJ_SPACEMAN) {
		brelse(smbp, 0);
		return EINVAL;
	}

	blocks_per_chunk = le32toh(sm->sm_blocks_per_chunk);
	chunks_per_cib = le32toh(sm->sm_chunks_per_cib);
	dev = &sm->sm_dev[0];
	block_count = le64toh(dev->sm_block_count);
	chunk_count = le64toh(dev->sm_chunk_count);
	cib_count = le32toh(dev->sm_cib_count);
	addr_offset = le32toh(dev->sm_addr_offset);

	if (blocks_per_chunk == 0 || chunks_per_cib == 0 ||
	    chunk_count == 0 || cib_count == 0 ||
	    addr_offset < sizeof(*sm) || addr_offset > amp->am_block_size ||
	    cib_count > (amp->am_block_size - addr_offset) / sizeof(apfs_paddr_t)) {
		brelse(smbp, 0);
		return EINVAL;
	}

	ip_block_count = le64toh(sm->sm_ip_block_count);
	ip_bm_block_count = le32toh(sm->sm_ip_bm_block_count);
	ip_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_base);
	ip_bm_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_bm_base);

	if (ip_block_count > 0 &&
	    apfs_range_valid(amp, (uint64_t)ip_base, ip_block_count)) {
		(void)apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_base,
		    ip_block_count, "internal pool data");
	}
	if (ip_bm_block_count > 0 &&
	    apfs_range_valid(amp, (uint64_t)ip_bm_base, (uint64_t)ip_bm_block_count)) {
		(void)apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_bm_base,
		    (uint64_t)ip_bm_block_count, "internal pool bitmap");
	}

	cib_addrs = (const apfs_paddr_t *)((const uint8_t *)sm + addr_offset);

	APFS_TRACE("resv_alloc wait rp_lock xid=0x%llx\n",
	    (unsigned long long)(tx != NULL ? tx->rt_tx_id : 0));
	mutex_enter(&amp->am_resv_pool.rp_lock);
	APFS_TRACE("resv_alloc acquired rp_lock xid=0x%llx\n",
	    (unsigned long long)(tx != NULL ? tx->rt_tx_id : 0));

	uint64_t start_chunk = amp->am_resv_pool.rp_last_chunk % chunk_count;
	uint32_t start_bit = amp->am_resv_pool.rp_last_bit;
	bool found = false;
	uint64_t found_paddr = 0;

	for (uint64_t c_offset = 0; c_offset < chunk_count && !found; c_offset++) {
		uint64_t chunk_idx = (start_chunk + c_offset) % chunk_count;
		uint32_t cib_idx = chunk_idx / chunks_per_cib;
		uint32_t chunk_in_cib = chunk_idx % chunks_per_cib;

		if (cib_idx >= cib_count)
			continue;

		apfs_paddr_t cib_paddr = (apfs_paddr_t)le64toh((uint64_t)cib_addrs[cib_idx]);
		if (!apfs_spaceman_paddr_valid(amp, (uint64_t)cib_paddr))
			continue;

		APFS_TRACE("resv_alloc read CIB chunk=%llu paddr=%lld\n",
		    (unsigned long long)chunk_idx, (long long)cib_paddr);
		error = apfs_bread(amp, cib_paddr, &cibp);
		APFS_TRACE("resv_alloc CIB bread paddr=%lld error=%d\n",
		    (long long)cib_paddr, error);
		if (error != 0) {
			printf("apfs_resv_alloc: CIB chunk %llu block %lld: error %d\n",
			    (unsigned long long)chunk_idx, (long long)cib_paddr, error);
			if (scan_error == 0)
				scan_error = error;
			continue;
		}

		chunk_info_block_phys_t *cib = (chunk_info_block_phys_t *)cibp->b_data;
		if (!apfs_checksum_valid(amp, cib) ||
		    (le32toh(cib->cib_o.o_type) & OBJECT_TYPE_MASK) != OBJ_SPACEMAN_CIB) {
			brelse(cibp, 0);
			cibp = NULL;
			continue;
		}

		chunk_info_phys_t *chunk = &cib->cib_chunk_info[chunk_in_cib];
		uint32_t ci_free_count = le32toh(chunk->ci_free_count);
		apfs_paddr_t bitmap_paddr = (apfs_paddr_t)le64toh((uint64_t)chunk->ci_bitmap_addr);
		uint64_t chunk_start = (uint64_t)chunk_idx * blocks_per_chunk;
		uint32_t expected_blocks = (chunk_start + blocks_per_chunk > block_count) ?
		    (uint32_t)(block_count - chunk_start) : blocks_per_chunk;

		if (ci_free_count < count || bitmap_paddr == 0 ||
		    !apfs_spaceman_paddr_valid(amp, (uint64_t)bitmap_paddr)) {
			brelse(cibp, 0);
			cibp = NULL;
			continue;
		}

		APFS_TRACE("resv_alloc read bitmap chunk=%llu paddr=%lld\n",
		    (unsigned long long)chunk_idx, (long long)bitmap_paddr);
		error = apfs_bread(amp, bitmap_paddr, &bp);
		APFS_TRACE("resv_alloc bitmap bread paddr=%lld error=%d\n",
		    (long long)bitmap_paddr, error);
		if (error != 0) {
			printf("apfs_resv_alloc: bitmap chunk %llu block %lld: error %d\n",
			    (unsigned long long)chunk_idx, (long long)bitmap_paddr, error);
			if (scan_error == 0)
				scan_error = error;
			brelse(cibp, 0);
			cibp = NULL;
			continue;
		}

		const uint8_t *bitmap = (const uint8_t *)bp->b_data;
		uint32_t bit_start = (c_offset == 0) ? start_bit : 0;
		if (bit_start >= expected_blocks)
			bit_start = 0;

		/* Scan from bit_start to end of chunk */
		for (uint32_t bit = bit_start; bit + count <= expected_blocks; bit++) {
			bool run_ok = true;
			for (uint64_t k = 0; k < count; k++) {
				uint32_t b = bit + (uint32_t)k;
				uint64_t blk = chunk_start + b;

				/* Clear bit (0 = free) */
				if ((bitmap[b >> 3] & (1U << (b & 7))) != 0) {
					run_ok = false;
					bit = b;
					break;
				}
				if (!apfs_spaceman_candidate_safe(amp, &excl_table, blk)) {
					run_ok = false;
					break;
				}
				if (apfs_resv_is_reserved_locked(amp, blk, 1)) {
					run_ok = false;
					break;
				}
			}

			if (run_ok) {
				found_paddr = chunk_start + bit;
				amp->am_resv_pool.rp_last_chunk = chunk_idx;
				amp->am_resv_pool.rp_last_bit = bit + (uint32_t)count;
				found = true;
				break;
			}
		}

		/* If not found on start_chunk, check [0, bit_start) */
		if (!found && c_offset == 0 && bit_start > 0) {
			for (uint32_t bit = 0; bit + count <= bit_start && bit + count <= expected_blocks; bit++) {
				bool run_ok = true;
				for (uint64_t k = 0; k < count; k++) {
					uint32_t b = bit + (uint32_t)k;
					uint64_t blk = chunk_start + b;

					if ((bitmap[b >> 3] & (1U << (b & 7))) != 0) {
						run_ok = false;
						bit = b;
						break;
					}
					if (!apfs_spaceman_candidate_safe(amp, &excl_table, blk)) {
						run_ok = false;
						break;
					}
					if (apfs_resv_is_reserved_locked(amp, blk, 1)) {
						run_ok = false;
						break;
					}
				}

				if (run_ok) {
					found_paddr = chunk_start + bit;
					amp->am_resv_pool.rp_last_chunk = chunk_idx;
					amp->am_resv_pool.rp_last_bit = bit + (uint32_t)count;
					found = true;
					break;
				}
			}
		}

		brelse(bp, 0);
		bp = NULL;
		brelse(cibp, 0);
		cibp = NULL;
	}

	brelse(smbp, 0);
	smbp = NULL;

	if (!found) {
		APFS_TRACE("resv_alloc no block found; release rp_lock\n");
		mutex_exit(&amp->am_resv_pool.rp_lock);
		return scan_error != 0 ? scan_error : ENOSPC;
	}

	/* Allocate global reservation entry */
	apfs_resv_entry_t *pool_entry = kmem_zalloc(sizeof(*pool_entry), KM_SLEEP);
	pool_entry->re_paddr = found_paddr;
	pool_entry->re_block_count = count;
	pool_entry->re_tx_id = (tx != NULL) ? tx->rt_tx_id : 0;
	LIST_INSERT_HEAD(&amp->am_resv_pool.rp_entries, pool_entry, re_link);
	amp->am_resv_pool.rp_total_reserved += count;

	/* If a transaction context was provided, track it in the tx handle */
	if (tx != NULL) {
		apfs_resv_entry_t *tx_entry = kmem_zalloc(sizeof(*tx_entry), KM_SLEEP);
		tx_entry->re_paddr = found_paddr;
		tx_entry->re_block_count = count;
		tx_entry->re_tx_id = tx->rt_tx_id;
		LIST_INSERT_HEAD(&tx->rt_entries, tx_entry, re_link);
		tx->rt_count += count;
	}

	mutex_exit(&amp->am_resv_pool.rp_lock);

	*paddrp = (apfs_paddr_t)found_paddr;
	APFS_TRACE("resv_alloc success paddr=%llu count=%llu\n",
	    (unsigned long long)found_paddr, (unsigned long long)count);
	return 0;
}

/*
 * Drop the pool reservations that belong to one transaction reservation.
 * Match owner and range so another transaction's reservation is not released.
 * The caller holds rp_lock.
 */
static void
apfs_resv_pool_release(struct apfsmount *amp, const apfs_resv_entry_t *tx_entry)
{
	apfs_resv_entry_t *p_entry, *p_tmp;

	for (p_entry = LIST_FIRST(&amp->am_resv_pool.rp_entries);
	    p_entry != NULL; p_entry = p_tmp) {
		p_tmp = LIST_NEXT(p_entry, re_link);
		if (p_entry->re_tx_id != tx_entry->re_tx_id ||
		    p_entry->re_paddr < tx_entry->re_paddr ||
		    p_entry->re_block_count > tx_entry->re_block_count ||
		    p_entry->re_paddr - tx_entry->re_paddr >
		    tx_entry->re_block_count - p_entry->re_block_count)
			continue;
		LIST_REMOVE(p_entry, re_link);
		if (amp->am_resv_pool.rp_total_reserved >= p_entry->re_block_count)
			amp->am_resv_pool.rp_total_reserved -= p_entry->re_block_count;
		else
			amp->am_resv_pool.rp_total_reserved = 0;
		kmem_free(p_entry, sizeof(*p_entry));
	}
}

void
apfs_resv_abort(struct apfsmount *amp, apfs_resv_tx_t *tx)
{
	apfs_resv_entry_t *tx_entry, *tx_tmp;

	if (tx == NULL)
		return;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	tx_entry = LIST_FIRST(&tx->rt_entries);
	while (tx_entry != NULL) {
		tx_tmp = LIST_NEXT(tx_entry, re_link);
		apfs_resv_pool_release(amp, tx_entry);
		LIST_REMOVE(tx_entry, re_link);
		kmem_free(tx_entry, sizeof(*tx_entry));
		tx_entry = tx_tmp;
	}
	tx->rt_count = 0;
	mutex_exit(&amp->am_resv_pool.rp_lock);
}

int
apfs_resv_free(struct apfsmount *amp, apfs_paddr_t paddr, uint64_t count)
{
	apfs_resv_entry_t *entry, *tmp;
	int error = ENOENT;

	if (count == 0 || paddr < 0 ||
	    !apfs_range_valid(amp, (uint64_t)paddr, count))
		return EINVAL;

	mutex_enter(&amp->am_resv_pool.rp_lock);
	/* Transaction entries are staged at commit; they cannot be trimmed here. */
	LIST_FOREACH(entry, &amp->am_resv_pool.rp_entries, re_link) {
		if (entry->re_tx_id != 0 &&
		    apfs_range_overlaps(entry->re_paddr, entry->re_block_count,
		    (uint64_t)paddr, count)) {
			mutex_exit(&amp->am_resv_pool.rp_lock);
			return EBUSY;
		}
	}
	entry = LIST_FIRST(&amp->am_resv_pool.rp_entries);
	while (entry != NULL) {
		tmp = LIST_NEXT(entry, re_link);
		if (entry->re_paddr == (uint64_t)paddr &&
		    entry->re_block_count == count) {
			LIST_REMOVE(entry, re_link);
			if (amp->am_resv_pool.rp_total_reserved >= count)
				amp->am_resv_pool.rp_total_reserved -= count;
			else
				amp->am_resv_pool.rp_total_reserved = 0;
			kmem_free(entry, sizeof(*entry));
			error = 0;
			break;
		} else if (entry->re_paddr == (uint64_t)paddr && entry->re_block_count > count) {
			entry->re_paddr += count;
			entry->re_block_count -= count;
			if (amp->am_resv_pool.rp_total_reserved >= count)
				amp->am_resv_pool.rp_total_reserved -= count;
			else
				amp->am_resv_pool.rp_total_reserved = 0;
			error = 0;
			break;
		}
		entry = tmp;
	}
	mutex_exit(&amp->am_resv_pool.rp_lock);
	return error;
}

int
apfs_validate_spaceman(struct apfsmount *amp)
{
	struct buf *smbp, *cibp;
	spaceman_phys_t *sm;
	spaceman_device_t *dev;
	apfs_exclusion_table_t excl_table;
	uint64_t block_count, chunk_count, expected_cib_count;
	uint64_t total_free = 0;
	uint64_t first_clear_free = 0, first_set_free = 0;
	uint64_t first_clear_bitmap = 0, first_set_bitmap = 0;
	uint64_t first_clear_chunk = 0, first_set_chunk = 0;
	uint64_t ip_block_count, fs_reserve_block_count, fs_reserve_alloc_count;
	uint64_t active_fq_entries = 0;
	uint32_t first_clear_bit = 0, first_set_bit = 0;
	uint32_t blocks_per_chunk, chunks_per_cib, cib_count, addr_offset;
	uint32_t struct_size, ip_bm_block_count;
	apfs_paddr_t ip_bm_base, ip_base;
	int free_bit_value = -1;
	bool have_clear_candidate = false, have_set_candidate = false;
	bool have_bitmap = false, have_unmapped_chunk = false;
	apfs_paddr_t spaceman_paddr;
	int error;

	amp->am_spaceman_write_safe = false;
	amp->am_fq_oldest_xid = 0;

	if (le64toh(amp->am_nx.nx_spaceman_oid) == 0)
		return EINVAL;
	error = apfs_checkpoint_lookup(amp,
	    le64toh(amp->am_nx.nx_spaceman_oid), 0, &spaceman_paddr);
	if (error != 0) {
		printf("apfs_spaceman: checkpoint lookup for OID 0x%llx "
		    "failed: error %d\n",
		    (unsigned long long)le64toh(amp->am_nx.nx_spaceman_oid),
		    error);
		return error;
	}
	if (!apfs_spaceman_paddr_valid(amp, spaceman_paddr)) {
		printf("apfs_spaceman: OID 0x%llx maps outside the container "
		    "(block %lld)\n",
		    (unsigned long long)le64toh(amp->am_nx.nx_spaceman_oid),
		    (long long)spaceman_paddr);
		return EINVAL;
	}
	error = apfs_bread(amp, spaceman_paddr, &smbp);
	if (error != 0) {
		printf("apfs_spaceman: cannot read object at block %lld: "
		    "error %d\n", (long long)spaceman_paddr, error);
		return error;
	}

	sm = (spaceman_phys_t *)smbp->b_data;
	if (!apfs_checksum_valid(amp, sm) ||
	    le64toh(sm->o.o_oid) !=
	    le64toh(amp->am_nx.nx_spaceman_oid) ||
	    le64toh(sm->o.o_xid) > amp->am_checkpoint_xid ||
	    (le32toh(sm->o.o_type) & OBJECT_TYPE_MASK) != OBJ_SPACEMAN) {
		printf("apfs_spaceman: invalid object header at block %lld "
		    "(oid 0x%llx xid 0x%llx type 0x%x)\n",
		    (long long)spaceman_paddr,
		    (unsigned long long)le64toh(sm->o.o_oid),
		    (unsigned long long)le64toh(sm->o.o_xid),
		    le32toh(sm->o.o_type));
		brelse(smbp, 0);
		return EINVAL;
	}

	blocks_per_chunk = le32toh(sm->sm_blocks_per_chunk);
	chunks_per_cib = le32toh(sm->sm_chunks_per_cib);
	struct_size = le32toh(sm->sm_struct_size);
	dev = &sm->sm_dev[0];
	block_count = le64toh(dev->sm_block_count);
	chunk_count = le64toh(dev->sm_chunk_count);
	cib_count = le32toh(dev->sm_cib_count);
	addr_offset = le32toh(dev->sm_addr_offset);

	if (le32toh(sm->sm_block_size) != amp->am_block_size ||
	    blocks_per_chunk == 0 || chunks_per_cib == 0 ||
	    struct_size > amp->am_block_size ||
	    block_count != le64toh(amp->am_nx.nx_block_count) ||
	    chunk_count == 0 || cib_count == 0) {
		printf("apfs_spaceman: invalid geometry (block size %u/%u, "
		    "blocks %llu/%llu, chunks %llu, blocks/chunk %u, "
		    "chunks/CIB %u, CIBs %u, structure size %u)\n",
		    le32toh(sm->sm_block_size), amp->am_block_size,
		    (unsigned long long)block_count,
		    (unsigned long long)le64toh(amp->am_nx.nx_block_count),
		    (unsigned long long)chunk_count, blocks_per_chunk,
		    chunks_per_cib, cib_count, struct_size);
		brelse(smbp, 0);
		return EINVAL;
	}
	if (le32toh(dev->sm_cab_count) != 0 ||
	    le64toh(sm->sm_dev[1].sm_block_count) != 0 ||
	    le64toh(sm->sm_dev[1].sm_chunk_count) != 0 ||
	    le32toh(sm->sm_dev[1].sm_cib_count) != 0 ||
	    le32toh(sm->sm_dev[1].sm_cab_count) != 0) {
		printf("apfs_spaceman: CAB or secondary-device layout is not "
		    "supported by this validator\n");
		brelse(smbp, 0);
		return EOPNOTSUPP;
	}
	if (blocks_per_chunk > amp->am_block_size * 8U ||
	    chunks_per_cib >
	    (amp->am_block_size - sizeof(chunk_info_block_phys_t)) /
	    sizeof(chunk_info_phys_t) ||
	    addr_offset < sizeof(*sm) || addr_offset > amp->am_block_size ||
	    cib_count > (amp->am_block_size - addr_offset) / sizeof(uint64_t)) {
		printf("apfs_spaceman: invalid bitmap/CIB layout "
		    "(blocks/chunk %u, chunks/CIB %u, address offset %u, "
		    "CIB count %u, structure size %u)\n",
		    blocks_per_chunk, chunks_per_cib, addr_offset, cib_count,
		    struct_size);
		brelse(smbp, 0);
		return EINVAL;
	}
	expected_cib_count = chunk_count / chunks_per_cib +
	    (chunk_count % chunks_per_cib != 0);
	if (chunk_count != block_count / blocks_per_chunk +
	    (block_count % blocks_per_chunk != 0) ||
	    expected_cib_count != cib_count) {
		printf("apfs_spaceman: chunk geometry mismatch "
		    "(expected chunks %llu, CIBs %llu, found chunks %llu, "
		    "CIBs %u)\n",
		    (unsigned long long)(block_count / blocks_per_chunk +
		    (block_count % blocks_per_chunk != 0)),
		    (unsigned long long)expected_cib_count,
		    (unsigned long long)chunk_count, cib_count);
		brelse(smbp, 0);
		return EINVAL;
	}

	error = apfs_build_container_exclusions(amp, &excl_table);
	if (error != 0) {
		brelse(smbp, 0);
		return error;
	}

	ip_block_count = le64toh(sm->sm_ip_block_count);
	ip_bm_block_count = le32toh(sm->sm_ip_bm_block_count);
	ip_bm_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_bm_base);
	ip_base = (apfs_paddr_t)le64toh((uint64_t)sm->sm_ip_base);
	fs_reserve_block_count = le64toh(sm->sm_fs_reserve_block_count);
	fs_reserve_alloc_count = le64toh(sm->sm_fs_reserve_alloc_count);

	if (ip_block_count > 0) {
		if (ip_base <= 0 || !apfs_range_valid(amp, (uint64_t)ip_base, ip_block_count)) {
			printf("apfs_spaceman: invalid internal pool range (base %lld, count %llu)\n",
			    (long long)ip_base, (unsigned long long)ip_block_count);
			brelse(smbp, 0);
			return EINVAL;
		}
		error = apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_base,
		    ip_block_count, "internal pool data");
		if (error != 0) {
			brelse(smbp, 0);
			return error;
		}
	}
	if (ip_bm_block_count > 0) {
		if (ip_bm_base <= 0 || !apfs_range_valid(amp, (uint64_t)ip_bm_base, (uint64_t)ip_bm_block_count)) {
			printf("apfs_spaceman: invalid internal pool bitmap range (base %lld, count %u)\n",
			    (long long)ip_bm_base, ip_bm_block_count);
			brelse(smbp, 0);
			return EINVAL;
		}
		error = apfs_exclusion_add(amp, &excl_table, (uint64_t)ip_bm_base,
		    (uint64_t)ip_bm_block_count, "internal pool bitmap");
		if (error != 0) {
			brelse(smbp, 0);
			return error;
		}
	}
	if (fs_reserve_alloc_count > fs_reserve_block_count) {
		printf("apfs_spaceman: invalid fs reserve (alloc %llu > count %llu)\n",
		    (unsigned long long)fs_reserve_alloc_count,
		    (unsigned long long)fs_reserve_block_count);
		brelse(smbp, 0);
		return EINVAL;
	}

	for (int q = 0; q < 3; q++) {
		uint64_t sfq_count = le64toh(sm->sm_fq[q].sfq_count);
		oid_t sfq_tree_oid = le64toh(sm->sm_fq[q].sfq_tree_oid);
		xid_t sfq_oldest_xid = le64toh(sm->sm_fq[q].sfq_oldest_xid);

		if (sfq_count > 0) {
			active_fq_entries += sfq_count;
			/*
			 * Slot 0 is the internal-pool queue. Its blocks are
			 * never allocated by this driver, so it does not hold
			 * back reuse of checkpoint ring slots.
			 */
			if (q != 0 && (amp->am_fq_oldest_xid == 0 ||
			    sfq_oldest_xid < amp->am_fq_oldest_xid))
				amp->am_fq_oldest_xid = sfq_oldest_xid;
			if (sfq_tree_oid == 0 || sfq_oldest_xid > amp->am_checkpoint_xid) {
				printf("apfs_spaceman: invalid active free queue %d "
				    "(count %llu, tree OID 0x%llx, oldest xid 0x%llx)\n",
				    q, (unsigned long long)sfq_count,
				    (unsigned long long)sfq_tree_oid,
				    (unsigned long long)sfq_oldest_xid);
				brelse(smbp, 0);
				return EINVAL;
			}
		} else if (sfq_tree_oid != 0 && sfq_oldest_xid > amp->am_checkpoint_xid) {
			printf("apfs_spaceman: invalid free queue %d xid "
			    "(oldest xid 0x%llx > checkpoint xid 0x%llx)\n",
			    q, (unsigned long long)sfq_oldest_xid,
			    (unsigned long long)amp->am_checkpoint_xid);
			brelse(smbp, 0);
			return EINVAL;
		}
	}

	printf("apfs_spaceman: oid 0x%llx block size %u blocks %llu "
	    "chunks %llu blocks/chunk %u CIBs %u chunks/CIB %u\n",
	    (unsigned long long)le64toh(amp->am_nx.nx_spaceman_oid),
	    le32toh(sm->sm_block_size), (unsigned long long)block_count,
	    (unsigned long long)chunk_count, blocks_per_chunk, cib_count,
	    chunks_per_cib);

	for (uint32_t i = 0; i < cib_count; i++) {
		uint64_t cib_paddr_le;
		uint64_t cib_paddr;
		uint64_t first_chunk = (uint64_t)i * chunks_per_cib;
		uint64_t remaining_chunks = chunk_count - first_chunk;
		uint32_t expected_chunks = (uint32_t)MIN(
		    remaining_chunks, chunks_per_cib);
		chunk_info_block_phys_t *cib;

		memcpy(&cib_paddr_le, (uint8_t *)sm + addr_offset +
		    (size_t)i * sizeof(cib_paddr_le), sizeof(cib_paddr_le));
		cib_paddr = le64toh(cib_paddr_le);
		if (!apfs_spaceman_paddr_valid(amp, cib_paddr)) {
			printf("apfs_spaceman: CIB %u has invalid block address "
			    "%llu\n", i, (unsigned long long)cib_paddr);
			brelse(smbp, 0);
			return EINVAL;
		}
		error = apfs_bread(amp, (apfs_paddr_t)cib_paddr, &cibp);
		if (error != 0) {
			printf("apfs_spaceman: cannot read CIB %u at block %llu: "
			    "error %d\n", i, (unsigned long long)cib_paddr,
			    error);
			brelse(smbp, 0);
			return error;
		}
		cib = (chunk_info_block_phys_t *)cibp->b_data;
		if (!apfs_checksum_valid(amp, cib) ||
		    le64toh(cib->cib_o.o_oid) != cib_paddr ||
		    le64toh(cib->cib_o.o_xid) > amp->am_checkpoint_xid ||
		    (le32toh(cib->cib_o.o_type) & OBJECT_TYPE_MASK) !=
		    OBJ_SPACEMAN_CIB ||
		    le32toh(cib->cib_index) != i ||
		    le32toh(cib->cib_chunk_info_count) != expected_chunks) {
			printf("apfs_spaceman: invalid CIB %u at block %llu "
			    "(oid 0x%llx xid 0x%llx type 0x%x index %u "
			    "chunks %u, expected %u)\n",
			    i, (unsigned long long)cib_paddr,
			    (unsigned long long)le64toh(cib->cib_o.o_oid),
			    (unsigned long long)le64toh(cib->cib_o.o_xid),
			    le32toh(cib->cib_o.o_type),
			    le32toh(cib->cib_index),
			    le32toh(cib->cib_chunk_info_count),
			    expected_chunks);
			brelse(cibp, 0);
			brelse(smbp, 0);
			return EINVAL;
		}

		for (uint32_t j = 0; j < expected_chunks; j++) {
			chunk_info_phys_t ci;
			uint64_t chunk_index = first_chunk + j;
			uint64_t chunk_start = chunk_index * blocks_per_chunk;
			uint64_t blocks_remaining = block_count - chunk_start;
			uint32_t expected_blocks = (uint32_t)MIN(
			    blocks_remaining, blocks_per_chunk);
			uint32_t ci_block_count, ci_free_count;
			uint64_t bitmap_paddr;
			uint32_t free_blocks = 0;
			struct buf *bitmap_bp;

			memcpy(&ci, &cib->cib_chunk_info[j], sizeof(ci));
			ci_block_count = le32toh(ci.ci_block_count);
			ci_free_count = le32toh(ci.ci_free_count);
			bitmap_paddr = le64toh((uint64_t)ci.ci_bitmap_addr);
			if (le64toh(ci.ci_xid) > amp->am_checkpoint_xid ||
			    le64toh(ci.ci_addr) != chunk_start ||
			    ci_block_count != expected_blocks ||
			    ci_free_count > expected_blocks) {
				printf("apfs_spaceman: invalid chunk %llu "
				    "(xid 0x%llx address %llu/%llu blocks %u/%u "
				    "free %u)\n",
				    (unsigned long long)chunk_index,
				    (unsigned long long)le64toh(ci.ci_xid),
				    (unsigned long long)le64toh(ci.ci_addr),
				    (unsigned long long)chunk_start,
				    ci_block_count, expected_blocks, ci_free_count);
				brelse(cibp, 0);
				brelse(smbp, 0);
				return EINVAL;
			}
			if (bitmap_paddr == 0) {
				if (ci_free_count != expected_blocks) {
					printf("apfs_spaceman: chunk %llu has no "
					    "bitmap but reports %u/%u free blocks\n",
					    (unsigned long long)chunk_index,
					    ci_free_count, expected_blocks);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return EINVAL;
				}
				free_blocks = expected_blocks;
				have_unmapped_chunk = true;
			} else {
				if (!apfs_spaceman_paddr_valid(amp,
				    bitmap_paddr) ||
				    bitmap_paddr == cib_paddr) {
					printf("apfs_spaceman: chunk %llu has invalid "
					    "bitmap block %llu\n",
					    (unsigned long long)chunk_index,
					    (unsigned long long)bitmap_paddr);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return EINVAL;
				}
				error = apfs_bread(amp,
				    (apfs_paddr_t)bitmap_paddr, &bitmap_bp);
				if (error != 0) {
					printf("apfs_spaceman: cannot read bitmap for "
					    "chunk %llu at block %llu: error %d\n",
					    (unsigned long long)chunk_index,
					    (unsigned long long)bitmap_paddr,
					    error);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return error;
				}
				const uint8_t *bitmap =
				    (const uint8_t *)bitmap_bp->b_data;
				uint32_t clear_blocks = 0, set_blocks = 0;
				uint32_t first_clear = expected_blocks;
				uint32_t first_set = expected_blocks;

				have_bitmap = true;
				for (uint32_t bit = 0; bit < expected_blocks; bit++) {
					uint64_t block_paddr = chunk_start + bit;
					bool is_safe = apfs_spaceman_candidate_safe(amp,
					    &excl_table, block_paddr);

					/* APFS numbers bitmap bits from the LSB. */
					if ((bitmap[bit >> 3] &
					    (1U << (bit & 7))) == 0) {
						if (first_clear == expected_blocks && is_safe)
							first_clear = bit;
						clear_blocks++;
					} else {
						if (first_set == expected_blocks && is_safe)
							first_set = bit;
						set_blocks++;
					}
				}
				brelse(bitmap_bp, 0);
				if (first_clear < expected_blocks &&
				    !have_clear_candidate) {
					first_clear_free = chunk_start + first_clear;
					first_clear_bitmap = bitmap_paddr;
					first_clear_chunk = chunk_index;
					first_clear_bit = first_clear;
					have_clear_candidate = true;
				}
				if (first_set < expected_blocks &&
				    !have_set_candidate) {
					first_set_free = chunk_start + first_set;
					first_set_bitmap = bitmap_paddr;
					first_set_chunk = chunk_index;
					first_set_bit = first_set;
					have_set_candidate = true;
				}
				if (clear_blocks == ci_free_count &&
				    set_blocks != ci_free_count) {
					if (free_bit_value == 1) {
						printf("apfs_spaceman: bitmap polarity "
						    "conflicts at chunk %llu\n",
						    (unsigned long long)chunk_index);
						brelse(cibp, 0);
						brelse(smbp, 0);
						return EINVAL;
					}
					free_bit_value = 0;
				} else if (set_blocks == ci_free_count &&
				    clear_blocks != ci_free_count) {
					if (free_bit_value == 0) {
						printf("apfs_spaceman: bitmap polarity "
						    "conflicts at chunk %llu\n",
						    (unsigned long long)chunk_index);
						brelse(cibp, 0);
						brelse(smbp, 0);
						return EINVAL;
					}
					free_bit_value = 1;
				} else if (clear_blocks != ci_free_count ||
				    set_blocks != ci_free_count) {
					printf("apfs_spaceman: chunk %llu bitmap "
					    "counts clear=%u set=%u disagree with "
					    "CIB free count %u\n",
					    (unsigned long long)chunk_index,
					    clear_blocks, set_blocks, ci_free_count);
					brelse(cibp, 0);
					brelse(smbp, 0);
					return EINVAL;
				}
				free_blocks = ci_free_count;
			}
			total_free += free_blocks;
		}
		brelse(cibp, 0);
	}

	if (total_free != le64toh(dev->sm_free_count)) {
		printf("apfs_spaceman: chunk free total %llu disagrees with "
		    "device free count %llu\n",
		    (unsigned long long)total_free,
		    (unsigned long long)le64toh(dev->sm_free_count));
		brelse(smbp, 0);
		return EINVAL;
	}

	printf("apfs_spaceman: validated %llu free blocks across %llu chunks\n",
	    (unsigned long long)total_free,
	    (unsigned long long)chunk_count);
	if (active_fq_entries > 0) {
		printf("apfs_spaceman: active free queues contain %llu delayed free entries\n",
		    (unsigned long long)active_fq_entries);
	}
	if (free_bit_value == 0 && have_clear_candidate) {
		printf("apfs_spaceman: bitmap semantics: clear bits are free; "
		    "read-only candidate %llu (chunk %llu, bitmap %llu, "
		    "bit %u; not reserved)\n",
		    (unsigned long long)first_clear_free,
		    (unsigned long long)first_clear_chunk,
		    (unsigned long long)first_clear_bitmap, first_clear_bit);
	} else if (free_bit_value == 1 && have_set_candidate) {
		printf("apfs_spaceman: bitmap semantics: set bits are free; "
		    "read-only candidate %llu (chunk %llu, bitmap %llu, "
		    "bit %u; not reserved)\n",
		    (unsigned long long)first_set_free,
		    (unsigned long long)first_set_chunk,
		    (unsigned long long)first_set_bitmap, first_set_bit);
	} else if (total_free == 0) {
		printf("apfs_spaceman: no free-block candidate found\n");
	} else if (have_bitmap) {
		printf("apfs_spaceman: free counts validate, but bitmap polarity "
		    "is ambiguous; no candidate reported\n");
	} else if (have_unmapped_chunk) {
		printf("apfs_spaceman: free chunks lack allocation bitmaps; "
		    "no safe candidate reported\n");
	}
	amp->am_spaceman_write_safe = free_bit_value == 0;
	brelse(smbp, 0);
	return 0;
}

/* OMap resolution: virtual OID -> physical block address */
static int apfs_omap_lookup_internal(struct apfsmount *, apfs_tx_t *, oid_t,
    oid_t, xid_t, apfs_paddr_t *);

static int
apfs_omap_object_paddr(struct apfsmount *amp, apfs_tx_t *tx, oid_t omap_oid,
    xid_t xid, apfs_paddr_t *paddrp)
{
	apfs_paddr_t paddr;
	int error;

	if (tx != NULL) {
		for (uint32_t i = 0; i < tx->tx_omap_count; i++) {
			if (tx->tx_omaps[i].os_oid == omap_oid) {
				*paddrp = tx->tx_omaps[i].os_paddr;
				return 0;
			}
		}
		for (uint32_t i = 0; i < tx->tx_map_count; i++) {
			checkpoint_mapping_t *entry = &tx->tx_mappings[i];

			if (le64toh(entry->cpm_oid) == omap_oid) {
				*paddrp = (apfs_paddr_t)le64toh(
				    (uint64_t)entry->cpm_paddr);
				return 0;
			}
		}
	}

	error = apfs_checkpoint_lookup(amp, omap_oid, 0, &paddr);
	if (error == ENOENT) {
		if (omap_oid != le64toh(amp->am_nx.nx_omap_oid) &&
		    le64toh(amp->am_nx.nx_omap_oid) != 0) {
			error = apfs_omap_lookup_internal(amp, tx,
			    le64toh(amp->am_nx.nx_omap_oid), omap_oid, xid, &paddr);
			if (error != 0)
				paddr = (apfs_paddr_t)omap_oid;
		} else {
			paddr = (apfs_paddr_t)omap_oid;
		}
	} else if (error != 0)
		return error;

	if (paddr < 0 ||
	    (uint64_t)paddr >= le64toh(amp->am_nx.nx_block_count) ||
	    (uint64_t)paddr > INT64_MAX)
		return EINVAL;
	*paddrp = paddr;
	return 0;
}

static int
apfs_omap_lookup_internal(struct apfsmount *amp, apfs_tx_t *tx,
    oid_t omap_oid, oid_t oid, xid_t xid, apfs_paddr_t *paddrp)
{
    struct buf *bp;
    apfs_paddr_t omap_paddr;
    omap_phys_t *omap;
    omap_key_t key;
    omap_key_t found_key;
    omap_val_t val;
    uint64_t calculated_cksum, stored_cksum;
    uint64_t block_count;
    uint32_t tree_type;
    int error;

    if (amp == NULL || omap_oid == 0 || oid == 0 || paddrp == NULL) {
        printf("apfs_omap_lookup: omap_oid is 0\n");
        return EINVAL;
    }

    /*
     * The thread that holds the open transaction sees the objects the
     * transaction has already written at its own XID, such as the volume
     * object map copied earlier in the same delete or create.
     */
    if (amp->am_tx_xid != 0 && amp->am_tx_xid > xid &&
        mutex_owned(&amp->am_lock))
        xid = amp->am_tx_xid;

    error = apfs_omap_object_paddr(amp, tx, omap_oid, xid, &omap_paddr);
    if (error != 0)
        return error;
    error = apfs_bread(amp, omap_paddr, &bp);
    if (error != 0)
        return error;

    omap = (omap_phys_t *)bp->b_data;
    calculated_cksum = apfs_fletcher64(bp->b_data, amp->am_block_size);
    memcpy(&stored_cksum, omap->omap_o.o_cksum, sizeof(stored_cksum));
    stored_cksum = le64toh(stored_cksum);
    if (calculated_cksum != stored_cksum) {
        printf("apfs_omap_lookup: OMap checksum mismatch at APFS block "
            "%llu: calculated 0x%016llx, disk 0x%016llx\n",
            (unsigned long long)omap_paddr,
            (unsigned long long)calculated_cksum,
            (unsigned long long)stored_cksum);
        brelse(bp, 0);
        return EINVAL;
    }
    if ((le64toh(omap->omap_o.o_oid) != omap_oid &&
        le64toh(omap->omap_o.o_oid) != (oid_t)omap_paddr) ||
        le64toh(omap->omap_o.o_xid) > xid ||
        (le32toh(omap->omap_o.o_type) & OBJECT_TYPE_MASK) != OBJ_OMAP) {
        printf("apfs_omap_lookup: invalid OMap object at APFS block %llu "
            "(oid 0x%llx type 0x%x)\n",
            (unsigned long long)omap_paddr,
            (unsigned long long)le64toh(omap->omap_o.o_oid),
            le32toh(omap->omap_o.o_type));
        brelse(bp, 0);
        return EINVAL;
    }

    oid_t tree_oid = le64toh(omap->omap_tree_oid);
    tree_type = le32toh(omap->omap_tree_type);
    brelse(bp, 0);
    if (tree_oid == 0) {
        printf("apfs_omap_lookup: OMap object at APFS block %llu has no "
            "tree root\n", (unsigned long long)omap_oid);
        return EINVAL;
    }

    key.ok_oid = htole64(oid);
    key.ok_xid = htole64(xid);
    printf("apfs_omap_lookup: search oid 0x%llx xid 0x%llx in tree "
        "0x%llx (tree type 0x%x)\n", (unsigned long long)oid,
        (unsigned long long)xid, (unsigned long long)tree_oid,
        tree_type);
    error = apfs_btree_search(amp, 0, tree_oid, &key, sizeof(key), &val,
        sizeof(val), &found_key, sizeof(found_key), NULL);
    if (error == 0) {
        uint32_t flags = le32toh(val.ov_flags);
        uint64_t paddr = le64toh((uint64_t)val.ov_paddr);

        printf("apfs_omap_lookup: result requested (0x%llx,0x%llx), "
            "found (0x%llx,0x%llx) flags 0x%x size %u paddr %llu\n",
            (unsigned long long)oid, (unsigned long long)xid,
            (unsigned long long)le64toh(found_key.ok_oid),
            (unsigned long long)le64toh(found_key.ok_xid), flags,
            le32toh(val.ov_size), (unsigned long long)paddr);
        if (flags & OMAP_VAL_DELETED)
            return ENOENT;
        if (flags & OMAP_VAL_ENCRYPTED) {
            printf("apfs_omap_lookup: encrypted object 0x%llx requires "
                "key-based decryption, which is not available\n",
                (unsigned long long)oid);
            return EOPNOTSUPP;
        }
        block_count = le64toh(amp->am_nx.nx_block_count);
        if (paddr == tree_oid) {
            printf("apfs_omap_lookup: oid 0x%llx maps to its OMap tree "
                "root 0x%llx (found key oid 0x%llx xid 0x%llx, "
                "flags 0x%x, size %u)\n",
                (unsigned long long)oid, (unsigned long long)tree_oid,
                (unsigned long long)le64toh(found_key.ok_oid),
                (unsigned long long)le64toh(found_key.ok_xid), flags,
                le32toh(val.ov_size));
        }
        if (paddr == 0 || paddr >= block_count) {
            printf("apfs_omap_lookup: invalid mapping for oid 0x%llx "
                "at requested xid 0x%llx (found xid 0x%llx, flags 0x%x, "
                "size %u, paddr %llu, block count %llu)\n",
                (unsigned long long)oid, (unsigned long long)xid,
                (unsigned long long)le64toh(found_key.ok_xid), flags,
                le32toh(val.ov_size), (unsigned long long)paddr,
                (unsigned long long)block_count);
            return EINVAL;
        }
        *paddrp = (apfs_paddr_t)paddr;
    } else {
        printf("apfs_omap_lookup: tree at APFS block %llu has no mapping "
            "for oid 0x%llx at xid 0x%llx (error %d)\n",
            (unsigned long long)tree_oid, (unsigned long long)oid,
            (unsigned long long)xid, error);
    }
    return error;
}

int
apfs_omap_lookup(struct apfsmount *amp, oid_t omap_oid, oid_t oid, xid_t xid,
    apfs_paddr_t *paddrp)
{
	return apfs_omap_lookup_internal(amp, NULL, omap_oid, oid, xid, paddrp);
}

/* APFS_NAME_HELPERS_BEGIN: extracted verbatim by tests/fs/apfs/t_names.c */
/*
 * Derive the name handling of a volume from its incompatible features.
 * A case-sensitive volume (no APFS_INCOMPAT_CASE_INSENSITIVE) never folds
 * case. Names are hashed in NFD form on every volume.
 */
void
apfs_name_mode_init(struct apfsmount *amp)
{
	uint64_t incompat = le64toh(amp->am_sb.apfs_incompatible_features);

	amp->am_name_casefold =
	    (incompat & APFS_INCOMPAT_CASE_INSENSITIVE) != 0;
	amp->am_name_nfd = true;
}

/*
 * Build the key of a directory record: the object id and type word, the
 * length (with its NUL) and hash word, then the NUL-terminated name. The
 * layout is the same on case-sensitive and case-insensitive volumes. On
 * success the caller owns *keyp and frees it with kmem_free(*keyp, *keylenp).
 */
int
apfs_drec_key_build(const struct apfsmount *amp, oid_t parent,
    const char *name, size_t namelen, void **keyp, size_t *keylenp)
{
	j_drec_key_t *key;
	size_t keylen;
	uint32_t hash;
	int error;

	if (amp == NULL || name == NULL || keyp == NULL || keylenp == NULL ||
	    namelen == 0)
		return EINVAL;
	if (namelen >= DREC_NLEN_MASK)
		return ENAMETOOLONG;

	error = apfs_name_hash(amp, name, namelen, &hash);
	if (error != 0)
		return error;

	keylen = sizeof(*key) + namelen + 1;
	key = kmem_zalloc(keylen, KM_SLEEP);
	key->obj_id_and_type = htole64(APFS_KEY(parent, APFS_TYPE_DIR_REC));
	key->name_len_and_hash = htole32((hash << DREC_HASH_SHIFT) |
	    ((uint32_t)(namelen + 1) & DREC_NLEN_MASK));
	memcpy(key->name, name, namelen);
	key->name[namelen] = '\0';

	*keyp = key;
	*keylenp = keylen;
	return 0;
}

/*
 * Check that a name is valid for this volume (UTF-8, hashable). Used to
 * reject a bad name before a transaction starts.
 */
int
apfs_name_check(const struct apfsmount *amp, const char *name, size_t len)
{
	uint32_t hash;

	return apfs_name_hash(amp, name, len, &hash);
}

/*
 * Locate the name inside a directory record key. *namep points into the
 * key, and *namelenp excludes the terminating NUL.
 */
int
apfs_drec_key_name(const void *k, size_t klen, const char **namep,
    size_t *namelenp)
{
	const j_drec_key_t *key = k;
	uint32_t nlen;

	if (k == NULL || namep == NULL || namelenp == NULL ||
	    klen < sizeof(*key))
		return EINVAL;
	nlen = le32toh(key->name_len_and_hash) & DREC_NLEN_MASK;
	if (nlen == 0 || nlen > klen - sizeof(*key))
		return EINVAL;
	if (key->name[nlen - 1] != '\0')
		return EINVAL;
	*namep = (const char *)key->name;
	*namelenp = nlen - 1;
	return 0;
}

static int
apfs_key_validate(const void *key, size_t len, uint32_t type, bool scan)
{
	uint64_t word;
	const j_drec_key_t *dk = key;
	const char *name;
	size_t namelen;

	if (key == NULL)
		return EINVAL;
	if ((type & OBJECT_TYPE_MASK) == OBJ_OMAP)
		return len < sizeof(omap_key_t) ? EINVAL : 0;
	if (len < sizeof(word))
		return EINVAL;
	(void)memcpy(&word, key, sizeof(word)); /* destination is known */
	word = le64toh(word);
	switch ((word & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) {
	case APFS_TYPE_EXTENT:
		return len < sizeof(j_extent_key_t) ? EINVAL : 0;
	case APFS_TYPE_DIR_REC:
		if (len < sizeof(*dk))
			return EINVAL;
		if (scan && len == sizeof(*dk) &&
		    le32toh(dk->name_len_and_hash) == 0)
			return 0;
		return apfs_drec_key_name(key, len, &name, &namelen);
	default:
		return 0;
	}
}

/* scan_mask identifies operands that may be directory scan sentinels. */
static int
apfs_key_compare(const struct apfsmount *amp, uint32_t type, const void *k1,
    size_t k1_len, const void *k2, size_t k2_len, unsigned scan_mask, int *order)
{
	uint64_t a, b, oid1, oid2;
	uint32_t t1, t2;
	int error;

	error = apfs_key_validate(k1, k1_len, type, (scan_mask & 1) != 0);
	if (error != 0)
		return error;
	error = apfs_key_validate(k2, k2_len, type, (scan_mask & 2) != 0);
	if (error != 0)
		return error;
	(void)memcpy(&a, k1, sizeof(a)); /* destination is known */
	(void)memcpy(&b, k2, sizeof(b)); /* destination is known */
	a = le64toh(a);
	b = le64toh(b);
	if ((type & OBJECT_TYPE_MASK) == OBJ_OMAP) {
		if (a == b) {
			(void)memcpy(&a, (const char *)k1 + sizeof(a), sizeof(a)); /* destination is known */
			(void)memcpy(&b, (const char *)k2 + sizeof(b), sizeof(b)); /* destination is known */
			a = le64toh(a);
			b = le64toh(b);
		}
		*order = (a > b) - (a < b);
		return 0;
	}
	oid1 = a & OBJ_ID_MASK;
	oid2 = b & OBJ_ID_MASK;
	t1 = (a & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT;
	t2 = (b & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT;
	if (oid1 != oid2 || t1 != t2) {
		*order = oid1 != oid2 ? (oid1 > oid2) - (oid1 < oid2) :
		    (t1 > t2) - (t1 < t2);
		return 0;
	}
	/* Snapshot-name ordering is not yet implemented. */
	if (t1 == APFS_TYPE_SNAP_NAME)
		return EOPNOTSUPP;
	if (t1 == APFS_TYPE_EXTENT) {
		(void)memcpy(&a, (const char *)k1 + sizeof(a), sizeof(a)); /* destination is known */
		(void)memcpy(&b, (const char *)k2 + sizeof(b), sizeof(b)); /* destination is known */
		a = le64toh(a);
		b = le64toh(b);
	} else if (t1 == APFS_TYPE_DIR_REC) {
		const j_drec_key_t *d1 = k1, *d2 = k2;
		uint32_t n1 = le32toh(d1->name_len_and_hash);
		uint32_t n2 = le32toh(d2->name_len_and_hash);

		a = n1 & DREC_HASH_MASK;
		b = n2 & DREC_HASH_MASK;
		if (a == b) {
			const char *name1, *name2;
			size_t len1, len2;

			if ((n1 & DREC_NLEN_MASK) == 0 ||
			    (n2 & DREC_NLEN_MASK) == 0) {
				*order = ((n1 & DREC_NLEN_MASK) != 0) -
				    ((n2 & DREC_NLEN_MASK) != 0);
				return 0;
			}
			error = apfs_drec_key_name(k1, k1_len, &name1, &len1);
			if (error != 0)
				return error;
			error = apfs_drec_key_name(k2, k2_len, &name2, &len2);
			if (error != 0)
				return error;
			return apfs_name_order(amp, name1, len1, name2, len2, order);
		}
	} else {
		*order = 0;
		return 0;
	}
	*order = (a > b) - (a < b);
	return 0;
}
/* APFS_NAME_HELPERS_END */

/* APFS_BTREE_GEOMETRY_BEGIN */
static int
apfs_btree_validate_geometry(struct apfsmount *amp, btree_node_phys_t *node)
{
	uint32_t flags = le16toh(node->btn_flags);
	uint32_t nkeys = le32toh(node->btn_nkeys);
	uint32_t off = le16toh(node->btn_table_space_off);
	uint32_t len = le16toh(node->btn_table_space_len);
	uint32_t end = amp->am_block_size;
	uint32_t toc_size = (flags & BTNODE_FIXED_KV_SIZE) != 0 ?
	    sizeof(btree_toc_fixed_entry_t) : sizeof(btree_toc_entry_t);

	if ((flags & BTNODE_ROOT) != 0) {
		if (end < sizeof(btree_info_t))
			return EINVAL;
		end -= sizeof(btree_info_t);
	}
	if (end < sizeof(*node) || off > end - sizeof(*node) ||
	    len > end - sizeof(*node) - off || nkeys > len / toc_size ||
	    (nkeys == 0 && (flags & BTNODE_LEAF) == 0))
		return EINVAL;
	return 0;
}
/* APFS_BTREE_GEOMETRY_END */

static int
apfs_btree_entry(struct apfsmount *amp, btree_node_phys_t *node,
    const btree_info_t *info, uint32_t index, const void **keyp,
    size_t *key_lenp, const void **valp, size_t *val_lenp)
{
	uint8_t *data = (uint8_t *)node + sizeof(*node);
	uint32_t flags = le16toh(node->btn_flags);
	uint32_t nkeys = le32toh(node->btn_nkeys);
	uint32_t table_off = le16toh(node->btn_table_space_off);
	uint32_t table_len = le16toh(node->btn_table_space_len);
	uint32_t data_end = amp->am_block_size;
	uint32_t toc_size, key_off, key_len, val_off, val_len;
	uint32_t key_area, val_start;
	bool ghost = false;

	if ((flags & BTNODE_ROOT) != 0)
		data_end -= sizeof(*info);
	if (index >= nkeys || table_off > amp->am_block_size - sizeof(*node) ||
	    table_len > amp->am_block_size - sizeof(*node) - table_off)
		return EINVAL;

	if (flags & BTNODE_FIXED_KV_SIZE) {
		const btree_toc_fixed_entry_t *toc;

		toc_size = sizeof(*toc);
		if (info->bt_key_size == 0 ||
		    ((flags & BTNODE_LEAF) && info->bt_val_size == 0))
			return EINVAL;
		if ((uint64_t)nkeys * toc_size > table_len)
			return EINVAL;
		toc = (const btree_toc_fixed_entry_t *)(data + table_off);
		key_off = le16toh(toc[index].key_off);
		val_off = le16toh(toc[index].val_off);
		key_len = le32toh(info->bt_key_size);
		val_len = (flags & BTNODE_LEAF) ?
		    le32toh(info->bt_val_size) : sizeof(oid_t);
		if (key_off == 0xffff)
			key_off = index * key_len;
		if (val_off == BTOFF_INVALID &&
		    (flags & BTNODE_LEAF) != 0 &&
		    (le32toh(info->bt_flags) & BTREE_ALLOW_GHOSTS) != 0) {
			/*
			 * Ghost entry: the key has no value and the caller
			 * gets a zero length. Guessing a value location here
			 * would hand back bytes that belong to other entries
			 * (macOS writes its free queues with ghosts).
			 */
			ghost = true;
			val_off = 0;
			val_len = 0;
		} else if (val_off == BTOFF_INVALID || val_off == 0)
			val_off = (index + 1) * val_len;
	} else {
		const btree_toc_entry_t *toc;

		toc_size = sizeof(*toc);
		if ((uint64_t)nkeys * toc_size > table_len)
			return EINVAL;
		toc = (const btree_toc_entry_t *)(data + table_off);
		key_off = le16toh(toc[index].key_off);
		key_len = le16toh(toc[index].key_len);
		val_off = le16toh(toc[index].val_off);
		val_len = le16toh(toc[index].val_len);
	}

	key_area = sizeof(*node) + table_off + table_len;
	if (key_area > data_end || key_off > data_end - key_area ||
	    key_len > data_end - key_area - key_off)
		return EINVAL;
	if (ghost) {
		*keyp = (uint8_t *)node + key_area + key_off;
		*key_lenp = key_len;
		*valp = (uint8_t *)node + key_area + key_off + key_len;
		*val_lenp = 0;
		return 0;
	}
	if (val_off > data_end || val_len > val_off)
		return EINVAL;
	val_start = data_end - val_off;
	if (val_start < key_area + key_off + key_len)
		return EINVAL;

	*keyp = (uint8_t *)node + key_area + key_off;
	*key_lenp = key_len;
	*valp = (uint8_t *)node + val_start;
	*val_lenp = val_len;
	return 0;
}

static int
apfs_btree_resolve_child(struct apfsmount *amp, oid_t omap_oid,
    apfs_tx_t *tx, xid_t xid, uint32_t tree_flags, oid_t child_oid,
    apfs_paddr_t *paddrp)
{
	oid_t fs_oid;

	if (tree_flags & BTREE_PHYSICAL) {
		if (child_oid > INT64_MAX)
			return EINVAL;
		*paddrp = (apfs_paddr_t)child_oid;
		return 0;
	}
	if (tree_flags & BTREE_EPHEMERAL) {
		fs_oid = omap_oid == 0 ? 0 :
		    le64toh(amp->am_sb.apfs_o.o_oid);
		return apfs_checkpoint_lookup(amp, child_oid, fs_oid, paddrp);
	}
	if (omap_oid == 0)
		return EINVAL;
	return apfs_omap_lookup_internal(amp, tx, omap_oid, child_oid, xid,
	    paddrp);
}

static int
apfs_btree_update_mapping(apfs_tx_t *tx, oid_t omap_oid,
    uint32_t tree_flags, oid_t oid, apfs_paddr_t paddr, uint32_t type,
    uint32_t subtype)
{
	struct apfsmount *amp = tx->tx_amp;

	if ((tree_flags & BTREE_PHYSICAL) != 0)
		return 0;
	if ((tree_flags & BTREE_EPHEMERAL) != 0) {
		oid_t fs_oid = omap_oid == 0 ? 0 :
		    le64toh(amp->am_sb.apfs_o.o_oid);

		type = (type & ~OBJ_STORAGE_MASK) | OBJ_EPHEMERAL;
		return apfs_tx_add_mapping(tx, type, subtype,
		    amp->am_block_size, fs_oid, oid, paddr);
	}
	if (omap_oid == 0)
		return EINVAL;
	return apfs_omap_update(tx, omap_oid, oid, paddr);
}

/* B-Tree search implementation */
int
apfs_btree_search(struct apfsmount *amp, oid_t omap_oid, oid_t tree_oid,
    void *key, size_t key_len, void *val, size_t val_size, void *found_key,
    size_t found_key_size, size_t *found_val_size)
{
    struct buf *bp;
    btree_node_phys_t *node;
    apfs_paddr_t paddr;
    btree_info_t info;
    uint32_t tree_flags = 0;
    uint32_t tree_subtype = 0;
    bool have_info = false;
    uint64_t node_limit = 0;
    uint64_t steps = 0;
    uint8_t expected_hash[BTREE_NODE_HASH_SIZE_MAX];
    uint8_t calculated_hash[BTREE_NODE_HASH_SIZE_MAX];
    bool have_expected_hash = false;
    int error;

    if (key_len == 0 || key_len > amp->am_block_size || val == NULL ||
        val_size == 0 || val_size > amp->am_block_size ||
        (found_key != NULL && found_key_size == 0))
        return EINVAL;
    if (found_val_size != NULL)
        *found_val_size = 0;

    /* 1. Resolve tree root OID to physical address */
    if (tree_oid == omap_oid || omap_oid == 0) {
        paddr = tree_oid; 
    } else {
        error = apfs_omap_lookup(amp, omap_oid, tree_oid,
            amp->am_checkpoint_xid, &paddr);
        if (error)
            return error;
    }

    /* 2. Read and traverse nodes */
    while (1) {
        error = apfs_bread(amp, paddr, &bp);
        if (error) return error;

        node = (btree_node_phys_t *)bp->b_data;
        uint16_t node_flags = le16toh(node->btn_flags);
        uint32_t node_type = le32toh(node->btn_o.o_type) &
            OBJECT_TYPE_MASK;
        uint32_t nkeys = le32toh(node->btn_nkeys);
        if ((node_flags & BTNODE_ROOT) != 0) {
            memcpy(&info, (uint8_t *)node + amp->am_block_size -
                sizeof(info), sizeof(info));
            tree_flags = le32toh(info.bt_flags);
            node_limit = le64toh(info.bt_node_count);
            have_info = true;
            tree_subtype = (node_flags & BTNODE_NOHEADER) ?
                OBJ_FSTREE : le32toh(node->btn_o.o_subtype);
            if ((tree_flags & (BTREE_PHYSICAL | BTREE_EPHEMERAL)) ==
                (BTREE_PHYSICAL | BTREE_EPHEMERAL) ||
                ((tree_flags & (BTREE_HASHED | BTREE_NOHEADER)) != 0 &&
                (tree_flags & (BTREE_HASHED | BTREE_NOHEADER)) !=
                (BTREE_HASHED | BTREE_NOHEADER)) ||
                le32toh(info.bt_node_size) != amp->am_block_size ||
                node_limit == 0) {
                brelse(bp, 0);
                return EOPNOTSUPP;
            }
            if ((tree_flags & BTREE_HASHED) != 0) {
                if (!amp->am_sealed ||
                    (node_flags & BTNODE_NOHEADER) == 0) {
                    brelse(bp, 0);
                    return EOPNOTSUPP;
                }
                memcpy(expected_hash, amp->am_root_hash,
                    sizeof(expected_hash));
                have_expected_hash = true;
            } else if ((node_flags & BTNODE_NOHEADER) != 0 ||
                node_type != OBJ_BTREE) {
                printf("apfs_btree_search: invalid root node for tree "
                    "0x%llx at block %lld (type 0x%x flags 0x%x "
                    "subtype 0x%x)\n",
                    (unsigned long long)tree_oid, (long long)paddr,
                    node_type, node_flags, tree_subtype);
                brelse(bp, 0);
                return EINVAL;
            }
        } else if (!have_info ||
            (((tree_flags & BTREE_HASHED) == 0) &&
            node_type != OBJ_BTREE_NODE) ||
            (((tree_flags & BTREE_HASHED) != 0) &&
            ((node_flags & BTNODE_NOHEADER) == 0))) {
            printf("apfs_btree_search: invalid child node for tree "
                "0x%llx at block %lld (type 0x%x flags 0x%x "
                "subtype 0x%x tree flags 0x%x)\n",
                (unsigned long long)tree_oid, (long long)paddr,
                node_type, node_flags, tree_subtype, tree_flags);
            brelse(bp, 0);
            return EINVAL;
        }
        if ((tree_flags & BTREE_HASHED) != 0 &&
            (node_flags & BTNODE_LEAF) == 0 &&
            (node_flags & BTNODE_HASHED) == 0) {
            printf("apfs_btree_search: unhashed internal node in hashed "
                "tree 0x%llx at block %lld (flags 0x%x)\n",
                (unsigned long long)tree_oid, (long long)paddr,
                node_flags);
            brelse(bp, 0);
            return EINVAL;
        }
        if ((tree_flags & BTREE_HASHED) != 0) {
            if (!have_expected_hash ||
                apfs_hash_data(amp, node, amp->am_block_size,
                calculated_hash) != 0 ||
                memcmp(calculated_hash, expected_hash,
                amp->am_hash_size) != 0) {
                brelse(bp, 0);
                return EAUTH;
            }
            have_expected_hash = false;
        } else if (!apfs_checksum_valid(amp, node)) {
            printf("apfs_btree_search: invalid checksum for tree "
                "0x%llx node at block %lld (type 0x%x oid 0x%llx)\n",
                (unsigned long long)tree_oid, (long long)paddr,
                node_type,
                (unsigned long long)le64toh(node->btn_o.o_oid));
            brelse(bp, 0);
            return EINVAL;
        }
        if (++steps > node_limit + 1 || nkeys == 0 ||
            apfs_btree_validate_geometry(amp, node) != 0) {
            printf("apfs_btree_search: invalid node count for tree "
                "0x%llx at block %lld (steps %llu limit %llu keys %u)\n",
                (unsigned long long)tree_oid, (long long)paddr,
                (unsigned long long)steps,
                (unsigned long long)node_limit, nkeys);
            brelse(bp, 0);
            return EINVAL;
        }

        int low = 0, high = (int)nkeys - 1;
        int mid, last_match = -1, cmp;
        const void *k_ptr, *v_ptr;
        size_t k_len = 0, v_len = 0;

        while (low <= high) {
            mid = (low + high) / 2;
            error = apfs_btree_entry(amp, node, &info, mid, &k_ptr,
                &k_len, &v_ptr, &v_len);
            if (error != 0) {
                printf("apfs_btree_search: invalid entry %d in tree "
                    "0x%llx node block %lld: error %d\n", mid,
                    (unsigned long long)tree_oid, (long long)paddr,
                    error);
                brelse(bp, 0);
                return error;
            }
            error = apfs_key_compare(amp, tree_subtype,
                key, key_len, k_ptr, k_len, 0, &cmp);
            if (error != 0) {
                brelse(bp, 0);
                return error;
            }
            if (cmp == 0) {
                last_match = mid;
                break;
            } else if (cmp < 0) {
                high = mid - 1;
            } else {
                low = mid + 1;
            }
        }

        if (node_flags & BTNODE_LEAF) {
            if (last_match == -1)
                last_match = (low > 0) ? low - 1 : 0;
            error = apfs_btree_entry(amp, node, &info, last_match,
                &k_ptr, &k_len, &v_ptr, &v_len);
            if (error != 0) {
                printf("apfs_btree_search: invalid selected entry %d in "
                    "tree 0x%llx node block %lld: error %d\n",
                    last_match, (unsigned long long)tree_oid,
                    (long long)paddr, error);
                brelse(bp, 0);
                return error;
            }
            int match_error = 0;
            error = apfs_key_compare(amp, tree_subtype, key, key_len,
                k_ptr, k_len, 0, &cmp);
            if (error != 0) {
                brelse(bp, 0);
                return error;
            }
            if ((tree_subtype & OBJECT_TYPE_MASK) ==
                OBJ_OMAP) {
                omap_key_t requested, found;

                (void)memcpy(&requested, key, sizeof(requested)); /* destination is known */
                (void)memcpy(&found, k_ptr, sizeof(found)); /* destination is known */
                if (le64toh(requested.ok_oid) != le64toh(found.ok_oid) ||
                    le64toh(found.ok_xid) > le64toh(requested.ok_xid))
                    match_error = ENOENT;
            } else {
                uint64_t word;

                (void)memcpy(&word, key, sizeof(word)); /* destination is known */
                if (((le64toh(word) & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) ==
                    APFS_TYPE_EXTENT ? cmp < 0 : cmp != 0)
                    match_error = ENOENT;
            }
            if (match_error != 0) {
                brelse(bp, 0);
                return match_error;
            }
            if (found_val_size == NULL && v_len < val_size) {
                printf("apfs_btree_search: value too short in tree "
                    "0x%llx node block %lld entry %d (%zu < %zu)\n",
                    (unsigned long long)tree_oid, (long long)paddr,
                    last_match, v_len, val_size);
                brelse(bp, 0);
                return EINVAL;
            }
            if (found_val_size != NULL && v_len > val_size) {
                brelse(bp, 0);
                return EOVERFLOW;
            }
            /*
             * Without found_val_size the caller wants the leading
             * val_size bytes of a possibly longer value (a directory
             * entry may carry extended fields); never copy past val.
             */
            memset(val, 0, val_size);
            memcpy(val, v_ptr, MIN(v_len, val_size));
            if (found_val_size != NULL)
                *found_val_size = v_len;
            if (found_key != NULL) {
                if (k_len > found_key_size) {
                    brelse(bp, 0);
                    return EOVERFLOW;
                }
                memcpy(found_key, k_ptr, k_len);
            }
            brelse(bp, 0);
            return 0;
        } else {
            mid = last_match != -1 ? last_match :
                (low > 0 ? low - 1 : 0);
            error = apfs_btree_entry(amp, node, &info, mid, &k_ptr,
                &k_len, &v_ptr, &v_len);
            if (error != 0 ||
                v_len < ((tree_flags & BTREE_HASHED) != 0 ?
                sizeof(btree_index_node_val_t) : sizeof(oid_t))) {
                printf("apfs_btree_search: invalid child entry %d in "
                    "tree 0x%llx node block %lld (error %d value size "
                    "%zu tree flags 0x%x)\n", mid,
                    (unsigned long long)tree_oid, (long long)paddr,
                    error, v_len, tree_flags);
                brelse(bp, 0);
                return error != 0 ? error : EINVAL;
            }
            error = apfs_key_compare(amp, tree_subtype, key, key_len,
                k_ptr, k_len, 0, &cmp);
            if (error != 0) {
                brelse(bp, 0);
                return error;
            }
            oid_t child_oid = le64toh(*(const oid_t *)v_ptr);
            if ((tree_flags & BTREE_HASHED) != 0) {
                const btree_index_node_val_t *index_val = v_ptr;
                memcpy(expected_hash, index_val->child_hash,
                    sizeof(expected_hash));
                have_expected_hash = true;
            }
            brelse(bp, 0);
            error = apfs_btree_resolve_child(amp, omap_oid, NULL,
                amp->am_checkpoint_xid, tree_flags, child_oid, &paddr);
            if (error != 0) {
                printf("apfs_btree_search: cannot resolve child 0x%llx "
                    "of tree 0x%llx: error %d\n",
                    (unsigned long long)child_oid,
                    (unsigned long long)tree_oid, error);
                return error;
            }
        }
    }
}

int
apfs_btree_iterate(struct apfsmount *amp, oid_t omap_oid, oid_t tree_oid, void *start_key, size_t key_len, apfs_btree_iter_cb cb, void *arg)
{
	struct apfs_btree_iter_frame {
		apfs_paddr_t paddr;
		uint32_t next_child;
		bool is_root;
		bool initialized;
		bool have_expected_hash;
		uint8_t expected_hash[BTREE_NODE_HASH_SIZE_MAX];
	};
	struct apfs_btree_iter_frame *stack;
	struct buf *bp;
	btree_node_phys_t *node;
	btree_info_t info;
	apfs_paddr_t root_paddr;
	uint32_t tree_flags, tree_subtype;
	uint64_t node_count, visited_nodes = 1;
	uint8_t calculated_hash[BTREE_NODE_HASH_SIZE_MAX];
	size_t depth = 0;
	int error;

	if (key_len > amp->am_block_size)
		return EINVAL;
	if (amp->am_hash_size > sizeof(calculated_hash))
		return EINVAL;

	stack = kmem_alloc(sizeof(*stack) * APFS_BTREE_MAX_DEPTH, KM_SLEEP);
	root_paddr = tree_oid;
	if (tree_oid != omap_oid && omap_oid != 0) {
		error = apfs_omap_lookup(amp, omap_oid, tree_oid,
		    amp->am_checkpoint_xid, &root_paddr);
		if (error)
			goto out;
	}

	error = apfs_bread(amp, root_paddr, &bp);
	if (error)
		goto out;
	node = (btree_node_phys_t *)bp->b_data;
	uint16_t root_flags = le16toh(node->btn_flags);
	if ((root_flags & BTNODE_ROOT) == 0) {
		brelse(bp, 0);
		error = EINVAL;
		goto out;
	}
	memcpy(&info, (uint8_t *)node + amp->am_block_size - sizeof(info),
	    sizeof(info));
	tree_flags = le32toh(info.bt_flags);
	tree_subtype = (root_flags & BTNODE_NOHEADER) ? OBJ_FSTREE :
	    le32toh(node->btn_o.o_subtype);
	node_count = le64toh(info.bt_node_count);
	if ((tree_flags & (BTREE_PHYSICAL | BTREE_EPHEMERAL)) ==
	    (BTREE_PHYSICAL | BTREE_EPHEMERAL) ||
	    (((tree_flags & (BTREE_HASHED | BTREE_NOHEADER)) != 0) &&
	    (tree_flags & (BTREE_HASHED | BTREE_NOHEADER)) !=
	    (BTREE_HASHED | BTREE_NOHEADER)) ||
	    le32toh(info.bt_node_size) != amp->am_block_size ||
	    node_count == 0) {
		brelse(bp, 0);
		error = EOPNOTSUPP;
		goto out;
	}
	if ((tree_flags & BTREE_HASHED) != 0) {
		if (!amp->am_sealed || (root_flags & BTNODE_NOHEADER) == 0) {
			brelse(bp, 0);
			error = EOPNOTSUPP;
			goto out;
		}
	} else if ((root_flags & BTNODE_NOHEADER) != 0 ||
	    (le32toh(node->btn_o.o_type) & OBJECT_TYPE_MASK) != OBJ_BTREE) {
		brelse(bp, 0);
		error = EINVAL;
		goto out;
	}
	brelse(bp, 0);

	memset(&stack[0], 0, sizeof(stack[0]));
	stack[0].paddr = root_paddr;
	stack[0].is_root = true;
	if ((tree_flags & BTREE_HASHED) != 0) {
		memcpy(stack[0].expected_hash, amp->am_root_hash,
		    sizeof(stack[0].expected_hash));
		stack[0].have_expected_hash = true;
	}
	depth = 1;
	error = 0;

	while (depth != 0) {
		struct apfs_btree_iter_frame *frame = &stack[depth - 1];
		uint16_t node_flags;
		uint32_t nkeys;

		error = apfs_bread(amp, frame->paddr, &bp);
		if (error)
			goto out;
		node = (btree_node_phys_t *)bp->b_data;
		node_flags = le16toh(node->btn_flags);
		nkeys = le32toh(node->btn_nkeys);

		if (frame->is_root != ((node_flags & BTNODE_ROOT) != 0) ||
		    (!frame->is_root &&
		    (((tree_flags & BTREE_HASHED) == 0 &&
		    (le32toh(node->btn_o.o_type) & OBJECT_TYPE_MASK) !=
		    OBJ_BTREE_NODE) ||
		    ((tree_flags & BTREE_HASHED) != 0 &&
		    (node_flags & BTNODE_NOHEADER) == 0)))) {
			brelse(bp, 0);
			error = EINVAL;
			goto out;
		}
		if ((tree_flags & BTREE_HASHED) != 0 &&
		    (node_flags & BTNODE_LEAF) == 0 &&
		    (node_flags & BTNODE_HASHED) == 0) {
			brelse(bp, 0);
			error = EINVAL;
			goto out;
		}
		if ((tree_flags & BTREE_HASHED) != 0) {
			if (!frame->have_expected_hash ||
			    apfs_hash_data(amp, node, amp->am_block_size,
			    calculated_hash) != 0 ||
			    memcmp(calculated_hash, frame->expected_hash,
			    amp->am_hash_size) != 0) {
				brelse(bp, 0);
				error = EAUTH;
				goto out;
			}
		} else if (!apfs_checksum_valid(amp, node)) {
			brelse(bp, 0);
			error = EINVAL;
			goto out;
		}
		error = apfs_btree_validate_geometry(amp, node);
		if (error != 0) {
			brelse(bp, 0);
			goto out;
		}

		if ((node_flags & BTNODE_LEAF) != 0) {
			uint32_t i;

			printf("apfs_btree_iterate: tree 0x%llx visiting leaf "
			    "%lld with %u entries\n",
			    (unsigned long long)tree_oid,
			    (long long)frame->paddr, nkeys);
			for (i = 0; i < nkeys; i++) {
				const void *k_ptr, *v_ptr;
				size_t k_len, v_len;
				int cmp;

				error = apfs_btree_entry(amp, node, &info, i,
				    &k_ptr, &k_len, &v_ptr, &v_len);
				if (error)
					break;
				error = apfs_key_compare(amp, tree_subtype, k_ptr, k_len,
				    start_key, key_len, 2, &cmp);
				if (error != 0)
					break;
				if (cmp < 0)
					continue;
				error = cb(arg, k_ptr, k_len, v_ptr, v_len);
				if (error)
					break;
			}
			brelse(bp, 0);
			if (error)
				goto out;
			depth--;
			continue;
		}

		if (!frame->initialized) {
			int low = 0, high = (int)nkeys - 1;

			while (low <= high) {
				int mid = (low + high) / 2;
				const void *index_key, *index_val;
				size_t index_key_len, index_val_len;
				int cmp;

				error = apfs_btree_entry(amp, node, &info, mid,
				    &index_key, &index_key_len, &index_val,
				    &index_val_len);
				if (error) {
					brelse(bp, 0);
					goto out;
				}
				error = apfs_key_compare(amp, tree_subtype, start_key,
				    key_len, index_key, index_key_len, 1, &cmp);
				if (error != 0) {
					brelse(bp, 0);
					goto out;
				}
				if (cmp < 0)
					high = mid - 1;
				else
					low = mid + 1;
			}
			frame->next_child = low > 0 ? low - 1 : 0;
			frame->initialized = true;
		}

		if (frame->next_child >= nkeys) {
			brelse(bp, 0);
			depth--;
			continue;
		}

		const void *k_ptr, *v_ptr;
		size_t k_len, v_len;
		error = apfs_btree_entry(amp, node, &info, frame->next_child++,
		    &k_ptr, &k_len, &v_ptr, &v_len);
		if (error ||
		    v_len < ((tree_flags & BTREE_HASHED) != 0 ?
		    sizeof(btree_index_node_val_t) : sizeof(oid_t))) {
			brelse(bp, 0);
			if (error == 0)
				error = EINVAL;
			goto out;
		}

		oid_t child_oid;
		memcpy(&child_oid, v_ptr, sizeof(child_oid));
		child_oid = le64toh(child_oid);
		uint8_t child_hash[BTREE_NODE_HASH_SIZE_MAX];
		bool child_has_hash = (tree_flags & BTREE_HASHED) != 0;
		if (child_has_hash) {
			const btree_index_node_val_t *index_val = v_ptr;

			memcpy(child_hash, index_val->child_hash,
			    sizeof(child_hash));
		}
		brelse(bp, 0);

		if (depth >= APFS_BTREE_MAX_DEPTH) {
			error = ELOOP;
			goto out;
		}
		if (++visited_nodes > node_count) {
			error = EINVAL;
			goto out;
		}
		memset(&stack[depth], 0, sizeof(stack[depth]));
		error = apfs_btree_resolve_child(amp, omap_oid, NULL,
		    amp->am_checkpoint_xid, tree_flags, child_oid,
		    &stack[depth].paddr);
		if (error)
			goto out;
		if (child_has_hash) {
			memcpy(stack[depth].expected_hash, child_hash,
			    sizeof(child_hash));
			stack[depth].have_expected_hash = true;
		}
		depth++;
	}

	error = 0;
out:
	kmem_free(stack, sizeof(*stack) * APFS_BTREE_MAX_DEPTH);
	printf("apfs_btree_iterate: tree 0x%llx returning error %d\n",
	    (unsigned long long)tree_oid, error);
	return error;
}

/* APFS_BTN_BEGIN: cut out and tested by tests/fs/apfs/run_t_btree_node.sh */
struct apfs_btree_entry_ref {
	void *key;
	size_t key_len;
	void *val;
	size_t val_len;
};

/*
 * Size of the table of contents of a node. macOS reserves room for a full
 * node, not for the entries a node holds: fsck_apfs rejects a smaller table
 * ("invalid btn_table_space"). On a 4096-byte node that is 448 bytes for the
 * 16 + 16 byte object-map records and 576 bytes for the 16 + 8 byte
 * free-queue records, which is (node size - 56) / (key + value + 4) entries
 * of 4 bytes. A node whose records have variable sizes grows its table in
 * steps of eight entries, with a minimum of eight. The table never takes room
 * the entries need, so a nearly full node is written as before.
 */
static uint32_t
apfs_btree_table_len(struct apfsmount *amp, uint16_t flags,
    const struct apfs_btree_entry_ref *entries, uint32_t nentries,
    const btree_info_t *info)
{
	const bool fixed = (flags & BTNODE_FIXED_KV_SIZE) != 0;
	const uint32_t toc_size = fixed ? sizeof(btree_toc_fixed_entry_t) :
	    sizeof(btree_toc_entry_t);
	const uint32_t hdr = sizeof(btree_node_phys_t);
	uint32_t data_end = amp->am_block_size -
	    ((flags & BTNODE_ROOT) ? sizeof(btree_info_t) : 0);
	uint32_t min_len = nentries * toc_size;
	uint32_t want, avail;
	uint64_t used = 0;

	if (fixed) {
		uint32_t ksz = 0, vsz = 0;

		if (info != NULL) {
			ksz = le32toh(info->bt_key_size);
			vsz = le32toh(info->bt_val_size);
		}
		if ((ksz == 0 || vsz == 0) && nentries > 0) {
			ksz = entries[0].key_len;
			vsz = entries[0].val_len;
		}
		if (ksz == 0 || amp->am_block_size <= hdr)
			return min_len;
		want = ((amp->am_block_size - hdr) / (ksz + vsz + toc_size)) *
		    toc_size;
	} else {
		want = ((nentries + 7) / 8) * 8 * toc_size;
		if (want < 8 * toc_size)
			want = 8 * toc_size;
	}
	if (want < min_len)
		want = min_len;

	for (uint32_t i = 0; i < nentries; i++)
		used += (uint64_t)entries[i].key_len + entries[i].val_len;
	if (used + hdr >= data_end)
		return min_len;
	avail = data_end - hdr - (uint32_t)used;
	if (want > avail) {
		want = (avail / toc_size) * toc_size;
		if (want < min_len)
			want = min_len;
	}
	return want;
}

static int
apfs_btree_write_node_entries(struct apfsmount *amp, void *node_buf, uint16_t flags,
    uint16_t level, const struct apfs_btree_entry_ref *entries, uint32_t nentries,
    const btree_info_t *info)
{
	btree_node_phys_t *node = (btree_node_phys_t *)node_buf;
	memset(node_buf, 0, amp->am_block_size);
	node->btn_flags = htole16(flags);
	node->btn_level = htole16(level);
	node->btn_nkeys = htole32(nentries);

	uint32_t table_len = apfs_btree_table_len(amp, flags, entries, nentries,
	    info);
	node->btn_table_space_off = htole16(0);
	node->btn_table_space_len = htole16(table_len);

	uint8_t *data = (uint8_t *)node + sizeof(*node);
	uint32_t key_area_start = sizeof(*node) + table_len;
	uint32_t data_end = amp->am_block_size - ((flags & BTNODE_ROOT) ? sizeof(btree_info_t) : 0);
	uint32_t curr_key_off = 0;
	uint32_t curr_val_off = 0;

	for (uint32_t i = 0; i < nentries; i++) {
		if (key_area_start > data_end ||
		    curr_key_off > data_end - key_area_start ||
		    entries[i].key_len > data_end - key_area_start - curr_key_off ||
		    curr_val_off > data_end ||
		    entries[i].val_len > data_end - curr_val_off ||
		    curr_val_off + entries[i].val_len > data_end - key_area_start - curr_key_off - entries[i].key_len) {
			return ENOSPC;
		}

		memcpy((uint8_t *)node + key_area_start + curr_key_off, entries[i].key, entries[i].key_len);
		curr_val_off += entries[i].val_len;
		memcpy((uint8_t *)node + data_end - curr_val_off, entries[i].val, entries[i].val_len);

		if (flags & BTNODE_FIXED_KV_SIZE) {
			btree_toc_fixed_entry_t *toc = (btree_toc_fixed_entry_t *)(data);
			toc[i].key_off = htole16(curr_key_off);
			toc[i].val_off = htole16(curr_val_off);
		} else {
			btree_toc_entry_t *toc = (btree_toc_entry_t *)(data);
			toc[i].key_off = htole16(curr_key_off);
			toc[i].key_len = htole16(entries[i].key_len);
			toc[i].val_off = htole16(curr_val_off);
			toc[i].val_len = htole16(entries[i].val_len);
		}

		curr_key_off += entries[i].key_len;
	}

	/*
	 * Free-space bookkeeping. The shared gap sits between the packed keys
	 * and the lowest value; its offset counts from the start of the key
	 * area. Both free lists are empty, which the spec writes as an
	 * invalid offset with zero length. macOS checks that the table, keys,
	 * free space and values add up to the node size.
	 */
	node->btn_free_space_off = htole16(curr_key_off);
	node->btn_free_space_len = htole16(data_end - key_area_start -
	    curr_key_off - curr_val_off);
	node->btn_key_free_list_off = htole16(BTOFF_INVALID);
	node->btn_key_free_list_len = htole16(0);
	node->btn_val_free_list_off = htole16(BTOFF_INVALID);
	node->btn_val_free_list_len = htole16(0);

	if (flags & BTNODE_ROOT) {
		btree_info_t *rinfo = (btree_info_t *)((char *)node + amp->am_block_size - sizeof(btree_info_t));
		memcpy(rinfo, info, sizeof(*rinfo));
	}

	return 0;
}
/* APFS_BTN_END */

/*
 * Queue a tree node block that a copy-on-write update replaced. The block
 * still belongs to the previous checkpoint, so the space manager releases it
 * only after that checkpoint is gone. The queue grows on demand and spills
 * into the next transaction, so the block is never dropped.
 */
static int
apfs_btree_free_old_node(apfs_tx_t *tx, apfs_paddr_t paddr)
{
	int error;

	if (paddr == 0)
		return 0;
	error = apfs_free_queue_add(tx, paddr, 1);
	if (error != 0)
		printf("apfs: btree xid=0x%llx cannot free old node block "
		    "%lld error=%d\n", (unsigned long long)tx->tx_xid,
		    (long long)paddr, error);
	return error;
}

/* Queue the old blocks of path entries [first, last] for freeing. */
static int
apfs_btree_free_path_nodes(apfs_tx_t *tx, const apfs_btree_path_t *path,
    uint32_t first, uint32_t last)
{
	int error;

	for (uint32_t d = first; d <= last; d++) {
		error = apfs_btree_free_old_node(tx, path->bp_entries[d].pe_paddr);
		if (error != 0)
			return error;
	}
	return 0;
}

/* APFS_OMP_BEGIN: cut out and tested by tests/fs/apfs/run_t_omap_prune.sh */
/*
 * The entry array of a node rewrite. A node that loses its last record has
 * no entries, and kmem_alloc and kmem_free must never be given a size of
 * zero (the kernel asserts on it), so an empty array is NULL. Every user
 * of the array already accepts NULL for a count of zero.
 */
static struct apfs_btree_entry_ref *
apfs_btree_entries_alloc(uint32_t count)
{
	if (count == 0)
		return NULL;
	return kmem_alloc(sizeof(struct apfs_btree_entry_ref) * count,
	    KM_SLEEP);
}

static void
apfs_btree_free_entry_refs(struct apfs_btree_entry_ref *entries, uint32_t count)
{
	if (entries == NULL)
		return;
	for (uint32_t k = 0; k < count; k++) {
		if (entries[k].key != NULL && entries[k].key_len > 0)
			kmem_free(entries[k].key, entries[k].key_len);
		if (entries[k].val != NULL && entries[k].val_len > 0)
			kmem_free(entries[k].val, entries[k].val_len);
	}
	kmem_free(entries, sizeof(*entries) * count);
}

/*
 * Raise the longest key and value recorded in a root's btree_info. The spec
 * defines them as the longest ever stored, so they never shrink; fsck_apfs
 * rejects a root whose longest key is shorter than a key in the tree
 * ("invalid btn_btree.bt_longest_key").
 */
static void
apfs_btree_info_note(btree_info_t *info, size_t key_len, size_t val_len)
{
	if (key_len > le32toh(info->bt_longest_key))
		info->bt_longest_key = htole32((uint32_t)key_len);
	if (val_len > le32toh(info->bt_longest_val))
		info->bt_longest_val = htole32((uint32_t)val_len);
}

/*
 * The oid for a rewritten tree node. A node of an object-map-mapped tree
 * keeps its virtual oid. A node of a physical tree (the object map tree
 * itself) is named by the block it lives in, and macOS rejects the
 * container ("wrong object - wanted oid X ... got oid Y") when the oid in
 * the header differs from the address the node was read from. Every
 * copy-on-write rewrite moves a node, so it must be re-stamped.
 */
static oid_t
apfs_btree_node_oid(uint32_t tree_flags, oid_t omap_oid, oid_t tree_oid,
    oid_t virt_oid, apfs_paddr_t paddr)
{
	if ((tree_flags & BTREE_PHYSICAL) == 0 && omap_oid != 0 &&
	    tree_oid != omap_oid)
		return virt_oid;
	return (oid_t)paddr;
}

/*
 * The oid of a node that this transaction creates (a split makes new ones).
 * A node of the object map's own tree is a physical object, so its oid is
 * its block address. A node of a tree that the object map maps is a virtual
 * object: its oid comes from the container's nx_next_oid, which starts at
 * 1024 and is a separate namespace from the inode numbers of
 * apfs_next_obj_id. macOS keeps every volume object map oid below nx_next_oid
 * (twogiga.img: nx_next_oid 1042, object map oids 1028 to 1041). Object map
 * records for oids that are block addresses made it reject the checkpoint
 * (omap_recent_sanity_callback). apfs_tx_abort restores nx_next_oid.
 */
static int
apfs_btree_new_oid(apfs_tx_t *tx, oid_t omap_oid, uint32_t tree_flags,
    oid_t tree_oid, apfs_paddr_t paddr, oid_t *oidp)
{
	struct apfsmount *amp = tx->tx_amp;
	oid_t next;

	if ((tree_flags & BTREE_PHYSICAL) != 0 || omap_oid == 0 ||
	    tree_oid == omap_oid) {
		*oidp = (oid_t)paddr;
		return 0;
	}
	next = le64toh(amp->am_nx.nx_next_oid);
	if (next < 1024 || next == UINT64_MAX) {
		printf("apfs: DATA NOT WRITTEN: btree xid=0x%llx container "
		    "nx_next_oid %llu is not usable for a new node\n",
		    (unsigned long long)tx->tx_xid, (unsigned long long)next);
		return EINVAL;
	}
	amp->am_nx.nx_next_oid = htole64(next + 1);
	*oidp = next;
	return 0;
}
/* APFS_OMP_END */

/*
 * A leaf below the root of an object-map-mapped tree is republished through
 * the object map alone, so the root's btree_info key count is not touched.
 * Copy the root to a new block with the key count changed by delta (+1 for
 * an insert, -1 for a delete) and publish it at the transaction XID. The
 * longest key and value are raised to the sizes given.
 */
static int
apfs_btree_root_adjust_key(apfs_tx_t *tx, oid_t omap_oid, uint32_t tree_flags,
    oid_t root_oid, apfs_paddr_t root_paddr, int delta, size_t key_len,
    size_t val_len)
{
	uint64_t keys;
	struct apfsmount *amp = tx->tx_amp;
	struct buf *bp, *new_bp;
	btree_node_phys_t *node;
	btree_info_t *rinfo;
	apfs_paddr_t new_paddr;
	uint32_t type, subtype;
	int error;

	error = apfs_bread(amp, root_paddr, &bp);
	if (error != 0)
		return error;
	error = apfs_tx_alloc_block(tx, 1, &new_paddr);
	if (error != 0) {
		brelse(bp, 0);
		return error;
	}
	error = apfs_getblk(amp, new_paddr, &new_bp);
	if (error != 0) {
		brelse(bp, 0);
		return error;
	}
	memcpy(new_bp->b_data, bp->b_data, amp->am_block_size);
	brelse(bp, 0);

	node = (btree_node_phys_t *)new_bp->b_data;
	rinfo = (btree_info_t *)((char *)node + amp->am_block_size -
	    sizeof(*rinfo));
	keys = le64toh(rinfo->bt_key_count);
	if (delta < 0)
		keys = (keys > 0) ? keys - 1 : 0;
	else
		keys += 1;
	rinfo->bt_key_count = htole64(keys);
	apfs_btree_info_note(rinfo, key_len, val_len);
	type = le32toh(node->btn_o.o_type);
	subtype = le32toh(node->btn_o.o_subtype);
	apfs_obj_init(&node->btn_o, root_oid, tx->tx_xid, type, subtype);
	apfs_obj_set_cksum(amp, node);
	error = apfs_bwrite(amp, new_paddr, new_bp);
	if (error != 0)
		return error;

	error = apfs_btree_update_mapping(tx, omap_oid, tree_flags, root_oid,
	    new_paddr, type, subtype);
	if (error != 0)
		return error;

	return apfs_btree_free_old_node(tx, root_paddr);
}

/* B-Tree Insertion with COW Cascade & Node Splitting */
int
apfs_btree_insert_record(apfs_tx_t *tx, oid_t omap_oid, oid_t *tree_oid,
    const void *key, size_t key_len, const void *val, size_t val_len)
{
	struct apfsmount *amp;
	apfs_paddr_t root_paddr, curr_paddr;
	apfs_btree_path_t path;
	struct buf *bp;
	btree_info_t info;
	uint32_t tree_flags = 0;
	int error;

	if (tx == NULL || tx->tx_amp == NULL || tree_oid == NULL ||
	    key == NULL || val == NULL)
		return EINVAL;

	amp = tx->tx_amp;
	if (omap_oid != 0 && *tree_oid != omap_oid) {
		error = apfs_omap_lookup_internal(amp, tx, omap_oid, *tree_oid,
		    tx->tx_xid, &root_paddr);
		if (error != 0)
			return error;
	} else {
		root_paddr = (apfs_paddr_t)*tree_oid;
	}

	memset(&path, 0, sizeof(path));
	curr_paddr = root_paddr;
	oid_t curr_oid = *tree_oid;

	/* 1. Navigate from root to leaf, recording path */
	while (curr_paddr != 0 && path.bp_depth < APFS_BTREE_MAX_DEPTH) {
		error = apfs_bread(amp, curr_paddr, &bp);
		if (error != 0)
			return error;

		btree_node_phys_t *node = (btree_node_phys_t *)bp->b_data;
		uint16_t flags = le16toh(node->btn_flags);
		uint16_t level = le16toh(node->btn_level);
		uint32_t nkeys = le32toh(node->btn_nkeys);

		if (path.bp_depth == 0) {
			if ((flags & BTNODE_ROOT) == 0) {
				brelse(bp, 0);
				return EINVAL;
			}
			memcpy(&info, (char *)node + amp->am_block_size - sizeof(info), sizeof(info));
			tree_flags = le32toh(info.bt_flags);
			error = apfs_key_validate(key, key_len,
			    (flags & BTNODE_FIXED_KV_SIZE) ? OBJ_OMAP : OBJ_FSTREE,
			    false);
			if (error != 0) {
				brelse(bp, 0);
				return error;
			}
			apfs_btree_info_note(&info, key_len, val_len);
		}

		path.bp_entries[path.bp_depth].pe_paddr = curr_paddr;
		path.bp_entries[path.bp_depth].pe_oid = curr_oid;
		path.bp_entries[path.bp_depth].pe_flags = flags;

		if (level == 0 || (flags & BTNODE_LEAF) != 0) {
			/* Leaf node found: find insertion index */
			uint32_t ins_idx = nkeys;
			bool is_replace = false;
			for (uint32_t i = 0; i < nkeys; i++) {
				const void *k_ptr, *v_ptr;
				size_t k_len, v_len;
				error = apfs_btree_entry(amp, node, &info, i, &k_ptr, &k_len, &v_ptr, &v_len);
				if (error != 0) {
					brelse(bp, 0);
					return error;
				}
				uint32_t subtype = (tree_flags & BTREE_HASHED) ? APFS_TYPE_ANY :
				    ((flags & BTNODE_FIXED_KV_SIZE) ? OBJ_OMAP : OBJ_FSTREE);
				int cmp;
				error = apfs_key_compare(amp, subtype, key, key_len,
				    k_ptr, k_len, 0, &cmp);
				if (error != 0) {
					brelse(bp, 0);
					return error;
				}
				if (cmp == 0) {
					ins_idx = i;
					is_replace = true;
					break;
				} else if (cmp < 0) {
					ins_idx = i;
					break;
				}
			}
			path.bp_entries[path.bp_depth].pe_idx = ins_idx;
			path.bp_entries[path.bp_depth].pe_flags = flags | (is_replace ? 0x8000 : 0);
			path.bp_depth++;
			brelse(bp, 0);
			break;
		}

		/* Internal node: find child whose index key <= requested key */
		uint32_t child_idx = 0;
		for (uint32_t i = 0; i < nkeys; i++) {
			const void *k_ptr, *v_ptr;
			size_t k_len, v_len;
			error = apfs_btree_entry(amp, node, &info, i, &k_ptr, &k_len, &v_ptr, &v_len);
			if (error != 0) {
				brelse(bp, 0);
				return error;
			}
			uint32_t subtype = (flags & BTNODE_FIXED_KV_SIZE) ? OBJ_OMAP : OBJ_FSTREE;
			int cmp;
			error = apfs_key_compare(amp, subtype, key, key_len,
			    k_ptr, k_len, 0, &cmp);
			if (error != 0) {
				brelse(bp, 0);
				return error;
			}
			if (cmp >= 0)
				child_idx = i;
			else
				break;
		}

		path.bp_entries[path.bp_depth].pe_idx = child_idx;
		const void *k_ptr, *v_ptr;
		size_t k_len, v_len;
		error = apfs_btree_entry(amp, node, &info, child_idx, &k_ptr, &k_len, &v_ptr, &v_len);
		if (error != 0) {
			brelse(bp, 0);
			return error;
		}

		oid_t child_oid = le64toh(*(const oid_t *)v_ptr);
		brelse(bp, 0);

		curr_oid = child_oid;
		error = apfs_btree_resolve_child(amp, omap_oid, tx, tx->tx_xid,
		    tree_flags, child_oid, &curr_paddr);
		if (error != 0)
			return error;

		path.bp_depth++;
	}

	if (path.bp_depth == 0)
		return EINVAL;

	/* 2. Insert into leaf node with Copy-on-Write and Node Splitting */
	uint32_t leaf_depth = path.bp_depth - 1;
	apfs_paddr_t old_leaf_paddr = path.bp_entries[leaf_depth].pe_paddr;
	oid_t leaf_oid = path.bp_entries[leaf_depth].pe_oid;
	uint32_t ins_idx = path.bp_entries[leaf_depth].pe_idx;

	error = apfs_bread(amp, old_leaf_paddr, &bp);
	if (error != 0)
		return error;

	btree_node_phys_t *old_leaf = (btree_node_phys_t *)bp->b_data;
	bool is_replace = (path.bp_entries[leaf_depth].pe_flags & 0x8000) != 0;
	uint16_t leaf_flags = le16toh(old_leaf->btn_flags) & ~0x8000;
	uint32_t old_nkeys = le32toh(old_leaf->btn_nkeys);
	uint32_t leaf_type = le32toh(old_leaf->btn_o.o_type);
	uint32_t leaf_subtype = le32toh(old_leaf->btn_o.o_subtype);
	uint32_t new_nkeys = is_replace ? old_nkeys : (old_nkeys + 1);

	struct apfs_btree_entry_ref *all_entries = kmem_alloc(sizeof(*all_entries) * new_nkeys, KM_SLEEP);
	for (uint32_t i = 0; i < new_nkeys; i++) {
		const void *k_ptr, *v_ptr;
		size_t k_sz, v_sz;
		if (i == ins_idx) {
			k_ptr = key;
			k_sz = key_len;
			v_ptr = val;
			v_sz = val_len;
		} else {
			uint32_t src_i = is_replace ? i : ((i < ins_idx) ? i : i - 1);
			error = apfs_btree_entry(amp, old_leaf, &info, src_i,
			    &k_ptr, &k_sz, &v_ptr, &v_sz);
			if (error != 0) {
				brelse(bp, 0);
				apfs_btree_free_entry_refs(all_entries, i);
				return error;
			}
		}
		void *k_copy = kmem_alloc(k_sz, KM_SLEEP);
		memcpy(k_copy, k_ptr, k_sz);
		all_entries[i].key = k_copy;
		all_entries[i].key_len = k_sz;

		void *v_copy = kmem_alloc(v_sz, KM_SLEEP);
		memcpy(v_copy, v_ptr, v_sz);
		all_entries[i].val = v_copy;
		all_entries[i].val_len = v_sz;
	}
	brelse(bp, 0);

	btree_info_t new_info = info;
	if (!is_replace)
		new_info.bt_key_count = htole64(le64toh(info.bt_key_count) + 1);

	apfs_paddr_t new_leaf_paddr;
	error = apfs_tx_alloc_block(tx, 1, &new_leaf_paddr);
	if (error != 0) {
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		return error;
	}

	struct buf *new_bp;
	error = apfs_getblk(amp, new_leaf_paddr, &new_bp);
	if (error != 0) {
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		return error;
	}

	int write_err = apfs_btree_write_node_entries(amp, new_bp->b_data, leaf_flags,
	    le16toh(old_leaf->btn_level), all_entries, new_nkeys, &new_info);

	if (write_err == 0) {
		/* Node fits without split */
		btree_node_phys_t *new_leaf = (btree_node_phys_t *)new_bp->b_data;
		leaf_type = (leaf_type & ~OBJECT_TYPE_MASK) |
		    ((leaf_flags & BTNODE_ROOT) ? OBJ_BTREE : OBJ_BTREE_NODE);
		apfs_obj_init(&new_leaf->btn_o,
		    apfs_btree_node_oid(tree_flags, omap_oid, *tree_oid,
		    leaf_oid, new_leaf_paddr), tx->tx_xid, leaf_type,
		    leaf_subtype);
		apfs_obj_set_cksum(amp, new_leaf);
		error = apfs_bwrite(amp, new_leaf_paddr, new_bp);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		if ((tree_flags & BTREE_PHYSICAL) == 0 && omap_oid != 0 &&
		    *tree_oid != omap_oid) {
			error = apfs_btree_update_mapping(tx, omap_oid,
			    tree_flags, leaf_oid, new_leaf_paddr, leaf_type,
			    leaf_subtype);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			if (error != 0)
				return error;
			error = apfs_btree_free_old_node(tx, old_leaf_paddr);
			if (error != 0)
				return error;
			if (leaf_depth > 0 && !is_replace)
				error = apfs_btree_root_adjust_key(tx, omap_oid,
				    tree_flags, path.bp_entries[0].pe_oid,
				    path.bp_entries[0].pe_paddr, 1, key_len,
				    val_len);
			return error;
		}

		/* Physical tree: propagate up the path stack if internal nodes exist */
		apfs_paddr_t child_paddr = new_leaf_paddr;
		for (int d = (int)leaf_depth - 1; d >= 0; d--) {
			apfs_paddr_t old_parent_paddr = path.bp_entries[d].pe_paddr;
			uint32_t p_child_idx = path.bp_entries[d].pe_idx;

			error = apfs_bread(amp, old_parent_paddr, &bp);
			if (error != 0) {
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			btree_node_phys_t *old_parent = (btree_node_phys_t *)bp->b_data;
			uint16_t p_flags = le16toh(old_parent->btn_flags);
			uint32_t parent_type = le32toh(old_parent->btn_o.o_type);
			uint32_t parent_subtype = le32toh(old_parent->btn_o.o_subtype);

			apfs_paddr_t new_parent_paddr;
			error = apfs_tx_alloc_block(tx, 1, &new_parent_paddr);
			if (error != 0) {
				brelse(bp, 0);
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			error = apfs_getblk(amp, new_parent_paddr, &new_bp);
			if (error != 0) {
				brelse(bp, 0);
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			btree_node_phys_t *new_parent = (btree_node_phys_t *)new_bp->b_data;
			memcpy(new_parent, old_parent, amp->am_block_size);
			brelse(bp, 0);

			uint32_t p_data_end = amp->am_block_size - ((p_flags & BTNODE_ROOT) ? sizeof(btree_info_t) : 0);
			uint8_t *p_data = (uint8_t *)new_parent + sizeof(*new_parent);
			uint32_t p_table_off = le16toh(new_parent->btn_table_space_off);

			if (p_flags & BTNODE_FIXED_KV_SIZE) {
				btree_toc_fixed_entry_t *toc = (btree_toc_fixed_entry_t *)(p_data + p_table_off);
				uint32_t v_off = le16toh(toc[p_child_idx].val_off);
				oid_t *val_ptr = (oid_t *)((uint8_t *)new_parent + p_data_end - v_off);
				*val_ptr = htole64((uint64_t)child_paddr);
			} else {
				btree_toc_entry_t *toc = (btree_toc_entry_t *)(p_data + p_table_off);
				uint32_t v_off = le16toh(toc[p_child_idx].val_off);
				oid_t *val_ptr = (oid_t *)((uint8_t *)new_parent + p_data_end - v_off);
				*val_ptr = htole64((uint64_t)child_paddr);
			}

			if (p_flags & BTNODE_ROOT) {
				btree_info_t *p_info = (btree_info_t *)((char *)new_parent + amp->am_block_size - sizeof(btree_info_t));
				if (!is_replace)
					p_info->bt_key_count = htole64(le64toh(p_info->bt_key_count) + 1);
				apfs_btree_info_note(p_info, key_len, val_len);
			}

			parent_type = (parent_type & ~OBJECT_TYPE_MASK) |
			    ((p_flags & BTNODE_ROOT) ? OBJ_BTREE : OBJ_BTREE_NODE);
			apfs_obj_init(&new_parent->btn_o, (oid_t)new_parent_paddr,
			    tx->tx_xid, parent_type, parent_subtype);
			apfs_obj_set_cksum(amp, new_parent);

			error = apfs_bwrite(amp, new_parent_paddr, new_bp);
			if (error != 0) {
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			child_paddr = new_parent_paddr;
		}

		*tree_oid = (oid_t)child_paddr;
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		/* Every node on the path was copied; queue the old ones. */
		return apfs_btree_free_path_nodes(tx, &path, 0, leaf_depth);
	}

	/* 4. Split node */
	uint32_t mid = new_nkeys / 2;
	if (leaf_flags & BTNODE_ROOT) {
		/* Root split: allocate left, right, and new root */
		brelse(new_bp, 0);

		apfs_paddr_t left_paddr, right_paddr, new_root_paddr;
		error = apfs_tx_alloc_block(tx, 1, &left_paddr);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}
		error = apfs_tx_alloc_block(tx, 1, &right_paddr);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}
		error = apfs_tx_alloc_block(tx, 1, &new_root_paddr);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		/* The two halves are new nodes: virtual oids in a virtual tree */
		oid_t left_oid, right_oid;
		error = apfs_btree_new_oid(tx, omap_oid, tree_flags, *tree_oid,
		    left_paddr, &left_oid);
		if (error == 0)
			error = apfs_btree_new_oid(tx, omap_oid, tree_flags,
			    *tree_oid, right_paddr, &right_oid);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		struct buf *left_bp, *right_bp, *root_bp;
		error = apfs_getblk(amp, left_paddr, &left_bp);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}
		error = apfs_getblk(amp, right_paddr, &right_bp);
		if (error != 0) {
			brelse(left_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}
		error = apfs_getblk(amp, new_root_paddr, &root_bp);
		if (error != 0) {
			brelse(left_bp, 0);
			brelse(right_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		uint16_t child_flags = (leaf_flags & ~BTNODE_ROOT) | BTNODE_LEAF;
		uint32_t child_type = (leaf_type & ~OBJECT_TYPE_MASK) | OBJ_BTREE_NODE;

		apfs_btree_write_node_entries(amp, left_bp->b_data, child_flags, 0,
		    &all_entries[0], mid, NULL);
		apfs_obj_init(&((btree_node_phys_t *)left_bp->b_data)->btn_o,
		    left_oid, tx->tx_xid, child_type, leaf_subtype);
		apfs_obj_set_cksum(amp, left_bp->b_data);
		error = apfs_bwrite(amp, left_paddr, left_bp);
		if (error != 0) {
			brelse(right_bp, 0);
			brelse(root_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		apfs_btree_write_node_entries(amp, right_bp->b_data, child_flags, 0,
		    &all_entries[mid], new_nkeys - mid, NULL);
		apfs_obj_init(&((btree_node_phys_t *)right_bp->b_data)->btn_o,
		    right_oid, tx->tx_xid, child_type, leaf_subtype);
		apfs_obj_set_cksum(amp, right_bp->b_data);
		error = apfs_bwrite(amp, right_paddr, right_bp);
		if (error != 0) {
			brelse(root_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}
		error = apfs_btree_update_mapping(tx, omap_oid, tree_flags,
		    left_oid, left_paddr, child_type, leaf_subtype);
		if (error == 0)
			error = apfs_btree_update_mapping(tx, omap_oid, tree_flags,
			    right_oid, right_paddr, child_type,
			    leaf_subtype);
		if (error != 0) {
			brelse(root_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		/* Elevate root */
		btree_info_t root_info = info;
		root_info.bt_node_count = htole64(le64toh(info.bt_node_count) + 2);
		if (!is_replace)
			root_info.bt_key_count = htole64(le64toh(info.bt_key_count) + 1);

		oid_t left_val = htole64((uint64_t)left_oid);
		oid_t right_val = htole64((uint64_t)right_oid);

		struct apfs_btree_entry_ref root_entries[2];
		root_entries[0].key = all_entries[0].key;
		root_entries[0].key_len = all_entries[0].key_len;
		root_entries[0].val = &left_val;
		root_entries[0].val_len = sizeof(left_val);

		root_entries[1].key = all_entries[mid].key;
		root_entries[1].key_len = all_entries[mid].key_len;
		root_entries[1].val = &right_val;
		root_entries[1].val_len = sizeof(right_val);

		uint16_t root_flags = (leaf_flags & ~BTNODE_LEAF) | BTNODE_ROOT;
		uint32_t r_type = (leaf_type & ~OBJECT_TYPE_MASK) | OBJ_BTREE;

		apfs_btree_write_node_entries(amp, root_bp->b_data, root_flags, 1,
		    root_entries, 2, &root_info);
		apfs_obj_init(&((btree_node_phys_t *)root_bp->b_data)->btn_o,
		    (tree_flags & BTREE_PHYSICAL) != 0 ?
		    (oid_t)new_root_paddr : *tree_oid, tx->tx_xid, r_type,
		    leaf_subtype);
		apfs_obj_set_cksum(amp, root_bp->b_data);
		error = apfs_bwrite(amp, new_root_paddr, root_bp);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		if ((tree_flags & BTREE_PHYSICAL) != 0) {
			*tree_oid = (oid_t)new_root_paddr;
			error = 0;
		} else if (omap_oid != 0 && *tree_oid != omap_oid) {
			error = apfs_btree_update_mapping(tx, omap_oid, tree_flags,
			    *tree_oid, new_root_paddr, r_type, leaf_subtype);
		} else {
			error = EINVAL;
		}
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		if (error != 0)
			return error;
		/*
		 * The old root is replaced, and new_leaf_paddr was allocated
		 * for the unsplit copy but never written or referenced.
		 */
		error = apfs_btree_free_old_node(tx, old_leaf_paddr);
		if (error != 0)
			return error;
		return apfs_btree_free_old_node(tx, new_leaf_paddr);
	} else {
		/* Non-root leaf split */
		apfs_paddr_t left_paddr = new_leaf_paddr;
		apfs_paddr_t right_paddr;
		error = apfs_tx_alloc_block(tx, 1, &right_paddr);
		if (error != 0) {
			brelse(new_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		/*
		 * The left half replaces the old leaf and keeps its oid; the
		 * right half is a new node and takes a new virtual oid.
		 */
		oid_t left_oid = apfs_btree_node_oid(tree_flags, omap_oid,
		    *tree_oid, leaf_oid, left_paddr);
		oid_t right_oid;
		error = apfs_btree_new_oid(tx, omap_oid, tree_flags, *tree_oid,
		    right_paddr, &right_oid);
		if (error != 0) {
			brelse(new_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		struct buf *right_bp;
		error = apfs_getblk(amp, right_paddr, &right_bp);
		if (error != 0) {
			brelse(new_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		uint16_t child_flags = (leaf_flags & ~BTNODE_ROOT) | BTNODE_LEAF;
		uint32_t child_type = (leaf_type & ~OBJECT_TYPE_MASK) | OBJ_BTREE_NODE;

		apfs_btree_write_node_entries(amp, new_bp->b_data, child_flags, 0,
		    &all_entries[0], mid, NULL);
		apfs_obj_init(&((btree_node_phys_t *)new_bp->b_data)->btn_o,
		    left_oid, tx->tx_xid, child_type, leaf_subtype);
		apfs_obj_set_cksum(amp, new_bp->b_data);
		error = apfs_bwrite(amp, left_paddr, new_bp);
		if (error != 0) {
			brelse(right_bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		apfs_btree_write_node_entries(amp, right_bp->b_data, child_flags, 0,
		    &all_entries[mid], new_nkeys - mid, NULL);
		apfs_obj_init(&((btree_node_phys_t *)right_bp->b_data)->btn_o,
		    right_oid, tx->tx_xid, child_type, leaf_subtype);
		apfs_obj_set_cksum(amp, right_bp->b_data);
		error = apfs_bwrite(amp, right_paddr, right_bp);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}
		error = apfs_btree_update_mapping(tx, omap_oid, tree_flags,
		    left_oid, left_paddr, child_type, leaf_subtype);
		if (error == 0)
			error = apfs_btree_update_mapping(tx, omap_oid, tree_flags,
			    right_oid, right_paddr, child_type,
			    leaf_subtype);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		/* Propagate split up to parent */
		apfs_paddr_t child_paddr = left_paddr;
		oid_t child_oid = left_oid;
		oid_t split_right_oid = right_oid;
		void *split_pivot_key = kmem_alloc(all_entries[mid].key_len, KM_SLEEP);
		memcpy(split_pivot_key, all_entries[mid].key, all_entries[mid].key_len);
		size_t split_pivot_key_len = all_entries[mid].key_len;
		bool child_was_split = true;

		for (int d = (int)leaf_depth - 1; d >= 0; d--) {
			apfs_paddr_t old_parent_paddr = path.bp_entries[d].pe_paddr;
			uint32_t p_child_idx = path.bp_entries[d].pe_idx;

			error = apfs_bread(amp, old_parent_paddr, &bp);
			if (error != 0) {
				kmem_free(split_pivot_key, split_pivot_key_len);
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			btree_node_phys_t *old_parent = (btree_node_phys_t *)bp->b_data;
			uint16_t p_flags = le16toh(old_parent->btn_flags);
			uint16_t p_level = le16toh(old_parent->btn_level);
			uint32_t p_nkeys = le32toh(old_parent->btn_nkeys);
			uint32_t parent_type = le32toh(old_parent->btn_o.o_type);
			uint32_t parent_subtype = le32toh(old_parent->btn_o.o_subtype);

			uint32_t new_p_nkeys = p_nkeys + (child_was_split ? 1 : 0);
			struct apfs_btree_entry_ref *p_entries = kmem_alloc(sizeof(*p_entries) * new_p_nkeys, KM_SLEEP);

			oid_t left_val = htole64((uint64_t)child_oid);
			oid_t right_val = htole64((uint64_t)split_right_oid);

			for (uint32_t j = 0; j < new_p_nkeys; j++) {
				const void *k_ptr, *v_ptr;
				size_t k_sz, v_sz;
				if (j < p_child_idx) {
					apfs_btree_entry(amp, old_parent, &info, j, &k_ptr, &k_sz, &v_ptr, &v_sz);
				} else if (j == p_child_idx) {
					apfs_btree_entry(amp, old_parent, &info, j, &k_ptr, &k_sz, &v_ptr, &v_sz);
					v_ptr = &left_val;
					v_sz = sizeof(left_val);
				} else if (child_was_split && j == p_child_idx + 1) {
					k_ptr = split_pivot_key;
					k_sz = split_pivot_key_len;
					v_ptr = &right_val;
					v_sz = sizeof(right_val);
				} else {
					uint32_t src_j = child_was_split ? j - 1 : j;
					apfs_btree_entry(amp, old_parent, &info, src_j, &k_ptr, &k_sz, &v_ptr, &v_sz);
				}
				void *k_copy = kmem_alloc(k_sz, KM_SLEEP);
				memcpy(k_copy, k_ptr, k_sz);
				p_entries[j].key = k_copy;
				p_entries[j].key_len = k_sz;
				void *v_copy = kmem_alloc(v_sz, KM_SLEEP);
				memcpy(v_copy, v_ptr, v_sz);
				p_entries[j].val = v_copy;
				p_entries[j].val_len = v_sz;
			}
			brelse(bp, 0);

			apfs_paddr_t new_p_paddr;
			error = apfs_tx_alloc_block(tx, 1, &new_p_paddr);
			if (error != 0) {
				apfs_btree_free_entry_refs(p_entries, new_p_nkeys);
				kmem_free(split_pivot_key, split_pivot_key_len);
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			struct buf *new_p_bp;
			error = apfs_getblk(amp, new_p_paddr, &new_p_bp);
			if (error != 0) {
				apfs_btree_free_entry_refs(p_entries, new_p_nkeys);
				kmem_free(split_pivot_key, split_pivot_key_len);
				apfs_btree_free_entry_refs(all_entries, new_nkeys);
				return error;
			}

			btree_info_t p_info = info;
			p_info.bt_node_count = htole64(le64toh(info.bt_node_count) + 1);
			if (!is_replace)
				p_info.bt_key_count = htole64(le64toh(info.bt_key_count) + 1);

			int p_write_err = apfs_btree_write_node_entries(amp, new_p_bp->b_data,
			    p_flags, p_level, p_entries, new_p_nkeys, &p_info);

			if (p_write_err == 0) {
				btree_node_phys_t *new_parent = (btree_node_phys_t *)new_p_bp->b_data;
				parent_type = (parent_type & ~OBJECT_TYPE_MASK) |
				    ((p_flags & BTNODE_ROOT) ? OBJ_BTREE : OBJ_BTREE_NODE);
				/* A copied parent keeps its virtual oid */
				oid_t parent_oid = apfs_btree_node_oid(tree_flags,
				    omap_oid, *tree_oid, path.bp_entries[d].pe_oid,
				    new_p_paddr);
				apfs_obj_init(&new_parent->btn_o, parent_oid,
				    tx->tx_xid, parent_type, parent_subtype);
				apfs_obj_set_cksum(amp, new_parent);
				error = apfs_bwrite(amp, new_p_paddr, new_p_bp);
				if (error != 0) {
					apfs_btree_free_entry_refs(p_entries,
					    new_p_nkeys);
					kmem_free(split_pivot_key,
					    split_pivot_key_len);
					apfs_btree_free_entry_refs(all_entries,
					    new_nkeys);
					return error;
				}
				if ((p_flags & BTNODE_ROOT) == 0) {
					error = apfs_btree_update_mapping(tx,
					    omap_oid, tree_flags,
					    parent_oid, new_p_paddr,
					    parent_type, parent_subtype);
					if (error != 0) {
						apfs_btree_free_entry_refs(p_entries,
						    new_p_nkeys);
						kmem_free(split_pivot_key,
						    split_pivot_key_len);
						apfs_btree_free_entry_refs(all_entries,
						    new_nkeys);
						return error;
					}
				}

				child_paddr = new_p_paddr;
				child_oid = parent_oid;
				child_was_split = false;
				apfs_btree_free_entry_refs(p_entries, new_p_nkeys);
			} else {
				/* Parent also needs to split */
				brelse(new_p_bp, 0);

				uint32_t p_mid = new_p_nkeys / 2;
				if (p_flags & BTNODE_ROOT) {
					apfs_paddr_t p_left_paddr, p_right_paddr, p_root_paddr;
					oid_t p_left_oid, p_right_oid;
					struct buf *p_left_bp = NULL, *p_right_bp = NULL;
					struct buf *p_root_bp = NULL;

					error = apfs_tx_alloc_block(tx, 1, &p_left_paddr);
					if (error == 0)
						error = apfs_tx_alloc_block(tx, 1,
						    &p_right_paddr);
					if (error == 0)
						error = apfs_tx_alloc_block(tx, 1,
						    &p_root_paddr);
					/* Both halves are new nodes: new virtual oids */
					if (error == 0)
						error = apfs_btree_new_oid(tx, omap_oid,
						    tree_flags, *tree_oid, p_left_paddr,
						    &p_left_oid);
					if (error == 0)
						error = apfs_btree_new_oid(tx, omap_oid,
						    tree_flags, *tree_oid, p_right_paddr,
						    &p_right_oid);
					if (error == 0)
						error = apfs_getblk(amp, p_left_paddr,
						    &p_left_bp);
					if (error == 0)
						error = apfs_getblk(amp, p_right_paddr,
						    &p_right_bp);
					if (error == 0)
						error = apfs_getblk(amp, p_root_paddr,
						    &p_root_bp);
					if (error != 0) {
						if (p_left_bp != NULL)
							brelse(p_left_bp, 0);
						if (p_right_bp != NULL)
							brelse(p_right_bp, 0);
						apfs_btree_free_entry_refs(p_entries,
						    new_p_nkeys);
						kmem_free(split_pivot_key,
						    split_pivot_key_len);
						apfs_btree_free_entry_refs(all_entries,
						    new_nkeys);
						return error;
					}

					uint16_t p_child_flags = p_flags & ~BTNODE_ROOT;
					uint32_t p_child_type = (parent_type & ~OBJECT_TYPE_MASK) | OBJ_BTREE_NODE;

					apfs_btree_write_node_entries(amp, p_left_bp->b_data, p_child_flags, p_level,
					    &p_entries[0], p_mid, NULL);
					apfs_obj_init(&((btree_node_phys_t *)p_left_bp->b_data)->btn_o,
					    p_left_oid, tx->tx_xid, p_child_type, parent_subtype);
					apfs_obj_set_cksum(amp, p_left_bp->b_data);
					error = apfs_bwrite(amp, p_left_paddr, p_left_bp);
					if (error != 0) {
						brelse(p_right_bp, 0);
						brelse(p_root_bp, 0);
						apfs_btree_free_entry_refs(p_entries,
						    new_p_nkeys);
						kmem_free(split_pivot_key,
						    split_pivot_key_len);
						apfs_btree_free_entry_refs(all_entries,
						    new_nkeys);
						return error;
					}

					apfs_btree_write_node_entries(amp, p_right_bp->b_data, p_child_flags, p_level,
					    &p_entries[p_mid], new_p_nkeys - p_mid, NULL);
					apfs_obj_init(&((btree_node_phys_t *)p_right_bp->b_data)->btn_o,
					    p_right_oid, tx->tx_xid, p_child_type, parent_subtype);
					apfs_obj_set_cksum(amp, p_right_bp->b_data);
					error = apfs_bwrite(amp, p_right_paddr, p_right_bp);
					if (error != 0) {
						brelse(p_root_bp, 0);
						apfs_btree_free_entry_refs(p_entries,
						    new_p_nkeys);
						kmem_free(split_pivot_key,
						    split_pivot_key_len);
						apfs_btree_free_entry_refs(all_entries,
						    new_nkeys);
						return error;
					}
					error = apfs_btree_update_mapping(tx, omap_oid,
					    tree_flags, p_left_oid,
					    p_left_paddr, p_child_type,
					    parent_subtype);
					if (error == 0)
						error = apfs_btree_update_mapping(tx,
						    omap_oid, tree_flags,
						    p_right_oid,
						    p_right_paddr, p_child_type,
						    parent_subtype);
					if (error != 0) {
						brelse(p_root_bp, 0);
						apfs_btree_free_entry_refs(p_entries,
						    new_p_nkeys);
						kmem_free(split_pivot_key,
						    split_pivot_key_len);
						apfs_btree_free_entry_refs(all_entries,
						    new_nkeys);
						return error;
					}

					btree_info_t p_root_info = info;
					p_root_info.bt_node_count = htole64(le64toh(info.bt_node_count) + 3);
					if (!is_replace)
						p_root_info.bt_key_count = htole64(le64toh(info.bt_key_count) + 1);

					oid_t p_left_val = htole64((uint64_t)p_left_oid);
					oid_t p_right_val = htole64((uint64_t)p_right_oid);

					struct apfs_btree_entry_ref p_root_entries[2];
					p_root_entries[0].key = p_entries[0].key;
					p_root_entries[0].key_len = p_entries[0].key_len;
					p_root_entries[0].val = &p_left_val;
					p_root_entries[0].val_len = sizeof(p_left_val);

					p_root_entries[1].key = p_entries[p_mid].key;
					p_root_entries[1].key_len = p_entries[p_mid].key_len;
					p_root_entries[1].val = &p_right_val;
					p_root_entries[1].val_len = sizeof(p_right_val);

					uint16_t p_root_flags = (p_flags & ~BTNODE_LEAF) | BTNODE_ROOT;
					uint32_t p_r_type = (parent_type & ~OBJECT_TYPE_MASK) | OBJ_BTREE;

					apfs_btree_write_node_entries(amp, p_root_bp->b_data, p_root_flags, p_level + 1,
					    p_root_entries, 2, &p_root_info);
					apfs_obj_init(&((btree_node_phys_t *)p_root_bp->b_data)->btn_o,
					    (tree_flags & BTREE_PHYSICAL) != 0 ?
					    (oid_t)p_root_paddr : *tree_oid,
					    tx->tx_xid, p_r_type, parent_subtype);
					apfs_obj_set_cksum(amp, p_root_bp->b_data);
					error = apfs_bwrite(amp, p_root_paddr,
					    p_root_bp);
					if (error != 0) {
						apfs_btree_free_entry_refs(p_entries,
						    new_p_nkeys);
						kmem_free(split_pivot_key,
						    split_pivot_key_len);
						apfs_btree_free_entry_refs(all_entries,
						    new_nkeys);
						return error;
					}

					child_paddr = p_root_paddr;
					child_was_split = false;
				}
				apfs_btree_free_entry_refs(p_entries, new_p_nkeys);
			}
		}

		kmem_free(split_pivot_key, split_pivot_key_len);
		if (child_was_split) {
			/* Cannot publish the split; nothing was replaced. */
			printf("apfs: btree xid=0x%llx split of an interior "
			    "node is not supported\n",
			    (unsigned long long)tx->tx_xid);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return ENOSPC;
		}
		if ((tree_flags & BTREE_PHYSICAL) != 0) {
			*tree_oid = (oid_t)child_paddr;
			error = 0;
		} else if (omap_oid != 0 && *tree_oid != omap_oid) {
			uint32_t root_type = (leaf_type & ~OBJECT_TYPE_MASK) |
			    OBJ_BTREE;
			error = apfs_btree_update_mapping(tx, omap_oid,
			    tree_flags, *tree_oid, child_paddr, root_type,
			    leaf_subtype);
		} else {
			error = EINVAL;
		}
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		if (error != 0)
			return error;
		/* Every node on the path was copied; queue the old ones. */
		return apfs_btree_free_path_nodes(tx, &path, 0, leaf_depth);
	}
}

/* B-Tree Deletion with COW Cascade */
int
apfs_btree_remove_record(apfs_tx_t *tx, oid_t omap_oid, oid_t *tree_oid,
    const void *key, size_t key_len)
{
	struct apfsmount *amp;
	apfs_paddr_t root_paddr, curr_paddr;
	apfs_btree_path_t path;
	struct buf *bp;
	btree_info_t info;
	uint32_t tree_flags = 0;
	int error;

	if (tx == NULL || tx->tx_amp == NULL || tree_oid == NULL || key == NULL)
		return EINVAL;

	amp = tx->tx_amp;
	if (omap_oid != 0 && *tree_oid != omap_oid) {
		error = apfs_omap_lookup_internal(amp, tx, omap_oid, *tree_oid,
		    tx->tx_xid, &root_paddr);
		if (error != 0)
			return error;
	} else {
		root_paddr = (apfs_paddr_t)*tree_oid;
	}

	memset(&path, 0, sizeof(path));
	curr_paddr = root_paddr;
	oid_t curr_oid = *tree_oid;

	/* 1. Navigate from root to leaf, recording path */
	while (curr_paddr != 0 && path.bp_depth < APFS_BTREE_MAX_DEPTH) {
		error = apfs_bread(amp, curr_paddr, &bp);
		if (error != 0)
			return error;

		btree_node_phys_t *node = (btree_node_phys_t *)bp->b_data;
		uint16_t flags = le16toh(node->btn_flags);
		uint16_t level = le16toh(node->btn_level);
		uint32_t nkeys = le32toh(node->btn_nkeys);

		if (path.bp_depth == 0) {
			if ((flags & BTNODE_ROOT) == 0) {
				brelse(bp, 0);
				return EINVAL;
			}
			memcpy(&info, (char *)node + amp->am_block_size - sizeof(info), sizeof(info));
			tree_flags = le32toh(info.bt_flags);
		}

		path.bp_entries[path.bp_depth].pe_paddr = curr_paddr;
		path.bp_entries[path.bp_depth].pe_oid = curr_oid;
		path.bp_entries[path.bp_depth].pe_flags = flags;

		if (level == 0 || (flags & BTNODE_LEAF) != 0) {
			/* Leaf node found: search for matching key */
			uint32_t del_idx = nkeys;
			uint32_t subtype = (tree_flags & BTREE_HASHED) ? APFS_TYPE_ANY :
			    ((flags & BTNODE_FIXED_KV_SIZE) ? OBJ_OMAP : OBJ_FSTREE);

			for (uint32_t i = 0; i < nkeys; i++) {
				const void *k_ptr, *v_ptr;
				size_t k_len, v_len;
				error = apfs_btree_entry(amp, node, &info, i, &k_ptr, &k_len, &v_ptr, &v_len);
				if (error != 0) {
					brelse(bp, 0);
					return error;
				}
				int cmp;
				error = apfs_key_compare(amp, subtype, key, key_len,
				    k_ptr, k_len, 0, &cmp);
				if (error != 0) {
					brelse(bp, 0);
					return error;
				}
				if (cmp == 0) {
					del_idx = i;
					break;
				}
			}
			if (del_idx == nkeys) {
				brelse(bp, 0);
				return ENOENT;
			}
			path.bp_entries[path.bp_depth].pe_idx = del_idx;
			path.bp_depth++;
			brelse(bp, 0);
			break;
		}

		/* Internal node: find child */
		uint32_t child_idx = 0;
		for (uint32_t i = 0; i < nkeys; i++) {
			const void *k_ptr, *v_ptr;
			size_t k_len, v_len;
			error = apfs_btree_entry(amp, node, &info, i, &k_ptr, &k_len, &v_ptr, &v_len);
			if (error != 0) {
				brelse(bp, 0);
				return error;
			}
			uint32_t subtype = (flags & BTNODE_FIXED_KV_SIZE) ? OBJ_OMAP : OBJ_FSTREE;
			int cmp;
			error = apfs_key_compare(amp, subtype, key, key_len,
			    k_ptr, k_len, 0, &cmp);
			if (error != 0) {
				brelse(bp, 0);
				return error;
			}
			if (cmp >= 0)
				child_idx = i;
			else
				break;
		}

		path.bp_entries[path.bp_depth].pe_idx = child_idx;
		const void *k_ptr, *v_ptr;
		size_t k_len, v_len;
		error = apfs_btree_entry(amp, node, &info, child_idx, &k_ptr, &k_len, &v_ptr, &v_len);
		if (error != 0) {
			brelse(bp, 0);
			return error;
		}

		oid_t child_oid = le64toh(*(const oid_t *)v_ptr);
		brelse(bp, 0);

		curr_oid = child_oid;
		error = apfs_btree_resolve_child(amp, omap_oid, tx, tx->tx_xid,
		    tree_flags, child_oid, &curr_paddr);
		if (error != 0)
			return error;

		path.bp_depth++;
	}

	if (path.bp_depth == 0)
		return EINVAL;

	/* 2. Remove from leaf node with Copy-on-Write */
	uint32_t leaf_depth = path.bp_depth - 1;
	apfs_paddr_t old_leaf_paddr = path.bp_entries[leaf_depth].pe_paddr;
	oid_t leaf_oid = path.bp_entries[leaf_depth].pe_oid;
	uint32_t del_idx = path.bp_entries[leaf_depth].pe_idx;

	error = apfs_bread(amp, old_leaf_paddr, &bp);
	if (error != 0)
		return error;

	btree_node_phys_t *old_leaf = (btree_node_phys_t *)bp->b_data;
	uint16_t leaf_flags = le16toh(old_leaf->btn_flags);
	uint32_t old_nkeys = le32toh(old_leaf->btn_nkeys);
	uint32_t leaf_type = le32toh(old_leaf->btn_o.o_type);
	uint32_t leaf_subtype = le32toh(old_leaf->btn_o.o_subtype);

	if (old_nkeys == 0) {
		brelse(bp, 0);
		return ENOENT;
	}

	uint32_t new_nkeys = old_nkeys - 1;
	struct apfs_btree_entry_ref *all_entries =
	    apfs_btree_entries_alloc(new_nkeys);
	for (uint32_t i = 0; i < new_nkeys; i++) {
		uint32_t src_i = (i < del_idx) ? i : i + 1;
		const void *k_ptr, *v_ptr;
		size_t k_sz, v_sz;

		error = apfs_btree_entry(amp, old_leaf, &info, src_i,
		    &k_ptr, &k_sz, &v_ptr, &v_sz);
		if (error != 0) {
			brelse(bp, 0);
			apfs_btree_free_entry_refs(all_entries, i);
			return error;
		}

		void *k_copy = kmem_alloc(k_sz, KM_SLEEP);
		memcpy(k_copy, k_ptr, k_sz);
		all_entries[i].key = k_copy;
		all_entries[i].key_len = k_sz;

		void *v_copy = kmem_alloc(v_sz, KM_SLEEP);
		memcpy(v_copy, v_ptr, v_sz);
		all_entries[i].val = v_copy;
		all_entries[i].val_len = v_sz;
	}
	brelse(bp, 0);

	btree_info_t new_info = info;
	if (le64toh(info.bt_key_count) > 0)
		new_info.bt_key_count = htole64(le64toh(info.bt_key_count) - 1);

	apfs_paddr_t new_leaf_paddr;
	error = apfs_tx_alloc_block(tx, 1, &new_leaf_paddr);
	if (error != 0) {
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		return error;
	}

	struct buf *new_bp;
	error = apfs_getblk(amp, new_leaf_paddr, &new_bp);
	if (error != 0) {
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		return error;
	}

	int write_err = apfs_btree_write_node_entries(amp, new_bp->b_data, leaf_flags,
	    le16toh(old_leaf->btn_level), all_entries, new_nkeys, &new_info);
	if (write_err != 0) {
		brelse(new_bp, 0);
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		return write_err;
	}

	btree_node_phys_t *new_leaf = (btree_node_phys_t *)new_bp->b_data;
	leaf_type = (leaf_type & ~OBJECT_TYPE_MASK) |
	    ((leaf_flags & BTNODE_ROOT) ? OBJ_BTREE : OBJ_BTREE_NODE);
	apfs_obj_init(&new_leaf->btn_o,
	    apfs_btree_node_oid(tree_flags, omap_oid, *tree_oid, leaf_oid,
	    new_leaf_paddr), tx->tx_xid, leaf_type, leaf_subtype);
	apfs_obj_set_cksum(amp, new_leaf);

	error = apfs_bwrite(amp, new_leaf_paddr, new_bp);
	if (error != 0) {
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		return error;
	}

	if ((tree_flags & BTREE_PHYSICAL) == 0 && omap_oid != 0 && *tree_oid != omap_oid) {
		error = apfs_omap_update(tx, omap_oid, leaf_oid, new_leaf_paddr);
		apfs_btree_free_entry_refs(all_entries, new_nkeys);
		if (error != 0)
			return error;
		/* The root's key count lives in the root, not in the leaf. */
		if (leaf_depth > 0) {
			error = apfs_btree_root_adjust_key(tx, omap_oid,
			    tree_flags, path.bp_entries[0].pe_oid,
			    path.bp_entries[0].pe_paddr, -1, 0, 0);
			if (error != 0)
				return error;
		}
		/* The replaced leaf still belongs to the previous checkpoint. */
		return apfs_btree_free_old_node(tx, old_leaf_paddr);
	}

	/* 3. Propagate up the path stack if internal nodes exist */
	apfs_paddr_t child_paddr = new_leaf_paddr;
	for (int d = (int)leaf_depth - 1; d >= 0; d--) {
		apfs_paddr_t old_parent_paddr = path.bp_entries[d].pe_paddr;
		uint32_t p_child_idx = path.bp_entries[d].pe_idx;

		error = apfs_bread(amp, old_parent_paddr, &bp);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		btree_node_phys_t *old_parent = (btree_node_phys_t *)bp->b_data;
		uint16_t p_flags = le16toh(old_parent->btn_flags);
		uint32_t parent_type = le32toh(old_parent->btn_o.o_type);
		uint32_t parent_subtype = le32toh(old_parent->btn_o.o_subtype);

		apfs_paddr_t new_parent_paddr;
		error = apfs_tx_alloc_block(tx, 1, &new_parent_paddr);
		if (error != 0) {
			brelse(bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		error = apfs_getblk(amp, new_parent_paddr, &new_bp);
		if (error != 0) {
			brelse(bp, 0);
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		btree_node_phys_t *new_parent = (btree_node_phys_t *)new_bp->b_data;
		memcpy(new_parent, old_parent, amp->am_block_size);
		brelse(bp, 0);

		uint32_t p_data_end = amp->am_block_size - ((p_flags & BTNODE_ROOT) ? sizeof(btree_info_t) : 0);
		uint8_t *p_data = (uint8_t *)new_parent + sizeof(*new_parent);
		uint32_t p_table_off = le16toh(new_parent->btn_table_space_off);

		if (p_flags & BTNODE_FIXED_KV_SIZE) {
			btree_toc_fixed_entry_t *toc = (btree_toc_fixed_entry_t *)(p_data + p_table_off);
			uint32_t v_off = le16toh(toc[p_child_idx].val_off);
			oid_t *val_ptr = (oid_t *)((uint8_t *)new_parent + p_data_end - v_off);
			*val_ptr = htole64((uint64_t)child_paddr);
		} else {
			btree_toc_entry_t *toc = (btree_toc_entry_t *)(p_data + p_table_off);
			uint32_t v_off = le16toh(toc[p_child_idx].val_off);
			oid_t *val_ptr = (oid_t *)((uint8_t *)new_parent + p_data_end - v_off);
			*val_ptr = htole64((uint64_t)child_paddr);
		}

		if (p_flags & BTNODE_ROOT) {
			btree_info_t *p_info = (btree_info_t *)((char *)new_parent + amp->am_block_size - sizeof(btree_info_t));
			if (le64toh(p_info->bt_key_count) > 0)
				p_info->bt_key_count = htole64(le64toh(p_info->bt_key_count) - 1);
		}

		parent_type = (parent_type & ~OBJECT_TYPE_MASK) |
		    ((p_flags & BTNODE_ROOT) ? OBJ_BTREE : OBJ_BTREE_NODE);
		apfs_obj_init(&new_parent->btn_o, (oid_t)new_parent_paddr,
		    tx->tx_xid, parent_type, parent_subtype);
		apfs_obj_set_cksum(amp, new_parent);

		error = apfs_bwrite(amp, new_parent_paddr, new_bp);
		if (error != 0) {
			apfs_btree_free_entry_refs(all_entries, new_nkeys);
			return error;
		}

		child_paddr = new_parent_paddr;
	}

	*tree_oid = (oid_t)child_paddr;
	apfs_btree_free_entry_refs(all_entries, new_nkeys);
	/* A physical tree copies the whole path; queue every old node. */
	return apfs_btree_free_path_nodes(tx, &path, 0, leaf_depth);
}

int
apfs_btree_remove(struct apfsmount *amp, oid_t *tree_oid, void *key)
{
	apfs_tx_t tx;
	int error;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	error = apfs_btree_remove_record(&tx, 0, tree_oid, key, sizeof(j_key_t));
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	return apfs_tx_commit(&tx);
}

int
apfs_btree_insert(struct apfsmount *amp, oid_t *tree_oid, void *key, void *val)
{
	apfs_tx_t tx;
	int error;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	error = apfs_btree_insert_record(&tx, 0, tree_oid, key, sizeof(j_key_t), val, sizeof(j_inode_val_t));
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	return apfs_tx_commit(&tx);
}

/*
 * Object map objects are physical: their oid is their block address and
 * they are located through nx_omap_oid / apfs_omap_oid, not through the
 * checkpoint map. Drop a stale checkpoint-map entry left by older writes.
 */
static void
apfs_tx_remove_mapping(apfs_tx_t *tx, oid_t fs_oid, oid_t oid)
{
	for (uint32_t i = 0; i < tx->tx_map_count; i++) {
		if (le64toh(tx->tx_mappings[i].cpm_oid) != oid ||
		    le64toh(tx->tx_mappings[i].cpm_fs_oid) != fs_oid)
			continue;
		for (uint32_t j = i + 1; j < tx->tx_map_count; j++)
			tx->tx_mappings[j - 1] = tx->tx_mappings[j];
		tx->tx_map_count--;
		return;
	}
}

static int
apfs_tx_stage_omap(apfs_tx_t *tx, oid_t oid, apfs_paddr_t paddr)
{
	for (uint32_t i = 0; i < tx->tx_omap_count; i++) {
		if (tx->tx_omaps[i].os_oid == oid) {
			tx->tx_omaps[i].os_paddr = paddr;
			return 0;
		}
	}
	if (tx->tx_omap_count >= APFS_TX_MAX_OMAPS)
		return ENOSPC;
	tx->tx_omaps[tx->tx_omap_count].os_oid = oid;
	tx->tx_omaps[tx->tx_omap_count].os_paddr = paddr;
	tx->tx_omap_count++;
	return 0;
}

/* APFS_OMP_BEGIN */
/*
 * Remove the records of an older XID for an object from an omap tree. The
 * driver queues the block of every replaced object version for freeing, so a
 * record left behind would point at a freed block, which fsck_apfs reports as
 * "underallocation detected". Without snapshots nothing reads an older
 * version through this omap: an older checkpoint has its own omap copy. Only
 * call this for an omap that has no snapshots.
 */
static int
apfs_omap_prune_old(apfs_tx_t *tx, oid_t *tree_oid, oid_t oid)
{
	struct apfsmount *amp = tx->tx_amp;
	omap_key_t key, found_key;
	omap_val_t found_val;
	int error;

	if (tx->tx_xid <= 1)
		return 0;
	for (;;) {
		key.ok_oid = htole64(oid);
		key.ok_xid = htole64(tx->tx_xid - 1);
		error = apfs_btree_search(amp, 0, *tree_oid, &key, sizeof(key),
		    &found_val, sizeof(found_val), &found_key,
		    sizeof(found_key), NULL);
		if (error == ENOENT)
			return 0;
		if (error != 0)
			return error;
		if (le64toh(found_key.ok_oid) != oid ||
		    le64toh(found_key.ok_xid) >= tx->tx_xid)
			return 0;
		error = apfs_btree_remove_record(tx, 0, tree_oid, &found_key,
		    sizeof(found_key));
		if (error != 0)
			return error;
	}
}
/* APFS_OMP_END */

/* APFS_COMMIT_CHECK_BEGIN: cut out and tested by tests/fs/apfs/run_t_commit_rules.sh */
/*
 * True if paddr is a block this transaction allocated. Every object map
 * record of a commit must map a block the commit wrote; a record that names
 * any other block is a stale or invented mapping.
 */
static bool
apfs_tx_owns_block(apfs_tx_t *tx, apfs_paddr_t paddr)
{
	apfs_resv_entry_t *re;

	LIST_FOREACH(re, &tx->tx_resv.rt_entries, re_link) {
		if ((uint64_t)paddr >= re->re_paddr &&
		    (uint64_t)paddr < re->re_paddr + re->re_block_count)
			return true;
	}
	return false;
}

/*
 * The rules a commit must satisfy before its checkpoint is published. They
 * are the faults macOS rejects, so a transaction that breaks one must not
 * be written. Returns NULL when all hold, else a short description of the
 * first rule that fails. before is the volume superblock at tx_begin, after
 * the one the commit is about to write.
 */
static const char *
apfs_commit_rules(const apfs_superblock_t *before,
    const apfs_superblock_t *after, uint64_t nx_next_oid_before,
    uint64_t nx_next_oid_after, uint64_t nx_omap_oid_after,
    const apfs_tx_t *tx)
{
	uint64_t expect;

	/* Object ids are only ever handed out, never taken back. */
	if (nx_next_oid_after < nx_next_oid_before)
		return "nx_next_oid went backwards";
	if (le64toh(after->apfs_next_obj_id) <
	    le64toh(before->apfs_next_obj_id))
		return "apfs_next_obj_id went backwards";

	/*
	 * Every virtual oid in an object map was allocated: it is below the
	 * container's next oid (omap_recent_sanity_callback rejects the rest).
	 */
	if (tx->tx_max_omap_oid != 0 &&
	    tx->tx_max_omap_oid >= nx_next_oid_after)
		return "an object map oid is at or above nx_next_oid";

	/* The volume counters moved by exactly what this transaction did. */
	if (le64toh(after->apfs_total_blocks_alloced) -
	    le64toh(before->apfs_total_blocks_alloced) != tx->tx_vol_alloced)
		return "apfs_total_blocks_alloced does not match the blocks "
		    "the transaction allocated";
	if (le64toh(after->apfs_total_blocks_freed) -
	    le64toh(before->apfs_total_blocks_freed) != tx->tx_vol_freed)
		return "apfs_total_blocks_freed does not match the blocks "
		    "the transaction freed";
	expect = le64toh(before->apfs_fs_alloc_count) + tx->tx_vol_alloced;
	expect = tx->tx_vol_freed > expect ? 0 : expect - tx->tx_vol_freed;
	if (le64toh(after->apfs_fs_alloc_count) != expect)
		return "apfs_fs_alloc_count does not match the blocks the "
		    "transaction allocated and freed";

	/* The superblocks name the object maps this transaction wrote. */
	if (tx->tx_vol_omap_paddr != 0 &&
	    le64toh(after->apfs_omap_oid) != (uint64_t)tx->tx_vol_omap_paddr)
		return "the volume superblock does not name the volume object "
		    "map written by this transaction";
	if (tx->tx_cont_omap_paddr != 0 &&
	    nx_omap_oid_after != (uint64_t)tx->tx_cont_omap_paddr)
		return "the container superblock does not name the container "
		    "object map written by this transaction";
	return NULL;
}
/* APFS_COMMIT_CHECK_END */

int
apfs_omap_update(apfs_tx_t *tx, oid_t omap_oid, oid_t oid,
    apfs_paddr_t paddr)
{
	struct apfsmount *amp;
	struct buf *bp, *new_bp;
	uint8_t *omap_copy;
	omap_phys_t *omap;
	omap_key_t key, found_key;
	omap_val_t val, found_val;
	apfs_paddr_t omap_paddr, new_omap_paddr, cont_paddr;
	oid_t tree_oid, cont_oid, new_omap_oid;
	uint32_t object_type, object_subtype;
	bool is_container, reuse, has_snaps;
	int error;

	if (tx == NULL || tx->tx_amp == NULL ||
	    tx->tx_state != APFS_TX_STATE_ACTIVE || omap_oid == 0 ||
	    oid == 0 || paddr <= 0 ||
	    (uint64_t)paddr >= le64toh(tx->tx_amp->am_nx.nx_block_count))
		return EINVAL;

	amp = tx->tx_amp;

	/* A mapping must name a block this transaction wrote. */
	if (!apfs_tx_owns_block(tx, paddr)) {
		printf("apfs: DATA NOT WRITTEN: omap_update xid=0x%llx "
		    "oid=%llu maps block %lld that this transaction did not "
		    "write\n", (unsigned long long)tx->tx_xid,
		    (unsigned long long)oid, (long long)paddr);
		return EIO;
	}

	error = apfs_omap_object_paddr(amp, tx, omap_oid, tx->tx_xid,
	    &omap_paddr);
	if (error != 0)
		return error;

	/* The container omap is the one nx_omap_oid resolves to. */
	cont_oid = le64toh(amp->am_nx.nx_omap_oid);
	error = apfs_omap_object_paddr(amp, tx, cont_oid, tx->tx_xid,
	    &cont_paddr);
	if (error != 0)
		return error;
	is_container = (cont_paddr == omap_paddr);

	/* A copy made earlier in this transaction is rewritten in place. */
	reuse = false;
	for (uint32_t i = 0; i < tx->tx_omap_count; i++) {
		if (tx->tx_omaps[i].os_paddr == omap_paddr) {
			reuse = true;
			break;
		}
	}

	error = apfs_bread(amp, omap_paddr, &bp);
	if (error != 0)
		return error;

	omap = (omap_phys_t *)bp->b_data;
	if (!apfs_checksum_valid(amp, omap) ||
	    (le64toh(omap->omap_o.o_oid) != omap_oid &&
	     le64toh(omap->omap_o.o_oid) != (oid_t)omap_paddr) ||
	    (le32toh(omap->omap_o.o_type) & OBJECT_TYPE_MASK) != OBJ_OMAP ||
	    le64toh(omap->omap_o.o_xid) > tx->tx_xid) {
		brelse(bp, 0);
		return EINVAL;
	}
	tree_oid = le64toh(omap->omap_tree_oid);
	has_snaps = le32toh(omap->omap_snap_count) != 0 ||
	    le64toh(omap->omap_snapshot_tree_oid) != 0;
	object_type = le32toh(omap->omap_o.o_type);
	object_subtype = le32toh(omap->omap_o.o_subtype);
	if (tree_oid == 0) {
		brelse(bp, 0);
		return EINVAL;
	}
	omap_copy = kmem_alloc(amp->am_block_size, KM_SLEEP);
	memcpy(omap_copy, bp->b_data, amp->am_block_size);
	brelse(bp, 0);

	/*
	 * The container object map and its tree nodes belong to the
	 * container, not the volume, so their blocks are not counted in the
	 * volume's allocation counters. Undone at out.
	 */
	if (is_container)
		tx->tx_uncounted++;

	key.ok_oid = htole64(oid);
	key.ok_xid = htole64(tx->tx_xid);
	memset(&val, 0, sizeof(val));
	val.ov_size = htole32(amp->am_block_size);
	val.ov_paddr = (apfs_paddr_t)htole64((uint64_t)paddr);

	error = apfs_btree_search(amp, 0, tree_oid, &key, sizeof(key),
	    &found_val, sizeof(found_val), &found_key, sizeof(found_key), NULL);
	if (error == 0 &&
	    le64toh(found_key.ok_oid) == oid &&
	    le64toh(found_key.ok_xid) == tx->tx_xid) {
		error = apfs_btree_remove_record(tx, 0, &tree_oid, &key,
		    sizeof(key));
		if (error != 0)
			goto out;
	} else if (error != 0 && error != ENOENT) {
		goto out;
	}

	error = apfs_btree_insert_record(tx, 0, &tree_oid, &key,
	    sizeof(key), &val, sizeof(val));
	if (error != 0)
		goto out;
	if (!has_snaps) {
		error = apfs_omap_prune_old(tx, &tree_oid, oid);
		if (error != 0) {
			printf("apfs: DATA NOT WRITTEN: omap_update xid=0x%llx "
			    "oid=%llu cannot prune old records error=%d\n",
			    (unsigned long long)tx->tx_xid,
			    (unsigned long long)oid, error);
			goto out;
		}
	}
	APFS_TRACE("omap_update xid=0x%llx omap_oid=%llu oid=%llu paddr=%lld tree_oid=%llu\n",
	    (unsigned long long)tx->tx_xid, (unsigned long long)omap_oid,
	    (unsigned long long)oid, (long long)paddr, (unsigned long long)tree_oid);

	if (reuse) {
		new_omap_paddr = omap_paddr;
	} else {
		error = apfs_tx_alloc_block(tx, 1, &new_omap_paddr);
		if (error != 0)
			goto out;
	}
	new_omap_oid = (oid_t)new_omap_paddr;
	error = apfs_getblk(amp, new_omap_paddr, &new_bp);
	if (error != 0)
		goto out;
	memcpy(new_bp->b_data, omap_copy, amp->am_block_size);
	omap = (omap_phys_t *)new_bp->b_data;
	omap->omap_tree_oid = htole64(tree_oid);
	apfs_obj_init(&omap->omap_o, new_omap_oid, tx->tx_xid, object_type,
	    object_subtype);
	apfs_obj_set_cksum(amp, omap);
	error = apfs_bwrite(amp, new_omap_paddr, new_bp);
	if (error != 0)
		goto out;

	/*
	 * Every oid this transaction used for the old copy, and the new
	 * oid, resolve to the new block from now on.
	 */
	for (uint32_t i = 0; i < tx->tx_omap_count; i++) {
		if (tx->tx_omaps[i].os_paddr == omap_paddr)
			tx->tx_omaps[i].os_paddr = new_omap_paddr;
	}
	error = apfs_tx_stage_omap(tx, omap_oid, new_omap_paddr);
	if (error != 0)
		goto out;
	error = apfs_tx_stage_omap(tx, new_omap_oid, new_omap_paddr);
	if (error != 0)
		goto out;

	/*
	 * The old copy belongs to an earlier checkpoint. Queue it for
	 * freeing at this XID so the space manager releases it once that
	 * checkpoint is gone. A copy made earlier in this transaction was
	 * rewritten in place and is still in use.
	 */
	if (!reuse) {
		error = apfs_free_queue_add(tx, omap_paddr, 1);
		if (error != 0) {
			printf("apfs: omap_update xid=0x%llx cannot free old "
			    "omap block %lld error=%d\n",
			    (unsigned long long)tx->tx_xid,
			    (long long)omap_paddr, error);
			goto out;
		}
	}

	/*
	 * Point the superblock that owns this omap at the new copy, so a
	 * reader that follows the on-disk oid reaches the latest mappings.
	 */
	if (is_container) {
		amp->am_nx.nx_omap_oid = htole64(new_omap_oid);
		tx->tx_cont_omap_paddr = new_omap_paddr;
	} else {
		amp->am_sb.apfs_omap_oid = htole64(new_omap_oid);
		tx->tx_vol_omap_paddr = new_omap_paddr;
	}
	if (oid > tx->tx_max_omap_oid)
		tx->tx_max_omap_oid = oid;
	if (is_container) {
		apfs_tx_remove_mapping(tx, 0, cont_oid);
		apfs_tx_remove_mapping(tx, 0, omap_oid);
	}
	APFS_TRACE("omap_update xid=0x%llx %s omap oid %llu -> %llu\n",
	    (unsigned long long)tx->tx_xid,
	    is_container ? "container" : "volume",
	    (unsigned long long)omap_oid, (unsigned long long)new_omap_oid);

out:
	if (is_container)
		tx->tx_uncounted--;
	kmem_free(omap_copy, amp->am_block_size);
	return error;
}

/*
 * Space Manager: non-transactional allocation is not supported. A
 * reservation made without a transaction handle is never released by
 * apfs_tx_commit or apfs_resv_abort, so it would leak in rp_entries and
 * its block would never reach the on-disk bitmap. Use apfs_tx_alloc_block.
 */
int
apfs_alloc_block(struct apfsmount *amp, apfs_paddr_t *paddrp)
{
	if (paddrp != NULL)
		*paddrp = 0;
	return EINVAL;
}

int
apfs_free_block(struct apfsmount *amp, apfs_paddr_t paddr)
{
	return apfs_resv_free(amp, paddr, 1);
}

/* Transaction Management */

/* Make room for one more ephemeral mapping. */
static void
apfs_tx_map_reserve(apfs_tx_t *tx)
{
	checkpoint_mapping_t *grown;
	uint32_t new_cap;

	if (tx->tx_map_count < tx->tx_map_cap)
		return;
	new_cap = (tx->tx_map_cap == 0) ? APFS_TX_INIT_MAPPINGS :
	    tx->tx_map_cap * 2;
	grown = kmem_zalloc(sizeof(*grown) * new_cap, KM_SLEEP);
	if (tx->tx_mappings != NULL) {
		memcpy(grown, tx->tx_mappings, sizeof(*grown) * tx->tx_map_count);
		kmem_free(tx->tx_mappings, sizeof(*grown) * tx->tx_map_cap);
	}
	tx->tx_mappings = grown;
	tx->tx_map_cap = new_cap;
}

/* Append a span to a growable span array. */
static void
apfs_span_append(apfs_free_span_t **spansp, uint32_t *countp, uint32_t *capp,
    apfs_paddr_t paddr, uint64_t count)
{
	if (*countp == *capp) {
		uint32_t new_cap = (*capp == 0) ? APFS_TX_INIT_FREES : *capp * 2;
		apfs_free_span_t *grown;

		grown = kmem_zalloc(sizeof(*grown) * new_cap, KM_SLEEP);
		if (*spansp != NULL) {
			memcpy(grown, *spansp, sizeof(*grown) * *countp);
			kmem_free(*spansp, sizeof(*grown) * *capp);
		}
		*spansp = grown;
		*capp = new_cap;
	}
	(*spansp)[*countp].fs_paddr = paddr;
	(*spansp)[*countp].fs_count = count;
	(*countp)++;
}

/* Sort spans by address (heapsort: no recursion, no extra memory). */
static void
apfs_span_sift(apfs_free_span_t *a, uint32_t root, uint32_t end)
{
	while (2 * root + 1 < end) {
		uint32_t child = 2 * root + 1;
		apfs_free_span_t tmp;

		if (child + 1 < end && a[child].fs_paddr < a[child + 1].fs_paddr)
			child++;
		if (a[root].fs_paddr >= a[child].fs_paddr)
			return;
		tmp = a[root];
		a[root] = a[child];
		a[child] = tmp;
		root = child;
	}
}

static void
apfs_span_sort(apfs_free_span_t *a, uint32_t n)
{
	if (n < 2)
		return;
	for (uint32_t i = n / 2; i > 0; i--)
		apfs_span_sift(a, i - 1, n);
	for (uint32_t end = n - 1; end > 0; end--) {
		apfs_free_span_t tmp = a[0];

		a[0] = a[end];
		a[end] = tmp;
		apfs_span_sift(a, 0, end);
	}
}

/* APFS_SPILL_HELPERS_BEGIN */
static int
apfs_spill_prepare(apfs_tx_t *tx, uint32_t capacity, bool legacy_kept)
{
	struct apfsmount *amp = tx->tx_amp;
	uint32_t total;

	if (tx->tx_fq_spans != NULL)
		kmem_free(tx->tx_fq_spans,
		    sizeof(*tx->tx_fq_spans) * tx->tx_fq_total);
	tx->tx_fq_spans = NULL;
	tx->tx_fq_total = tx->tx_fq_in_tree = 0;
	if (UINT32_MAX - tx->tx_free_count < amp->am_spill_count)
		return EOVERFLOW;
	total = tx->tx_free_count + amp->am_spill_count;
	if (total == 0)
		return 0;
	if (capacity == 0)
		return EINVAL;
	tx->tx_fq_spans = kmem_alloc(sizeof(*tx->tx_fq_spans) * total,
	    KM_SLEEP);
	tx->tx_fq_total = total;
	if (tx->tx_free_count != 0)
		memcpy(tx->tx_fq_spans, tx->tx_frees,
		    sizeof(*tx->tx_fq_spans) * tx->tx_free_count);
	if (amp->am_spill_count != 0)
		memcpy(tx->tx_fq_spans + tx->tx_free_count, amp->am_spill,
		    sizeof(*tx->tx_fq_spans) * amp->am_spill_count);
	apfs_span_sort(tx->tx_fq_spans, total);
	if (!legacy_kept)
		tx->tx_fq_in_tree = total < capacity ? total : capacity;
	return 0;
}

static void
apfs_spill_replace(apfs_tx_t *tx)
{
	struct apfsmount *amp = tx->tx_amp;

	amp->am_spill_count = 0;
	for (uint32_t i = tx->tx_fq_in_tree; i < tx->tx_fq_total; i++)
		apfs_span_append(&amp->am_spill, &amp->am_spill_count,
		    &amp->am_spill_cap, tx->tx_fq_spans[i].fs_paddr,
		    tx->tx_fq_spans[i].fs_count);
}
/* APFS_SPILL_HELPERS_END */

/* Release the dynamic memory of a transaction. */
static void
apfs_tx_release(apfs_tx_t *tx)
{
	if (tx->tx_mappings != NULL)
		kmem_free(tx->tx_mappings,
		    sizeof(*tx->tx_mappings) * tx->tx_map_cap);
	if (tx->tx_frees != NULL)
		kmem_free(tx->tx_frees, sizeof(*tx->tx_frees) * tx->tx_free_cap);
	if (tx->tx_fq_spans != NULL)
		kmem_free(tx->tx_fq_spans,
		    sizeof(*tx->tx_fq_spans) * tx->tx_fq_total);
	tx->tx_mappings = NULL;
	tx->tx_map_cap = 0;
	tx->tx_map_count = 0;
	tx->tx_frees = NULL;
	tx->tx_free_cap = 0;
	tx->tx_free_count = 0;
	tx->tx_fq_spans = NULL;
	tx->tx_fq_total = 0;
	tx->tx_fq_in_tree = 0;
}

/* Number of frees waiting in the spill list for a later commit. */
uint32_t
apfs_free_pending(struct apfsmount *amp)
{
	uint32_t pending;

	mutex_enter(&amp->am_lock);
	pending = amp->am_spill_count;
	mutex_exit(&amp->am_lock);
	return pending;
}

void
apfs_free_spill_destroy(struct apfsmount *amp)
{
	if (amp->am_spill_count > 0)
		printf("apfs: %u queued frees were never written, their "
		    "blocks are leaked\n", amp->am_spill_count);
	if (amp->am_spill != NULL)
		kmem_free(amp->am_spill, sizeof(*amp->am_spill) * amp->am_spill_cap);
	amp->am_spill = NULL;
	amp->am_spill_count = 0;
	amp->am_spill_cap = 0;
}

int
apfs_tx_begin(struct apfsmount *amp, apfs_tx_t *tx)
{
	if (amp == NULL || tx == NULL)
		return EINVAL;

	APFS_TRACE("tx_begin wait am_lock amp=%p\n", amp);
	mutex_enter(&amp->am_lock);
	memset(tx, 0, sizeof(*tx));
	tx->tx_amp = amp;
	tx->tx_xid = amp->am_checkpoint_xid + 1;
	amp->am_tx_xid = tx->tx_xid;
	APFS_TRACE("tx_begin acquired am_lock xid=0x%llx\n",
	    (unsigned long long)tx->tx_xid);
	tx->tx_state = APFS_TX_STATE_ACTIVE;
	memcpy(&tx->tx_sb_snapshot, &amp->am_sb, sizeof(tx->tx_sb_snapshot));
	tx->tx_nx_next_oid_snapshot = le64toh(amp->am_nx.nx_next_oid);
	tx->tx_nx_omap_oid_snapshot = le64toh(amp->am_nx.nx_omap_oid);
	tx->tx_checkpoint_xid_snapshot = amp->am_checkpoint_xid;
	tx->tx_resv.rt_tx_id = tx->tx_xid;
	tx->tx_resv.rt_count = 0;
	LIST_INIT(&tx->tx_resv.rt_entries);
	tx->tx_map_count = 0;
	tx->tx_free_count = 0;
	apfs_tx_map_reserve(tx);

	/* Inherit all active checkpoint mappings from previous checkpoint map */
	uint64_t desc_base = le64toh(amp->am_nx.nx_xp_desc_base);
	uint32_t desc_index = le32toh(amp->am_nx.nx_xp_desc_index);
	uint32_t desc_len = le32toh(amp->am_nx.nx_xp_desc_len);
	uint32_t desc_blocks = amp->am_desc_blocks;
	if (desc_blocks > 0 && desc_index < desc_blocks && desc_len <= desc_blocks) {
		uint32_t capacity = (amp->am_block_size - sizeof(checkpoint_map_phys_t)) /
		    sizeof(checkpoint_mapping_t);
		for (uint32_t i = 0; i < desc_len; i++) {
			uint32_t index = ((uint64_t)desc_index + i) % desc_blocks;
			struct buf *bp = NULL;
			int error = apfs_bread(amp, (apfs_paddr_t)(desc_base + index), &bp);
			if (error != 0)
				continue;
			checkpoint_map_phys_t *map = (checkpoint_map_phys_t *)bp->b_data;
			if ((le32toh(map->cpm_o.o_type) & OBJECT_TYPE_MASK) == OBJ_CHECKPOINT_MAP &&
			    apfs_checksum_valid(amp, map)) {
				uint32_t count = le32toh(map->cpm_count);
				if (count <= capacity) {
					for (uint32_t j = 0; j < count; j++) {
						apfs_tx_map_reserve(tx);
						tx->tx_mappings[tx->tx_map_count++] = map->cpm_map[j];
					}
				}
			}
			brelse(bp, 0);
		}
	}

	return 0;
}

int
apfs_free_queue_add(apfs_tx_t *tx, apfs_paddr_t paddr, uint64_t count)
{
	if (tx == NULL || paddr == 0 || count == 0)
		return EINVAL;

	/* The list grows on demand; a free is never refused or dropped. */
	apfs_span_append(&tx->tx_frees, &tx->tx_free_count, &tx->tx_free_cap,
	    paddr, count);
	if (tx->tx_uncounted == 0)
		tx->tx_vol_freed += count;
	return 0;
}

int
apfs_tx_alloc_block(apfs_tx_t *tx, uint64_t count, apfs_paddr_t *paddrp)
{
	int error;

	if (tx == NULL || tx->tx_amp == NULL || tx->tx_state != APFS_TX_STATE_ACTIVE)
		return EINVAL;

	APFS_TRACE("tx_alloc xid=0x%llx count=%llu begin\n",
	    (unsigned long long)tx->tx_xid, (unsigned long long)count);
	error = apfs_resv_alloc(tx->tx_amp, &tx->tx_resv, count, paddrp);
	APFS_TRACE("tx_alloc xid=0x%llx result=%d paddr=%lld\n",
	    (unsigned long long)tx->tx_xid, error,
	    error == 0 ? (long long)*paddrp : -1LL);
	if (error == 0 && tx->tx_uncounted == 0)
		tx->tx_vol_alloced += count;
	return error;
}

/* True if paddr lies inside the container's checkpoint data ring. */
static bool
apfs_paddr_in_xp_data(struct apfsmount *amp, uint64_t paddr)
{
	uint64_t base = le64toh((uint64_t)amp->am_nx.nx_xp_data_base);
	uint64_t blocks = le32toh(amp->am_nx.nx_xp_data_blocks);

	return blocks != 0 && paddr >= base && paddr < base + blocks;
}

/*
 * Ephemeral objects belong in the checkpoint data ring. Each commit writes
 * its whole set into consecutive ring slots starting at nx_xp_data_next, and
 * records that range in nx_xp_data_index/len. Hand out the next slot.
 */
static int
apfs_tx_alloc_ephemeral(apfs_tx_t *tx, apfs_paddr_t *paddrp)
{
	struct apfsmount *amp = tx->tx_amp;
	uint64_t base = le64toh((uint64_t)amp->am_nx.nx_xp_data_base);
	uint32_t blocks = le32toh(amp->am_nx.nx_xp_data_blocks);
	uint32_t old_len = le32toh(amp->am_nx.nx_xp_data_len);
	uint32_t next = le32toh(amp->am_nx.nx_xp_data_next);

	if (blocks == 0 || base == 0 || next >= blocks || old_len > blocks) {
		printf("apfs: tx_alloc_ephemeral xid=0x%llx invalid checkpoint "
		    "data ring (base %llu blocks %u next %u len %u)\n",
		    (unsigned long long)tx->tx_xid, (unsigned long long)base,
		    blocks, next, old_len);
		return EINVAL;
	}
	/* The previous checkpoint's objects must survive until this commit. */
	if ((uint64_t)old_len + tx->tx_eph_count + 1 > blocks) {
		printf("apfs: tx_alloc_ephemeral xid=0x%llx checkpoint data "
		    "ring full\n", (unsigned long long)tx->tx_xid);
		return ENOSPC;
	}
	*paddrp = (apfs_paddr_t)(base +
	    ((uint64_t)next + tx->tx_eph_count) % blocks);
	tx->tx_eph_count++;
	APFS_TRACE("tx_alloc_ephemeral xid=0x%llx paddr=%lld count=%u\n",
	    (unsigned long long)tx->tx_xid, (long long)*paddrp,
	    tx->tx_eph_count);
	return 0;
}

/*
 * Copy every ephemeral object that is not yet in this checkpoint's range of
 * the data ring into the next slots, and point its mapping at the copy. The
 * result is that all ephemeral objects of the checkpoint are contiguous in
 * [nx_xp_data_index, nx_xp_data_index + nx_xp_data_len).
 *
 * It runs twice. The early pass runs before the Space Manager update: the
 * block of an ephemeral object that lived outside the ring is replaced, so
 * it is queued for freeing now, while the free queue can still be written.
 * The Space Manager and the free-queue trees are rewritten by that update,
 * so the early pass leaves them alone. The late pass copies what remains.
 */
static int
apfs_tx_stage_ephemerals(apfs_tx_t *tx, bool early)
{
	struct apfsmount *amp = tx->tx_amp;
	uint64_t base = le64toh((uint64_t)amp->am_nx.nx_xp_data_base);
	uint32_t blocks = le32toh(amp->am_nx.nx_xp_data_blocks);
	uint32_t next = le32toh(amp->am_nx.nx_xp_data_next);
	int error;

	if (blocks == 0 || base == 0 || next >= blocks)
		return EINVAL;

	for (uint32_t i = 0; i < tx->tx_map_count; i++) {
		checkpoint_mapping_t *entry = &tx->tx_mappings[i];
		struct buf *old_bp, *new_bp;
		apfs_paddr_t new_paddr;
		uint64_t paddr;

		if ((le32toh(entry->cpm_type) & OBJ_STORAGE_MASK) !=
		    OBJ_EPHEMERAL)
			continue;
		paddr = le64toh((uint64_t)entry->cpm_paddr);
		if (apfs_paddr_in_xp_data(amp, paddr)) {
			uint64_t off = (paddr - base + blocks - next) % blocks;

			/* Already written into this checkpoint's range. */
			if (off < tx->tx_eph_count)
				continue;
		} else if (early && le32toh(entry->cpm_subtype) !=
		    OBJECT_TYPE_SPACEMAN_FREE_QUEUE) {
			/*
			 * An earlier build kept this object outside the ring.
			 * The previous checkpoint still uses the block. (A
			 * free-queue tree is released when it is reaped.)
			 */
			error = apfs_free_queue_add(tx, (apfs_paddr_t)paddr, 1);
			if (error != 0) {
				printf("apfs: tx_stage_ephemerals xid=0x%llx cannot "
				    "free block %llu error=%d\n",
				    (unsigned long long)tx->tx_xid,
				    (unsigned long long)paddr, error);
				return error;
			}
		}

		/* The Space Manager update rewrites these two kinds. */
		if (early && (le64toh(entry->cpm_oid) ==
		    le64toh(amp->am_nx.nx_spaceman_oid) ||
		    le32toh(entry->cpm_subtype) ==
		    OBJECT_TYPE_SPACEMAN_FREE_QUEUE))
			continue;

		error = apfs_tx_alloc_ephemeral(tx, &new_paddr);
		if (error != 0)
			return error;
		error = apfs_bread(amp, (apfs_paddr_t)paddr, &old_bp);
		if (error != 0) {
			printf("apfs: tx_stage_ephemerals xid=0x%llx cannot read "
			    "oid %llu at %llu error=%d\n",
			    (unsigned long long)tx->tx_xid,
			    (unsigned long long)le64toh(entry->cpm_oid),
			    (unsigned long long)paddr, error);
			return error;
		}
		error = apfs_getblk(amp, new_paddr, &new_bp);
		if (error != 0) {
			brelse(old_bp, 0);
			return error;
		}
		memcpy(new_bp->b_data, old_bp->b_data, amp->am_block_size);
		brelse(old_bp, 0);
		/*
		 * macOS stamps every ephemeral object of a checkpoint, changed
		 * or not, with the checkpoint's XID, and rejects a checkpoint
		 * whose reaper still carries an older one ("failed to load
		 * checkpoint data of type 0x80000011"). Restamp the copy.
		 */
		((obj_phys_t *)new_bp->b_data)->o_xid = htole64(tx->tx_xid);
		apfs_obj_set_cksum(amp, new_bp->b_data);
		error = apfs_bwrite(amp, new_paddr, new_bp);
		if (error != 0) {
			printf("apfs: tx_stage_ephemerals xid=0x%llx cannot write "
			    "oid %llu at %llu error=%d\n",
			    (unsigned long long)tx->tx_xid,
			    (unsigned long long)le64toh(entry->cpm_oid),
			    (unsigned long long)new_paddr, error);
			return error;
		}
		entry->cpm_paddr = (apfs_paddr_t)htole64((uint64_t)new_paddr);
		APFS_TRACE("tx_stage_ephemerals xid=0x%llx oid=%llu %llu -> %lld\n",
		    (unsigned long long)tx->tx_xid,
		    (unsigned long long)le64toh(entry->cpm_oid),
		    (unsigned long long)paddr, (long long)new_paddr);
	}
	return 0;
}

/*
 * Ring position of a mapping relative to this checkpoint's first data slot,
 * or UINT64_MAX when the object is not in this checkpoint's range.
 */
static uint64_t
apfs_tx_mapping_ring_pos(apfs_tx_t *tx, const checkpoint_mapping_t *entry)
{
	struct apfsmount *amp = tx->tx_amp;
	uint64_t base = le64toh((uint64_t)amp->am_nx.nx_xp_data_base);
	uint32_t blocks = le32toh(amp->am_nx.nx_xp_data_blocks);
	uint32_t next = le32toh(amp->am_nx.nx_xp_data_next);
	uint64_t paddr, pos;

	if ((le32toh(entry->cpm_type) & OBJ_STORAGE_MASK) != OBJ_EPHEMERAL)
		return UINT64_MAX;
	paddr = le64toh((uint64_t)entry->cpm_paddr);
	if (!apfs_paddr_in_xp_data(amp, paddr))
		return UINT64_MAX;
	pos = (paddr - base + blocks - next) % blocks;
	if (pos >= tx->tx_eph_count)
		return UINT64_MAX;
	return pos;
}

/*
 * macOS requires checkpoint map entry k to describe the object stored in data
 * ring slot nx_xp_data_index + k (it reports "unexpected checkpoint map entry
 * address" and discards the checkpoint otherwise). Objects are staged in an
 * order that differs from the order of tx_mappings, so sort the mappings by
 * ring position before the maps are written. The sort is stable and keeps
 * entries outside the range at the end.
 */
static void
apfs_tx_sort_mappings(apfs_tx_t *tx)
{
	for (uint32_t i = 1; i < tx->tx_map_count; i++) {
		checkpoint_mapping_t cur = tx->tx_mappings[i];
		uint64_t key = apfs_tx_mapping_ring_pos(tx, &cur);
		uint32_t j = i;

		while (j > 0 && apfs_tx_mapping_ring_pos(tx,
		    &tx->tx_mappings[j - 1]) > key) {
			tx->tx_mappings[j] = tx->tx_mappings[j - 1];
			j--;
		}
		tx->tx_mappings[j] = cur;
	}
}

int
apfs_tx_add_mapping(apfs_tx_t *tx, uint32_t type, uint32_t subtype,
    uint32_t size, oid_t fs_oid, oid_t oid, apfs_paddr_t paddr)
{
	checkpoint_mapping_t *entry;

	if (tx == NULL || tx->tx_state != APFS_TX_STATE_ACTIVE)
		return EINVAL;

	for (uint32_t i = 0; i < tx->tx_map_count; i++) {
		entry = &tx->tx_mappings[i];
		if (le64toh(entry->cpm_fs_oid) == fs_oid &&
		    le64toh(entry->cpm_oid) == oid) {
			entry->cpm_type = htole32(type);
			entry->cpm_subtype = htole32(subtype);
			entry->cpm_size = htole32(size);
			entry->cpm_pad = 0;
			entry->cpm_paddr =
			    (apfs_paddr_t)htole64((uint64_t)paddr);
			APFS_TRACE("tx_add_mapping xid=0x%llx update oid=%llu fs_oid=%llu paddr=%lld count=%u\n",
			    (unsigned long long)tx->tx_xid, (unsigned long long)oid,
			    (unsigned long long)fs_oid, (long long)paddr, tx->tx_map_count);
			return 0;
		}
	}
	apfs_tx_map_reserve(tx);

	entry = &tx->tx_mappings[tx->tx_map_count++];
	entry->cpm_type = htole32(type);
	entry->cpm_subtype = htole32(subtype);
	entry->cpm_size = htole32(size);
	entry->cpm_pad = 0;
	entry->cpm_fs_oid = htole64(fs_oid);
	entry->cpm_oid = htole64(oid);
	entry->cpm_paddr = (apfs_paddr_t)htole64((uint64_t)paddr);
	APFS_TRACE("tx_add_mapping xid=0x%llx new oid=%llu fs_oid=%llu paddr=%lld count=%u\n",
	    (unsigned long long)tx->tx_xid, (unsigned long long)oid,
	    (unsigned long long)fs_oid, (long long)paddr, tx->tx_map_count);

	return 0;
}

void
apfs_tx_abort(apfs_tx_t *tx)
{
	if (tx == NULL || tx->tx_state == APFS_TX_STATE_INACTIVE ||
	    tx->tx_state == APFS_TX_STATE_ABORTED ||
	    tx->tx_state == APFS_TX_STATE_COMMITTED)
		return;

	if (tx->tx_amp != NULL)
		apfs_resv_abort(tx->tx_amp, &tx->tx_resv);
	if (tx->tx_amp != NULL) {
		memcpy(&tx->tx_amp->am_sb, &tx->tx_sb_snapshot,
		    sizeof(tx->tx_sb_snapshot));
		tx->tx_amp->am_nx.nx_next_oid = htole64(tx->tx_nx_next_oid_snapshot);
		tx->tx_amp->am_nx.nx_omap_oid =
		    htole64(tx->tx_nx_omap_oid_snapshot);
		tx->tx_amp->am_checkpoint_xid = tx->tx_checkpoint_xid_snapshot;
	}

	APFS_TRACE("tx_abort xid=0x%llx\n", (unsigned long long)tx->tx_xid);
	tx->tx_omap_count = 0;
	/* The mount's spill list is untouched until a commit succeeds. */
	apfs_tx_release(tx);
	tx->tx_state = APFS_TX_STATE_ABORTED;
	if (tx->tx_amp != NULL) {
		APFS_TRACE("tx_abort xid=0x%llx release am_lock\n",
		    (unsigned long long)tx->tx_xid);
		tx->tx_amp->am_tx_xid = 0;
		mutex_exit(&tx->tx_amp->am_lock);
	}
}

#define APFS_FQ_REAP_BATCH	64
#define APFS_FQ_REAP_BATCH_FULL	(-2)

struct apfs_sm_chunk_mod {
	uint64_t     cm_chunk_idx;
	uint32_t     cm_cib_idx;
	uint32_t     cm_chunk_in_cib;
	apfs_paddr_t cm_old_bm;
	apfs_paddr_t cm_new_bm;
	uint32_t     cm_alloc_count;
	uint32_t     cm_free_count;
	uint8_t     *cm_bitmap;
};

struct apfs_sm_cib_mod {
	uint32_t                 cibm_idx;
	apfs_paddr_t             cibm_old_paddr;
	apfs_paddr_t             cibm_new_paddr;
	chunk_info_block_phys_t *cibm_data;
};

struct apfs_sm_stage {
	struct apfsmount         *st_amp;
	apfs_tx_t                *st_tx;
	spaceman_phys_t          *st_sm;
	uint32_t                  st_blocks_per_chunk;
	uint32_t                  st_chunks_per_cib;
	uint32_t                  st_cib_count;
	uint32_t                  st_addr_offset;
	struct apfs_sm_chunk_mod *st_chunks;
	uint32_t                  st_num_chunks;
	uint32_t                  st_cap_chunks;
	struct apfs_sm_cib_mod   *st_cibs;
	uint32_t                  st_num_cibs;
	uint32_t                  st_cap_cibs;
	/*
	 * Internal pool (see apfs_sm_pool_init). The pool bitmap is a ring of
	 * st_pool_slots copies. st_pool_cur is the copy of the last checkpoint
	 * and st_pool_prev the one before it. st_pool_new is the copy this
	 * transaction builds, for slot st_pool_head.
	 */
	bool                      st_pool_on;
	uint64_t                  st_pool_base;
	uint64_t                  st_pool_count;
	uint64_t                  st_pool_cursor;
	uint64_t                  st_pool_bm_base;
	uint32_t                  st_pool_bm_blocks;
	uint32_t                  st_pool_slots;
	uint32_t                  st_pool_cur_slot;
	uint32_t                  st_pool_head;
	uint32_t                  st_pool_tail;
	uint32_t                  st_pool_xid_off;
	uint32_t                  st_pool_idx_off;
	uint32_t                  st_pool_next_off;
	uint16_t                 *st_pool_next;
	uint8_t                  *st_pool_new;
	uint8_t                  *st_pool_cur;
	uint8_t                  *st_pool_prev;
};

struct apfs_fq_reap {
	apfs_free_span_t          spans[APFS_FQ_REAP_BATCH];
	uint32_t                  count;
	xid_t                     xid;
	bool                      more;
	spaceman_free_queue_key_t resume_key;
};

#define APFS_IP_SLOT_NONE	0xffff

static bool
apfs_ip_test(const uint8_t *bm, uint64_t bit)
{
	return (bm[bit >> 3] & (1U << (bit & 7))) != 0;
}

static bool
apfs_sm_in_pool(const struct apfs_sm_stage *st, uint64_t paddr)
{
	return st->st_pool_on && paddr >= st->st_pool_base &&
	    paddr - st->st_pool_base < st->st_pool_count;
}

/* Read ring slot `slot` of the pool bitmap into dst. */
static int
apfs_sm_pool_read_slot(struct apfs_sm_stage *st, uint32_t slot, uint8_t *dst)
{
	struct apfsmount *amp = st->st_amp;
	struct buf *bp;
	int error;

	for (uint32_t b = 0; b < st->st_pool_bm_blocks; b++) {
		error = apfs_bread(amp, (apfs_paddr_t)(st->st_pool_bm_base +
		    (uint64_t)slot * st->st_pool_bm_blocks + b), &bp);
		if (error != 0)
			return error;
		memcpy(dst + (size_t)b * amp->am_block_size, bp->b_data,
		    amp->am_block_size);
		brelse(bp, 0);
	}
	return 0;
}

/*
 * The internal pool is a reserved range of blocks (sm_ip_base,
 * sm_ip_block_count) in which macOS keeps the space manager's own
 * metadata: the chunk-info blocks and the chunk bitmaps. The chunk bitmaps
 * always mark the whole pool as used, so ordinary allocation never hands a
 * pool block out. A separate pool bitmap says which pool blocks are in use.
 *
 * The pool bitmap is copy-on-write like everything else. It is a ring of
 * sm_ip_bm_block_count / sm_ip_bm_size_in_blocks copies, so that older
 * checkpoints keep a bitmap that matches the metadata they reference. The
 * space manager block holds the ring state at the offsets it names: the XID
 * of the current copy (sm_ip_bm_xid_offset), the index of the current copy
 * (sm_ip_bitmap_offset) and a free-next array linking the unused copies
 * (sm_ip_bm_free_next_offset), plus the head and tail of that list. A commit
 * builds the new bitmap, writes it to the copy at the head, makes that copy
 * current, and puts the previous current copy at the tail of the list.
 *
 * A pool block replaced by this transaction is cleared in the new bitmap.
 * It is still referenced by the previous checkpoint, so it must not be
 * handed out again until that checkpoint is gone. A block is therefore
 * allocated only if it is free in the current copy and in the one before,
 * which is the tail of the list. Allocation is next-fit, as on macOS.
 * Blocks that macOS itself queued for freeing are in sm_fq[0]. They stay
 * marked used until the commit that reaps that queue clears them in the
 * new pool bitmap (apfs_spaceman_tx_update), like any other writer would.
 */
static int
apfs_sm_pool_init(struct apfs_sm_stage *st)
{
	struct apfsmount *amp = st->st_amp;
	const spaceman_phys_t *sm = st->st_sm;
	const uint8_t *smb = (const uint8_t *)sm;
	uint64_t count = le64toh(sm->sm_ip_block_count);
	uint64_t base = (uint64_t)le64toh((uint64_t)sm->sm_ip_base);
	uint64_t bm_base = (uint64_t)le64toh((uint64_t)sm->sm_ip_bm_base);
	uint32_t bm_blocks = le32toh(sm->sm_ip_bm_size_in_blocks);
	uint32_t ring_blocks = le32toh(sm->sm_ip_bm_block_count);
	uint32_t bs = amp->am_block_size;
	uint32_t xid_off = le32toh(sm->sm_ip_bm_xid_offset);
	uint32_t idx_off = le32toh(sm->sm_ip_bitmap_offset);
	uint32_t next_off = le32toh(sm->sm_ip_bm_free_next_offset);
	uint32_t head = le16toh(sm->sm_ip_bm_free_head);
	uint32_t tail = le16toh(sm->sm_ip_bm_free_tail);
	uint32_t slots, s, steps;
	uint64_t cur;
	size_t bytes;
	int error;

	if (count == 0)
		return 0;	/* no pool: nothing to manage */

	if (bm_blocks == 0 || ring_blocks == 0 || ring_blocks % bm_blocks != 0)
		goto bad;
	slots = ring_blocks / bm_blocks;
	if (slots < 3 || slots >= APFS_IP_SLOT_NONE)
		goto bad;
	if (count > (uint64_t)bm_blocks * bs * 8)
		goto bad;
	if (!apfs_range_valid(amp, base, count) ||
	    !apfs_range_valid(amp, bm_base, ring_blocks))
		goto bad;
	if ((uint64_t)xid_off + 8 > bs || (uint64_t)idx_off + 8 > bs ||
	    (uint64_t)next_off + 2 * (uint64_t)slots > bs)
		goto bad;
	memcpy(&cur, smb + idx_off, sizeof(cur));
	cur = le64toh(cur);
	if (cur >= slots || head >= slots || tail >= slots || head == cur ||
	    tail == cur)
		goto bad;

	st->st_pool_base = base;
	st->st_pool_count = count;
	st->st_pool_bm_base = bm_base;
	st->st_pool_bm_blocks = bm_blocks;
	st->st_pool_slots = slots;
	st->st_pool_cur_slot = (uint32_t)cur;
	st->st_pool_head = head;
	st->st_pool_tail = tail;
	st->st_pool_xid_off = xid_off;
	st->st_pool_idx_off = idx_off;
	st->st_pool_next_off = next_off;

	bytes = (size_t)bm_blocks * bs;
	st->st_pool_next = kmem_alloc(sizeof(uint16_t) * slots, KM_SLEEP);
	st->st_pool_new = kmem_alloc(bytes, KM_SLEEP);
	st->st_pool_cur = kmem_alloc(bytes, KM_SLEEP);
	st->st_pool_prev = kmem_alloc(bytes, KM_SLEEP);
	for (s = 0; s < slots; s++) {
		uint16_t v;

		memcpy(&v, smb + next_off + 2 * s, sizeof(v));
		st->st_pool_next[s] = le16toh(v);
	}

	/* The free list must lead from the head to the tail without cur. */
	s = head;
	for (steps = 0; s != tail; steps++) {
		s = st->st_pool_next[s];
		if (s >= slots || s == cur || steps >= slots)
			goto bad;
	}

	error = apfs_sm_pool_read_slot(st, (uint32_t)cur, st->st_pool_cur);
	if (error != 0)
		return error;
	error = apfs_sm_pool_read_slot(st, tail, st->st_pool_prev);
	if (error != 0)
		return error;
	memcpy(st->st_pool_new, st->st_pool_cur, bytes);

	/* Next-fit: continue after the highest block in use. */
	st->st_pool_cursor = 0;
	for (uint64_t j = count; j > 0; j--) {
		if (apfs_ip_test(st->st_pool_cur, j - 1)) {
			st->st_pool_cursor = j % count;
			break;
		}
	}
	st->st_pool_on = true;
	return 0;

bad:
	printf("apfs: DATA NOT WRITTEN: internal pool bitmap is unusable "
	    "(blocks %llu, bitmap copies %u of %u blocks, head %u, tail %u)\n",
	    (unsigned long long)count, ring_blocks, bm_blocks, head, tail);
	return EINVAL;
}

/* Allocate one pool block, or ENOSPC if no block is safe to hand out. */
static int
apfs_sm_pool_alloc(struct apfs_sm_stage *st, apfs_paddr_t *paddrp)
{
	uint64_t n = st->st_pool_count, j;

	for (uint64_t i = 0; i < n; i++) {
		j = (st->st_pool_cursor + i) % n;
		if (apfs_ip_test(st->st_pool_new, j) ||
		    apfs_ip_test(st->st_pool_cur, j) ||
		    apfs_ip_test(st->st_pool_prev, j))
			continue;
		st->st_pool_new[j >> 3] |= (uint8_t)(1U << (j & 7));
		st->st_pool_cursor = (j + 1) % n;
		*paddrp = (apfs_paddr_t)(st->st_pool_base + j);
		return 0;
	}
	return ENOSPC;
}

/* Release a pool block in the bitmap this transaction builds. */
static void
apfs_sm_pool_free(struct apfs_sm_stage *st, uint64_t paddr)
{
	uint64_t j = paddr - st->st_pool_base;

	if (!apfs_ip_test(st->st_pool_new, j)) {
		printf("apfs: spaceman_update xid=0x%llx pool block %llu is "
		    "released but not marked used in the pool bitmap\n",
		    (unsigned long long)st->st_tx->tx_xid,
		    (unsigned long long)paddr);
		return;
	}
	st->st_pool_new[j >> 3] &= (uint8_t)~(1U << (j & 7));
}

/*
 * Allocate a block for a chunk-info block or a chunk bitmap: from the pool
 * when there is room, otherwise from the main area.
 */
static int
apfs_sm_alloc_meta(struct apfs_sm_stage *st, apfs_paddr_t *paddrp)
{
	int error;

	if (st->st_pool_on) {
		error = apfs_sm_pool_alloc(st, paddrp);
		if (error != ENOSPC)
			return error;
		printf("apfs: spaceman_update xid=0x%llx internal pool is full, "
		    "allocating space manager metadata from the main area\n",
		    (unsigned long long)st->st_tx->tx_xid);
	}
	return apfs_tx_alloc_block(st->st_tx, 1, paddrp);
}

/*
 * Write the pool bitmap built by this transaction to the copy at the head
 * of the free list and advance the ring state in the new space manager.
 */
static int
apfs_sm_pool_commit(struct apfs_sm_stage *st, spaceman_phys_t *new_sm)
{
	struct apfsmount *amp = st->st_amp;
	uint8_t *nb = (uint8_t *)new_sm;
	uint32_t slots = st->st_pool_slots;
	uint32_t old_cur = st->st_pool_cur_slot, old_head = st->st_pool_head;
	uint32_t old_tail = st->st_pool_tail, new_head, new_tail;
	uint64_t v64;
	struct buf *bp;
	int error;

	for (uint32_t b = 0; b < st->st_pool_bm_blocks; b++) {
		apfs_paddr_t paddr = (apfs_paddr_t)(st->st_pool_bm_base +
		    (uint64_t)old_head * st->st_pool_bm_blocks + b);

		error = apfs_getblk(amp, paddr, &bp);
		if (error != 0)
			return error;
		memcpy(bp->b_data, st->st_pool_new + (size_t)b * amp->am_block_size,
		    amp->am_block_size);
		error = apfs_bwrite(amp, paddr, bp);
		if (error != 0)
			return error;
	}

	/* The head copy becomes current; the old current one joins the tail. */
	if (old_head == old_tail) {
		new_head = old_cur;
		new_tail = old_cur;
	} else {
		new_head = st->st_pool_next[old_head];
		new_tail = old_cur;
		st->st_pool_next[old_tail] = (uint16_t)old_cur;
	}
	st->st_pool_next[old_cur] = APFS_IP_SLOT_NONE;
	/* The new current copy is in no list; macOS clears its entry too. */
	st->st_pool_next[old_head] = APFS_IP_SLOT_NONE;

	new_sm->sm_ip_bm_free_head = htole16((uint16_t)new_head);
	new_sm->sm_ip_bm_free_tail = htole16((uint16_t)new_tail);
	v64 = htole64(st->st_tx->tx_xid);
	memcpy(nb + st->st_pool_xid_off, &v64, sizeof(v64));
	v64 = htole64((uint64_t)old_head);
	memcpy(nb + st->st_pool_idx_off, &v64, sizeof(v64));
	for (uint32_t s = 0; s < slots; s++) {
		uint16_t v = htole16(st->st_pool_next[s]);

		memcpy(nb + st->st_pool_next_off + 2 * s, &v, sizeof(v));
	}
	return 0;
}

static int
apfs_sm_stage_chunk(struct apfs_sm_stage *st, uint64_t chk, uint32_t *idxp)
{
	struct apfsmount *amp = st->st_amp;
	struct apfs_sm_chunk_mod *cm;
	struct apfs_sm_cib_mod *cb;
	struct buf *cibbp = NULL, *bmbp = NULL;
	chunk_info_block_phys_t *cib;
	const uint64_t *cib_paddrs;
	apfs_paddr_t old_cib_paddr;
	uint32_t cib_idx, chunk_in_cib, i;
	int error;

	for (i = 0; i < st->st_num_chunks; i++) {
		if (st->st_chunks[i].cm_chunk_idx == chk) {
			*idxp = i;
			return 0;
		}
	}

	cib_idx = chk / st->st_chunks_per_cib;
	chunk_in_cib = chk % st->st_chunks_per_cib;
	if (cib_idx >= st->st_cib_count)
		return ERANGE;

	if (st->st_num_chunks == st->st_cap_chunks) {
		uint32_t new_cap = (st->st_cap_chunks == 0) ? 8 : st->st_cap_chunks * 2;
		struct apfs_sm_chunk_mod *grown;

		grown = kmem_zalloc(sizeof(*grown) * new_cap, KM_SLEEP);
		if (st->st_chunks != NULL) {
			memcpy(grown, st->st_chunks, sizeof(*grown) * st->st_num_chunks);
			kmem_free(st->st_chunks, sizeof(*grown) * st->st_cap_chunks);
		}
		st->st_chunks = grown;
		st->st_cap_chunks = new_cap;
	}

	*idxp = st->st_num_chunks;
	cm = &st->st_chunks[st->st_num_chunks++];
	memset(cm, 0, sizeof(*cm));
	cm->cm_chunk_idx = chk;
	cm->cm_cib_idx = cib_idx;
	cm->cm_chunk_in_cib = chunk_in_cib;
	cm->cm_bitmap = kmem_zalloc(amp->am_block_size, KM_SLEEP);

	cib_paddrs = (const uint64_t *)((const char *)st->st_sm + st->st_addr_offset);
	old_cib_paddr = (apfs_paddr_t)le64toh(cib_paddrs[cib_idx]);
	error = apfs_bread(amp, old_cib_paddr, &cibbp);
	if (error != 0)
		return error;

	cib = (chunk_info_block_phys_t *)cibbp->b_data;
	cm->cm_old_bm = (apfs_paddr_t)le64toh((uint64_t)cib->cib_chunk_info[chunk_in_cib].ci_bitmap_addr);
	if (cm->cm_old_bm != 0) {
		error = apfs_bread(amp, cm->cm_old_bm, &bmbp);
		if (error != 0) {
			brelse(cibbp, 0);
			return error;
		}
		memcpy(cm->cm_bitmap, bmbp->b_data, amp->am_block_size);
		brelse(bmbp, 0);
	}

	for (i = 0; i < st->st_num_cibs; i++) {
		if (st->st_cibs[i].cibm_idx == cib_idx)
			break;
	}
	if (i == st->st_num_cibs) {
		if (st->st_num_cibs == st->st_cap_cibs) {
			uint32_t new_cap = (st->st_cap_cibs == 0) ? 8 : st->st_cap_cibs * 2;
			struct apfs_sm_cib_mod *grown;

			grown = kmem_zalloc(sizeof(*grown) * new_cap, KM_SLEEP);
			if (st->st_cibs != NULL) {
				memcpy(grown, st->st_cibs, sizeof(*grown) * st->st_num_cibs);
				kmem_free(st->st_cibs, sizeof(*grown) * st->st_cap_cibs);
			}
			st->st_cibs = grown;
			st->st_cap_cibs = new_cap;
		}

		cb = &st->st_cibs[st->st_num_cibs++];
		memset(cb, 0, sizeof(*cb));
		cb->cibm_idx = cib_idx;
		cb->cibm_old_paddr = old_cib_paddr;
		cb->cibm_data = kmem_alloc(amp->am_block_size, KM_SLEEP);
		memcpy(cb->cibm_data, cib, amp->am_block_size);
		brelse(cibbp, 0);
		cibbp = NULL;

		error = apfs_sm_alloc_meta(st, &cb->cibm_new_paddr);
		if (error != 0)
			return error;
	}
	if (cibbp != NULL)
		brelse(cibbp, 0);

	error = apfs_sm_alloc_meta(st, &cm->cm_new_bm);
	return error;
}

static int
apfs_sm_stage_blocks(struct apfs_sm_stage *st, apfs_paddr_t paddr, uint64_t count, bool set)
{
	struct apfs_sm_chunk_mod *cm;
	uint32_t idx;
	int error;

	for (uint64_t b = 0; b < count; b++) {
		uint64_t p = paddr + b;
		uint64_t chk = p / st->st_blocks_per_chunk;
		uint32_t bit = p % st->st_blocks_per_chunk;

		/*
		 * Pool blocks are tracked by the pool bitmap. The chunk
		 * bitmaps keep them marked used for good.
		 */
		if (apfs_sm_in_pool(st, p)) {
			if (set) {
				printf("apfs: spaceman_update xid=0x%llx cannot "
				    "allocate pool block %llu from the main "
				    "area\n",
				    (unsigned long long)st->st_tx->tx_xid,
				    (unsigned long long)p);
				return EINVAL;
			}
			apfs_sm_pool_free(st, p);
			continue;
		}

		error = apfs_sm_stage_chunk(st, chk, &idx);
		if (error != 0)
			return error;

		cm = &st->st_chunks[idx];
		if (set) {
			if ((cm->cm_bitmap[bit >> 3] & (1U << (bit & 7))) == 0) {
				cm->cm_bitmap[bit >> 3] |= (1U << (bit & 7));
				cm->cm_alloc_count++;
			}
		} else {
			if ((cm->cm_bitmap[bit >> 3] & (1U << (bit & 7))) != 0) {
				cm->cm_bitmap[bit >> 3] &= ~(1U << (bit & 7));
				cm->cm_free_count++;
			}
		}
	}
	return 0;
}

static void
apfs_sm_stage_destroy(struct apfs_sm_stage *st, uint32_t block_size)
{
	for (uint32_t i = 0; i < st->st_num_chunks; i++) {
		if (st->st_chunks[i].cm_bitmap != NULL)
			kmem_free(st->st_chunks[i].cm_bitmap, block_size);
	}
	if (st->st_chunks != NULL)
		kmem_free(st->st_chunks, sizeof(*st->st_chunks) * st->st_cap_chunks);
	for (uint32_t j = 0; j < st->st_num_cibs; j++) {
		if (st->st_cibs[j].cibm_data != NULL)
			kmem_free(st->st_cibs[j].cibm_data, block_size);
	}
	if (st->st_cibs != NULL)
		kmem_free(st->st_cibs, sizeof(*st->st_cibs) * st->st_cap_cibs);
	if (st->st_pool_next != NULL)
		kmem_free(st->st_pool_next,
		    sizeof(uint16_t) * st->st_pool_slots);
	if (st->st_pool_new != NULL)
		kmem_free(st->st_pool_new,
		    (size_t)st->st_pool_bm_blocks * block_size);
	if (st->st_pool_cur != NULL)
		kmem_free(st->st_pool_cur,
		    (size_t)st->st_pool_bm_blocks * block_size);
	if (st->st_pool_prev != NULL)
		kmem_free(st->st_pool_prev,
		    (size_t)st->st_pool_bm_blocks * block_size);
	st->st_pool_next = NULL;
	st->st_pool_new = NULL;
	st->st_pool_cur = NULL;
	st->st_pool_prev = NULL;
	st->st_pool_on = false;
	st->st_chunks = NULL;
	st->st_cibs = NULL;
	st->st_num_chunks = 0;
	st->st_cap_chunks = 0;
	st->st_num_cibs = 0;
	st->st_cap_cibs = 0;
}

static int
apfs_fq_reap_cb(void *arg, const void *k, size_t klen, const void *v, size_t vlen)
{
	struct apfs_fq_reap *reap = arg;
	const spaceman_free_queue_key_t *key = k;
	uint64_t count;

	if (klen != sizeof(*key) || (vlen != sizeof(count) && vlen != 0))
		return EINVAL;
	if (vlen == 0)
		count = htole64(1);	/* ghost entry: one block, length implied */
	else
		memcpy(&count, v, sizeof(count));
	if (le64toh(key->sfqk_xid) >= reap->xid)
		return 0;
	if (reap->count == APFS_FQ_REAP_BATCH) {
		memcpy(&reap->resume_key, key, sizeof(reap->resume_key));
		reap->more = true;
		return APFS_FQ_REAP_BATCH_FULL;
	}
	reap->spans[reap->count].fs_paddr = le64toh(key->sfqk_paddr);
	reap->spans[reap->count].fs_count = le64toh(count);
	reap->count++;
	return 0;
}

/*
 * Release every entry of one free-queue tree that is older than this
 * transaction: clear its blocks in the staged bitmaps, then the tree's own
 * root block if it lives in bitmap space. The walk is done in batches and
 * resumes from the last unread key, so the number of entries is not limited.
 *
 * With stage false the tree is only walked and nothing is freed. A queue
 * written by another implementation is walked this way first, so a tree
 * that cannot be read frees none of its blocks. Freeing some of its
 * entries and keeping the tree would free them again at the next commit.
 */
static int
apfs_fq_reap_tree(struct apfsmount *amp, apfs_tx_t *tx,
    struct apfs_sm_stage *st, struct apfs_fq_reap *reap, oid_t tree_oid,
    bool stage)
{
	spaceman_free_queue_key_t start_key;
	apfs_paddr_t prev_fq_paddr;
	int error;

	memset(&start_key, 0, sizeof(start_key));
	error = apfs_checkpoint_lookup(amp, tree_oid, 0, &prev_fq_paddr);
	if (error != 0)
		return error;

	reap->xid = tx->tx_xid;
	reap->more = true;
	while (reap->more) {
		reap->count = 0;
		reap->more = false;
		error = apfs_btree_iterate(amp, 0, (oid_t)prev_fq_paddr,
		    &start_key, sizeof(start_key), apfs_fq_reap_cb, reap);
		if (error == APFS_FQ_REAP_BATCH_FULL)
			error = 0;
		if (error != 0)
			return error;

		for (uint32_t f = 0; stage && f < reap->count; f++) {
			error = apfs_sm_stage_blocks(st, reap->spans[f].fs_paddr,
			    reap->spans[f].fs_count, false);
			if (error != 0)
				return error;
		}
		if (reap->more)
			start_key = reap->resume_key;
	}

	/* A tree inside the checkpoint data ring is not bitmap space. */
	if (stage && !apfs_paddr_in_xp_data(amp, (uint64_t)prev_fq_paddr))
		error = apfs_sm_stage_blocks(st, prev_fq_paddr, 1, false);
	return error;
}

/*
 * The space manager has three free-queue slots: sm_fq[0] (SFQ_IP, frees of
 * internal-pool blocks), sm_fq[1] (SFQ_MAIN, frees of ordinary blocks) and
 * sm_fq[2]. They are separate because the two kinds of block are tracked
 * by different bitmaps: a pool block is cleared in the pool bitmap, an
 * ordinary block in a chunk bitmap. Every slot is released by the same walk
 * (apfs_fq_reap_tree), and apfs_sm_stage_blocks sends each block to the
 * right bitmap, so no slot needs special treatment. This driver writes its
 * own frees into sm_fq[1] only, because it frees pool blocks directly in
 * the pool bitmap and never queues them.
 */

/* Number of free-queue entries that fit in one fixed-size leaf root node. */
static uint32_t
apfs_fq_leaf_capacity(struct apfsmount *amp)
{
	uint32_t overhead = sizeof(btree_node_phys_t) + sizeof(btree_info_t);
	uint32_t per_entry = sizeof(btree_toc_fixed_entry_t) +
	    sizeof(spaceman_free_queue_key_t) + sizeof(uint64_t);

	if (amp->am_block_size <= overhead)
		return 0;
	return (amp->am_block_size - overhead) / per_entry;
}


/*
 * Write one free-queue tree, a single root leaf, at paddr as ephemeral object
 * oid. The tree may be empty (n == 0): macOS keeps a tree for each of the two
 * queue slots in every checkpoint it writes, and so does this driver, so a
 * queue never loses its tree object when it has no entries.
 */
static int
apfs_fq_write_tree(struct apfsmount *amp, apfs_tx_t *tx, apfs_paddr_t paddr,
    oid_t oid, const apfs_free_span_t *spans, uint32_t n)
{
	spaceman_free_queue_key_t *fq_keys = NULL;
	uint64_t *fq_vals = NULL;
	struct apfs_btree_entry_ref *fq_refs = NULL;
	struct buf *bp;
	btree_info_t fq_info;
	int error;

	if (n > 0) {
		fq_keys = kmem_alloc(sizeof(*fq_keys) * n, KM_SLEEP);
		fq_vals = kmem_alloc(sizeof(*fq_vals) * n, KM_SLEEP);
		fq_refs = kmem_alloc(sizeof(*fq_refs) * n, KM_SLEEP);
	}
	for (uint32_t i = 0; i < n; i++) {
		fq_keys[i].sfqk_xid = htole64(tx->tx_xid);
		fq_keys[i].sfqk_paddr =
		    (apfs_paddr_t)htole64((uint64_t)spans[i].fs_paddr);
		fq_vals[i] = htole64(spans[i].fs_count);
		fq_refs[i].key = &fq_keys[i];
		fq_refs[i].key_len = sizeof(fq_keys[i]);
		fq_refs[i].val = &fq_vals[i];
		fq_refs[i].val_len = sizeof(fq_vals[i]);
	}

	memset(&fq_info, 0, sizeof(fq_info));
	/*
	 * macOS writes its free-queue trees with these three flags (0xe).
	 * Entries here carry explicit lengths, which a tree that allows
	 * ghosts also holds.
	 */
	fq_info.bt_flags = htole32(BTREE_SEQUENTIAL_INSERT |
	    BTREE_ALLOW_GHOSTS | BTREE_EPHEMERAL);
	fq_info.bt_node_size = htole32(amp->am_block_size);
	fq_info.bt_key_size = htole32(sizeof(spaceman_free_queue_key_t));
	fq_info.bt_val_size = htole32(sizeof(uint64_t));
	fq_info.bt_longest_key = htole32(sizeof(spaceman_free_queue_key_t));
	fq_info.bt_longest_val = htole32(sizeof(uint64_t));
	fq_info.bt_key_count = htole64(n);
	fq_info.bt_node_count = htole64(1);

	error = apfs_getblk(amp, paddr, &bp);
	if (error == 0) {
		error = apfs_btree_write_node_entries(amp, bp->b_data,
		    BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE, 0,
		    fq_refs, n, &fq_info);
		if (error != 0) {
			brelse(bp, 0);
		} else {
			btree_node_phys_t *fq_node =
			    (btree_node_phys_t *)bp->b_data;

			apfs_obj_init(&fq_node->btn_o, oid, tx->tx_xid,
			    OBJ_BTREE | OBJ_EPHEMERAL,
			    OBJECT_TYPE_SPACEMAN_FREE_QUEUE);
			apfs_obj_set_cksum(amp, fq_node);
			error = apfs_bwrite(amp, paddr, bp);
		}
	}
	if (n > 0) {
		kmem_free(fq_keys, sizeof(*fq_keys) * n);
		kmem_free(fq_vals, sizeof(*fq_vals) * n);
		kmem_free(fq_refs, sizeof(*fq_refs) * n);
	}
	if (error != 0)
		printf("apfs: DATA NOT WRITTEN: xid=0x%llx cannot write "
		    "free-queue tree oid %llu at block %lld entries=%u "
		    "error=%d\n", (unsigned long long)tx->tx_xid,
		    (unsigned long long)oid, (long long)paddr, n, error);
	return error;
}

/* APFS_SM_FQ_BEGIN: extracted verbatim by tests/fs/apfs/t_spaceman_fq.c */
/*
 * Node limits macOS records for the two free-queue slots: the pool queue
 * (slot 0) and the main queue (slot 1). The limit belongs to the slot, so
 * it is carried forward from the previous space manager. A value of 0 means
 * the slot was never set (a space manager written by an older driver), and
 * the macOS value is used.
 */
#define APFS_FQ_LIMIT_POOL	1
#define APFS_FQ_LIMIT_MAIN	512

/*
 * The main queue's limit macOS writes grows with the container and is capped
 * at 512: 15 at 2 chunks, 213 at 15 chunks, 512 at 116 chunks. This line is
 * fitted to the two small sizes seen (it is not derived); a fixed 512 on a
 * 15 chunk container was rejected by the macOS kernel. Used only when a slot
 * has no limit; an existing limit is always carried forward.
 */
static uint16_t
apfs_fq_limit_main(uint64_t chunks)
{
	uint64_t limit;

	if (chunks <= 2)
		return 15;
	limit = 15 + ((chunks - 2) * 198 + 6) / 13;
	return limit > APFS_FQ_LIMIT_MAIN ? APFS_FQ_LIMIT_MAIN : (uint16_t)limit;
}

/*
 * Set the free-queue slots of the space manager block being written.
 *
 * Slots 0 (pool queue) and 1 (main queue) always name a tree, whether or
 * not they have entries, and keep their node limit. Every macOS-written
 * checkpoint examined has both trees. A slot that could not be released
 * (legacy_kept) is left as it was. fq1_count is the number of blocks held
 * by the main queue's tree in this checkpoint (0 when it is empty).
 */
static void
apfs_sm_fq_slots_set(spaceman_phys_t *new_sm, const spaceman_phys_t *old_sm,
    const bool legacy_kept[3], oid_t fq0_oid, oid_t fq1_oid,
    uint64_t fq1_count, xid_t xid)
{
	/*
	 * Reaped queues are cleared; a queue that could not be read is kept
	 * as it was, to be tried again at the next commit.
	 */
	for (int k = 0; k < 3; k++) {
		if (!legacy_kept[k])
			memset(&new_sm->sm_fq[k], 0, sizeof(new_sm->sm_fq[k]));
	}
	/*
	 * The node limit belongs to the queue slot, not to one tree, so carry
	 * it forward (or take macOS's value when the slot never had one).
	 */
	if (!legacy_kept[0]) {
		new_sm->sm_fq[0].sfq_tree_node_limit =
		    old_sm->sm_fq[0].sfq_tree_node_limit != 0 ?
		    old_sm->sm_fq[0].sfq_tree_node_limit :
		    htole16(APFS_FQ_LIMIT_POOL);
		new_sm->sm_fq[0].sfq_tree_oid = htole64(fq0_oid);
	}
	if (!legacy_kept[1]) {
		new_sm->sm_fq[1].sfq_tree_node_limit =
		    old_sm->sm_fq[1].sfq_tree_node_limit != 0 ?
		    old_sm->sm_fq[1].sfq_tree_node_limit :
		    htole16(apfs_fq_limit_main(
		    le64toh(old_sm->sm_dev[0].sm_chunk_count)));
		new_sm->sm_fq[1].sfq_tree_oid = htole64(fq1_oid);
		if (fq1_count > 0) {
			new_sm->sm_fq[1].sfq_count = htole64(fq1_count);
			new_sm->sm_fq[1].sfq_oldest_xid = htole64(xid);
		}
	}
}
/* APFS_SM_FQ_END */

int
apfs_spaceman_tx_update(apfs_tx_t *tx)
{
	struct apfsmount *amp;
	struct buf *smbp = NULL, *bp = NULL;
	spaceman_phys_t *sm, *sm_copy = NULL, *new_sm = NULL;
	apfs_paddr_t sm_paddr, new_sm_paddr;
	apfs_paddr_t fq_paddr = 0, fq0_paddr = 0;
	oid_t fq_oid = 0, fq0_oid = 0;
	struct apfs_sm_stage st;
	struct apfs_fq_reap *reap = NULL;
	bool legacy_kept[3] = { false, false, false };
	uint32_t blocks_per_chunk, chunks_per_cib, cib_count, addr_offset;
	int error = 0;

	if (tx == NULL || tx->tx_amp == NULL ||
	    (tx->tx_state != APFS_TX_STATE_ACTIVE && tx->tx_state != APFS_TX_STATE_COMMITTING))
		return EINVAL;

	memset(&st, 0, sizeof(st));
	amp = tx->tx_amp;
	APFS_TRACE("spaceman_update xid=0x%llx begin allocations=%llu frees=%u\n",
	    (unsigned long long)tx->tx_xid,
	    (unsigned long long)tx->tx_resv.rt_count, tx->tx_free_count);
	if (LIST_EMPTY(&tx->tx_resv.rt_entries) && tx->tx_free_count == 0 &&
	    amp->am_spill_count == 0 && amp->am_fq_oldest_xid == 0)
		return 0;

	if (le64toh(amp->am_nx.nx_spaceman_oid) == 0)
		return EINVAL;

	error = apfs_checkpoint_lookup(amp, le64toh(amp->am_nx.nx_spaceman_oid), 0, &sm_paddr);
	if (error != 0)
		return error;

	error = apfs_bread(amp, sm_paddr, &smbp);
	if (error != 0)
		return error;

	sm = (spaceman_phys_t *)smbp->b_data;
	blocks_per_chunk = le32toh(sm->sm_blocks_per_chunk);
	chunks_per_cib = le32toh(sm->sm_chunks_per_cib);
	cib_count = le32toh(sm->sm_dev[0].sm_cib_count);
	addr_offset = le32toh(sm->sm_dev[0].sm_addr_offset);

	if (blocks_per_chunk == 0 || chunks_per_cib == 0 || cib_count == 0) {
		brelse(smbp, 0);
		return EINVAL;
	}

	/* Allocation rereads the Space Manager block through the buffer cache. */
	sm_copy = kmem_alloc(amp->am_block_size, KM_SLEEP);
	memcpy(sm_copy, smbp->b_data, amp->am_block_size);
	brelse(smbp, 0);
	smbp = NULL;
	sm = sm_copy;

	st.st_amp = amp;
	st.st_tx = tx;
	st.st_sm = sm;
	st.st_blocks_per_chunk = blocks_per_chunk;
	st.st_chunks_per_cib = chunks_per_cib;
	st.st_cib_count = cib_count;
	st.st_addr_offset = addr_offset;

	/* Load the pool bitmap ring before anything is allocated or freed. */
	error = apfs_sm_pool_init(&st);
	if (error != 0)
		goto out;

	/*
	 * Phase 1: release the entries of the previous free-queue trees.
	 * All three slots are released the same way, whoever wrote them: an
	 * entry that lies in the internal pool is cleared in the pool bitmap
	 * (apfs_sm_stage_blocks), any other entry in the chunk bitmaps. That
	 * makes this driver behave like another macOS writer, which reaps
	 * its own pool queue as well. A queue that cannot be read is kept
	 * and tried again at the next commit, so no block is lost and the
	 * commit does not fail because of it.
	 */
	reap = kmem_zalloc(sizeof(*reap), KM_SLEEP);
	for (int k = 0; k < 3; k++) {
		oid_t legacy_oid = le64toh(sm->sm_fq[k].sfq_tree_oid);
		int legacy_error;

		if (legacy_oid == 0)
			continue;
		/* Walk first: an unreadable queue must free none of its blocks */
		legacy_error = apfs_fq_reap_tree(amp, tx, &st, reap,
		    legacy_oid, false);
		if (legacy_error == 0) {
			/* Readable: free it for real; a failure aborts the commit */
			error = apfs_fq_reap_tree(amp, tx, &st, reap,
			    legacy_oid, true);
			if (error != 0)
				goto out;
		}
		if (legacy_error != 0) {
			printf("apfs: spaceman_update xid=0x%llx free queue %d "
			    "(tree %llu) cannot be released error=%d, kept "
			    "for the next commit\n",
			    (unsigned long long)tx->tx_xid, k,
			    (unsigned long long)legacy_oid, legacy_error);
			legacy_kept[k] = true;
		}
	}

	/* The new Space Manager is an ephemeral object in the data ring. */
	error = apfs_tx_alloc_ephemeral(tx, &new_sm_paddr);
	if (error != 0)
		goto out;

	/*
	 * Phase 2: set the bits of every reservation. Staging a chunk may add
	 * new reservations for its bitmap and CIB, so repeat until a pass
	 * creates no new chunk or CIB.
	 */
	bool new_allocs = true;
	while (new_allocs) {
		apfs_resv_entry_t *re;
		uint32_t before = st.st_num_chunks + st.st_num_cibs;

		LIST_FOREACH(re, &tx->tx_resv.rt_entries, re_link) {
			error = apfs_sm_stage_blocks(&st, re->re_paddr, re->re_block_count, true);
			if (error != 0)
				goto out;
		}
		new_allocs = (st.st_num_chunks + st.st_num_cibs) != before;
	}

	/*
	 * Staging is complete. Every bitmap block and chunk-info block that was
	 * rewritten replaces a block of the previous checkpoint, so queue the
	 * old ones for freeing. Adding to the list allocates no blocks. A
	 * replaced block inside the internal pool is not queued: it is
	 * cleared in the new pool bitmap, and the allocator will not reuse it
	 * until the checkpoint that still references it is gone.
	 */
	for (uint32_t i = 0; i < st.st_num_chunks; i++) {
		if (st.st_chunks[i].cm_old_bm == 0)
			continue;
		if (apfs_sm_in_pool(&st, (uint64_t)st.st_chunks[i].cm_old_bm)) {
			apfs_sm_pool_free(&st,
			    (uint64_t)st.st_chunks[i].cm_old_bm);
			continue;
		}
		error = apfs_free_queue_add(tx, st.st_chunks[i].cm_old_bm, 1);
		if (error != 0)
			goto out;
	}
	for (uint32_t j = 0; j < st.st_num_cibs; j++) {
		if (st.st_cibs[j].cibm_old_paddr == 0)
			continue;
		if (apfs_sm_in_pool(&st,
		    (uint64_t)st.st_cibs[j].cibm_old_paddr)) {
			apfs_sm_pool_free(&st,
			    (uint64_t)st.st_cibs[j].cibm_old_paddr);
			continue;
		}
		error = apfs_free_queue_add(tx, st.st_cibs[j].cibm_old_paddr, 1);
		if (error != 0)
			goto out;
	}

	/*
	 * Everything waiting to be freed: this transaction's frees plus the
	 * mount's spill list. One free-queue tree node holds a fixed number of
	 * entries. The lowest addresses go into this checkpoint's tree. The
	 * rest is kept, and the commit moves it to the spill list once the
	 * checkpoint is on disk, so no free is ever dropped.
	 */
	/* A retained main queue leaves no slot for a new tree. */
	error = apfs_spill_prepare(tx, apfs_fq_leaf_capacity(amp), legacy_kept[1]);
	if (error != 0)
		goto out;

	/*
	 * Every checkpoint carries a tree for the pool queue (slot 0) and one
	 * for the main queue (slot 1), even when a queue is empty. This driver
	 * never queues pool frees (it clears pool blocks in the pool bitmap),
	 * so its slot 0 tree is always empty. A queue that could not be
	 * released stays as it is and gets no new tree.
	 */
	if (!legacy_kept[0]) {
		fq0_oid = le64toh(amp->am_nx.nx_next_oid);
		amp->am_nx.nx_next_oid = htole64(fq0_oid + 1);
		error = apfs_tx_alloc_ephemeral(tx, &fq0_paddr);
		if (error != 0)
			goto out;
	}
	if (!legacy_kept[1]) {
		fq_oid = le64toh(amp->am_nx.nx_next_oid);
		amp->am_nx.nx_next_oid = htole64(fq_oid + 1);
		error = apfs_tx_alloc_ephemeral(tx, &fq_paddr);
		if (error != 0)
			goto out;
	}

	/* Writes start only after the walk and all staging have completed. */

	/* 1. Write all modified bitmap blocks */
	for (uint32_t i = 0; i < st.st_num_chunks; i++) {
		error = apfs_getblk(amp, st.st_chunks[i].cm_new_bm, &bp);
		if (error != 0)
			goto out;
		memcpy(bp->b_data, st.st_chunks[i].cm_bitmap, amp->am_block_size);
		error = apfs_bwrite(amp, st.st_chunks[i].cm_new_bm, bp);
		if (error != 0)
			goto out;
	}

	/* 2. Write all modified CIB blocks */
	for (uint32_t j = 0; j < st.st_num_cibs; j++) {
		chunk_info_block_phys_t *cib = st.st_cibs[j].cibm_data;
		apfs_obj_init(cib, (oid_t)st.st_cibs[j].cibm_new_paddr, tx->tx_xid,
		    OBJ_SPACEMAN_CIB | OBJ_PHYSICAL, 0);

		for (uint32_t i = 0; i < st.st_num_chunks; i++) {
			if (st.st_chunks[i].cm_cib_idx == st.st_cibs[j].cibm_idx) {
				chunk_info_phys_t *ci = &cib->cib_chunk_info[st.st_chunks[i].cm_chunk_in_cib];
				uint32_t old_free = le32toh(ci->ci_free_count);
				uint32_t new_ci_free = old_free + st.st_chunks[i].cm_free_count;
				if (new_ci_free >= st.st_chunks[i].cm_alloc_count)
					new_ci_free -= st.st_chunks[i].cm_alloc_count;
				else
					new_ci_free = 0;
				ci->ci_xid = htole64(tx->tx_xid);
				ci->ci_free_count = htole32(new_ci_free);
				ci->ci_bitmap_addr = (apfs_paddr_t)htole64((uint64_t)st.st_chunks[i].cm_new_bm);
			}
		}
		apfs_obj_set_cksum(amp, cib);

		error = apfs_getblk(amp, st.st_cibs[j].cibm_new_paddr, &bp);
		if (error != 0)
			goto out;
		memcpy(bp->b_data, cib, amp->am_block_size);
		error = apfs_bwrite(amp, st.st_cibs[j].cibm_new_paddr, bp);
		if (error != 0)
			goto out;
	}

	/* 3. Write Space Manager block */
	new_sm = (spaceman_phys_t *)kmem_alloc(amp->am_block_size, KM_SLEEP);
	memcpy(new_sm, sm, amp->am_block_size);
	apfs_obj_init(new_sm, le64toh(amp->am_nx.nx_spaceman_oid), tx->tx_xid,
	    OBJ_SPACEMAN | OBJ_EPHEMERAL, 0);

	uint64_t total_freed = 0;
	for (uint32_t i = 0; i < st.st_num_chunks; i++)
		total_freed += st.st_chunks[i].cm_free_count;

	uint64_t old_sm_free = le64toh(new_sm->sm_dev[0].sm_free_count);
	uint64_t total_allocated = tx->tx_resv.rt_count;
	uint64_t new_sm_free_val = (old_sm_free + total_freed >= total_allocated) ?
	    (old_sm_free + total_freed - total_allocated) : 0;
	new_sm->sm_dev[0].sm_free_count = htole64(new_sm_free_val);

	uint64_t frees_sum = 0;
	for (uint32_t i = 0; i < tx->tx_fq_in_tree; i++)
		frees_sum += tx->tx_fq_spans[i].fs_count;
	apfs_sm_fq_slots_set(new_sm, sm, legacy_kept, fq0_oid, fq_oid,
	    frees_sum, tx->tx_xid);
	/*
	 * Oldest XID among the queues this checkpoint keeps. Slot 0 is the
	 * pool queue and does not hold back ring reuse (see mount).
	 */
	tx->tx_fq_oldest = 0;
	for (int k = 1; k < 3; k++) {
		xid_t q_oldest;

		if (le64toh(new_sm->sm_fq[k].sfq_count) == 0)
			continue;
		q_oldest = le64toh(new_sm->sm_fq[k].sfq_oldest_xid);
		if (tx->tx_fq_oldest == 0 || q_oldest < tx->tx_fq_oldest)
			tx->tx_fq_oldest = q_oldest;
	}

	uint64_t *sm_cib_paddrs = (uint64_t *)((char *)new_sm + addr_offset);
	for (uint32_t j = 0; j < st.st_num_cibs; j++) {
		sm_cib_paddrs[st.st_cibs[j].cibm_idx] = htole64((uint64_t)st.st_cibs[j].cibm_new_paddr);
	}

	/* The new pool bitmap goes to the next ring copy, and the ring turns. */
	if (st.st_pool_on) {
		error = apfs_sm_pool_commit(&st, new_sm);
		if (error != 0)
			goto out;
	}

	apfs_obj_set_cksum(amp, new_sm);

	error = apfs_getblk(amp, new_sm_paddr, &bp);
	if (error != 0)
		goto out;
	memcpy(bp->b_data, new_sm, amp->am_block_size);
	error = apfs_bwrite(amp, new_sm_paddr, bp);
	if (error != 0)
		goto out;

	/*
	 * 3b. Write the free-queue trees: the pool queue's (always empty here)
	 * and the main queue's, which holds this checkpoint's freed extents.
	 */
	if (!legacy_kept[0]) {
		error = apfs_fq_write_tree(amp, tx, fq0_paddr, fq0_oid, NULL, 0);
		if (error != 0)
			goto out;
	}
	if (!legacy_kept[1]) {
		error = apfs_fq_write_tree(amp, tx, fq_paddr, fq_oid,
		    tx->tx_fq_spans, tx->tx_fq_in_tree);
		if (error != 0)
			goto out;
	}

	/* 4. Register Space Manager mapping in transaction */
	error = apfs_tx_add_mapping(tx, OBJ_SPACEMAN | OBJ_EPHEMERAL, 0,
	    amp->am_block_size, 0, le64toh(amp->am_nx.nx_spaceman_oid), new_sm_paddr);
	if (error != 0)
		goto out;

	/*
	 * The previous free-queue tree was reaped above, so its mapping would
	 * only linger and fill the mapping table.
	 */
	for (int k = 0; k < 3; k++) {
		oid_t old_oid = le64toh(sm->sm_fq[k].sfq_tree_oid);

		if (old_oid != 0 && old_oid != fq_oid && old_oid != fq0_oid &&
		    !legacy_kept[k])
			apfs_tx_remove_mapping(tx, 0, old_oid);
	}
	/*
	 * The nodes of a reaped legacy tree are ephemeral objects too. Once
	 * every old queue is reaped, no mapping of a free-queue object other
	 * than the new tree may remain, or it would use a ring slot for good.
	 * If a queue was kept because it could not be read, its interior
	 * nodes are not known, so nothing is removed.
	 */
	if (!legacy_kept[0] && !legacy_kept[1] && !legacy_kept[2]) {
		for (uint32_t i = 0; i < tx->tx_map_count; ) {
			if (le32toh(tx->tx_mappings[i].cpm_subtype) ==
			    OBJECT_TYPE_SPACEMAN_FREE_QUEUE &&
			    le64toh(tx->tx_mappings[i].cpm_oid) != fq_oid &&
			    le64toh(tx->tx_mappings[i].cpm_oid) != fq0_oid) {
				for (uint32_t j = i + 1; j < tx->tx_map_count; j++)
					tx->tx_mappings[j - 1] = tx->tx_mappings[j];
				tx->tx_map_count--;
				continue;
			}
			i++;
		}
	}

	/* 5. Register the free-queue B-tree root mappings in the transaction */
	if (!legacy_kept[0]) {
		error = apfs_tx_add_mapping(tx, OBJ_BTREE | OBJ_EPHEMERAL,
		    OBJECT_TYPE_SPACEMAN_FREE_QUEUE, amp->am_block_size, 0,
		    fq0_oid, fq0_paddr);
		if (error != 0)
			goto out;
	}
	if (!legacy_kept[1]) {
		error = apfs_tx_add_mapping(tx, OBJ_BTREE | OBJ_EPHEMERAL,
		    OBJECT_TYPE_SPACEMAN_FREE_QUEUE, amp->am_block_size, 0,
		    fq_oid, fq_paddr);
	}

out:
	if (smbp != NULL)
		brelse(smbp, 0);
	if (sm_copy != NULL)
		kmem_free(sm_copy, amp->am_block_size);
	if (new_sm != NULL)
		kmem_free(new_sm, amp->am_block_size);
	if (reap != NULL)
		kmem_free(reap, sizeof(*reap));
	apfs_sm_stage_destroy(&st, amp->am_block_size);

	APFS_TRACE("spaceman_update xid=0x%llx complete error=%d chunks=%u cibs=%u\n",
	    (unsigned long long)tx->tx_xid, error, st.st_num_chunks, st.st_num_cibs);
	return error;
}

/* APFS_VOL_CNT_BEGIN */
/*
 * Add the blocks a transaction gave to the volume (alloced) and took from it
 * (freed) to the volume superblock counters. apfs_fs_alloc_count holds the
 * blocks the volume owns now; apfs_total_blocks_alloced and _freed only grow.
 * Returns false when the frees exceed the blocks the volume owned, in which
 * case the allocation count is set to 0 instead of wrapping.
 */
static bool
apfs_sb_count_blocks(apfs_superblock_t *sb, uint64_t alloced, uint64_t freed)
{
	uint64_t owned = le64toh(sb->apfs_fs_alloc_count) + alloced;
	bool ok = true;

	if (freed > owned) {
		owned = 0;
		ok = false;
	} else
		owned -= freed;
	sb->apfs_fs_alloc_count = htole64(owned);
	sb->apfs_total_blocks_alloced = htole64(
	    le64toh(sb->apfs_total_blocks_alloced) + alloced);
	sb->apfs_total_blocks_freed = htole64(
	    le64toh(sb->apfs_total_blocks_freed) + freed);
	return ok;
}

/*
 * Change the object counter that matches a file type (S_IFMT bits) by +1 or
 * -1: regular files, symlinks, directories (the root and private directories
 * are not counted, as on macOS), or other objects. A counter never wraps
 * below 0.
 */
static void
apfs_sb_count_object(apfs_superblock_t *sb, uint16_t fmt, int delta)
{
	uint64_t *cnt, cur;

	switch (fmt & S_IFMT) {
	case S_IFREG:
		cnt = &sb->apfs_num_files;
		break;
	case S_IFLNK:
		cnt = &sb->apfs_num_symlinks;
		break;
	case S_IFDIR:
		cnt = &sb->apfs_num_directories;
		break;
	default:
		cnt = &sb->apfs_num_other_fsobjects;
		break;
	}
	cur = le64toh(*cnt);
	if (delta < 0)
		cur = cur > 0 ? cur - 1 : 0;
	else
		cur++;
	*cnt = htole64(cur);
}
/* APFS_VOL_CNT_END */

static int
apfs_tx_stage_superblock(apfs_tx_t *tx)
{
	struct apfsmount *amp = tx->tx_amp;
	struct buf *bp;
	apfs_superblock_t new_sb;
	apfs_superblock_t *sb;
	apfs_paddr_t paddr, old_paddr = 0;
	bool old_valid = false;
	oid_t fs_oid, omap_oid;
	uint32_t type, subtype;
	int error;

	/*
	 * Every block the volume gained or lost in this transaction is
	 * added to the volume's counters here, in the superblock this
	 * transaction writes. All volume-owned allocations happen before
	 * this point (file data, tree nodes, the volume object map); what
	 * the rest of the commit allocates or frees (volume superblock
	 * copy, container object map, space manager, checkpoint objects)
	 * belongs to the container and is not counted. fs_alloc_count
	 * follows macOS: every volume block except the superblock.
	 */
	tx->tx_uncounted++;
	if (tx->tx_vol_alloced != 0 || tx->tx_vol_freed != 0) {
		if (!apfs_sb_count_blocks(&amp->am_sb, tx->tx_vol_alloced,
		    tx->tx_vol_freed))
			printf("apfs: stage_superblock xid=0x%llx volume frees "
			    "%llu exceed the blocks the volume owned, the "
			    "allocation count is set to 0\n",
			    (unsigned long long)tx->tx_xid,
			    (unsigned long long)tx->tx_vol_freed);
	}

	if (memcmp(&tx->tx_sb_snapshot, &amp->am_sb,
	    sizeof(amp->am_sb)) == 0)
		return 0;

	fs_oid = le64toh(amp->am_sb.apfs_o.o_oid);
	omap_oid = le64toh(amp->am_nx.nx_omap_oid);
	type = le32toh(amp->am_sb.apfs_o.o_type);
	subtype = le32toh(amp->am_sb.apfs_o.o_subtype);
	if (fs_oid == 0 || omap_oid == 0 ||
	    (type & OBJECT_TYPE_MASK) != OBJ_FS)
		return EINVAL;

	error = apfs_tx_alloc_block(tx, 1, &paddr);
	if (error != 0)
		return error;
	error = apfs_getblk(amp, paddr, &bp);
	if (error != 0)
		return error;

	memcpy(&new_sb, &amp->am_sb, sizeof(new_sb));
	sb = &new_sb;
	apfs_obj_init(&sb->apfs_o, fs_oid, tx->tx_xid, type, subtype);
	/*
	 * Record this implementation in the volume's modification history,
	 * newest entry first, so other readers can tell who last wrote it.
	 */
	{
		static const char mod_id[] = "NetBSD apfs";
		struct apfs_modified_by *mb = sb->apfs_modified_by;
		struct timespec ts;
		uint64_t now_ns;

		nanotime(&ts);
		now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
		if (memcmp(mb[0].id, mod_id, sizeof(mod_id)) != 0) {
			memmove(&mb[1], &mb[0],
			    (APFS_MAX_HIST - 1) * sizeof(mb[0]));
			memset(&mb[0], 0, sizeof(mb[0]));
			memcpy(mb[0].id, mod_id, sizeof(mod_id));
		}
		mb[0].timestamp = htole64(now_ns);
		mb[0].last_xid = htole64(tx->tx_xid);
		sb->apfs_last_mod_time = htole64(now_ns);
	}
	memset(bp->b_data, 0, amp->am_block_size);
	/*
	 * Fields past apfs_superblock_t belong to the volume's other writers
	 * (macOS keeps clone info there). Start from the previous copy of the
	 * volume superblock so that data is carried forward, not dropped.
	 */
	error = apfs_omap_lookup(amp, omap_oid, fs_oid, tx->tx_xid - 1,
	    &old_paddr);
	/* The copy this one replaces must be freed once the new one is live */
	if (error == 0 && old_paddr != paddr)
		old_valid = true;
	if (error == 0 && old_paddr != paddr) {
		struct buf *old_bp;

		error = apfs_bread(amp, old_paddr, &old_bp);
		if (error == 0) {
			memcpy(bp->b_data, old_bp->b_data, amp->am_block_size);
			brelse(old_bp, 0);
		}
	}
	if (error != 0) {
		printf("apfs: stage_superblock xid=0x%llx cannot read the "
		    "previous volume superblock error=%d, its tail is not "
		    "carried forward\n", (unsigned long long)tx->tx_xid,
		    error);
		memset(bp->b_data, 0, amp->am_block_size);
	} else if (sizeof(*sb) <= APFS_VSB_LAST_XID_OFF &&
	    amp->am_block_size >= APFS_VSB_LAST_XID_OFF + sizeof(uint64_t)) {
		/*
		 * macOS keeps the XID of its latest commit in this tail field
		 * on every commit; it is not in the reference. It is kept in
		 * step so the volume does not look as if it missed commits.
		 */
		le64enc((uint8_t *)bp->b_data + APFS_VSB_LAST_XID_OFF,
		    tx->tx_xid);
	}
	memcpy(bp->b_data, sb, sizeof(*sb));
	sb = (apfs_superblock_t *)bp->b_data;
	apfs_obj_set_cksum(amp, sb);
	memcpy(new_sb.apfs_o.o_cksum, sb->apfs_o.o_cksum,
	    sizeof(new_sb.apfs_o.o_cksum));
	error = apfs_bwrite(amp, paddr, bp);
	if (error != 0)
		return error;

	memcpy(&amp->am_sb, &new_sb, sizeof(amp->am_sb));
	APFS_TRACE("stage_superblock xid=0x%llx fs_oid=%llu omap_oid=%llu paddr=%lld\n",
	    (unsigned long long)tx->tx_xid, (unsigned long long)fs_oid,
	    (unsigned long long)omap_oid, (long long)paddr);
	error = apfs_omap_update(tx, omap_oid, fs_oid, paddr);
	APFS_TRACE("stage_superblock xid=0x%llx omap_update error=%d\n",
	    (unsigned long long)tx->tx_xid, error);
	if (error != 0)
		return error;

	/*
	 * The previous copy still belongs to the previous checkpoint, so it
	 * is queued and released only after that checkpoint is gone.
	 */
	if (old_valid) {
		error = apfs_free_queue_add(tx, old_paddr, 1);
		if (error != 0)
			printf("apfs: DATA NOT WRITTEN: stage_superblock "
			    "xid=0x%llx cannot free old volume superblock "
			    "block %lld error=%d\n",
			    (unsigned long long)tx->tx_xid,
			    (long long)old_paddr, error);
	}
	return error;
}

/*
 * Refuse to publish a checkpoint that breaks a rule macOS enforces (see
 * apfs_commit_rules). Nothing is on disk as a checkpoint yet, so the caller
 * aborts the transaction and the previous checkpoint stays the newest one.
 */
static int
apfs_tx_selfcheck(apfs_tx_t *tx)
{
	struct apfsmount *amp = tx->tx_amp;
	const char *why;

	why = apfs_commit_rules(&tx->tx_sb_snapshot, &amp->am_sb,
	    tx->tx_nx_next_oid_snapshot, le64toh(amp->am_nx.nx_next_oid),
	    le64toh(amp->am_nx.nx_omap_oid), tx);
	if (why == NULL)
		return 0;
	printf("apfs: DATA NOT WRITTEN: tx_commit xid=0x%llx refused, "
	    "rule failed: %s (blocks +%llu -%llu, nx_next_oid %llu, highest "
	    "object map oid %llu)\n", (unsigned long long)tx->tx_xid, why,
	    (unsigned long long)tx->tx_vol_alloced,
	    (unsigned long long)tx->tx_vol_freed,
	    (unsigned long long)le64toh(amp->am_nx.nx_next_oid),
	    (unsigned long long)tx->tx_max_omap_oid);
	return EIO;
}

int
apfs_tx_commit(apfs_tx_t *tx)
{
	struct apfsmount *amp;
	struct buf *bp = NULL;
	uint64_t desc_base;
	uint32_t desc_blocks, old_desc_index, old_desc_len;
	uint32_t new_desc_index, new_desc_len, num_map_blocks;
	uint32_t capacity, map_count;
	nx_superblock_t committed_nx;
	int error, flush_error;

	if (tx == NULL || tx->tx_amp == NULL || tx->tx_state != APFS_TX_STATE_ACTIVE)
		return EINVAL;

	amp = tx->tx_amp;
	desc_blocks = amp->am_desc_blocks;
	desc_base = le64toh(amp->am_nx.nx_xp_desc_base);
	old_desc_index = le32toh(amp->am_nx.nx_xp_desc_index);
	old_desc_len = le32toh(amp->am_nx.nx_xp_desc_len);

	if (desc_blocks == 0 || desc_base == 0) {
		apfs_tx_abort(tx);
		return EINVAL;
	}

	APFS_TRACE("tx_commit xid=0x%llx stage superblock begin\n",
	    (unsigned long long)tx->tx_xid);
	error = apfs_tx_stage_superblock(tx);
	APFS_TRACE("tx_commit xid=0x%llx stage superblock error=%d\n",
	    (unsigned long long)tx->tx_xid, error);
	if (error != 0) {
		apfs_tx_abort(tx);
		return error;
	}

	/* Phase 0: ephemeral objects outside the data ring move into it */
	error = apfs_tx_stage_ephemerals(tx, true);
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: tx_commit xid=0x%llx cannot "
		    "stage ephemeral objects error=%d\n",
		    (unsigned long long)tx->tx_xid, error);
		apfs_tx_abort(tx);
		return error;
	}

	/* Phase 1: Update Space Manager, CIBs, and Bitmaps if any allocations made */
	error = apfs_spaceman_tx_update(tx);
	APFS_TRACE("tx_commit xid=0x%llx spaceman_update error=%d\n",
	    (unsigned long long)tx->tx_xid, error);
	if (error != 0) {
		apfs_tx_abort(tx);
		return error;
	}

	/* Phase 1b: every ephemeral object of this checkpoint lives in the data ring */
	error = apfs_tx_stage_ephemerals(tx, false);
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: tx_commit xid=0x%llx cannot "
		    "stage ephemeral objects error=%d\n",
		    (unsigned long long)tx->tx_xid, error);
		apfs_tx_abort(tx);
		return error;
	}

	/* Entry k of the checkpoint map must be at data slot index + k */
	apfs_tx_sort_mappings(tx);

	/* Nothing is published that macOS would discard */
	error = apfs_tx_selfcheck(tx);
	if (error != 0) {
		apfs_tx_abort(tx);
		return error;
	}

	capacity = (amp->am_block_size - sizeof(checkpoint_map_phys_t)) /
	    sizeof(checkpoint_mapping_t);
	if (capacity == 0) {
		apfs_tx_abort(tx);
		return EINVAL;
	}

	map_count = tx->tx_map_count;
	num_map_blocks = (map_count == 0) ? 1 : (map_count + capacity - 1) / capacity;
	new_desc_len = num_map_blocks + 1;

	if (new_desc_len > desc_blocks ||
	    (uint64_t)old_desc_len + new_desc_len > desc_blocks) {
		apfs_tx_abort(tx);
		return ENOSPC;
	}

	new_desc_index = (old_desc_index + old_desc_len) % desc_blocks;

	/*
	 * Reclaim gate: a ring slot is reusable only if its XID is older than
	 * every free-queue XID that this checkpoint keeps. The queues read at
	 * mount were reaped by the space manager update above, so the gate
	 * must use the state of the new checkpoint (tx_fq_oldest), not
	 * am_fq_oldest_xid. The mount-time value made the first commit after a
	 * macOS-written queue fail with ENOSPC on a disk whose ring had wrapped.
	 */
	if (tx->tx_fq_oldest != 0) {
		for (uint32_t i = 0; i < new_desc_len; i++) {
			uint32_t slot = (new_desc_index + i) % desc_blocks;
			struct buf *slot_bp;
			uint64_t slot_xid;

			error = apfs_bread(amp, (apfs_paddr_t)(desc_base + slot), &slot_bp);
			if (error != 0) {
				apfs_tx_abort(tx);
				return error;
			}
			slot_xid = le64toh(((obj_phys_t *)slot_bp->b_data)->o_xid);
			brelse(slot_bp, 0);
			if (slot_xid >= tx->tx_fq_oldest) {
				printf("apfs: DATA NOT WRITTEN: tx_commit xid=0x%llx "
				    "ring slot %u xid 0x%llx blocks reclaim "
				    "(fq oldest 0x%llx)\n",
				    (unsigned long long)tx->tx_xid, slot,
				    (unsigned long long)slot_xid,
				    (unsigned long long)tx->tx_fq_oldest);
				apfs_tx_abort(tx);
				return ENOSPC;
			}
		}
	}

	tx->tx_state = APFS_TX_STATE_COMMITTING;

	/* Phase 2a: Write Checkpoint Map blocks to descriptor ring */
	for (uint32_t i = 0; i < num_map_blocks; i++) {
		uint32_t slot = (new_desc_index + i) % desc_blocks;
		apfs_paddr_t map_paddr = (apfs_paddr_t)(desc_base + slot);
		checkpoint_map_phys_t *map;
		uint32_t start_idx, entries_in_block, flags = 0;

		error = apfs_getblk(amp, map_paddr, &bp);
		if (error != 0) {
			apfs_tx_abort(tx);
			return error;
		}

		map = (checkpoint_map_phys_t *)bp->b_data;
		memset(map, 0, amp->am_block_size);
		apfs_obj_init(&map->cpm_o, (oid_t)map_paddr, tx->tx_xid,
		    OBJ_CHECKPOINT_MAP | OBJ_PHYSICAL, 0);

		if (i == num_map_blocks - 1)
			flags |= CHECKPOINT_MAP_LAST;
		map->cpm_flags = htole32(flags);

		start_idx = i * capacity;
		entries_in_block = (start_idx + capacity <= map_count) ?
		    capacity : (map_count > start_idx ? map_count - start_idx : 0);
		map->cpm_count = htole32(entries_in_block);

		for (uint32_t j = 0; j < entries_in_block; j++) {
			map->cpm_map[j] = tx->tx_mappings[start_idx + j];
		}

		apfs_obj_set_cksum(amp, map);

		APFS_TRACE("tx_commit xid=0x%llx checkpoint map write slot=%u begin\n",
		    (unsigned long long)tx->tx_xid, slot);
		error = apfs_bwrite(amp, map_paddr, bp);
		APFS_TRACE("tx_commit xid=0x%llx checkpoint map write slot=%u error=%d\n",
		    (unsigned long long)tx->tx_xid, slot, error);
		if (error != 0) {
			apfs_tx_abort(tx);
			return error;
		}
	}

	/*
	 * Checkpoint map and space-manager blocks must be stable before the
	 * superblock that references them is written. No new checkpoint exists
	 * on disk yet, so aborting on failure is safe.
	 */
	APFS_TRACE("tx_commit xid=0x%llx pre-superblock cache flush begin\n",
	    (unsigned long long)tx->tx_xid);
	error = apfs_cache_flush(amp);
	APFS_TRACE("tx_commit xid=0x%llx pre-superblock cache flush error=%d\n",
	    (unsigned long long)tx->tx_xid, error);
	if (error != 0) {
		apfs_tx_abort(tx);
		return error;
	}

	/* Phase 2b: Write updated Container Superblock to descriptor ring */
	uint32_t sb_slot = (new_desc_index + num_map_blocks) % desc_blocks;
	apfs_paddr_t sb_paddr = (apfs_paddr_t)(desc_base + sb_slot);
	nx_superblock_t *new_nx;

	error = apfs_getblk(amp, sb_paddr, &bp);
	if (error != 0) {
		apfs_tx_abort(tx);
		return error;
	}

	/*
	 * The block must not carry stale bytes. Fields past nx_superblock_t
	 * are kept by macOS, so start from the previous checkpoint's
	 * container superblock and then apply this commit's changes.
	 */
	{
		struct buf *old_bp;
		uint32_t prev_slot = (old_desc_index + old_desc_len +
		    desc_blocks - 1) % desc_blocks;
		apfs_paddr_t prev_paddr = (apfs_paddr_t)(desc_base + prev_slot);
		bool copied = false;

		if (old_desc_len != 0 && prev_paddr != sb_paddr) {
			error = apfs_bread(amp, prev_paddr, &old_bp);
			if (error == 0) {
				const nx_superblock_t *old_nx =
				    (const nx_superblock_t *)old_bp->b_data;

				if (le32toh(old_nx->nx_magic) == NX_MAGIC) {
					memcpy(bp->b_data, old_bp->b_data,
					    amp->am_block_size);
					copied = true;
				}
				brelse(old_bp, 0);
			}
		}
		if (!copied) {
			printf("apfs: tx_commit xid=0x%llx previous container "
			    "superblock at %lld not usable (error=%d), its "
			    "tail is not carried forward\n",
			    (unsigned long long)tx->tx_xid,
			    (long long)prev_paddr, error);
			memset(bp->b_data, 0, amp->am_block_size);
		}
	}

	new_nx = (nx_superblock_t *)bp->b_data;
	memcpy(new_nx, &amp->am_nx, sizeof(*new_nx));
	/*
	 * The container superblock is the ephemeral object OID_NX_SUPERBLOCK
	 * (oid 1); macOS writes every checkpoint copy with the ephemeral flag.
	 */
	apfs_obj_init(&new_nx->nx_o, 1, tx->tx_xid,
	    OBJ_CONTAINER_SUPERBLOCK | OBJ_EPHEMERAL, 0);
	new_nx->nx_next_xid = htole64(tx->tx_xid + 1);
	new_nx->nx_xp_desc_index = htole32(new_desc_index);
	new_nx->nx_xp_desc_len = htole32(new_desc_len);
	/* A checkpoint superblock must carry the next free descriptor slot. */
	new_nx->nx_xp_desc_next = htole32(
	    (uint32_t)(((uint64_t)new_desc_index + new_desc_len) % desc_blocks));
	{
		uint32_t data_blocks = le32toh(amp->am_nx.nx_xp_data_blocks);
		uint32_t data_next = le32toh(amp->am_nx.nx_xp_data_next);

		/* This checkpoint's ephemeral objects: [next, next + count) */
		new_nx->nx_xp_data_index = htole32(data_next);
		new_nx->nx_xp_data_len = htole32(tx->tx_eph_count);
		new_nx->nx_xp_data_next = htole32(
		    (uint32_t)(((uint64_t)data_next + tx->tx_eph_count) %
		    data_blocks));
	}
	apfs_obj_set_cksum(amp, new_nx);
	memcpy(&committed_nx, new_nx, sizeof(committed_nx));

	APFS_TRACE("tx_commit xid=0x%llx container superblock write slot=%u begin\n",
	    (unsigned long long)tx->tx_xid, sb_slot);
	error = apfs_bwrite(amp, sb_paddr, bp);
	APFS_TRACE("tx_commit xid=0x%llx container superblock write slot=%u error=%d\n",
	    (unsigned long long)tx->tx_xid, sb_slot, error);
	if (error != 0) {
		apfs_tx_abort(tx);
		return error;
	}

	APFS_TRACE("tx_commit xid=0x%llx cache flush begin\n",
	    (unsigned long long)tx->tx_xid);
	flush_error = apfs_cache_flush(amp);
	APFS_TRACE("tx_commit xid=0x%llx cache flush error=%d\n",
	    (unsigned long long)tx->tx_xid, flush_error);
	if (flush_error != 0) {
		printf("apfs_tx_commit: xid=0x%llx checkpoint written but cache flush failed error=%d\n",
		    (unsigned long long)tx->tx_xid, flush_error);
	}

	/*
	 * The checkpoint is already on disk at this point, so in-memory state
	 * must follow it even if the flush failed; aborting here would roll
	 * back state that a remount will see.
	 */

	/* Update in-memory mount state */
	amp->am_checkpoint_xid = tx->tx_xid;
	memcpy(&amp->am_nx, &committed_nx, sizeof(amp->am_nx));
	amp->am_fq_oldest_xid = tx->tx_fq_oldest;

	/*
	 * The frees that did not fit in this checkpoint's free-queue tree
	 * become the spill list. They are written by a later commit. The old
	 * spill list was merged into tx_fq_spans, so it is replaced here.
	 */
	apfs_spill_replace(tx);
	if (amp->am_spill_count > 0)
		APFS_TRACE("tx_commit xid=0x%llx %u frees carried to the next "
		    "transaction\n", (unsigned long long)tx->tx_xid,
		    amp->am_spill_count);
	apfs_tx_release(tx);

	/* Clean up transaction handle and release from global reservation pool */
	APFS_TRACE("tx_commit xid=0x%llx wait rp_lock cleanup\n",
	    (unsigned long long)tx->tx_xid);
	mutex_enter(&amp->am_resv_pool.rp_lock);
	APFS_TRACE("tx_commit xid=0x%llx acquired rp_lock cleanup\n",
	    (unsigned long long)tx->tx_xid);
	apfs_resv_entry_t *re, *tmp;
	re = LIST_FIRST(&tx->tx_resv.rt_entries);
	while (re != NULL) {
		tmp = LIST_NEXT(re, re_link);
		apfs_resv_pool_release(amp, re);
		LIST_REMOVE(re, re_link);
		kmem_free(re, sizeof(*re));
		re = tmp;
	}
	tx->tx_resv.rt_count = 0;
	mutex_exit(&amp->am_resv_pool.rp_lock);
	tx->tx_state = APFS_TX_STATE_COMMITTED;
	APFS_TRACE("tx_commit xid=0x%llx complete; release am_lock\n",
	    (unsigned long long)tx->tx_xid);
	amp->am_tx_xid = 0;
	mutex_exit(&amp->am_lock);

	return flush_error;
}

/*
 * Inode extended fields. The value of an inode record is j_inode_val_t
 * followed by an xf_blob_t (field count and data length), one x_field_t
 * (type, flags, size) per field, then the field data, each padded to eight
 * bytes. macOS writes a name field and a data-stream field on every file.
 */
#define APFS_XF_MAX	24

struct apfs_xf {
	uint8_t		xf_type;
	uint8_t		xf_flags;
	uint16_t	xf_size;
	const uint8_t	*xf_data;
};

static int
apfs_inode_xf_parse(const uint8_t *rec, size_t reclen, struct apfs_xf *f,
    unsigned int *nump)
{
	const uint8_t *blob, *ent, *data;
	size_t avail, off = 0;
	unsigned int num, i;
	uint16_t used;

	*nump = 0;
	if (reclen <= sizeof(j_inode_val_t))
		return 0;
	avail = reclen - sizeof(j_inode_val_t);
	if (avail < sizeof(j_xfield_header_t))
		return EINVAL;
	blob = rec + sizeof(j_inode_val_t);
	num = le16dec(blob);
	used = le16dec(blob + 2);
	if (num > APFS_XF_MAX ||
	    avail - sizeof(j_xfield_header_t) < (size_t)num * sizeof(j_xfield_t) ||
	    avail - sizeof(j_xfield_header_t) - (size_t)num *
	    sizeof(j_xfield_t) < used)
		return EINVAL;
	ent = blob + sizeof(j_xfield_header_t);
	data = ent + (size_t)num * sizeof(j_xfield_t);
	for (i = 0; i < num; i++) {
		f[i].xf_type = ent[i * 4];
		f[i].xf_flags = ent[i * 4 + 1];
		f[i].xf_size = le16dec(ent + i * 4 + 2);
		if (off > used || f[i].xf_size > used - off)
			return EINVAL;
		f[i].xf_data = data + off;
		off += ((size_t)f[i].xf_size + 7) & ~(size_t)7;
	}
	*nump = num;
	return 0;
}

static const uint8_t *
apfs_inode_xf_find(const uint8_t *rec, size_t reclen, uint8_t type,
    uint16_t *sizep)
{
	struct apfs_xf f[APFS_XF_MAX];
	unsigned int num, i;

	if (apfs_inode_xf_parse(rec, reclen, f, &num) != 0)
		return NULL;
	for (i = 0; i < num; i++) {
		if (f[i].xf_type == type) {
			*sizep = f[i].xf_size;
			return f[i].xf_data;
		}
	}
	return NULL;
}

/*
 * Set (replace or insert, in type order) one extended field of the inode
 * value in rec, which holds reclen bytes in a buffer of bufsize bytes.
 * *newlenp receives the new record length.
 */
static int
apfs_inode_xf_set(uint8_t *rec, size_t reclen, size_t bufsize, uint8_t type,
    uint8_t flags, const void *data, uint16_t size, size_t *newlenp)
{
	struct apfs_xf f[APFS_XF_MAX + 1];
	unsigned int num, i, pos;
	size_t used = 0, blob_len;
	uint8_t *tmp, *ent, *dp;
	int error;

	if (reclen < sizeof(j_inode_val_t))
		return EINVAL;
	error = apfs_inode_xf_parse(rec, reclen, f, &num);
	if (error != 0)
		return error;

	/* The parser caps num at APFS_XF_MAX, so one more entry still fits */
	for (pos = 0; pos < num && f[pos].xf_type < type; pos++)
		;
	if (pos == num || f[pos].xf_type != type) {
		memmove(&f[pos + 1], &f[pos], (num - pos) * sizeof(f[0]));
		num++;
	}
	f[pos].xf_type = type;
	f[pos].xf_flags = flags;
	f[pos].xf_size = size;
	f[pos].xf_data = data;

	for (i = 0; i < num; i++)
		used += ((size_t)f[i].xf_size + 7) & ~(size_t)7;
	blob_len = sizeof(j_xfield_header_t) + (size_t)num * sizeof(j_xfield_t) +
	    used;
	if (used > 0xffff || sizeof(j_inode_val_t) + blob_len > bufsize)
		return ENOSPC;

	tmp = kmem_zalloc(blob_len, KM_SLEEP);
	le16enc(tmp, num);
	le16enc(tmp + 2, (uint16_t)used);
	ent = tmp + sizeof(j_xfield_header_t);
	dp = ent + (size_t)num * sizeof(j_xfield_t);
	for (i = 0; i < num; i++) {
		ent[i * 4] = f[i].xf_type;
		ent[i * 4 + 1] = f[i].xf_flags;
		le16enc(ent + i * 4 + 2, f[i].xf_size);
		memcpy(dp, f[i].xf_data, f[i].xf_size);
		dp += ((size_t)f[i].xf_size + 7) & ~(size_t)7;
	}
	memcpy(rec + sizeof(j_inode_val_t), tmp, blob_len);
	kmem_free(tmp, blob_len);
	*newlenp = sizeof(j_inode_val_t) + blob_len;
	return 0;
}

/*
 * Fill the data-stream field for a file of the given size. The counters
 * already in *ds are kept; total_bytes_written never drops below the size.
 */
static void
apfs_dstream_fill(const struct apfsmount *amp, j_dstream_t *ds, uint64_t size)
{
	uint64_t bs = amp->am_block_size;
	uint64_t written = le64toh(ds->total_bytes_written);

	ds->size = htole64(size);
	ds->alloced_size = htole64((size + bs - 1) & ~(bs - 1));
	ds->total_bytes_written = htole64(MAX(written, size));
}

/*
 * Make sure the data stream of inode oid has its j_dstream_id_val_t record,
 * which holds the reference count of the stream.
 */
static int
apfs_dstream_id_ensure(apfs_tx_t *tx, oid_t omap_oid, oid_t *root_tree_oid,
    oid_t oid)
{
	j_key_t key;
	j_dstream_id_val_t val;
	size_t vlen = 0;
	int error;

	key.obj_id_and_type = htole64(APFS_KEY(oid, APFS_TYPE_DSTREAM_ID));
	error = apfs_btree_search(tx->tx_amp, omap_oid, *root_tree_oid, &key,
	    sizeof(key), &val, sizeof(val), NULL, 0, &vlen);
	if (error == 0)
		return 0;
	if (error != ENOENT)
		return error;

	memset(&val, 0, sizeof(val));
	val.refcnt = htole32(1);
	return apfs_btree_insert_record(tx, omap_oid, root_tree_oid, &key,
	    sizeof(key), &val, sizeof(val));
}

/*
 * Build the value of a new inode record: the fixed part from *base plus
 * the name field, and for a regular file the data-stream field, as macOS
 * writes them. rec must hold am_block_size bytes.
 */
static int
apfs_inode_build_new(const struct apfsmount *amp, uint8_t *rec,
    const j_inode_val_t *base, const char *name, bool is_reg, size_t *lenp)
{
	size_t len = sizeof(j_inode_val_t);
	int error;

	memset(rec, 0, amp->am_block_size);
	memcpy(rec, base, sizeof(*base));
	error = apfs_inode_xf_set(rec, len, amp->am_block_size,
	    APFS_XFIELD_TYPE_NAME, APFS_XF_DO_NOT_COPY, name,
	    (uint16_t)(strlen(name) + 1), &len);
	if (error != 0)
		return error;
	if (is_reg) {
		j_dstream_t ds;

		memset(&ds, 0, sizeof(ds));
		apfs_dstream_fill(amp, &ds, 0);
		error = apfs_inode_xf_set(rec, len, amp->am_block_size,
		    APFS_XFIELD_TYPE_DSTREAM, APFS_XF_SYSTEM_FIELD, &ds,
		    sizeof(ds), &len);
		if (error != 0)
			return error;
	}
	*lenp = len;
	return 0;
}

/*
 * Refresh block 0 with the newest checkpoint's container superblock. macOS
 * keeps block 0 equal to its latest checkpoint superblock; commits here
 * only write the checkpoint descriptor ring, so block 0 goes stale. The
 * ring copy is copied byte for byte, after checking that it is the commit
 * this mount made last, so the result is a complete valid superblock.
 * A failure loses nothing: the ring still holds the newest checkpoint.
 */
int
apfs_flush_superblock(struct apfsmount *amp)
{
	struct buf *src_bp, *dst_bp;
	const nx_superblock_t *src;
	uint32_t desc_blocks, desc_index, desc_len;
	apfs_paddr_t desc_base, src_paddr;
	int error;

	mutex_enter(&amp->am_lock);
	desc_blocks = amp->am_desc_blocks;
	desc_index = le32toh(amp->am_nx.nx_xp_desc_index);
	desc_len = le32toh(amp->am_nx.nx_xp_desc_len);
	desc_base = (apfs_paddr_t)le64toh(amp->am_nx.nx_xp_desc_base);
	if (desc_blocks == 0 || desc_len == 0) {
		mutex_exit(&amp->am_lock);
		return EINVAL;
	}
	src_paddr = desc_base + (desc_index + desc_len - 1) % desc_blocks;

	error = apfs_bread(amp, src_paddr, &src_bp);
	if (error != 0) {
		mutex_exit(&amp->am_lock);
		return error;
	}
	src = (const nx_superblock_t *)src_bp->b_data;
	if (le32toh(src->nx_magic) != NX_MAGIC ||
	    le64toh(src->nx_o.o_xid) != amp->am_checkpoint_xid) {
		printf("apfs: flush_superblock: block %lld is not the newest "
		    "container superblock (xid 0x%llx, expected 0x%llx)\n",
		    (long long)src_paddr,
		    (unsigned long long)le64toh(src->nx_o.o_xid),
		    (unsigned long long)amp->am_checkpoint_xid);
		brelse(src_bp, 0);
		mutex_exit(&amp->am_lock);
		return EINVAL;
	}

	error = apfs_getblk(amp, 0, &dst_bp);
	if (error != 0) {
		brelse(src_bp, 0);
		mutex_exit(&amp->am_lock);
		return error;
	}
	memcpy(dst_bp->b_data, src_bp->b_data, amp->am_block_size);
	brelse(src_bp, 0);

	error = apfs_bwrite(amp, 0, dst_bp);
	if (error == 0)
		error = apfs_cache_flush(amp);
	mutex_exit(&amp->am_lock);
	return error;
}

/*
 * Look up the directory record for name in parent, as the volume matches
 * names (so Foo finds foo on a case-insensitive volume). Returns 0 and the
 * file id when the record exists, ENOENT when it does not.
 */
static int
apfs_drec_find(struct apfsmount *amp, oid_t parent, const char *name,
    size_t namelen, oid_t *file_idp)
{
	j_drec_val_t val;
	void *key;
	size_t keylen;
	int error;

	error = apfs_drec_key_build(amp, parent, name, namelen, &key, &keylen);
	if (error != 0)
		return error;
	error = apfs_btree_search(amp, le64toh(amp->am_sb.apfs_omap_oid),
	    le64toh(amp->am_sb.apfs_root_tree_oid), key, keylen, &val,
	    APFS_DREC_VAL_BASE_SIZE, NULL, 0, NULL);
	kmem_free(key, keylen);
	if (error == 0 && file_idp != NULL)
		*file_idp = le64toh(val.file_id);
	return error;
}

/*
 * A new name must not match an existing one. Without this check the insert
 * would replace the existing record, because equal keys are updated.
 */
static int
apfs_drec_must_not_exist(struct apfsmount *amp, oid_t parent,
    const char *name, size_t namelen)
{
	int error;

	error = apfs_drec_find(amp, parent, name, namelen, NULL);
	if (error == 0)
		return EEXIST;
	if (error == ENOENT)
		return 0;
	return error;
}

/*
 * Change the child count of a directory by delta and stamp its modification
 * and change times, in the open transaction, so the directory inode always
 * agrees with the records that were added or removed in the same commit.
 */
static int
apfs_parent_adjust(apfs_tx_t *tx, oid_t omap_oid, oid_t *root_tree_oid,
    oid_t parent_oid, int delta, uint64_t now_ns)
{
	struct apfsmount *amp = tx->tx_amp;
	j_key_t par_key;
	uint8_t *par_buf;
	size_t par_len = 0;
	int error;

	par_key.obj_id_and_type = htole64((parent_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_INODE << OBJ_TYPE_SHIFT));
	par_buf = kmem_alloc(amp->am_block_size, KM_SLEEP);
	error = apfs_btree_search(amp, omap_oid, *root_tree_oid, &par_key,
	    sizeof(par_key), par_buf, amp->am_block_size, NULL, 0, &par_len);
	if (error == 0 && par_len >= sizeof(j_inode_val_t)) {
		j_inode_val_t *par_val = (j_inode_val_t *)par_buf;
		int64_t n = (int64_t)(int32_t)le32toh(
		    (uint32_t)par_val->nchildren) + delta;

		if (n < 0)
			n = 0;
		par_val->nchildren = (int32_t)htole32((uint32_t)n);
		par_val->mod_time = htole64(now_ns);
		par_val->change_time = htole64(now_ns);
		error = apfs_btree_insert_record(tx, omap_oid, root_tree_oid,
		    &par_key, sizeof(par_key), par_buf, par_len);
	} else if (error == 0) {
		error = EINVAL;
	}
	kmem_free(par_buf, amp->am_block_size);
	if (error != 0)
		printf("apfs: DATA NOT WRITTEN: xid=0x%llx parent inode "
		    "0x%llx update failed error=%d\n",
		    (unsigned long long)tx->tx_xid,
		    (unsigned long long)parent_oid, error);
	return error;
}

int
apfs_create_file(struct apfsmount *amp, oid_t parent_oid, const char *name,
    mode_t mode, uid_t uid, gid_t gid, oid_t *new_oidp)
{
	apfs_tx_t tx;
	oid_t new_ino_oid;
	uint32_t name_len = strlen(name);
	struct timespec ts;
	uint64_t now_ns;
	int error;

	if (uid == (uid_t)VNOVAL || gid == (gid_t)VNOVAL)
		return EINVAL;

	error = apfs_name_check(amp, name, name_len);
	if (error != 0)
		return error;

	nanotime(&ts);
	now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	error = apfs_drec_must_not_exist(amp, parent_oid, name, name_len);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}
	APFS_TRACE("create_file xid=0x%llx parent=0x%llx name=%s begin\n",
	    (unsigned long long)tx.tx_xid, (unsigned long long)parent_oid,
	    name);

	new_ino_oid = le64toh(amp->am_sb.apfs_next_obj_id);
	amp->am_sb.apfs_next_obj_id = htole64(new_ino_oid + 1);

	/* 1. Inode Record */
	j_key_t ino_key;
	ino_key.obj_id_and_type = htole64((new_ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_INODE << OBJ_TYPE_SHIFT));

	j_inode_val_t ino_val;
	memset(&ino_val, 0, sizeof(ino_val));
	ino_val.parent_id = htole64(parent_oid);
	ino_val.private_id = htole64(new_ino_oid);
	ino_val.create_time = htole64(now_ns);
	ino_val.mod_time = htole64(now_ns);
	ino_val.change_time = htole64(now_ns);
	ino_val.access_time = htole64(now_ns);
	ino_val.internal_flags = htole64(APFS_INODE_NO_RSRC_FORK);
	ino_val.nlink = htole32(1);
	ino_val.bsd_flags = 0;
	ino_val.owner = htole32(uid);
	ino_val.group = htole32(gid);
	ino_val.mode = htole16((mode & 07777) | S_IFREG);
	/* The size is in the data-stream field; macOS leaves this at 0 */
	ino_val.uncompressed_size = 0;

	oid_t root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);

	uint8_t *ino_rec = kmem_alloc(amp->am_block_size, KM_SLEEP);
	size_t ino_rec_len = 0;

	error = apfs_inode_build_new(amp, ino_rec, &ino_val, name, true,
	    &ino_rec_len);
	if (error == 0)
		error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
		    &ino_key, sizeof(ino_key), ino_rec, ino_rec_len);
	kmem_free(ino_rec, amp->am_block_size);
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: create_file xid=0x%llx inode "
		    "record for '%s' failed error=%d\n",
		    (unsigned long long)tx.tx_xid, name, error);
		apfs_tx_abort(&tx);
		return error;
	}

	/* The data stream of the new file has a reference count of one */
	error = apfs_dstream_id_ensure(&tx, omap_oid, &root_tree_oid,
	    new_ino_oid);
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: create_file xid=0x%llx data "
		    "stream id record for '%s' failed error=%d\n",
		    (unsigned long long)tx.tx_xid, name, error);
		apfs_tx_abort(&tx);
		return error;
	}

	/* 2. Directory Entry Record */
	size_t drec_key_size;
	void *drec_key;

	error = apfs_drec_key_build(amp, parent_oid, name, name_len,
	    &drec_key, &drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	j_drec_val_t drec_val;
	memset(&drec_val, 0, sizeof(drec_val));
	drec_val.file_id = htole64(new_ino_oid);
	drec_val.date_added = htole64(now_ns);
	drec_val.flags = htole16(DT_REG);

	error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
	    drec_key, drec_key_size, &drec_val, sizeof(drec_val));
	kmem_free(drec_key, drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 3. Parent directory inode: one more child, new mod/change time */
	error = apfs_parent_adjust(&tx, omap_oid, &root_tree_oid, parent_oid,
	    1, now_ns);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* Update superblock */
	apfs_sb_count_object(&amp->am_sb, S_IFREG, 1);
	APFS_TRACE("create_file xid=0x%llx root_tree_oid before=%llu\n",
	    (unsigned long long)tx.tx_xid,
	    (unsigned long long)le64toh(amp->am_sb.apfs_root_tree_oid));
	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	APFS_TRACE("create_file xid=0x%llx root_tree_oid after=%llu\n",
	    (unsigned long long)tx.tx_xid, (unsigned long long)root_tree_oid);

	error = apfs_tx_commit(&tx);
	if (error != 0)
		return error;

	if (new_oidp != NULL)
		*new_oidp = new_ino_oid;
	APFS_TRACE("create_file complete inode=0x%llx\n",
	    (unsigned long long)new_ino_oid);

	return 0;
}

int
apfs_update_inode(apfs_tx_t *tx, struct apfsnode *apnode)
{
	struct apfsmount *amp;
	oid_t root_tree_oid, omap_oid;
	j_key_t ino_key;
	uint8_t *ino_buf;
	j_inode_val_t *ino_val;
	size_t ino_len = 0, write_len;
	int error;

	if (tx == NULL || tx->tx_amp == NULL || apnode == NULL)
		return EINVAL;

	amp = tx->tx_amp;
	root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	omap_oid = le64toh(amp->am_sb.apfs_omap_oid);

	ino_key.obj_id_and_type = htole64((apnode->a_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_INODE << OBJ_TYPE_SHIFT));

	ino_buf = kmem_alloc(amp->am_block_size, KM_SLEEP);
	error = apfs_btree_search(amp, omap_oid, root_tree_oid,
	    &ino_key, sizeof(ino_key), ino_buf, amp->am_block_size, NULL, 0, &ino_len);

	if (error == 0 && ino_len >= sizeof(j_inode_val_t)) {
		ino_val = (j_inode_val_t *)ino_buf;
		write_len = ino_len;
	} else {
		memset(ino_buf, 0, sizeof(j_inode_val_t));
		ino_val = (j_inode_val_t *)ino_buf;
		write_len = sizeof(j_inode_val_t);
	}

	ino_val->parent_id = htole64(apnode->a_ino.parent_id);
	ino_val->private_id = htole64(apnode->a_ino.private_id);
	ino_val->create_time = htole64(apnode->a_ino.create_time);
	ino_val->mod_time = htole64(apnode->a_ino.mod_time);
	ino_val->change_time = htole64(apnode->a_ino.change_time);
	ino_val->access_time = htole64(apnode->a_ino.access_time);
	ino_val->internal_flags = htole64(apnode->a_ino.internal_flags);
	ino_val->nlink = htole32(apnode->a_ino.nlink);
	ino_val->bsd_flags = htole32(apnode->a_ino.bsd_flags);
	ino_val->owner = htole32(apnode->a_ino.owner);
	ino_val->group = htole32(apnode->a_ino.group);
	ino_val->mode = htole16(apnode->a_ino.mode);
	ino_val->uncompressed_size = htole64(apnode->a_ino.uncompressed_size);

	/*
	 * A regular file keeps its size in the data-stream field, as macOS
	 * does, and has no resource fork. Inodes written by earlier versions
	 * of this driver have neither; they are brought to that layout here.
	 */
	if ((apnode->a_ino.mode & S_IFMT) == S_IFREG) {
		j_dstream_t ds;
		const uint8_t *old_ds;
		uint16_t old_ds_size = 0;
		uint64_t iflags = le64toh(ino_val->internal_flags);

		memset(&ds, 0, sizeof(ds));
		old_ds = apfs_inode_xf_find(ino_buf, write_len,
		    APFS_XFIELD_TYPE_DSTREAM, &old_ds_size);
		if (old_ds != NULL)
			memcpy(&ds, old_ds, MIN(old_ds_size, sizeof(ds)));
		apfs_dstream_fill(amp, &ds, apnode->a_ino.uncompressed_size);
		error = apfs_inode_xf_set(ino_buf, write_len,
		    amp->am_block_size, APFS_XFIELD_TYPE_DSTREAM,
		    APFS_XF_SYSTEM_FIELD, &ds, sizeof(ds), &write_len);
		if (error != 0) {
			printf("apfs: DATA NOT WRITTEN: update_inode "
			    "xid=0x%llx inode 0x%llx data stream field "
			    "error=%d\n", (unsigned long long)tx->tx_xid,
			    (unsigned long long)apnode->a_oid, error);
			kmem_free(ino_buf, amp->am_block_size);
			return error;
		}
		if ((iflags & APFS_INODE_HAS_RSRC_FORK) == 0)
			iflags |= APFS_INODE_NO_RSRC_FORK;
		ino_val->internal_flags = htole64(iflags);
		ino_val->uncompressed_size = 0;
	}

	error = apfs_btree_insert_record(tx, omap_oid, &root_tree_oid,
	    &ino_key, sizeof(ino_key), ino_val, write_len);
	kmem_free(ino_buf, amp->am_block_size);

	if (error == 0 && (apnode->a_ino.mode & S_IFMT) == S_IFREG)
		error = apfs_dstream_id_ensure(tx, omap_oid, &root_tree_oid,
		    apnode->a_oid);
	if (error == 0) {
		amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	} else {
		printf("apfs: DATA NOT WRITTEN: update_inode xid=0x%llx inode "
		    "0x%llx error=%d\n", (unsigned long long)tx->tx_xid,
		    (unsigned long long)apnode->a_oid, error);
	}
	return error;
}

int
apfs_write_file_extent(struct apfsmount *amp, oid_t ino_oid, uint64_t file_offset,
    uint64_t length, apfs_paddr_t paddr)
{
	apfs_tx_t tx;
	oid_t root_tree_oid, omap_oid;
	j_extent_key_t ext_key;
	j_phys_ext_val_t ext_val;
	int error;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	omap_oid = le64toh(amp->am_sb.apfs_omap_oid);

	memset(&ext_key, 0, sizeof(ext_key));
	memset(&ext_val, 0, sizeof(ext_val));
	ext_key.obj_id_and_type = htole64((ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));
	ext_key.logical_addr = htole64(file_offset);

	ext_val.len_and_flags = htole64(length & EXTENT_LEN_MASK);
	ext_val.phys_addr = htole64((uint64_t)paddr);

	error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
	    &ext_key, sizeof(ext_key), &ext_val, sizeof(ext_val));
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	return apfs_tx_commit(&tx);
}

struct apfs_extent_list_entry {
	j_extent_key_t key;
	j_phys_ext_val_t val;
	SLIST_ENTRY(apfs_extent_list_entry) link;
};

static int
apfs_collect_extents_cb(void *arg, const void *k, size_t klen, const void *v, size_t vlen)
{
	SLIST_HEAD(, apfs_extent_list_entry) *head = arg;
	if (klen >= sizeof(j_extent_key_t) && vlen >= APFS_EXT_VAL_V0_SIZE) {
		struct apfs_extent_list_entry *entry = kmem_zalloc(sizeof(*entry), KM_SLEEP);
		memcpy(&entry->key, k, sizeof(entry->key));
		/* A 16-byte record from an older driver has no crypto_id */
		memcpy(&entry->val, v, MIN(vlen, sizeof(entry->val)));
		SLIST_INSERT_HEAD(head, entry, link);
	}
	return 0;
}

static int
apfs_remove_file_extents(apfs_tx_t *tx, oid_t ino_oid, oid_t *root_tree_oid)
{
	struct apfsmount *amp = tx->tx_amp;
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);
	SLIST_HEAD(, apfs_extent_list_entry) head = SLIST_HEAD_INITIALIZER(head);
	j_extent_key_t start_key;
	memset(&start_key, 0, sizeof(start_key));
	start_key.obj_id_and_type = htole64((ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));

	int error;

	error = apfs_btree_iterate(amp, omap_oid, *root_tree_oid, &start_key, sizeof(start_key),
	    apfs_collect_extents_cb, &head);

	struct apfs_extent_list_entry *entry;
	while (!SLIST_EMPTY(&head)) {
		entry = SLIST_FIRST(&head);
		SLIST_REMOVE_HEAD(&head, link);

		uint64_t kw = le64toh(entry->key.obj_id_and_type);
		if (error == 0 &&
		    (kw & OBJ_ID_MASK) == (ino_oid & OBJ_ID_MASK) &&
		    ((kw & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) == APFS_TYPE_EXTENT) {
			uint64_t phys_block = le64toh(entry->val.phys_addr);
			uint64_t len = le64toh(entry->val.len_and_flags) & EXTENT_LEN_MASK;
			uint64_t count = (len + amp->am_block_size - 1) / amp->am_block_size;

			error = apfs_free_queue_add(tx, (apfs_paddr_t)phys_block, count);
			if (error == 0)
				error = apfs_btree_remove_record(tx, omap_oid, root_tree_oid,
				    &entry->key, sizeof(entry->key));
		}
		kmem_free(entry, sizeof(*entry));
	}
	return error;
}

/* APFS_EXT_BEGIN: cut out and tested by tests/fs/apfs/run_t_extent_trunc.sh */
enum apfs_ext_action {
	APFS_EXT_KEEP,		/* the extent stays as it is */
	APFS_EXT_REMOVE,	/* the extent lies wholly beyond the new size */
	APFS_EXT_TRIM		/* the extent is rewritten with a new length */
};

struct apfs_ext_plan {
	enum apfs_ext_action ep_action;
	uint64_t ep_new_len;	/* TRIM: new length in bytes, whole blocks */
	uint64_t ep_free_off;	/* first block (within the extent) to free */
	uint64_t ep_free_count;	/* number of blocks to free */
};

static uint64_t
apfs_ext_blocks(uint32_t bs, uint64_t len)
{
	return len / bs + (len % bs != 0);
}

/*
 * Decide what a truncate to new_size does to one extent. The blocks that
 * hold bytes below new_size stay, so a kept extent always ends on a block
 * boundary: macOS writes whole-block extent lengths only, and the part of
 * the last block past new_size is zeroed separately. An extent written by
 * an older driver with a length that is not a block multiple is rounded up
 * to the blocks it really owns.
 */
static void
apfs_ext_trim_plan(uint32_t bs, uint64_t e_start, uint64_t e_len,
    uint64_t new_size, struct apfs_ext_plan *p)
{
	uint64_t keep_end = apfs_ext_blocks(bs, new_size) * bs;
	uint64_t total = apfs_ext_blocks(bs, e_len);
	uint64_t keep;

	memset(p, 0, sizeof(*p));
	if (e_start >= keep_end) {
		p->ep_action = APFS_EXT_REMOVE;
		p->ep_free_count = total;
		return;
	}
	keep = apfs_ext_blocks(bs, keep_end - e_start);
	if (keep > total)
		keep = total;
	if (keep == total && e_len == total * bs) {
		p->ep_action = APFS_EXT_KEEP;
		return;
	}
	p->ep_action = APFS_EXT_TRIM;
	p->ep_new_len = keep * bs;
	p->ep_free_off = keep;
	p->ep_free_count = total - keep;
}

/*
 * The number of bytes of the block at block_logical that belong to a file
 * of the given size. Everything after that is padding and must read as
 * zero, whatever the block held before.
 */
uint32_t
apfs_block_data_end(uint32_t bs, uint64_t size, uint64_t block_logical)
{
	if (size <= block_logical)
		return 0;
	if (size - block_logical >= bs)
		return bs;
	return (uint32_t)(size - block_logical);
}

static bool
apfs_tail_is_zero(const uint8_t *blk, uint32_t from, uint32_t bs)
{
	uint32_t i;

	for (i = from; i < bs; i++)
		if (blk[i] != 0)
			return false;
	return true;
}
/* APFS_EXT_END */

static int
apfs_truncate_file_extents(apfs_tx_t *tx, oid_t ino_oid, uint64_t new_size, oid_t *root_tree_oid)
{
	struct apfsmount *amp = tx->tx_amp;
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);
	SLIST_HEAD(, apfs_extent_list_entry) head = SLIST_HEAD_INITIALIZER(head);
	j_extent_key_t start_key;
	memset(&start_key, 0, sizeof(start_key));
	start_key.obj_id_and_type = htole64((ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));

	int error;

	error = apfs_btree_iterate(amp, omap_oid, *root_tree_oid, &start_key, sizeof(start_key),
	    apfs_collect_extents_cb, &head);

	struct apfs_extent_list_entry *entry;
	while (!SLIST_EMPTY(&head)) {
		entry = SLIST_FIRST(&head);
		SLIST_REMOVE_HEAD(&head, link);

		uint64_t kw = le64toh(entry->key.obj_id_and_type);
		if (error == 0 &&
		    (kw & OBJ_ID_MASK) == (ino_oid & OBJ_ID_MASK) &&
		    ((kw & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) == APFS_TYPE_EXTENT) {
			uint64_t logical_addr = le64toh(entry->key.logical_addr);
			uint64_t phys_block = le64toh(entry->val.phys_addr);
			uint64_t len = le64toh(entry->val.len_and_flags) & EXTENT_LEN_MASK;
			struct apfs_ext_plan plan;

			apfs_ext_trim_plan(amp->am_block_size, logical_addr,
			    len, new_size, &plan);
			if (plan.ep_action != APFS_EXT_KEEP &&
			    plan.ep_free_count != 0)
				error = apfs_free_queue_add(tx,
				    (apfs_paddr_t)(phys_block + plan.ep_free_off),
				    plan.ep_free_count);
			if (error == 0 && plan.ep_action != APFS_EXT_KEEP)
				error = apfs_btree_remove_record(tx, omap_oid,
				    root_tree_oid, &entry->key,
				    sizeof(entry->key));
			if (error == 0 && plan.ep_action == APFS_EXT_TRIM) {
				entry->val.len_and_flags =
				    htole64(plan.ep_new_len & EXTENT_LEN_MASK);
				error = apfs_btree_insert_record(tx, omap_oid,
				    root_tree_oid, &entry->key,
				    sizeof(entry->key), &entry->val,
				    sizeof(entry->val));
			}
		}
		kmem_free(entry, sizeof(*entry));
	}
	return error;
}

int
apfs_extent_lookup(struct apfsmount *amp, oid_t root_tree_oid, oid_t ino_oid,
    uint64_t logical, apfs_paddr_t *paddrp)
{
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);
	SLIST_HEAD(, apfs_extent_list_entry) head = SLIST_HEAD_INITIALIZER(head);
	j_extent_key_t start_key;
	struct apfs_extent_list_entry *entry;
	bool found = false;
	int error;

	memset(&start_key, 0, sizeof(start_key));
	start_key.obj_id_and_type = htole64((ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));

	error = apfs_btree_iterate(amp, omap_oid, root_tree_oid, &start_key,
	    sizeof(start_key), apfs_collect_extents_cb, &head);

	while (!SLIST_EMPTY(&head)) {
		entry = SLIST_FIRST(&head);
		SLIST_REMOVE_HEAD(&head, link);

		uint64_t kw = le64toh(entry->key.obj_id_and_type);
		if (error == 0 && !found &&
		    (kw & OBJ_ID_MASK) == (ino_oid & OBJ_ID_MASK) &&
		    ((kw & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) == APFS_TYPE_EXTENT) {
			uint64_t e_start = le64toh(entry->key.logical_addr);
			uint64_t e_len = le64toh(entry->val.len_and_flags) &
			    EXTENT_LEN_MASK;

			if (logical >= e_start && logical < e_start + e_len) {
				*paddrp = (apfs_paddr_t)(le64toh(entry->val.phys_addr) +
				    (logical - e_start) / amp->am_block_size);
				found = true;
			}
		}
		kmem_free(entry, sizeof(*entry));
	}

	if (error != 0)
		return error;
	return found ? 0 : ENOENT;
}

/*
 * Replace the logical byte range [logical, logical + len) of an inode with
 * the single run starting at phys. Existing extents that overlap the range
 * are trimmed; the parts that fall outside it are kept, and the parts that
 * fall inside it are queued as frees for a later commit to reap.
 */
int
apfs_extent_replace(apfs_tx_t *tx, oid_t ino_oid, uint64_t logical,
    uint64_t len, apfs_paddr_t phys)
{
	struct apfsmount *amp = tx->tx_amp;
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);
	oid_t root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	SLIST_HEAD(, apfs_extent_list_entry) head = SLIST_HEAD_INITIALIZER(head);
	j_extent_key_t start_key;
	j_extent_key_t new_key;
	j_phys_ext_val_t new_val;
	uint64_t range_end = logical + len;
	struct apfs_extent_list_entry *entry;
	int error;

	memset(&start_key, 0, sizeof(start_key));
	start_key.obj_id_and_type = htole64((ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));

	error = apfs_btree_iterate(amp, omap_oid, root_tree_oid, &start_key,
	    sizeof(start_key), apfs_collect_extents_cb, &head);

	while (!SLIST_EMPTY(&head)) {
		entry = SLIST_FIRST(&head);
		SLIST_REMOVE_HEAD(&head, link);

		uint64_t kw = le64toh(entry->key.obj_id_and_type);
		if (error == 0 &&
		    (kw & OBJ_ID_MASK) == (ino_oid & OBJ_ID_MASK) &&
		    ((kw & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) == APFS_TYPE_EXTENT) {
			uint64_t e_start = le64toh(entry->key.logical_addr);
			uint64_t e_phys = le64toh(entry->val.phys_addr);
			uint64_t e_len = le64toh(entry->val.len_and_flags) &
			    EXTENT_LEN_MASK;
			uint64_t e_end = e_start + e_len;

			if (e_end <= logical || e_start >= range_end) {
				kmem_free(entry, sizeof(*entry));
				continue;
			}

			uint64_t ov_start = MAX(e_start, logical);
			uint64_t ov_end = MIN(e_end, range_end);
			uint64_t ov_blocks = (ov_end - ov_start +
			    amp->am_block_size - 1) / amp->am_block_size;
			uint64_t ov_phys = e_phys +
			    (ov_start - e_start) / amp->am_block_size;

			error = apfs_free_queue_add(tx, (apfs_paddr_t)ov_phys,
			    ov_blocks);
			if (error == 0)
				error = apfs_btree_remove_record(tx, omap_oid,
				    &root_tree_oid, &entry->key,
				    sizeof(entry->key));

			if (error == 0 && e_start < logical) {
				uint64_t keep_len = logical - e_start;
				j_phys_ext_val_t head_val;

				memset(&head_val, 0, sizeof(head_val));
				head_val.len_and_flags =
				    htole64(keep_len & EXTENT_LEN_MASK);
				head_val.phys_addr = htole64(e_phys);
				error = apfs_btree_insert_record(tx, omap_oid,
				    &root_tree_oid, &entry->key,
				    sizeof(entry->key), &head_val,
				    sizeof(head_val));
			}
			if (error == 0 && e_end > range_end) {
				uint64_t tail_start = range_end;
				uint64_t tail_len = e_end - range_end;
				j_extent_key_t tail_key;
				j_phys_ext_val_t tail_val;

				memset(&tail_key, 0, sizeof(tail_key));
				tail_key.obj_id_and_type = entry->key.obj_id_and_type;
				tail_key.logical_addr = htole64(tail_start);
				memset(&tail_val, 0, sizeof(tail_val));
				tail_val.len_and_flags =
				    htole64(tail_len & EXTENT_LEN_MASK);
				tail_val.phys_addr = htole64(e_phys +
				    (tail_start - e_start) / amp->am_block_size);
				error = apfs_btree_insert_record(tx, omap_oid,
				    &root_tree_oid, &tail_key,
				    sizeof(tail_key), &tail_val,
				    sizeof(tail_val));
			}
		}
		kmem_free(entry, sizeof(*entry));
	}

	if (error == 0) {
		memset(&new_key, 0, sizeof(new_key));
		new_key.obj_id_and_type = htole64((ino_oid & OBJ_ID_MASK) |
		    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));
		new_key.logical_addr = htole64(logical);
		memset(&new_val, 0, sizeof(new_val));
		new_val.len_and_flags = htole64(len & EXTENT_LEN_MASK);
		new_val.phys_addr = htole64((uint64_t)phys);
		error = apfs_btree_insert_record(tx, omap_oid, &root_tree_oid,
		    &new_key, sizeof(new_key), &new_val, sizeof(new_val));
	}

	while (!SLIST_EMPTY(&head)) {
		entry = SLIST_FIRST(&head);
		SLIST_REMOVE_HEAD(&head, link);
		kmem_free(entry, sizeof(*entry));
	}

	if (error == 0)
		amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	return error;
}

int
apfs_create_dir(struct apfsmount *amp, oid_t parent_oid, const char *name,
    mode_t mode, uid_t uid, gid_t gid, oid_t *new_oidp)
{
	apfs_tx_t tx;
	oid_t new_ino_oid;
	uint32_t name_len = strlen(name);
	struct timespec ts;
	uint64_t now_ns;
	int error;

	error = apfs_name_check(amp, name, name_len);
	if (error != 0)
		return error;

	nanotime(&ts);
	now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	error = apfs_drec_must_not_exist(amp, parent_oid, name, name_len);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	new_ino_oid = le64toh(amp->am_sb.apfs_next_obj_id);
	amp->am_sb.apfs_next_obj_id = htole64(new_ino_oid + 1);

	/* 1. Inode Record */
	j_key_t ino_key;
	ino_key.obj_id_and_type = htole64((new_ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_INODE << OBJ_TYPE_SHIFT));

	j_inode_val_t ino_val;
	memset(&ino_val, 0, sizeof(ino_val));
	ino_val.parent_id = htole64(parent_oid);
	ino_val.private_id = htole64(new_ino_oid);
	ino_val.create_time = htole64(now_ns);
	ino_val.mod_time = htole64(now_ns);
	ino_val.change_time = htole64(now_ns);
	ino_val.access_time = htole64(now_ns);
	ino_val.internal_flags = htole64(APFS_INODE_NO_RSRC_FORK);
	ino_val.nchildren = htole32(2);
	ino_val.bsd_flags = 0;
	ino_val.owner = htole32(uid);
	ino_val.group = htole32(gid);
	ino_val.mode = htole16((mode & 07777) | S_IFDIR);
	ino_val.uncompressed_size = 0;

	oid_t root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);

	uint8_t *ino_rec = kmem_alloc(amp->am_block_size, KM_SLEEP);
	size_t ino_rec_len = 0;

	error = apfs_inode_build_new(amp, ino_rec, &ino_val, name, false,
	    &ino_rec_len);
	if (error == 0)
		error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
		    &ino_key, sizeof(ino_key), ino_rec, ino_rec_len);
	kmem_free(ino_rec, amp->am_block_size);
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: create_dir xid=0x%llx inode "
		    "record for '%s' failed error=%d\n",
		    (unsigned long long)tx.tx_xid, name, error);
		apfs_tx_abort(&tx);
		return error;
	}

	/* 2. Directory Entry Record */
	size_t drec_key_size;
	void *drec_key;

	error = apfs_drec_key_build(amp, parent_oid, name, name_len,
	    &drec_key, &drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	j_drec_val_t drec_val;
	memset(&drec_val, 0, sizeof(drec_val));
	drec_val.file_id = htole64(new_ino_oid);
	drec_val.date_added = htole64(now_ns);
	drec_val.flags = htole16(DT_DIR);

	error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
	    drec_key, drec_key_size, &drec_val, sizeof(drec_val));
	kmem_free(drec_key, drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 3. Parent directory inode: one more child, new mod/change time */
	error = apfs_parent_adjust(&tx, omap_oid, &root_tree_oid, parent_oid,
	    1, now_ns);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* Update superblock */
	apfs_sb_count_object(&amp->am_sb, S_IFDIR, 1);
	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);

	error = apfs_tx_commit(&tx);
	if (error != 0)
		return error;

	if (new_oidp != NULL)
		*new_oidp = new_ino_oid;

	return 0;
}

struct apfs_empty_check_ctx {
	oid_t dir_oid;
	bool has_entries;
};

static int
apfs_empty_check_cb(void *arg, const void *k, size_t klen, const void *v, size_t vlen)
{
	struct apfs_empty_check_ctx *ctx = arg;
	if (klen >= sizeof(uint64_t)) {
		uint64_t kw = le64toh(*(const uint64_t *)k);
		if ((kw & OBJ_ID_MASK) == ctx->dir_oid &&
		    ((kw & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT) == APFS_TYPE_DIR_REC) {
			ctx->has_entries = true;
			return EEXIST;
		}
	}
	return 0;
}

/*
 * Unlink name from parent_oid inside an open transaction. The directory
 * record is always removed. A directory must be empty and its inode is
 * removed; a file loses one link, and its inode and extents are freed when
 * the last link goes away. root_tree_oid is updated in place and the caller
 * stores it in the superblock on success.
 */
static int
apfs_unlink_entry_tx(apfs_tx_t *tx, oid_t *root_tree_oid, oid_t parent_oid,
    const char *name, oid_t target_oid, bool is_dir)
{
	struct apfsmount *amp = tx->tx_amp;
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);
	uint32_t name_len = strlen(name);
	size_t drec_key_size;
	void *drec_key;
	j_key_t ino_key;
	uint8_t *ino_buf;
	size_t ino_len = 0;
	struct timespec ts;
	uint64_t now_ns;
	int error;

	error = apfs_name_check(amp, name, name_len);
	if (error != 0)
		return error;

	nanotime(&ts);
	now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;

	if (is_dir) {
		struct apfs_empty_check_ctx empty_ctx = { target_oid, false };
		j_drec_key_t start_key;

		memset(&start_key, 0, sizeof(start_key));
		start_key.obj_id_and_type = htole64((target_oid & OBJ_ID_MASK) |
		    ((uint64_t)APFS_TYPE_DIR_REC << OBJ_TYPE_SHIFT));
		error = apfs_btree_iterate(amp, omap_oid, *root_tree_oid,
		    &start_key, sizeof(start_key), apfs_empty_check_cb,
		    &empty_ctx);
		if (empty_ctx.has_entries)
			return ENOTEMPTY;
		/* EEXIST only reports that the callback stopped the walk */
		if (error != 0 && error != EEXIST) {
			printf("apfs: DATA NOT WRITTEN: unlink of '%s' cannot "
			    "check that directory 0x%llx is empty error=%d\n",
			    name, (unsigned long long)target_oid, error);
			return error;
		}
	}

	/* 1. Remove parent directory entry */
	error = apfs_drec_key_build(amp, parent_oid, name, name_len,
	    &drec_key, &drec_key_size);
	if (error != 0)
		return error;

	error = apfs_btree_remove_record(tx, omap_oid, root_tree_oid,
	    drec_key, drec_key_size);
	kmem_free(drec_key, drec_key_size);
	if (error != 0)
		return error;

	/* The parent loses a child in the same transaction */
	error = apfs_parent_adjust(tx, omap_oid, root_tree_oid, parent_oid,
	    -1, now_ns);
	if (error != 0)
		return error;

	ino_key.obj_id_and_type = htole64((target_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_INODE << OBJ_TYPE_SHIFT));

	if (is_dir) {
		/* 2. Remove directory inode record */
		error = apfs_btree_remove_record(tx, omap_oid, root_tree_oid,
		    &ino_key, sizeof(ino_key));
		if (error != 0 && error != ENOENT)
			return error;

		apfs_sb_count_object(&amp->am_sb, S_IFDIR, -1);
		return 0;
	}

	/* 2. Drop one link, or free the inode and its extents on the last one */
	ino_buf = kmem_alloc(amp->am_block_size, KM_SLEEP);
	error = apfs_btree_search(amp, omap_oid, *root_tree_oid,
	    &ino_key, sizeof(ino_key), ino_buf, amp->am_block_size, NULL, 0, &ino_len);
	if (error == 0 && ino_len >= sizeof(j_inode_val_t)) {
		j_inode_val_t *ino_val = (j_inode_val_t *)ino_buf;
		uint32_t nlink = le32toh(ino_val->nlink);

		if (nlink <= 1) {
			error = apfs_btree_remove_record(tx, omap_oid, root_tree_oid,
			    &ino_key, sizeof(ino_key));
			if (error == 0)
				error = apfs_remove_file_extents(tx, target_oid, root_tree_oid);
			if (error == 0) {
				/* Files from older drivers have no such record */
				j_key_t ds_key;

				ds_key.obj_id_and_type = htole64(APFS_KEY(
				    target_oid, APFS_TYPE_DSTREAM_ID));
				error = apfs_btree_remove_record(tx, omap_oid,
				    root_tree_oid, &ds_key, sizeof(ds_key));
				if (error == ENOENT)
					error = 0;
			}
			if (error == 0) {
				/* The count that matches the inode's type */
				apfs_sb_count_object(&amp->am_sb,
				    le16toh(ino_val->mode), -1);
			}
		} else {
			ino_val->nlink = htole32(nlink - 1);
			error = apfs_btree_insert_record(tx, omap_oid, root_tree_oid,
			    &ino_key, sizeof(ino_key), ino_val, ino_len);
		}
	} else if (error == ENOENT) {
		error = 0;
	}
	kmem_free(ino_buf, amp->am_block_size);
	return error;
}

int
apfs_remove_dir(struct apfsmount *amp, oid_t parent_oid, const char *name,
    oid_t target_oid)
{
	apfs_tx_t tx;
	oid_t root_tree_oid;
	int error;

	if (amp == NULL)
		return EINVAL;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	error = apfs_unlink_entry_tx(&tx, &root_tree_oid, parent_oid, name,
	    target_oid, true);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	return apfs_tx_commit(&tx);
}

int
apfs_remove_file(struct apfsmount *amp, oid_t parent_oid, const char *name,
    oid_t target_oid)
{
	apfs_tx_t tx;
	oid_t root_tree_oid;
	int error;

	if (amp == NULL)
		return EINVAL;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	error = apfs_unlink_entry_tx(&tx, &root_tree_oid, parent_oid, name,
	    target_oid, false);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	return apfs_tx_commit(&tx);
}

/*
 * Zero the bytes of the last partial block that lie past size. A block
 * holds no data after the end of the file, and it must read as zero if the
 * file grows again (truncate up, or a write that starts past the end).
 * The block is copy-on-write: a new block with the tail cleared replaces it
 * in the extent tree, and the old block is queued for freeing by
 * apfs_extent_replace. A block whose tail is already zero, or that is a
 * hole, is left alone.
 */
static int
apfs_zero_file_tail(apfs_tx_t *tx, oid_t ino_oid, uint64_t size)
{
	struct apfsmount *amp = tx->tx_amp;
	uint32_t bs = amp->am_block_size;
	uint32_t off = (uint32_t)(size % bs);
	uint64_t blk_logical = size - off;
	apfs_paddr_t old_paddr, new_paddr;
	struct buf *obp, *nbp;
	int error;

	if (off == 0)
		return 0;

	error = apfs_extent_lookup(amp,
	    le64toh(amp->am_sb.apfs_root_tree_oid), ino_oid, blk_logical,
	    &old_paddr);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	error = apfs_bread(amp, old_paddr, &obp);
	if (error != 0)
		return error;
	if (apfs_tail_is_zero(obp->b_data, off, bs)) {
		brelse(obp, 0);
		return 0;
	}

	error = apfs_tx_alloc_block(tx, 1, &new_paddr);
	if (error != 0) {
		brelse(obp, 0);
		return error;
	}
	error = apfs_getblk(amp, new_paddr, &nbp);
	if (error != 0) {
		brelse(obp, 0);
		return error;
	}
	memcpy(nbp->b_data, obp->b_data, off);
	memset((uint8_t *)nbp->b_data + off, 0, bs - off);
	brelse(obp, 0);
	error = apfs_bwrite(amp, new_paddr, nbp);
	if (error != 0)
		return error;

	return apfs_extent_replace(tx, ino_oid, blk_logical, bs, new_paddr);
}

int
apfs_truncate_file(struct apfsmount *amp, struct apfsnode *apnode, uint64_t new_size)
{
	apfs_tx_t tx;
	oid_t root_tree_oid;
	uint64_t old_size, old_mod_time, old_change_time;
	int error;

	if (amp == NULL || apnode == NULL)
		return EINVAL;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	old_size = apnode->a_ino.uncompressed_size;
	old_mod_time = apnode->a_ino.mod_time;
	old_change_time = apnode->a_ino.change_time;

	if (new_size < old_size) {
		root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
		error = apfs_truncate_file_extents(&tx, apnode->a_oid, new_size, &root_tree_oid);
		if (error == 0) {
			amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
			error = apfs_zero_file_tail(&tx, apnode->a_oid,
			    new_size);
		}
	} else if (new_size > old_size) {
		/* Growing: what the old last block held past EOF is data now */
		error = apfs_zero_file_tail(&tx, apnode->a_oid, old_size);
	}
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: truncate xid=0x%llx inode "
		    "0x%llx size %llu -> %llu error=%d\n",
		    (unsigned long long)tx.tx_xid,
		    (unsigned long long)apnode->a_oid,
		    (unsigned long long)old_size,
		    (unsigned long long)new_size, error);
		apfs_tx_abort(&tx);
		return error;
	}

	apnode->a_ino.uncompressed_size = new_size;
	struct timespec ts;
	nanotime(&ts);
	uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
	apnode->a_ino.mod_time = now_ns;
	apnode->a_ino.change_time = now_ns;

	error = apfs_update_inode(&tx, apnode);
	if (error != 0) {
		apnode->a_ino.uncompressed_size = old_size;
		apnode->a_ino.mod_time = old_mod_time;
		apnode->a_ino.change_time = old_change_time;
		apfs_tx_abort(&tx);
		return error;
	}

	error = apfs_tx_commit(&tx);
	if (error != 0) {
		apnode->a_ino.uncompressed_size = old_size;
		apnode->a_ino.mod_time = old_mod_time;
		apnode->a_ino.change_time = old_change_time;
	}
	return error;
}

int
apfs_create_symlink(struct apfsmount *amp, oid_t parent_oid, const char *name,
    const char *target, uid_t uid, gid_t gid, oid_t *new_oidp)
{
	apfs_tx_t tx;
	oid_t new_ino_oid;
	uint32_t name_len = strlen(name);
	uint32_t target_len = strlen(target);
	struct timespec ts;
	uint64_t now_ns;
	apfs_paddr_t target_paddr;
	struct buf *bp;
	int error;

	error = apfs_name_check(amp, name, name_len);
	if (error != 0)
		return error;

	nanotime(&ts);
	now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0)
		return error;

	error = apfs_drec_must_not_exist(amp, parent_oid, name, name_len);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	new_ino_oid = le64toh(amp->am_sb.apfs_next_obj_id);
	amp->am_sb.apfs_next_obj_id = htole64(new_ino_oid + 1);

	/* 1. Allocate block and write target path string */
	error = apfs_tx_alloc_block(&tx, 1, &target_paddr);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	error = apfs_getblk(amp, target_paddr, &bp);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	memset(bp->b_data, 0, amp->am_block_size);
	memcpy(bp->b_data, target, target_len);
	error = apfs_bwrite(amp, target_paddr, bp);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 2. Inode Record */
	j_key_t ino_key;
	ino_key.obj_id_and_type = htole64((new_ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_INODE << OBJ_TYPE_SHIFT));

	j_inode_val_t ino_val;
	memset(&ino_val, 0, sizeof(ino_val));
	ino_val.parent_id = htole64(parent_oid);
	ino_val.private_id = htole64(new_ino_oid);
	ino_val.create_time = htole64(now_ns);
	ino_val.mod_time = htole64(now_ns);
	ino_val.change_time = htole64(now_ns);
	ino_val.access_time = htole64(now_ns);
	ino_val.internal_flags = htole64(APFS_INODE_NO_RSRC_FORK);
	ino_val.nlink = htole32(1);
	ino_val.owner = htole32(uid);
	ino_val.group = htole32(gid);
	ino_val.mode = htole16(0777 | S_IFLNK);
	ino_val.uncompressed_size = htole64(target_len);

	oid_t root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	oid_t omap_oid = le64toh(amp->am_sb.apfs_omap_oid);

	uint8_t *ino_rec = kmem_alloc(amp->am_block_size, KM_SLEEP);
	size_t ino_rec_len = 0;

	error = apfs_inode_build_new(amp, ino_rec, &ino_val, name, false,
	    &ino_rec_len);
	if (error == 0)
		error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
		    &ino_key, sizeof(ino_key), ino_rec, ino_rec_len);
	kmem_free(ino_rec, amp->am_block_size);
	if (error != 0) {
		printf("apfs: DATA NOT WRITTEN: create_symlink xid=0x%llx "
		    "inode record for '%s' failed error=%d\n",
		    (unsigned long long)tx.tx_xid, name, error);
		apfs_tx_abort(&tx);
		return error;
	}

	/* 3. Extent Record for Target Data */
	j_extent_key_t ext_key;
	memset(&ext_key, 0, sizeof(ext_key));
	ext_key.obj_id_and_type = htole64((new_ino_oid & OBJ_ID_MASK) |
	    ((uint64_t)APFS_TYPE_EXTENT << OBJ_TYPE_SHIFT));
	ext_key.logical_addr = htole64(0);

	j_phys_ext_val_t ext_val;
	memset(&ext_val, 0, sizeof(ext_val));
	ext_val.len_and_flags = htole64(amp->am_block_size & EXTENT_LEN_MASK);
	ext_val.phys_addr = htole64((uint64_t)target_paddr);

	error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
	    &ext_key, sizeof(ext_key), &ext_val, sizeof(ext_val));
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 4. Directory Entry Record */
	size_t drec_key_size;
	void *drec_key;

	error = apfs_drec_key_build(amp, parent_oid, name, name_len,
	    &drec_key, &drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	j_drec_val_t drec_val;
	memset(&drec_val, 0, sizeof(drec_val));
	drec_val.file_id = htole64(new_ino_oid);
	drec_val.date_added = htole64(now_ns);
	drec_val.flags = htole16(DT_LNK);

	error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
	    drec_key, drec_key_size, &drec_val, sizeof(drec_val));
	kmem_free(drec_key, drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 5. Parent directory inode: one more child, new mod/change time */
	error = apfs_parent_adjust(&tx, omap_oid, &root_tree_oid, parent_oid,
	    1, now_ns);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* Update superblock: a symlink is counted as a symlink, not a file */
	apfs_sb_count_object(&amp->am_sb, S_IFLNK, 1);
	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);

	error = apfs_tx_commit(&tx);
	if (error != 0)
		return error;

	if (new_oidp != NULL)
		*new_oidp = new_ino_oid;

	return 0;
}

int
apfs_rename_file(struct apfsmount *amp, oid_t from_parent_oid, const char *from_name,
    oid_t to_parent_oid, const char *to_name, struct apfsnode *fnode, struct apfsnode *tnode)
{
	apfs_tx_t tx;
	oid_t root_tree_oid, omap_oid;
	uint32_t from_len = strlen(from_name);
	uint32_t to_len = strlen(to_name);
	uint64_t old_parent, old_change_time;
	struct timespec ts;
	uint64_t now_ns;
	oid_t dest_oid = 0;
	bool same_file = false;
	bool same_name = false;
	int error;

	if (amp == NULL || fnode == NULL)
		return EINVAL;

	error = apfs_name_check(amp, from_name, from_len);
	if (error != 0)
		return error;
	error = apfs_name_check(amp, to_name, to_len);
	if (error != 0)
		return error;

	nanotime(&ts);
	now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;

	error = apfs_tx_begin(amp, &tx);
	if (error != 0) return error;

	root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	omap_oid = le64toh(amp->am_sb.apfs_omap_oid);

	/*
	 * Find out what the destination name matches before anything is
	 * changed. On a case-insensitive volume it can match the file being
	 * renamed (a case-only rename); that record is replaced, not
	 * unlinked, or the file would be deleted. A match with another file
	 * must be the one the caller found, which is then unlinked.
	 */
	error = apfs_drec_find(amp, to_parent_oid, to_name, to_len, &dest_oid);
	if (error == 0) {
		if (dest_oid == fnode->a_oid) {
			same_file = true;
		} else if (tnode == NULL || tnode->a_oid != dest_oid) {
			error = EEXIST;
		}
	} else if (error == ENOENT) {
		error = 0;
	}
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}
	if (same_file) {
		error = apfs_name_equal(amp, from_name, from_len, to_name,
		    to_len, &same_name);
		if (error != 0) {
			apfs_tx_abort(&tx);
			return error;
		}
		if (from_parent_oid != to_parent_oid || !same_name) {
			/* Two names of one file: nothing to do. */
			apfs_tx_abort(&tx);
			return 0;
		}
	}

	/* An existing destination is unlinked in this same transaction */
	if (tnode != NULL && !same_file) {
		error = apfs_unlink_entry_tx(&tx, &root_tree_oid, to_parent_oid,
		    to_name, tnode->a_oid,
		    tnode->a_vnode && tnode->a_vnode->v_type == VDIR);
		if (error != 0) {
			apfs_tx_abort(&tx);
			return error;
		}
	}

	/* 1. Remove source DREC */
	size_t from_drec_key_size;
	void *from_drec_key;

	error = apfs_drec_key_build(amp, from_parent_oid, from_name, from_len,
	    &from_drec_key, &from_drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	error = apfs_btree_remove_record(&tx, omap_oid, &root_tree_oid,
	    from_drec_key, from_drec_key_size);
	kmem_free(from_drec_key, from_drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 2. Insert destination DREC */
	size_t to_drec_key_size;
	void *to_drec_key;

	error = apfs_drec_key_build(amp, to_parent_oid, to_name, to_len,
	    &to_drec_key, &to_drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	uint16_t drec_flags = (fnode->a_vnode && fnode->a_vnode->v_type == VDIR) ? DT_DIR :
	    ((fnode->a_vnode && fnode->a_vnode->v_type == VLNK) ? DT_LNK : DT_REG);
	j_drec_val_t to_drec_val;
	memset(&to_drec_val, 0, sizeof(to_drec_val));
	to_drec_val.file_id = htole64(fnode->a_oid);
	to_drec_val.date_added = htole64(now_ns);
	to_drec_val.flags = htole16(drec_flags);

	error = apfs_btree_insert_record(&tx, omap_oid, &root_tree_oid,
	    to_drec_key, to_drec_key_size, &to_drec_val, sizeof(to_drec_val));
	kmem_free(to_drec_key, to_drec_key_size);
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/*
	 * Child counts and times of the directories involved, in this
	 * transaction. A move between directories takes a child from one and
	 * gives it to the other; a rename inside one directory changes only
	 * its times. A replaced destination was already counted out by
	 * apfs_unlink_entry_tx.
	 */
	if (from_parent_oid != to_parent_oid) {
		error = apfs_parent_adjust(&tx, omap_oid, &root_tree_oid,
		    from_parent_oid, -1, now_ns);
		if (error == 0)
			error = apfs_parent_adjust(&tx, omap_oid,
			    &root_tree_oid, to_parent_oid, 1, now_ns);
	} else {
		error = apfs_parent_adjust(&tx, omap_oid, &root_tree_oid,
		    to_parent_oid, 0, now_ns);
	}
	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	/* 3. If parent changed, update inode parent_id */
	old_parent = fnode->a_ino.parent_id;
	old_change_time = fnode->a_ino.change_time;
	if (from_parent_oid != to_parent_oid) {
		fnode->a_ino.parent_id = to_parent_oid;
		fnode->a_ino.change_time = now_ns;
		error = apfs_update_inode(&tx, fnode);
		if (error != 0) {
			fnode->a_ino.parent_id = old_parent;
			fnode->a_ino.change_time = old_change_time;
			apfs_tx_abort(&tx);
			return error;
		}
	}

	amp->am_sb.apfs_root_tree_oid = htole64(root_tree_oid);
	error = apfs_tx_commit(&tx);
	if (error != 0 && from_parent_oid != to_parent_oid) {
		fnode->a_ino.parent_id = old_parent;
		fnode->a_ino.change_time = old_change_time;
	}
	return error;
}
