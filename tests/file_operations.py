"""Exercise the actual Linux FUSE callbacks with an isolated user daemon."""
import errno
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

assert __debug__ and os.getuid() and os.environ.get('SCOPEFS_TEST_VM') == '1'
os.umask(0o077)


def denied(operation, *args):
    try:
        operation(*args)
    except (PermissionError, FileNotFoundError):
        return
    raise AssertionError((operation, args))


with tempfile.TemporaryDirectory(prefix='scopefs-ops-') as tmp:
    base = Path(tmp)
    (base/'run').mkdir()
    os.environ.update(XDG_RUNTIME_DIR=str(base/'run'), XDG_DATA_HOME=str(base/'data'))
    from volumes import call, wait_until, SOCKET

    source = base/'source'
    source.mkdir()
    for sub in ('a', 'b', 'restricted'):
        (source/sub).mkdir()
    for name in ('a/original', 'a/other', 'a/.env', 'a/locked', 'a/script', 'b/protected'):
        (source/name).write_text('old\n')
    (source/'a/script').chmod(0o700)
    (source/'a/original').chmod(0o644)
    (source/'a/locked').chmod(0o400)
    (source/'a/symlink').symlink_to('original')
    secrets = ('.ENV.local', '.NpmRc', 'ID_RSA', 'cert.P12', 'output.LOG')
    for name in secrets:
        (source/'a'/name).write_text('hidden')
    proc = subprocess.Popen([Path(sys.argv[1]).resolve()])
    try:
        wait_until(lambda: proc.poll() is None and Path(SOCKET).is_socket(), 10)
        rules = [dict(path='/', scope='subtree', visible='allow', read='allow',
                      write='allow', create='allow', delete='deny'),
                 dict(path='/b/protected', scope='self', write='deny', delete='deny'),
                 dict(path='/restricted', scope='subtree', create='deny', delete='deny')]
        profile = dict(schema=1, name='Save', source=str(source), mode='direct',
                       rules=rules, exclude=['*.log'])
        key = call('profile.save', profile=profile)['id']

        def mount(revision):
            return Path(call('session.mount', profile_id=key, expected_revision=revision,
                             confirm_direct=True)['path'])

        view = mount(1)
        for name in secrets:
            denied(Path.read_text, view/'a'/name)
            denied(Path.write_text, view/'a'/name, 'overwritten')
            assert (source/'a'/name).read_text() == 'hidden'
        denied(Path.write_text, view/'a/another.P12', 'new')
        assert not (source/'a/another.P12').exists()
        row, = call('session.list')
        stats = dict(profile_id=key,session_id=row['session_id'])
        assert not call('access.stats',**stats)['enabled']
        call('access.stats',**stats,enabled=True)
        original = view/'a/original'
        os.utime(source/'a/original', (42, 42))
        subprocess.run(['touch', original], check=True)
        assert (source/'a/original').stat().st_mtime > 42
        denied(os.utime, original, (42, 42))
        denied(os.chmod, original, 0o777)
        denied(os.utime, view/'b/protected')
        denied(os.utime, view/'a/symlink')
        denied(os.utime, view/'a')
        denied(os.replace, view/'a/other', original)
        temp = view/'a/temp'
        temp.write_text('replacement\n')
        denied(os.replace, temp, view/'a/.env')
        denied(os.replace, temp, view/'a/locked')
        denied(os.replace, temp, view/'a/script')
        denied(os.replace, temp, view/'a/symlink')
        denied(os.replace, temp, view/'b/different')
        denied(os.replace, temp, view/'a/not-present')
        denied(os.unlink, temp)
        old = original.open()
        os.replace(temp, original)
        try:
            old.read()
        except OSError as exc:
            assert exc.errno == errno.ESTALE
        else:
            raise AssertionError('stale handle survived replacement')
        try:
            old.close()
        except OSError as exc:
            assert exc.errno == errno.ESTALE
        assert original.read_text() == 'replacement\n'
        assert (source/'a/original').stat().st_mode & 0o7777 == 0o644
        denied(os.unlink, original)
        # The owner may tidy up an abandoned save. Its name stays usable.
        temp.write_text('abandoned\n')
        (source/'a/temp').unlink()
        for text in ('replacement\n', 'saved again\n', 'replacement\n'):
            temp.write_text(text)
            os.replace(temp, original)
            assert (source/'a/original').read_text() == text
        assert (source/'a/original').stat().st_mode & 0o7777 == 0o644
        subprocess.run(['sed', '-i', 's/replacement/saved/', original], check=True)
        assert (source/'a/original').read_text() == 'saved\n'
        assert sorted(os.listdir(view/'a')) == ['locked', 'original', 'other', 'script']
        print('Current timestamps, sed -i, mode preservation, no general delete OK', flush=True)
        # Exact owner, mode and historical timestamps are deliberately unavailable.
        # Plain transfers and extraction without metadata restoration still work.
        data = base/'payload'
        data.write_text('copy probe')
        os.utime(data, (42,42))
        subprocess.run(['cp', data, view/'a/plain'],check=True)
        assert (source/'a/plain').read_text()=='copy probe'
        preserve = subprocess.run(['cp','-p',data,view/'a/preserved'],capture_output=True)
        assert preserve.returncode and (source/'a/preserved').stat().st_mtime != 42
        archive = base/'bundle.tar'
        subprocess.run(['tar','-cf',archive,'-C',base,'payload'],check=True)
        subprocess.run(['tar','--no-same-owner','--no-same-permissions','-xm','-f',archive,
                        '-C',view/'a'], check=True)
        assert (source/'a/payload').read_text()=='copy probe'
        print('cp and tar without metadata OK, cp -p refused',flush=True)
        activity = call('access.stats',**stats)
        assert activity['read'] and activity['write'] and activity['failed'] and activity['rename']==5
        assert 'original' not in str(activity)
        assert not any(call('access.stats',**stats,enabled=False).values())
        call('session.revoke', profile_id=key)
        profile = call('profile.get', profile_id=key)['profile']
        profile['rules'][0]['delete'] = 'allow'
        call('profile.save', profile=profile, profile_id=key, expected_revision=1)
        view = mount(2)
        denied(os.rename, view/'a', view/'renamed')
        denied(os.replace, view/'a/other', view/'b/.env')
        denied(os.replace, view/'a/other', view/'b/protected')
        denied(os.replace, view/'a/other', view/'restricted/file')
        os.replace(view/'a/other', view/'b/moved')
        assert (source/'b/moved').read_text() == 'old\n'
        assert (source/'a/.env').read_text() == 'old\n'
        # Clients cannot chmod, so a new file adopts the mode it replaces.
        temp = view/'a/temp'
        for name, mode in [('a/script', 0o755), ('a/original', 0o644), ('a/locked', 0o440),
                           ('b/moved', 0o4750)]:
            (source/name).chmod(mode)
            temp.write_text(name)
            os.replace(temp, view/name)
            assert (source/name).read_text() == name
            assert (source/name).stat().st_mode & 0o7777 == mode & 0o777, name
        # macOS removes the old file first, editors rename it to a backup.
        for name, mode in [('a/script', 0o750), ('a/original', 0o664)]:
            for prepare in (os.unlink, lambda old: os.replace(old, view/'a/backup')):
                for direct in (False, True):
                    (source/name).chmod(mode)
                    prepare(view/name)
                    if direct:
                        (view/name).write_text('new')
                    else:
                        temp.write_text('new')
                        os.replace(temp, view/name)
                    assert (source/name).read_text() == 'new'
                    assert (source/name).stat().st_mode & 0o7777 == mode, (name, direct)
        assert (source/'a/backup').stat().st_mode & 0o7777 == 0o664
        (view/'a/fresh').write_text('new')
        assert (source/'a/fresh').stat().st_mode & 0o7777 == 0o600
        # A private file of the owner must never become readable by a move.
        (source/'a/private').write_text('private')
        (source/'a/private').chmod(0o600)
        os.unlink(view/'a/original')
        os.replace(view/'a/private', view/'a/original')
        assert (source/'a/original').read_text() == 'private'
        assert (source/'a/original').stat().st_mode & 0o7777 == 0o600
        # Group bits are the mask of an ACL. Do not reuse them without it.
        (source/'a/script').chmod(0o640)
        acl = struct.pack('<I', 2) + b''.join(struct.pack('<HHI', *entry) for entry in [
            (1, 6, 2**32-1), (2, 6, 65534), (4, 0, 2**32-1), (16, 6, 2**32-1), (32, 0, 2**32-1)])
        os.setxattr(source/'a/script', 'system.posix_acl_access', acl)
        assert (source/'a/script').stat().st_mode & 0o777 == 0o660
        temp.write_text('acl')
        os.replace(temp, view/'a/script')
        assert (source/'a/script').stat().st_mode & 0o7777 == 0o600
        print('Mode adopted only for files created in this view OK', flush=True)
        call('session.revoke', profile_id=key)
        print('Cross-directory moves and denied destinations OK', flush=True)
    finally:
        proc.terminate()
        proc.wait(timeout=20)
