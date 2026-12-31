#!/usr/bin/env python3
"""Focused runner classification and retained-diagnostics checks."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent


class HostRunnerTest(unittest.TestCase):
    def test_invalid_fixtures_and_helper_failure(self):
        with tempfile.TemporaryDirectory(dir=HERE) as directory:
            tmp = Path(directory)
            fifo = tmp / "fifo"
            os.mkfifo(fifo)
            env = os.environ.copy()
            env.pop("APFS_KYUAFILE", None)
            for fixture in ("", "relative", str(tmp), str(fifo), str(tmp / "missing")):
                env["APFS_TEST_IMAGE"] = fixture
                proc = subprocess.run(["sh", str(HERE / "run_host_tests.sh")],
                                      env=env, text=True, capture_output=True, timeout=30)
                self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
                self.assertIn("SKIP:", proc.stdout)
                self.assertIn("fixture", proc.stdout)

            env.update(APFS_TEST_IMAGE="", DRIVER_C=str(tmp / "missing-driver"))
            proc = subprocess.run(["sh", str(HERE / "run_host_tests.sh")],
                                  env=env, text=True, capture_output=True, timeout=30)
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("FAIL: run_t_", proc.stdout)

    def test_synthetic_fixture_invocation_and_hash(self):
        with tempfile.TemporaryDirectory(dir=HERE) as directory:
            tmp = Path(directory)
            uname = tmp / "uname"
            uname.write_text('#!/bin/sh\nprintf "NetBSD\\n"\n')
            uname.chmod(0o755)
            compiler = tmp / "compiler"
            compiler.write_text('''#!/bin/sh
case "$*" in
  *t_spaceman.c*)
    while [ "$1" != -o ]; do shift; done
    shift
    printf '%s\\n' '#!/bin/sh' 'test "$1" = --fixture || exit 1' 'printf x >> "$2"' > "$1"
    chmod +x "$1" ;;
  *) exec cc "$@" ;;
esac
''')
            compiler.chmod(0o755)
            fixture = tmp / "fixture"
            fixture.write_bytes(b"not an APFS image")
            env = os.environ.copy()
            env.update(PATH=str(tmp) + os.pathsep + env["PATH"], CC=str(compiler),
                       APFS_TEST_IMAGE=str(fixture))
            env.pop("APFS_KYUAFILE", None)
            proc = subprocess.run(["sh", str(HERE / "run_host_tests.sh")],
                                  env=env, text=True, capture_output=True, timeout=30)
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("PASS: synthetic spaceman tests", proc.stdout)
            self.assertIn("FAIL: synthetic fixture SHA-256 changed", proc.stdout)

    def test_kyua_results(self):
        with tempfile.TemporaryDirectory(dir=HERE) as directory:
            tmp = Path(directory)
            kyua = tmp / "kyua"
            kyua.write_text('''#!/bin/sh
if [ "$1" = test ]; then
    exit "$FAKE_TEST_STATUS"
fi
if [ "$2" = --verbose ]; then
    printf 'fixture copy diagnostic\\n'
else
    printf '%s\\n' "$FAKE_SUMMARY"
fi
''')
            kyua.chmod(0o755)
            fixture = tmp / "fixture"
            fixture.touch()
            kyuafile = tmp / "Kyuafile"
            kyuafile.touch()
            env = os.environ.copy()
            env.update(PATH=str(tmp) + os.pathsep + env["PATH"],
                       APFS_TEST_IMAGE=str(fixture), APFS_KYUAFILE=str(kyuafile),
                       APFS_RESULTS_DIR=str(tmp))
            for status, summary, expected, result in (
                ("0", "1 total, 0 skipped, 0 expected failures, 0 broken, 0 failed", 2, "PASS: rump ATF"),
                ("0", "1 total, 1 skipped, 0 expected failures, 0 broken, 0 failed", 2, "SKIP: rump ATF"),
                ("0", "garbage", 2, "SKIP: rump ATF"),
                ("1", "", 1, "FAIL: rump ATF"),
            ):
                env.update(FAKE_TEST_STATUS=status, FAKE_SUMMARY=summary)
                proc = subprocess.run(["sh", str(HERE / "run_host_tests.sh")],
                                      env=env, text=True, capture_output=True)
                self.assertEqual(proc.returncode, expected, proc.stdout + proc.stderr)
                self.assertIn(result, proc.stdout)
                if status == "1":
                    self.assertIn("fixture copy diagnostic", proc.stdout)
                    self.assertTrue(any(tmp.glob("apfs-kyua.*/verbose-report")))

            env["APFS_RESULTS_DIR"] = str(tmp / "missing")
            proc = subprocess.run(["sh", str(HERE / "run_host_tests.sh")],
                                  env=env, text=True, capture_output=True, timeout=30)
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("FAIL: cannot create kyua artifacts", proc.stdout)
            self.assertIn("SUMMARY:", proc.stdout)


if __name__ == "__main__":
    unittest.main()