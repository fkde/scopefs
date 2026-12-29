"""Many files, few descriptors. A private daemon, no Samba and no installed state."""
import errno
import os
from pathlib import Path
import resource
import sqlite3
import subprocess as sp
import sys
import tempfile

assert __debug__ and os.getuid() and os.environ.get('SCOPEFS_TEST_VM') == '1'
daemon = Path(sys.argv[1]).resolve()
FILES = 3000
hard = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
assert hard > 4096
os.umask(0o077)


def start(limit):
    proc = sp.Popen([daemon], preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_NOFILE, limit))
    wait_until(lambda: proc.poll() is None and Path(SOCKET).is_socket(), 10)
    return proc


def descriptors(proc):
    return len(os.listdir(f'/proc/{proc.pid}/fd'))


with tempfile.TemporaryDirectory(prefix='scopefs-files-') as folder:
    tmp = Path(folder)
    (tmp/'run').mkdir()
    os.environ.update(XDG_RUNTIME_DIR=str(tmp/'run'), XDG_DATA_HOME=str(tmp/'data'))
    from volumes import call, wait_until, SOCKET
    db = tmp/'data/scopefs/scopefs.sqlite3'
    source = tmp/'project'
    for i in range(FILES):
        file = source/f'dir{i//100}'/f'{i}.txt'
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(str(i))

    # Not even a raised limit may hide a descriptor per visited file.
    proc = start((1024, 1024))
    try:
        profile = dict(schema=1, name='Files', source=str(source), mode='read_only',
                       rules=[dict(path='/', scope='subtree', visible='allow', read='allow')])
        key = call('profile.save', profile=profile)['id']
        view = Path(call('session.mount', profile_id=key, expected_revision=1)['path'])
        before = descriptors(proc)
        assert sum(int(p.read_text()) == int(p.stem) for p in view.glob('*/*.txt')) == FILES
        after = descriptors(proc)
        assert after < before+50, (before, after)
        print(f'{FILES} files read, descriptors {before} -> {after} OK', flush=True)

        # An editor on the host saves by replacing the file.
        (source/'dir0/new').write_text('changed')
        (source/'dir0/new').replace(source/'dir0/7.txt')
        assert (view/'dir0/7.txt').read_text() == 'changed'
        print('Replaced source file is readable OK', flush=True)

        # A client that hoards open files must not prevent its own revocation.
        held = []
        try:
            while len(held) < 1000:
                held.append(os.open(view/f'dir0/{len(held)%100}.txt', os.O_RDONLY))
            raise AssertionError('open files are not limited')
        except OSError as error:
            assert error.errno == errno.EMFILE, error
        assert len(call('session.list')) == 1
        assert call('session.revoke', profile_id=key)['status'] == 'blocked_busy'
        for fd in held:
            # Reading and the flush on close are both refused after revocation.
            for blocked in (lambda: os.pread(fd, 1, 0), lambda: os.close(fd)):
                try:
                    blocked()
                except PermissionError:
                    continue
                raise AssertionError('access after revocation')
        wait_until(lambda: call('session.cleanup', profile_id=key)['status'] == 'inactive', 10)
        print(f'Revocation with {len(held)} open files OK', flush=True)

        # Exhausting the control socket is temporary, too.
        resource.setrlimit(resource.RLIMIT_NOFILE, (4096, hard))
        import socket
        crowd = []
        for _ in range(1100):
            s = socket.socket(socket.AF_UNIX)
            s.settimeout(5)
            try:
                s.connect(SOCKET)
            except OSError:
                s.close()
                break
            crowd.append(s)
        wait_until(lambda: proc.poll() is not None or descriptors(proc) >= 1023, 10)
        for s in crowd:
            s.close()
        assert proc.poll() is None, 'daemon ended'
        wait_until(lambda: descriptors(proc) < before+50, 20)
        assert call('session.list') == []
        print(f'{len(crowd)} simultaneous connections survived OK', flush=True)
    finally:
        proc.terminate()
        proc.wait(timeout=20)

    proc = start((1024, hard))
    try:
        assert resource.prlimit(proc.pid, resource.RLIMIT_NOFILE) == (hard, hard)
        print('Soft limit raised OK', flush=True)
        # A failed durable revoke must still close the live FUSE gate. Inject
        # the error in this private test database only, never in the user store.
        with sqlite3.connect(db) as conn:
            conn.execute('INSERT INTO volume_exports(profile_id, port, revision) VALUES(?,24450,1)', (key,))
            conn.execute("""CREATE TRIGGER reject_disable BEFORE UPDATE ON volume_exports
                         BEGIN SELECT RAISE(FAIL, 'test write failure'); END""")
        view = Path(call('session.mount', profile_id=key, expected_revision=1)['path'])
        fd = os.open(view/'dir0/7.txt', os.O_RDONLY)
        try:
            call('session.revoke', profile_id=key)
            raise AssertionError('missing persistence error')
        except RuntimeError as error:
            assert error.args[0]['code'] == 'REVOKE_PERSIST', error
        try:
            os.pread(fd, 1, 0)
            raise AssertionError('database failure kept the gate open')
        except PermissionError:
            pass
        try:
            os.close(fd)
        except PermissionError:
            pass
        with sqlite3.connect(db) as conn:
            conn.execute('DROP TRIGGER reject_disable')
    finally:
        proc.terminate()
        proc.wait(timeout=20)

    proc = start((1024, hard))
    try:
        assert call('session.list') == []
        assert call('system.doctor')['recovered']
        with sqlite3.connect(db) as conn:
            assert conn.execute('SELECT revision FROM volume_exports').fetchone() == (None,)
        print('Failed durable revocation survives restart OK', flush=True)
    finally:
        proc.terminate()
        proc.wait(timeout=20)
