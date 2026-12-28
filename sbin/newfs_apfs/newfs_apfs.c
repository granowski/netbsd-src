/*	$NetBSD$	*/

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/param.h>
#include <sys/disk.h>
#include <sys/endian.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/uuid.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define APFS_BLOCK_SIZE		4096
#define APFS_MIN_BLOCKS		256
#define APFS_BLOCKS_PER_CHUNK	32768
#define APFS_CHUNKS_PER_CIB	126
#define APFS_CIBS_PER_CAB	507
#define APFS_VOLNAME_LEN	256
#define APFS_MAX_HIST		8
#define APFS_DESC_BASE		1
#define APFS_XID			1
#define APFS_NEXT_XID		2
#define NX_INCOMPAT_VERSION2		0x0000000000000002ULL

/*
 * The layout below is the one macOS writes when it formats a container
 * (decoded from macOS-formatted disks): ephemeral objects start at oid 1024,
 * the volume is the virtual oid 1026, and its root tree is oid 1028.
 */
#define APFS_OID_SPACEMAN	1024
#define APFS_OID_REAPER		1025
#define APFS_OID_VOLUME		1026
#define APFS_OID_FQ_IP		1027
#define APFS_OID_FS_ROOT	1028
#define APFS_OID_FQ_MAIN	1029
#define APFS_OID_NEXT		1030
#define APFS_CKPT_OBJECTS	4	/* spaceman, reaper, two queue trees */
#define APFS_IP_BM_SLOTS	16	/* copies of the pool bitmap */
#define APFS_IP_SLOT_NONE	0xffff
#define APFS_SM_RING_XID_OFF	2520	/* pool bitmap ring state */
#define APFS_SM_ADDR_OFF	2568	/* chunk-info block address array */
#define APFS_MAX_CIBS		((APFS_BLOCK_SIZE - APFS_SM_ADDR_OFF) / 8 - 1)
#define APFS_SM_FLAG_VERSIONED	0x00000001
#define APFS_TOC_MIN		64
#define BTOFF_INVALID		0xffff
#define APFS_NR_BHM_FLAG	0x00000001
#define APFS_OMAP_MANUALLY_MANAGED 0x00000001
#define APFS_FEATURE_HARDLINK_MAP_RECORDS 0x2ULL
#define APFS_INCOMPAT_CASE_INSENSITIVE	0x1ULL
/* What macOS writes for a case-sensitive volume (decoded from a disk). */
#define APFS_INCOMPAT_CASE_SENSITIVE_VOLUME	0x8ULL
#define APFS_CRYPTO_PERSISTENT_CLASS	6
#define APFS_CRYPTO_KEY_OS_VERSION	0x15480528
#define APFS_INODE_NO_RSRC_FORK	0x8000ULL
#define APFS_INO_EXT_TYPE_NAME	4
#define APFS_XF_SYSTEM_FIELD	0x02
#define APFS_DREC_VAL_LEN	18
#define APFS_DT_DIR		4
#define APFS_PRIVATE_DIR_INO	3
#define APFS_MIN_USER_INO	16
#define APFS_MIN_DOC_ID		3
/*
 * Blocks counted in apfs_fs_alloc_count: the volume object map and its tree
 * node, and the root, extent-reference and snapshot trees. The volume
 * superblock itself is not counted: macOS's twogiga.img holds 239 volume
 * blocks (222 data, 12 file-tree nodes, 1 each of the other four and the
 * superblock) and stores 238, and fsck_apfs expects 5 on a fresh volume.
 */
#define APFS_VOL_OWN_BLOCKS	5
#define APFS_WRITER_ID		"newfs_apfs (NetBSD)"
#define APFS_NX_EPHEMERAL_INFO_OFF	1312
#define APFS_NX_EPH_INFO0	((8ULL << 32) | (4ULL << 16) | 1ULL)
#define GPT_SECTOR_SIZE		512
#define GPT_SIGNATURE		"EFI PART"
#define GPT_ENTRY_COUNT		128
#define GPT_ENTRY_SIZE		128
#define GPT_ENTRY_SECTORS	32
#define GPT_ENTRIES_BYTES	(GPT_ENTRY_COUNT * GPT_ENTRY_SIZE)
#define GPT_FIRST_LBA		40
#define GPT_MBR_PART_OFF	446
#define GPT_MBR_SIG_OFF		510
#define GPT_TYPE_PROTECTIVE	0xee

#define OBJ_CONTAINER_SUPERBLOCK	0x00000001
#define OBJ_BTREE			0x00000002
#define OBJ_SPACEMAN			0x00000005
#define OBJ_SPACEMAN_CIB		0x00000007
#define OBJ_OMAP			0x0000000b
#define OBJ_REAPER			0x00000011
#define OBJ_SPACEMAN_FQ			0x00000009
#define OBJ_BLOCKREFTREE		0x0000000f
#define OBJ_SNAPMETATREE		0x00000010
#define OBJ_CHECKPOINT_MAP		0x0000000c
#define OBJ_FS				0x0000000d
#define OBJ_FSTREE			0x0000000e
#define OBJ_EPHEMERAL			0x80000000
#define OBJ_PHYSICAL			0x40000000
#define CHECKPOINT_MAP_LAST		0x00000001
#define BTREE_PHYSICAL			0x00000010
#define BTREE_SEQUENTIAL_INSERT		0x00000002
#define BTREE_ALLOW_GHOSTS		0x00000004
#define BTREE_EPHEMERAL			0x00000008
#define BTREE_KV_NONALIGNED		0x00000040
#define BTNODE_ROOT			0x0001
#define BTNODE_LEAF			0x0002
#define BTNODE_FIXED_KV_SIZE		0x0004
#define APFS_MAGIC			0x42535041
#define NX_MAGIC			0x4253584e
#define APFS_FS_UNENCRYPTED		0x00000001
#define APFS_TYPE_INODE			0x3
#define APFS_TYPE_DIR_REC		0x9
#define APFS_ROOT_INO			2
#define APFS_KEY(oid, type)		(((uint64_t)(oid)) | \
					((uint64_t)(type) << 60))

typedef struct __attribute__((__packed__)) {
	uint8_t		cksum[8];
	uint64_t	oid;
	uint64_t	xid;
	uint32_t	type;
	uint32_t	subtype;
} obj_phys_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint32_t	magic;
	uint32_t	block_size;
	uint64_t	block_count;
	uint64_t	features;
	uint64_t	readonly_compatible_features;
	uint64_t	incompatible_features;
	uint8_t		uuid[16];
	uint64_t	next_oid;
	uint64_t	next_xid;
	uint32_t	xp_desc_blocks;
	uint32_t	xp_data_blocks;
	int64_t		xp_desc_base;
	int64_t		xp_data_base;
	uint32_t	xp_desc_next;
	uint32_t	xp_data_next;
	uint32_t	xp_desc_index;
	uint32_t	xp_desc_len;
	uint32_t	xp_data_index;
	uint32_t	xp_data_len;
	uint64_t	spaceman_oid;
	uint64_t	omap_oid;
	uint64_t	reaper_oid;
	uint32_t	test_type;
	uint32_t	max_file_systems;
	uint64_t	fs_oid[100];
} nx_superblock_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint32_t	magic;
	uint32_t	fs_index;
	uint64_t	features;
	uint64_t	readonly_compatible_features;
	uint64_t	incompatible_features;
	uint64_t	unmount_time;
	uint64_t	fs_reserve_block_count;
	uint64_t	fs_quota_block_count;
	uint64_t	fs_alloc_count;
	uint8_t		meta_crypto[20];
	uint32_t	root_tree_type;
	uint32_t	extentref_tree_type;
	uint32_t	snap_meta_tree_type;
	uint64_t	omap_oid;
	uint64_t	root_tree_oid;
	uint64_t	extentref_tree_oid;
	uint64_t	snap_meta_tree_oid;
	uint64_t	revert_to_xid;
	uint64_t	revert_to_sblock_oid;
	uint64_t	next_obj_id;
	uint64_t	num_files;
	uint64_t	num_directories;
	uint64_t	num_symlinks;
	uint64_t	num_other_fsobjects;
	uint64_t	num_snapshots;
	uint64_t	total_blocks_alloced;
	uint64_t	total_blocks_freed;
	uint8_t		vol_uuid[16];
	uint64_t	last_mod_time;
	uint64_t	fs_flags;
	uint8_t		formatted_by[48];
	uint8_t		modified_by[APFS_MAX_HIST * 48];
	uint8_t		volname[APFS_VOLNAME_LEN];
} apfs_superblock_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint32_t	flags;
	uint32_t	snap_count;
	uint32_t	tree_type;
	uint32_t	snapshot_tree_type;
	uint64_t	tree_oid;
	uint64_t	snapshot_tree_oid;
	uint64_t	most_recent_snap_xid;
	uint64_t	pending_revert_min;
	uint64_t	pending_revert_max;
} omap_phys_t;

typedef struct __attribute__((__packed__)) {
	uint64_t	oid;
	uint64_t	xid;
} omap_key_t;

typedef struct __attribute__((__packed__)) {
	uint32_t	flags;
	uint32_t	size;
	int64_t		paddr;
} omap_val_t;

typedef struct __attribute__((__packed__)) {
	uint32_t	type;
	uint32_t	subtype;
	uint32_t	size;
	uint32_t	pad;
	uint64_t	fs_oid;
	uint64_t	oid;
	int64_t		paddr;
} checkpoint_mapping_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint32_t	flags;
	uint32_t	count;
	checkpoint_mapping_t	mapping[1];
} checkpoint_map_phys_t;

typedef struct __attribute__((__packed__)) {
	uint64_t	block_count;
	uint64_t	chunk_count;
	uint32_t	cib_count;
	uint32_t	cab_count;
	uint64_t	free_count;
	uint32_t	addr_offset;
	uint32_t	reserved;
	uint64_t	reserved2;
} spaceman_device_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint32_t	block_size;
	uint32_t	blocks_per_chunk;
	uint32_t	chunks_per_cib;
	uint32_t	cibs_per_cab;
	spaceman_device_t	dev[2];
	uint32_t	flags;
	uint32_t	ip_bm_tx_multiplier;
	uint64_t	ip_block_count;
	uint32_t	ip_bm_size_in_blocks;
	uint32_t	ip_bm_block_count;
	int64_t		ip_bm_base;
	int64_t		ip_base;
	uint64_t	fs_reserve_block_count;
	uint64_t	fs_reserve_alloc_count;
	uint8_t		free_queues[3 * 40];
	uint16_t	ip_bm_free_head;
	uint16_t	ip_bm_free_tail;
	uint32_t	ip_bm_xid_offset;
	uint32_t	ip_bitmap_offset;
	uint32_t	ip_bm_free_next_offset;
	uint32_t	version;
	uint32_t	struct_size;
} spaceman_phys_t;

typedef struct __attribute__((__packed__)) {
	uint64_t	xid;
	uint64_t	addr;
	uint32_t	block_count;
	uint32_t	free_count;
	int64_t		bitmap_addr;
} chunk_info_phys_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint32_t	index;
	uint32_t	chunk_info_count;
	chunk_info_phys_t	chunk_info[APFS_CHUNKS_PER_CIB];
} chunk_info_block_phys_t;

typedef struct __attribute__((__packed__)) {
	obj_phys_t	o;
	uint16_t	flags;
	uint16_t	level;
	uint32_t	nkeys;
	uint16_t	table_space_off;
	uint16_t	table_space_len;
	uint16_t	free_space_off;
	uint16_t	free_space_len;
	uint16_t	key_free_list_off;
	uint16_t	key_free_list_len;
	uint16_t	val_free_list_off;
	uint16_t	val_free_list_len;
} btree_node_phys_t;

typedef struct __attribute__((__packed__)) {
	uint16_t	key_off;
	uint16_t	key_len;
	uint16_t	val_off;
	uint16_t	val_len;
} btree_toc_entry_t;

typedef struct __attribute__((__packed__)) {
	uint16_t	key_off;
	uint16_t	val_off;
} btree_toc_fixed_entry_t;

typedef struct __attribute__((__packed__)) {
	uint32_t	flags;
	uint32_t	node_size;
	uint32_t	key_size;
	uint32_t	val_size;
	uint32_t	longest_key;
	uint32_t	longest_val;
	uint64_t	key_count;
	uint64_t	node_count;
} btree_info_t;

typedef struct __attribute__((__packed__)) {
	uint64_t	parent_id;
	uint64_t	private_id;
	uint64_t	create_time;
	uint64_t	mod_time;
	uint64_t	change_time;
	uint64_t	access_time;
	uint64_t	internal_flags;
	int32_t		nchildren;
	uint32_t	default_protection_class;
	uint32_t	write_generation_counter;
	uint32_t	bsd_flags;
	uint32_t	owner;
	uint32_t	group;
	uint16_t	mode;
	uint16_t	pad;
	uint64_t	uncompressed_size;
} j_inode_val_t;

_Static_assert(sizeof(obj_phys_t) == 32, "APFS object header size");
_Static_assert(sizeof(nx_superblock_t) == 984, "NX superblock prefix size");
_Static_assert(sizeof(struct uuid) == 16, "APFS UUID size");
_Static_assert(offsetof(apfs_superblock_t, volname) == 704,
    "volume name offset");
_Static_assert(sizeof(spaceman_phys_t) == 344, "Space Manager size");
_Static_assert(sizeof(chunk_info_block_phys_t) <= APFS_BLOCK_SIZE,
    "CIB must fit in one APFS block");
_Static_assert(sizeof(j_inode_val_t) == 92, "root inode value size");

static void usage(void) __dead;

static uint64_t
apfs_checksum(const void *block)
{
	const uint32_t *words = block;
	uint64_t sum1 = 0, sum2 = 0;
	uint32_t c1, c2;

	for (size_t i = 2; i < APFS_BLOCK_SIZE / sizeof(*words); i++) {
		sum1 += le32toh(words[i]);
		sum2 += sum1;
	}
	c1 = UINT32_MAX - (uint32_t)((sum1 + sum2) % UINT32_MAX);
	c2 = UINT32_MAX - (uint32_t)((sum1 + c1) % UINT32_MAX);
	return ((uint64_t)c2 << 32) | c1;
}

static void
apfs_set_checksum(void *block)
{
	obj_phys_t *o = block;
	uint64_t checksum = htole64(apfs_checksum(block));

	memcpy(o->cksum, &checksum, sizeof(checksum));
}

static off_t apfs_part_offset;

static int
write_bytes(int fd, off_t offset, const void *buf, size_t len)
{
	const uint8_t *p = buf;

	while (len != 0) {
		ssize_t n = pwrite(fd, p, len, offset);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0) {
			errno = EIO;
			return -1;
		}
		p += n;
		offset += n;
		len -= (size_t)n;
	}
	return 0;
}

static int
read_bytes(int fd, off_t offset, void *buf, size_t len)
{
	uint8_t *p = buf;

	while (len != 0) {
		ssize_t n = pread(fd, p, len, offset);
		if (n == -1) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0) {
			errno = EIO;
			return -1;
		}
		p += n;
		offset += n;
		len -= (size_t)n;
	}
	return 0;
}

static int
write_block(int fd, uint64_t block_number, const void *buf)
{
	return write_bytes(fd, apfs_part_offset +
	    (off_t)(block_number * APFS_BLOCK_SIZE), buf, APFS_BLOCK_SIZE);
}

static uint64_t
now_ns(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_REALTIME, &ts) == -1)
		return 0;
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* APFS stores UUIDs as RFC 4122 bytes, most significant byte first. */
static void
uuid_put_be(uint8_t *out, const struct uuid *u)
{
	out[0] = (uint8_t)(u->time_low >> 24);
	out[1] = (uint8_t)(u->time_low >> 16);
	out[2] = (uint8_t)(u->time_low >> 8);
	out[3] = (uint8_t)u->time_low;
	out[4] = (uint8_t)(u->time_mid >> 8);
	out[5] = (uint8_t)u->time_mid;
	out[6] = (uint8_t)(u->time_hi_and_version >> 8);
	out[7] = (uint8_t)u->time_hi_and_version;
	out[8] = u->clock_seq_hi_and_reserved;
	out[9] = u->clock_seq_low;
	memcpy(out + 10, u->node, sizeof(u->node));
}

static void
put16(uint8_t *block, size_t off, uint16_t v)
{
	v = htole16(v);
	memcpy(block + off, &v, sizeof(v));
}

static void
put32(uint8_t *block, size_t off, uint32_t v)
{
	v = htole32(v);
	memcpy(block + off, &v, sizeof(v));
}

static void
put64(uint8_t *block, size_t off, uint64_t v)
{
	v = htole64(v);
	memcpy(block + off, &v, sizeof(v));
}

/* GPT stores GUIDs with the first three fields little-endian. */
static void
uuid_put_le(uint8_t *out, const struct uuid *u)
{
	put32(out, 0, u->time_low);
	put16(out, 4, u->time_mid);
	put16(out, 6, u->time_hi_and_version);
	out[8] = u->clock_seq_hi_and_reserved;
	out[9] = u->clock_seq_low;
	memcpy(out + 10, u->node, sizeof(u->node));
}

typedef struct __attribute__((__packed__)) {
	uint8_t		signature[8];
	uint32_t	revision;
	uint32_t	header_size;
	uint32_t	header_crc;
	uint32_t	reserved;
	uint64_t	my_lba;
	uint64_t	alternate_lba;
	uint64_t	first_usable_lba;
	uint64_t	last_usable_lba;
	uint8_t		disk_guid[16];
	uint64_t	entries_lba;
	uint32_t	entry_count;
	uint32_t	entry_size;
	uint32_t	entries_crc;
} gpt_header_t;

typedef struct __attribute__((__packed__)) {
	uint8_t		type_guid[16];
	uint8_t		unique_guid[16];
	uint64_t	first_lba;
	uint64_t	last_lba;
	uint64_t	attributes;
	uint16_t	name[36];
} gpt_entry_t;

static const uint8_t gpt_apfs_type_guid[16] = {
	0xef, 0x57, 0x34, 0x7c, 0x00, 0x00, 0xaa, 0x11,
	0xaa, 0x11, 0x00, 0x30, 0x65, 0x43, 0xec, 0xac
};

static uint32_t
gpt_crc32(const void *buf, size_t len)
{
	const uint8_t *p = buf;
	uint32_t crc = UINT32_MAX;

	while (len-- != 0) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1)));
	}
	return ~crc;
}

static void
gpt_make_mbr(uint8_t *sector, uint64_t total_sectors)
{
	uint8_t *e = sector + GPT_MBR_PART_OFF;
	uint32_t start = htole32(1);
	uint32_t count = htole32(total_sectors - 1 > UINT32_MAX ?
	    UINT32_MAX : (uint32_t)(total_sectors - 1));

	memset(sector, 0, GPT_SECTOR_SIZE);
	e[1] = 0x00;
	e[2] = 0x02;
	e[3] = 0x00;
	e[4] = GPT_TYPE_PROTECTIVE;
	e[5] = 0xff;
	e[6] = 0xff;
	e[7] = 0xff;
	memcpy(e + 8, &start, sizeof(start));
	memcpy(e + 12, &count, sizeof(count));
	sector[GPT_MBR_SIG_OFF] = 0x55;
	sector[GPT_MBR_SIG_OFF + 1] = 0xaa;
}

static bool
gpt_mbr_has_partitions(const uint8_t *sector)
{
	for (int i = 0; i < 4; i++) {
		uint8_t type = sector[GPT_MBR_PART_OFF + i * 16 + 4];

		if (type != 0 && type != GPT_TYPE_PROTECTIVE)
			return true;
	}
	return false;
}

static void
gpt_fill_header(gpt_header_t *h, uint64_t my_lba, uint64_t alt_lba,
    uint64_t entries_lba, uint64_t total, const struct uuid *disk_uuid,
    uint32_t entries_crc)
{
	memset(h, 0, sizeof(*h));
	memcpy(h->signature, GPT_SIGNATURE, sizeof(h->signature));
	h->revision = htole32(0x00010000);
	h->header_size = htole32(sizeof(*h));
	h->my_lba = htole64(my_lba);
	h->alternate_lba = htole64(alt_lba);
	h->first_usable_lba = htole64(GPT_ENTRY_SECTORS + 2);
	h->last_usable_lba = htole64(total - (GPT_ENTRY_SECTORS + 2));
	uuid_put_le(h->disk_guid, disk_uuid);
	h->entries_lba = htole64(entries_lba);
	h->entry_count = htole32(GPT_ENTRY_COUNT);
	h->entry_size = htole32(GPT_ENTRY_SIZE);
	h->entries_crc = htole32(entries_crc);
	h->header_crc = 0;
	h->header_crc = htole32(gpt_crc32(h, sizeof(*h)));
}

static bool
gpt_header_crc_ok(const uint8_t *hsec, uint32_t hsize)
{
	uint8_t copy[GPT_SECTOR_SIZE];
	uint32_t stored;

	memcpy(copy, hsec, hsize);
	memcpy(&stored, copy + 16, sizeof(stored));
	memset(copy + 16, 0, sizeof(stored));
	return le32toh(stored) == gpt_crc32(copy, hsize);
}

static int
gpt_find_apfs(int fd, const uint8_t *hsec, uint64_t total,
    off_t *offsetp, uint64_t *sizep)
{
	uint8_t copy[GPT_SECTOR_SIZE], entries[GPT_ENTRIES_BYTES];
	gpt_header_t *h = (gpt_header_t *)copy;
	uint32_t count, esize, hsize;

	memcpy(copy, hsec, sizeof(copy));
	hsize = le32toh(h->header_size);
	if (hsize < sizeof(*h) || hsize > GPT_SECTOR_SIZE) {
		warnx("invalid GPT header size");
		return -1;
	}
	if (!gpt_header_crc_ok(copy, hsize)) {
		warnx("corrupt GPT header; refusing to modify the partition table");
		return -1;
	}
	count = le32toh(h->entry_count);
	esize = le32toh(h->entry_size);
	if (esize != GPT_ENTRY_SIZE || count == 0 || count > GPT_ENTRY_COUNT) {
		warnx("unsupported GPT entry layout");
		return -1;
	}
	if (read_bytes(fd, (off_t)(le64toh(h->entries_lba) * GPT_SECTOR_SIZE),
	    entries, count * esize) == -1) {
		warn("cannot read GPT entries");
		return -1;
	}
	if (gpt_crc32(entries, count * esize) != le32toh(h->entries_crc)) {
		warnx("corrupt GPT entries; refusing to modify the partition table");
		return -1;
	}
	for (uint32_t i = 0; i < count; i++) {
		gpt_entry_t *e = (gpt_entry_t *)(entries + i * esize);
		uint64_t first, last;

		if (memcmp(e->type_guid, gpt_apfs_type_guid,
		    sizeof(e->type_guid)) != 0)
			continue;
		first = le64toh(e->first_lba);
		last = le64toh(e->last_lba);
		if (last < first || last >= total ||
		    (first * GPT_SECTOR_SIZE) % APFS_BLOCK_SIZE != 0 ||
		    ((last - first + 1) * GPT_SECTOR_SIZE) % APFS_BLOCK_SIZE != 0) {
			warnx("APFS partition is misaligned or out of range");
			return -1;
		}
		*offsetp = (off_t)(first * GPT_SECTOR_SIZE);
		*sizep = (last - first + 1) * GPT_SECTOR_SIZE;
		return 0;
	}
	warnx("existing GPT has no APFS partition; refusing to modify the "
	    "partition table");
	return -1;
}

static int
gpt_create(int fd, uint64_t total, off_t *offsetp, uint64_t *sizep)
{
	uint8_t mbr[GPT_SECTOR_SIZE], primary[GPT_SECTOR_SIZE];
	uint8_t backup[GPT_SECTOR_SIZE], entries[GPT_ENTRIES_BYTES];
	gpt_header_t h;
	gpt_entry_t *e = (gpt_entry_t *)entries;
	struct uuid disk_uuid, part_uuid;
	uint64_t first = GPT_FIRST_LBA;
	uint64_t last_usable = total - (GPT_ENTRY_SECTORS + 2);
	uint64_t part_sectors, last, entries_crc;
	const char *name = "APFS";

	part_sectors = (last_usable - first + 1) & ~(uint64_t)7;
	last = first + part_sectors - 1;
	if (part_sectors / (APFS_BLOCK_SIZE / GPT_SECTOR_SIZE) < APFS_MIN_BLOCKS) {
		warnx("device is too small for an APFS partition");
		return -1;
	}
	if (uuidgen(&disk_uuid, 1) == -1 || uuidgen(&part_uuid, 1) == -1) {
		warn("uuidgen");
		return -1;
	}

	memset(entries, 0, sizeof(entries));
	memcpy(e->type_guid, gpt_apfs_type_guid, sizeof(e->type_guid));
	uuid_put_le(e->unique_guid, &part_uuid);
	e->first_lba = htole64(first);
	e->last_lba = htole64(last);
	for (size_t i = 0; name[i] != '\0'; i++)
		e->name[i] = htole16((uint16_t)name[i]);
	entries_crc = gpt_crc32(entries, sizeof(entries));

	gpt_make_mbr(mbr, total);
	gpt_fill_header(&h, 1, total - 1, 2, total, &disk_uuid,
	    (uint32_t)entries_crc);
	memset(primary, 0, sizeof(primary));
	memcpy(primary, &h, sizeof(h));
	gpt_fill_header(&h, total - 1, 1, total - (GPT_ENTRY_SECTORS + 1), total,
	    &disk_uuid, (uint32_t)entries_crc);
	memset(backup, 0, sizeof(backup));
	memcpy(backup, &h, sizeof(h));

	if (write_bytes(fd, 2 * GPT_SECTOR_SIZE, entries, sizeof(entries)) == -1 ||
	    write_bytes(fd, (off_t)((total - (GPT_ENTRY_SECTORS + 1)) *
	    GPT_SECTOR_SIZE), entries, sizeof(entries)) == -1 ||
	    write_bytes(fd, GPT_SECTOR_SIZE, primary, sizeof(primary)) == -1 ||
	    write_bytes(fd, (off_t)((total - 1) * GPT_SECTOR_SIZE), backup,
	    sizeof(backup)) == -1 ||
	    write_bytes(fd, 0, mbr, sizeof(mbr)) == -1 || fsync(fd) == -1) {
		warn("cannot write GPT");
		return -1;
	}

	printf("Created GPT with APFS partition at sector %llu (%llu sectors)\n",
	    (unsigned long long)first, (unsigned long long)part_sectors);
	*offsetp = (off_t)(first * GPT_SECTOR_SIZE);
	*sizep = part_sectors * GPT_SECTOR_SIZE;
	return 0;
}

static int
gpt_apfs_partition(int fd, uint64_t media_size, off_t *offsetp,
    uint64_t *sizep)
{
	uint8_t mbr[GPT_SECTOR_SIZE], hdr[GPT_SECTOR_SIZE];
	uint64_t total = media_size / GPT_SECTOR_SIZE;

	if (total < GPT_FIRST_LBA + GPT_ENTRY_SECTORS + 2 +
	    APFS_MIN_BLOCKS * (APFS_BLOCK_SIZE / GPT_SECTOR_SIZE)) {
		warnx("device is too small for a GPT and an APFS partition");
		return -1;
	}
	if (read_bytes(fd, 0, mbr, sizeof(mbr)) == -1 ||
	    read_bytes(fd, GPT_SECTOR_SIZE, hdr, sizeof(hdr)) == -1) {
		warn("cannot read partition table");
		return -1;
	}
	if (memcmp(hdr, GPT_SIGNATURE, sizeof(((gpt_header_t *)0)->signature)) == 0)
		return gpt_find_apfs(fd, hdr, total, offsetp, sizep);
	if (mbr[GPT_MBR_SIG_OFF] == 0x55 && mbr[GPT_MBR_SIG_OFF + 1] == 0xaa &&
	    gpt_mbr_has_partitions(mbr)) {
		warnx("device has an MBR partition table; refusing to overwrite it");
		return -1;
	}
	return gpt_create(fd, total, offsetp, sizep);
}

static int
gpt_retype_copy(int fd, uint64_t hdr_lba, uint64_t first_lba, bool commit)
{
	uint8_t hsec[GPT_SECTOR_SIZE], entries[GPT_ENTRIES_BYTES];
	gpt_header_t *h = (gpt_header_t *)hsec;
	uint32_t count, esize, hsize;
	bool found = false;

	if (read_bytes(fd, (off_t)(hdr_lba * GPT_SECTOR_SIZE), hsec,
	    sizeof(hsec)) == -1) {
		warn("cannot read GPT header at LBA %llu",
		    (unsigned long long)hdr_lba);
		return -1;
	}
	if (memcmp(hsec, GPT_SIGNATURE, sizeof(h->signature)) != 0) {
		warnx("no GPT header at LBA %llu",
		    (unsigned long long)hdr_lba);
		return -1;
	}
	hsize = le32toh(h->header_size);
	if (hsize < sizeof(*h) || hsize > GPT_SECTOR_SIZE ||
	    !gpt_header_crc_ok(hsec, hsize)) {
		warnx("corrupt GPT header at LBA %llu; refusing to modify the "
		    "partition table", (unsigned long long)hdr_lba);
		return -1;
	}
	count = le32toh(h->entry_count);
	esize = le32toh(h->entry_size);
	if (esize != GPT_ENTRY_SIZE || count == 0 || count > GPT_ENTRY_COUNT) {
		warnx("unsupported GPT entry layout");
		return -1;
	}
	if (read_bytes(fd, (off_t)(le64toh(h->entries_lba) * GPT_SECTOR_SIZE),
	    entries, count * esize) == -1) {
		warn("cannot read GPT entries");
		return -1;
	}
	if (gpt_crc32(entries, count * esize) != le32toh(h->entries_crc)) {
		warnx("corrupt GPT entries; refusing to modify the partition "
		    "table");
		return -1;
	}
	for (uint32_t i = 0; i < count; i++) {
		gpt_entry_t *e = (gpt_entry_t *)(entries + i * esize);

		if (le64toh(e->first_lba) != first_lba)
			continue;
		memcpy(e->type_guid, gpt_apfs_type_guid, sizeof(e->type_guid));
		found = true;
		break;
	}
	if (!found) {
		warnx("no GPT partition starts at LBA %llu; refusing to modify "
		    "the partition table", (unsigned long long)first_lba);
		return -1;
	}
	if (!commit)
		return 0;
	h->entries_crc = htole32(gpt_crc32(entries, count * esize));
	h->header_crc = 0;
	h->header_crc = htole32(gpt_crc32(hsec, hsize));
	if (write_bytes(fd, (off_t)(le64toh(h->entries_lba) * GPT_SECTOR_SIZE),
	    entries, count * esize) == -1 ||
	    write_bytes(fd, (off_t)(hdr_lba * GPT_SECTOR_SIZE), hsec,
	    sizeof(hsec)) == -1) {
		warn("cannot write GPT");
		return -1;
	}
	return 0;
}

static int
get_media_size(int fd, const struct stat *st, uint64_t *sizep)
{
	off_t media_size;

	if (S_ISREG(st->st_mode)) {
		if (st->st_size < 0)
			return -1;
		*sizep = (uint64_t)st->st_size;
		return 0;
	}
	if (!S_ISBLK(st->st_mode) && !S_ISCHR(st->st_mode)) {
		errno = ENODEV;
		return -1;
	}
	if (ioctl(fd, DIOCGMEDIASIZE, &media_size) == -1)
		return -1;
	if (media_size <= 0) {
		errno = EINVAL;
		return -1;
	}
	*sizep = (uint64_t)media_size;
	return 0;
}

struct kv {
	const void	*key;
	uint16_t	klen;
	const void	*val;
	uint16_t	vlen;
};

/* Where everything of a freshly formatted container goes. */
struct layout {
	uint64_t	block_count;
	uint64_t	chunk_count;
	uint64_t	cib_count;
	uint32_t	desc_blocks;
	uint32_t	data_blocks;
	uint32_t	fq_main_limit;
	uint64_t	desc_base;
	uint64_t	data_base;
	uint64_t	ipbm_base;
	uint64_t	ip_base;
	uint64_t	ip_count;
	uint64_t	main_start;
	uint64_t	omap_paddr;
	uint64_t	omap_tree_paddr;
	uint64_t	vsb_paddr;
	uint64_t	vomap_paddr;
	uint64_t	vomap_tree_paddr;
	uint64_t	fs_tree_paddr;
	uint64_t	extref_paddr;
	uint64_t	snapmeta_paddr;
	uint64_t	next_free;
	uint64_t	bitmap_paddr;
};

static void
obj_init(void *block, uint64_t oid, uint32_t type, uint32_t subtype)
{
	obj_phys_t *o = block;

	o->oid = htole64(oid);
	o->xid = htole64(APFS_XID);
	o->type = htole32(type);
	o->subtype = htole32(subtype);
}

/* Set by -s: the volume is case-sensitive and names are not case-folded. */
static bool case_sensitive;

/*
 * The name hash of a directory record: CRC-32C over the code points as
 * 32-bit little-endian words, low 22 bits. A case-insensitive volume
 * lower-cases the name first; a case-sensitive one hashes it as it is (the
 * stored hashes of a macOS case-sensitive volume match this). Only ASCII
 * names are needed here; the names are constants.
 */
static uint32_t
drec_name_hash(const char *name)
{
	uint32_t crc = 0xffffffffU;

	for (; *name != '\0'; name++) {
		uint32_t cp = (uint8_t)*name;

		if (!case_sensitive && cp >= 'A' && cp <= 'Z')
			cp += 'a' - 'A';
		for (size_t i = 0; i < sizeof(cp); i++) {
			crc ^= (cp >> (i * 8)) & 0xff;
			for (unsigned int bit = 0; bit < 8; bit++)
				crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1));
		}
	}
	return crc & 0x003fffffU;
}

/*
 * Build a B-tree root node that is also a leaf. Keys are packed from the
 * start of the key area, values from the end of the node (before the
 * btree_info_t). The free space and the two free lists are filled in as
 * macOS writes them.
 */
static void
build_node(uint8_t *block, uint64_t oid, uint32_t type, uint32_t subtype,
    uint16_t node_flags, const struct kv *kv, uint32_t n, uint32_t info_flags,
    uint32_t fixed_key, uint32_t fixed_val)
{
	btree_node_phys_t *node = (btree_node_phys_t *)block;
	btree_info_t *info;
	const bool fixed = (node_flags & BTNODE_FIXED_KV_SIZE) != 0;
	const size_t toc_size = fixed ? sizeof(btree_toc_fixed_entry_t) :
	    sizeof(btree_toc_entry_t);
	const size_t data_end = APFS_BLOCK_SIZE - sizeof(*info);
	size_t table_len = (size_t)n * toc_size;
	size_t key_area, keys_len = 0, vals_len = 0;
	size_t longest_key = 0, longest_val = 0;

	/*
	 * macOS reserves the table of contents for a full node, and fsck_apfs
	 * rejects a smaller one ("invalid btn_table_space"). Fixed-size
	 * records: (node size - 56) / (key + value + 4) entries, 448 bytes
	 * for the object map and 576 for a free queue. Variable-size
	 * records: eight entries.
	 */
	if (fixed)
		table_len = ((APFS_BLOCK_SIZE - sizeof(*node)) /
		    (fixed_key + fixed_val + toc_size)) * toc_size;
	else if (table_len < APFS_TOC_MIN)
		table_len = APFS_TOC_MIN;
	key_area = sizeof(*node) + table_len;

	memset(block, 0, APFS_BLOCK_SIZE);
	obj_init(block, oid, type, subtype);
	node->flags = htole16(node_flags);
	node->level = htole16(0);
	node->nkeys = htole32(n);
	node->table_space_off = htole16(0);
	node->table_space_len = htole16((uint16_t)table_len);

	for (uint32_t i = 0; i < n; i++) {
		size_t klen = kv[i].klen, vlen = kv[i].vlen;
		size_t voff = vals_len + vlen;

		if (key_area + keys_len + klen + voff > data_end)
			errx(EXIT_FAILURE, "initial B-tree node does not fit");
		if (fixed && (klen != fixed_key || vlen != fixed_val))
			errx(EXIT_FAILURE, "bad fixed-size B-tree record");
		if (fixed) {
			btree_toc_fixed_entry_t *t = (btree_toc_fixed_entry_t *)
			    (block + sizeof(*node) + i * toc_size);

			t->key_off = htole16((uint16_t)keys_len);
			t->val_off = htole16((uint16_t)voff);
		} else {
			btree_toc_entry_t *t = (btree_toc_entry_t *)
			    (block + sizeof(*node) + i * toc_size);

			t->key_off = htole16((uint16_t)keys_len);
			t->key_len = htole16((uint16_t)klen);
			t->val_off = htole16((uint16_t)voff);
			t->val_len = htole16((uint16_t)vlen);
		}
		memcpy(block + key_area + keys_len, kv[i].key, klen);
		memcpy(block + data_end - voff, kv[i].val, vlen);
		keys_len += klen;
		vals_len += vlen;
		if (klen > longest_key)
			longest_key = klen;
		if (vlen > longest_val)
			longest_val = vlen;
	}

	node->free_space_off = htole16((uint16_t)keys_len);
	node->free_space_len = htole16((uint16_t)(data_end - vals_len -
	    key_area - keys_len));
	node->key_free_list_off = htole16(BTOFF_INVALID);
	node->key_free_list_len = htole16(0);
	node->val_free_list_off = htole16(BTOFF_INVALID);
	node->val_free_list_len = htole16(0);

	info = (btree_info_t *)(block + data_end);
	info->flags = htole32(info_flags);
	info->node_size = htole32(APFS_BLOCK_SIZE);
	info->key_size = htole32(fixed ? fixed_key : 0);
	info->val_size = htole32(fixed ? fixed_val : 0);
	info->longest_key = htole32(fixed ? fixed_key : (uint32_t)longest_key);
	info->longest_val = htole32(fixed ? fixed_val : (uint32_t)longest_val);
	info->key_count = htole64(n);
	info->node_count = htole64(1);
	apfs_set_checksum(block);
}

/*
 * Choose the size of the checkpoint rings and place the areas of the
 * container, in the order macOS uses: block 0, the checkpoint descriptor
 * ring, the checkpoint data ring, the internal-pool bitmap ring, the
 * internal pool and then the main area.
 */
static int
compute_layout(uint64_t block_count, struct layout *l)
{
	uint64_t chunk0_blocks;

	memset(l, 0, sizeof(*l));
	l->block_count = block_count;
	l->chunk_count = block_count / APFS_BLOCKS_PER_CHUNK +
	    (block_count % APFS_BLOCKS_PER_CHUNK != 0);
	l->cib_count = l->chunk_count / APFS_CHUNKS_PER_CIB +
	    (l->chunk_count % APFS_CHUNKS_PER_CIB != 0);
	if (l->cib_count > APFS_MAX_CIBS) {
		warnx("target is too large for this formatter's Space Manager");
		return -1;
	}

	if (block_count < 32768)
		l->desc_blocks = 8;
	else if (block_count < 1048576)
		l->desc_blocks = 24;
	else
		l->desc_blocks = 100;
	l->data_blocks = (uint32_t)MIN(MAX(block_count / 256, (uint64_t)32),
	    (uint64_t)16384);

	/*
	 * sfq_tree_node_limit of the main free queue. macOS scales it with
	 * the container and caps it at 512: 15 at 2 chunks (64086 blocks),
	 * 213 at 15 chunks (482806 blocks), 512 at 116 chunks. The line is
	 * fitted to those two small sizes, not derived; the kernel check
	 * that rejected a fixed 512 on the 15 chunk container is not
	 * documented.
	 */
	if (l->chunk_count <= 2)
		l->fq_main_limit = 15;
	else
		l->fq_main_limit = (uint32_t)MIN(
		    15 + ((l->chunk_count - 2) * 198 + 6) / 13,
		    (uint64_t)512);

	l->desc_base = APFS_DESC_BASE;
	l->data_base = l->desc_base + l->desc_blocks;
	l->ipbm_base = l->data_base + l->data_blocks;
	l->ip_base = l->ipbm_base + APFS_IP_BM_SLOTS;
	/* Three generations of the bitmaps and chunk-info blocks. */
	l->ip_count = 3 * (l->chunk_count + l->cib_count);
	l->main_start = l->ip_base + l->ip_count;

	/* The chunk-info blocks and the only bitmap live in the pool. */
	l->bitmap_paddr = l->ip_base + l->cib_count;

	l->omap_paddr = l->main_start;
	l->omap_tree_paddr = l->omap_paddr + 1;
	l->vsb_paddr = l->omap_tree_paddr + 1;
	l->vomap_paddr = l->vsb_paddr + 1;
	l->vomap_tree_paddr = l->vomap_paddr + 1;
	l->fs_tree_paddr = l->vomap_tree_paddr + 1;
	l->extref_paddr = l->fs_tree_paddr + 1;
	l->snapmeta_paddr = l->extref_paddr + 1;
	l->next_free = l->snapmeta_paddr + 1;

	chunk0_blocks = MIN(block_count, (uint64_t)APFS_BLOCKS_PER_CHUNK);
	if (l->next_free >= chunk0_blocks) {
		warnx("target is too small for initial APFS metadata");
		return -1;
	}
	return 0;
}

/* Build the value of an inode record: the inode, plus a name field. */
static size_t
build_inode_val(uint8_t *out, uint64_t parent_id, uint64_t private_id,
    uint64_t now, uint16_t mode, const char *name)
{
	j_inode_val_t inode;
	size_t name_len = strlen(name) + 1;
	size_t padded = roundup(name_len, 8);
	size_t len = sizeof(inode);

	memset(&inode, 0, sizeof(inode));
	inode.parent_id = htole64(parent_id);
	inode.private_id = htole64(private_id);
	inode.create_time = htole64(now);
	inode.mod_time = htole64(now);
	inode.change_time = htole64(now);
	inode.access_time = htole64(now);
	inode.internal_flags = htole64(APFS_INODE_NO_RSRC_FORK);
	inode.write_generation_counter = htole32(1);
	inode.mode = htole16(mode);
	memset(out, 0, sizeof(inode) + 8 + padded);
	memcpy(out, &inode, sizeof(inode));
	put16(out, len, 1);			/* xf_num_exts */
	put16(out, len + 2, (uint16_t)padded);	/* xf_used_data */
	out[len + 4] = APFS_INO_EXT_TYPE_NAME;
	out[len + 5] = APFS_XF_SYSTEM_FIELD;
	put16(out, len + 6, (uint16_t)name_len);
	memcpy(out + len + 8, name, name_len);
	return len + 8 + padded;
}

/* Build the key of a directory record; returns the key length. */
static size_t
build_drec_key(uint8_t *out, uint64_t parent_id, const char *name)
{
	size_t name_len = strlen(name) + 1;

	put64(out, 0, APFS_KEY(parent_id, APFS_TYPE_DIR_REC));
	put32(out, 8, (drec_name_hash(name) << 10) | (uint32_t)name_len);
	memcpy(out + 12, name, name_len);
	return 12 + name_len;
}

static void
build_drec_val(uint8_t *out, uint64_t file_id, uint64_t now)
{
	memset(out, 0, APFS_DREC_VAL_LEN);
	put64(out, 0, file_id);
	put64(out, 8, now);
	put16(out, 16, APFS_DT_DIR);
}

static int
format_apfs(int fd, uint64_t block_count, const char *volname)
{
	uint8_t block[APFS_BLOCK_SIZE], bitmap[APFS_BLOCK_SIZE];
	struct uuid container_uuid, volume_uuid;
	struct layout l;
	nx_superblock_t *nx;
	apfs_superblock_t *vsb;
	spaceman_phys_t *sm;
	chunk_info_block_phys_t *cib;
	checkpoint_map_phys_t *cpm;
	omap_phys_t *omap;
	uint64_t now = now_ns();
	uint64_t sm_free;
	size_t name_len = strlen(volname);
	uint32_t max_fs;

	if (name_len == 0 || name_len >= APFS_VOLNAME_LEN) {
		warnx("volume name must contain 1 to %d bytes",
		    APFS_VOLNAME_LEN - 1);
		return -1;
	}
	if (block_count < APFS_MIN_BLOCKS) {
		warnx("target is too small: need at least %u APFS blocks",
		    APFS_MIN_BLOCKS);
		return -1;
	}
	if (block_count > INT64_MAX / APFS_BLOCK_SIZE) {
		warnx("target is too large");
		return -1;
	}
	if (compute_layout(block_count, &l) == -1)
		return -1;
	if (uuidgen(&container_uuid, 1) == -1 ||
	    uuidgen(&volume_uuid, 1) == -1) {
		warn("uuidgen");
		return -1;
	}

	/* Invalidate the old container superblock before changing anything. */
	memset(block, 0, sizeof(block));
	if (write_block(fd, 0, block) == -1 || fsync(fd) == -1) {
		warn("cannot invalidate old container superblock");
		return -1;
	}

	/*
	 * An older container may have left valid superblocks in the
	 * descriptor ring, and a reader would pick the one with the highest
	 * XID. Clear the whole ring.
	 */
	for (uint64_t i = 0; i < l.desc_blocks; i++) {
		if (write_block(fd, l.desc_base + i, block) == -1) {
			warn("cannot clear checkpoint descriptor block %llu",
			    (unsigned long long)(l.desc_base + i));
			return -1;
		}
	}

	/* Checkpoint data ring: the four ephemeral objects of checkpoint 1. */

	/* Space manager. */
	memset(block, 0, sizeof(block));
	sm = (spaceman_phys_t *)block;
	obj_init(sm, APFS_OID_SPACEMAN, OBJ_SPACEMAN | OBJ_EPHEMERAL, 0);
	sm->block_size = htole32(APFS_BLOCK_SIZE);
	sm->blocks_per_chunk = htole32(APFS_BLOCKS_PER_CHUNK);
	sm->chunks_per_cib = htole32(APFS_CHUNKS_PER_CIB);
	sm->cibs_per_cab = htole32(APFS_CIBS_PER_CAB);
	sm_free = block_count - l.next_free;
	sm->dev[0].block_count = htole64(block_count);
	sm->dev[0].chunk_count = htole64(l.chunk_count);
	sm->dev[0].cib_count = htole32((uint32_t)l.cib_count);
	sm->dev[0].free_count = htole64(sm_free);
	sm->dev[0].addr_offset = htole32(APFS_SM_ADDR_OFF);
	sm->dev[1].addr_offset = htole32((uint32_t)(APFS_SM_ADDR_OFF +
	    l.cib_count * sizeof(uint64_t)));
	sm->flags = htole32(APFS_SM_FLAG_VERSIONED);
	sm->ip_bm_tx_multiplier = htole32(APFS_IP_BM_SLOTS);
	sm->ip_block_count = htole64(l.ip_count);
	sm->ip_bm_size_in_blocks = htole32(1);
	sm->ip_bm_block_count = htole32(APFS_IP_BM_SLOTS);
	sm->ip_bm_base = (int64_t)htole64(l.ipbm_base);
	sm->ip_base = (int64_t)htole64(l.ip_base);
	/* Free queue 0 is the pool queue, free queue 1 the main queue. */
	put64(block, offsetof(spaceman_phys_t, free_queues) + 8,
	    APFS_OID_FQ_IP);
	put16(block, offsetof(spaceman_phys_t, free_queues) + 24, 1);
	put64(block, offsetof(spaceman_phys_t, free_queues) + 40 + 8,
	    APFS_OID_FQ_MAIN);
	put16(block, offsetof(spaceman_phys_t, free_queues) + 40 + 24,
	    (uint16_t)l.fq_main_limit);
	sm->ip_bm_free_head = htole16(1);
	sm->ip_bm_free_tail = htole16(APFS_IP_BM_SLOTS - 1);
	sm->ip_bm_xid_offset = htole32(APFS_SM_RING_XID_OFF);
	sm->ip_bitmap_offset = htole32(APFS_SM_RING_XID_OFF + 8);
	sm->ip_bm_free_next_offset = htole32(APFS_SM_RING_XID_OFF + 16);
	sm->version = htole32(1);
	sm->struct_size = htole32(APFS_SM_RING_XID_OFF);
	put64(block, APFS_SM_RING_XID_OFF, APFS_XID);	/* ring XID */
	put64(block, APFS_SM_RING_XID_OFF + 8, 0);	/* current slot */
	for (uint32_t s = 1; s < APFS_IP_BM_SLOTS - 1; s++)
		put16(block, APFS_SM_RING_XID_OFF + 16 + 2 * s, s + 1);
	put16(block, APFS_SM_RING_XID_OFF + 16, APFS_IP_SLOT_NONE);
	put16(block, APFS_SM_RING_XID_OFF + 16 + 2 * (APFS_IP_BM_SLOTS - 1),
	    APFS_IP_SLOT_NONE);
	for (uint64_t i = 0; i < l.cib_count; i++)
		put64(block, APFS_SM_ADDR_OFF + i * sizeof(uint64_t),
		    l.ip_base + i);
	apfs_set_checksum(block);
	if (write_block(fd, l.data_base + 0, block) == -1) {
		warn("cannot write Space Manager");
		return -1;
	}

	/* Reaper. */
	memset(block, 0, sizeof(block));
	obj_init(block, APFS_OID_REAPER, OBJ_REAPER | OBJ_EPHEMERAL, 0);
	put64(block, 32, 1);				/* nr_next_reap_id */
	put32(block, 64, APFS_NR_BHM_FLAG);		/* nr_flags */
	put32(block, 108, APFS_BLOCK_SIZE - 112);	/* state buffer size */
	apfs_set_checksum(block);
	if (write_block(fd, l.data_base + 1, block) == -1) {
		warn("cannot write reaper");
		return -1;
	}

	/* The two (empty) free-queue trees. */
	for (int q = 0; q < 2; q++) {
		build_node(block, q == 0 ? APFS_OID_FQ_IP : APFS_OID_FQ_MAIN,
		    OBJ_BTREE | OBJ_EPHEMERAL, OBJ_SPACEMAN_FQ,
		    BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE, NULL, 0,
		    BTREE_SEQUENTIAL_INSERT | BTREE_ALLOW_GHOSTS |
		    BTREE_EPHEMERAL, 16, 8);
		if (write_block(fd, l.data_base + 2 + q, block) == -1) {
			warn("cannot write free queue tree");
			return -1;
		}
	}

	/* Internal pool: the chunk-info blocks and the bitmap of chunk 0. */
	for (uint64_t i = 0; i < l.cib_count; i++) {
		uint64_t first_chunk = i * APFS_CHUNKS_PER_CIB;
		uint32_t count = (uint32_t)MIN((uint64_t)APFS_CHUNKS_PER_CIB,
		    l.chunk_count - first_chunk);
		uint64_t cib_paddr = l.ip_base + i;

		memset(block, 0, sizeof(block));
		cib = (chunk_info_block_phys_t *)block;
		obj_init(cib, cib_paddr, OBJ_SPACEMAN_CIB | OBJ_PHYSICAL, 0);
		cib->index = htole32((uint32_t)i);
		cib->chunk_info_count = htole32(count);
		for (uint32_t j = 0; j < count; j++) {
			uint64_t chunk_index = first_chunk + j;
			uint64_t chunk_start = chunk_index * APFS_BLOCKS_PER_CHUNK;
			uint32_t chunk_blocks = (uint32_t)MIN(
			    block_count - chunk_start,
			    (uint64_t)APFS_BLOCKS_PER_CHUNK);
			chunk_info_phys_t *ci = &cib->chunk_info[j];

			ci->xid = htole64(APFS_XID);
			ci->addr = htole64(chunk_start);
			ci->block_count = htole32(chunk_blocks);
			if (chunk_index == 0) {
				ci->free_count = htole32(chunk_blocks -
				    (uint32_t)l.next_free);
				ci->bitmap_addr = (int64_t)htole64(l.bitmap_paddr);
			} else {
				/* An all-free chunk has no bitmap. */
				ci->free_count = htole32(chunk_blocks);
				ci->bitmap_addr = 0;
			}
		}
		apfs_set_checksum(block);
		if (write_block(fd, cib_paddr, block) == -1) {
			warn("cannot write Space Manager CIB %llu",
			    (unsigned long long)i);
			return -1;
		}
	}
	memset(bitmap, 0, sizeof(bitmap));
	for (uint64_t i = 0; i < l.next_free; i++)
		bitmap[i >> 3] |= (uint8_t)(1U << (i & 7));
	if (write_block(fd, l.bitmap_paddr, bitmap) == -1) {
		warn("cannot write Space Manager bitmap");
		return -1;
	}

	/*
	 * Pool bitmap ring: every copy marks the blocks used above. The
	 * allocator needs the current copy and the tail copy to be valid.
	 */
	memset(bitmap, 0, sizeof(bitmap));
	for (uint64_t i = 0; i < l.cib_count + 1; i++)
		bitmap[i >> 3] |= (uint8_t)(1U << (i & 7));
	for (uint64_t s = 0; s < APFS_IP_BM_SLOTS; s++) {
		if (write_block(fd, l.ipbm_base + s, bitmap) == -1) {
			warn("cannot write pool bitmap copy %llu",
			    (unsigned long long)s);
			return -1;
		}
	}

	/* Container object map (manually managed) and its tree. */
	memset(block, 0, sizeof(block));
	omap = (omap_phys_t *)block;
	obj_init(omap, l.omap_paddr, OBJ_OMAP | OBJ_PHYSICAL, 0);
	omap->flags = htole32(APFS_OMAP_MANUALLY_MANAGED);
	omap->tree_type = htole32(OBJ_BTREE | OBJ_PHYSICAL);
	omap->snapshot_tree_type = htole32(OBJ_BTREE | OBJ_PHYSICAL);
	omap->tree_oid = htole64(l.omap_tree_paddr);
	apfs_set_checksum(block);
	if (write_block(fd, l.omap_paddr, block) == -1) {
		warn("cannot write container OMap");
		return -1;
	}
	{
		omap_key_t key = { .oid = htole64(APFS_OID_VOLUME),
		    .xid = htole64(APFS_XID) };
		omap_val_t val = { .flags = htole32(0),
		    .size = htole32(APFS_BLOCK_SIZE),
		    .paddr = (int64_t)htole64(l.vsb_paddr) };
		struct kv kv = { &key, sizeof(key), &val, sizeof(val) };

		build_node(block, l.omap_tree_paddr, OBJ_BTREE | OBJ_PHYSICAL,
		    OBJ_OMAP, BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE,
		    &kv, 1, BTREE_PHYSICAL | BTREE_SEQUENTIAL_INSERT, 16, 16);
	}
	if (write_block(fd, l.omap_tree_paddr, block) == -1) {
		warn("cannot write container OMap tree");
		return -1;
	}

	/* Volume superblock (a virtual object, found through the OMap). */
	memset(block, 0, sizeof(block));
	vsb = (apfs_superblock_t *)block;
	obj_init(vsb, APFS_OID_VOLUME, OBJ_FS, 0);
	vsb->magic = htole32(APFS_MAGIC);
	vsb->fs_index = htole32(0);
	vsb->features = htole64(APFS_FEATURE_HARDLINK_MAP_RECORDS);
	vsb->incompatible_features = htole64(case_sensitive ?
	    APFS_INCOMPAT_CASE_SENSITIVE_VOLUME : APFS_INCOMPAT_CASE_INSENSITIVE);
	vsb->unmount_time = htole64(now);
	vsb->fs_alloc_count = htole64(APFS_VOL_OWN_BLOCKS);
	put16(block, offsetof(apfs_superblock_t, meta_crypto), 5);
	put32(block, offsetof(apfs_superblock_t, meta_crypto) + 8,
	    APFS_CRYPTO_PERSISTENT_CLASS);
	put32(block, offsetof(apfs_superblock_t, meta_crypto) + 12,
	    APFS_CRYPTO_KEY_OS_VERSION);
	put16(block, offsetof(apfs_superblock_t, meta_crypto) + 16, 1);
	vsb->root_tree_type = htole32(OBJ_BTREE);
	vsb->extentref_tree_type = htole32(OBJ_BTREE | OBJ_PHYSICAL);
	vsb->snap_meta_tree_type = htole32(OBJ_BTREE | OBJ_PHYSICAL);
	vsb->omap_oid = htole64(l.vomap_paddr);
	vsb->root_tree_oid = htole64(APFS_OID_FS_ROOT);
	vsb->extentref_tree_oid = htole64(l.extref_paddr);
	vsb->snap_meta_tree_oid = htole64(l.snapmeta_paddr);
	vsb->next_obj_id = htole64(APFS_MIN_USER_INO);
	vsb->total_blocks_alloced = htole64(APFS_VOL_OWN_BLOCKS);
	uuid_put_be(vsb->vol_uuid, &volume_uuid);
	vsb->last_mod_time = htole64(now);
	vsb->fs_flags = htole64(APFS_FS_UNENCRYPTED);
	memcpy(vsb->formatted_by, APFS_WRITER_ID, sizeof(APFS_WRITER_ID));
	put64(vsb->formatted_by, 32, now);
	put64(vsb->formatted_by, 40, APFS_XID);
	memcpy(vsb->modified_by, vsb->formatted_by, sizeof(vsb->formatted_by));
	memcpy(vsb->volname, volname, name_len);
	put32(block, 960, APFS_MIN_DOC_ID);		/* apfs_next_doc_id */
	put64(block, 984, APFS_MIN_USER_INO);		/* apfs_cloneinfo_id_epoch */
	put64(block, 992, APFS_XID);			/* apfs_cloneinfo_xid */
	put32(block, 1040, OBJ_BTREE | OBJ_PHYSICAL);
	put32(block, 1044, OBJ_BTREE | OBJ_PHYSICAL);
	put64(block, 1056, APFS_XID);
	put32(block, 1068, 2);
	apfs_set_checksum(block);
	if (write_block(fd, l.vsb_paddr, block) == -1) {
		warn("cannot write volume superblock");
		return -1;
	}

	/* Volume object map and its tree. */
	memset(block, 0, sizeof(block));
	omap = (omap_phys_t *)block;
	obj_init(omap, l.vomap_paddr, OBJ_OMAP | OBJ_PHYSICAL, 0);
	omap->flags = htole32(0);
	omap->tree_type = htole32(OBJ_BTREE | OBJ_PHYSICAL);
	omap->snapshot_tree_type = htole32(OBJ_BTREE | OBJ_PHYSICAL);
	omap->tree_oid = htole64(l.vomap_tree_paddr);
	apfs_set_checksum(block);
	if (write_block(fd, l.vomap_paddr, block) == -1) {
		warn("cannot write volume OMap");
		return -1;
	}
	{
		omap_key_t key = { .oid = htole64(APFS_OID_FS_ROOT),
		    .xid = htole64(APFS_XID) };
		omap_val_t val = { .flags = htole32(0),
		    .size = htole32(APFS_BLOCK_SIZE),
		    .paddr = (int64_t)htole64(l.fs_tree_paddr) };
		struct kv kv = { &key, sizeof(key), &val, sizeof(val) };

		build_node(block, l.vomap_tree_paddr, OBJ_BTREE | OBJ_PHYSICAL,
		    OBJ_OMAP, BTNODE_ROOT | BTNODE_LEAF | BTNODE_FIXED_KV_SIZE,
		    &kv, 1, BTREE_PHYSICAL | BTREE_SEQUENTIAL_INSERT, 16, 16);
	}
	if (write_block(fd, l.vomap_tree_paddr, block) == -1) {
		warn("cannot write volume OMap tree");
		return -1;
	}

	/*
	 * The root of the file-system tree: the directory records that name
	 * the root directory and the private directory under the pseudo
	 * parent 1, and the two inodes. Records are in key order.
	 */
	{
		uint8_t k0[32], k1[32], k2[8], k3[8];
		uint8_t v0[APFS_DREC_VAL_LEN], v1[APFS_DREC_VAL_LEN];
		uint8_t v2[160], v3[160];
		struct kv kv[4];
		size_t k0len, k1len, v2len, v3len;
		/* The hash orders the two directory records. */
		const char *first = "private-dir", *second = "root";

		if (drec_name_hash(first) << 10 > drec_name_hash(second) << 10) {
			first = "root";
			second = "private-dir";
		}
		k0len = build_drec_key(k0, 1, first);
		k1len = build_drec_key(k1, 1, second);
		build_drec_val(v0, strcmp(first, "root") == 0 ?
		    APFS_ROOT_INO : APFS_PRIVATE_DIR_INO, now);
		build_drec_val(v1, strcmp(second, "root") == 0 ?
		    APFS_ROOT_INO : APFS_PRIVATE_DIR_INO, now);
		put64(k2, 0, APFS_KEY(APFS_ROOT_INO, APFS_TYPE_INODE));
		put64(k3, 0, APFS_KEY(APFS_PRIVATE_DIR_INO, APFS_TYPE_INODE));
		v2len = build_inode_val(v2, 1, APFS_ROOT_INO, now,
		    S_IFDIR | 0775, "root");
		v3len = build_inode_val(v3, 1, APFS_PRIVATE_DIR_INO, now,
		    S_IFDIR | 0644, "private-dir");
		kv[0] = (struct kv){ k0, (uint16_t)k0len, v0, sizeof(v0) };
		kv[1] = (struct kv){ k1, (uint16_t)k1len, v1, sizeof(v1) };
		kv[2] = (struct kv){ k2, sizeof(k2), v2, (uint16_t)v2len };
		kv[3] = (struct kv){ k3, sizeof(k3), v3, (uint16_t)v3len };
		build_node(block, APFS_OID_FS_ROOT, OBJ_BTREE, OBJ_FSTREE,
		    BTNODE_ROOT | BTNODE_LEAF, kv, 4,
		    BTREE_KV_NONALIGNED | BTREE_SEQUENTIAL_INSERT, 0, 0);
	}
	if (write_block(fd, l.fs_tree_paddr, block) == -1) {
		warn("cannot write initial filesystem tree");
		return -1;
	}

	/* Empty extent-reference tree and snapshot metadata tree. */
	build_node(block, l.extref_paddr, OBJ_BTREE | OBJ_PHYSICAL,
	    OBJ_BLOCKREFTREE, BTNODE_ROOT | BTNODE_LEAF, NULL, 0,
	    BTREE_PHYSICAL | BTREE_KV_NONALIGNED | BTREE_SEQUENTIAL_INSERT,
	    0, 0);
	if (write_block(fd, l.extref_paddr, block) == -1) {
		warn("cannot write extent reference tree");
		return -1;
	}
	build_node(block, l.snapmeta_paddr, OBJ_BTREE | OBJ_PHYSICAL,
	    OBJ_SNAPMETATREE, BTNODE_ROOT | BTNODE_LEAF, NULL, 0,
	    BTREE_PHYSICAL | BTREE_KV_NONALIGNED | BTREE_SEQUENTIAL_INSERT,
	    0, 0);
	if (write_block(fd, l.snapmeta_paddr, block) == -1) {
		warn("cannot write snapshot metadata tree");
		return -1;
	}

	/* Checkpoint map: ephemeral objects in data ring order. */
	memset(block, 0, sizeof(block));
	cpm = (checkpoint_map_phys_t *)block;
	obj_init(cpm, l.desc_base, OBJ_CHECKPOINT_MAP | OBJ_PHYSICAL, 0);
	cpm->flags = htole32(CHECKPOINT_MAP_LAST);
	cpm->count = htole32(APFS_CKPT_OBJECTS);
	{
		static const struct {
			uint32_t	type, subtype;
			uint64_t	oid;
		} eph[APFS_CKPT_OBJECTS] = {
			{ OBJ_SPACEMAN | OBJ_EPHEMERAL, 0, APFS_OID_SPACEMAN },
			{ OBJ_REAPER | OBJ_EPHEMERAL, 0, APFS_OID_REAPER },
			{ OBJ_BTREE | OBJ_EPHEMERAL, OBJ_SPACEMAN_FQ,
			    APFS_OID_FQ_IP },
			{ OBJ_BTREE | OBJ_EPHEMERAL, OBJ_SPACEMAN_FQ,
			    APFS_OID_FQ_MAIN },
		};
		checkpoint_mapping_t *m = (checkpoint_mapping_t *)
		    (block + offsetof(checkpoint_map_phys_t, mapping));

		for (uint32_t i = 0; i < APFS_CKPT_OBJECTS; i++) {
			m[i].type = htole32(eph[i].type);
			m[i].subtype = htole32(eph[i].subtype);
			m[i].size = htole32(APFS_BLOCK_SIZE);
			m[i].oid = htole64(eph[i].oid);
			m[i].paddr = (int64_t)htole64(l.data_base + i);
		}
	}
	apfs_set_checksum(block);
	if (write_block(fd, l.desc_base, block) == -1) {
		warn("cannot write checkpoint map");
		return -1;
	}

	/* Container superblock: checkpoint 1, in the second ring block. */
	max_fs = (uint32_t)MIN(MAX((block_count * APFS_BLOCK_SIZE) >> 29,
	    (uint64_t)1), (uint64_t)100);
	memset(block, 0, sizeof(block));
	nx = (nx_superblock_t *)block;
	obj_init(nx, 1, OBJ_CONTAINER_SUPERBLOCK | OBJ_EPHEMERAL, 0);
	nx->magic = htole32(NX_MAGIC);
	nx->block_size = htole32(APFS_BLOCK_SIZE);
	nx->block_count = htole64(block_count);
	nx->incompatible_features = htole64(NX_INCOMPAT_VERSION2);
	uuid_put_be(nx->uuid, &container_uuid);
	nx->next_oid = htole64(APFS_OID_NEXT);
	nx->next_xid = htole64(APFS_NEXT_XID);
	nx->xp_desc_blocks = htole32(l.desc_blocks);
	nx->xp_data_blocks = htole32(l.data_blocks);
	nx->xp_desc_base = (int64_t)htole64(l.desc_base);
	nx->xp_data_base = (int64_t)htole64(l.data_base);
	nx->xp_desc_next = htole32(2);
	nx->xp_data_next = htole32(APFS_CKPT_OBJECTS);
	nx->xp_desc_index = htole32(0);
	nx->xp_desc_len = htole32(2);
	nx->xp_data_index = htole32(0);
	nx->xp_data_len = htole32(APFS_CKPT_OBJECTS);
	nx->spaceman_oid = htole64(APFS_OID_SPACEMAN);
	nx->omap_oid = htole64(l.omap_paddr);
	nx->reaper_oid = htole64(APFS_OID_REAPER);
	nx->max_file_systems = htole32(max_fs);
	nx->fs_oid[0] = htole64(APFS_OID_VOLUME);
	put64(block, APFS_NX_EPHEMERAL_INFO_OFF, APFS_NX_EPH_INFO0);
	apfs_set_checksum(block);
	if (write_block(fd, l.desc_base + 1, block) == -1 ||
	    fsync(fd) == -1) {
		warn("cannot write initial checkpoint");
		return -1;
	}
	if (write_block(fd, 0, block) == -1 || fsync(fd) == -1) {
		warn("cannot activate initial checkpoint");
		return -1;
	}

	return 0;
}

static int
wedge_parent_open(const struct dkwedge_info *dkw, int *fdp,
    uint64_t *sectorsp)
{
	char path[sizeof(dkw->dkw_parent) + 8];
	off_t size;
	int fd;

	snprintf(path, sizeof(path), "/dev/r%sc", dkw->dkw_parent);
	fd = open(path, O_RDWR);
	if (fd == -1) {
		warn("cannot open %s", path);
		return -1;
	}
	if (ioctl(fd, DIOCGMEDIASIZE, &size) == -1 || size < GPT_SECTOR_SIZE) {
		warnx("cannot determine media size of %s", path);
		close(fd);
		return -1;
	}
	*fdp = fd;
	*sectorsp = (uint64_t)size / GPT_SECTOR_SIZE;
	return 0;
}

static int
wedge_parent_retype(int fd, uint64_t sectors, const struct dkwedge_info *dkw,
    bool commit)
{
	uint64_t offset = (uint64_t)dkw->dkw_offset;

	if (gpt_retype_copy(fd, 1, offset, commit) == -1 ||
	    gpt_retype_copy(fd, sectors - 1, offset, commit) == -1)
		return -1;
	return 0;
}

int
main(int argc, char *argv[])
{
	struct stat st;
	struct dkwedge_info dkw;
	uint64_t media_size, part_size, block_count, tail_bytes;
	uint64_t parent_sectors = 0;
	const char *volname = "Untitled";
	bool wedge = false;
	int ch, fd, pfd = -1, rv;

	while ((ch = getopt(argc, argv, "sv:")) != -1) {
		switch (ch) {
		case 's':
			case_sensitive = true;
			break;
		case 'v':
			volname = optarg;
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc != 1)
		usage();

	/* Reject a bad name before anything is written to the device. */
	if (strlen(volname) == 0 || strlen(volname) >= APFS_VOLNAME_LEN)
		errx(EXIT_FAILURE, "volume name must contain 1 to %d bytes",
		    APFS_VOLNAME_LEN - 1);

	fd = open(argv[0], O_RDWR);
	if (fd == -1)
		err(EXIT_FAILURE, "cannot open %s", argv[0]);
	if (fstat(fd, &st) == -1)
		err(EXIT_FAILURE, "cannot stat %s", argv[0]);
	if (get_media_size(fd, &st, &media_size) == -1)
		err(EXIT_FAILURE, "cannot determine media size of %s", argv[0]);
	if ((S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode)) &&
	    ioctl(fd, DIOCGWEDGEINFO, &dkw) == 0)
		wedge = true;
	if (wedge) {
		if (media_size / APFS_BLOCK_SIZE < APFS_MIN_BLOCKS)
			errx(EXIT_FAILURE, "%s is too small for an APFS container",
			    argv[0]);
		if (wedge_parent_open(&dkw, &pfd, &parent_sectors) == -1 ||
		    wedge_parent_retype(pfd, parent_sectors, &dkw, false) == -1)
			errx(EXIT_FAILURE, "cannot prepare an APFS partition on %s",
			    argv[0]);
		part_size = media_size;
	} else if (gpt_apfs_partition(fd, media_size, &apfs_part_offset,
	    &part_size) == -1)
		errx(EXIT_FAILURE, "cannot prepare an APFS partition on %s",
		    argv[0]);
	block_count = part_size / APFS_BLOCK_SIZE;
	tail_bytes = part_size % APFS_BLOCK_SIZE;
	rv = format_apfs(fd, block_count, volname);
	if (rv == 0 && wedge) {
		if (wedge_parent_retype(pfd, parent_sectors, &dkw, true) == -1 ||
		    fsync(pfd) == -1) {
			warn("cannot update the GPT of %s", dkw.dkw_parent);
			rv = -1;
		}
		if (close(pfd) == -1 && rv == 0)
			err(EXIT_FAILURE, "cannot close %s", dkw.dkw_parent);
	}
	if (close(fd) == -1 && rv == 0)
		err(EXIT_FAILURE, "cannot close %s", argv[0]);
	if (rv == 0) {
		printf("Created APFS container with %svolume \"%s\" on %s "
		    "(%llu blocks, %u-byte blocks)\n",
		    case_sensitive ? "case-sensitive " : "", volname, argv[0],
		    (unsigned long long)block_count, APFS_BLOCK_SIZE);
		if (tail_bytes != 0)
			printf("ignoring %llu trailing bytes not used by the "
			    "container\n", (unsigned long long)tail_bytes);
	}
	return rv == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

static void
usage(void)
{
	fprintf(stderr, "usage: %s [-s] [-v volume_name] device\n",
	    getprogname());
	exit(EXIT_FAILURE);
}
