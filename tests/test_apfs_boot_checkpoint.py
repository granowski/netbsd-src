#!/usr/bin/env python3
"""Host-side tests for the standalone checkpoint selector."""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from test_apfs_boot_probe import image, seal

ROOT = Path(__file__).resolve().parents[1]
SIZE = 4096
READ = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_uint64,
                        ctypes.c_void_p, ctypes.c_size_t)


class Info(ctypes.Structure):
    _fields_ = [("block", ctypes.c_uint64), ("xid", ctypes.c_uint64)]


def container():
    base = image()
    struct.pack_into("<IIQQ", base, 104, 8, 8, 1, 20)
    seal(base)
    return [base] + [bytearray(SIZE) for _ in range(99)]


def checkpoint(blocks, slot, xid, data):
    nx = bytearray(blocks[0])
    struct.pack_into("<Q", nx, 16, xid)
    struct.pack_into("<II", nx, 136, slot, 2)
    struct.pack_into("<Q", nx, 152, 100 + xid)
    seal(nx)
    mp = bytearray(SIZE)
    struct.pack_into("<QQII", mp, 8, 1 + slot, xid, 0x4000000c, 0)
    struct.pack_into("<II", mp, 32, 1, 1)
    struct.pack_into("<IIIIQQQ", mp, 40, 0x80000005, 0, SIZE, 0,
                     0, 100 + xid, data)
    seal(mp)
    obj = bytearray(SIZE)
    struct.pack_into("<QQII", obj, 8, 100 + xid, xid, 0x80000005, 0)
    seal(obj)
    blocks[1 + slot] = mp
    blocks[1 + (slot + 1) % 8] = nx
    blocks[data] = obj


class CheckpointTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / "tests")
        lib = Path(cls.temp.name) / "checkpoint.so"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c99", "-Wall",
                        "-Wextra", "-Werror", "-shared", "-fPIC",
                        str(ROOT / "sys/lib/libsa/apfs_probe.c"),
                        str(ROOT / "sys/lib/libsa/apfs_checkpoint.c"),
                        "-o", str(lib)], check=True)
        cls.lib = ctypes.CDLL(str(lib))
        cls.select = cls.lib.apfs_checkpoint_select
        cls.select.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint64,
                               READ, ctypes.c_void_p, ctypes.c_void_p,
                               ctypes.c_void_p, ctypes.c_size_t,
                               ctypes.POINTER(Info)]
        cls.select.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_select(self, blocks, fail=None, length=SIZE, work_size=SIZE):
        @READ
        def read(_ctx, block, dst, size):
            if block == fail or block >= len(blocks) or size != SIZE:
                return -1
            ctypes.memmove(dst, bytes(blocks[block]), size)
            return 0
        base = ctypes.create_string_buffer(bytes(blocks[0]))
        a = ctypes.create_string_buffer(SIZE)
        b = ctypes.create_string_buffer(SIZE)
        out = Info(999, 999)
        result = self.select(base, length, SIZE * len(blocks), read, None,
                             a, b, work_size, ctypes.byref(out))
        if result:
            self.assertEqual((out.block, out.xid), (999, 999))
        return result, out.block, out.xid

    def test_newest_and_wrap(self):
        blocks = container()
        checkpoint(blocks, 2, 4, 20)
        checkpoint(blocks, 7, 8, 21)
        self.assertEqual(self.run_select(blocks), (0, 1, 8))

    def test_corruption_falls_back(self):
        for target in (4, 5, 21):
            with self.subTest(target=target):
                blocks = container()
                checkpoint(blocks, 0, 4, 20)
                checkpoint(blocks, 3, 8, 21)
                blocks[target][-1] ^= 1
                self.assertEqual(self.run_select(blocks), (0, 2, 4))

    def test_bad_map_fields(self):
        for offset, fmt, value in ((32, "I", 0), (36, "I", 200),
                                   (48, "I", 8192), (72, "Q", 99),
                                   (64, "Q", 0)):
            with self.subTest(offset=offset):
                blocks = container()
                checkpoint(blocks, 0, 4, 20)
                struct.pack_into("<" + fmt, blocks[1], offset, value)
                seal(blocks[1])
                self.assertNotEqual(self.run_select(blocks)[0], 0)

    def test_failure_cases(self):
        blocks = container()
        checkpoint(blocks, 0, 4, 20)
        self.assertNotEqual(self.run_select(blocks, fail=20)[0], 0)
        self.assertNotEqual(self.run_select(blocks, fail=7)[0], 0)
        self.assertNotEqual(self.run_select(blocks, length=72)[0], 0)
        self.assertNotEqual(self.run_select(blocks, work_size=100)[0], 0)
        struct.pack_into("<I", blocks[0], 104, 0x80000008)
        seal(blocks[0])
        self.assertNotEqual(self.run_select(blocks)[0], 0)

    def test_unsupported_layout(self):
        blocks = container()
        checkpoint(blocks, 0, 4, 20)
        struct.pack_into("<I", blocks[2], 140, 3)
        seal(blocks[2])
        self.assertNotEqual(self.run_select(blocks)[0], 0)


if __name__ == "__main__":
    unittest.main()