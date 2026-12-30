#!/usr/bin/env python3
"""Exercise the real newfs_apfs source on disposable Linux regular files.

Run with: python3 tests/test_newfs_apfs_linux.py
The compatibility headers support regular files only, not NetBSD disk ioctls.
"""

import ctypes
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
AUDIT = ROOT / "sys/fs/apfs/tools/apfs_audit.py"


class FormatterTest(unittest.TestCase):
    def test_fresh_image_accounting(self):
        with tempfile.TemporaryDirectory(dir=ROOT / "tests") as temporary:
            tmp = Path(temporary)
            headers = tmp / "sys"
            headers.mkdir()
            (headers / "disk.h").write_text("""
#include <stdint.h>
struct dkwedge_info { char dkw_parent[128]; int64_t dkw_offset; };
#define DIOCGMEDIASIZE 0x7fff0001
#define DIOCGWEDGEINFO 0x7fff0002
""")
            (headers / "endian.h").write_text("#include <endian.h>\n")
            (headers / "uuid.h").write_text("""
#include <stdint.h>
struct uuid {
    uint32_t time_low;
    uint16_t time_mid, time_hi_and_version;
    uint8_t clock_seq_hi_and_reserved, clock_seq_low, node[6];
};
int uuidgen(struct uuid *, int);
const char *getprogname(void);
""")
            shim = tmp / "uuid.c"
            shim.write_text("""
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
""")
            binary = tmp / "newfs_apfs"
            subprocess.run([os.environ.get("CC", "cc"), "-D_GNU_SOURCE",
                            "-D__dead=__attribute__((__noreturn__))", "-I", str(tmp),
                            str(ROOT / "sbin/newfs_apfs/newfs_apfs.c"),
                            str(shim), "-o", str(binary)], check=True)
            probe_library = tmp / "probe.so"
            subprocess.run([os.environ.get("CC", "cc"), "-std=c99", "-shared", "-fPIC",
                            str(ROOT / "sys/lib/libsa/apfs_probe.c"),
                            "-o", str(probe_library)], check=True)
            probe = ctypes.CDLL(str(probe_library)).apfs_probe
            probe.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint64,
                              ctypes.c_void_p]
            probe.restype = ctypes.c_int
            for case_sensitive in (False, True):
                with self.subTest(case_sensitive=case_sensitive):
                    image = tmp / "image"
                    with image.open("wb") as stream:
                        stream.truncate(64 * 1024 * 1024)
                    if case_sensitive:
                        subprocess.run([str(binary), "-s", "-v", "AuditTest",
                                        str(image)], check=True)
                    else:
                        env = os.environ.copy()
                        env["APFS_NEWFS"] = str(binary)
                        subprocess.run(["sh", "-c", '. ./tools/diskimage_utils.sh; '
                                        'newfs_apfs "$1" "$1"', "test", str(image)],
                                       cwd=ROOT, env=env, check=True)
                    with image.open("rb") as stream:
                        stream.seek(2 * 512 + 32)
                        start, end = struct.unpack("<QQ", stream.read(16))
                        stream.seek(start * 512)
                        superblock = stream.read(4096)
                    self.assertEqual(len(superblock), 4096)
                    buf = ctypes.create_string_buffer(superblock)
                    info = (ctypes.c_uint64 * 8)()
                    self.assertEqual(probe(buf, len(superblock),
                                           (end - start + 1) * 512, info), 0)
                    result = subprocess.run(["python3", str(AUDIT), str(image)],
                                            capture_output=True, text=True)
                    print(result.stdout, end="", flush=True)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    for problem in ("LEAK", "DANGLING", "FREED-USED", "DOUBLE-FREE"):
                        self.assertRegex(result.stdout, rf"(?m)^{problem}\s+0 block\(s\) in 0 range\(s\)$")
                    self.assertNotIn("ORPHAN-EPH", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()