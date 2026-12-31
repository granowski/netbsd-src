/*	$NetBSD$	*/

#ifndef _FS_APFS_APFS_H_
#define _FS_APFS_APFS_H_

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/vnode.h>
#include <sys/uuid.h>
#include <sys/queue.h>
#include <sys/syslog.h>
#include <miscfs/genfs/genfs_node.h>

#ifndef APFS_DEBUG
#define APFS_DEBUG 1
#endif

#if APFS_DEBUG
#define APFS_TRACE(...)	log(LOG_DEBUG, "apfs_trace: " __VA_ARGS__)
#else
#define APFS_TRACE(...)	do { } while (0)
#endif

/* APFS Primitive Types */
typedef int64_t  apfs_paddr_t;
typedef uint64_t oid_t;
typedef uint64_t xid_t;

typedef struct prange {
    apfs_paddr_t pr_start_paddr;
    uint64_t pr_block_count;
} prange_t;

typedef struct apfs_range {
    uint64_t ar_start;
    uint64_t ar_len;
} apfs_range_t;

#define APFS_EXCLUSION_MAX_RANGES 16

typedef struct apfs_exclusion_table {
    apfs_range_t aet_ranges[APFS_EXCLUSION_MAX_RANGES];
    uint32_t     aet_count;
} apfs_exclusion_table_t;

#define MAX_CKSUM_SIZE 8
#define NX_NUM_COUNTERS 32
#define NX_EPH_INFO_COUNT 4
#define APFS_MAX_HIST 8

/*
 * Offset of an 8-byte field after apfs_superblock_t in volume superblocks
 * written by macOS. It holds the XID of macOS's latest commit. The reference
 * does not describe it.
 */
#define APFS_VSB_LAST_XID_OFF 1056
#define APFS_VOLNAME_LEN 256
#define APFS_MODIFIED_NAMELEN 32
#define BTREE_NODE_HASH_SIZE_MAX 64

/* Object Header */
typedef struct obj_phys {
    uint8_t  o_cksum[MAX_CKSUM_SIZE];
    oid_t    o_oid;
    xid_t    o_xid;
    uint32_t o_type;
    uint32_t o_subtype;
} obj_phys_t;

/* Object Types */
#define OBJECT_TYPE_MASK            0x0000ffff
#define OBJECT_TYPE_FLAGS_MASK      0xffff0000

#define OBJ_CONTAINER_SUPERBLOCK    0x00000001
#define OBJ_BTREE                   0x00000002
#define OBJ_BTREE_NODE              0x00000003
#define OBJ_SPACEMAN                0x00000005
#define OBJ_SPACEMAN_CAB            0x00000006
#define OBJ_SPACEMAN_CIB            0x00000007
#define OBJ_SPACEMAN_BITMAP         0x00000008
#define OBJ_OMAP                    0x0000000b
#define OBJ_CHECKPOINT_MAP          0x0000000c
#define OBJ_FS                      0x0000000d
#define OBJ_FSTREE                  0x0000000e
#define OBJECT_TYPE_SPACEMAN_FREE_QUEUE 0x00000009
#define OBJ_STORAGE_MASK            0xc0000000
#define OBJ_EPHEMERAL                0x80000000
#define OBJ_PHYSICAL                 0x40000000

#define CHECKPOINT_MAP_LAST         0x00000001

/* Container Superblock */
#define NX_MAGIC 0x4253584e
#define NX_MAX_FILE_SYSTEMS 100

typedef struct nx_superblock {
    obj_phys_t nx_o;
    uint32_t   nx_magic;
    uint32_t   nx_block_size;
    uint64_t   nx_block_count;
    uint64_t   nx_features;
    uint64_t   nx_readonly_compatible_features;
    uint64_t   nx_incompatible_features;
    struct uuid     nx_uuid;
    oid_t      nx_next_oid;
    xid_t      nx_next_xid;
    uint32_t   nx_xp_desc_blocks;
    uint32_t   nx_xp_data_blocks;
    apfs_paddr_t    nx_xp_desc_base;
    apfs_paddr_t    nx_xp_data_base;
    uint32_t   nx_xp_desc_next;
    uint32_t   nx_xp_data_next;
    uint32_t   nx_xp_desc_index;
    uint32_t   nx_xp_desc_len;
    uint32_t   nx_xp_data_index;
    uint32_t   nx_xp_data_len;
    oid_t      nx_spaceman_oid;
    oid_t      nx_omap_oid;
    oid_t      nx_reaper_oid;
    uint32_t   nx_test_type;
    uint32_t   nx_max_file_systems;
    oid_t      nx_fs_oid[NX_MAX_FILE_SYSTEMS];
    uint64_t   nx_counters[NX_NUM_COUNTERS];
    prange_t   nx_blocked_out_prange;
    oid_t      nx_evict_mapping_tree_oid;
    uint64_t   nx_flags;
    apfs_paddr_t nx_efi_jumpstart;
    struct uuid nx_fusion_uuid;
    prange_t   nx_keylocker;
    uint64_t   nx_ephemeral_info[NX_EPH_INFO_COUNT];
    oid_t      nx_test_oid;
    oid_t      nx_fusion_mt_oid;
    oid_t      nx_fusion_wbc_oid;
    prange_t   nx_fusion_wbc;
    uint64_t   nx_newest_mounted_version;
    prange_t   nx_mkb_locker;
} nx_superblock_t;

/* Volume Superblock */
#define APFS_MAGIC 0x42535041
#define APFS_FS_UNENCRYPTED 0x00000001
#define APFS_FS_ONEKEY 0x00000008
#define APFS_INCOMPAT_CASE_INSENSITIVE 0x00000001
#define APFS_INCOMPAT_NORMALIZATION_INSENSITIVE 0x00000008
#define APFS_INCOMPAT_SEALED_VOLUME 0x00000020
#define APFS_SEAL_BROKEN 0x00000001

#define APFS_HASH_SHA256       0x00000001
#define APFS_HASH_SHA512_256   0x00000002
#define APFS_HASH_SHA384       0x00000003
#define APFS_HASH_SHA512       0x00000004
#define APFS_VOL_ROLE_SYSTEM   0x0001
#define INTEGRITY_META_VERSION_1 1
#define INTEGRITY_META_VERSION_2 2
#define OBJECT_TYPE_INTEGRITY_META 0x0000001e

typedef struct integrity_meta_phys {
    obj_phys_t im_o;
    uint32_t im_version;
    uint32_t im_flags;
    uint32_t im_hash_type;
    uint32_t im_root_hash_offset;
    xid_t im_broken_xid;
    uint64_t im_reserved[9];
} __attribute__((packed)) integrity_meta_phys_t;

typedef struct apfs_crypto_state {
    uint16_t major_version;
    uint16_t minor_version;
    uint32_t cpflags;
    uint32_t persistent_class;
    uint32_t key_os_version;
    uint16_t key_revision;
    uint16_t unused;
} apfs_crypto_state_t;

typedef struct apfs_superblock {
    obj_phys_t apfs_o;
    uint32_t   apfs_magic;
    uint32_t   apfs_fs_index;
    uint64_t   apfs_features;
    uint64_t   apfs_readonly_compatible_features;
    uint64_t   apfs_incompatible_features;
    uint64_t   apfs_unmount_time;
    uint64_t   apfs_fs_reserve_block_count;
    uint64_t   apfs_fs_quota_block_count;
    uint64_t   apfs_fs_alloc_count;
    apfs_crypto_state_t apfs_meta_crypto;
    uint32_t   apfs_root_tree_type;
    uint32_t   apfs_extentref_tree_type;
    uint32_t   apfs_snap_meta_tree_type;
    oid_t      apfs_omap_oid;
    oid_t      apfs_root_tree_oid;
    oid_t      apfs_extentref_tree_oid;
    oid_t      apfs_snap_meta_tree_oid;
    xid_t      apfs_revert_to_xid;
    oid_t      apfs_revert_to_sblock_oid;
    uint64_t   apfs_next_obj_id;
    uint64_t   apfs_num_files;
    uint64_t   apfs_num_directories;
    uint64_t   apfs_num_symlinks;
    uint64_t   apfs_num_other_fsobjects;
    uint64_t   apfs_num_snapshots;
    uint64_t   apfs_total_blocks_alloced;
    uint64_t   apfs_total_blocks_freed;
    struct uuid apfs_vol_uuid;
    uint64_t   apfs_last_mod_time;
    uint64_t   apfs_fs_flags;
    struct apfs_modified_by {
        uint8_t id[APFS_MODIFIED_NAMELEN];
        uint64_t timestamp;
        xid_t last_xid;
    } apfs_formatted_by;
    struct apfs_modified_by apfs_modified_by[APFS_MAX_HIST];
    uint8_t    apfs_volname[APFS_VOLNAME_LEN];
    uint32_t   apfs_next_doc_id;
    uint16_t   apfs_role;
    uint16_t   apfs_reserved;
    xid_t      apfs_root_to_xid;
    oid_t      apfs_er_state_oid;
    uint64_t   apfs_cloneinfo_id_epoch;
    uint64_t   apfs_cloneinfo_xid;
    oid_t      apfs_snap_meta_ext_oid;
    struct uuid apfs_volume_group_id;
    oid_t      apfs_integrity_meta_oid;
    oid_t      apfs_fext_tree_oid;
    uint32_t   apfs_fext_tree_type;
    uint32_t   apfs_reserved_type;
    oid_t      apfs_reserved_oid;
} apfs_superblock_t;

/* Object Map */
typedef struct omap_phys {
    obj_phys_t omap_o;
    uint32_t   omap_flags;
    uint32_t   omap_snap_count;
    uint32_t   omap_tree_type;
    uint32_t   omap_snapshot_tree_type;
    oid_t      omap_tree_oid;
    oid_t      omap_snapshot_tree_oid;
    xid_t      omap_most_recent_snap_xid;
    xid_t      omap_pending_revert_xid;
} omap_phys_t;

typedef struct omap_key {
    oid_t ok_oid;
    xid_t ok_xid;
} omap_key_t;

typedef struct omap_val {
    uint32_t ov_flags;
    uint32_t ov_size;
    apfs_paddr_t  ov_paddr;
} omap_val_t;

#define OMAP_VAL_DELETED       0x00000001
#define OMAP_VAL_SAVED         0x00000002
#define OMAP_VAL_ENCRYPTED     0x00000004
#define OMAP_VAL_NOHEADER      0x00000008
#define OMAP_VAL_CRYPTO_GENERATION 0x00000010

/* Checkpoint Mapping */
typedef struct checkpoint_mapping {
    uint32_t   cpm_type;
    uint32_t   cpm_subtype;
    uint32_t   cpm_size;
    uint32_t   cpm_pad;
    oid_t      cpm_fs_oid;
    oid_t      cpm_oid;
    apfs_paddr_t cpm_paddr;
} checkpoint_mapping_t;

typedef struct checkpoint_map_phys {
    obj_phys_t cpm_o;
    uint32_t   cpm_flags;
    uint32_t   cpm_count;
    checkpoint_mapping_t cpm_map[0];
} checkpoint_map_phys_t;

/* Space Manager */
#define APFS_SM_DEVICE_COUNT 2

typedef struct spaceman_device {
    uint64_t sm_block_count;
    uint64_t sm_chunk_count;
    uint32_t sm_cib_count;
    uint32_t sm_cab_count;
    uint64_t sm_free_count;
    uint32_t sm_addr_offset;
    uint32_t sm_reserved;
    uint64_t sm_reserved2;
} __attribute__((packed)) spaceman_device_t;

typedef struct spaceman_free_queue {
    uint64_t sfq_count;
    oid_t    sfq_tree_oid;
    xid_t    sfq_oldest_xid;
    uint16_t sfq_tree_node_limit;
    uint16_t sfq_pad16;
    uint32_t sfq_pad32;
    uint64_t sfq_reserved;
} __attribute__((packed)) spaceman_free_queue_t;

typedef struct spaceman_free_queue_key {
    xid_t        sfqk_xid;
    apfs_paddr_t sfqk_paddr;
} __attribute__((packed)) spaceman_free_queue_key_t;

typedef struct spaceman_phys {
    obj_phys_t o;
    uint32_t sm_block_size;
    uint32_t sm_blocks_per_chunk;
    uint32_t sm_chunks_per_cib;
    uint32_t sm_cibs_per_cab;
    spaceman_device_t sm_dev[APFS_SM_DEVICE_COUNT];
    uint32_t sm_flags;
    uint32_t sm_ip_bm_tx_multiplier;
    uint64_t sm_ip_block_count;
    uint32_t sm_ip_bm_size_in_blocks;
    uint32_t sm_ip_bm_block_count;
    apfs_paddr_t sm_ip_bm_base;
    apfs_paddr_t sm_ip_base;
    uint64_t sm_fs_reserve_block_count;
    uint64_t sm_fs_reserve_alloc_count;
    spaceman_free_queue_t sm_fq[3];
    uint16_t sm_ip_bm_free_head;
    uint16_t sm_ip_bm_free_tail;
    uint32_t sm_ip_bm_xid_offset;
    uint32_t sm_ip_bitmap_offset;
    uint32_t sm_ip_bm_free_next_offset;
    uint32_t sm_version;
    uint32_t sm_struct_size;
} __attribute__((packed)) spaceman_phys_t;

typedef struct chunk_info_phys {
    uint64_t ci_xid;
    uint64_t ci_addr;
    uint32_t ci_block_count;
    uint32_t ci_free_count;
    apfs_paddr_t ci_bitmap_addr;
} __attribute__((packed)) chunk_info_phys_t;

typedef struct chunk_info_block_phys {
    obj_phys_t cib_o;
    uint32_t cib_index;
    uint32_t cib_chunk_info_count;
    chunk_info_phys_t cib_chunk_info[0];
} __attribute__((packed)) chunk_info_block_phys_t;

/* B-Tree structures */
typedef struct btree_node_phys {
    obj_phys_t btn_o;
    uint16_t   btn_flags;
    uint16_t   btn_level;
    uint32_t   btn_nkeys;
    uint16_t   btn_table_space_off;
    uint16_t   btn_table_space_len;
    uint16_t   btn_free_space_off;
    uint16_t   btn_free_space_len;
    uint16_t   btn_key_free_list_off;
    uint16_t   btn_key_free_list_len;
    uint16_t   btn_val_free_list_off;
    uint16_t   btn_val_free_list_len;
    /* ... table of contents and KV data follow ... */
} btree_node_phys_t;

#define BTNODE_ROOT           0x0001
#define BTNODE_LEAF           0x0002
#define BTNODE_FIXED_KV_SIZE  0x0004
#define BTREE_SEQUENTIAL_INSERT 0x00000002
#define BTREE_ALLOW_GHOSTS     0x00000004
#define BTREE_EPHEMERAL        0x00000008
#define BTREE_PHYSICAL         0x00000010
#define BTREE_KV_NONALIGNED    0x00000040
#define BTREE_HASHED           0x00000080
#define BTREE_NOHEADER         0x00000100
#define BTNODE_HASHED          0x0008
#define BTNODE_NOHEADER        0x0010

/* A value offset of BTOFF_INVALID marks a ghost entry: a key with no value */
#define BTOFF_INVALID          0xffff

/* File-System Records */
#define APFS_TYPE_ANY       0x0
#define APFS_TYPE_INODE     0x3
#define APFS_TYPE_DSTREAM_ID 0x6
#define APFS_TYPE_DIR_REC   0x9
#define APFS_TYPE_EXTENT    0x8
#define APFS_ROOT_INO       2

typedef struct j_key {
    uint64_t obj_id_and_type;
} j_key_t;

typedef struct j_extent_key {
    uint64_t obj_id_and_type;
    uint64_t logical_addr;
} j_extent_key_t;

#define OBJ_ID_MASK   0x0fffffffffffffffULL
#define OBJ_TYPE_MASK 0xf000000000000000ULL
#define OBJ_TYPE_SHIFT 60
#define APFS_KEY(oid, type) \
    ((((uint64_t)(oid)) & OBJ_ID_MASK) | \
    (((uint64_t)(type) << OBJ_TYPE_SHIFT) & OBJ_TYPE_MASK))

#define APFS_TYPE_SNAP_METADATA 1
#define APFS_TYPE_SNAP_NAME 11

/* Decoded snapshot name; name points into the supplied key. */
struct apfs_snapshot_name {
    xid_t xid;
    const char *name;
    uint16_t name_len;
};

/* Decoded snapshot metadata; name points into the supplied value. */
struct apfs_snapshot_metadata {
    xid_t xid;
    oid_t extentref_tree_oid;
    oid_t sblock_oid;
    uint64_t create_time;
    uint64_t change_time;
    uint64_t inum;
    uint32_t extentref_tree_type;
    const char *name;
    uint16_t name_len;
};

typedef struct j_inode_val {
    uint64_t parent_id;
    uint64_t private_id;
    uint64_t create_time;
    uint64_t mod_time;
    uint64_t change_time;
    uint64_t access_time;
    uint64_t internal_flags;
    union {
        int32_t nchildren;
        int32_t nlink;
    };
    uint32_t default_protection_class;
    uint32_t write_generation_counter;
    uint32_t bsd_flags;
    uint32_t owner;
    uint32_t group;
    uint16_t mode;
    uint16_t pad1;
    uint64_t uncompressed_size;
    uint8_t xfields[0];
} __attribute__((packed)) j_inode_val_t;

/* j_inode_val_t internal_flags */
#define APFS_INODE_HAS_RSRC_FORK 0x4000ULL
#define APFS_INODE_NO_RSRC_FORK  0x8000ULL

#define APFS_XFIELD_TYPE_MASK    0x00ff
#define APFS_XFIELD_TYPE_NAME    0x0004
#define APFS_XFIELD_TYPE_DSTREAM 0x0008

/* x_field_t flags, which macOS sets on the fields it writes */
#define APFS_XF_DO_NOT_COPY      0x02
#define APFS_XF_SYSTEM_FIELD     0x20

typedef struct j_xfield_header {
    uint16_t num_xfields;
    uint16_t used_data;
} __attribute__((packed)) j_xfield_header_t;

typedef struct j_xfield {
    uint16_t type;
    uint16_t size;
} __attribute__((packed)) j_xfield_t;

typedef struct j_dstream {
    uint64_t size;
    uint64_t alloced_size;
    uint64_t default_crypto_id;
    uint64_t total_bytes_written;
    uint64_t total_bytes_read;
} __attribute__((packed)) j_dstream_t;

/* Directory Entry Record Types */
#define DREC_TYPE_MASK      0x000f
#define DREC_TYPE_SHIFT     0
#define DREC_FLAGS_MASK     0xfff0

typedef struct j_drec_key {
    uint64_t obj_id_and_type;
    uint32_t name_len_and_hash;
    uint8_t  name[0];
} __attribute__((packed)) j_drec_key_t;

#define DREC_NLEN_MASK 0x000003ff
#define DREC_HASH_MASK 0xfffffc00
#define DREC_HASH_SHIFT 10

/*
 * The value is 18 bytes. Extended fields, when present, follow the flags;
 * a record without them ends at the flags, as macOS writes it.
 */
typedef struct j_drec_val {
    uint64_t file_id;
    uint64_t date_added;
    uint16_t flags;
    uint8_t  xfields[0];
} __attribute__((packed)) j_drec_val_t;

#define APFS_DREC_VAL_BASE_SIZE offsetof(j_drec_val_t, xfields)

/* Data-stream id record: the reference count of a data stream */
typedef struct j_dstream_id_val {
    uint32_t refcnt;
} __attribute__((packed)) j_dstream_id_val_t;

/* Extent Records */
typedef struct j_phys_ext_key {
    uint64_t logical_addr;
} j_phys_ext_key_t;

/*
 * File extent value (j_file_extent_val_t in the reference): 24 bytes.
 * Records written by earlier versions of this driver are 16 bytes and have
 * no crypto_id; APFS_EXT_VAL_V0_SIZE is the size readers still accept.
 */
typedef struct j_phys_ext_val {
    uint64_t len_and_flags;
    uint64_t phys_addr;
    uint64_t crypto_id;
} __attribute__((packed)) j_phys_ext_val_t;

#define APFS_EXT_VAL_V0_SIZE offsetof(j_phys_ext_val_t, crypto_id)

#define EXTENT_LEN_MASK 0x00ffffffffffffffULL
#define EXTENT_KIND_MASK 0xff00000000000000ULL

/* B-Tree Node Table of Contents Entry */
typedef struct btree_toc_entry {
    uint16_t key_off;
    uint16_t key_len;
    uint16_t val_off;
    uint16_t val_len;
} btree_toc_entry_t;

typedef struct btree_toc_fixed_entry {
    uint16_t key_off;
    uint16_t val_off;
} btree_toc_fixed_entry_t;

typedef struct btree_info {
    uint32_t bt_flags;
    uint32_t bt_node_size;
    uint32_t bt_key_size;
    uint32_t bt_val_size;
    uint32_t bt_longest_key;
    uint32_t bt_longest_val;
    uint64_t bt_key_count;
    uint64_t bt_node_count;
} btree_info_t;

typedef struct btree_index_node_val {
    oid_t child_oid;
    uint8_t child_hash[BTREE_NODE_HASH_SIZE_MAX];
} btree_index_node_val_t;

/* NetBSD Internal Structures */

#define APFS_BTREE_MAX_DEPTH 16

struct apfs_args {
	char *fspec;		/* block special device to mount */
};

/* In-memory block reservation span */
typedef struct apfs_resv_entry {
    uint64_t                re_paddr;
    uint64_t                re_block_count;
    uint64_t                re_tx_id;
    LIST_ENTRY(apfs_resv_entry) re_link;
} apfs_resv_entry_t;

/* B-Tree Traversal Path Stack */
typedef struct apfs_btree_path_entry {
    apfs_paddr_t    pe_paddr;
    oid_t           pe_oid;
    uint32_t        pe_idx;
    uint32_t        pe_flags;
} apfs_btree_path_entry_t;

typedef struct apfs_btree_path {
    uint32_t                bp_depth;
    apfs_btree_path_entry_t bp_entries[APFS_BTREE_MAX_DEPTH];
} apfs_btree_path_t;

/* Global reservation pool in apfsmount */
typedef struct apfs_resv_pool {
    kmutex_t                rp_lock;
    uint64_t                rp_total_reserved;
    uint64_t                rp_last_chunk;
    uint32_t                rp_last_bit;
    LIST_HEAD(apfs_resv_head, apfs_resv_entry) rp_entries;
} apfs_resv_pool_t;

/* Per-transaction reservation handle */
typedef struct apfs_resv_tx {
    uint64_t                rt_tx_id;
    uint64_t                rt_count;
    LIST_HEAD(apfs_resv_tx_head, apfs_resv_entry) rt_entries;
} apfs_resv_tx_t;

/* Transaction States */
typedef enum {
    APFS_TX_STATE_INACTIVE = 0,
    APFS_TX_STATE_ACTIVE,
    APFS_TX_STATE_COMMITTING,
    APFS_TX_STATE_COMMITTED,
    APFS_TX_STATE_ABORTED
} apfs_tx_state_t;

/*
 * The ephemeral mapping table and the free list of a transaction grow on
 * demand. Only the initial sizes are fixed here.
 */
#define APFS_TX_INIT_MAPPINGS 16
#define APFS_TX_INIT_FREES    32
#define APFS_TX_MAX_OMAPS    8

typedef struct apfs_free_span {
    apfs_paddr_t    fs_paddr;
    uint64_t        fs_count;
} apfs_free_span_t;

typedef struct apfs_omap_stage {
    oid_t           os_oid;
    apfs_paddr_t    os_paddr;
} apfs_omap_stage_t;

/* In-memory Transaction Context */
typedef struct apfs_tx {
    struct apfsmount       *tx_amp;
    uint64_t                tx_xid;
    apfs_tx_state_t         tx_state;
    apfs_resv_tx_t          tx_resv;
    uint32_t                tx_map_count;
    uint32_t                tx_map_cap;
    checkpoint_mapping_t   *tx_mappings;
    uint32_t                tx_omap_count;
    apfs_omap_stage_t       tx_omaps[APFS_TX_MAX_OMAPS];
    apfs_superblock_t       tx_sb_snapshot;
    uint64_t                tx_nx_next_oid_snapshot;
    oid_t                   tx_nx_omap_oid_snapshot;
    uint64_t                tx_checkpoint_xid_snapshot;
    uint32_t                tx_eph_count;   /* checkpoint data ring slots used */
    uint32_t                tx_free_count;
    uint32_t                tx_free_cap;
    apfs_free_span_t       *tx_frees;
    /*
     * Set by apfs_spaceman_tx_update: every pending free (this transaction's
     * plus the mount's spill list), sorted by address. The first
     * tx_fq_in_tree entries go into this checkpoint's free-queue tree and
     * the rest become the mount's spill list once the commit succeeds.
     */
    apfs_free_span_t       *tx_fq_spans;
    uint32_t                tx_fq_total;
    uint32_t                tx_fq_in_tree;
    /*
     * Set by apfs_spaceman_tx_update: the oldest XID of the free queues
     * that the new space manager keeps (this commit's queue and any legacy
     * queue that could not be released), 0 when it keeps none. The queues
     * read at mount are reaped by the same commit, so the reclaim gate and
     * am_fq_oldest_xid use this value, not the mount-time one.
     */
    xid_t                   tx_fq_oldest;
    /*
     * Blocks this transaction gave to the volume and took from it (file
     * data, file-tree, extent-ref and snapshot nodes, the volume object
     * map). apfs_tx_stage_superblock adds them to apfs_fs_alloc_count,
     * apfs_total_blocks_alloced and apfs_total_blocks_freed in the volume
     * superblock it writes, so the counters change with the data.
     * tx_uncounted is non-zero while container-owned blocks (container
     * object map, space manager, checkpoint objects, volume superblock
     * copies) are allocated or freed; those are not counted.
     */
    uint64_t                tx_vol_alloced;
    uint64_t                tx_vol_freed;
    uint32_t                tx_uncounted;
    /*
     * What apfs_omap_update recorded, for the commit's self-check
     * (apfs_commit_rules): the highest oid put in an object map, and the
     * block of the last volume and container object map copy written by
     * this transaction (0 when it wrote none).
     */
    uint64_t                tx_max_omap_oid;
    apfs_paddr_t            tx_vol_omap_paddr;
    apfs_paddr_t            tx_cont_omap_paddr;
} apfs_tx_t;

#ifdef _KERNEL
struct apfsmount {
    struct mount    *am_mountp;
    dev_t            am_dev;
    struct vnode    *am_devvp;
    uint64_t         am_part_sectors;
    uint32_t         am_block_size;
    uint32_t         am_block_shift;
    nx_superblock_t  am_nx;
    apfs_superblock_t am_sb;
    uint32_t         am_desc_blocks;
    uint64_t         am_checkpoint_xid;
    /*
     * XID of the open transaction, 0 when none. Set under am_lock by
     * apfs_tx_begin and cleared before am_lock is released. Lookups made
     * by the lock holder use it, so a transaction reads what it wrote.
     */
    uint64_t         am_tx_xid;
    bool             am_checkpoint_degraded;
    uint32_t         am_hash_type;
    uint32_t         am_hash_size;
    uint8_t          am_root_hash[BTREE_NODE_HASH_SIZE_MAX];
    bool             am_sealed;
    /*
     * Name handling of the volume, set once at mount from
     * apfs_incompatible_features. Case folding applies only when the
     * volume is case-insensitive (APFS_INCOMPAT_CASE_INSENSITIVE); a
     * case-sensitive volume never folds. Names are hashed in NFD form on
     * every volume.
     */
    bool             am_name_casefold;
    bool             am_name_nfd;
    bool             am_spaceman_write_safe;
    xid_t            am_fq_oldest_xid;
    /*
     * Frees that did not fit in one free-queue tree node. They are queued
     * by the next commit. Protected by am_lock.
     */
    apfs_free_span_t *am_spill;
    uint32_t         am_spill_count;
    uint32_t         am_spill_cap;
    kmutex_t         am_lock;
    struct vnode    *am_rootvp;
    apfs_resv_pool_t am_resv_pool;
};

struct apfsnode {
    struct genfs_node a_gnode;
    struct vnode     *a_vnode;
    struct apfsmount *a_amp;
    ino_t             a_vcache_key;
    oid_t             a_oid;
    j_inode_val_t     a_ino;
    bool              a_dirty;
};

#define VTOA(vp) ((struct apfsnode *)(vp)->v_data)

/* VFS Operations */
VFS_PROTOS(apfs);

/* B-Tree Helpers */
typedef int (*apfs_btree_iter_cb)(void *, const void *, size_t, const void *, size_t);
int apfs_snapshot_metadata_decode(const void *, size_t, const void *, size_t,
    struct apfs_snapshot_metadata *);
int apfs_snapshot_name_decode(const void *, size_t, const void *, size_t,
    struct apfs_snapshot_name *);
int apfs_snapshot_record_pair_decode(const void *, size_t, const void *, size_t,
    const void *, size_t, const void *, size_t, struct apfs_snapshot_metadata *);
int apfs_btree_search(struct apfsmount *, oid_t, oid_t, void *, size_t,
    void *, size_t, void *, size_t, size_t *);
int apfs_btree_iterate(struct apfsmount *, oid_t, oid_t, void *, size_t, apfs_btree_iter_cb, void *);
int apfs_btree_insert(struct apfsmount *, oid_t *, void *, void *);
int apfs_btree_insert_record(apfs_tx_t *, oid_t, oid_t *, const void *, size_t, const void *, size_t);
int apfs_btree_remove(struct apfsmount *, oid_t *, void *);
int apfs_btree_remove_record(apfs_tx_t *, oid_t, oid_t *, const void *, size_t);
int apfs_extent_lookup(struct apfsmount *, oid_t, oid_t, uint64_t, apfs_paddr_t *);
int apfs_extent_replace(apfs_tx_t *, oid_t, uint64_t, uint64_t, apfs_paddr_t);
uint32_t apfs_block_data_end(uint32_t, uint64_t, uint64_t);
int apfs_name_hash(const struct apfsmount *, const char *, size_t, uint32_t *);
int apfs_name_check(const struct apfsmount *, const char *, size_t);
int apfs_name_order(const struct apfsmount *, const char *, size_t,
    const char *, size_t, int *);
int apfs_name_equal(const struct apfsmount *, const char *, size_t,
    const char *, size_t, bool *);
void apfs_name_mode_init(struct apfsmount *);
/*
 * Directory record keys. apfs_drec_key_build allocates the key with
 * kmem_zalloc; the caller frees it with kmem_free(*keyp, *keylenp).
 * apfs_drec_key_name returns a pointer into the key, not a copy.
 */
int apfs_drec_key_build(const struct apfsmount *, oid_t, const char *,
    size_t, void **, size_t *);
int apfs_drec_key_name(const void *, size_t, const char **, size_t *);
int apfs_bread(struct apfsmount *, apfs_paddr_t, struct buf **);
int apfs_getblk(struct apfsmount *, apfs_paddr_t, struct buf **);
int apfs_bwrite(struct apfsmount *, apfs_paddr_t, struct buf *);
int apfs_bwrite_cow(apfs_tx_t *, apfs_paddr_t, struct buf *);
int apfs_cache_flush(struct apfsmount *);
int apfs_flush_superblock(struct apfsmount *);
bool apfs_checksum_valid(struct apfsmount *, const void *);
int apfs_select_checkpoint(struct apfsmount *);
int apfs_checkpoint_lookup(struct apfsmount *, oid_t, oid_t,
    apfs_paddr_t *);

/* Space Manager & Reservation Helpers */
bool apfs_range_valid(struct apfsmount *, uint64_t, uint64_t);
bool apfs_range_overlaps(uint64_t, uint64_t, uint64_t, uint64_t);
int  apfs_exclusion_add(struct apfsmount *, apfs_exclusion_table_t *, uint64_t, uint64_t, const char *);
int  apfs_build_container_exclusions(struct apfsmount *, apfs_exclusion_table_t *);
bool apfs_spaceman_candidate_safe(struct apfsmount *, const apfs_exclusion_table_t *, uint64_t);
int  apfs_resv_init(struct apfsmount *);
void apfs_resv_destroy(struct apfsmount *);
int  apfs_resv_alloc(struct apfsmount *, apfs_resv_tx_t *, uint64_t, apfs_paddr_t *);
void apfs_resv_abort(struct apfsmount *, apfs_resv_tx_t *);
int  apfs_resv_free(struct apfsmount *, apfs_paddr_t, uint64_t);
bool apfs_resv_is_reserved(struct apfsmount *, uint64_t, uint64_t);
int  apfs_alloc_block(struct apfsmount *, apfs_paddr_t *);
int  apfs_free_block(struct apfsmount *, apfs_paddr_t);
int  apfs_validate_spaceman(struct apfsmount *);
int  apfs_spaceman_tx_update(apfs_tx_t *);

/* Transaction & COW Helpers */
void apfs_obj_init(void *, oid_t, uint64_t, uint32_t, uint32_t);
void apfs_obj_set_cksum(struct apfsmount *, void *);
int  apfs_tx_begin(struct apfsmount *, apfs_tx_t *);
int  apfs_tx_alloc_block(apfs_tx_t *, uint64_t, apfs_paddr_t *);
int  apfs_tx_add_mapping(apfs_tx_t *, uint32_t, uint32_t, uint32_t, oid_t, oid_t, apfs_paddr_t);
int  apfs_tx_commit(apfs_tx_t *);
void apfs_tx_abort(apfs_tx_t *);

/* OMap Helpers */
int apfs_omap_lookup(struct apfsmount *, oid_t, oid_t, xid_t, apfs_paddr_t *);
int apfs_omap_update(apfs_tx_t *, oid_t, oid_t, apfs_paddr_t);

/* Filesystem Operations Helpers */
int apfs_create_file(struct apfsmount *, oid_t, const char *, mode_t, uid_t, gid_t, oid_t *);
int apfs_write_file_extent(struct apfsmount *, oid_t, uint64_t, uint64_t, apfs_paddr_t);
int apfs_update_inode(apfs_tx_t *, struct apfsnode *);
int apfs_create_dir(struct apfsmount *, oid_t, const char *, mode_t, uid_t, gid_t, oid_t *);
int apfs_create_symlink(struct apfsmount *, oid_t, const char *, const char *, uid_t, gid_t, oid_t *);
int apfs_rename_file(struct apfsmount *, oid_t, const char *, oid_t, const char *, struct apfsnode *, struct apfsnode *);
int apfs_remove_file(struct apfsmount *, oid_t, const char *, oid_t);
int apfs_remove_dir(struct apfsmount *, oid_t, const char *, oid_t);
int apfs_truncate_file(struct apfsmount *, struct apfsnode *, uint64_t);
int apfs_free_queue_add(apfs_tx_t *, apfs_paddr_t, uint64_t);
uint32_t apfs_free_pending(struct apfsmount *);
void apfs_free_spill_destroy(struct apfsmount *);
int apfs_vfsops_sync(struct mount *, int, kauth_cred_t);

/* Checksum */
uint64_t apfs_fletcher64(const void *, size_t);
int apfs_hash_data(struct apfsmount *, const void *, size_t,
    uint8_t[BTREE_NODE_HASH_SIZE_MAX]);

/* Vnode Operations */
extern int (**apfs_vnodeop_p)(void *);
extern int (**apfs_specop_p)(void *);
extern int (**apfs_fifoop_p)(void *);
extern const struct vnodeopv_desc * const apfs_vnodeopv_descs[];

int apfs_vop_lookup(void *);
int apfs_vop_create(void *);
int apfs_vop_mknod(void *);
int apfs_vop_open(void *);
int apfs_vop_close(void *);
int apfs_vop_access(void *);
int apfs_vop_getattr(void *);
int apfs_vop_setattr(void *);
int apfs_vop_read(void *);
int apfs_vop_write(void *);
int apfs_vop_fsync(void *);
int apfs_vop_remove(void *);
int apfs_vop_mkdir(void *);
int apfs_vop_rmdir(void *);
int apfs_vop_readdir(void *);
int apfs_vop_inactive(void *);
int apfs_vop_reclaim(void *);
int apfs_vop_strategy(void *);
int apfs_vop_bmap(void *);
int apfs_vop_rename(void *);
int apfs_vop_symlink(void *);
int apfs_vop_readlink(void *);
#endif /* _KERNEL */

#endif /* _FS_APFS_APFS_H_ */
