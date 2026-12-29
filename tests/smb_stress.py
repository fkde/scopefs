"""Read every synthetic file over encrypted SMB and verify its contents."""
from concurrent.futures import ThreadPoolExecutor
import io
import os
from pathlib import Path
import subprocess as sp
import tarfile
import tempfile
import time
from urllib.parse import unquote
from volumes import call, wait_until

assert __debug__ and os.environ.get('SCOPEFS_TEST_VM') == '1' and os.getuid()


def populate(source, count):
    for i in range(count):
        file = source/f'dir{i//100}'/f'{i}.txt'
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(str(i))
    (source/'.env').write_text('excluded')


def verify(command, password, count, clients):
    def read(_):
        result = sp.run(command, input=(password+'\n').encode(), stdout=sp.PIPE,
                        stderr=sp.PIPE, timeout=max(300, count//2))
        assert not result.returncode, result.stderr[-400:]
        seen = set()
        with tarfile.open(fileobj=io.BytesIO(result.stdout)) as archive:
            for entry in archive:
                if entry.isdir():
                    continue
                assert entry.isfile(), entry.name
                path = Path(entry.name.replace('\\','/'))
                i = int(path.stem)
                assert path == Path(f'dir{i//100}/{i}.txt')
                assert archive.extractfile(entry).read() == str(i).encode()
                seen.add(i)
        assert seen == set(range(count)), len(seen)

    start = time.monotonic()
    with ThreadPoolExecutor(max_workers=clients) as pool:
        list(pool.map(read, range(clients)))
    print(f'SMB3 encrypted, {clients} clients × {count} verified files in '
          f'{time.monotonic()-start:.1f} s', flush=True)


def main():
    import json
    from agent_platform import status
    count = int(os.environ.get('SCOPEFS_STRESS_FILES', '3000'))
    assert count in (3000, 10000, 50000)
    assert not call('session.list')
    pid = int(sp.check_output(['systemctl','--user','show','-p','MainPID','--value','scopefsd.service']))
    assert pid > 1

    def descriptors():
        return len(os.listdir(f'/proc/{pid}/fd'))

    with tempfile.TemporaryDirectory() as work:
        source = Path(work)/'project'
        populate(source, count)
        profile = dict(schema=1,name='SMB Stress',source=str(source),mode='read_only',
                       rules=[dict(path='/',scope='subtree',visible='allow',read='allow')])
        key = call('profile.save',profile=profile)['id']
        try:
            started = time.monotonic()
            row, = call('share.start',projects=[dict(profile_id=key,expected_revision=1)])
            assert row['samba']['backend']=='shared' and row['samba']['port'] is None

            def ready():
                try:
                    info = json.loads(status.read_text())
                except FileNotFoundError:
                    return False
                return info if info['sessions']=={key:row['session_id']} else False

            server = wait_until(ready,180)
            print(f'Shared SMB startup {time.monotonic()-started:.1f} s',flush=True)
            share = unquote(server['links'][key].rsplit('/',1)[1])
            access = call('share.credentials',profile_id=key)
            cmd = ['podman','exec','-i','--env','PASSWD_FD=0','scopefs-platform',
                   'smbclient','-p','1445','--client-protection=encrypt','-U',access['user'],
                   '//127.0.0.1/'+share,'-Tc','-']
            before = descriptors()
            verify(cmd,access['password'],count,2)
            after = descriptors()
            assert after < before+50, (before,after)
            assert call('session.list')[0]['session_id']==row['session_id']
            print(f'Descriptors {before} -> {after}',flush=True)
        finally:
            call('session.revoke',profile_id=key)
            wait_until(lambda: not call('session.list'))
            call('profile.delete',profile_id=key,expected_revision=1)


if __name__ == '__main__':
    main()
