"""Private GUI + SMB test. No production profiles, mounts or forwarded ports."""
import contextlib
import json
import os
from pathlib import Path
import secrets
import subprocess as sp
import sys
import tempfile
import time

assert __debug__ and os.getuid() and os.environ.get('SCOPEFS_TEST_VM') == '1'
daemon, desktop, platform = map(Path, sys.argv[1:4])
assert sys.argv[4:] in ([], ["--gui-only"])
assert daemon.is_file() and desktop.is_file() and platform.is_file()
original = os.environ.copy()
os.umask(0o077)


@contextlib.contextmanager
def service():
    proc = sp.Popen([daemon.resolve()])
    try:
        wait_until(lambda: proc.poll() is None and Path(SOCKET).is_socket(), 10)
        yield
    finally:
        proc.terminate()
        proc.wait(timeout=20)


def verify_samba(tmp, projects, owner, previous):
    # All logins use the container's own loopback interface.
    name = 'scopefs-credentials-' + secrets.token_hex(6)
    config = dict(owner=owner['password'], owner_user=owner['user'],
                  volumes=[dict(name=label, session=secrets.token_hex(16), user=account['user'], write=False,
                                password=account['password']) for label, account in projects.items()])
    cmd = ['podman', 'run', '--rm', '--pull=never', '-i', '--name', name,
           '--network=none', '--security-opt=no-new-privileges', '--http-proxy=false',
           '--entrypoint=/usr/bin/python3',
           '--mount', f'type=bind,src={platform.resolve()},dst=/platform.py,ro']
    for item in config['volumes']:
        label, sid = item['name'], item['session']
        cmd.extend(['--mount', f'type=bind,src={tmp}/{label},dst=/exports/.views/{sid},ro'])
    cmd.extend([IMAGE, '/platform.py'])
    server = sp.Popen(cmd, stdin=sp.PIPE, env=original, stdout=sp.DEVNULL)
    try:
        server.stdin.write(json.dumps(config).encode())
        server.stdin.close()

        def ready():
            assert server.poll() is None
            return sp.run(['podman', 'exec', name, 'cat', '/proc/1/comm'], capture_output=True,
                          env=original, timeout=20).stdout.strip() == b'smbd'
        wait_until(ready, 50)
        time.sleep(1)

        def client(account, *args):
            return sp.run(['podman', 'exec', '-i', name, 'env', 'PASSWD_FD=0',
                           'smbclient', '-p', '1445', '--client-protection=encrypt',
                           '-U', account['user'], *args],
                          env=original, input=(account['password']+'\n').encode(),
                          capture_output=True, timeout=30)

        def shares(account):
            result = client(account, '-g', '-L', '127.0.0.1')
            assert result.returncode == 0
            return {line.split('|')[1] for line in result.stdout.decode().splitlines()
                    if line.startswith('Disk|')}

        def login(account, share, succeeds):
            command = 'ls' if share == 'Volumes' else 'get file.txt -'
            result = client(account, '//127.0.0.1/'+share, '-c', command)
            assert (result.returncode == 0) == succeeds, (share, succeeds, result.returncode)
            if succeeds and share != 'Volumes':
                assert ('sample '+share).encode() in result.stdout

        project, other = projects['Alpha'], projects['Gamma']
        assert shares(owner) == set(projects)
        assert shares(project) == {'Alpha', 'Beta'}
        assert shares(other) == {'Gamma'}
        login(owner, 'Volumes', True)
        login(project, 'Alpha', True)
        login(project, 'Beta', True)
        login(project, 'Gamma', False)
        login(other, 'Gamma', True)
        login(other, 'Beta', False)
        login(project, 'Volumes', False)
        login(dict(user=project['user'], password=previous), 'Alpha', False)
        print('Shared login across two projects, SMB listing, isolation and password replacement OK', flush=True)
    finally:
        if server.poll() is None:
            sp.run(['podman', 'stop', '-t', '1', name], env=original, timeout=45, stdout=sp.DEVNULL)
        server.wait(timeout=15)


with tempfile.TemporaryDirectory(prefix='scopefs-accounts-') as folder:
    tmp = Path(folder)
    (tmp/'run').mkdir()
    os.environ.update(XDG_RUNTIME_DIR=str(tmp/'run'), XDG_DATA_HOME=str(tmp/'data'),
                      SCOPEFS_CREDENTIAL_TEST='1', QT_QPA_PLATFORM='offscreen')
    from volumes import call, wait_until, SOCKET, IMAGE
    with service():
        assert not call('session.list') and not call('profile.list')
        def add_project(label):
            (tmp/label).mkdir()
            (tmp/label/'file.txt').write_text('sample '+label)
            profile = dict(schema=1, name=label, source=str(tmp/label), mode='read_only',
                           rules=[dict(path='/', scope='subtree', visible='allow', read='allow')])
            return call('profile.save', profile=profile)['id']

        key = add_project('Alpha')
        second = add_project('Beta')
        before = call('share.credentials', profile_id=key)
        sp.run([desktop.resolve(), 'inactiveCredentials'], check=True, timeout=90)
        third = add_project('Gamma')
        login = call('share.credentials', profile_id=third)
        call('share.credentials.save', profile_id=third, expected_revision=login['revision'],
             user='independent', password=login['password'])
        assert not call('session.list')
    with service():
        owner = call('share.credentials', profile_id='')
        project = call('share.credentials', profile_id=key)
        beta = call('share.credentials', profile_id=second)
        gamma = call('share.credentials', profile_id=third)
        assert project['user'] == project['password'] == 'test'
        assert beta['user'] == beta['password'] == 'test'
        assert owner['user'] == 'dev_all' and owner['password'] == 'ScopeFS-test only!43'
        assert project['password'] != before['password'] and not project['locked']
        assert project['port'] is None
        try:
            call('share.credentials.save', profile_id=key, expected_revision=before['revision'],
                 user='stale', password=before['password'])
        except RuntimeError as error:
            assert error.args[0]['code'] == 'REVISION_CONFLICT'
        else:
            raise AssertionError('stale save accepted')
        print('Inactive GUI edits survived restart without sharing or allocating a port',flush=True)
        owner = call('share.credentials.save', profile_id='', expected_revision=owner['revision'],
                     user=owner['user'], password=' Ein Test ü!'+secrets.token_hex(16)+' ')
        if not sys.argv[4:]:
            verify_samba(tmp, dict(Alpha=project, Beta=beta, Gamma=gamma), owner, before['password'])
