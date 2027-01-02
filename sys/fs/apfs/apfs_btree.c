/*	$NetBSD$	*/
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/endian.h>
#include <sys/buf.h>
#include <sys/kmem.h>
#include <fs/apfs/apfs.h>
#include "apfs_internal.h"

/* APFS_BTREE_INFO_BEGIN: extracted by tests/fs/apfs/run_t_omap_prune.sh */
void
apfs_btree_info_note(btree_info_t *info, size_t key_len, size_t val_len)
{
	if (key_len > le32toh(info->bt_longest_key))
		info->bt_longest_key = htole32((uint32_t)key_len);
	if (val_len > le32toh(info->bt_longest_val))
		info->bt_longest_val = htole32((uint32_t)val_len);
}
/* APFS_BTREE_INFO_END */

/* APFS_BTN_BEGIN: cut out and tested by tests/fs/apfs/run_t_btree_node.sh */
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

int
apfs_btree_write_node_entries(struct apfsmount *amp, void *node_buf,
    uint16_t flags, uint16_t level,
    const struct apfs_btree_entry_ref *entries, uint32_t nentries,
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
	uint32_t data_end = amp->am_block_size -
	    ((flags & BTNODE_ROOT) ? sizeof(btree_info_t) : 0);
	uint32_t curr_key_off = 0;
	uint32_t curr_val_off = 0;

	for (uint32_t i = 0; i < nentries; i++) {
		if (key_area_start > data_end ||
		    curr_key_off > data_end - key_area_start ||
		    entries[i].key_len > data_end - key_area_start - curr_key_off ||
		    curr_val_off > data_end ||
		    entries[i].val_len > data_end - curr_val_off ||
		    curr_val_off + entries[i].val_len > data_end - key_area_start -
		    curr_key_off - entries[i].key_len)
			return ENOSPC;

		memcpy((uint8_t *)node + key_area_start + curr_key_off,
		    entries[i].key, entries[i].key_len);
		curr_val_off += entries[i].val_len;
		memcpy((uint8_t *)node + data_end - curr_val_off, entries[i].val,
		    entries[i].val_len);

		if (flags & BTNODE_FIXED_KV_SIZE) {
			btree_toc_fixed_entry_t *toc = (btree_toc_fixed_entry_t *)data;
			toc[i].key_off = htole16(curr_key_off);
			toc[i].val_off = htole16(curr_val_off);
		} else {
			btree_toc_entry_t *toc = (btree_toc_entry_t *)data;
			toc[i].key_off = htole16(curr_key_off);
			toc[i].key_len = htole16(entries[i].key_len);
			toc[i].val_off = htole16(curr_val_off);
			toc[i].val_len = htole16(entries[i].val_len);
		}
		curr_key_off += entries[i].key_len;
	}

	/* The empty free lists and shared gap are part of APFS node geometry. */
	node->btn_free_space_off = htole16(curr_key_off);
	node->btn_free_space_len = htole16(data_end - key_area_start -
	    curr_key_off - curr_val_off);
	node->btn_key_free_list_off = htole16(BTOFF_INVALID);
	node->btn_key_free_list_len = htole16(0);
	node->btn_val_free_list_off = htole16(BTOFF_INVALID);
	node->btn_val_free_list_len = htole16(0);

	if (flags & BTNODE_ROOT) {
		btree_info_t *rinfo = (btree_info_t *)((char *)node +
		    amp->am_block_size - sizeof(btree_info_t));
		memcpy(rinfo, info, sizeof(*rinfo));
	}

	return 0;
}
/* APFS_BTN_END */

/* APFS_KEY_HELPERS_BEGIN: extracted by tests/fs/apfs/run_t_names.sh */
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
/* APFS_KEY_HELPERS_END */

int
apfs_btree_key_compare(const struct apfsmount *amp, uint32_t type,
    const void *k1, size_t k1_len, const void *k2, size_t k2_len,
    unsigned scan_mask, int *order)
{
	return apfs_key_compare(amp, type, k1, k1_len, k2, k2_len, scan_mask,
	    order);
}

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
/* APFS_BTREE_TRAVERSAL_END */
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

