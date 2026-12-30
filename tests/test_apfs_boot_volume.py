#!/usr/bin/env python3
"""Host tests for standalone volume bootstrap."""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

from test_apfs_boot_omap import node, seal, READ
from test_apfs_boot_probe import image

ROOT = Path(__file__).resolve().parents[1]
SIZE = 4096
OK, NOT_FOUND, ARGUMENT, IO, CORRUPT, UNSUPPORTED = range(6)


class Info(ctypes.Structure):
    _fields_ = [(name, ctypes.c_uint64) for name in
                ('blocks', 'xid', 'volume_oid', 'volume_block', 'omap_root',
                 'root_oid', 'root_block')] + [('block_size', ctypes.c_uint32)]


def fixture():
    nx = image()
    struct.pack_into('<Q', nx, 16, 5)
    struct.pack_into('<Q', nx, 160, 10)
    struct.pack_into('<IQ', nx, 180, 1, 50)
    seal(nx)
    blocks = {}
    for addr, root in ((10, 11), (13, 14)):
        b = bytearray(SIZE)
        struct.pack_into('<QQII', b, 8, addr, 4, 0x4000000b, 0)
        struct.pack_into('<I', b, 40, 0x40000002)
        struct.pack_into('<Q', b, 48, root)
        seal(b)
        blocks[addr] = b
    blocks[11] = node(11, 0, [((50, 3), (0, SIZE, 12))], True)
    struct.pack_into('<Q', blocks[11], 16, 4)
    seal(blocks[11])
    b = bytearray(SIZE)
    struct.pack_into('<QQII', b, 8, 50, 3, 13, 0)
    struct.pack_into('<II', b, 32, 0x42535041, 0)
    struct.pack_into('<I', b, 116, 2)
    struct.pack_into('<QQ', b, 128, 13, 60)
    struct.pack_into('<Q', b, 264, 1)
    seal(b)
    blocks[12] = b
    blocks[14] = node(14, 0, [((60, 2), (0, SIZE, 15))], True)
    struct.pack_into('<Q', blocks[14], 16, 4)
    seal(blocks[14])
    b = bytearray(SIZE)
    struct.pack_into('<QQII', b, 8, 60, 2, 2, 14)
    seal(b)
    blocks[15] = b
    return nx, blocks


class VolumeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / 'tests')
        lib = Path(cls.temp.name) / 'volume.so'
        src = ROOT / 'sys/lib/libsa'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c99', '-Wall',
                        '-Wextra', '-Werror', '-shared', '-fPIC',
                        *(str(src / f) for f in ('apfs_boot_volume.c',
                          'apfs_boot_omap.c', 'apfs_probe.c')),
                        '-o', str(lib)], check=True)
        cls.lib = ctypes.CDLL(str(lib))
        cls.open = cls.lib.apfs_boot_volume_open
        cls.open.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint64,
                             ctypes.c_uint, READ, ctypes.c_void_p, ctypes.c_void_p,
                             ctypes.POINTER(Info)]
        cls.open.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_open(self, nx, blocks, fail=None):
        @READ
        def read(_ctx, addr, dst, size):
            if addr == fail or addr not in blocks or size != SIZE:
                return -1
            ctypes.memmove(dst, bytes(blocks[addr]), size)
            return 0
        n = ctypes.create_string_buffer(b'x' + bytes(nx))
        scratch = ctypes.create_string_buffer(SIZE + 1)
        out = Info(91, 92, 93, 94, 95, 96, 97, 98)
        before = bytes(out)
        status = self.open(ctypes.byref(n, 1), SIZE, 100 * SIZE, 0, read,
                           None, ctypes.byref(scratch, 1), ctypes.byref(out))
        if status != OK:
            self.assertEqual(bytes(out), before)
        return status, out

    def test_valid(self):
        status, out = self.run_open(*fixture())
        self.assertEqual(status, OK)
        self.assertEqual((out.xid, out.volume_oid, out.volume_block,
                          out.omap_root, out.root_oid, out.root_block),
                         (5, 50, 12, 14, 60, 15))

    def test_io_and_checksum(self):
        for addr in (10, 11, 12, 13, 14, 15):
            with self.subTest(addr=addr):
                nx, blocks = fixture()
                self.assertEqual(self.run_open(nx, blocks, addr)[0], IO)
                blocks[addr][-1] ^= 1
                self.assertEqual(self.run_open(nx, blocks)[0], CORRUPT)

    def test_corruption_and_unsupported(self):
        for addr, offset, fmt, value, expected in (
                (10, 8, 'Q', 9, CORRUPT), (10, 16, 'Q', 6, CORRUPT),
                (10, 48, 'Q', 100, CORRUPT), (13, 24, 'I', 11, CORRUPT),
                (11, 16, 'Q', 6, CORRUPT), (14, 16, 'Q', 0, CORRUPT),
                (12, 16, 'Q', 4, CORRUPT), (15, 16, 'Q', 6, CORRUPT),
                (12, 264, 'Q', 0, UNSUPPORTED),
                (12, 264, 'Q', 9, UNSUPPORTED),
                (12, 56, 'Q', 32, UNSUPPORTED),
                (12, 116, 'I', 0x40000002, UNSUPPORTED),
                (13, 40, 'I', 2, UNSUPPORTED)):
            with self.subTest(addr=addr, offset=offset):
                nx, blocks = fixture()
                struct.pack_into('<' + fmt, blocks[addr], offset, value)
                seal(blocks[addr])
                self.assertEqual(self.run_open(nx, blocks)[0], expected)

    def test_missing_and_bounds(self):
        nx, blocks = fixture()
        blocks[11] = node(11, 0, [((50, 3), (1, 0, 0))], True)
        struct.pack_into('<Q', blocks[11], 16, 4)
        seal(blocks[11])
        self.assertEqual(self.run_open(nx, blocks)[0], NOT_FOUND)
        nx, blocks = fixture()
        struct.pack_into('<Q', nx, 184, 0)
        seal(nx)
        self.assertEqual(self.run_open(nx, blocks)[0], NOT_FOUND)
        nx, blocks = fixture()
        blocks[14] = node(14, 0, [((60, 2), (0, SIZE, 100))], True)
        self.assertEqual(self.run_open(nx, blocks)[0], CORRUPT)

    @unittest.skipUnless(os.uname().sysname == 'Linux', 'Linux formatter shim')
    def test_formatter_image(self):
        with tempfile.TemporaryDirectory(dir=ROOT / 'tests') as directory:
            tmp = Path(directory)
            (tmp / 'sys').mkdir()
            (tmp / 'sys/disk.h').write_text('''
#include <stdint.h>
struct dkwedge_info { char dkw_parent[128]; int64_t dkw_offset; };
#define DIOCGMEDIASIZE 0x7fff0001
#define DIOCGWEDGEINFO 0x7fff0002
''')
            (tmp / 'sys/endian.h').write_text('#include <endian.h>\n')
            (tmp / 'sys/uuid.h').write_text('''
#include <stdint.h>
struct uuid { uint32_t time_low; uint16_t time_mid, time_hi_and_version;
    uint8_t clock_seq_hi_and_reserved, clock_seq_low, node[6]; };
int uuidgen(struct uuid *, int);
const char *getprogname(void);
''')
            shim = tmp / 'uuid.c'
            shim.write_text('''
#include <sys/uuid.h>
#include <errno.h>
#include <unistd.h>
const char *getprogname(void) { return program_invocation_short_name; }
int uuidgen(struct uuid *ids, int count) {
    for (int i = 0; i < count; i++) {
        if (getentropy(&ids[i], sizeof(ids[i])) == -1) return -1;
        ids[i].time_hi_and_version = (ids[i].time_hi_and_version & 0x0fff) | 0x4000;
        ids[i].clock_seq_hi_and_reserved = (ids[i].clock_seq_hi_and_reserved & 0x3f) | 0x80;
    }
    return 0;
}
''')
            binary = tmp / 'newfs_apfs'
            subprocess.run([os.environ.get('CC', 'cc'), '-D_GNU_SOURCE',
                            '-D__dead=__attribute__((__noreturn__))', '-I', str(tmp),
                            str(ROOT / 'sbin/newfs_apfs/newfs_apfs.c'),
                            str(shim), '-o', str(binary)], check=True)
            disk = tmp / 'image'
            with disk.open('wb') as stream:
                stream.truncate(64 * 1024 * 1024)
            subprocess.run([str(binary), '-s', '-v', 'BootTest', str(disk)],
                           check=True, stdout=subprocess.DEVNULL)
            with disk.open('rb') as stream:
                stream.seek(2 * 512 + 32)
                start, end = struct.unpack('<QQ', stream.read(16))
                stream.seek(start * 512)
                nx = stream.read(SIZE)

                @READ
                def read(_ctx, addr, dst, size):
                    stream.seek(start * 512 + addr * SIZE)
                    data = stream.read(size)
                    if len(data) != size:
                        return -1
                    ctypes.memmove(dst, data, size)
                    return 0

                buf = ctypes.create_string_buffer(nx)
                scratch = ctypes.create_string_buffer(SIZE)
                out = Info()
                status = self.open(buf, SIZE, (end - start + 1) * 512, 0,
                                   read, None, scratch, ctypes.byref(out))
                self.assertEqual(status, OK)
                self.assertGreater(out.root_block, 0)


if __name__ == '__main__':
    unittest.main()