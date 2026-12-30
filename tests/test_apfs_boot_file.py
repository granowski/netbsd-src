#!/usr/bin/env python3
"""Synthetic tests for standalone APFS file records."""
import ctypes as c
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from test_apfs_boot_omap import node as omap_node, READ, SIZE
from test_apfs_boot_tree import node, CMP

ROOT = Path(__file__).resolve().parents[1]
OK, NOT_FOUND, ARGUMENT, IO, CORRUPT, UNSUPPORTED = range(6)


class Tree(c.Structure):
    _fields_ = [('read', READ), ('context', c.c_void_p), ('scratch', c.c_void_p),
                ('block_size', c.c_size_t), ('blocks', c.c_uint64),
                ('omap_root', c.c_uint64), ('root_oid', c.c_uint64),
                ('xid', c.c_uint64), ('compare', CMP), ('compare_context', c.c_void_p)]


class Inode(c.Structure):
    _fields_ = [('stream_id', c.c_uint64), ('size', c.c_uint64)]


class Extent(c.Structure):
    _fields_ = [('logical', c.c_uint64), ('length', c.c_uint64),
                ('physical', c.c_uint64)]


def key(oid, kind, tail=b''):
    return struct.pack('<Q', oid | kind << 60) + tail


def inode_value():
    v = bytearray(140)
    struct.pack_into('<Q', v, 8, 42)
    struct.pack_into('<H', v, 80, 0o100644)
    struct.pack_into('<HHBBH', v, 92, 1, 40, 8, 0, 40)
    struct.pack_into('<Q', v, 100, SIZE + 10)
    return v


class FileTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / 'tests')
        library = Path(cls.temp.name) / 'file.so'
        base = ROOT / 'sys/lib/libsa'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c99', '-Wall', '-Wextra',
                        '-Werror', '-shared', '-fPIC',
                        *(str(base / f'apfs_boot_{n}.c') for n in ('file', 'tree', 'omap')),
                        '-o', str(library)], check=True)
        cls.lib = c.CDLL(str(library))
        cls.lib.apfs_boot_file_component.argtypes = [c.POINTER(Tree), c.c_uint64,
            c.c_char_p, c.c_size_t, c.c_uint32, c.POINTER(c.c_uint64)]
        cls.lib.apfs_boot_file_inode.argtypes = [c.POINTER(Tree), c.c_uint64, c.POINTER(Inode)]
        cls.lib.apfs_boot_file_extent.argtypes = [c.POINTER(Tree), c.c_uint64,
            c.c_uint64, c.POINTER(Extent)]
        cls.lib.apfs_boot_file_read_extent.argtypes = [c.POINTER(Tree), c.POINTER(Inode),
            c.POINTER(Extent), c.c_uint64, c.c_void_p, c.c_size_t, c.POINTER(c.c_size_t)]
        cls.lib.apfs_boot_file_read.argtypes = [c.POINTER(Tree), c.POINTER(Inode),
            c.c_uint64, c.c_void_p, c.c_size_t, c.POINTER(c.c_size_t)]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.disk = {1: omap_node(1, 0, [((10, 1), (0, SIZE, 20))], True),
                     30: bytes([17]) * SIZE, 31: bytes([34]) * SIZE}
        self.scratch = c.create_string_buffer(SIZE)

        @READ
        def read(ctx, addr, buf, size):
            if addr not in self.disk:
                return 1
            c.memmove(buf, bytes(self.disk[addr]), size)
            return 0

        @CMP
        def compare(ctx, a, alen, b, blen):
            a, b = c.string_at(a, alen), c.string_at(b, blen)
            def order(k):
                if len(k) < 8:
                    return (0, 0, k)
                h = struct.unpack_from('<Q', k)[0]
                tail = struct.unpack_from('<Q', k, 8)[0] if h >> 60 == 8 and len(k) == 16 else k[8:]
                return (h & ((1 << 60) - 1), h >> 60, tail)
            a, b = order(a), order(b)
            return (a > b) - (a < b)

        self.read, self.compare = read, compare
        self.tree = Tree(read, None, c.addressof(self.scratch), SIZE, 100, 1, 10, 5,
                         compare, None)

    def record(self, k, v):
        self.disk[20] = node(10, 0, [(k, bytes(v))], True)

    def test_component(self):
        k = key(2, 9, struct.pack('<I', 123 << 10 | 5) + b'boot\0')
        self.record(k, struct.pack('<QQH', 7, 0, 8))
        out = c.c_uint64(999)
        call = self.lib.apfs_boot_file_component
        self.assertEqual(call(c.byref(self.tree), 2, b'boot', 4, 123, c.byref(out)), OK)
        self.assertEqual(out.value, 7)
        self.assertEqual(call(c.byref(self.tree), 2, b'nope', 4, 123, c.byref(out)), NOT_FOUND)
        self.assertEqual(call(c.byref(self.tree), 2, b'a/b', 3, 123, c.byref(out)), UNSUPPORTED)
        self.record(k, b'\0' * 18)
        self.assertEqual(call(c.byref(self.tree), 2, b'boot', 4, 123, c.byref(out)), CORRUPT)
        self.assertEqual(out.value, 7)
        self.record(k, struct.pack('<QQH', 7, 0, 8) + b'\0')
        self.assertEqual(call(c.byref(self.tree), 2, b'boot', 4, 123, c.byref(out)), UNSUPPORTED)
        self.assertEqual(call(c.byref(self.tree), 2, b'\xc3\xa9', 2, 123, c.byref(out)), UNSUPPORTED)

    def test_inode(self):
        k = key(7, 3)
        v = inode_value()
        call = self.lib.apfs_boot_file_inode
        out = Inode(99, 99)
        self.record(k, v)
        self.assertEqual(call(c.byref(self.tree), 7, c.byref(out)), OK)
        self.assertEqual((out.stream_id, out.size), (42, SIZE + 10))
        for offset, fmt, value, expected in [(80, 'H', 0o040755, UNSUPPORTED),
                (68, 'I', 0x20, UNSUPPORTED), (94, 'H', 41, CORRUPT),
                (116, 'Q', 1, UNSUPPORTED), (98, 'H', 39, CORRUPT)]:
            bad = bytearray(v)
            struct.pack_into('<' + fmt, bad, offset, value)
            self.record(k, bad)
            self.assertEqual(call(c.byref(self.tree), 7, c.byref(out)), expected)
            self.assertEqual((out.stream_id, out.size), (42, SIZE + 10))
        self.record(k, v[:91])
        self.assertEqual(call(c.byref(self.tree), 7, c.byref(out)), CORRUPT)

    def test_extent_and_read(self):
        k = key(42, 8, struct.pack('<Q', 0))
        call = self.lib.apfs_boot_file_extent
        out = Extent()
        self.record(k, struct.pack('<QQQ', 2 * SIZE, 30, 0))
        self.assertEqual(call(c.byref(self.tree), 42, 0, c.byref(out)), OK)
        inode = Inode(42, SIZE + 10)
        buf, done = c.create_string_buffer(30), c.c_size_t(999)
        read = self.lib.apfs_boot_file_read_extent
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), c.byref(out),
                              SIZE - 5, buf, 30, c.byref(done)), OK)
        self.assertEqual(done.value, 15)
        self.assertEqual(buf.raw[:15], bytes([17]) * 5 + bytes([34]) * 10)
        del self.disk[31]
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), c.byref(out),
                              SIZE - 5, buf, 30, c.byref(done)), IO)
        self.assertEqual(done.value, 5)
        for length, physical, crypto, expected in [(SIZE, 100, 0, CORRUPT),
                (SIZE - 1, 30, 0, CORRUPT), (SIZE, 30, 1, UNSUPPORTED),
                (1 << 56 | SIZE, 30, 0, UNSUPPORTED), (0, 30, 0, CORRUPT)]:
            self.record(k, struct.pack('<QQQ', length, physical, crypto))
            self.assertEqual(call(c.byref(self.tree), 42, 0, c.byref(out)), expected)
        bad = Extent((1 << 64) - SIZE, SIZE, 30)
        done.value = 123
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), c.byref(bad),
                              bad.logical, buf, 30, c.byref(done)), ARGUMENT)
        self.assertEqual(done.value, 123)

    def test_arbitrary_read(self):
        records = [(key(42, 8, struct.pack('<Q', off)),
                    struct.pack('<QQQ', SIZE, block, 0))
                   for off, block in [(0, 30), (SIZE, 31)]]
        self.disk[20] = node(10, 0, records, True)
        inode = Inode(42, SIZE + 10)
        buf, done = c.create_string_buffer(30), c.c_size_t(999)
        read = self.lib.apfs_boot_file_read
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), SIZE - 5,
                              buf, 30, c.byref(done)), OK)
        self.assertEqual(done.value, 15)
        self.assertEqual(buf.raw[:15], bytes([17]) * 5 + bytes([34]) * 10)
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), inode.size + 1,
                              buf, 30, c.byref(done)), OK)
        self.assertEqual(done.value, 0)
        del self.disk[31]
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), SIZE - 5,
                              buf, 30, c.byref(done)), IO)
        self.assertEqual(done.value, 5)
        self.disk[20] = node(10, 0, records[:1], True)
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), SIZE - 5,
                              buf, 30, c.byref(done)), NOT_FOUND)
        self.assertEqual(done.value, 5)
        inode.stream_id = 43
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), 0,
                              buf, 30, c.byref(done)), NOT_FOUND)
        self.assertEqual(done.value, 0)

    def test_read_errors_and_seeks(self):
        inode = Inode(42, SIZE * 3)
        buf, done = c.create_string_buffer(8), c.c_size_t(99)
        read = self.lib.apfs_boot_file_read
        k = key(42, 8, struct.pack('<Q', SIZE))
        self.record(k, struct.pack('<QQQ', SIZE, 30, 0))
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), SIZE + 123,
                              buf, 8, c.byref(done)), OK)
        self.assertEqual((done.value, buf.raw), (8, bytes([17]) * 8))
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), 0,
                              buf, 8, c.byref(done)), NOT_FOUND)
        for value, expected in [(struct.pack('<QQQ', SIZE | 1 << 56, 30, 0), UNSUPPORTED),
                                (struct.pack('<QQQ', SIZE, 30, 1), UNSUPPORTED),
                                (struct.pack('<QQQ', SIZE, 0, 0), CORRUPT),
                                (b'bad', CORRUPT)]:
            self.record(k, value)
            self.assertEqual(read(c.byref(self.tree), c.byref(inode), SIZE,
                                  buf, 8, c.byref(done)), expected)
            self.assertEqual(done.value, 0)
        done.value = 99
        inode.stream_id = 0
        self.assertEqual(read(c.byref(self.tree), c.byref(inode), 0,
                              buf, 8, c.byref(done)), ARGUMENT)
        self.assertEqual(done.value, 99)


if __name__ == '__main__':
    unittest.main()