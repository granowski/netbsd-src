/*	$NetBSD$	*/
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/endian.h>
#include <sys/kmem.h>
#include <fs/apfs/apfs.h>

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
/* APFS_NAME_HELPERS_END */

