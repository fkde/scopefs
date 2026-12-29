"""Offscreen desktop with real daemon/FUSE and synthetic platform status.

Never launches, stops or impersonates a system service. The separate VM
acceptance suite uses the actual platform and SMB clients.
"""
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

assert __debug__ and os.getuid() and os.environ.get('SCOPEFS_TEST_VM') == '1'
daemon, desktop = (Path(arg).resolve() for arg in sys.argv[1:])
os.umask(0o077)
os.environ.pop('SCOPEFS_TEST_LAN', None)
with tempfile.TemporaryDirectory(prefix='scopefs-ui-') as tmp:
    root = Path(tmp)
    (root/'run').mkdir()
    os.environ.update(XDG_RUNTIME_DIR=str(root/'run'), XDG_DATA_HOME=str(root/'data'),
                      QT_QPA_PLATFORM='offscreen')
    from volumes import call, wait_until, SOCKET

    def write(name, data):
        target = Path(SOCKET).parent/name
        pending = target.with_suffix('.next')
        pending.write_text(json.dumps(data))
        pending.replace(target)

    def simulate():
        rows = [s for s in call('session.list') if s.get('samba') and s['status']=='active']
        ids = {s['profile_id']:s['session_id'] for s in rows}
        if not ids:
            return
        origin = 'smb://127.0.0.1/'
        info = dict(sessions=ids, url=origin+'Volumes', projects={},links={},
                    owner=call('share.credentials',profile_id='')['user'])
        for key in ids:
            info['links'][key] = origin+call('profile.get',profile_id=key)['profile']['name']
            info['projects'][key] = call('share.credentials',profile_id=key)['user']
        write('platform.json',info)
        write('lan-state.json',dict(state='local'))

    service = sp.Popen([daemon])
    try:
        wait_until(lambda: service.poll() is None and Path(SOCKET).is_socket(), 20)
        sp.run([desktop,'workflow','-v1'],check=True,timeout=140)
        assert not call('session.list') and not call('profile.list')
        print('Multiple projects with simulated loopback server reports',flush=True)
        client = sp.Popen([desktop,'multiple','-v1'])
        deadline = time.monotonic()+180
        try:
            while client.poll() is None:
                assert time.monotonic()<deadline
                try:
                    simulate()
                except RuntimeError as err:
                    # A project may disappear between list and profile.get.
                    if err.args[0]['code'] != 'NOT_FOUND':
                        raise
                time.sleep(.25)
            assert client.returncode == 0
        finally:
            if client.poll() is None:
                client.terminate()
                client.wait(timeout=10)
        assert not call('session.list') and not call('profile.list')
    finally:
        service.terminate()
        service.wait(timeout=25)
