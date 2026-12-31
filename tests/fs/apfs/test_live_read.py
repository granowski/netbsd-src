import hashlib
import io
import json
import os
import stat
import sys
import tempfile
import unittest
from contextlib import redirect_stdout, redirect_stderr
from types import SimpleNamespace
from unittest import mock

import live_read as live


class LiveReadTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = self.tmp.name
        self.fixture = os.path.join(self.root, 'fixture')
        os.mkdir(self.fixture)
        self.sub = os.path.join(self.fixture, 'sub')
        os.mkdir(self.sub)
        self.file = os.path.join(self.sub, 'sentinel')
        with open(self.file, 'wb') as stream:
            stream.write(b'unchanged')
        st = os.stat(self.file)
        sst = os.stat(self.sub)
        self.entry = dict(path='sentinel', type='file', mode=stat.S_IMODE(st.st_mode),
                          uid=st.st_uid, gid=st.st_gid, size=st.st_size,
                          sha256=hashlib.sha256(b'unchanged').hexdigest())
        self.document = {'version': 3, 'subtree': 'sub',
                         'root': dict(mode=stat.S_IMODE(sst.st_mode), uid=sst.st_uid, gid=sst.st_gid),
                         'children': ['sentinel'], 'entries': [self.entry]}
        self.entries = live.mounts('/dev/dk1 on /mnt/apfs type apfs (local, read-only)\n')

    def test_mount_refusals(self):
        live.validate_mount(self.entries, '/mnt/apfs', '/dev/dk1', '/outside/manifest', '/outside/results')
        for text, device, manifest, results in [
            ('/dev/dk2 on /mnt/apfs type apfs (read-only)', '/dev/dk1', '/a', '/b'),
            ('/dev/dk1 on /mnt/apfs type ffs (read-only)', '/dev/dk1', '/a', '/b'),
            ('/dev/dk1 on /mnt/apfs type apfs (local)', '/dev/dk1', '/a', '/b'),
            ('/dev/dk1 on /mnt/apfs type apfs (read-only)', '/dev/dk1', '/mnt/apfs/a', '/b'),
            ('/dev/dk1 on /mnt/apfs type apfs (read-only)', '/dev/dk1', '/a', '/mnt/apfs/b'),
            ('/dev/dk1 on /mnt/apfs type apfs (read-only)\n/dev/dk2 on /mnt/apfs/sub type ffs (local)', '/dev/dk1', '/a', '/b'),
        ]:
            with self.subTest(text=text, manifest=manifest, results=results):
                with self.assertRaises(live.Refusal):
                    live.validate_mount(live.mounts(text), '/mnt/apfs', device, manifest, results)
        with self.assertRaises(live.Refusal):
            live.mounts('ambiguous mount name with spaces')

    def test_verify_and_mismatch(self):
        self.assertEqual(live.verify(self.fixture, self.document), 1)
        self.entry['sha256'] = '0' * 64
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, self.document)

    def test_unsafe_paths(self):
        for path in ('../outside', '/absolute', 'x/../sentinel', 'x//y'):
            self.entry['path'] = path
            with self.subTest(path=path), self.assertRaises(live.Refusal):
                live.verify(self.fixture, self.document)
        os.symlink(self.file, os.path.join(self.sub, 'link'))
        self.entry['path'] = 'link'
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, self.document)

    def test_missing_and_empty(self):
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, dict(self.document, children=[], entries=[]))
        self.entry['path'] = 'missing'
        with self.assertRaises(OSError):
            live.verify(self.fixture, self.document)

    def test_runner_with_mock_mount_and_device(self):
        device = os.path.join(self.root, 'device')
        manifest = os.path.join(self.root, 'manifest')
        results = os.path.join(self.root, 'results')
        os.mkdir(results)
        with open(device, 'w') as stream:
            stream.write('not a device')
        with open(manifest, 'w') as stream:
            json.dump(self.document, stream)
        real_stat = os.stat

        def fake_stat(path, *args, **kwargs):
            value = real_stat(path, *args, **kwargs)
            if path == device:
                return SimpleNamespace(st_mode=stat.S_IFBLK, st_dev=value.st_dev)
            if path == self.fixture:
                return SimpleNamespace(st_mode=value.st_mode, st_dev=value.st_dev + 1)
            return value

        mount_output = '{} on {} type apfs (read-only)\n'.format(device, self.fixture)
        argv = ['runner', '--mount', self.fixture, '--device', device,
                '--manifest', manifest, '--results', results]
        with mock.patch.object(sys, 'argv', argv), \
             mock.patch.object(live.os, 'uname', return_value=SimpleNamespace(sysname='NetBSD')), \
             mock.patch.object(live.os, 'stat', side_effect=fake_stat), \
             mock.patch.object(live.subprocess, 'run', return_value=SimpleNamespace(stdout=mount_output)), \
             redirect_stdout(io.StringIO()) as output:
            self.assertEqual(live.main(), 2)
        self.assertIn('PASS: verified 1 fixture entries', output.getvalue())
        self.assertEqual(len(os.listdir(results)), 1)
        with open(self.file, 'rb') as stream:
            self.assertEqual(stream.read(), b'unchanged')

    def test_complete_tree_and_symlink_directory(self):
        os.mkdir(os.path.join(self.sub, 'dir'))
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, self.document)
        os.rmdir(os.path.join(self.sub, 'dir'))
        os.symlink(self.root, os.path.join(self.sub, 'dir'))
        self.document['children'] = ['dir', 'sentinel']
        self.entry['path'] = 'dir/file'
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, self.document)

    def test_generator(self):
        destination = os.path.join(self.root, 'manifest')
        real_stat = os.stat
        def fake_stat(path, *args, **kwargs):
            value = real_stat(path, *args, **kwargs)
            if path == self.root:
                return SimpleNamespace(st_dev=value.st_dev + 1)
            return value
        table = self.darwin_table()
        with mock.patch.object(live.os, 'stat', side_effect=fake_stat):
            live.generate(self.fixture, 'sub', destination, table)
        with open(destination) as stream:
            document = json.load(stream)
        self.assertEqual(document['version'], 3)
        self.assertEqual(document['subtree'], 'sub')
        self.assertEqual(live.verify(self.fixture, document), 1)
        with mock.patch.object(live.os, 'stat', side_effect=fake_stat), self.assertRaises(FileExistsError):
            live.generate(self.fixture, 'sub', destination, table)

    def darwin_table(self, opts='apfs, local, read-only, journaled, nobrowse', extra=''):
        return '/dev/disk4s1 on {} ({})\n{}'.format(self.fixture, opts, extra)

    def run_generate(self, argv_extra, table, sysname='Darwin'):
        destination = os.path.join(self.root, 'generated.json')
        real_stat = os.stat
        def fake_stat(path, *args, **kwargs):
            value = real_stat(path, *args, **kwargs)
            if path == self.root:
                return SimpleNamespace(st_dev=value.st_dev + 1)
            return value
        argv = ['runner', '--manifest', destination] + argv_extra
        out = io.StringIO()
        run_mock = mock.Mock(return_value=SimpleNamespace(stdout=table))
        with mock.patch.object(sys, 'argv', argv), \
             mock.patch.object(live.os, 'uname', return_value=SimpleNamespace(sysname=sysname)), \
             mock.patch.object(live.os, 'stat', side_effect=fake_stat), \
             mock.patch.object(live.subprocess, 'run', run_mock), \
             redirect_stdout(out), redirect_stderr(out):
            status = live.main()
        return status, out.getvalue(), destination

    def test_main_generate_success(self):
        # volatile volume-root entries must not affect a scoped manifest
        os.mkdir(os.path.join(self.fixture, '.fseventsd'), 0o700)
        status, output, destination = self.run_generate(
            ['--generate', self.fixture, '--subtree', 'sub'], self.darwin_table())
        self.assertEqual(status, 0, output)
        self.assertIn('PASS: generated external manifest', output)
        with open(destination) as stream:
            document = json.load(stream)
        self.assertEqual(document['subtree'], 'sub')
        os.rmdir(os.path.join(self.fixture, '.fseventsd'))
        os.mkdir(os.path.join(self.fixture, '.Spotlight-V100'))
        self.assertEqual(live.verify(self.fixture, document), 1)
        with open(os.path.join(self.sub, 'extra'), 'w') as stream:
            stream.write('x')
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, document)

    def test_main_generate_refusals(self):
        good = ['--generate', self.fixture, '--subtree', 'sub']
        cases = [
            ('non-darwin', good, self.darwin_table(), 'NetBSD'),
            ('mount-mixed', good + ['--mount', self.fixture], self.darwin_table(), 'Darwin'),
            ('device-mixed', good + ['--device', '/dev/x'], self.darwin_table(), 'Darwin'),
            ('results-mixed', good + ['--results', self.root], self.darwin_table(), 'Darwin'),
            ('no-subtree', ['--generate', self.fixture], self.darwin_table(), 'Darwin'),
            ('writable', good, self.darwin_table('apfs, local, journaled'), 'Darwin'),
            ('noowners', good, self.darwin_table('apfs, local, read-only, noowners'), 'Darwin'),
            ('not-apfs', good, self.darwin_table('hfs, local, read-only'), 'Darwin'),
            ('not-mounted', good, '/dev/disk1s1 on /other (apfs, local, read-only)\n', 'Darwin'),
            ('empty-table', good, '', 'Darwin'),
            ('garbled-table', good, 'garbage line\n', 'Darwin'),
            ('nested', good, self.darwin_table(extra='/dev/disk5s1 on {}/sub (apfs, read-only)\n'.format(self.fixture)), 'Darwin'),
            ('volatile-subtree', ['--generate', self.fixture, '--subtree', '.fseventsd'], self.darwin_table(), 'Darwin'),
            ('escape-subtree', ['--generate', self.fixture, '--subtree', '../fixture'], self.darwin_table(), 'Darwin'),
            ('absolute-subtree', ['--generate', self.fixture, '--subtree', '/sub'], self.darwin_table(), 'Darwin'),
            ('missing-subtree', ['--generate', self.fixture, '--subtree', 'nope'], self.darwin_table(), 'Darwin'),
        ]
        for name, argv, table, sysname in cases:
            with self.subTest(case=name):
                status, output, destination = self.run_generate(argv, table, sysname)
                self.assertEqual(status, 1, output)
                self.assertIn('FAIL:', output)
                self.assertFalse(os.path.exists(destination))
        link = os.path.join(self.root, 'link')
        os.symlink(self.fixture, link)
        status, output, destination = self.run_generate(
            ['--generate', link, '--subtree', 'sub'], self.darwin_table(), 'Darwin')
        self.assertEqual(status, 1, output)
        self.assertFalse(os.path.exists(destination))

    def test_verify_with_subtree_flag_refused(self):
        status, output, _ = self.run_generate(['--subtree', 'sub', '--mount', self.fixture,
                                               '--device', '/dev/x', '--results', self.root],
                                              '', 'NetBSD')
        self.assertEqual(status, 1, output)
        self.assertIn('FAIL:', output)

    def test_scoped_root_metadata_and_header(self):
        self.document['root']['mode'] ^= 0o1
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, self.document)
        self.document['root']['mode'] ^= 0o1
        for subtree in ('.fseventsd/x', '../fixture/sub', '', '/sub', 'sub//x', 5):
            with self.subTest(subtree=subtree), self.assertRaises(live.Refusal):
                live.verify(self.fixture, dict(self.document, subtree=subtree))
        with self.assertRaises(live.Refusal):
            live.verify(self.fixture, dict(self.document, version=2))

    def test_main_refusals(self):
        device = os.path.join(self.root, 'device')
        manifest = os.path.join(self.root, 'manifest')
        results = os.path.join(self.root, 'results')
        os.mkdir(results)
        with open(device, 'w') as stream:
            stream.write('device')
        with open(manifest, 'w') as stream:
            json.dump(self.document, stream)
        real_stat = os.stat
        def run(case):
            def fake_stat(path, *args, **kwargs):
                value = real_stat(path, *args, **kwargs)
                if path == device and case != 'block':
                    return SimpleNamespace(st_mode=stat.S_IFBLK, st_dev=value.st_dev)
                if path == self.fixture and case != 'shared-results':
                    return SimpleNamespace(st_mode=value.st_mode, st_dev=value.st_dev + 1)
                if path == manifest and case == 'shared-manifest':
                    return SimpleNamespace(st_mode=value.st_mode, st_dev=value.st_dev + 1)
                return value
            argv = ['runner', '--mount', self.fixture, '--device', device, '--manifest', manifest, '--results', results]
            if case.startswith('symlink-'):
                key = case.split('-')[1]
                link = os.path.join(self.root, 'link')
                target = {'mount': self.fixture, 'device': device, 'manifest': manifest, 'results': results}[key]
                os.symlink(target, link)
                self.addCleanup(lambda: os.path.lexists(link) and os.unlink(link))
                argv[argv.index('--' + key) + 1] = link
            output = io.StringIO()
            mount = '{} on {} type apfs (read-only)\n'.format(device, self.fixture)
            result = SimpleNamespace(stdout='' if case == 'empty' else mount)
            run_mock = mock.Mock(side_effect=live.subprocess.CalledProcessError(1, 'mount')) if case == 'mount-fail' else mock.Mock(return_value=result)
            with mock.patch.object(sys, 'argv', argv), mock.patch.object(live.os, 'uname', return_value=SimpleNamespace(sysname='Linux' if case == 'platform' else 'NetBSD')), mock.patch.object(live.os, 'stat', side_effect=fake_stat), mock.patch.object(live.subprocess, 'run', run_mock), redirect_stdout(output), redirect_stderr(output):
                status = live.main()
            if case.startswith('symlink-'):
                os.unlink(link)
            return status, output.getvalue()
        for case in ('platform', 'block', 'shared-results', 'shared-manifest', 'empty', 'mount-fail', 'symlink-mount', 'symlink-device', 'symlink-manifest', 'symlink-results', 'mismatch'):
            with self.subTest(case=case):
                if case == 'mismatch':
                    self.entry['sha256'] = '0' * 64
                    with open(manifest, 'w') as stream:
                        json.dump(self.document, stream)
                before = set(os.listdir(results))
                status, output = run(case)
                self.assertEqual(status, 2 if case == 'platform' else 1)
                self.assertIn('SKIP:' if case == 'platform' else 'FAIL:', output)
                new = set(os.listdir(results)) - before
                if case in ('block', 'shared-manifest', 'empty', 'mount-fail', 'symlink-device', 'symlink-manifest', 'mismatch'):
                    self.assertEqual(len(new), 1)
                    with open(os.path.join(results, new.pop())) as stream:
                        self.assertIn('FAIL:', stream.read())
                else:
                    self.assertFalse(new)


if __name__ == '__main__':
    unittest.main()