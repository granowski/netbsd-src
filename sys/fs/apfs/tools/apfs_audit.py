#!/usr/bin/env python3
"""
apfs_audit.py - block accounting audit for an APFS container (read only).

Every disk block must be accounted for: it is either free in the space
manager, referenced by live metadata of a checkpoint, or queued in the free
queue until the checkpoint that still uses it is gone. This tool picks one
checkpoint (the newest valid one by default), builds the set of blocks that
checkpoint can reach, and compares it with the allocation bitmaps and the
free queue.

It reports:
  LEAK        allocated in the bitmap, not reachable, not queued for freeing
  DANGLING    reachable, but the bitmap says the block is free
  FREED-USED  queued for freeing while a live structure still references it
  DOUBLE-FREE queued for freeing but already free in the bitmap
  SHARED      a metadata block claimed by two live structures
  counters    chunk free counts, space manager free count, free queue counts
  ORPHAN-EPH  checkpoint-map entries (ephemeral objects) nothing refers to

Exit status: 0 clean, 1 problems found, 2 the image could not be read.

Usage:
  apfs_audit.py IMAGE [--offset BYTES] [--xid XID] [--verbose]
  apfs_audit.py --selftest

IMAGE may be a file or a block device. For a whole-disk image the APFS
partition is found through the GPT, or give --offset explicitly. Nothing is
ever written.
"""

import argparse
import struct
import sys
import unicodedata

NX_MAGIC = 0x4253584E
APSB_MAGIC = 0x42535041
OBJ_TYPE_MASK = 0xFFFF
OBJ_STORAGE_MASK = 0xC0000000
OBJ_PHYSICAL = 0x40000000
OBJ_EPHEMERAL = 0x80000000
TYPE_NX_SUPERBLOCK = 0x1
TYPE_CHECKPOINT_MAP = 0xC
MASK32 = 0xFFFFFFFF
OMAP_VAL_DELETED = 0x1
# 7C3457EF-0000-11AA-AA11-00306543ECAC as stored in a GPT entry: the first
# three fields are little-endian.
APFS_GPT_GUID = bytes.fromhex("EF57347C0000AA11AA1100306543ECAC")

# Per-block flags of the accounting array.
F_ALLOC = 1     # allocated in a space manager bitmap
F_REACH = 2     # reachable from the audited checkpoint
F_QUEUE = 4     # queued in the free queue
F_RESV = 8      # fixed region (ring, internal pool): not bitmap space
F_DATA = 16     # claimed by file data (may legitimately be shared)

J_TYPE_INODE = 3
J_TYPE_FILE_EXTENT = 8
J_TYPE_DIR_REC = 9
APFS_INCOMPAT_CASE_INSENSITIVE = 0x1
J_TYPE_EXTENT = 1


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def fletcher64(b):
    """Fletcher-64 over a block, skipping the 8 byte checksum field."""
    n = len(b) // 4
    a = struct.unpack("<%dI" % n, b)
    s1 = sum(a[2:])
    s2 = sum(a[j] * (n - j) for j in range(2, n))
    s1 %= MASK32
    s2 %= MASK32
    c1 = MASK32 - ((s1 + s2) % MASK32)
    c2 = MASK32 - ((s1 + c1) % MASK32)
    return (c2 << 32) | c1


def fq_limit_model(chunks):
    """Main free queue node limit macOS writes for a container of `chunks`
    chunks. A line through the two small macOS disks seen, capped at 512."""
    if chunks <= 2:
        return 15
    return min(512, 15 + ((chunks - 2) * 198 + 6) // 13)


def lint_fq_limit(chunks, limit):
    want = fq_limit_model(chunks)
    if limit != want:
        return ["main queue node limit %d, macOS writes %d for %d chunk(s)" %
                (limit, want, chunks)]
    return []


def check_omap_oids(oids, next_oid):
    """OMAP-OID: errors for object map records whose oid is at or above the
    container's nx_next_oid. A virtual oid is handed out from nx_next_oid, so
    a record above it names an object that was never allocated; macOS
    rejects the checkpoint (omap_recent_sanity_callback returned 22 for oid
    15303, a block address, on a container whose nx_next_oid was far lower).
    macOS reference: nx_next_oid 1042, volume object map oids 1028 to 1041."""
    bad = sorted(o for o in oids if o >= next_oid)
    if not bad:
        return []
    return ["%d object map oid(s) at or above nx_next_oid %d (first %d)" %
            (len(bad), next_oid, bad[0])]


def check_vol_counters(vb, owned, modes):
    """VOL-COUNTERS: errors for a volume superblock whose counters disagree
    with what the trees hold. owned is the number of blocks the volume owns
    (file data, tree nodes, object map; not the superblock itself, which
    macOS leaves out of apfs_fs_alloc_count). modes maps the file type bits
    of every user inode (id 16 and up) to a count. The root directory and
    the private directory (ids 2 and 3) are not counted in
    apfs_num_directories: on the macOS-formatted 2 GB disk the counter
    is 15 for 17 directory inodes, and the file count (92) and the block
    count (238 of 239 volume blocks) match a recount exactly."""
    errs = []
    if u64(vb, 88) != owned:
        errs.append("apfs_fs_alloc_count is %d, the volume owns %d blocks" %
                    (u64(vb, 88), owned))
    other = sum(n for m, n in modes.items()
                if m not in (0o100000, 0o040000, 0o120000))
    want = (("apfs_num_files", 184, modes.get(0o100000, 0)),
            ("apfs_num_directories", 192, modes.get(0o040000, 0)),
            ("apfs_num_symlinks", 200, modes.get(0o120000, 0)),
            ("apfs_num_other_fsobjects", 208, other))
    for label, off, n in want:
        if u64(vb, off) != n:
            errs.append("%s is %d, the file tree holds %d" %
                        (label, u64(vb, off), n))
    return errs


def checksum_ok(b):
    return u64(b, 0) == fletcher64(b)


def ceil_div(a, b):
    return (a + b - 1) // b


def drec_hash(name, case_insensitive):
    """The 22-bit hash of a directory record name: CRC-32C (reflected, seed
    0xffffffff, no final inversion) over the code points of the name as
    32-bit little-endian words. The name is first put in NFD form; a
    case-insensitive volume also folds case. A case-sensitive volume never
    folds (this matches the keys macOS wrote on a case-sensitive volume)."""
    text = unicodedata.normalize("NFD", name)
    if case_insensitive:
        text = unicodedata.normalize("NFD", text.casefold())
    crc = 0xFFFFFFFF
    for ch in text:
        cp = ord(ch)
        for i in range(4):
            crc ^= (cp >> (8 * i)) & 0xFF
            for _ in range(8):
                crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc & 0x3FFFFF


def check_drec_key(key, case_insensitive):
    """Check the length word and the hash of a directory record key (object
    id and type, a 32-bit length-and-hash word, the NUL-terminated name).
    Returns None when the key is good, else (text, unverified). unverified
    is True for a hash mismatch on a non-ASCII name: Python's Unicode tables
    may differ from the ones macOS used, so that is only a note."""
    if len(key) < 13:
        return ("directory record key is only %d bytes" % len(key), False)
    word = u32(key, 8)
    nlen = word & 0x3FF
    if nlen == 0 or 12 + nlen > len(key):
        return ("name length %d does not fit a key of %d bytes" %
                (nlen, len(key)), False)
    raw = key[12:12 + nlen]
    if raw[-1] != 0:
        return ("name %r is not NUL-terminated" % raw, False)
    try:
        name = raw[:-1].decode("utf-8")
    except UnicodeDecodeError:
        return ("name %r is not valid UTF-8" % raw[:-1], False)
    got = word >> 10
    want = drec_hash(name, case_insensitive)
    if got == want:
        return None
    return ("name %r stores hash 0x%x, expected 0x%x on a %s volume" %
            (name, got, want,
             "case-insensitive" if case_insensitive else "case-sensitive"),
            not name.isascii())


IP_SLOT_NONE = 0xFFFF


def pool_ring_check(slots, cur, head, tail, nxt):
    """Check the internal-pool bitmap ring: the current copy plus the free
    list from head to tail must cover every copy exactly once. Returns an
    error text, or None."""
    if slots < 3 or slots >= IP_SLOT_NONE:
        return "%d bitmap copies" % slots
    if cur >= slots or head >= slots or tail >= slots:
        return "current %d, head %d or tail %d outside %d copies" % (
            cur, head, tail, slots)
    seen = {cur}
    s = head
    while True:
        if s in seen:
            return "copy %d is listed twice or is the current copy" % s
        seen.add(s)
        if s == tail:
            break
        s = nxt[s]
        if s >= slots:
            return "free list leaves the ring at copy %d" % s
    if len(seen) != slots:
        return "%d of %d copies are reachable" % (len(seen), slots)
    return None


def pool_ring_advance(slots, cur, head, tail, nxt):
    """The ring state after one commit: the copy at the head becomes
    current and the old current copy joins the tail of the free list. This
    is what apfs_sm_pool_commit does and what macOS writes."""
    nxt = list(nxt)
    if head == tail:
        new_head = new_tail = cur
    else:
        new_head = nxt[head]
        nxt[tail] = cur
        new_tail = cur
    nxt[cur] = IP_SLOT_NONE
    nxt[head] = IP_SLOT_NONE    # the new current copy is in no list
    return head, new_head, new_tail, nxt


def pool_account(count, used, live, queued):
    """Compare the pool bitmap with what a checkpoint references.
    used, live and queued are sets of pool indexes. Returns the three
    problem sets."""
    return {
        "POOL-DANGLING": sorted(live - used),
        "POOL-DOUBLE-FREE": sorted(queued - used),
        "POOL-LEAK": sorted(used - live - queued),
    }


def lint_fq_trees(sm):
    """SM-FQ-TREES: errors for a space manager block whose pool queue (slot
    0) or main queue (slot 1) has no tree. Every macOS-written checkpoint
    examined has both trees, but each also had pending entries in both
    queues, so what macOS does with an empty queue is unobserved. This is a
    model rule from observation, not a known macOS rule."""
    e = []
    for k in (0, 1):
        if u64(sm, 200 + 40 * k + 8) == 0:
            e.append("queue %d has no tree (oid 0); every macOS checkpoint "
                     "seen has one" % k)
    return e


def check_tree_info(trees):
    """BTN-INFO: errors for tree roots whose btree_info records a longest key
    or value shorter than one the tree holds. The spec defines them as the
    longest ever stored; fsck_apfs 12.7.6 reports \"invalid
    btn_btree.bt_longest_key (expected 25, actual 24)\" for the first.
    trees holds (owner, root paddr, recorded key, longest key, recorded value,
    longest value). A longer record than the live maximum is legal."""
    e = []
    for owner, p, rk, mk, rv, mv in trees:
        if rk < mk:
            e.append("%s: root at block %d records longest key %d, the tree "
                     "holds a key of %d bytes" % (owner, p, rk, mk))
        if rv < mv:
            e.append("%s: root at block %d records longest value %d, the "
                     "tree holds a value of %d bytes" % (owner, p, rv, mv))
    return e


def check_omap_stale(stale, fl):
    """OMAP-STALE: errors for superseded object-map records whose block is
    free in the bitmap. The driver frees every replaced object version, so a
    record left behind points at a free block; fsck_apfs reports
    \"underallocation detected\" for it. stale holds (owner, oid, xid, paddr);
    fl is the per-block flag array."""
    e = []
    for owner, oid, xid, paddr in stale:
        if paddr < len(fl) and not fl[paddr] & (F_ALLOC | F_RESV):
            e.append("%s object map: oid %d at xid %d maps to block %d, which "
                     "is free" % (owner, oid, xid, paddr))
    return e


def check_phys_oid(log):
    """PHYS-OID: errors for physical objects (object map blocks and the nodes
    of object map trees) whose header oid differs from the block they were
    read from. A physical object is named by its address; macOS rejects the
    container ("wrong object - wanted oid X ... got oid Y", error 92) when
    they differ. log holds (owner, paddr, header oid)."""
    return ["%s at block %d has header oid %d" % (owner, paddr, oid)
            for owner, paddr, oid in log if oid != paddr]


def lint_node_tables(nodes, bs):
    """BTN-TABLE: errors for tree nodes whose table of contents is smaller
    than macOS reserves. nodes holds (owner, paddr, flags, nkeys, table_len,
    free_len, info) for every node walked. macOS-formatted disks have 448
    bytes in every object-map node and 576 in every free-queue node, which
    is (node size - 56) / (key + value + 4) entries of 4 bytes, however few
    keys the node holds; fsck_apfs 12.7.6 reports \"invalid btn_table_space\"
    for less. A node with no free space left is exempt (the table gave way
    to the entries). Variable-size nodes: at least 64 bytes, a multiple of
    8 entries, observed only."""
    e = []
    for owner, p, flags, nkeys, tl, free, info in nodes:
        if free == 0:
            continue
        if flags & 4:
            ksz, vsz = info
            if ksz == 0:
                continue
            cap = ((bs - 56) // (ksz + vsz + 4)) * 4
            if tl < cap:
                e.append("%s: node at block %d has a %d byte table, macOS "
                         "reserves %d (%d + %d byte records)" %
                         (owner, p, tl, cap, ksz, vsz))
        elif tl < 64:
            e.append("%s: node at block %d has a %d byte table, macOS "
                     "reserves at least 64" % (owner, p, tl))
    return e


def lint_cpm_order(order, data_base, idx, blocks):
    """CP-ORDER: errors for checkpoint map entries (oid, paddr) that are not
    in data ring order starting at slot idx."""
    e = []
    blocks = max(blocks, 1)
    for k, (oid, pa) in enumerate(order):
        want = data_base + (idx + k) % blocks
        if pa != want:
            e.append("entry %d (oid %d) at block %d, expected %d" %
                     (k, oid, pa, want))
    return e


def ranges(fl, pred):
    """Coalesce the blocks of fl for which pred(flags) holds into ranges."""
    out = []
    start = None
    for i, f in enumerate(fl):
        if pred(f):
            if start is None:
                start = i
        elif start is not None:
            out.append((start, i - start))
            start = None
    if start is not None:
        out.append((start, len(fl) - start))
    return out


def account(fl):
    """Compare the flag array; return the problem ranges by category."""
    return {
        "LEAK": ranges(fl, lambda f: f & F_ALLOC and not f & (F_REACH | F_QUEUE | F_RESV)),
        "DANGLING": ranges(fl, lambda f: f & F_REACH and not f & (F_ALLOC | F_RESV)),
        "FREED-USED": ranges(fl, lambda f: f & F_QUEUE and f & F_REACH and not f & F_RESV),
        "DOUBLE-FREE": ranges(fl, lambda f: f & F_QUEUE and not f & (F_ALLOC | F_RESV)),
    }


def parse_node(b, bs, info):
    """Return (flags, level, entries); entries are (key, value) byte strings.

    info is (key_size, val_size) of the tree for fixed size nodes."""
    flags = u16(b, 32)
    level = u16(b, 34)
    nkeys = u32(b, 36)
    tso = u16(b, 40)
    tsl = u16(b, 42)
    kbase = 56 + tso + tsl
    toc = 56 + tso
    valend = bs - (40 if flags & 1 else 0)
    leaf = bool(flags & 2)
    ents = []
    for i in range(nkeys):
        if flags & 4:
            ko, vo = struct.unpack_from("<HH", b, toc + 4 * i)
            ksz, vsz = info
            kl = ksz
            vl = vsz if leaf else 8
        else:
            ko, kl, vo, vl = struct.unpack_from("<HHHH", b, toc + 8 * i)
        key = b[kbase + ko:kbase + ko + kl]
        if vo == 0xFFFF:
            val = b""
        else:
            val = b[valend - vo:valend - vo + vl]
        ents.append((key, val))
    return flags, level, ents


class AuditError(Exception):
    pass


class Image:
    def __init__(self, path, offset=0):
        self.f = open(path, "rb")
        self.off = offset
        self.bs = 4096
        self.f.seek(0, 2)
        self.size = self.f.tell()

    def read(self, p, n=1):
        self.f.seek(self.off + p * self.bs)
        b = self.f.read(n * self.bs)
        if len(b) != n * self.bs:
            raise AuditError("short read at block %d" % p)
        return b


def find_partition(img):
    """Byte offset of the first APFS partition in the GPT, or None."""
    img.f.seek(512)
    hdr = img.f.read(92)
    if hdr[:8] != b"EFI PART":
        return None
    lba = u64(hdr, 72)
    n = u32(hdr, 80)
    esz = u32(hdr, 84)
    img.f.seek(lba * 512)
    tab = img.f.read(n * esz)
    for i in range(n):
        e = tab[i * esz:(i + 1) * esz]
        if len(e) >= 48 and e[:16] == APFS_GPT_GUID:
            return u64(e, 32) * 512
    return None


class Audit:
    def __init__(self, img, want_xid=None, verbose=False, lint=False):
        self.lint = lint
        self.node_log = []
        self.phys_log = []
        self.tree_info = []
        self.omap_stale = []
        self.img = img
        self.want_xid = want_xid
        self.verbose = verbose
        self.problems = 0
        self.notes = []
        self.vol_own = set()
        self.vol_modes = {}

    # ---- helpers ----------------------------------------------------
    def problem(self, text):
        self.problems += 1
        print("PROBLEM: " + text)

    def note(self, text):
        print("note: " + text)

    def claim(self, start, count, owner, data=False):
        if owner.startswith("volume ") and not owner.endswith("superblock"):
            # Blocks the volume owns, for the VOL-COUNTERS check
            self.vol_own.update(range(start, start + count))
        for p in range(start, start + count):
            if p < 0 or p >= self.nblocks:
                self.problem("%s references block %d outside the container" %
                             (owner, p))
                continue
            f = self.fl[p]
            if f & F_RESV:
                # Fixed regions (rings, internal pool) hold many objects.
                continue
            if f & F_REACH and not (data and f & F_DATA):
                self.problem("block %d claimed twice (%s and an earlier "
                             "structure)" % (p, owner))
            if not f & F_REACH and data:
                self.fl[p] |= F_DATA
            self.fl[p] |= F_REACH

    def mark(self, start, count, flag):
        for p in range(start, min(start + count, self.nblocks)):
            self.fl[p] |= flag

    # ---- container --------------------------------------------------
    def load_container(self):
        img = self.img
        b0 = img.read(0)
        if u32(b0, 32) != NX_MAGIC:
            raise AuditError("block 0 is not a container superblock")
        img.bs = u32(b0, 36)
        if img.bs not in (4096, 8192, 16384, 32768, 65536):
            raise AuditError("unsupported block size %d" % img.bs)
        b0 = img.read(0)
        self.bs = img.bs
        self.nblocks = u64(b0, 40)
        avail = img.size - img.off
        if avail // self.bs < self.nblocks:
            self.note("the image holds %d of the container's %d blocks; "
                      "blocks beyond it are not checked" %
                      (avail // self.bs, self.nblocks))
            self.nblocks = avail // self.bs
        self.fl = bytearray(self.nblocks)
        self.block0 = b0
        self.desc_blocks = u32(b0, 104) & 0x7FFFFFFF
        self.desc_base = u64(b0, 112)
        self.data_blocks = u32(b0, 108) & 0x7FFFFFFF
        self.data_base = u64(b0, 120)

    def pick_checkpoint(self):
        best = None
        for i in range(self.desc_blocks):
            try:
                b = self.img.read(self.desc_base + i)
            except AuditError:
                continue
            if u32(b, 32) != NX_MAGIC or u32(b, 24) & OBJ_TYPE_MASK != TYPE_NX_SUPERBLOCK:
                continue
            if not checksum_ok(b):
                continue
            xid = u64(b, 16)
            if self.want_xid is not None and xid > self.want_xid:
                continue
            if best is None or xid > best[0]:
                best = (xid, self.desc_base + i, b)
        if best is None:
            raise AuditError("no valid container superblock in the "
                             "checkpoint descriptor area")
        self.xid, self.sb_paddr, self.sb = best
        print("checkpoint: xid %d, container superblock at block %d" %
              (self.xid, self.sb_paddr))
        sb = self.sb
        self.spaceman_oid = u64(sb, 152)
        self.omap_oid = u64(sb, 160)
        self.reaper_oid = u64(sb, 168)
        self.max_fs = u32(sb, 180)

    def load_checkpoint_map(self):
        self.cpm = {}
        nmaps = 0
        order = []
        # Walk the descriptor area from this checkpoint's first slot, so the
        # entries are seen in map order.
        first = u32(self.sb, 136) % max(self.desc_blocks, 1)
        for n in range(self.desc_blocks):
            i = (first + n) % self.desc_blocks
            b = self.img.read(self.desc_base + i)
            if u32(b, 24) & OBJ_TYPE_MASK != TYPE_CHECKPOINT_MAP:
                continue
            if u64(b, 16) != self.xid or not checksum_ok(b):
                continue
            nmaps += 1
            cnt = u32(b, 36)
            for j in range(cnt):
                o = 40 + 40 * j
                typ, sub, size = struct.unpack_from("<III", b, o)
                oid = u64(b, o + 24)
                paddr = u64(b, o + 32)
                self.cpm[oid] = (typ, sub, size, paddr)
                order.append((oid, paddr))
        self.cpm_order = order
        self.cpm_nmaps = nmaps
        self.check_cpm_order(order)
        if nmaps == 0:
            raise AuditError("no checkpoint map for xid %d" % self.xid)
        self.eph_used = set()
        print("checkpoint map: %d block(s), %d ephemeral object(s)" %
              (nmaps, len(self.cpm)))
        for oid, (typ, sub, size, paddr) in self.cpm.items():
            if paddr < self.data_base or paddr + ceil_div(size, self.bs) > \
                    self.data_base + self.data_blocks:
                self.problem("ephemeral object %d at block %d is outside the "
                             "checkpoint data area [%d, %d)" %
                             (oid, paddr, self.data_base,
                              self.data_base + self.data_blocks))

    def check_cpm_order(self, order):
        """macOS requires checkpoint map entry k to be the object stored in
        data ring slot nx_xp_data_index + k. It discards the checkpoint with
        "unexpected checkpoint map entry address" otherwise."""
        idx = u32(self.sb, 144)
        blocks = max(self.data_blocks, 1)
        for k, (oid, paddr) in enumerate(order):
            want = self.data_base + (idx + k) % blocks
            if paddr != want:
                self.problem("CPM-ORDER checkpoint map entry %d (oid %d) is "
                             "at block %d, macOS expects block %d (data "
                             "index %d + %d)" %
                             (k, oid, paddr, want, idx, k))

    def eph(self, oid):
        self.eph_used.add(oid)
        e = self.cpm.get(oid)
        if e is None:
            return None
        return e[3]

    # ---- reserved regions -------------------------------------------
    def mark_reserved(self):
        self.mark(0, 1, F_RESV | F_REACH)
        self.mark(self.desc_base, self.desc_blocks, F_RESV | F_REACH)
        self.mark(self.data_base, self.data_blocks, F_RESV | F_REACH)

    # ---- trees ------------------------------------------------------
    def walk(self, root_paddr, resolve, owner, on_leaf, check=False):
        """Walk a B-tree; claim every node; call on_leaf(key, value)."""
        b = self.img.read(root_paddr)
        if not u16(b, 32) & 1:
            raise AuditError("%s: block %d is not a tree root" %
                             (owner, root_paddr))
        info = (u32(b, self.bs - 40 + 8), u32(b, self.bs - 40 + 12))
        rec_lk, rec_lv = u32(b, self.bs - 40 + 16), u32(b, self.bs - 40 + 20)
        max_k = max_v = 0
        stack = [root_paddr]
        seen = set()
        while stack:
            p = stack.pop()
            if p in seen:
                self.problem("%s: node block %d visited twice" % (owner, p))
                continue
            seen.add(p)
            b = self.img.read(p)
            if check and not checksum_ok(b):
                self.problem("%s: node at block %d has a bad checksum" %
                             (owner, p))
            if p not in self.meta_seen:
                self.claim(p, 1, "%s node" % owner)
                self.meta_seen.add(p)
            flags, level, ents = parse_node(b, self.bs, info)
            if owner.endswith(" omap"):
                self.phys_log.append((owner, p, u64(b, 8)))
            self.node_log.append((owner, p, flags, u32(b, 36), u16(b, 42),
                                  u16(b, 46), info))
            if flags & 2:
                for k, v in ents:
                    max_k = max(max_k, len(k))
                    max_v = max(max_v, len(v))
                    on_leaf(k, v)
            else:
                for k, v in ents:
                    child = resolve(u64(v, 0))
                    if child is None:
                        self.problem("%s: child oid %d of block %d does not "
                                     "resolve" % (owner, u64(v, 0), p))
                        continue
                    stack.append(child)
        self.tree_info.append((owner, root_paddr, rec_lk, max_k, rec_lv,
                               max_v))

    def load_omap(self, omap_paddr, owner):
        """Return {oid: (xid, paddr, size)} of the live mappings."""
        b = self.img.read(omap_paddr)
        if not checksum_ok(b):
            self.problem("%s: object map block %d has a bad checksum" %
                         (owner, omap_paddr))
        self.claim(omap_paddr, 1, "%s omap" % owner)
        self.meta_seen.add(omap_paddr)
        self.phys_log.append(("%s omap object" % owner, omap_paddr,
                              u64(b, 8)))
        tree = u64(b, 48)
        entries = {}
        stale = [0]

        def leaf(k, v):
            oid, xid = u64(k, 0), u64(k, 8)
            flags, size, paddr = u32(v, 0), u32(v, 4), u64(v, 8)
            if xid > self.xid:
                return
            cur = entries.get(oid)
            if cur is not None:
                stale[0] += 1
                if cur[0] > xid:
                    self.omap_stale.append((owner, oid, xid, paddr))
                    return
                self.omap_stale.append((owner, oid, cur[0], cur[1]))
            entries[oid] = (xid, paddr, size, flags)

        self.walk(tree, lambda oid: oid, "%s omap" % owner, leaf)
        live = {}
        for oid, (xid, paddr, size, flags) in entries.items():
            if flags & OMAP_VAL_DELETED:
                continue
            live[oid] = (xid, paddr, size)
        print("%s object map: %d live mapping(s), %d superseded record(s)" %
              (owner, len(live), stale[0]))
        return live

    # ---- space manager ----------------------------------------------
    def load_spaceman(self):
        paddr = self.eph(self.spaceman_oid)
        if paddr is None:
            raise AuditError("space manager oid %d is not in the checkpoint "
                             "map" % self.spaceman_oid)
        b = self.img.read(paddr)
        if not checksum_ok(b):
            self.problem("space manager block %d has a bad checksum" % paddr)
        self.sm = b
        bpc = u32(b, 36)
        cpc = u32(b, 40)
        cpcab = u32(b, 44)
        blocks, chunks, cibs, cabs, free = struct.unpack_from("<QQIIQ", b, 48)
        addr_off = u32(b, 48 + 32)
        self.sm_free = free
        print("space manager: %d blocks, %d chunks, %d CIB(s), free %d" %
              (blocks, chunks, cibs, free))
        ip_count = u64(b, 152)
        ip_bm_blocks = u32(b, 164)
        ip_bm_base = u64(b, 168)
        ip_base = u64(b, 176)
        self.mark(ip_base, ip_count, F_RESV | F_REACH)
        self.mark(ip_bm_base, ip_bm_blocks, F_RESV | F_REACH)
        self.ip_base = ip_base
        self.ip_count = ip_count
        self.pool_live = set()
        self.pool_queued = set()

        addrs = struct.unpack_from("<%dQ" % (cabs or cibs), b, addr_off)
        cib_list = []
        if cabs:
            for ca in addrs:
                cb = self.img.read(ca)
                self.claim(ca, 1, "space manager CAB")
                for i in range(u32(cb, 36)):
                    cib_list.append(u64(cb, 40 + 8 * i))
        else:
            cib_list = list(addrs)

        total_free = 0
        used_bits = 0
        self.chunk_recs = []
        self.cib_addrs = list(cib_list)
        self.cib_counts = []
        for ca in cib_list:
            cb = self.img.read(ca)
            self.cib_counts.append(u32(cb, 36))
            if not checksum_ok(cb):
                self.problem("chunk info block %d has a bad checksum" % ca)
            self.claim(ca, 1, "chunk info block")
            if ip_base <= ca < ip_base + ip_count:
                self.pool_live.add(ca - ip_base)
            for i in range(u32(cb, 36)):
                o = 40 + 32 * i
                xid, addr, nb, nfree, bm = struct.unpack_from("<QQIIQ", cb, o)
                self.chunk_recs.append((xid, addr, nb, nfree, bm))
                if ip_base <= bm < ip_base + ip_count:
                    self.pool_live.add(bm - ip_base)
                if bm == 0:
                    if nfree == nb:
                        total_free += nb
                        continue
                    if nfree == 0:
                        self.mark(addr, nb, F_ALLOC)
                        used_bits += nb
                        continue
                    self.note("chunk at block %d has no bitmap but a mixed "
                              "free count; skipped" % addr)
                    continue
                bmb = self.img.read(bm)
                self.claim(bm, 1, "bitmap of chunk %d" % addr)
                pop = 0
                for j, byte in enumerate(bmb[:ceil_div(nb, 8)]):
                    if byte:
                        for bit in range(8):
                            if byte & (1 << bit):
                                blk = addr + j * 8 + bit
                                if blk < addr + nb:
                                    pop += 1
                                    if blk < self.nblocks:
                                        self.fl[blk] |= F_ALLOC
                if nb - pop != nfree:
                    self.problem("chunk at block %d: info says %d free, the "
                                 "bitmap has %d" % (addr, nfree, nb - pop))
                total_free += nb - pop
                used_bits += pop
        if total_free != free:
            self.problem("space manager free count %d, bitmaps add up to %d" %
                         (free, total_free))
        # The internal pool is carved out of the main area: the chunk bitmaps
        # keep every pool block allocated, and the pool bitmap tracks reuse.
        pool_free = [p for p in range(ip_base, min(ip_base + ip_count,
                                                   self.nblocks))
                     if not self.fl[p] & F_ALLOC]
        if pool_free:
            self.problem("POOL-FREE %d internal pool block(s) are free in the "
                         "chunk bitmaps (first %d, last %d)" %
                         (len(pool_free), pool_free[0], pool_free[-1]))

    def load_free_queues(self):
        queued = 0
        self.fq_info = {}
        for k in range(3):
            o = 200 + 40 * k
            count, tree_oid, oldest = struct.unpack_from("<QQQ", self.sm, o)
            if tree_oid == 0:
                if count:
                    self.problem("free queue %d has count %d but no tree" %
                                 (k, count))
                continue
            root = self.eph(tree_oid)
            if root is None:
                self.problem("free queue %d tree oid %d is not in the "
                             "checkpoint map" % (k, tree_oid))
                continue
            got = [0]

            wrong = [0]
            minxid = [None]

            def leaf(key, val, got=got, wrong=wrong, k=k, minxid=minxid):
                paddr = u64(key, 8)
                n = u64(val, 0) if len(val) >= 8 else 1
                got[0] += n
                kx = u64(key, 0)
                if minxid[0] is None or kx < minxid[0]:
                    minxid[0] = kx
                self.mark(paddr, n, F_QUEUE)
                inside = (self.ip_base <= paddr and
                          paddr + n <= self.ip_base + self.ip_count)
                for q in range(paddr, paddr + n):
                    if self.ip_base <= q < self.ip_base + self.ip_count:
                        self.pool_queued.add(q - self.ip_base)
                # Slot 0 is the internal-pool queue, slot 1 the main queue.
                if (k == 0 and not inside) or (k == 1 and inside):
                    wrong[0] += n

            self.walk(root, self.eph, "free queue %d" % k, leaf)
            self.fq_info[k] = (got[0], minxid[0])
            if wrong[0]:
                self.problem("WRONG-QUEUE free queue %d holds %d block(s) of "
                             "the wrong kind (slot 0 is for internal pool "
                             "blocks, slot 1 for all others)" %
                             (k, wrong[0]))
            if got[0] != count:
                self.problem("free queue %d: space manager says %d block(s), "
                             "the tree holds %d" % (k, count, got[0]))
            queued += got[0]
        print("free queue: %d block(s) waiting to be freed" % queued)

    # ---- internal pool ----------------------------------------------
    def audit_pool(self):
        """The pool bitmap must mark used exactly the pool blocks this
        checkpoint references (chunk-info blocks, chunk bitmaps) and the
        pool blocks queued for freeing; the ring state must be sound."""
        b = self.sm
        if self.ip_count == 0:
            return
        bm_size = u32(b, 160)
        ring_blocks = u32(b, 164)
        bm_base = u64(b, 168)
        head, tail = struct.unpack_from("<HH", b, 320)
        xid_off, idx_off, next_off = struct.unpack_from("<III", b, 324)
        if bm_size == 0 or ring_blocks % bm_size:
            self.problem("POOL-RING bad pool bitmap geometry (%d of %d "
                         "blocks)" % (ring_blocks, bm_size))
            return
        slots = ring_blocks // bm_size
        if max(xid_off, idx_off) + 8 > self.bs or \
                next_off + 2 * slots > self.bs:
            self.problem("POOL-RING ring state offsets lie outside the "
                         "space manager block")
            return
        cur = u64(b, idx_off)
        nxt = list(struct.unpack_from("<%dH" % slots, b, next_off))
        err = pool_ring_check(slots, cur, head, tail, nxt)
        if err:
            self.problem("POOL-RING %s" % err)
            return
        sm_xid = u64(b, 16)
        if u64(b, xid_off) != sm_xid:
            self.problem("POOL-RING the pool bitmap says xid %d, the space "
                         "manager is xid %d" % (u64(b, xid_off), sm_xid))
        bits = b"".join(self.img.read(bm_base + cur * bm_size + i)
                        for i in range(bm_size))
        used = {j for j in range(self.ip_count)
                if bits[j >> 3] >> (j & 7) & 1}
        res = pool_account(self.ip_count, used, self.pool_live,
                           self.pool_queued)
        for name, items in res.items():
            if not items:
                continue
            self.problem("%s %d internal pool block(s) (first %d, last %d)"
                         % (name, len(items), self.ip_base + items[0],
                            self.ip_base + items[-1]))
        print("internal pool: copy %d of %d current, %d used = %d live + "
              "%d queued" % (cur, slots, len(used), len(self.pool_live),
                             len(self.pool_queued)))

    # ---- volumes ----------------------------------------------------
    def resolver(self, storage, live):
        if storage == OBJ_EPHEMERAL:
            return self.eph
        if storage == OBJ_PHYSICAL:
            return lambda oid: oid
        return lambda oid: live[oid][1] if oid in live else None

    def audit_volume(self, idx, vol_paddr):
        vb = self.img.read(vol_paddr)
        if u32(vb, 32) != APSB_MAGIC:
            self.problem("volume %d: block %d is not a volume superblock" %
                         (idx, vol_paddr))
            return
        if not checksum_ok(vb):
            self.problem("volume %d: superblock %d has a bad checksum" %
                         (idx, vol_paddr))
        self.claim(vol_paddr, 1, "volume %d superblock" % idx)
        name = "volume %d" % idx
        incompat = u64(vb, 56)
        self.vol_ci = (incompat & APFS_INCOMPAT_CASE_INSENSITIVE) != 0
        self.drec_checked = 0
        self.drec_unverified = 0
        self.vol_own = set()
        self.vol_modes = {}
        self.note("%s is %s (incompatible features 0x%x)" %
                  (name, "case-insensitive" if self.vol_ci
                   else "case-sensitive", incompat))
        omap_paddr = u64(vb, 128)
        live = self.load_omap(omap_paddr, name)
        for text in check_omap_oids(live, u64(self.sb, 88)):
            self.problem("OMAP-OID %s: %s" % (name, text))
        trees = (("root", u64(vb, 136), u32(vb, 116)),
                 ("extent ref", u64(vb, 144), u32(vb, 120)),
                 ("snapshot meta", u64(vb, 152), u32(vb, 124)))
        for label, oid, typ in trees:
            if oid == 0:
                continue
            storage = typ & OBJ_STORAGE_MASK
            res = self.resolver(storage, live)
            root = res(oid)
            if root is None:
                self.problem("%s: %s tree oid %d does not resolve" %
                             (name, label, oid))
                continue
            leaf = self.leaf_handler(label, name)
            self.walk(root, res, "%s %s tree" % (name, label), leaf)
            if label == "root":
                self.note("%s: %d directory record hash(es) checked" %
                          (name, self.drec_checked))
                if self.drec_unverified:
                    self.note("%s: %d non-ASCII name(s) hash differently "
                              "from this tool's Unicode tables; not counted "
                              "as problems" % (name, self.drec_unverified))
        if u64(vb, 1024) or u64(vb, 1032):
            self.note("%s has an integrity or file extent tree that this "
                      "tool does not walk" % name)
        for text in check_vol_counters(vb, len(self.vol_own),
                                       self.vol_modes):
            self.problem("VOL-COUNTERS %s: %s" % (name, text))

    def leaf_handler(self, label, name):
        bs = self.bs
        if label == "root":
            def leaf(k, v):
                t = u64(k, 0) >> 60
                if (t == J_TYPE_INODE and len(v) >= 82 and
                        (u64(k, 0) & 0x0FFFFFFFFFFFFFFF) >= 16):
                    fmt = u16(v, 80) & 0o170000
                    self.vol_modes[fmt] = self.vol_modes.get(fmt, 0) + 1
                if t == J_TYPE_DIR_REC:
                    self.drec_checked += 1
                    bad = check_drec_key(k, self.vol_ci)
                    if bad is not None:
                        text, unverified = bad
                        if unverified:
                            self.drec_unverified += 1
                        else:
                            self.problem("HASH-MISMATCH %s: parent %d: %s" %
                                         (name, u64(k, 0) & 0x0FFFFFFFFFFFFFFF,
                                          text))
                if t == J_TYPE_FILE_EXTENT and len(v) >= 16:
                    length = u64(v, 0) & 0x00FFFFFFFFFFFFFF
                    phys = u64(v, 8)
                    if phys:
                        self.claim(phys, ceil_div(length, bs),
                                   "%s extent" % name, data=True)
            return leaf
        if label == "extent ref":
            def leaf(k, v):
                t = u64(k, 0) >> 60
                if t == J_TYPE_EXTENT and len(v) >= 8:
                    phys = u64(k, 0) & 0x0FFFFFFFFFFFFFFF
                    length = u64(v, 0) & 0x0FFFFFFFFFFFFFFF
                    self.claim(phys, ceil_div(length, bs),
                               "%s physical extent" % name, data=True)
            return leaf
        return lambda k, v: None

    # ---- driver -----------------------------------------------------
    def run(self):
        self.meta_seen = set()
        self.load_container()
        self.pick_checkpoint()
        self.mark_reserved()
        self.load_checkpoint_map()
        self.load_spaceman()
        self.load_free_queues()
        self.audit_pool()
        for oid in (self.spaceman_oid, self.reaper_oid):
            self.eph(oid)
        rb = self.eph(self.reaper_oid)
        if rb is not None:
            r = self.img.read(rb)
            self.eph_used.update((u64(r, 48), u64(r, 56)))
        container_omap = self.load_omap(self.omap_oid, "container")
        for i in range(self.max_fs):
            oid = u64(self.sb, 184 + 8 * i)
            if oid == 0:
                continue
            if oid not in container_omap:
                self.problem("volume oid %d is not in the container object "
                             "map" % oid)
                continue
            self.audit_volume(i, container_omap[oid][1])
        for oid, (typ, sub, size, paddr) in self.cpm.items():
            self.mark(paddr, ceil_div(size, self.bs), F_REACH)
        for text in check_tree_info(self.tree_info):
            self.problem("BTN-INFO " + text)
        for text in check_omap_stale(self.omap_stale, self.fl):
            self.problem("OMAP-STALE " + text)
        for text in check_phys_oid(self.phys_log):
            self.problem("PHYS-OID " + text)
        orphans = [oid for oid in self.cpm if oid not in self.eph_used]
        for oid in sorted(orphans):
            typ, sub, size, paddr = self.cpm[oid]
            self.note("ORPHAN-EPH: ephemeral object %d (type 0x%x, subtype "
                      "0x%x) at block %d is in the checkpoint map but nothing "
                      "refers to it; it uses a data ring slot" %
                      (oid, typ, sub, paddr))
        rc = self.report()
        if self.lint:
            rc |= self.macos_lint()
        return rc

    # ---- macOS rule lint (a model, not macOS's verdict) -------------
    def macos_lint(self):
        """Check the space manager and checkpoint rules macOS applies when it
        loads a checkpoint (spaceman_sanity_check and the checkpoint loader).
        The rules are inferred from macOS's log messages and from
        macOS-written checkpoints; they are a model. fsck_apfs -n on a Mac is
        the authority. Prints one line per rule."""
        bs = self.bs
        b = self.sm
        sm_xid = u64(b, 16)
        rules = []

        def rule(name, what, errs):
            rules.append((name, what, errs))

        # SM-OBJECT: the space manager object header
        e = []
        paddr = self.cpm[self.spaceman_oid][3]
        if u32(b, 24) != 0x80000005:
            e.append("o_type 0x%x, expected 0x80000005" % u32(b, 24))
        if u64(b, 8) != self.spaceman_oid:
            e.append("o_oid %d, expected %d" % (u64(b, 8), self.spaceman_oid))
        if sm_xid != self.xid:
            e.append("o_xid %d, checkpoint xid is %d" % (sm_xid, self.xid))
        if not checksum_ok(b):
            e.append("bad checksum")
        sstruct = u32(b, 340)
        if sstruct == 0 or sstruct > bs:
            e.append("sm_struct_size %d" % sstruct)
        rule("SM-OBJECT", "space manager header: type, oid, xid, checksum "
             "(block %d)" % paddr, e)

        # SM-GEOMETRY
        e = []
        bpc, cpc, cpcab = u32(b, 36), u32(b, 40), u32(b, 44)
        if u32(b, 32) != bs:
            e.append("sm_block_size %d, container block size %d" %
                     (u32(b, 32), bs))
        if bpc != bs * 8:
            e.append("blocks per chunk %d, expected %d" % (bpc, bs * 8))
        if cpc != (bs - 40) // 32:
            e.append("chunks per chunk-info block %d, expected %d" %
                     (cpc, (bs - 40) // 32))
        if cpcab != (bs - 40) // 8:
            e.append("chunk-info blocks per address block %d, expected %d" %
                     (cpcab, (bs - 40) // 8))
        d0 = struct.unpack_from("<QQIIQ", b, 48)
        d1 = struct.unpack_from("<QQIIQ", b, 96)
        nb_total = u64(self.sb, 40)
        if d0[0] != nb_total:
            e.append("device 0 has %d blocks, container has %d" %
                     (d0[0], nb_total))
        if bpc and d0[1] != ceil_div(d0[0], bpc):
            e.append("device 0 chunk count %d, expected %d" %
                     (d0[1], ceil_div(d0[0], bpc)))
        if cpc and d0[2] != ceil_div(d0[1], cpc):
            e.append("device 0 chunk-info block count %d, expected %d" %
                     (d0[2], ceil_div(d0[1], cpc)))
        if any(d1):
            e.append("device 1 is not empty: %r" % (d1,))
        rule("SM-GEOMETRY", "block, chunk and chunk-info counts match the "
             "container size", e)

        # SM-CHUNKS: the chunk records
        e = []
        recs = self.chunk_recs
        if len(recs) != d0[1]:
            e.append("%d chunk record(s), device says %d chunks" %
                     (len(recs), d0[1]))
        if sum(self.cib_counts) != d0[1]:
            e.append("chunk-info blocks hold %d chunk(s), device says %d" %
                     (sum(self.cib_counts), d0[1]))
        for i, (xid, addr, nb, nfree, bm) in enumerate(recs):
            want_nb = min(bpc, d0[0] - i * bpc)
            if addr != i * bpc:
                e.append("chunk %d starts at block %d, expected %d" %
                         (i, addr, i * bpc))
            if nb != want_nb:
                e.append("chunk %d has %d blocks, expected %d" %
                         (i, nb, want_nb))
            if nfree > nb:
                e.append("chunk %d free count %d exceeds %d blocks" %
                         (i, nfree, nb))
            if xid > sm_xid:
                e.append("chunk %d record xid %d is newer than the space "
                         "manager xid %d" % (i, xid, sm_xid))
            if bm >= nb_total:
                e.append("chunk %d bitmap block %d is outside the container"
                         % (i, bm))
        rule("SM-CHUNKS", "chunk records: count, address, size, free count, "
             "xid, bitmap address", e[:12])

        # SM-FREE
        e = []
        csum = sum(r[3] for r in recs)
        if d0[4] != csum:
            e.append("device 0 free count %d, chunk records add up to %d" %
                     (d0[4], csum))
        rule("SM-FREE", "device free count equals the sum of the chunk free "
             "counts", e)

        # SM-POOL
        e = []
        ip_count = u64(b, 152)
        bm_size, ring_blocks = u32(b, 160), u32(b, 164)
        bm_base, ip_base = u64(b, 168), u64(b, 176)
        head, tail = struct.unpack_from("<HH", b, 320)
        xid_off, idx_off, next_off = struct.unpack_from("<III", b, 324)
        if ip_count:
            if bm_size != ceil_div(ip_count, bs * 8):
                e.append("pool bitmap is %d block(s), %d pool blocks need %d"
                         % (bm_size, ip_count, ceil_div(ip_count, bs * 8)))
            if bm_size == 0 or ring_blocks % bm_size:
                e.append("ring of %d block(s) is not a multiple of %d" %
                         (ring_blocks, bm_size))
            else:
                slots = ring_blocks // bm_size
                if ip_base + ip_count > nb_total or \
                        bm_base + ring_blocks > nb_total:
                    e.append("pool or pool bitmap ring lies outside the "
                             "container")
                elif max(xid_off, idx_off) + 8 > bs or \
                        next_off + 2 * slots > bs:
                    e.append("ring state offsets lie outside the block")
                else:
                    cur = u64(b, idx_off)
                    nxt = list(struct.unpack_from("<%dH" % slots, b,
                                                  next_off))
                    err = pool_ring_check(slots, cur, head, tail, nxt)
                    if err:
                        e.append("ring: " + err)
                    if u64(b, xid_off) > sm_xid:
                        e.append("pool bitmap xid %d is newer than the space "
                                 "manager xid %d" % (u64(b, xid_off), sm_xid))
        rule("SM-POOL", "internal pool geometry and bitmap ring state", e)

        # SM-FQ: the free queues
        e = []
        for k in range(3):
            o = 200 + 40 * k
            count, tree_oid, oldest = struct.unpack_from("<QQQ", b, o)
            limit = u16(b, o + 24)
            if tree_oid == 0:
                if count:
                    e.append("queue %d: count %d with no tree" % (k, count))
                if oldest:
                    e.append("queue %d: no tree but oldest xid %d" %
                             (k, oldest))
                continue
            if tree_oid not in self.cpm:
                e.append("queue %d: tree oid %d is not in the checkpoint "
                         "map" % (k, tree_oid))
                continue
            got, minxid = self.fq_info.get(k, (0, None))
            if got != count:
                e.append("queue %d: count %d, tree holds %d block(s)" %
                         (k, count, got))
            if got and oldest != minxid:
                e.append("queue %d: oldest xid %d, tree's oldest is %s" %
                         (k, oldest, minxid))
            if oldest > sm_xid:
                e.append("queue %d: oldest xid %d is newer than the space "
                         "manager xid %d" % (k, oldest, sm_xid))
            if limit == 0:
                e.append("queue %d: tree node limit is 0" % k)
        rule("SM-FQ", "free queues: count, tree in the checkpoint map, oldest "
             "xid, node limit", e)

        # SM-FQ-LIMIT: model rule fitted to macOS-formatted disks. The main
        # queue's sfq_tree_node_limit grows with the chunk count and is capped
        # at 512: 15 at 2 chunks, 213 at 15 chunks, 512 at 116 chunks. The
        # macOS kernel rejected a fixed 512 at 15 chunks (spaceman_sanity_check)
        # but the cause is not proven.
        e = lint_fq_limit(u64(b, 56), u16(b, 200 + 40 + 24))
        rule("SM-FQ-LIMIT", "main free queue node limit follows the container "
             "size as macOS writes it (15 at 2 chunks, 213 at 15, cap 512)", e)

        # SM-FQ-TREES: model rule from observation only. Every macOS-written
        # checkpoint examined keeps a tree for the pool queue (slot 0, node
        # limit 1) and for the main queue (slot 1, node limit 512), with
        # about 90 and 300 to 700 entries pending. None has an empty queue,
        # so the empty case is unobserved. The reference does not say macOS
        # requires a tree.
        e = lint_fq_trees(b)
        rule("SM-FQ-TREES", "slots 0 and 1 have free-queue trees (every "
             "macOS checkpoint seen does; empty queues never seen)", e)

        # BTN-TABLE
        e = lint_node_tables(self.node_log, bs)
        rule("BTN-TABLE", "B-tree nodes reserve a table of contents sized "
             "for a full node (macOS: 448 bytes object map, 576 free "
             "queue); fsck_apfs: invalid btn_table_space", e[:12])

        # PHYS-OID
        e = check_phys_oid(self.phys_log)
        rule("PHYS-OID", "physical objects (object map blocks and tree "
             "nodes) carry their own block address as oid; macOS: wrong "
             "object - wanted oid X, got oid Y", e[:12])

        # CP-ORDER
        idx = u32(self.sb, 144)
        blocks = max(self.data_blocks, 1)
        e = lint_cpm_order(self.cpm_order, self.data_base, idx, blocks)
        rule("CP-ORDER", "checkpoint map entry k is data ring slot "
             "nx_xp_data_index + k", e[:12])

        # CP-COVER
        e = []
        dlen = u32(self.sb, 148)
        dnext = u32(self.sb, 132)
        cover = sum(ceil_div(self.cpm[o][2], bs) for o, _ in self.cpm_order)
        if cover != dlen:
            e.append("map entries cover %d block(s), nx_xp_data_len is %d" %
                     (cover, dlen))
        if idx >= blocks:
            e.append("data index %d outside a ring of %d" % (idx, blocks))
        if dnext != (idx + dlen) % blocks:
            e.append("nx_xp_data_next %d, expected %d" %
                     (dnext, (idx + dlen) % blocks))
        didx, dl = u32(self.sb, 136), u32(self.sb, 140)
        dn = u32(self.sb, 128)
        dblocks = max(self.desc_blocks, 1)
        if dn != (didx + dl) % dblocks:
            e.append("nx_xp_desc_next %d, expected %d" %
                     (dn, (didx + dl) % dblocks))
        if dl != self.cpm_nmaps + 1:
            e.append("descriptor area holds %d block(s), expected %d map "
                     "block(s) plus the superblock" % (dl, self.cpm_nmaps))
        rule("CP-COVER", "checkpoint map covers exactly nx_xp_data_len blocks; "
             "ring indexes agree", e)

        # CP-EPH: every ephemeral object
        e = []
        for oid, (typ, sub, size, pa) in sorted(self.cpm.items()):
            ob = self.img.read(pa)
            if not checksum_ok(ob):
                e.append("oid %d at block %d: bad checksum" % (oid, pa))
            if u64(ob, 16) != self.xid:
                e.append("oid %d at block %d: o_xid %d, checkpoint xid %d" %
                         (oid, pa, u64(ob, 16), self.xid))
            if u64(ob, 8) != oid:
                e.append("oid %d at block %d: header oid %d" %
                         (oid, pa, u64(ob, 8)))
            if u32(ob, 24) != typ or u32(ob, 28) != sub:
                e.append("oid %d: header type 0x%x/0x%x, map says 0x%x/0x%x"
                         % (oid, u32(ob, 24), u32(ob, 28), typ, sub))
        rule("CP-EPH", "each ephemeral object: checksum, o_xid equals the "
             "checkpoint xid, oid and type match the map", e)

        # CP-REQUIRED
        e = []
        for nm, oid in (("space manager", self.spaceman_oid),
                        ("reaper", self.reaper_oid)):
            if oid not in self.cpm:
                e.append("%s oid %d is not in the checkpoint map" % (nm, oid))
        rule("CP-REQUIRED", "space manager and reaper are in the checkpoint "
             "map", e)

        print("macos-lint (a model of macOS's rules, not macOS's verdict), "
              "checkpoint xid %d:" % self.xid)
        failed = 0
        for name, what, errs in rules:
            print("  %-4s %-11s %s" % ("FAIL" if errs else "pass", name,
                                       what))
            for t in errs:
                print("         - " + t)
            if errs:
                failed += 1
        print("LINT RESULT: %d of %d rule(s) failed" % (failed, len(rules)))
        return 1 if failed else 0

    def report(self):
        res = account(self.fl)
        for name, rs in res.items():
            blocks = sum(c for _, c in rs)
            print("%-11s %d block(s) in %d range(s)" % (name, blocks, len(rs)))
            if blocks:
                self.problems += 1
            limit = None if self.verbose else 8
            for start, count in rs[:limit]:
                print("    blocks %d..%d (%d)" %
                      (start, start + count - 1, count))
            if limit is not None and len(rs) > limit:
                print("    ... %d more range(s); use --verbose" %
                      (len(rs) - limit))
        if self.problems:
            print("RESULT: %d problem(s) found" % self.problems)
            return 1
        print("RESULT: every block is accounted for")
        return 0


# ---- self test ------------------------------------------------------

def selftest():
    fails = 0

    def check(cond, what):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + what)
        if not cond:
            fails += 1

    # fletcher: the stored checksum must verify, a flipped bit must not
    blk = bytearray(4096)
    for i in range(8, 4096):
        blk[i] = (i * 7) & 0xFF
    struct.pack_into("<Q", blk, 0, fletcher64(bytes(blk)))
    check(checksum_ok(bytes(blk)), "fletcher64 verifies its own checksum")
    blk[100] ^= 1
    check(not checksum_ok(bytes(blk)), "fletcher64 detects a flipped bit")

    # reference implementation of the sequential definition
    def ref(b):
        n = len(b) // 4
        a = struct.unpack("<%dI" % n, b)
        s1 = s2 = 0
        for i in range(2, n):
            s1 = (s1 + a[i]) % MASK32
            s2 = (s2 + s1) % MASK32
        c1 = MASK32 - ((s1 + s2) % MASK32)
        c2 = MASK32 - ((s1 + c1) % MASK32)
        return (c2 << 32) | c1
    check(ref(bytes(blk)) == fletcher64(bytes(blk)),
          "fletcher64 equals the sequential definition")

    # accounting of the four categories
    fl = bytearray(16)
    fl[0] = F_ALLOC | F_REACH                # live and allocated: fine
    fl[1] = F_ALLOC                          # leak
    fl[2] = F_ALLOC                          # leak (coalesces with 1)
    fl[3] = F_REACH                          # dangling
    fl[4] = F_ALLOC | F_QUEUE                # queued, accounted for
    fl[5] = F_QUEUE                          # double free
    fl[6] = F_ALLOC | F_REACH | F_QUEUE      # freed but still used
    fl[7] = F_ALLOC | F_RESV | F_REACH       # ring: never a problem
    fl[8] = F_RESV | F_REACH                 # ring: never a problem
    res = account(fl)
    check(res["LEAK"] == [(1, 2)], "leak ranges are coalesced")
    check(res["DANGLING"] == [(3, 1)], "dangling reference found")
    check(res["DOUBLE-FREE"] == [(5, 1)], "double free found")
    check(res["FREED-USED"] == [(6, 1)], "freed-but-used found")
    clean = bytearray([F_ALLOC | F_REACH, F_ALLOC | F_QUEUE, 0, F_RESV])
    check(all(not v for v in account(clean).values()),
          "a fully accounted array reports nothing")

    # internal pool bitmap ring: macOS states decoded from a real disk
    # (container xids 668 to 670, 16 copies).
    nx668 = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0xFFFF, 0xFFFF, 13, 14, 15, 0]
    nx669 = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0xFFFF, 0xFFFF, 14, 15, 0]
    nx670 = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0xFFFF, 0xFFFF, 15, 0]
    check(pool_ring_check(16, 11, 12, 10, nx668) is None,
          "pool ring: macOS xid 668 state is sound")
    cur, head, tail, nxt = 11, 12, 10, nx668
    cur, head, tail, nxt = pool_ring_advance(16, cur, head, tail, nxt)
    check((cur, head, tail) == (12, 13, 11) and nxt[10:12] == [11, 0xFFFF],
          "pool ring: one commit reproduces macOS xid 669")
    check(pool_ring_check(16, cur, head, tail, nxt) is None,
          "pool ring: state after one commit is sound")
    cur, head, tail, nxt = pool_ring_advance(16, cur, head, tail, nxt)
    check((cur, head, tail) == (13, 14, 12) and
          nxt[11:13] == [12, 0xFFFF], "pool ring: two commits reproduce "
          "macOS xid 670")
    check(nxt[:15] == nx670[:15] and nxt[15] == nx670[15],
          "pool ring: free-next array equals macOS xid 670")
    c, h, t, n = 0, 1, 15, [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
                            15, 0xFFFF]
    for _ in range(40):
        c, h, t, n = pool_ring_advance(16, c, h, t, n)
        if pool_ring_check(16, c, h, t, n):
            break
    check(pool_ring_check(16, c, h, t, n) is None,
          "pool ring: stays sound over 40 commits")
    check(pool_ring_check(16, 5, 5, 4, nx668) is not None,
          "pool ring: head equal to the current copy is rejected")
    check(pool_ring_check(16, 11, 12, 9, nx668) is not None,
          "pool ring: a copy missing from the list is rejected")
    c1, h1, t1, n1 = pool_ring_advance(3, 0, 1, 1, [0xFFFF, 0xFFFF, 0xFFFF])
    check((c1, h1, t1) == (1, 0, 0), "pool ring: a one-copy list rotates")
    res = pool_account(8, {1, 2, 3}, {1, 2}, {3})
    check(not any(res.values()), "pool account: live plus queued is clean")
    res = pool_account(8, {1, 2, 3, 5}, {1, 4}, {3})
    check(res["POOL-DANGLING"] == [4] and res["POOL-LEAK"] == [2, 5],
          "pool account: dangling and leaked pool blocks found")
    res = pool_account(8, {1}, {1}, {3})
    check(res["POOL-DOUBLE-FREE"] == [3],
          "pool account: a queued block that is already free is found")

    # fixed size leaf node: two 16 byte keys, 8 byte values
    bs = 4096
    node = bytearray(bs)
    struct.pack_into("<HHI", node, 32, 1 | 2 | 4, 0, 2)    # root leaf fixed
    struct.pack_into("<HH", node, 40, 0, 8)                # table space
    kbase = 56 + 8
    valend = bs - 40
    struct.pack_into("<HH", node, 56, 0, 8)
    struct.pack_into("<HH", node, 60, 16, 16)
    struct.pack_into("<QQ", node, kbase, 5, 100)
    struct.pack_into("<QQ", node, kbase + 16, 6, 200)
    struct.pack_into("<Q", node, valend - 8, 3)
    struct.pack_into("<Q", node, valend - 16, 4)
    flags, level, ents = parse_node(bytes(node), bs, (16, 8))
    check(len(ents) == 2 and u64(ents[0][0], 8) == 100 and
          u64(ents[0][1], 0) == 3 and u64(ents[1][0], 8) == 200 and
          u64(ents[1][1], 0) == 4, "fixed size node entries decode")
    struct.pack_into("<HH", node, 60, 16, 0xFFFF)
    _, _, ents = parse_node(bytes(node), bs, (16, 8))
    check(ents[1][1] == b"", "a ghost entry has no value")

    check(ceil_div(1, 4096) == 1 and ceil_div(4096, 4096) == 1 and
          ceil_div(4097, 4096) == 2, "ceil_div rounds up")

    # directory record hashes decoded from a case-sensitive volume that macOS
    # formatted (incompatible features 0x8): the hash is of the unfolded name
    def drec_key(parent, name, word=None):
        raw = name.encode("utf-8") + b"\0"
        if word is None:
            word = (drec_hash(name, False) << 10) | len(raw)
        return struct.pack("<QI", (9 << 60) | parent, word) + raw

    check(drec_hash(".Spotlight-V100", False) == 0x2CADF8,
          "case-sensitive hash of .Spotlight-V100 is 0x2cadf8 (macOS)")
    check(drec_hash(".Spotlight-V100", True) == 0x8B785,
          "case-insensitive hash of .Spotlight-V100 is 0x8b785 (folded)")
    check(drec_hash(".fseventsd", False) == 0x272F85,
          "case-sensitive hash of .fseventsd is 0x272f85 (macOS)")
    check((drec_hash("root", False) << 10 | 5) == 0xB671E405 and
          (drec_hash("root", True) << 10 | 5) == 0xB671E405,
          "root has the same key word on both volume kinds (macOS)")
    check((drec_hash("private-dir", False) << 10 | 12) == 0xACA68C0C and
          (drec_hash("private-dir", True) << 10 | 12) == 0xACA68C0C,
          "private-dir has the same key word on both volume kinds (macOS)")
    cs_key = drec_key(2, ".Spotlight-V100", 0xB2B7E010)
    check(check_drec_key(cs_key, False) is None,
          "the macOS case-sensitive .Spotlight-V100 key passes (cs)")
    bad = check_drec_key(cs_key, True)
    check(bad is not None and not bad[1],
          "the same key is a hash mismatch on a case-insensitive volume")
    check(check_drec_key(drec_key(2, ".fseventsd", 0x9CBE140B), False)
          is None, "the macOS case-sensitive .fseventsd key passes")
    check(check_drec_key(drec_key(2, "Foo"), False) is None and
          check_drec_key(drec_key(2, "foo"), False) is None,
          "Foo and foo carry different hashes on a case-sensitive volume")
    check(drec_hash("Foo", False) != drec_hash("foo", False) and
          drec_hash("Foo", True) == drec_hash("foo", True),
          "Foo and foo differ only on a case-sensitive volume")
    check(check_drec_key(drec_key(2, "Foo", (drec_hash("foo", True) << 10) |
          4), True) is None, "a folded hash passes on a case-insensitive "
          "volume")
    flipped = bytearray(drec_key(2, "abc"))
    flipped[9] ^= 0x10
    bad = check_drec_key(bytes(flipped), False)
    check(bad is not None and not bad[1], "a corrupted hash is detected")
    check(check_drec_key(drec_key(2, "abc")[:14], False) is not None,
          "a truncated key is detected")
    check(drec_hash("\u00e9", True) == drec_hash("e\u0301", True) and
          drec_hash("\u00e9", False) == drec_hash("e\u0301", False),
          "NFC and NFD spellings hash the same")
    uni = check_drec_key(drec_key(2, "\u00e9", 0x12345 << 10 | 3), False)
    check(uni is not None and uni[1], "a non-ASCII mismatch is only a note")
    # macOS-rule lint helpers. The fixtures are the observed shapes: macOS
    # keeps trees 1027 and 1029 for slots 0 and 1 (empty or not); the driver's
    # first commit once left slot 0 with oid 0; sdd-master.img XID 672 listed
    # its checkpoint map entries out of ring order.
    sm = bytearray(4096)
    struct.pack_into("<QQQHxxxxxxxx", sm, 200, 0, 1027, 0, 1)
    struct.pack_into("<QQQHxxxxxxxx", sm, 240, 0, 1029, 0, 512)
    check(lint_fq_trees(bytes(sm)) == [], "lint: empty queues that keep "
          "their trees pass (macOS and newfs_apfs XID 1)")
    struct.pack_into("<QQQHxxxxxxxx", sm, 200, 0, 0, 0, 0)
    res = lint_fq_trees(bytes(sm))
    check(len(res) == 1 and "queue 0" in res[0], "lint: a pool queue whose "
          "tree was dropped is flagged (stage B, XID 2)")
    struct.pack_into("<QQQHxxxxxxxx", sm, 240, 0, 0, 0, 0)
    check(len(lint_fq_trees(bytes(sm))) == 2, "lint: both queues without "
          "trees are flagged")
    check(lint_cpm_order([(1024, 4976), (1025, 4977), (1027, 4978)], 4000,
          976, 1000) == [], "lint: map entries in ring order pass")
    bad = lint_cpm_order([(1024, 4978), (1025, 4976), (1027, 4980),
                          (1044, 4977), (1184, 4979)], 4000, 976, 1000)
    check(len(bad) == 5, "lint: the XID 672 order from sdd-master.img is "
          "flagged")
    check(lint_cpm_order([(1, 4999), (2, 4000)], 4000, 999, 1000) == [],
          "lint: ring order wraps at the end of the data area")
    # BTN-TABLE fixtures: the table sizes decoded from a macOS-formatted
    # disk (448 object map, 576 free queue) and the sizes fsck_apfs 12.7.6
    # rejected on newfs_apfs output (64) and on driver commits (8, 12).
    # Tuple: (owner, paddr, flags, nkeys, table_len, free_len, (ksz, vsz)).
    check(lint_node_tables([("omap", 1990, 7, 12, 448, 3136, (16, 16)),
                            ("fq", 28, 7, 0, 576, 3424, (16, 8))], 4096) == [],
          "lint: macOS table sizes pass")
    check(len(lint_node_tables([("omap", 1975, 7, 1, 64, 3904, (16, 16))],
                               4096)) == 1,
          "lint: newfs_apfs's 64 byte object-map table is flagged")
    check(len(lint_node_tables([("omap", 1995, 7, 2, 8, 3928, (16, 16)),
                                ("omap", 2005, 7, 3, 12, 3892, (16, 16))],
                               4096)) == 2,
          "lint: the driver's exact-size tables are flagged")
    # PHYS-OID fixtures: the failure macOS reported on a driver-written disk,
    # an object map tree node copied from block 0x3bc9 to 0x3bca that still
    # said 0x3bc9, and the correct case.
    check(check_phys_oid([("volume 0 omap", 0x3bc9, 0x3bc9),
                          ("container omap object", 0x3bbd, 0x3bbd)]) == [],
          "phys-oid: oid equal to the block address passes")
    res = check_phys_oid([("volume 0 omap", 0x3bca, 0x3bc9)])
    check(len(res) == 1 and "15306" in res[0] and "15305" in res[0],
          "phys-oid: a copied node that kept its old oid is flagged")
    check(lint_node_tables([("omap", 9, 7, 111, 4, 0, (16, 16))], 4096) == [],
          "lint: a full node may give the table room back")
    check(len(lint_node_tables([("fs", 5, 3, 4, 32, 3000, (0, 0))],
                               4096)) == 1,
          "lint: a variable-size node with under 64 bytes of table is "
          "flagged")
    # BTN-INFO fixtures: the fsroot of the stage C image (fsck_apfs 12.7.6:
    # "invalid btn_btree.bt_longest_key (expected 25, actual 24)").
    check(len(check_tree_info([("fs", 2001, 24, 25, 116, 160)])) == 2,
          "btn-info: a root with a short longest key and value is flagged")
    check(check_tree_info([("fs", 2001, 25, 25, 160, 160),
                           ("omap", 5, 16, 16, 16, 16),
                           ("fs", 9, 40, 25, 200, 160)]) == [],
          "btn-info: equal or longer records pass")
    # OMAP-STALE fixtures: oid 1026 at XID 1 -> block 1976 and oid 1028 at
    # XID 1 -> block 1979, freed by the driver, with their records kept.
    fl = bytearray(3000)
    fl[1991] = F_ALLOC
    fl[2004] = F_ALLOC
    fl[7] = F_RESV
    stale = [("container", 1026, 1, 1976), ("volume 0", 1028, 1, 1979),
             ("volume 0", 1028, 2, 1991), ("volume 0", 1028, 9, 7)]
    res = check_omap_stale(stale, fl)
    check(len(res) == 2 and "1976" in res[0] and "1979" in res[1],
          "omap-stale: records that map to free blocks are flagged")
    check(check_omap_stale([("volume 0", 1, 1, 5000)], fl) == [],
          "omap-stale: a block beyond the flag array is not flagged")
    # SM-FQ-LIMIT: the three macOS-formatted sizes seen (2, 15 and 116 chunks)
    check(fq_limit_model(2) == 15 and fq_limit_model(15) == 213 and
          fq_limit_model(116) == 512,
          "fq-limit: model reproduces the macOS values at 2, 15 and 116 chunks")
    check(lint_fq_limit(15, 213) == [], "fq-limit: 213 at 15 chunks passes")
    check(len(lint_fq_limit(15, 512)) == 1,
          "fq-limit: a fixed 512 at 15 chunks is flagged")
    check(lint_fq_limit(116, 512) == [], "fq-limit: the 512 cap passes")

    # OMAP-OID: macOS keeps every object map oid below nx_next_oid.
    check(check_omap_oids(range(1028, 1042), 1042) == [],
          "omap-oid: the macOS reference oids 1028..1041 pass at 1042")
    check(len(check_omap_oids([1028, 15303], 1108)) == 1,
          "omap-oid: a block address as oid (15303) is flagged")
    check(len(check_omap_oids([1042], 1042)) == 1,
          "omap-oid: an oid equal to nx_next_oid is flagged")

    # VOL-COUNTERS: macOS's 2 GB disk (238 counted blocks, 92 files, 15
    # user directories, no symlinks) is clean; stale counters are flagged.
    def vsb_counts(alloc, files, dirs, links, other):
        vb = bytearray(4096)
        struct.pack_into("<QQQQQ", vb, 88, alloc, 0, 0, 0, 0)
        struct.pack_into("<QQQQ", vb, 184, files, dirs, links, other)
        struct.pack_into("<Q", vb, 88, alloc)
        return bytes(vb)
    modes = {0o100000: 92, 0o040000: 15}
    check(check_vol_counters(vsb_counts(238, 92, 15, 0, 0), 238, modes) == [],
          "vol-counters: the macOS reference counts pass")
    check(len(check_vol_counters(vsb_counts(239, 92, 15, 0, 0), 238,
                                 modes)) == 1,
          "vol-counters: counting the volume superblock is flagged")
    check(len(check_vol_counters(vsb_counts(238, 93, 15, 0, 0), 238,
                                 modes)) == 1,
          "vol-counters: a stale file count is flagged")
    modes_l = {0o100000: 2, 0o120000: 1}
    check(check_vol_counters(vsb_counts(7, 2, 0, 1, 0), 7, modes_l) == [],
          "vol-counters: a symlink is counted as a symlink")
    check(len(check_vol_counters(vsb_counts(7, 3, 0, 0, 0), 7, modes_l)) == 2,
          "vol-counters: a symlink counted as a file is flagged twice")
    check(check_vol_counters(vsb_counts(5, 0, 0, 0, 0), 5, {}) == [],
          "vol-counters: a fresh newfs_apfs volume (5 blocks) passes")
    print("%d failure(s)" % fails)
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description="APFS block accounting audit")
    ap.add_argument("image", nargs="?")
    ap.add_argument("--offset", type=lambda s: int(s, 0), default=None,
                    help="byte offset of the container in IMAGE")
    ap.add_argument("--xid", type=lambda s: int(s, 0), default=None,
                    help="audit the newest checkpoint not newer than XID")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--macos-lint", action="store_true",
                    help="also check the space manager and checkpoint "
                    "rules macOS applies (a model, not macOS's verdict)")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    if not args.image:
        ap.error("IMAGE is required")
    try:
        img = Image(args.image, args.offset or 0)
        if args.offset is None:
            b = img.read(0) if img.size >= 4096 else b""
            if u32(b, 32) != NX_MAGIC:
                off = find_partition(img)
                if off is None:
                    raise AuditError("no container at offset 0 and no APFS "
                                     "partition in a GPT; use --offset")
                print("APFS partition found at byte offset %d" % off)
                img.off = off
        return Audit(img, args.xid, args.verbose, args.macos_lint).run()
    except (AuditError, OSError, struct.error) as e:
        print("cannot audit: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
