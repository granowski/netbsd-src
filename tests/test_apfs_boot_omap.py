#!/usr/bin/env python3
"""Host tests for the standalone physical object-map reader."""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SIZE = 4096
OK, NOT_FOUND, ARGUMENT, IO, CORRUPT, UNSUPPORTED = range(6)
READ = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_uint64,
                        ctypes.c_void_p, ctypes.c_size_t)


def seal(b):
    words = struct.unpack_from('<%dI' % ((len(b) - 8) // 4), b, 8)
    mod = 0xffffffff
    a = sum(words) % mod
    s = sum((len(words) - i) * w for i, w in enumerate(words)) % mod
    c = mod - (a + s) % mod
    d = mod - (a + c) % mod
    struct.pack_into('<Q', b, 0, c | d << 32)


def node(addr, level, entries, root=False, nodes=1):
    b = bytearray(SIZE)
    struct.pack_into('<QQII', b, 8, addr, 1, 0x40000000 | (2 if root else 3), 11)
    struct.pack_into('<HHIHH', b, 32, 4 | (1 if root else 0) | (2 if not level else 0),
                     level, len(entries), 0, len(entries) * 4)
    base = 56 + len(entries) * 4
    end = SIZE - (40 if root else 0)
    vlen = 8 if level else 16
    for i, (key, value) in enumerate(entries):
        struct.pack_into('<HH', b, 56 + i * 4, i * 16, (i + 1) * vlen)
        struct.pack_into('<QQ', b, base + i * 16, *key)
        if level:
            struct.pack_into('<Q', b, end - (i + 1) * vlen, value)
        else:
            struct.pack_into('<IIQ', b, end - (i + 1) * vlen, *value)
    if root:
        struct.pack_into('<IIIIIIQQ', b, end, 16, SIZE, 16, 16, 16, 16,
                         len(entries), nodes)
    seal(b)
    return b


class Value(ctypes.Structure):
    _fields_ = [('xid', ctypes.c_uint64), ('paddr', ctypes.c_uint64),
                ('size', ctypes.c_uint32), ('flags', ctypes.c_uint32)]


class OmapTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / 'tests')
        lib = Path(cls.temp.name) / 'omap.so'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c99', '-Wall', '-Wextra',
                        '-Werror', '-shared', '-fPIC',
                        str(ROOT / 'sys/lib/libsa/apfs_boot_omap.c'), '-o', str(lib)],
                       check=True)
        cls.lib = ctypes.CDLL(str(lib))
        cls.lookup = cls.lib.apfs_boot_omap_lookup
        cls.lookup.argtypes = [READ, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                               ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64,
                               ctypes.c_uint64, ctypes.POINTER(Value)]
        cls.lookup.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def lookup_tree(self, tree, oid=10, xid=100, root=1):
        calls = []

        @READ
        def read(ctx, addr, buf, size):
            calls.append(addr)
            if addr not in tree:
                return 1
            ctypes.memmove(buf, bytes(tree[addr]), size)
            return 0

        scratch = ctypes.create_string_buffer(SIZE + 1)
        result = Value(77, 88, 99, 111)
        before = bytes(result)
        status = self.lookup(read, None, ctypes.byref(scratch, 1), SIZE, 100,
                             root, oid, xid, ctypes.byref(result))
        if status != OK:
            self.assertEqual(bytes(result), before)
        return status, result, calls

    def test_versions_and_deletion(self):
        tree = {1: node(1, 0, [((9, 1), (0, 4096, 20)),
                                  ((10, 2), (0, 4096, 21)),
                                  ((10, 5), (1, 0, 0)),
                                  ((10, 8), (0, 4096, 22))], True)}
        for xid, status, expected in [(1, NOT_FOUND, None), (2, OK, (2, 0)),
                                      (7, OK, (5, 1)), (100, OK, (8, 0))]:
            with self.subTest(xid=xid):
                got, value, _ = self.lookup_tree(tree, xid=xid)
                self.assertEqual(got, status)
                if expected:
                    self.assertEqual((value.xid, value.flags), expected)

    def test_multilevel(self):
        tree = {1: node(1, 2, [((10, 1), 2), ((10, 8), 3)], True, 5),
                2: node(2, 1, [((10, 1), 4)]),
                3: node(3, 1, [((10, 8), 5)]),
                4: node(4, 0, [((10, 1), (0, 4096, 20)),
                               ((10, 4), (0, 4096, 21))]),
                5: node(5, 0, [((10, 8), (0, 4096, 22))])}
        status, val, calls = self.lookup_tree(tree, xid=7)
        self.assertEqual((status, val.xid, calls), (OK, 4, [1, 2, 4]))
        status, val, calls = self.lookup_tree(tree, xid=9)
        self.assertEqual((status, val.xid, calls), (OK, 8, [1, 3, 5]))
        tree[5] = node(5, 0, [((10, 7), (0, 4096, 22))])
        self.assertEqual(self.lookup_tree(tree, xid=9)[0], CORRUPT)
        del tree[5]
        self.assertEqual(self.lookup_tree(tree, xid=9)[0], IO)

    def test_malformed(self):
        original = node(1, 0, [((10, 1), (0, 4096, 20))], True)
        for offset, fmt, value, expected in [
                (24, 'I', 2, CORRUPT), (8, 'Q', 2, CORRUPT),
                (28, 'I', 9, CORRUPT), (32, 'H', 15, UNSUPPORTED),
                (34, 'H', 1, CORRUPT), (36, 'I', 0xffffffff, CORRUPT),
                (40, 'H', 65535, CORRUPT), (42, 'H', 65535, CORRUPT),
                (56, 'H', 65535, CORRUPT), (58, 'H', 0, CORRUPT),
                (SIZE - 40, 'I', 0x90, UNSUPPORTED),
                (SIZE - 36, 'I', 8192, CORRUPT),
                (SIZE - 32, 'I', 8, UNSUPPORTED),
                (SIZE - 8, 'Q', 0, CORRUPT),
                (SIZE - 56, 'I', 4, UNSUPPORTED),
                (SIZE - 48, 'Q', 100, CORRUPT)]:
            with self.subTest(offset=offset):
                b = bytearray(original)
                struct.pack_into('<' + fmt, b, offset, value)
                seal(b)
                self.assertEqual(self.lookup_tree({1: b})[0], expected)
        original[200] ^= 1
        self.assertEqual(self.lookup_tree({1: original})[0], CORRUPT)

    def test_unsorted(self):
        b = node(1, 0, [((10, 2), (0, 4096, 20)),
                         ((10, 1), (0, 4096, 21))], True)
        self.assertEqual(self.lookup_tree({1: b})[0], CORRUPT)

    def test_bad_arguments_and_cycle(self):
        tree = {1: node(1, 1, [((10, 1), 1)], True, 2)}
        status, _, calls = self.lookup_tree(tree)
        self.assertEqual(status, CORRUPT)
        self.assertEqual(calls, [1, 1])
        self.assertEqual(self.lookup_tree(tree, root=100)[0], ARGUMENT)

    def test_empty_and_out_of_range(self):
        self.assertEqual(self.lookup_tree({1: node(1, 0, [], True)})[0], NOT_FOUND)
        b = node(1, 0, [((10, 1), (0, 8192, 99))], True)
        self.assertEqual(self.lookup_tree({1: b})[0], CORRUPT)


if __name__ == '__main__':
    unittest.main()