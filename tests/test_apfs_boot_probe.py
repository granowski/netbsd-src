#!/usr/bin/env python3
"""Host-side tests for the standalone APFS superblock probe."""

import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OK, BAD_ARGUMENT, TRUNCATED, BAD_MAGIC, BAD_SIZE, BAD_CHECKSUM, BAD_OBJECT, BAD_GEOMETRY, UNSUPPORTED = range(9)
MOD = 0xffffffff


class Info(ctypes.Structure):
    _fields_ = [("block_size", ctypes.c_uint32),
                ("block_count", ctypes.c_uint64),
                ("features", ctypes.c_uint64),
                ("readonly", ctypes.c_uint64),
                ("incompatible", ctypes.c_uint64)]


def seal(block):
    words = struct.unpack_from("<%dI" % ((len(block) - 8) // 4), block, 8)
    s1 = sum(words) % MOD
    s2 = sum((len(words) - i) * word for i, word in enumerate(words)) % MOD
    c1 = MOD - (s1 + s2) % MOD
    c2 = MOD - (s1 + c1) % MOD
    struct.pack_into("<Q", block, 0, c1 | c2 << 32)


def image(size=4096):
    block = bytearray(size)
    struct.pack_into("<I", block, 24, 1)
    struct.pack_into("<IIQQQQ", block, 32, 0x4253584e, size, 100, 0, 0, 0)
    seal(block)
    return block


class ProbeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="test_apfs_boot_probe_", dir=ROOT / "tests")
        library = Path(cls.temp.name) / "probe.so"
        subprocess.run([os.environ.get("CC", "cc"), "-std=c99", "-Wall", "-Wextra",
                        "-Werror", "-fPIC", "-shared", str(ROOT / "sys/lib/libsa/apfs_probe.c"),
                        "-o", str(library)], check=True)
        cls.lib = ctypes.CDLL(str(library))
        cls.probe = cls.lib.apfs_probe
        cls.probe.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint64,
                              ctypes.POINTER(Info)]
        cls.probe.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def check_probe(self, block, expected, length=None, extent=None):
        # An offset buffer exercises platforms where unaligned loads are unsafe.
        buf = ctypes.create_string_buffer(b"x" + bytes(block))
        out = Info(123, 456, 789, 111, 222)
        before = bytes(out)
        result = self.probe(ctypes.byref(buf, 1), len(block) if length is None else length,
                            len(block) * 100 if extent is None else extent, ctypes.byref(out))
        self.assertEqual(result, expected)
        if expected != OK:
            self.assertEqual(bytes(out), before)
        self.assertEqual(buf.raw[1:1 + len(block)], bytes(block))
        return out

    def test_valid_sizes_and_features(self):
        for size in (4096, 8192, 16384, 32768, 65536):
            with self.subTest(size=size):
                block = image(size)
                struct.pack_into("<QQ", block, 48, 0x1234, 0x5678)
                seal(block)
                out = self.check_probe(block, OK)
                self.assertEqual((out.block_size, out.block_count, out.features, out.readonly),
                                 (size, 100, 0x1234, 0x5678))

    def test_truncation(self):
        block = image()
        for length in (0, 7, 31, 35, 39, 71, 72, 4095):
            with self.subTest(length=length):
                self.check_probe(block, TRUNCATED, length=length)

    def test_corruption(self):
        for offset, fmt, value, result in ((32, "I", 0, BAD_MAGIC),
                                            (36, "I", 0, BAD_SIZE),
                                            (36, "I", 6144, BAD_SIZE),
                                            (36, "I", 131072, BAD_SIZE),
                                            (24, "I", 2, BAD_OBJECT),
                                            (40, "Q", 0, BAD_GEOMETRY),
                                            (40, "Q", 2**64 - 1, BAD_GEOMETRY),
                                            (64, "Q", 1, UNSUPPORTED)):
            with self.subTest(offset=offset, value=value):
                block = image()
                struct.pack_into("<" + fmt, block, offset, value)
                seal(block)
                self.check_probe(block, result)
        block = image()
        block[-1] ^= 0x80
        self.check_probe(block, BAD_CHECKSUM)
        self.check_probe(image(), BAD_GEOMETRY, extent=409600 - 1)

    def test_checksum_large_words(self):
        block = image(65536)
        block[72:] = b"\xff" * (len(block) - 72)
        seal(block)
        self.check_probe(block, OK)

    def test_null_arguments(self):
        block = ctypes.create_string_buffer(bytes(image()))
        out = Info()
        self.assertEqual(self.probe(None, 0, 0, ctypes.byref(out)), BAD_ARGUMENT)
        self.assertEqual(self.probe(block, len(block), 409600, None), BAD_ARGUMENT)


if __name__ == "__main__":
    unittest.main()