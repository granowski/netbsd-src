/*	$NetBSD$	*/

/*
 * Host-side test of the APFS directory key and name helpers.
 *
 * The code under test is not copied here. run_t_names.sh cuts the helpers
 * out of sys/fs/apfs/apfs_name.c, apfs_subr.c and apfs_vnops.c (between
 * their respective markers) and this file includes the result, so the test
 * exercises the real functions. The kernel
 * facilities they use are replaced by hoststub/hoststub.h.
 *
 * Vectors marked "macOS" were decoded from a case-sensitive volume that
 * macOS formatted (incompatible features 0x8) and from a case-insensitive
 * one (0x1). Vectors marked "unverified" follow the Apple reference only.
 */

#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"

#include "../../../sys/fs/apfs/apfs_unicode.c"

#include "names_hash.inc"
#include "names_helpers.inc"
#include "key_helpers.inc"

static int failures;
static int checks;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);	\
	}								\
} while (0)

static struct apfsmount *
mount_with(uint64_t incompat)
{
	struct apfsmount *amp = calloc(1, sizeof(*amp));

	if (amp == NULL)
		abort();
	amp->am_sb.apfs_incompatible_features = htole64(incompat);
	apfs_name_mode_init(amp);
	return amp;
}

static uint32_t
key_word(const void *key)
{
	const j_drec_key_t *k = key;

	return le32toh(k->name_len_and_hash);
}

static int
build(const struct apfsmount *amp, oid_t parent, const char *name,
    void **keyp, size_t *lenp)
{
	return apfs_drec_key_build(amp, parent, name, strlen(name), keyp, lenp);
}

static int
cmp_names(const struct apfsmount *amp, oid_t pa, const char *a, oid_t pb,
    const char *b)
{
	void *ka, *kb;
	size_t la, lb;
	int r;

	CHECK(build(amp, pa, a, &ka, &la) == 0);
	CHECK(build(amp, pb, b, &kb, &lb) == 0);
	CHECK(apfs_key_compare(amp, APFS_TYPE_DIR_REC, ka, la, kb, lb,
	    0, &r) == 0);
	kmem_free(ka, la);
	kmem_free(kb, lb);
	return r;
}

static void
test_bad_keys(void)
{
	struct apfsmount *amp = mount_with(0);
	omap_key_t om = { 0 };
	j_extent_key_t ex = { 0 };
	j_drec_key_t dr = { 0 };
	uint8_t raw[sizeof(j_drec_key_t) + 3] = { 0 };
	j_drec_key_t *bad = (j_drec_key_t *)(raw + 1);
	uint8_t snap_a[12] = { 0 }, snap_b[12] = { 0 };
	uint64_t snap_header = htole64(APFS_KEY(OBJ_ID_MASK, APFS_TYPE_SNAP_NAME));
	int order;

	memcpy(snap_a, &snap_header, sizeof(snap_header));
	memcpy(snap_b, &snap_header, sizeof(snap_header));
	snap_a[8] = snap_b[8] = 2;
	snap_a[10] = 'a';
	snap_b[10] = 'b';
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, snap_a, sizeof(snap_a),
	    snap_b, sizeof(snap_b), 0, &order) == EOPNOTSUPP);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, snap_a, sizeof(snap_a),
	    snap_a, sizeof(snap_a), 0, &order) == EOPNOTSUPP);
	ex.obj_id_and_type = htole64(APFS_KEY(1, APFS_TYPE_EXTENT));
	dr.obj_id_and_type = htole64(APFS_KEY(1, APFS_TYPE_DIR_REC));
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &ex, sizeof(ex),
	    snap_a, sizeof(snap_a), 0, &order) == 0 && order < 0);
	CHECK(apfs_key_compare(amp, OBJ_OMAP, &om, sizeof(om) - 1,
	    &om, sizeof(om), 0, &order) == EINVAL);
	CHECK(apfs_key_compare(amp, OBJ_OMAP, &om, sizeof(om),
	    &om, sizeof(om) - 1, 0, &order) == EINVAL);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &ex, 7, &ex,
	    sizeof(ex), 0, &order) == EINVAL);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &ex, sizeof(ex) - 1,
	    &ex, sizeof(ex), 0, &order) == EINVAL);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &dr, sizeof(dr),
	    &dr, sizeof(dr), 0, &order) == EINVAL);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &dr, sizeof(dr),
	    &dr, sizeof(dr), 3, &order) == 0 && order == 0);
	dr.name_len_and_hash = htole32(10);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &dr, sizeof(dr),
	    &dr, sizeof(dr), 3, &order) == EINVAL);
	bad->obj_id_and_type = htole64(APFS_KEY(2, APFS_TYPE_DIR_REC));
	bad->name_len_and_hash = htole32(2 | (4 << DREC_HASH_SHIFT));
	bad->name[0] = 'x';
	bad->name[1] = 'y';
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &ex, sizeof(ex),
	    bad, sizeof(*bad) + 2, 0, &order) == EINVAL);
	bad->name[1] = 0;
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &ex, sizeof(ex),
	    bad, sizeof(*bad) + 2, 0, &order) == 0 && order < 0);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, bad, sizeof(*bad) + 1,
	    &ex, sizeof(ex), 0, &order) == EINVAL);
	CHECK(apfs_key_compare(amp, OBJ_FSTREE, &ex, sizeof(ex),
	    &dr, sizeof(dr), 2, &order) == EINVAL);
	free(amp);
}

static void
test_mode(void)
{
	struct apfsmount *amp;

	/* Case-insensitive reference image: incompatible features 0x1. */
	amp = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE);
	CHECK(amp->am_name_casefold);
	CHECK(amp->am_name_nfd);
	free(amp);

	/* macOS case-sensitive volume: incompatible features 0x8. */
	amp = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	CHECK(!amp->am_name_casefold);
	CHECK(amp->am_name_nfd);
	free(amp);

	amp = mount_with(0);
	CHECK(!amp->am_name_casefold);
	free(amp);

	amp = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE |
	    APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	CHECK(amp->am_name_casefold);
	free(amp);
}

static void
test_key_vectors(void)
{
	struct apfsmount *ci = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE);
	struct apfsmount *cs = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	void *key;
	size_t len;
	const j_drec_key_t *k;

	/* macOS: lower-case names hash the same on both volume kinds. */
	CHECK(build(cs, 1, "root", &key, &len) == 0);
	CHECK(key_word(key) == 0xb671e405);
	kmem_free(key, len);
	CHECK(build(ci, 1, "root", &key, &len) == 0);
	CHECK(key_word(key) == 0xb671e405);
	kmem_free(key, len);

	CHECK(build(cs, 1, "private-dir", &key, &len) == 0);
	CHECK(key_word(key) == 0xaca68c0c);
	kmem_free(key, len);
	CHECK(build(ci, 1, "private-dir", &key, &len) == 0);
	CHECK(key_word(key) == 0xaca68c0c);
	kmem_free(key, len);

	/* macOS case-sensitive: the stored hash is of the unfolded name. */
	CHECK(build(cs, 2, ".Spotlight-V100", &key, &len) == 0);
	CHECK(key_word(key) == 0xb2b7e010);
	CHECK((key_word(key) >> DREC_HASH_SHIFT) == 0x2cadf8);
	CHECK((key_word(key) & DREC_NLEN_MASK) == 16);
	kmem_free(key, len);

	CHECK(build(cs, 2, ".fseventsd", &key, &len) == 0);
	CHECK(key_word(key) == 0x9cbe140b);
	CHECK((key_word(key) >> DREC_HASH_SHIFT) == 0x272f85);
	kmem_free(key, len);

	/* Folding the same name gives another hash (0x8b785). */
	CHECK(build(ci, 2, ".Spotlight-V100", &key, &len) == 0);
	CHECK((key_word(key) >> DREC_HASH_SHIFT) == 0x8b785);
	kmem_free(key, len);

	/* Layout: header, 32-bit length and hash word, name at offset 12. */
	CHECK(build(cs, 5, "abc", &key, &len) == 0);
	k = key;
	CHECK(len == 12 + 4);
	CHECK(le64toh(k->obj_id_and_type) == APFS_KEY(5, APFS_TYPE_DIR_REC));
	CHECK(memcmp((const uint8_t *)key + 12, "abc\0", 4) == 0);
	kmem_free(key, len);

	free(ci);
	free(cs);
}

static void
test_key_roundtrip(void)
{
	struct apfsmount *amp = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	char longname[300];
	void *key;
	size_t len, namelen;
	const char *name;

	CHECK(build(amp, 7, "hello.txt", &key, &len) == 0);
	CHECK(apfs_drec_key_name(key, len, &name, &namelen) == 0);
	CHECK(namelen == 9);
	CHECK(memcmp(name, "hello.txt", 9) == 0);
	CHECK(name == (const char *)key + 12);
	kmem_free(key, len);

	/* The longest legal name: 254 bytes plus the NUL. */
	memset(longname, 'a', sizeof(longname));
	longname[254] = '\0';
	CHECK(build(amp, 7, longname, &key, &len) == 0);
	CHECK(len == 12 + 255);
	CHECK(apfs_drec_key_name(key, len, &name, &namelen) == 0);
	CHECK(namelen == 254);
	kmem_free(key, len);

	/* The largest the length field can hold: 1022 bytes plus the NUL. */
	{
		char *big = malloc(2000);

		CHECK(big != NULL);
		memset(big, 'b', 2000);
		big[1022] = '\0';
		CHECK(build(amp, 7, big, &key, &len) == 0);
		CHECK(apfs_drec_key_name(key, len, &name, &namelen) == 0);
		CHECK(namelen == 1022);
		kmem_free(key, len);
		big[1022] = 'b';
		big[1023] = '\0';
		CHECK(build(amp, 7, big, &key, &len) == ENAMETOOLONG);
		free(big);
	}

	/* Bad input. */
	CHECK(apfs_drec_key_build(amp, 7, "", 0, &key, &len) == EINVAL);
	CHECK(apfs_drec_key_build(amp, 7, NULL, 3, &key, &len) == EINVAL);
	CHECK(apfs_name_check(amp, "ok", 2) == 0);
	CHECK(apfs_name_check(amp, "\xff", 1) == EILSEQ);
	CHECK(apfs_name_check(amp, "\xc0\x80", 2) == EILSEQ);
	CHECK(apfs_name_check(amp, "\xe4\xb8", 2) == EILSEQ);

	/* Malformed stored keys. */
	{
		uint8_t buf[32];
		j_drec_key_t *k = (j_drec_key_t *)buf;

		memset(buf, 0, sizeof(buf));
		CHECK(apfs_drec_key_name(buf, 8, &name, &namelen) == EINVAL);
		CHECK(apfs_drec_key_name(buf, 12, &name, &namelen) == EINVAL);
		/* Length 0. */
		k->name_len_and_hash = htole32(0);
		CHECK(apfs_drec_key_name(buf, 16, &name, &namelen) == EINVAL);
		/* Length runs past the key. */
		k->name_len_and_hash = htole32(10);
		CHECK(apfs_drec_key_name(buf, 16, &name, &namelen) == EINVAL);
		/* No NUL terminator. */
		memcpy(buf + 12, "abcd", 4);
		k->name_len_and_hash = htole32(4);
		CHECK(apfs_drec_key_name(buf, 16, &name, &namelen) == EINVAL);
		/* Well formed. */
		memcpy(buf + 12, "abc\0", 4);
		k->name_len_and_hash = htole32(4);
		CHECK(apfs_drec_key_name(buf, 16, &name, &namelen) == 0);
		CHECK(namelen == 3);
	}
	free(amp);
}

static void
test_compare_case_sensitive(void)
{
	struct apfsmount *amp = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	int ab, ba;

	/* Foo and foo are different names and sort deterministically. */
	ab = cmp_names(amp, 2, "Foo", 2, "foo");
	ba = cmp_names(amp, 2, "foo", 2, "Foo");
	CHECK(ab != 0);
	CHECK(ba != 0);
	CHECK((ab < 0) == (ba > 0));
	CHECK(cmp_names(amp, 2, "Foo", 2, "Foo") == 0);
	CHECK(cmp_names(amp, 2, "foo", 2, "foo") == 0);

	/* The parent id orders before the hash. */
	CHECK(cmp_names(amp, 2, "zzz", 3, "aaa") < 0);
	CHECK(cmp_names(amp, 3, "aaa", 2, "zzz") > 0);
	free(amp);
}

static uint32_t
hash_of(const struct apfsmount *amp, const char *name)
{
	uint32_t h = 0;

	CHECK(apfs_name_hash(amp, name, strlen(name), &h) == 0);
	return h;
}

static bool
equal_names(const struct apfsmount *amp, const char *a, const char *b)
{
	bool eq = false;

	CHECK(apfs_name_equal(amp, a, strlen(a), b, strlen(b), &eq) == 0);
	return eq;
}

/*
 * Non-ASCII names. The rules (NFD for the hash on every volume, case
 * folding on a case-insensitive one) follow the Apple reference. They are
 * not verified against names macOS wrote: the decoded disks hold only
 * ASCII names.
 */
static void
test_unicode(void)
{
	struct apfsmount *ci = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE);
	struct apfsmount *cs = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	const char *e_acute_nfc = "\xc3\xa9";		/* U+00E9 */
	const char *e_acute_nfd = "e\xcc\x81";		/* e U+0301 */
	const char *E_acute_nfc = "\xc3\x89";		/* U+00C9 */
	const char *sharp_s = "\xc3\x9f";		/* U+00DF */
	const char *hangul = "\xed\x95\x9c";		/* U+D55C */
	const char *hangul_nfd = "\xe1\x84\x92\xe1\x85\xa1\xe1\x86\xab";
	void *key;
	size_t len;

	/* Non-ASCII names no longer fail with EOPNOTSUPP. */
	CHECK(apfs_name_check(ci, e_acute_nfc, strlen(e_acute_nfc)) == 0);
	CHECK(apfs_name_check(cs, e_acute_nfc, strlen(e_acute_nfc)) == 0);
	CHECK(build(ci, 2, e_acute_nfc, &key, &len) == 0);
	kmem_free(key, len);
	CHECK(build(cs, 2, e_acute_nfc, &key, &len) == 0);
	kmem_free(key, len);

	/* NFC and NFD spellings hash and compare the same on both kinds. */
	CHECK(hash_of(ci, e_acute_nfc) == hash_of(ci, e_acute_nfd));
	CHECK(hash_of(cs, e_acute_nfc) == hash_of(cs, e_acute_nfd));
	CHECK(equal_names(ci, e_acute_nfc, e_acute_nfd));
	CHECK(equal_names(cs, e_acute_nfc, e_acute_nfd));
	CHECK(hash_of(cs, hangul) == hash_of(cs, hangul_nfd));
	CHECK(equal_names(cs, hangul, hangul_nfd));

	/* Case folding applies to non-ASCII names on a ci volume only. */
	CHECK(hash_of(ci, e_acute_nfc) == hash_of(ci, E_acute_nfc));
	CHECK(equal_names(ci, e_acute_nfc, E_acute_nfc));
	CHECK(hash_of(cs, e_acute_nfc) != hash_of(cs, E_acute_nfc));
	CHECK(!equal_names(cs, e_acute_nfc, E_acute_nfc));

	/* Full case folding: sharp s folds to "ss" on a ci volume. */
	CHECK(equal_names(ci, sharp_s, "ss"));
	CHECK(equal_names(ci, "STRASSE", "stra\xc3\x9f""e"));
	CHECK(!equal_names(cs, sharp_s, "ss"));

	/* ASCII hashes are unchanged by NFD. */
	CHECK(hash_of(cs, "Foo") != hash_of(cs, "foo"));
	CHECK(hash_of(ci, "Foo") == hash_of(ci, "foo"));
	CHECK(hash_of(ci, "FOO") == hash_of(ci, "foo"));

	free(ci);
	free(cs);
}

static void
test_invalid_utf8(void)
{
	struct apfsmount *ci = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE);
	struct apfsmount *cs = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	static const char *bad[] = {
		"\xff", "\x80", "\xc0\x80", "\xc1\xbf", "\xe0\x80\x80",
		"\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe4\xb8", "a\xc3",
	};
	uint32_t h;
	bool eq;
	void *key;
	size_t len;

	for (size_t i = 0; i < __arraycount(bad); i++) {
		CHECK(apfs_name_hash(ci, bad[i], strlen(bad[i]), &h) == EILSEQ);
		CHECK(apfs_name_hash(cs, bad[i], strlen(bad[i]), &h) == EILSEQ);
		CHECK(apfs_name_equal(cs, bad[i], strlen(bad[i]), "a", 1,
		    &eq) == EILSEQ);
		CHECK(apfs_name_equal(cs, "a", 1, bad[i], strlen(bad[i]),
		    &eq) == EILSEQ);
		CHECK(apfs_drec_key_build(cs, 2, bad[i], strlen(bad[i]), &key,
		    &len) == EILSEQ);
	}
	free(ci);
	free(cs);
}

/* Names that expand under NFD or folding stay within the 12x bound. */
static void
test_expansion(void)
{
	struct apfsmount *ci = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE);
	char name[256];
	uint32_t h;
	size_t n = 0;

	/* U+FB03 (ffi ligature) folds to three code points. */
	while (n + 3 <= 252) {
		memcpy(name + n, "\xef\xac\x83", 3);
		n += 3;
	}
	name[n] = '\0';
	CHECK(apfs_name_hash(ci, name, n, &h) == 0);
	CHECK(h == hash_of(ci, name));
	free(ci);
}

/* Find two different ASCII names with the same 22-bit hash. */
static void
find_collision(const struct apfsmount *amp, char *a, char *b)
{
	static uint32_t seen[1 << 22];
	char name[32];
	uint32_t h;

	memset(seen, 0, sizeof(seen));
	for (uint32_t i = 1; i < 1000000; i++) {
		snprintf(name, sizeof(name), "n%u", i);
		h = hash_of(amp, name);
		if (seen[h] != 0) {
			snprintf(a, 32, "n%u", seen[h]);
			snprintf(b, 32, "%s", name);
			return;
		}
		seen[h] = i;
	}
	abort();
}

static void
test_compare_equal_hash(void)
{
	struct apfsmount *ci = mount_with(APFS_INCOMPAT_CASE_INSENSITIVE);
	struct apfsmount *cs = mount_with(APFS_INCOMPAT_NORMALIZATION_INSENSITIVE);
	char a[32], b[32];
	int ab, ba;

	/* Same hash, different names: ordered by name, antisymmetric. */
	find_collision(cs, a, b);
	CHECK(strcmp(a, b) != 0);
	CHECK(hash_of(cs, a) == hash_of(cs, b));
	ab = cmp_names(cs, 2, a, 2, b);
	ba = cmp_names(cs, 2, b, 2, a);
	CHECK(ab != 0);
	CHECK((ab < 0) == (ba > 0));
	CHECK(cmp_names(cs, 2, a, 2, a) == 0);

	/* Case-insensitive: Foo, FOO and foo are one key. */
	CHECK(cmp_names(ci, 2, "Foo", 2, "foo") == 0);
	CHECK(cmp_names(ci, 2, "FOO", 2, "foo") == 0);
	CHECK(cmp_names(ci, 2, "FOO", 2, "Foo") == 0);
	CHECK(cmp_names(ci, 2, "foo", 2, "foobar") != 0);
	find_collision(ci, a, b);
	CHECK(cmp_names(ci, 2, a, 2, b) != 0);
	CHECK((cmp_names(ci, 2, a, 2, b) < 0) ==
	    (cmp_names(ci, 2, b, 2, a) > 0));

	/* NFC and NFD spellings are one key on both kinds. */
	CHECK(cmp_names(ci, 2, "\xc3\xa9", 2, "e\xcc\x81") == 0);
	CHECK(cmp_names(cs, 2, "\xc3\xa9", 2, "e\xcc\x81") == 0);
	free(ci);
	free(cs);
}

int
main(void)
{
	test_bad_keys();
	test_mode();
	test_key_vectors();
	test_key_roundtrip();
	test_compare_case_sensitive();
	test_unicode();
	test_invalid_utf8();
	test_expansion();
	test_compare_equal_hash();
	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
