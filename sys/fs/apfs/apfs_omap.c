/*	$NetBSD$	*/
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/endian.h>
#include <sys/buf.h>
#include <fs/apfs/apfs.h>
#include "apfs_internal.h"

/* OMap resolution: virtual OID -> physical block address */
static int apfs_omap_object_paddr(struct apfsmount *, apfs_tx_t *, oid_t,
    xid_t, apfs_paddr_t *);

/* APFS_OMP_BEGIN: extracted by tests/fs/apfs/run_t_omap_prune.sh */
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

/* APFS_OMAP_OWNS_BEGIN: extracted by tests/fs/apfs/run_t_commit_rules.sh */
bool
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
/* APFS_OMAP_OWNS_END */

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
	cont_oid = le64toh(amp->am_nx.nx_omap_oid);
	error = apfs_omap_object_paddr(amp, tx, cont_oid, tx->tx_xid,
	    &cont_paddr);
	if (error != 0)
		return error;
	is_container = (cont_paddr == omap_paddr);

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

	if (is_container)
		tx->tx_uncounted++;
	key.ok_oid = htole64(oid);
	key.ok_xid = htole64(tx->tx_xid);
	memset(&val, 0, sizeof(val));
	val.ov_size = htole32(amp->am_block_size);
	val.ov_paddr = (apfs_paddr_t)htole64((uint64_t)paddr);

	error = apfs_btree_search(amp, 0, tree_oid, &key, sizeof(key),
	    &found_val, sizeof(found_val), &found_key, sizeof(found_key), NULL);
	if (error == 0 && le64toh(found_key.ok_oid) == oid &&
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

/* OMap resolution: virtual OID -> physical block address */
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
	} else if (error != 0) {
		return error;
	}

	if (paddr < 0 ||
	    (uint64_t)paddr >= le64toh(amp->am_nx.nx_block_count) ||
	    (uint64_t)paddr > INT64_MAX)
		return EINVAL;
	*paddrp = paddr;
	return 0;
}

int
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

	/* The active transaction sees its already-written objects at its XID. */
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
	    (unsigned long long)xid, (unsigned long long)tree_oid, tree_type);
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

