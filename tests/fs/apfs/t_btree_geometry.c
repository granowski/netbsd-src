/* Host regression for the real B-tree traversal and entry validation. */
#include "hoststub.h"
#include "../../../sys/fs/apfs/apfs.h"
#include "../../../sys/fs/apfs/apfs_internal.h"

#ifndef EAUTH
#define EAUTH EACCES
#endif

struct buf { void *b_data; };
static uint8_t block[4096];
static struct buf buffer = { block };
static int releases;

int
apfs_bread(struct apfsmount *amp, apfs_paddr_t addr, struct buf **bp)
{
	if (addr != 1)
		return EIO;
	*bp = &buffer;
	return 0;
}
static void brelse(struct buf *bp, int flags) { releases++; }
bool apfs_checksum_valid(struct apfsmount *amp, const void *p) { return true; }
int apfs_hash_data(struct apfsmount *amp, const void *p, size_t n, uint8_t h[BTREE_NODE_HASH_SIZE_MAX]) { return EINVAL; }
int apfs_omap_lookup(struct apfsmount *amp, oid_t a, oid_t b, uint64_t x, apfs_paddr_t *p) { return EIO; }
static int apfs_btree_resolve_child(struct apfsmount *amp, oid_t a, void *tx, uint64_t x, uint32_t f, oid_t c, apfs_paddr_t *p) { return EIO; }
static int apfs_key_compare(struct apfsmount *amp, uint32_t t, const void *a, size_t al, const void *b, size_t bl, int mode, int *cmp) { *cmp = 0; return 0; }

#include "geometry.inc"
#include "entry.inc"
#include "traverse.inc"

static int callback(void *arg, const void *k, size_t kl, const void *v, size_t vl) { return 0; }
static int failures;

static void
check_case(const char *name, uint16_t flags, uint32_t count, uint16_t off,
    uint16_t len, int search_expected, int iterate_expected)
{
	struct apfsmount amp = {0};
	btree_node_phys_t *node = (void *)block;
	btree_info_t *info = (void *)(block + sizeof(block) - sizeof(*info));
	uint64_t key = 0, value = 0;
	int s, i;

	memset(block, 0, sizeof(block));
	amp.am_block_size = sizeof(block);
	node->btn_o.o_type = htole32(OBJ_BTREE);
	node->btn_flags = htole16(BTNODE_ROOT | flags);
	node->btn_nkeys = htole32(count);
	node->btn_table_space_off = htole16(off);
	node->btn_table_space_len = htole16(len);
	info->bt_node_size = htole32(sizeof(block));
	info->bt_node_count = htole64(1);
	info->bt_key_size = htole32(8);
	info->bt_val_size = htole32(8);
	if ((flags & BTNODE_FIXED_KV_SIZE) != 0 && len >= 4) {
		btree_toc_fixed_entry_t *toc = (void *)(block + sizeof(*node) + off);

		toc->val_off = htole16(8);
	}
	releases = 0;
	s = apfs_btree_search(&amp, 0, 1, &key, sizeof(key), &value, sizeof(value), NULL, 0, NULL);
	i = apfs_btree_iterate(&amp, 0, 1, &key, sizeof(key), callback, NULL);
	if (s != search_expected || i != iterate_expected || releases != 3) {
		printf("FAIL %s: search %d iterate %d releases %d\n", name, s, i, releases);
		failures++;
	}
}

int
main(void)
{
	struct apfsmount amp = {0};
	btree_node_phys_t *node = (void *)block;
	uint32_t room = sizeof(block) - sizeof(*node) - sizeof(btree_info_t);

	check_case("empty leaf", BTNODE_LEAF, 0, 0, 0, EINVAL, 0);
	check_case("valid fixed leaf", BTNODE_LEAF | BTNODE_FIXED_KV_SIZE,
	    1, 0, 4, 0, 0);
	check_case("empty internal", 0, 0, 0, 0, EINVAL, EINVAL);
	check_case("huge internal", 0, UINT32_MAX, 0, 0, EINVAL, EINVAL);
	check_case("short fixed table", BTNODE_FIXED_KV_SIZE, 2, 0, 4, EINVAL, EINVAL);
	check_case("short variable table", 0, 2, 0, 8, EINVAL, EINVAL);
	check_case("empty leaf table past root footer", BTNODE_LEAF, 0, 4000, 8, EINVAL, EINVAL);
	memset(block, 0, sizeof(block));
	amp.am_block_size = sizeof(block);
	node->btn_flags = htole16(BTNODE_ROOT | BTNODE_LEAF);
	node->btn_table_space_off = htole16(room - 8);
	node->btn_table_space_len = htole16(8);
	node->btn_nkeys = htole32(1);
	if (apfs_btree_validate_geometry(&amp, node) != 0)
		failures++;
	node->btn_table_space_len = htole16(9);
	if (apfs_btree_validate_geometry(&amp, node) != EINVAL)
		failures++;
	node->btn_flags = htole16(BTNODE_LEAF);
	if (apfs_btree_validate_geometry(&amp, node) != 0)
		failures++;
	node->btn_nkeys = htole32(0x80000000U);
	if (apfs_btree_validate_geometry(&amp, node) != EINVAL)
		failures++;
	printf("%d failure(s)\n", failures);
	return failures != 0;
}