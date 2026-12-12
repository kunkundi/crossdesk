"""Run the portable maintenance fixture against native synthetic V3 data.

Usage: python identity_migration_cli_test.py FIXTURE_EXE NATIVE_FIXTURE_DIR NEW_DIR
NATIVE_FIXTURE_DIR is produced by identity_migration_test, never a real profile.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

exe, fixture, root = map(Path, sys.argv[1:])
assert not root.exists()
root.mkdir()
program = root / exe.name
shutil.copy(exe, program)
data = root / 'data'


def files():
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in root.rglob('*') if p.is_file()}


def run(*args, code=0):
    result = subprocess.run([str(program), '--identity-migration', *args],
                            text=True, encoding='utf-8', capture_output=True, timeout=20)
    assert result.returncode == code, (args, result.returncode, result.stdout, result.stderr)
    value = json.loads(result.stdout)
    assert 'abcd12' not in result.stdout and 'TOP_SECRET' not in result.stdout
    return value


assert run('status', '--scope', 'user')['state'] == 'not_required'
assert not data.exists()
if os.name != 'nt':
    run('status', '--scope', 'installed-user', code=2)
    assert not data.exists()
data.mkdir()
for name in ('config.ini', 'secure_cache_v3.enc'):
    shutil.copyfile(fixture / name, data / name)
(data / 'saved-history.txt').write_text('preserve history', encoding='utf-8')
before = files()
status = run('status', '--scope', 'user', code=3)
assert status['state'] == 'confirmation_required' and files() == before
server, device = status['server'], status['legacy_device']
choice = ('--scope', 'user', '--server', server, '--device', device)
checked = run('reuse', *choice, '--check')
assert checked['written'] is False and checked['state'] == 'choice_validated_not_saved'
assert files() == before
run('reuse', '--scope', 'user', '--server', 'other.invalid:443', '--device', device, code=1)
assert files() == before
holder = subprocess.Popen([str(program), '--hold-client-lease'], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          text=True, encoding='utf-8')
try:
    assert holder.stdout.readline().strip() == 'ready'
    run('reuse', *choice, code=4)
    run('status', '--scope', 'user', code=3)
    assert files() == before
finally:
    holder.communicate('\n', timeout=20)
run('status', '--scope', 'user', '--scope', 'machine', code=2)
run('reuse', *choice)
table = data / 'server_identities.json'
stored = json.loads(table.read_text(encoding='utf-8'))
assert stored['identities'] == {} and 'legacy_server' not in stored
assert stored['legacy_choices'][server] == 'reuse'
assert all(files()[name] == digest for name, digest in before.items())
run('reuse', *choice)
assert run('status', '--scope', 'user')['state'] == 'choice_saved'
run('new', *choice)
stored = json.loads(table.read_text(encoding='utf-8'))
assert stored['unscoped_identity'] == '123456789@abcd12'
assert stored['legacy_choices'][server] == 'new'
stored['identities'][server] = '987654321@efgh34'
table.write_text(json.dumps(stored), encoding='utf-8')
bound = files()
run('new', *choice, code=1)
assert files() == bound
table.write_text('{"TOP_SECRET":', encoding='utf-8')
corrupt = files()
run('status', '--scope', 'user', code=1)
assert files() == corrupt
print('production CLI fixture: exit codes, dry-run, persisted choices, restart, stale targets, protected mappings and redacted errors passed')
