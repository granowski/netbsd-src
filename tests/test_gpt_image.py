#!/usr/bin/env python3
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import gpt_image


class GptImageTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=ROOT / "tests")
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "disk.img"
        self.definition = "BOOT:1M:2M APFS:3M:4M"
        self.parts = gpt_image.parse_partitions(self.definition, 16 * 1024 * 1024 // 512)

    def create(self):
        gpt_image.create("16M", str(self.path), self.definition)

    def test_shell_interface_and_external_verifier(self):
        subprocess.run(["sh", "-c", '. ./tools/diskimage_utils.sh; gpt_utility "$@"',
                        "test", "16M", str(self.path), self.definition], cwd=ROOT, check=True)
        gpt_image.validate(self.path, 32768, self.parts)
        result = subprocess.run(["sgdisk", "--verify", str(self.path)],
                                check=True, capture_output=True, text=True)
        self.assertIn("No problems found", result.stdout)

    def test_each_header_and_table_corruption_rejected(self):
        self.create()
        for offset in (512, 2 * 512, (32768 - 33) * 512, (32768 - 1) * 512):
            with self.subTest(offset=offset):
                with self.path.open("r+b") as image:
                    image.seek(offset)
                    original = image.read(1)
                    image.seek(offset)
                    self.assertEqual(image.write(bytes([original[0] ^ 1])), 1)
                with self.assertRaises(ValueError):
                    gpt_image.validate(self.path, 32768, self.parts)
                with self.path.open("r+b") as image:
                    image.seek(offset)
                    self.assertEqual(image.write(original), 1)

    def test_invalid_requests_leave_no_output(self):
        for size, definition in [("0", self.definition), ("16M", ""),
                                 ("16M", "BOOT:512:1M"),
                                 ("16M", "APFS:15M:1M"),
                                 ("16M", "BOOT:1M:4M APFS:4M:2M"),
                                 ("16M", "APFS:1M:513"),
                                 ("16M", "OTHER:1M:1M")]:
            with self.subTest(size=size, definition=definition):
                with self.assertRaises(ValueError):
                    gpt_image.create(size, str(self.path), definition)
                self.assertFalse(self.path.exists())
        self.assertEqual(list(Path(self.tmp.name).iterdir()), [])

    def test_exact_usable_bounds(self):
        parts = gpt_image.parse_partitions("APFS:17408:16742912", 32768)
        self.assertEqual(parts, [("APFS", 34, 32734)])
        gpt_image.create("16M", str(self.path), "APFS:17408:16742912")
        gpt_image.validate(self.path, 32768, parts)

    def test_existing_output_and_symlink_are_untouched(self):
        self.path.write_bytes(b"original")
        with self.assertRaises(FileExistsError):
            self.create()
        self.assertEqual(self.path.read_bytes(), b"original")
        link = self.path.parent / "link"
        link.symlink_to(self.path)
        with self.assertRaises(FileExistsError):
            gpt_image.create("16M", str(link), self.definition)
        self.assertEqual(self.path.read_bytes(), b"original")
        self.assertEqual(set(p.name for p in self.path.parent.iterdir()), {"disk.img", "link"})

    def test_tool_or_validation_failure_cleans_up(self):
        for target in ("gpt_image.subprocess.run", "gpt_image.validate"):
            with self.subTest(target=target):
                with mock.patch(target, side_effect=OSError("injected failure")):
                    with self.assertRaises(OSError):
                        self.create()
                self.assertEqual(list(self.path.parent.iterdir()), [])


if __name__ == "__main__":
    unittest.main()