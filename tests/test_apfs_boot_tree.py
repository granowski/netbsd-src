#!/usr/bin/env python3
"""Synthetic host tests for standalone filesystem-tree lookup."""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from test_apfs_boot_omap import node as omap_node, seal, READ, SIZE

ROOT = Path(__file__).resolve().parents[1]
OK, NOT_FOUND, ARGUMENT, IO, CORRUPT, UNSUPPORTED = range(6)
CMP = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p,
                       ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t)


def node(oid, level, entries, root=False, nodes=1):
    b = bytearray(SIZE)
    struct.pack_into('<QQII', b, 8, oid, 1, 2 if root else 3, 14)
    struct.pack_into('<HHIHH', b, 32, (1 if root else 0) | (2 if not level else 0),
                     level, len(entries), 0, len(entries) * 8)
    base = 56 + len(entries) * 8
    end = SIZE - (40 if root else 0)
    ko = vo = 0
    for i, (key, value) in enumerate(entries):
        vo += len(value)
        struct.pack_into('<HHHH', b, 56 + i * 8, ko, len(key), vo, len(value))
        b[base + ko:base + ko + len(key)] = key
        b[end - vo:end - vo + len(value)] = value
        ko += len(key)
    if root:
        struct.pack_into('<IIIIIIQQ', b, end, 0, SIZE, 0, 0, 32, 32,
                         len(entries), nodes)
    seal(b)
    return b


class Result(ctypes.Structure):
    _fields_ = [('key', ctypes.c_void_p), ('value', ctypes.c_void_p),
                ('key_size', ctypes.c_size_t), ('value_size', ctypes.c_size_t)]


class TreeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / 'tests')
        lib = Path(cls.temp.name) / 'tree.so'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c99', '-Wall', '-Wextra',
                        '-Werror', '-shared', '-fPIC',
                        str(ROOT / 'sys/lib/libsa/apfs_boot_tree.c'),
                        str(ROOT / 'sys/lib/libsa/apfs_boot_omap.c'), '-o', str(lib)],
                       check=True)
        cls.lib = ctypes.CDLL(str(lib))
        cls.lookup = cls.lib.apfs_boot_tree_lookup
        cls.lookup.argtypes = [READ, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                               ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64,
                               ctypes.c_uint64, CMP, ctypes.c_void_p, ctypes.c_void_p,
                               ctypes.c_size_t, ctypes.POINTER(Result)]
        cls.lookup.restype = ctypes.c_int
        cls.predecessor = cls.lib.apfs_boot_tree_predecessor
        cls.predecessor.argtypes = cls.lookup.argtypes
        cls.predecessor.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def search(self, disk, key=b'b', root=10, predecessor=False):
        calls = []

        @READ
        def read(ctx, addr, buf, size):
            calls.append(addr)
            if addr not in disk:
                return 1
            ctypes.memmove(buf, bytes(disk[addr]), size)
            return 0

        @CMP
        def compare(ctx, a, alen, b, blen):
            left, right = ctypes.string_at(a, alen), ctypes.string_at(b, blen)
            return (left > right) - (left < right)

        scratch = ctypes.create_string_buffer(SIZE + 1)
        result = Result(1, 2, 3, 4)
        before = bytes(result)
        target = ctypes.create_string_buffer(key)
        lookup = self.predecessor if predecessor else self.lookup
        status = lookup(read, None, ctypes.byref(scratch, 1), SIZE, 100,
                             1, root, 5, compare, None, target, len(key),
                             ctypes.byref(result))
        if status != OK:
            self.assertEqual(bytes(result), before)
            return status, None, calls
        return status, (ctypes.string_at(result.key, result.key_size),
                        ctypes.string_at(result.value, result.value_size)), calls

    def disk(self):
        return {1: omap_node(1, 0, [((10, 1), (0, SIZE, 20)),
                                     ((11, 1), (0, SIZE, 21)),
                                     ((12, 1), (0, SIZE, 22))], True),
                20: node(10, 1, [(b'a', struct.pack('<Q', 11)),
                                  (b'm', struct.pack('<Q', 12))], True, 3),
                21: node(11, 0, [(b'a', b'first'), (b'b', b'second')]),
                22: node(12, 0, [(b'm', b'third'), (b'zz', b'last')])}

    def test_lookup_and_absence(self):
        disk = self.disk()
        self.assertEqual(self.search(disk)[0:2], (OK, (b'b', b'second')))
        self.assertEqual(self.search(disk, b'zz')[0:2], (OK, (b'zz', b'last')))
        self.assertEqual(self.search(disk, b'c')[0], NOT_FOUND)
        self.assertEqual(self.search(disk, b'0')[0], NOT_FOUND)
        self.assertEqual(self.search(disk)[2], [1, 20, 1, 21])

    def test_predecessor(self):
        disk = self.disk()
        for key, expected in [(b'0', None), (b'a', (b'a', b'first')),
                              (b'c', (b'b', b'second')),
                              (b'm', (b'm', b'third')),
                              (b'zzz', (b'zz', b'last'))]:
            status, result, _ = self.search(disk, key, predecessor=True)
            self.assertEqual((status, result),
                             (OK, expected) if expected else (NOT_FOUND, None))

    def test_io_and_checksum(self):
        disk = self.disk()
        del disk[21]
        self.assertEqual(self.search(disk)[0], IO)
        disk = self.disk()
        disk[21][100] ^= 1
        self.assertEqual(self.search(disk)[0], CORRUPT)
        del disk[1]
        self.assertEqual(self.search(disk)[0], IO)

    def test_malformed_nodes(self):
        for offset, fmt, value, expected in [
                (8, 'Q', 99, CORRUPT), (16, 'Q', 2, CORRUPT),
                (24, 'I', 2, CORRUPT), (28, 'I', 11, CORRUPT),
                (32, 'H', 6, UNSUPPORTED), (34, 'H', 1, CORRUPT),
                (36, 'I', 0xffffffff, CORRUPT), (40, 'H', 65535, CORRUPT),
                (56, 'H', 65535, CORRUPT), (58, 'H', 0, CORRUPT),
                (60, 'H', 65535, CORRUPT), (62, 'H', 65535, CORRUPT)]:
            with self.subTest(offset=offset):
                disk = self.disk()
                struct.pack_into('<' + fmt, disk[21], offset, value)
                seal(disk[21])
                self.assertEqual(self.search(disk)[0], expected)
        disk = self.disk()
        disk[21] = node(11, 0, [(b'b', b'x'), (b'a', b'y')])
        self.assertEqual(self.search(disk)[0], CORRUPT)

    def test_omap_and_tree_flags(self):
        for flags, size, expected in [(1, 0, CORRUPT), (2, SIZE, UNSUPPORTED),
                                      (0, 8192, UNSUPPORTED)]:
            disk = self.disk()
            disk[1] = omap_node(1, 0, [((10, 1), (flags, size, 20))], True)
            self.assertEqual(self.search(disk)[0], expected)
        disk = self.disk()
        struct.pack_into('<I', disk[20], SIZE - 40, 0x80)
        seal(disk[20])
        self.assertEqual(self.search(disk)[0], UNSUPPORTED)
        self.assertEqual(self.search(self.disk(), b'')[0], ARGUMENT)


if __name__ == '__main__':
    unittest.main()