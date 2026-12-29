"""Desktop IPC, using real FUSE mounts without depending on Podman."""
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

assert __debug__ and os.environ.get('SCOPEFS_TEST_VM') == '1' and os.getuid()
os.umask(0o077)


def reject(method, **params):
    try:
        call(method, **params)
    except RuntimeError as error:
        return error.args[0]['code']
    raise AssertionError(method)


with tempfile.TemporaryDirectory(prefix='scopefs-batch-') as tmp:
    root = Path(tmp)
    (root/'run').mkdir()
    os.environ.update(XDG_RUNTIME_DIR=str(root/'run'), XDG_DATA_HOME=str(root/'data'))
    from volumes import call, wait_until, SOCKET

    def start():
        process = sp.Popen([Path(sys.argv[1]).resolve()])
        def online():
            assert process.poll() is None
            try:
                return call('system.info')
            except (FileNotFoundError, ConnectionRefusedError):
                return False
        return process, wait_until(online, 20)

    lan = Path(SOCKET).parent/'lan.json'
    proc, info = start()
    try:
        projects = []
        for name in ('first','second','third'):
            folder = root/name
            folder.mkdir()
            (folder/'visible').write_text(name)
            profile = dict(schema=1, name=name, source=str(folder), mode='read_only',
                           rules=[dict(path='/',scope='subtree',visible='allow',read='allow')])
            key = call('profile.save',profile=profile)['id']
            projects.append(dict(profile_id=key,expected_revision=1))
        first, second, third = projects
        one, = call('share.start', projects=[first])
        login = call('share.credentials',profile_id=first['profile_id'])
        assert login['port'] is None and login['user'] == 'vol'+str(login['account_number'])
        assert one['samba']['state']=='mounted' and not lan.exists()
        assert reject('volume.credentials',profile_id=first['profile_id']) == 'INVALID'
        assert reject('share.start',projects=[second,dict(third,expected_revision=2)])=='REVISION_CONFLICT'
        assert call('session.list')==[one]
        ids = {one['profile_id']:one['session_id']}
        net = dict(address='10.1.1.1',prefix=24,interface='test')
        assert reject('network.set',network=net,sessions={})=='BUSY'
        assert reject('network.set',network=dict(net,prefix=1),sessions=ids)=='INVALID'
        call('network.set',network=net,sessions=ids)
        assert call('share.status')['choice']==dict(net,sessions=ids)
        assert lan.stat().st_mode & 0o077 == 0
        assert reject('share.start',projects=[second],extend_network=dict(net,sessions={}))=='BUSY'
        others = call('share.start',projects=[second,third],extend_network=dict(net,sessions=ids))
        ids.update({s['profile_id']:s['session_id'] for s in others})
        assert json.loads(lan.read_text()) == dict(net,sessions=ids)
        call('share.stop',projects=[one])
        del ids[one['profile_id']]
        assert json.loads(lan.read_text())['sessions']==ids
        assert len(call('session.list'))==2
        call('share.stop',projects=[one])
        assert len(call('session.list'))==2
        call('network.set',network=None,sessions=ids)
        assert not lan.exists()
        call('network.set',network=net,sessions=ids)
        proc.terminate()
        assert proc.wait(timeout=25)==0
        proc, info = start()
        resumed = wait_until(lambda: call('session.list'),20)
        assert len(resumed)==2 and not lan.exists() and not info['recovered']
        assert all(row['samba']['backend']=='shared' and row['session_id'] not in ids.values()
                   for row in resumed)
        call('share.stop', projects=others)
        assert len(call('session.list'))==2
        print('Batch rollback, stale stop, LAN consent, local-only resume OK',flush=True)
        proc.kill()
        proc.wait(timeout=10)
        proc, info = start()
        assert info['recovered'] and not call('session.list') and not lan.exists()
        print('Crash recovery with active shared sessions OK',flush=True)
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=25)
