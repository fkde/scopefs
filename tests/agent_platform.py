"""Test the shared server against two synthetic projects in a disposable VM."""
import json
import os
from pathlib import Path
import socket
import subprocess as sp
from volumes import call, wait_until, IMAGE

assert __debug__ and os.environ.get('SCOPEFS_TEST_VM') == '1'
status = Path(os.environ['XDG_RUNTIME_DIR'])/'scopefs/platform.json'


def request(login, password, *args):
    result = sp.run([
        'podman', 'run', '--rm', '-i', '--pull=never', '--network=host', '--cap-drop=all',
        '--security-opt=no-new-privileges', '--http-proxy=false', '--entrypoint=/bin/sh',
        IMAGE, '-ec',
        'umask 077; cat >/tmp/password; export PASSWD_FILE=/tmp/password; '
        'exec smbclient -p 445 --client-protection=encrypt -g "$@"',
        'test', '-U', login, *args], input=password+'\n', text=True,
        stdout=sp.PIPE, stderr=sp.STDOUT, timeout=90)
    return result.returncode, result.stdout


def shares(user, password):
    code, listing = request(user, password, '-L', '127.0.0.1')
    assert code == 0, listing
    return {row.split('|')[1] for row in listing.splitlines() if row.startswith('Disk|')}


def ready():
    if not status.exists():
        return False
    info = json.loads(status.read_text())
    assert info['url'] == 'smb://127.0.0.1/Volumes'
    if len(info['projects']) != 2:
        return False
    # Port forwarding can be available while the container is still creating
    # accounts. Wait for the entrypoint to hand over to the actual SMB server.
    server = sp.run(['podman', 'exec', 'scopefs-platform', 'cat', '/proc/1/comm'],
                    capture_output=True, text=True, timeout=30)
    return info if server.stdout.strip() == 'smbd' else False


def verify(projects):
    assert len(projects) == 2
    info = wait_until(ready)
    login = call('share.credentials', profile_id='')
    owner = login['password']
    assert login['locked'] and info['owner'] == login['user']
    assert shares(login['user'], owner) == set(projects)
    code, out = request(login['user'], owner, '//127.0.0.1/Volumes',
                        '-c', f'ls; get "{projects[0]}/composer.json" /tmp/ok')
    assert not code and all(name in out for name in projects), out
    print('ScopeFS: owner sees both synthetic volumes')
    for index, name in enumerate(projects):
        key = call('profile.get', name=name)['id']
        access = call('share.credentials', profile_id=key)
        user = info['projects'][key]
        assert access['locked'] and user == access['user']
        password = access['password']
        assert shares(user, password) == {name}
        code, out = request(user, password, '//127.0.0.1/'+name,
                            '-c', 'ls; get composer.json /tmp/ok')
        assert not code and 'composer.json' in out and '.env' not in out, out
        code, out = request(user, password, '//127.0.0.1/'+projects[1-index], '-c', 'ls')
        assert code and 'ACCESS_DENIED' in out, out
        code, out = request(user, password, '//127.0.0.1/Volumes', '-c', 'ls')
        assert code and 'ACCESS_DENIED' in out, out
        print('Encrypted listing and read OK for', name, '· other volume denied')


if __name__ == '__main__':
    assert socket.gethostname() == 'scopefs-demo' and Path.home() == Path('/home/demo')
    verify(['Example', 'PHP Coding'])
