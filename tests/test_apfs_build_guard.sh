#!/bin/sh

set -eu
cd "$(dirname "$0")/.."

sh -n build.sh
sh -n the-build-command.sh

python3 - <<'PY'
import pathlib
import subprocess

source = pathlib.Path('build.sh').read_text()
option = source.split('\n\t\t-t)\n', 1)[1].split('\n\t\t\t;;', 1)[0]
assert 'FFS|APFS) TARGET_FS_TYPE=${OPTARG}' in option
function = source.split('\ndiskimage()\n', 1)[1].split('\n}\n', 1)[0]
script = ('bomb() { printf "%s\\n" "$*" >&2; exit 1; }\n'
          'diskimage()\n' + function + '\n}\n'
          'TARGET_FS_TYPE=APFS\ndiskimage GENERIC\n')
result = subprocess.run(['sh', '-c', script], capture_output=True, text=True)
assert result.returncode != 0
assert 'APFS disk image population is not implemented' in result.stderr
print('APFS selection accepted; incomplete image fails safely')
PY