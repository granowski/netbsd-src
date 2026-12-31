#!/usr/bin/env python3
"""Verify an externally prepared manifest on a read-only NetBSD APFS mount."""
import argparse
import hashlib
import json
import os
import re
import stat
import subprocess
import sys
import tempfile


class Refusal(Exception):
    pass


def safe_path(path):
    if not os.path.isabs(path) or os.path.normpath(path) != path or path == '/':
        raise Refusal('paths must be absolute, normalized, and not /: ' + path)
    current = ''
    for component in path.split('/')[1:]:
        current += '/' + component
        if stat.S_ISLNK(os.lstat(current).st_mode):
            raise Refusal('symlink in path: ' + current)
    return path


def inside(path, parent):
    return parent == '/' or path == parent or path.startswith(parent + '/')


def mounts(text):
    entries = []
    for line in text.splitlines():
        match = re.fullmatch(r'(\S+) on (\S+) type (\S+)(?: \((.*)\))?', line)
        if not match:
            raise Refusal('ambiguous mount output: ' + line)
        source, target, kind, opts = match.groups()
        entries.append((source, target, kind, set((opts or '').split(', '))))
    if not entries:
        raise Refusal('empty mount table')
    return entries


def validate_mount(entries, mount, device, manifest, results):
    found = [entry for entry in entries if entry[1] == mount]
    if len(found) != 1:
        raise Refusal('mount point missing or ambiguous')
    source, _, kind, opts = found[0]
    if source != device or kind != 'apfs' or 'read-only' not in opts:
        raise Refusal('device, APFS type, or read-only mount does not match')
    for src, target, _, _ in entries:
        if target != mount and inside(target, mount):
            raise Refusal('nested mount under fixture: ' + target)
        if src == device and (inside(manifest, target) or inside(results, target)):
            raise Refusal('manifest or results on tested device')
    if inside(manifest, mount) or inside(results, mount):
        raise Refusal('manifest and results must be outside tested mount')


VOLATILE_ROOT_NAMES = ('.fseventsd', '.Spotlight-V100', '.Trashes', '.TemporaryItems',
                       '.DocumentRevisions-V100', '.DS_Store', '.fseventsd.tmp')


def check_subtree(subtree):
    if not isinstance(subtree, str) or not subtree or subtree.startswith('/'):
        raise Refusal('subtree must be a non-empty relative path')
    parts = subtree.split('/')
    if any(part in ('', '.', '..') for part in parts):
        raise Refusal('unsafe subtree path: ' + subtree)
    if parts[0] in VOLATILE_ROOT_NAMES:
        raise Refusal('subtree names volatile volume metadata: ' + subtree)
    return subtree


def verify(mount, document):
    header = {'version', 'subtree', 'root', 'entries', 'children'}
    if not isinstance(document, dict) or set(document) != header or document['version'] != 3:
        raise Refusal('invalid manifest header')
    subtree = check_subtree(document['subtree'])
    mountdev = os.lstat(mount).st_dev
    base = safe_path(mount + '/' + subtree)
    base_stat = os.lstat(base)
    root = document['root']
    if not stat.S_ISDIR(base_stat.st_mode) or base_stat.st_dev != mountdev:
        raise Refusal('subtree is not a directory on the mount: ' + subtree)
    if not isinstance(root, dict) or set(root) != {'mode', 'uid', 'gid'} or any(
            type(root[k]) is not int or root[k] != value for k, value in
            (('mode', stat.S_IMODE(base_stat.st_mode)), ('uid', base_stat.st_uid), ('gid', base_stat.st_gid))):
        raise Refusal('subtree directory metadata mismatch')
    mount = base
    entries = document['entries']
    if not isinstance(entries, list) or not entries:
        raise Refusal('manifest must contain entries')
    seen = set()
    if not isinstance(document['children'], list) or not all(isinstance(child, str) for child in document['children']):
        raise Refusal('invalid subtree children')
    expected_paths = set(document['children'])
    if sorted(os.listdir(mount)) != document['children']:
        raise Refusal('subtree directory contents mismatch')
    files = 0
    for entry in entries:
        if not isinstance(entry, dict):
            raise Refusal('invalid manifest entry')
        path = entry.get('path')
        kind = entry.get('type')
        keys = {'path', 'type', 'mode', 'uid', 'gid'}
        if kind == 'file':
            keys |= {'size', 'sha256'}
        elif kind == 'directory':
            keys.add('children')
        else:
            raise Refusal('unsupported fixture type')
        if set(entry) != keys or not isinstance(path, str) or not path or path.startswith('/'):
            raise Refusal('invalid entry fields or path')
        if any(part in ('', '.', '..') for part in path.split('/')) or path in seen:
            raise Refusal('unsafe or duplicate fixture path: ' + path)
        seen.add(path)
        full = safe_path(mount + '/' + path)
        st = os.lstat(full)
        if st.st_dev != mountdev:
            raise Refusal('fixture crosses filesystem: ' + path)
        expected_type = stat.S_ISREG(st.st_mode) if kind == 'file' else stat.S_ISDIR(st.st_mode)
        if not expected_type or any(type(entry[k]) is not int or entry[k] != value for k, value in
                (('mode', stat.S_IMODE(st.st_mode)), ('uid', st.st_uid), ('gid', st.st_gid))):
            raise Refusal('type or metadata mismatch: ' + path)
        if kind == 'directory':
            children = entry['children']
            if not isinstance(children, list) or not all(isinstance(child, str) for child in children) or sorted(os.listdir(full)) != children:
                raise Refusal('directory contents mismatch: ' + path)
            expected_paths.update(path + '/' + child for child in children)
        if kind == 'file':
            if type(entry['size']) is not int or entry['size'] != st.st_size or not isinstance(entry['sha256'], str) or not re.fullmatch('[0-9a-f]{64}', entry['sha256']):
                raise Refusal('size or digest format mismatch: ' + path)
            digest = hashlib.sha256()
            if not hasattr(os, 'O_NOFOLLOW'):
                raise Refusal('O_NOFOLLOW is required')
            fd = os.open(full, os.O_RDONLY | os.O_NOFOLLOW)
            with os.fdopen(fd, 'rb') as fixture:
                opened = os.fstat(fixture.fileno())
                if not stat.S_ISREG(opened.st_mode) or opened.st_dev != st.st_dev or opened.st_ino != st.st_ino:
                    raise Refusal('fixture changed during open: ' + path)
                for block in iter(lambda: fixture.read(1024 * 1024), b''):
                    digest.update(block)
            if digest.hexdigest() != entry['sha256']:
                raise Refusal('content mismatch: ' + path)
            files += 1
    if not files:
        raise Refusal('manifest must include at least one file')
    if seen != expected_paths:
        raise Refusal('manifest does not cover complete tree')
    return len(entries)


def darwin_mounts(text):
    entries = []
    for line in text.splitlines():
        match = re.fullmatch(r'(\S+) on (\S+) \((.*)\)', line)
        if not match:
            raise Refusal('ambiguous mount output: ' + line)
        source, target, opts = match.groups()
        fields = opts.split(', ')
        entries.append((source, target, fields[0], set(fields[1:])))
    if not entries:
        raise Refusal('empty mount table')
    return entries


def validate_source_mount(entries, source):
    found = [entry for entry in entries if entry[1] == source]
    if len(found) != 1:
        raise Refusal('generation source must be exactly one mount point')
    _, _, kind, opts = found[0]
    if kind != 'apfs':
        raise Refusal('generation source is not an APFS mount')
    if 'read-only' not in opts:
        raise Refusal('generation source must be mounted read-only (hdiutil attach -readonly)')
    if 'noowners' in opts:
        raise Refusal('generation source ignores ownership (use hdiutil attach -owners on)')
    for _, target, _, _ in entries:
        if target != source and inside(target, source):
            raise Refusal('nested mount under generation source: ' + target)


def generate(source, subtree, destination, mount_text):
    source = safe_path(source)
    subtree = check_subtree(subtree)
    validate_source_mount(darwin_mounts(mount_text), source)
    parent = safe_path(os.path.dirname(destination))
    if not os.path.isabs(destination) or os.path.normpath(destination) != destination or inside(destination, source):
        raise Refusal('manifest destination must be outside source')
    if os.stat(source).st_dev == os.stat(parent).st_dev:
        raise Refusal('manifest destination must be on another filesystem')
    base = safe_path(source + '/' + subtree)
    base_stat = os.lstat(base)
    if not stat.S_ISDIR(base_stat.st_mode):
        raise Refusal('subtree is not a directory: ' + subtree)
    entries = []
    rootdev = os.stat(source).st_dev
    if base_stat.st_dev != rootdev:
        raise Refusal('subtree crosses filesystem: ' + subtree)
    def visit(path):
        full = safe_path(base + '/' + path)
        st = os.lstat(full)
        if st.st_dev != rootdev:
            raise Refusal('source crosses filesystem: ' + path)
        entry = dict(path=path, mode=stat.S_IMODE(st.st_mode), uid=st.st_uid, gid=st.st_gid)
        if stat.S_ISDIR(st.st_mode):
            entry.update(type='directory', children=sorted(os.listdir(full)))
            entries.append(entry)
            for child in entry['children']:
                visit(path + '/' + child)
        elif stat.S_ISREG(st.st_mode):
            if not hasattr(os, 'O_NOFOLLOW'):
                raise Refusal('O_NOFOLLOW is required')
            fd = os.open(full, os.O_RDONLY | os.O_NOFOLLOW)
            with os.fdopen(fd, 'rb') as stream:
                opened = os.fstat(stream.fileno())
                if not stat.S_ISREG(opened.st_mode) or (opened.st_dev, opened.st_ino) != (st.st_dev, st.st_ino):
                    raise Refusal('source changed during open: ' + path)
                digest = hashlib.sha256()
                for block in iter(lambda: stream.read(1024 * 1024), b''):
                    digest.update(block)
            entry.update(type='file', size=st.st_size, sha256=digest.hexdigest())
            entries.append(entry)
        else:
            raise Refusal('unsupported source type: ' + path)
    children = sorted(os.listdir(base))
    for child in children:
        visit(child)
    document = dict(version=3, subtree=subtree,
                    root=dict(mode=stat.S_IMODE(base_stat.st_mode), uid=base_stat.st_uid, gid=base_stat.st_gid),
                    children=children, entries=entries)
    verify(source, document)
    with open(destination, 'x', encoding='utf-8') as stream:
        json.dump(document, stream, indent=2)
        stream.write('\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--generate', metavar='READONLY_MACOS_MOUNT')
    parser.add_argument('--subtree', help='fixture directory relative to the volume root (generation only)')
    parser.add_argument('--mount')
    parser.add_argument('--device')
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--results', help='existing external directory')
    args = parser.parse_args()
    log = None
    try:
        if args.generate:
            if os.uname().sysname != 'Darwin' or args.mount or args.device or args.results:
                raise Refusal('generation requires a trusted macOS source, not a live NetBSD mount')
            if not args.subtree:
                raise Refusal('generation requires --subtree')
            table = subprocess.run(['/sbin/mount'], check=True, stdout=subprocess.PIPE, text=True).stdout
            generate(args.generate, args.subtree, args.manifest, table)
            print('PASS: generated external manifest')
            return 0
        if args.subtree:
            raise Refusal('--subtree is for generation only; verification uses the manifest subtree')
        if not all((args.mount, args.device, args.results)):
            raise Refusal('mount, device and results are required')
        if os.uname().sysname != 'NetBSD':
            print('SKIP: NetBSD is required\nSUMMARY: 0 passed, 0 failed, 1 skipped')
            return 2
        mount = safe_path(args.mount)
        results = safe_path(args.results)
        if not os.path.isdir(mount) or not os.path.isdir(results) or inside(results, mount) or os.stat(mount).st_dev == os.stat(results).st_dev:
            raise Refusal('results must be an external directory on another filesystem')
        log = tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', prefix='apfs-read-', suffix='.log', dir=results, delete=False)
        print('Diagnostics: ' + log.name)
        device, manifest = map(safe_path, (args.device, args.manifest))
        if not stat.S_ISBLK(os.stat(device).st_mode):
            raise Refusal('expected device must be a block device')
        if not os.path.isdir(mount) or not os.path.isdir(results) or not os.path.isfile(manifest):
            raise Refusal('mount, manifest or results has incorrect type')
        output = subprocess.run(['/sbin/mount'], check=True, stdout=subprocess.PIPE, text=True).stdout
        validate_mount(mounts(output), mount, device, manifest, results)
        if os.stat(mount).st_dev == os.stat(results).st_dev or os.stat(mount).st_dev == os.stat(manifest).st_dev:
            raise Refusal('manifest or results shares tested filesystem')
        with log:
            print('mount={} device={} manifest={}'.format(mount, device, manifest), file=log, flush=True)
            try:
                with open(manifest, encoding='utf-8') as stream:
                    document = json.load(stream)
                count = verify(mount, document)
            except (OSError, ValueError, Refusal) as error:
                print('FAIL: {}'.format(error), file=log, flush=True)
                raise
            print('PASS: verified {} fixture entries'.format(count), file=log, flush=True)
            print('SKIP: mutation, offline image comparison and remount checks', file=log, flush=True)
        print('PASS: verified {} fixture entries'.format(count))
        print('SKIP: read-only mutation rejection, offline image comparison and write/remount checks not performed')
        print('SUMMARY: 1 passed, 0 failed, 1 skipped')
        return 2
    except (OSError, ValueError, Refusal, subprocess.SubprocessError) as error:
        if log is not None and not log.closed:
            with log:
                print('FAIL: {}'.format(error), file=log, flush=True)
        print('FAIL: {}'.format(error), file=sys.stderr)
        print('SUMMARY: 0 passed, 1 failed, 0 skipped')
        return 1


if __name__ == '__main__':
    sys.exit(main())