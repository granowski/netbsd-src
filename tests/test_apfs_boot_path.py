#!/usr/bin/env python3
"""Synthetic end-to-end tests for the standalone path resolver."""
import ctypes as c
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from test_apfs_boot_file import Tree, Inode, key, inode_value
from test_apfs_boot_tree import node, CMP
from test_apfs_boot_omap import node as omap_node, READ, SIZE

ROOT = Path(__file__).resolve().parents[1]
OK, NOT_FOUND, ARGUMENT, IO, CORRUPT, UNSUPPORTED = range(6)


def drec(parent, name, word):
    return key(parent, 9, struct.pack('<I', word) + name + b'\0')


def directory(mode=0o40755):
    v = bytearray(92)
    struct.pack_into('<H', v, 80, mode)
    return v


class PathTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / 'tests')
        base = ROOT / 'sys/lib/libsa'
        lib = Path(cls.temp.name) / 'path.so'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c99', '-Wall', '-Wextra',
                        '-Werror', '-shared', '-fPIC',
                        *(str(base / f'apfs_boot_{n}.c') for n in ('path', 'file', 'tree', 'omap')),
                        '-o', str(lib)], check=True)
        cls.lib = c.CDLL(str(lib))
        cls.lib.apfs_boot_path_resolve.argtypes = [c.POINTER(Tree), c.c_uint64,
            c.c_char_p, c.c_size_t, c.POINTER(c.c_uint64), c.POINTER(Inode)]

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        # Name/hash words are independently recorded macOS vectors from t_names.c.
        self.records = [
            (key(2, 3), directory()),
            (drec(2, b'root', 0xb671e405), struct.pack('<QQH', 256, 0, 4)),
            (key(256, 3), directory()),
            (drec(256, b'.Spotlight-V100', 0xb2b7e010), struct.pack('<QQH', 300, 0, 8)),
            (key(300, 3), inode_value()),
        ]
        self.disk = {1: omap_node(1, 0, [((10, 1), (0, SIZE, 20))], True)}
        self.scratch = c.create_string_buffer(SIZE)

        @READ
        def read(ctx, addr, buf, size):
            if addr not in self.disk:
                return 1
            c.memmove(buf, bytes(self.disk[addr]), size)
            return 0

        self.read = read
        self.tree = Tree(read, None, c.addressof(self.scratch), SIZE, 100, 1, 10, 5,
                         CMP(), None)

    def resolve(self, path):
        self.disk[20] = node(10, 0, self.records, True)
        oid, inode = c.c_uint64(999), Inode(999, 999)
        status = self.lib.apfs_boot_path_resolve(c.byref(self.tree), 2, path, len(path),
                                                 c.byref(oid), c.byref(inode))
        if status != OK:
            self.assertEqual((oid.value, inode.stream_id, inode.size), (999, 999, 999))
        return status, oid.value, inode.stream_id, inode.size

    def test_resolution_and_hash_vectors(self):
        self.assertEqual(self.resolve(b'/root/.Spotlight-V100'), (OK, 300, 42, SIZE + 10))
        self.assertEqual(self.resolve(b'root/.Spotlight-V100')[0], OK)
        self.assertEqual(self.resolve(b'Root/.Spotlight-V100')[0], NOT_FOUND)
        self.assertEqual(self.resolve(b'root/missing')[0], NOT_FOUND)

    def test_invalid_paths(self):
        for path in (b'/', b'//root', b'root/', b'root//x', b'.', b'..',
                     b'root/../x', b'root/\xc3\xa9', b'root/\0x', b'x' * 256):
            with self.subTest(path=path):
                self.assertEqual(self.resolve(path)[0], UNSUPPORTED)
        self.assertEqual(self.resolve(b'')[0], ARGUMENT)

    def test_types_and_bad_records(self):
        for index, value, expected in [
                (0, directory(0o100644), UNSUPPORTED),
                (2, directory(0o120777), UNSUPPORTED),
                (2, b'\0' * 80, CORRUPT),
                (3, struct.pack('<QQH', 300, 0, 0x18), UNSUPPORTED),
                (3, struct.pack('<QQH', 0, 0, 8), CORRUPT),
                (4, directory(), UNSUPPORTED)]:
            with self.subTest(index=index, expected=expected):
                old = self.records[index]
                self.records[index] = (old[0], value)
                self.assertEqual(self.resolve(b'root/.Spotlight-V100')[0], expected)
                self.records[index] = old

    def test_unsupported_collision_and_io(self):
        self.records.insert(3, (drec(256, b'\xc3\xa9', 0xb2b7e003), b'x'))
        self.assertEqual(self.resolve(b'root/.Spotlight-V100')[0], UNSUPPORTED)
        self.records.pop(3)
        del self.disk[1]
        self.assertEqual(self.resolve(b'root/.Spotlight-V100')[0], IO)

    def test_hash_order_and_unknown_keys(self):
        # Hash ordering, not lexical name or packed length ordering.
        self.records.insert(3, (drec(256, b'.fseventsd', 0x9cbe140b),
                                struct.pack('<QQH', 300, 0, 8)))
        self.assertEqual(self.resolve(b'root/.Spotlight-V100')[0], OK)
        self.assertEqual(self.resolve(b'root/.fseventsd')[0], OK)
        self.records.insert(3, (key(256, 7, b'a'), b'x'))
        self.records.insert(4, (key(256, 7, b'b'), b'x'))
        # Same unknown record type cannot safely be ordered by this resolver.
        self.assertEqual(self.resolve(b'root/.Spotlight-V100')[0], UNSUPPORTED)


if __name__ == '__main__':
    unittest.main()