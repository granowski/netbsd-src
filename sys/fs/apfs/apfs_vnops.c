/*	$NetBSD$	*/

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/vnode.h>
#include <sys/mount.h>
#include <sys/buf.h>
#include <sys/dirent.h>
#include <sys/kmem.h>
#include <sys/endian.h>
#include <sys/kauth.h>

#include <miscfs/genfs/genfs.h>
#include <miscfs/genfs/genfs_node.h>
#include <miscfs/fifofs/fifo.h>
#include <miscfs/specfs/specdev.h>
#include <fs/apfs/apfs.h>
#include <fs/apfs/apfs_unicode.h>

int apfs_vop_print(void *);

/* Global vnode operation descriptors */
int (**apfs_vnodeop_p)(void *);
const struct vnodeopv_entry_desc apfs_vnodeop_entries[] = {
	{ &vop_default_desc, vn_default_error },
	{ &vop_parsepath_desc, genfs_parsepath },
	{ &vop_lookup_desc, apfs_vop_lookup },
	{ &vop_create_desc, apfs_vop_create },
	{ &vop_mknod_desc, apfs_vop_mknod },
	{ &vop_open_desc, apfs_vop_open },
	{ &vop_close_desc, apfs_vop_close },
	{ &vop_access_desc, apfs_vop_access },
	{ &vop_accessx_desc, genfs_accessx },
	{ &vop_getattr_desc, apfs_vop_getattr },
	{ &vop_setattr_desc, apfs_vop_setattr },
	{ &vop_read_desc, apfs_vop_read },
	{ &vop_write_desc, apfs_vop_write },
	{ &vop_fallocate_desc, genfs_eopnotsupp },
	{ &vop_fdiscard_desc, genfs_eopnotsupp },
	{ &vop_fcntl_desc, genfs_fcntl },
	{ &vop_ioctl_desc, genfs_enoioctl },
	{ &vop_poll_desc, genfs_poll },
	{ &vop_kqfilter_desc, genfs_kqfilter },
	{ &vop_revoke_desc, genfs_revoke },
	{ &vop_mmap_desc, genfs_mmap },
	{ &vop_fsync_desc, apfs_vop_fsync },
	{ &vop_seek_desc, genfs_seek },
	{ &vop_remove_desc, apfs_vop_remove },
	{ &vop_link_desc, genfs_eopnotsupp },
	{ &vop_rename_desc, apfs_vop_rename },
	{ &vop_mkdir_desc, apfs_vop_mkdir },
	{ &vop_rmdir_desc, apfs_vop_rmdir },
	{ &vop_symlink_desc, apfs_vop_symlink },
	{ &vop_readdir_desc, apfs_vop_readdir },
	{ &vop_readlink_desc, apfs_vop_readlink },
	{ &vop_abortop_desc, genfs_abortop },
	{ &vop_inactive_desc, apfs_vop_inactive },
	{ &vop_reclaim_desc, apfs_vop_reclaim },
	{ &vop_lock_desc, genfs_lock },
	{ &vop_unlock_desc, genfs_unlock },
	{ &vop_bmap_desc, apfs_vop_bmap },
	{ &vop_strategy_desc, apfs_vop_strategy },
	{ &vop_print_desc, apfs_vop_print },
	{ &vop_islocked_desc, genfs_islocked },
	{ &vop_pathconf_desc, genfs_pathconf },
	{ &vop_advlock_desc, genfs_nullop },
	{ &vop_bwrite_desc, vn_bwrite },
	{ &vop_getpages_desc, genfs_getpages },
	{ &vop_putpages_desc, genfs_putpages },
	{ NULL, NULL }
};
const struct vnodeopv_desc apfs_vnodeop_opv_desc =
	{ &apfs_vnodeop_p, apfs_vnodeop_entries };

/* Special device vnode ops */
int (**apfs_specop_p)(void *);
const struct vnodeopv_entry_desc apfs_specop_entries[] = {
	{ &vop_default_desc, vn_default_error },
	GENFS_SPECOP_ENTRIES,
	{ &vop_close_desc, spec_close },
	{ &vop_access_desc, apfs_vop_access },
	{ &vop_accessx_desc, genfs_accessx },
	{ &vop_getattr_desc, apfs_vop_getattr },
	{ &vop_setattr_desc, apfs_vop_setattr },
	{ &vop_read_desc, spec_read },
	{ &vop_write_desc, spec_write },
	{ &vop_fcntl_desc, genfs_fcntl },
	{ &vop_fsync_desc, spec_fsync },
	{ &vop_inactive_desc, apfs_vop_inactive },
	{ &vop_reclaim_desc, apfs_vop_reclaim },
	{ &vop_lock_desc, genfs_lock },
	{ &vop_unlock_desc, genfs_unlock },
	{ &vop_print_desc, apfs_vop_print },
	{ &vop_islocked_desc, genfs_islocked },
	{ &vop_bwrite_desc, vn_bwrite },
	{ NULL, NULL }
};
const struct vnodeopv_desc apfs_specop_opv_desc =
	{ &apfs_specop_p, apfs_specop_entries };

/* FIFO vnode ops */
int (**apfs_fifoop_p)(void *);
const struct vnodeopv_entry_desc apfs_fifoop_entries[] = {
	{ &vop_default_desc, vn_default_error },
	GENFS_FIFOOP_ENTRIES,
	{ &vop_close_desc, vn_fifo_bypass },
	{ &vop_access_desc, apfs_vop_access },
	{ &vop_accessx_desc, genfs_accessx },
	{ &vop_getattr_desc, apfs_vop_getattr },
	{ &vop_setattr_desc, apfs_vop_setattr },
	{ &vop_read_desc, vn_fifo_bypass },
	{ &vop_write_desc, vn_fifo_bypass },
	{ &vop_fcntl_desc, genfs_fcntl },
	{ &vop_fsync_desc, vn_fifo_bypass },
	{ &vop_inactive_desc, apfs_vop_inactive },
	{ &vop_reclaim_desc, apfs_vop_reclaim },
	{ &vop_lock_desc, genfs_lock },
	{ &vop_unlock_desc, genfs_unlock },
	{ &vop_strategy_desc, vn_fifo_bypass },
	{ &vop_print_desc, apfs_vop_print },
	{ &vop_islocked_desc, genfs_islocked },
	{ &vop_bwrite_desc, vn_bwrite },
	{ NULL, NULL }
};
const struct vnodeopv_desc apfs_fifoop_opv_desc =
	{ &apfs_fifoop_p, apfs_fifoop_entries };

const struct vnodeopv_desc * const apfs_vnodeopv_descs[] = {
	&apfs_vnodeop_opv_desc,
	&apfs_specop_opv_desc,
	&apfs_fifoop_opv_desc,
	NULL,
};

int
apfs_vop_print(void *v)
{
	struct vop_print_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct apfsnode *apnode = VTOA(vp);

	printf("tag VT_NON, apfsnode %p, ino 0x%llx, mode 0%o, size %llu\n",
	    apnode, (unsigned long long)apnode->a_oid,
	    apnode->a_ino.mode,
	    (unsigned long long)apnode->a_ino.uncompressed_size);
	return 0;
}

/* APFS_NAME_HASH_BEGIN: extracted verbatim by tests/fs/apfs/t_names.c */
/*
 * The Unicode transforms a volume applies to a name before it hashes or
 * compares it. Every volume uses the NFD form; only a case-insensitive
 * volume also folds case.
 */
static unsigned int
apfs_name_flags(const struct apfsmount *amp)
{
	unsigned int flags = 0;

	if (amp->am_name_nfd)
		flags |= APFS_UNICODE_NFD;
	if (amp->am_name_casefold)
		flags |= APFS_UNICODE_CASEFOLD;
	return flags;
}

/*
 * The hash stored in a directory record key: CRC-32C (reflected, seed
 * 0xffffffff, no final inversion) over the transformed name as 32-bit
 * little-endian code points, low 22 bits. Invalid UTF-8 returns EILSEQ.
 */
int
apfs_name_hash(const struct apfsmount *amp, const char *name, size_t len,
    uint32_t *hashp)
{
	uint32_t *cps;
	size_t ncps;
	uint32_t crc = 0xffffffff;
	int error;

	error = apfs_unicode_transform(name, len, apfs_name_flags(amp),
	    &cps, &ncps);
	if (error != 0)
		return error;

	for (size_t n = 0; n < ncps; n++) {
		uint32_t cp = cps[n];

		for (size_t i = 0; i < sizeof(cp); i++) {
			crc ^= (cp >> (i * 8)) & 0xff;
			for (unsigned int bit = 0; bit < 8; bit++)
				crc = (crc >> 1) ^
				    (0x82f63b78U & -(crc & 1));
		}
	}
	if (cps != NULL)
		kmem_free(cps, ncps * sizeof(*cps));

	*hashp = crc & 0x003fffff;
	return 0;
}

/*
 * Order two names as the volume sees them: by code point after the
 * volume's transforms, then by length. Names that are the same under the
 * transforms (for example Foo and foo on a case-insensitive volume, or an
 * NFC and an NFD spelling) compare equal.
 */
int
apfs_name_order(const struct apfsmount *amp, const char *a, size_t alen,
    const char *b, size_t blen, int *cmpp)
{
	const unsigned int flags = apfs_name_flags(amp);
	uint32_t *ca, *cb;
	size_t na, nb, n;
	int cmp = 0;
	int error;

	error = apfs_unicode_transform(a, alen, flags, &ca, &na);
	if (error != 0)
		return error;
	error = apfs_unicode_transform(b, blen, flags, &cb, &nb);
	if (error != 0) {
		if (ca != NULL)
			kmem_free(ca, na * sizeof(*ca));
		return error;
	}

	n = MIN(na, nb);
	for (size_t i = 0; i < n; i++) {
		if (ca[i] != cb[i]) {
			cmp = ca[i] < cb[i] ? -1 : 1;
			break;
		}
	}
	if (cmp == 0)
		cmp = na < nb ? -1 : (na > nb ? 1 : 0);

	if (ca != NULL)
		kmem_free(ca, na * sizeof(*ca));
	if (cb != NULL)
		kmem_free(cb, nb * sizeof(*cb));
	*cmpp = cmp;
	return 0;
}

int
apfs_name_equal(const struct apfsmount *amp, const char *a, size_t alen,
    const char *b, size_t blen, bool *equalp)
{
	int cmp, error;

	error = apfs_name_order(amp, a, alen, b, blen, &cmp);
	if (error != 0)
		return error;
	*equalp = (cmp == 0);
	return 0;
}
/* APFS_NAME_HASH_END */

int
apfs_vop_lookup(void *v)
{
	struct vop_lookup_v2_args *ap = v;
	struct vnode *dvp = ap->a_dvp;
	struct componentname *cnp = ap->a_cnp;
	struct apfsnode *dnode = VTOA(dvp);
	void *key;
	size_t key_len;
	j_drec_val_t val;
	int error;

	printf("apfs_lookup: dir 0x%llx name '%.*s' len %zu\n",
	    (unsigned long long)dnode->a_oid, (int)cnp->cn_namelen,
	    cnp->cn_nameptr, cnp->cn_namelen);
	if (cnp->cn_nameptr[0] == '.') {
		if (cnp->cn_namelen == 1) {
			*ap->a_vpp = dvp;
			vref(dvp);
			printf("apfs_lookup: dot returns directory vnode %p\n",
			    dvp);
			return 0;
		}
		if (cnp->cn_namelen == 2 && cnp->cn_nameptr[1] == '.') {
			ino_t parent_ino = dnode->a_ino.parent_id;

			error = vcache_get(dvp->v_mount, &parent_ino,
			    sizeof(parent_ino), ap->a_vpp);
			printf("apfs_lookup: dotdot parent inode 0x%llx "
			    "vcache_get error %d vnode %p\n",
			    (unsigned long long)dnode->a_ino.parent_id, error,
			    error == 0 ? *ap->a_vpp : NULL);
			return error;
		}
	}

	if (cnp->cn_namelen >= DREC_NLEN_MASK)
		return ENAMETOOLONG;
	error = apfs_drec_key_build(dnode->a_amp, dnode->a_oid,
	    cnp->cn_nameptr, cnp->cn_namelen, &key, &key_len);
	if (error != 0) {
		printf("apfs_lookup: cannot build key for name '%.*s': "
		    "error %d\n", (int)cnp->cn_namelen, cnp->cn_nameptr,
		    error);
		return error;
	}

	error = apfs_btree_search(dnode->a_amp,
	    le64toh(dnode->a_amp->am_sb.apfs_omap_oid),
	    le64toh(dnode->a_amp->am_sb.apfs_root_tree_oid), key,
	    key_len, &val, APFS_DREC_VAL_BASE_SIZE, NULL, 0, NULL);
	kmem_free(key, key_len);

	if (error == ENOENT && (cnp->cn_flags & ISLASTCN) != 0 &&
	    cnp->cn_nameiop == CREATE)
		return EJUSTRETURN;

	if (error == 0) {
		printf("apfs_lookup: dir 0x%llx name '%.*s' resolved inode "
		    "0x%llx\n", (unsigned long long)dnode->a_oid,
		    (int)cnp->cn_namelen, cnp->cn_nameptr,
		    (unsigned long long)le64toh(val.file_id));
		ino_t ino = le64toh(val.file_id);

		error = vcache_get(dvp->v_mount, &ino, sizeof(ino), ap->a_vpp);
		printf("apfs_lookup: vcache_get inode 0x%llx returned error "
		    "%d vnode %p\n", (unsigned long long)ino, error,
		    error == 0 ? *ap->a_vpp : NULL);
		return error;
	}
	printf("apfs_lookup: dir 0x%llx name '%.*s' failed: error %d\n",
	    (unsigned long long)dnode->a_oid, (int)cnp->cn_namelen,
	    cnp->cn_nameptr, error);

	return error;
}

int
apfs_vop_create(void *v)
{
	struct vop_create_v3_args *ap = v;
	struct vnode *dvp = ap->a_dvp;
	struct vnode **vpp = ap->a_vpp;
	struct componentname *cnp = ap->a_cnp;
	struct vattr *vap = ap->a_vap;
	struct apfsnode *dnode = VTOA(dvp);
	struct apfsmount *amp = dnode->a_amp;
	oid_t new_ino_oid;
	char name_buf[256];
	int error;

	if (dvp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;

	if (cnp->cn_namelen >= sizeof(name_buf))
		return ENAMETOOLONG;

	memcpy(name_buf, cnp->cn_nameptr, cnp->cn_namelen);
	name_buf[cnp->cn_namelen] = '\0';

	APFS_TRACE("vop_create begin dir=0x%llx name=%s\n",
	    (unsigned long long)dnode->a_oid, name_buf);
	error = apfs_create_file(amp, dnode->a_oid, name_buf, vap->va_mode,
	    kauth_cred_geteuid(cnp->cn_cred), kauth_cred_getegid(cnp->cn_cred),
	    &new_ino_oid);
	if (error != 0) {
		APFS_TRACE("vop_create failed name=%s error=%d\n", name_buf,
		    error);
		return error;
	}

	ino_t ino = (ino_t)new_ino_oid;
	error = vcache_get(dvp->v_mount, &ino, sizeof(ino), vpp);
	if (error != 0) {
		APFS_TRACE("vop_create vcache_get inode=0x%llx error=%d\n",
		    (unsigned long long)ino, error);
		return error;
	}

	APFS_TRACE("vop_create complete inode=0x%llx\n",
	    (unsigned long long)ino);
	return 0;
}

int
apfs_vop_mknod(void *v)
{
	return EOPNOTSUPP;
}

int
apfs_vop_open(void *v)
{
	return 0;
}

int
apfs_vop_close(void *v)
{
	return 0;
}

int
apfs_vop_access(void *v)
{
	struct vop_access_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct apfsnode *apnode = VTOA(vp);

	return genfs_can_access(vp, ap->a_cred, apnode->a_ino.owner,
	    apnode->a_ino.group, apnode->a_ino.mode, NULL, ap->a_accmode);
}

int
apfs_vop_getattr(void *v)
{
	struct vop_getattr_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct vattr *vap = ap->a_vap;
	struct apfsnode *apnode = VTOA(vp);

	printf("apfs_getattr: begin inode 0x%llx vnode type %d mode 0%o\n",
	    (unsigned long long)apnode->a_oid, vp->v_type,
	    apnode->a_ino.mode);
	vattr_null(vap);
	vap->va_type = vp->v_type;
	vap->va_mode = apnode->a_ino.mode;
	vap->va_nlink = apnode->a_ino.nlink;
	vap->va_uid = apnode->a_ino.owner;
	vap->va_gid = apnode->a_ino.group;
	vap->va_fsid = vp->v_mount->mnt_stat.f_fsidx.__fsid_val[0];
	vap->va_fileid = apnode->a_oid;
	vap->va_size = apnode->a_ino.uncompressed_size;
	vap->va_blocksize = apnode->a_amp->am_block_size;
	vap->va_bytes = vap->va_size;
	
	/* APFS timestamps are in nanoseconds since 1970-01-01 */
	vap->va_atime.tv_sec = apnode->a_ino.access_time / 1000000000;
	vap->va_atime.tv_nsec = apnode->a_ino.access_time % 1000000000;
	vap->va_mtime.tv_sec = apnode->a_ino.mod_time / 1000000000;
	vap->va_mtime.tv_nsec = apnode->a_ino.mod_time % 1000000000;
	vap->va_ctime.tv_sec = apnode->a_ino.change_time / 1000000000;
	vap->va_ctime.tv_nsec = apnode->a_ino.change_time % 1000000000;
	vap->va_birthtime.tv_sec = apnode->a_ino.create_time / 1000000000;
	vap->va_birthtime.tv_nsec = apnode->a_ino.create_time % 1000000000;

	printf("apfs_getattr: done inode 0x%llx type %d mode 0%o "
	    "size %llu nlink %llu uid %u gid %u\n",
	    (unsigned long long)apnode->a_oid, vap->va_type, vap->va_mode,
	    (unsigned long long)vap->va_size,
	    (unsigned long long)vap->va_nlink, (unsigned int)vap->va_uid,
	    (unsigned int)vap->va_gid);
	return 0;
}

int
apfs_vop_setattr(void *v)
{
	struct vop_setattr_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct vattr *vap = ap->a_vap;
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = apnode->a_amp;
	int error = 0;

	if (vp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;

	if (kauth_cred_geteuid(ap->a_cred) != 0) {
		if (vap->va_uid != (uid_t)VNOVAL || vap->va_gid != (gid_t)VNOVAL) {
			uid_t new_uid = vap->va_uid != (uid_t)VNOVAL ?
			    vap->va_uid : (uid_t)apnode->a_ino.owner;
			gid_t new_gid = vap->va_gid != (gid_t)VNOVAL ?
			    vap->va_gid : (gid_t)apnode->a_ino.group;

			error = genfs_can_chown(vp, ap->a_cred,
			    (uid_t)apnode->a_ino.owner,
			    (gid_t)apnode->a_ino.group, new_uid, new_gid);
			if (error != 0)
				return error;
		}

		if (vap->va_mode != (mode_t)VNOVAL) {
			error = genfs_can_chmod(vp, ap->a_cred,
			    (uid_t)apnode->a_ino.owner,
			    (gid_t)apnode->a_ino.group, vap->va_mode);
			if (error != 0)
				return error;
		}
	}

	if (vap->va_size != VNOVAL) {
		if (vp->v_type == VDIR)
			return EISDIR;
		error = apfs_truncate_file(amp, apnode, vap->va_size);
		if (error != 0)
			return error;
		uvm_vnp_setsize(vp, vap->va_size);
		vp->v_size = vap->va_size;
	}

	bool attr_changed = false;
	uint64_t old_owner = apnode->a_ino.owner;
	uint64_t old_group = apnode->a_ino.group;
	uint64_t old_mode = apnode->a_ino.mode;
	uint64_t old_atime = apnode->a_ino.access_time;
	uint64_t old_mtime = apnode->a_ino.mod_time;
	uint64_t old_ctime = apnode->a_ino.change_time;
	if (vap->va_uid != (uid_t)VNOVAL) {
		apnode->a_ino.owner = vap->va_uid;
		attr_changed = true;
	}
	if (vap->va_gid != (gid_t)VNOVAL) {
		apnode->a_ino.group = vap->va_gid;
		attr_changed = true;
	}
	if (vap->va_mode != (mode_t)VNOVAL) {
		apnode->a_ino.mode = (apnode->a_ino.mode & ~07777) | (vap->va_mode & 07777);
		attr_changed = true;
	}
	if (vap->va_atime.tv_sec != VNOVAL) {
		apnode->a_ino.access_time = (uint64_t)vap->va_atime.tv_sec * 1000000000ULL + vap->va_atime.tv_nsec;
		attr_changed = true;
	}
	if (vap->va_mtime.tv_sec != VNOVAL) {
		apnode->a_ino.mod_time = (uint64_t)vap->va_mtime.tv_sec * 1000000000ULL + vap->va_mtime.tv_nsec;
		attr_changed = true;
	}

	if (attr_changed) {
		struct timespec ts;
		nanotime(&ts);
		apnode->a_ino.change_time = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
		apfs_tx_t tx;
		error = apfs_tx_begin(amp, &tx);
		if (error == 0) {
			error = apfs_update_inode(&tx, apnode);
			if (error == 0)
				error = apfs_tx_commit(&tx);
			else
				apfs_tx_abort(&tx);
		}
		if (error != 0) {
			apnode->a_ino.owner = old_owner;
			apnode->a_ino.group = old_group;
			apnode->a_ino.mode = old_mode;
			apnode->a_ino.access_time = old_atime;
			apnode->a_ino.mod_time = old_mtime;
			apnode->a_ino.change_time = old_ctime;
		}
	}

	return error;
}

int
apfs_vop_read(void *v)
{
	struct vop_read_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = apnode->a_amp;
	j_extent_key_t key, found_key;
	j_phys_ext_val_t val;
	size_t val_len;
	struct buf *bp;
	int error = 0;

	if (vp->v_type != VREG)
		return EISDIR;

	while (uio->uio_resid > 0 && uio->uio_offset < apnode->a_ino.uncompressed_size) {
		key.obj_id_and_type = htole64(APFS_KEY(apnode->a_oid,
		    APFS_TYPE_EXTENT));
		key.logical_addr = htole64(uio->uio_offset);

		error = apfs_btree_search(amp,
		    le64toh(amp->am_sb.apfs_omap_oid),
		    le64toh(amp->am_sb.apfs_root_tree_oid), &key,
		    sizeof(key), &val, sizeof(val), &found_key,
		    sizeof(found_key), &val_len);
		if (error != 0 && error != ENOENT)
			break;
		if (error == ENOENT) {
			/* Hole */
			size_t n = MIN(uio->uio_resid, amp->am_block_size - (uio->uio_offset % amp->am_block_size));
			char zero[512];
			memset(zero, 0, sizeof(zero));
			while (n > 0) {
				size_t m = MIN(n, sizeof(zero));
				error = uiomove(zero, m, uio);
				if (error) break;
				n -= m;
			}
			if (error) break;
			continue;
		}

		uint64_t extent_len = le64toh(val.len_and_flags) &
		    EXTENT_LEN_MASK;
		uint64_t extent_start = le64toh(found_key.logical_addr);
		uint64_t phys_addr = le64toh(val.phys_addr);
		if (uio->uio_offset < extent_start ||
		    uio->uio_offset >= extent_start + extent_len) {
			/* Offset not covered by this extent, must be a hole */
			size_t n = MIN(uio->uio_resid, amp->am_block_size - (uio->uio_offset % amp->am_block_size));
			char zero[512];
			memset(zero, 0, sizeof(zero));
			while (n > 0) {
				size_t m = MIN(n, sizeof(zero));
				error = uiomove(zero, m, uio);
				if (error) break;
				n -= m;
			}
			if (error) break;
			continue;
		}

		/* Read from extent */
		uint64_t block_off = uio->uio_offset - extent_start;
		uint64_t phys_block = phys_addr +
		    (block_off / amp->am_block_size);
		size_t off_in_block = block_off % amp->am_block_size;
		size_t n = MIN(uio->uio_resid, amp->am_block_size - off_in_block);
		n = MIN(n, extent_start + extent_len - uio->uio_offset);

		error = apfs_bread(amp, phys_block, &bp);
		if (error) break;

		error = uiomove((uint8_t *)bp->b_data + off_in_block, n, uio);
		brelse(bp, 0);
		if (error) break;
	}

	return error;
}

int
apfs_vop_write(void *v)
{
	struct vop_write_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = apnode->a_amp;
	struct mount *mp = vp->v_mount;
	struct buf *bp;
	apfs_tx_t tx;
	int error = 0;
	int ioflag = ap->a_ioflag;

	if (mp->mnt_flag & MNT_RDONLY)
		return EROFS;

	if (vp->v_type != VREG)
		return EISDIR;

	if (uio->uio_resid == 0)
		return 0;

	if (ioflag & IO_APPEND)
		uio->uio_offset = apnode->a_ino.uncompressed_size;

	APFS_TRACE("vop_write begin inode=0x%llx offset=%lld resid=%zu\n",
	    (unsigned long long)apnode->a_oid, (long long)uio->uio_offset,
	    uio->uio_resid);
	error = apfs_tx_begin(amp, &tx);
	if (error != 0) {
		APFS_TRACE("vop_write tx_begin error=%d\n", error);
		return error;
	}

	oid_t root_tree_oid = le64toh(amp->am_sb.apfs_root_tree_oid);
	uint32_t bs = amp->am_block_size;
	off_t start_off = uio->uio_offset;
	uint32_t head_off = start_off % bs;
	uint64_t first_block = (uint64_t)(start_off - head_off);
	uint64_t end_off = (uint64_t)start_off + uio->uio_resid;
	uint64_t nblocks = (end_off - first_block + bs - 1) / bs;
	uint64_t old_size = apnode->a_ino.uncompressed_size;
	uint64_t new_size = old_size;
	uint64_t old_mod_time = apnode->a_ino.mod_time;
	uint64_t old_change_time = apnode->a_ino.change_time;
	apfs_paddr_t run_paddr = 0;
	uint64_t i;

	if (end_off > new_size)
		new_size = end_off;

	error = apfs_tx_alloc_block(&tx, nblocks, &run_paddr);
	if (error != 0) {
		APFS_TRACE("vop_write alloc inode=0x%llx error=%d\n",
		    (unsigned long long)apnode->a_oid, error);
		apfs_tx_abort(&tx);
		return error;
	}

	for (i = 0; i < nblocks; i++) {
		uint64_t block_logical = first_block + i * bs;
		uint32_t off_in_block = (i == 0) ? head_off : 0;
		uint32_t bytes_to_write = bs - off_in_block;
		apfs_paddr_t old_paddr = 0;
		struct buf *old_bp;

		if (bytes_to_write > uio->uio_resid)
			bytes_to_write = uio->uio_resid;

		error = apfs_getblk(amp, run_paddr + i, &bp);
		if (error != 0)
			break;

		if (off_in_block != 0 || bytes_to_write < bs) {
			error = apfs_extent_lookup(amp, root_tree_oid,
			    apnode->a_oid, block_logical, &old_paddr);
			if (error == 0) {
				error = apfs_bread(amp, old_paddr, &old_bp);
				if (error == 0) {
					/*
					 * Bytes past the old end of file are
					 * not data, whatever the old block
					 * holds there: they read as zero.
					 */
					uint32_t keep = apfs_block_data_end(bs,
					    old_size, block_logical);

					memcpy(bp->b_data, old_bp->b_data, keep);
					memset((uint8_t *)bp->b_data + keep, 0,
					    bs - keep);
					brelse(old_bp, 0);
				}
			} else if (error == ENOENT) {
				memset(bp->b_data, 0, bs);
				error = 0;
			}
			if (error != 0) {
				brelse(bp, 0);
				break;
			}
		}

		error = uiomove((uint8_t *)bp->b_data + off_in_block,
		    bytes_to_write, uio);
		if (error != 0) {
			brelse(bp, 0);
			break;
		}

		error = apfs_bwrite(amp, run_paddr + i, bp);
		if (error != 0)
			break;
	}

	if (error == 0)
		error = apfs_extent_replace(&tx, apnode->a_oid, first_block,
		    nblocks * bs, run_paddr);

	if (error != 0) {
		apfs_tx_abort(&tx);
		return error;
	}

	struct timespec ts;
	nanotime(&ts);
	uint64_t now_ns = (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
	apnode->a_ino.uncompressed_size = new_size;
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
		APFS_TRACE("vop_write tx_commit error=%d\n", error);
		apnode->a_ino.uncompressed_size = old_size;
		apnode->a_ino.mod_time = old_mod_time;
		apnode->a_ino.change_time = old_change_time;
		return error;
	}

	uvm_vnp_setsize(vp, apnode->a_ino.uncompressed_size);
	vp->v_size = apnode->a_ino.uncompressed_size;

	APFS_TRACE("vop_write complete inode=0x%llx size=%llu\n",
	    (unsigned long long)apnode->a_oid,
	    (unsigned long long)apnode->a_ino.uncompressed_size);
	return 0;
}

int
apfs_vop_fsync(void *v)
{
	struct vop_fsync_args *ap = v;
	struct vnode *vp = ap->a_vp;

	if (vp->v_mount->mnt_flag & MNT_RDONLY)
		return 0;

	return apfs_vfsops_sync(vp->v_mount, ap->a_flags, ap->a_cred);
}

int
apfs_vop_remove(void *v)
{
	struct vop_remove_v3_args *ap = v;
	struct vnode *dvp = ap->a_dvp;
	struct vnode *vp = ap->a_vp;
	struct componentname *cnp = ap->a_cnp;
	struct apfsnode *dnode = VTOA(dvp);
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = dnode->a_amp;
	char name_buf[256];
	int error;

	/*
	 * VOP_REMOVE consumes vp (WILLPUT): every exit must release its lock
	 * and reference, as ufs_remove and tmpfs_remove do.
	 */
	if (dvp->v_mount->mnt_flag & MNT_RDONLY) {
		error = EROFS;
		goto out;
	}

	if (cnp->cn_namelen >= sizeof(name_buf)) {
		error = ENAMETOOLONG;
		goto out;
	}

	memcpy(name_buf, cnp->cn_nameptr, cnp->cn_namelen);
	name_buf[cnp->cn_namelen] = '\0';

	error = apfs_remove_file(amp, dnode->a_oid, name_buf, apnode->a_oid);
	if (error == 0) {
		if (apnode->a_ino.nlink > 0)
			apnode->a_ino.nlink--;
		ap->ctx_vp_new_nlink = apnode->a_ino.nlink;
	} else {
		printf("apfs: DATA NOT WRITTEN: remove of '%s' (inode 0x%llx) "
		    "failed error=%d\n", name_buf,
		    (unsigned long long)apnode->a_oid, error);
	}
out:
	if (dvp == vp)
		vrele(vp);
	else
		vput(vp);
	return error;
}

int
apfs_vop_mkdir(void *v)
{
	struct vop_mkdir_v3_args *ap = v;
	struct vnode *dvp = ap->a_dvp;
	struct vnode **vpp = ap->a_vpp;
	struct componentname *cnp = ap->a_cnp;
	struct vattr *vap = ap->a_vap;
	struct apfsnode *dnode = VTOA(dvp);
	struct apfsmount *amp = dnode->a_amp;
	oid_t new_ino_oid;
	char name_buf[256];
	int error;

	if (dvp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;

	if (cnp->cn_namelen >= sizeof(name_buf))
		return ENAMETOOLONG;

	memcpy(name_buf, cnp->cn_nameptr, cnp->cn_namelen);
	name_buf[cnp->cn_namelen] = '\0';

	error = apfs_create_dir(amp, dnode->a_oid, name_buf, vap->va_mode,
	    vap->va_uid, vap->va_gid, &new_ino_oid);
	if (error != 0)
		return error;

	ino_t ino = (ino_t)new_ino_oid;
	error = vcache_get(dvp->v_mount, &ino, sizeof(ino), vpp);
	if (error != 0)
		return error;

	return 0;
}

int
apfs_vop_rmdir(void *v)
{
	struct vop_rmdir_v2_args *ap = v;
	struct vnode *dvp = ap->a_dvp;
	struct vnode *vp = ap->a_vp;
	struct componentname *cnp = ap->a_cnp;
	struct apfsnode *dnode = VTOA(dvp);
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = dnode->a_amp;
	char name_buf[256];
	int error;

	/* VOP_RMDIR consumes vp (WILLPUT), as VOP_REMOVE does. */
	if (dvp->v_mount->mnt_flag & MNT_RDONLY) {
		error = EROFS;
		goto out;
	}

	if (cnp->cn_namelen >= sizeof(name_buf)) {
		error = ENAMETOOLONG;
		goto out;
	}

	memcpy(name_buf, cnp->cn_nameptr, cnp->cn_namelen);
	name_buf[cnp->cn_namelen] = '\0';

	error = apfs_remove_dir(amp, dnode->a_oid, name_buf, apnode->a_oid);
	if (error != 0)
		printf("apfs: DATA NOT WRITTEN: rmdir of '%s' (inode 0x%llx) "
		    "failed error=%d\n", name_buf,
		    (unsigned long long)apnode->a_oid, error);
out:
	if (dvp == vp)
		vrele(vp);
	else
		vput(vp);
	return error;
}

struct apfs_readdir_ctx {
	struct uio *uio;
	oid_t dir_oid;
	int count;
	int skip;
	bool past_dir;
};

static int
apfs_readdir_cb(void *arg, const void *k, size_t klen, const void *v, size_t vlen)
{
	struct apfs_readdir_ctx *ctx = arg;
	const j_drec_key_t *key = k;
	const j_drec_val_t *val = v;
	struct dirent de;
	uint32_t name_len;
	const char *name;
	size_t namelen;
	uint64_t key_word;
	uint64_t key_oid;
	uint32_t key_type;
	off_t cookie;
	int error;

	if (klen < sizeof(key_word)) {
		printf("apfs_readdir_cb: short record key len %zu (min %zu)\n",
		    klen, sizeof(key_word));
		return EINVAL;
	}
	key_word = le64toh(key->obj_id_and_type);
	key_oid = key_word & OBJ_ID_MASK;
	key_type = (key_word & OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT;
	if (key_oid > ctx->dir_oid ||
	    (key_oid == ctx->dir_oid && key_type > APFS_TYPE_DIR_REC)) {
		ctx->past_dir = true;
		return EJUSTRETURN;
	}
	if (key_oid != ctx->dir_oid || key_type != APFS_TYPE_DIR_REC)
		return 0;
	if (klen < sizeof(*key) || vlen < APFS_DREC_VAL_BASE_SIZE) {
		printf("apfs_readdir_cb: short record key len %zu (min %zu) "
		    "value len %zu (min %zu)\n", klen, sizeof(*key), vlen,
		    (size_t)APFS_DREC_VAL_BASE_SIZE);
		return EINVAL;
	}
	printf("apfs_readdir_cb: key len %zu value len %zu skip %d "
	    "offset %lld resid %zu\n", klen, vlen, ctx->skip,
	    (long long)ctx->uio->uio_offset, ctx->uio->uio_resid);
	if (ctx->skip > 0) {
		ctx->skip--;
		ctx->uio->uio_offset++;
		return 0;
	}

	error = apfs_drec_key_name(k, klen, &name, &namelen);
	if (error != 0 || namelen + 1 >= sizeof(de.d_name)) {
		printf("apfs_readdir_cb: invalid name key len %zu raw "
		    "name/hash 0x%x\n", klen,
		    le32toh(key->name_len_and_hash));
		return error != 0 ? error : ENAMETOOLONG;
	}
	name_len = (uint32_t)namelen + 1;
	printf("apfs_readdir_cb: record parent 0x%llx type 0x%llx "
	    "name length %u file id 0x%llx flags 0x%x\n",
	    (unsigned long long)(le64toh(key->obj_id_and_type) & OBJ_ID_MASK),
	    (unsigned long long)((le64toh(key->obj_id_and_type) &
	    OBJ_TYPE_MASK) >> OBJ_TYPE_SHIFT),
	    name_len, (unsigned long long)le64toh(val->file_id),
	    le16toh(val->flags));
	memset(&de, 0, sizeof(de));
	de.d_fileno = le64toh(val->file_id);
	de.d_namlen = name_len - 1;
	de.d_type = DT_UNKNOWN; /* Could be derived from val->flags */
	
	size_t name_to_copy = de.d_namlen;
	memcpy(de.d_name, name, name_to_copy);
	de.d_name[name_to_copy] = '\0';
	de.d_reclen = _DIRENT_SIZE(&de);

	if (ctx->uio->uio_resid < de.d_reclen) {
		printf("apfs_readdir_cb: buffer full for '%.*s' need %u "
		    "have %zu\n", (int)name_to_copy, de.d_name,
		    de.d_reclen, ctx->uio->uio_resid);
		return EJUSTRETURN; /* Stop iteration, but not an error */
	}

	printf("apfs_readdir_cb: emitting '%.*s' reclen %u offset %lld "
	    "resid %zu\n", (int)name_to_copy, de.d_name, de.d_reclen,
	    (long long)ctx->uio->uio_offset, ctx->uio->uio_resid);
	cookie = ctx->uio->uio_offset;
	error = uiomove(&de, de.d_reclen, ctx->uio);
	if (error) {
		printf("apfs_readdir_cb: uiomove for '%.*s' failed: %d\n",
		    (int)name_to_copy, de.d_name, error);
		return error;
	}

	ctx->count++;
	ctx->uio->uio_offset = cookie + 1;
	printf("apfs_readdir_cb: emitted '%.*s' new offset %lld "
	    "resid %zu\n", (int)name_to_copy, de.d_name,
	    (long long)ctx->uio->uio_offset, ctx->uio->uio_resid);
	return 0;
}

int
apfs_vop_readdir(void *v)
{
	struct vop_readdir_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfsnode *apnode = VTOA(vp);
	struct dirent de;
	int error = 0;

	if (vp->v_type != VDIR)
		return ENOTDIR;
	if (uio->uio_offset < 0)
		return EINVAL;
	if (ap->a_eofflag != NULL)
		*ap->a_eofflag = 0;
	printf("apfs_readdir: dir 0x%llx offset %lld resid %zu "
	    "uio_rw %d\n", (unsigned long long)apnode->a_oid,
	    (long long)uio->uio_offset, uio->uio_resid, uio->uio_rw);

	/* 1. Handle . and .. */
	if (uio->uio_offset == 0) {
		memset(&de, 0, sizeof(de));
		de.d_fileno = apnode->a_oid;
		de.d_type = DT_DIR;
		de.d_namlen = 1;
		strlcpy(de.d_name, ".", sizeof(de.d_name));
		de.d_reclen = _DIRENT_SIZE(&de);
		if (uio->uio_resid < de.d_reclen) {
			printf("apfs_readdir: no space for dot entry need %u "
			    "have %zu\n", de.d_reclen, uio->uio_resid);
			return 0;
		}
		printf("apfs_readdir: emitting dot entry reclen %u\n",
		    de.d_reclen);
		error = uiomove(&de, de.d_reclen, uio);
		if (error) {
			printf("apfs_readdir: dot uiomove failed: %d\n", error);
			return error;
		}
		uio->uio_offset = 1;
		printf("apfs_readdir: emitted dot new offset %lld resid %zu\n",
		    (long long)uio->uio_offset, uio->uio_resid);
	}
	if (uio->uio_offset == 1) {
		memset(&de, 0, sizeof(de));
		de.d_fileno = apnode->a_ino.parent_id;
		de.d_type = DT_DIR;
		de.d_namlen = 2;
		strlcpy(de.d_name, "..", sizeof(de.d_name));
		de.d_reclen = _DIRENT_SIZE(&de);
		if (uio->uio_resid < de.d_reclen) {
			printf("apfs_readdir: no space for dotdot entry need %u "
			    "have %zu\n", de.d_reclen, uio->uio_resid);
			return 0;
		}
		printf("apfs_readdir: emitting dotdot entry reclen %u\n",
		    de.d_reclen);
		error = uiomove(&de, de.d_reclen, uio);
		if (error) {
			printf("apfs_readdir: dotdot uiomove failed: %d\n",
			    error);
			return error;
		}
		uio->uio_offset = 2;
		printf("apfs_readdir: emitted dotdot new offset %lld resid "
		    "%zu\n", (long long)uio->uio_offset, uio->uio_resid);
	}

	/* 2. Iterate B-tree for DRECs */
	struct apfs_readdir_ctx ctx;
	ctx.uio = uio;
	ctx.dir_oid = apnode->a_oid;
	ctx.count = 0;
	ctx.skip = uio->uio_offset > 2 ? uio->uio_offset - 2 : 0;
	ctx.past_dir = false;

	j_drec_key_t start_key;
	memset(&start_key, 0, sizeof(start_key));
	start_key.obj_id_and_type = htole64(APFS_KEY(apnode->a_oid,
	    APFS_TYPE_DIR_REC));
	printf("apfs_readdir: starting tree iteration dir 0x%llx "
	    "offset %lld skip %d key 0x%llx\n",
	    (unsigned long long)apnode->a_oid, (long long)uio->uio_offset,
	    ctx.skip, (unsigned long long)le64toh(
	    start_key.obj_id_and_type));

	error = apfs_btree_iterate(apnode->a_amp,
	    le64toh(apnode->a_amp->am_sb.apfs_omap_oid),
	    le64toh(apnode->a_amp->am_sb.apfs_root_tree_oid), &start_key,
	    sizeof(start_key), apfs_readdir_cb, &ctx);

	if (error == EJUSTRETURN) {
		error = 0;
		if (ctx.past_dir && ap->a_eofflag != NULL)
			*ap->a_eofflag = 1;
	} else if (error == 0 && ap->a_eofflag != NULL) {
		*ap->a_eofflag = 1;
	}
	printf("apfs_readdir: dir 0x%llx done error %d emitted %d "
	    "offset %lld resid %zu\n", (unsigned long long)apnode->a_oid,
	    error, ctx.count, (long long)uio->uio_offset, uio->uio_resid);

	return error;
}

int
apfs_vop_inactive(void *v)
{
	struct vop_inactive_v2_args *ap = v;

	*ap->a_recycle = false;
	return 0;
}

int
apfs_vop_reclaim(void *v)
{
	struct vop_reclaim_v2_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct apfsnode *apnode = vp->v_data;

	VOP_UNLOCK(vp);
	if (apnode) {
		genfs_node_destroy(vp);
		kmem_free(apnode, sizeof(*apnode));
	}
	vp->v_data = NULL;

	return 0;
}

int
apfs_vop_strategy(void *v)
{
	struct vop_strategy_args *ap = v;
	struct buf *bp = ap->a_bp;
	struct vnode *vp = ap->a_vp;
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = apnode->a_amp;
	int error;

	if (vp->v_type == VBLK || vp->v_type == VCHR)
		panic("apfs_strategy: spec");

	if (bp->b_bcount == 0) {
		biodone(bp);
		return 0;
	}

	if (bp->b_blkno == bp->b_lblkno) {
		struct vnode *devvp;
		error = VOP_BMAP(vp, bp->b_lblkno, &devvp, &bp->b_blkno, NULL);
		if (error) {
			bp->b_error = error;
			biodone(bp);
			return error;
		}
		if (bp->b_blkno == (daddr_t)-1) {
			clrbuf(bp);
			biodone(bp);
			return 0;
		}
	}

	return VOP_STRATEGY(amp->am_devvp, bp);
}

int
apfs_vop_bmap(void *v)
{
	struct vop_bmap_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = apnode->a_amp;
	j_extent_key_t key, found_key;
	j_phys_ext_val_t val;
	size_t val_len;
	int error;

	if (ap->a_vpp)
		*ap->a_vpp = amp->am_devvp;
	
	if (ap->a_bnp == NULL)
		return 0;

	key.obj_id_and_type = htole64(APFS_KEY(apnode->a_oid,
	    APFS_TYPE_EXTENT));
	key.logical_addr = htole64(
	    (uint64_t)ap->a_bn * amp->am_block_size);

	error = apfs_btree_search(amp,
	    le64toh(amp->am_sb.apfs_omap_oid),
	    le64toh(amp->am_sb.apfs_root_tree_oid), &key, sizeof(key),
	    &val, sizeof(val), &found_key, sizeof(found_key), &val_len);
	if (error) {
		*ap->a_bnp = -1; /* Hole */
		return 0;
	}

	uint64_t extent_len = le64toh(val.len_and_flags) & EXTENT_LEN_MASK;
	uint64_t logical_addr = le64toh(key.logical_addr);
	uint64_t extent_start = le64toh(found_key.logical_addr);
	uint64_t phys_addr = le64toh(val.phys_addr);
	if (logical_addr < extent_start ||
	    logical_addr >= extent_start + extent_len) {
		*ap->a_bnp = -1;
		return 0;
	}

	*ap->a_bnp = ((phys_addr + (logical_addr - extent_start) /
	    amp->am_block_size)
	    << (amp->am_block_shift - DEV_BSHIFT)) + amp->am_part_sectors;
	
	if (ap->a_runp) {
		*ap->a_runp = (extent_len - (key.logical_addr - found_key.logical_addr)) / amp->am_block_size - 1;
	}

	return 0;
}

int
apfs_vop_symlink(void *v)
{
	struct vop_symlink_v3_args *ap = v;
	struct vnode *dvp = ap->a_dvp;
	struct vnode **vpp = ap->a_vpp;
	struct componentname *cnp = ap->a_cnp;
	struct vattr *vap = ap->a_vap;
	const char *target = ap->a_target;
	struct apfsnode *dnode = VTOA(dvp);
	struct apfsmount *amp = dnode->a_amp;
	char name_buf[APFS_MODIFIED_NAMELEN + 1];
	oid_t new_ino_oid;
	int error;

	if (dvp->v_mount->mnt_flag & MNT_RDONLY)
		return EROFS;

	if (cnp->cn_namelen > APFS_MODIFIED_NAMELEN)
		return ENAMETOOLONG;

	memcpy(name_buf, cnp->cn_nameptr, cnp->cn_namelen);
	name_buf[cnp->cn_namelen] = '\0';

	error = apfs_create_symlink(amp, dnode->a_oid, name_buf, target,
	    vap->va_uid, vap->va_gid, &new_ino_oid);
	if (error != 0)
		return error;

	if (vpp != NULL) {
		error = VFS_VGET(dvp->v_mount, new_ino_oid, 0, vpp);
		if (error == 0 && *vpp != NULL)
			VOP_UNLOCK(*vpp);
	}

	return error;
}

int
apfs_vop_readlink(void *v)
{
	struct vop_readlink_args *ap = v;
	struct vnode *vp = ap->a_vp;
	struct uio *uio = ap->a_uio;
	struct apfsnode *apnode = VTOA(vp);
	struct apfsmount *amp = apnode->a_amp;
	j_extent_key_t key, found_key;
	j_phys_ext_val_t val;
	size_t val_len;
	struct buf *bp;
	int error;

	if (vp->v_type != VLNK)
		return EINVAL;

	key.obj_id_and_type = htole64(APFS_KEY(apnode->a_oid, APFS_TYPE_EXTENT));
	key.logical_addr = htole64(0);

	error = apfs_btree_search(amp,
	    le64toh(amp->am_sb.apfs_omap_oid),
	    le64toh(amp->am_sb.apfs_root_tree_oid), &key,
	    sizeof(key), &val, sizeof(val), &found_key,
	    sizeof(found_key), &val_len);
	if (error != 0)
		return error;

	uint64_t phys_addr = le64toh(val.phys_addr);
	size_t len = apnode->a_ino.uncompressed_size;
	if (len > uio->uio_resid)
		len = uio->uio_resid;

	error = apfs_bread(amp, phys_addr, &bp);
	if (error != 0)
		return error;

	error = uiomove(bp->b_data, len, uio);
	brelse(bp, 0);
	return error;
}

int
apfs_vop_rename(void *v)
{
	struct vop_rename_args *ap = v;
	struct vnode *fdvp = ap->a_fdvp;
	struct vnode *fvp = ap->a_fvp;
	struct componentname *fcnp = ap->a_fcnp;
	struct vnode *tdvp = ap->a_tdvp;
	struct vnode *tvp = ap->a_tvp;
	struct componentname *tcnp = ap->a_tcnp;
	struct apfsnode *fdnode = VTOA(fdvp);
	struct apfsnode *tdnode = VTOA(tdvp);
	struct apfsnode *fnode = VTOA(fvp);
	struct apfsnode *tnode = tvp ? VTOA(tvp) : NULL;
	struct apfsmount *amp = fdnode->a_amp;
	char from_name[APFS_MODIFIED_NAMELEN + 1];
	char to_name[APFS_MODIFIED_NAMELEN + 1];
	int error = 0;

	if (fvp->v_mount != tdvp->v_mount || (tvp && fvp->v_mount != tvp->v_mount)) {
		error = EXDEV;
		goto out;
	}

	if (fcnp->cn_namelen > APFS_MODIFIED_NAMELEN || tcnp->cn_namelen > APFS_MODIFIED_NAMELEN) {
		error = ENAMETOOLONG;
		goto out;
	}

	memcpy(from_name, fcnp->cn_nameptr, fcnp->cn_namelen);
	from_name[fcnp->cn_namelen] = '\0';
	memcpy(to_name, tcnp->cn_nameptr, tcnp->cn_namelen);
	to_name[tcnp->cn_namelen] = '\0';

	if (tvp != NULL) {
		if (fvp->v_type == VDIR && tvp->v_type != VDIR) {
			error = ENOTDIR;
			goto out;
		}
		if (fvp->v_type != VDIR && tvp->v_type == VDIR) {
			error = EISDIR;
			goto out;
		}
	}

	error = apfs_rename_file(amp, fdnode->a_oid, from_name,
	    tdnode->a_oid, to_name, fnode, tnode);

out:
	if (tdvp == tvp)
		vrele(tdvp);
	else
		vput(tdvp);
	if (tvp)
		vput(tvp);
	vrele(fdvp);
	vrele(fvp);
	return error;
}
