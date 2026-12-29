"""Run against the packaged user service in a disposable, idle VM."""
import json
import os
from pathlib import Path
import socket
import subprocess as sp
import tempfile
import time

assert __debug__ and os.environ.get('SCOPEFS_TEST_VM') == '1' and os.getuid()
IMAGE = 'localhost/scopefs-samba:1'
SOCKET = os.environ['XDG_RUNTIME_DIR'] + '/scopefs/control.sock'


def call(method, **params):
    with socket.socket(socket.AF_UNIX) as s:
        s.settimeout(45)
        s.connect(SOCKET)
        s.sendall(json.dumps(dict(v=1, id="volume", method=method, params=params)).encode()+b'\n')
        response = json.loads(s.makefile('rb').readline())
        if 'error' in response:
            raise RuntimeError(response['error'])
        return response['result']


def client(info, password, command):
    # Credentials enter the ephemeral test client through stdin only.
    run = sp.run(['podman', 'run', '--rm', '-i', '--pull=never', '--network=host',
                  '--cap-drop=all', '--security-opt=no-new-privileges', '--http-proxy=false',
                  '--entrypoint=/bin/sh', IMAGE, '-ec',
                  'umask 077; cat >/tmp/password; export PASSWD_FILE=/tmp/password; '
                  'exec smbclient //127.0.0.1/workspace -p "$1" -U agent --client-protection=encrypt -c "$2"',
                  'client', str(info['port']), command], input=(password+'\n').encode(),
                 stdout=sp.PIPE, stderr=sp.STDOUT, timeout=100)
    return run.returncode, run.stdout.decode(errors='replace')


def wait_until(check, timeout=90):
    end = time.monotonic() + timeout
    while time.monotonic()<end:
        result = check()
        if result:
            return result
        time.sleep(1)
    raise RuntimeError('Zeitüberschreitung beim Warten auf die SMB-Sitzung')


def main(tmp):
    assert call('session.list') == []
    ids = []
    try:
        for i, mode in enumerate(['read_only','direct']):
            root = tmp/str(i)
            sp.run(['scripts/fixture',root],check=True)
            (root/'src'/'trace.log').write_text('hidden')
            (root/'src'/f'project{i}.txt').write_text(f'project{i}')
            (root/'src'/'Grüße.txt').write_text('test')
            profile=json.loads(Path('tests/demo-profile.json').read_text())
            profile.update(name=f'SMB Demo {i}',source=str(root),mode=mode)
            profile['exclude'].append('*.log')
            key=call('profile.save',profile=profile)['id']
            ids.append(key)
            call('session.mount',profile_id=key,expected_revision=1,samba=True,confirm_direct=i==1)
        def ready():
            rows=call('session.list')
            if any(s.get('samba',{}).get('state')=='stopped' for s in rows):
                raise RuntimeError('Samba wurde unerwartet beendet')
            return len(rows)==2 and all(s.get('samba',{}).get('state')=='ready' for s in rows)
        wait_until(ready)
        for session in call('session.list'):
            assert os.statvfs(session['path']).f_blocks > 0
        first,second=[call('volume.credentials',profile_id=k) for k in ids]
        for key in ['', *ids]:
            account = call('share.credentials', profile_id=key)
            assert account['locked']
            try:
                call('share.credentials.save',profile_id=key,user=account['user'],
                     password=account['password'],expected_revision=account['revision'])
            except RuntimeError as error:
                assert error.args[0]['code']=='BUSY'
            else:
                raise AssertionError('active credentials editable')
        assert first['port'] != second['port'] and first['password'] != second['password']
        assert all('password' not in row['samba'] for row in call('session.list'))
        print('Two separate local SMB endpoints ready',flush=True)
        if os.environ.get('SCOPEFS_TEST_PLATFORM') == '1':
            from agent_platform import verify
            verify(['SMB Demo 0', 'SMB Demo 1'])
        for i,data in enumerate((first,second)):
            code,out=client(data,data['password'],'ls; ls src/*; get composer.json /tmp/ok')
            assert not code and f'project{i}.txt' in out and f'project{1-i}.txt' not in out, out
            assert 'Grüße.txt' in out and 'trace.log' not in out and '.env' not in out, out
        code,out=client(second,first['password'],'ls')
        assert code!=0 and 'LOGON_FAILURE' in out, out
        print('SMB3 encrypted directory, Unicode, filters and account separation OK',flush=True)
        code,out=client(first,first['password'],'put /etc/hostname src/denied')
        assert code and not (tmp/'0/src/denied').exists(),out
        call('session.revoke',profile_id=ids[0])
        def revoked():
            return all(s['profile_id']!=ids[0] for s in call('session.list'))
        wait_until(revoked)
        code,out=client(second,second['password'],'get composer.json /tmp/copy; put /tmp/copy src/allowed')
        assert not code and (tmp/'1/src/allowed').read_text()=='{}\n',out
        code,out=client(second,second['password'],'rename src/allowed tests/moved')
        assert not code and (tmp/'1/tests/moved').read_text()=='{}\n',out
        code,out=client(second,second['password'],'rename tests/moved src/.env')
        assert code and (tmp/'1/tests/moved').exists() and not (tmp/'1/src/.env').exists(),out
        print('SMB read-only binding, independent revocation and direct write OK',flush=True)
    finally:
        for key in ids:
            call('session.revoke',profile_id=key)
        wait_until(lambda: not call('session.list'))
        for key in ids:
            call('profile.delete',profile_id=key,expected_revision=1)


if __name__=='__main__':
    with tempfile.TemporaryDirectory() as work:
        main(Path(work))
