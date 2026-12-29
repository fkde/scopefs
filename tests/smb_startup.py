"""Extend the shared Samba server between its first snapshot and publication."""
from pathlib import Path
import socket
import tempfile
import time

from agent_platform import request, status
from volumes import call, wait_until


def listening():
    with socket.socket() as sock:
        sock.settimeout(1)
        return sock.connect_ex(('127.0.0.1', 445)) == 0


def main(root):
    assert not call('session.list') and not call('profile.list')
    wait_until(lambda: not status.exists() and not listening())
    projects = {}
    rows = []
    try:
        for name in ('First', 'Second'):
            source = root/name
            source.mkdir()
            (source/(name+'.txt')).write_text(name)
            profile = dict(schema=1, name=name, source=str(source), mode='read_only',
                           rules=[dict(path='/', scope='subtree', visible='allow', read='allow')])
            key = call('profile.save', profile=profile, with_access=True)['id']
            projects[key] = name
        for key in projects:
            if rows:
                # Network.prepare opens 445 after the first snapshot is fixed.
                # Do not wait for smbd, a published address or a fixed delay.
                deadline = time.monotonic() + 45
                while not listening():
                    assert time.monotonic() < deadline, 'Local SMB listener missing'
                    time.sleep(.02)
                assert not status.exists(), 'Missed the SMB startup window'
            row, = call('share.start', projects=[dict(profile_id=key, expected_revision=1)])
            rows.append(row)
        assert not status.exists(), 'First address published before second start'
        sessions = {row['profile_id']:row['session_id'] for row in rows}
        print('Second project started before first SMB address')
        server = wait_until(lambda: call('share.status').get('server'), 120)
        assert server['sessions'] == sessions
        for key, name in projects.items():
            assert server['links'][key] == 'smb://127.0.0.1/'+name
            access = call('share.credentials', profile_id=key)
            code, out = request(access['user'], access['password'], '//127.0.0.1/'+name,
                                '-c', f'get {name}.txt /tmp/read')
            assert not code, out
        print('Both original sessions published and readable over encrypted SMB')
    finally:
        if rows:
            call('share.stop', projects=rows)
            wait_until(lambda: not call('session.list') and not status.exists() and not listening())
        for key in projects:
            call('profile.delete', profile_id=key, expected_revision=1)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(dir=Path.home()) as tmp:
        main(Path(tmp))
