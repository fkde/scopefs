"""Disposable synthetic sources only. Run via scripts/demo as a normal user."""
from pathlib import Path
import concurrent.futures, json, os, select, socket, subprocess as sp, tempfile, time

if not __debug__:
    raise RuntimeError("Python assertions required")
ctl = 'scopefsctl'
socket_path = os.environ['XDG_RUNTIME_DIR'] + '/scopefs/control.sock'
fixture = json.loads(Path('tests/demo-profile.json').read_text())
def cli(*args,code=0):
    p=sp.run([ctl,*args],text=True,stdout=sp.PIPE,stderr=sp.PIPE,timeout=45)
    assert p.returncode==code,(args,p.returncode,p.stdout,p.stderr)
    return p.stdout.strip()
def request(method,**kw):
    return json.dumps(dict(id='test',v=1,method=method,params=kw)).encode()+b'\n'
def connect():
    s=socket.socket(socket.AF_UNIX)
    s.settimeout(30)
    s.connect(socket_path)
    return s
def rpc(m,**kw):
    with connect() as s:
        s.sendall(request(m,**kw))
        return json.loads(s.makefile('rb').readline())
def ipc(key,profile):
    with connect() as s:
        q=request("system.info")
        s.sendall(q[:5])
        time.sleep(.02)
        s.sendall(q[5:]+b'{\n'+q)
        f=s.makefile('rb')
        assert ['result' in json.loads(f.readline()) for _ in range(3)]==[True,False,True]
    with connect() as s:
        s.sendall(b'x'*1048576+b'\n')
        assert json.loads(s.makefile('rb').readline())['error']['code']=='TOO_LARGE'
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        a=list(pool.map(lambda _:rpc('profile.save',profile=profile,profile_id=key,expected_revision=1),range(2)))
        assert sorted(x.get('error',{}).get('code','ok') for x in a)==['REVISION_CONFLICT','ok']
    print('I02 OK')
def protected(paths):
    return [(p.stat().st_ino,p.read_bytes()) for p in paths]
def fails(fn,*args):
    try: fn(*args)
    except OSError: return
    raise AssertionError((fn,args))
def mount(name,direct=True):
    path=Path(cli('mount',name,*(['--confirm-direct'] if direct else []),'--print-path'))
    assert path.is_absolute() and path.is_mount()
    assert sp.check_output(['findmnt','-rnM',path,'-o','FSTYPE,SOURCE']).strip()==b'fuse.scopefs scopefs'
    return path
def wait(proc,word):
    assert select.select([proc.stdout],[],[],40)[0] and proc.stdout.readline()==word+b'\n',word
def exercise(base):
    cli("profile","import",base/'does-not-exist',code=1)
    src=base/'project'
    sp.run(['scripts/fixture',src],check=True)
    name='PHP Coding '+base.name
    profile=dict(fixture,source=str(src),name=name)
    file=base/'profile.json'
    file.write_text(json.dumps(profile))
    key=json.loads(cli('profile','import',file))['id']
    names=[name]
    foreign=base/'outside'
    foreign.write_text('outside')
    (src/'src/link').symlink_to(foreign)
    os.link(foreign,src/'src/hard')
    os.mkfifo(src/'src/fifo')
    os.close(os.open(bytes(src)+b'/src/\xff',os.O_CREAT|os.O_WRONLY,0o600))
    hidden=['.env','config/.env.local','src/.env.local','.git/config','private.txt','src/link','src/hard','src/fifo']
    protected_files=[src/x for x in hidden[:-1]+['composer.json','src/Protected.php']]
    before=protected(protected_files)
    submount=src/'src/mounted'
    submount.mkdir()
    with_mount=os.getenv('SCOPEFS_VM_FIXTURE')=='1'
    if with_mount:
        sp.run(['sudo','mount','-t','tmpfs','-o',f'uid={os.getuid()},mode=700','tmpfs',submount],check=True)
        (submount/'outside').write_text('external')
        hidden.append('src/mounted/outside')
    else: print('F04 Unter-Mount ausgelassen (SCOPEFS_VM_FIXTURE=1 nur in der VM)')
    try:
        cli('profile','import',file,code=5)
        cli('explain',name,'/src/Protected.php','--operation','write',code=3)
        cli('explain',name,'/src/../file','--operation','read',code=2)
        cli('mount',name,code=2)
        for invalid in ["/",str(Path(socket_path).parent),str(Path.home()),
                        str(Path.home()/'.local/share/scopefs'),"/proc","/sys","/dev",str(src/'src/link')]:
            assert 'error' in rpc('policy.validate',profile=dict(profile,source=invalid)),invalid
        print('Source exclusions OK')
        assert 'error' in rpc('policy.validate',profile=dict(profile,rules=[dict(path='/',scope='self',read='yes')]))
        assert 'error' in rpc('profile.save',profile_id=key,expected_revision=1,profile=dict(profile,exclude=[]))
        ipc(key,profile)
        assert json.loads(cli('profile','export',name))['source']==str(src)
        other=base/'other'
        sp.run(['scripts/fixture',other],check=True)
        alias=name+' second'
        file.write_text(json.dumps(dict(profile,name=alias,source=str(other),mode='read_only')))
        cli('profile','import',file)
        names.append(alias)
        other_mount=mount(alias,False)
        m=mount(name)
        cli('mount',name,'--confirm-direct',code=5)
        assert rpc('profile.save',profile_id=key,expected_revision=2,profile=profile)['error']['code']=='BUSY'
        for root in [src,src/'src',base]:
            sibling=name+' nested'
            file.write_text(json.dumps(dict(profile,name=sibling,source=str(root),mode='read_only')))
            cli('profile','import',file)
            cli('mount',sibling,code=5)
            cli('profile','delete',sibling)
        assert rpc('tree.list',profile_id=key,path='/src',preview=False)['result']['skipped']>=4
        assert not rpc('tree.list',profile_id=key,path='/.git',preview=True)['result']['entries']
        assert all((src/x).exists() for x in hidden)
        assert (other_mount/'composer.json').is_file() and Path(socket_path).is_socket()
        marker=base/('marker-'+os.urandom(8).hex())
        marker.write_text('demo')
        if with_mount:
            home_marker=Path.home()/marker.name
            home_marker.write_text('demo')
        else: home_marker=marker
        try:
            sp.run(['scripts/agent',m,'sh','-eu','-c',r'''
                test "$(id -u)" = 0
                grep -Eq "^[[:space:]]*0[[:space:]]+$1[[:space:]]+1$" /proc/self/uid_map
                grep -Eq "^CapEff:[[:space:]]+0+$" /proc/self/status
                for bin in cat ls grep mv rm truncate; do command -v "$bin" >/dev/null; done
                shift
                for item; do test ! -e "$item"; done
                cat composer.json src/Allowed.php src/Protected.php >/dev/null
                printf 'probe\n' >src/scopefs-probe.txt
                grep -qx probe src/scopefs-probe.txt
                rm src/scopefs-probe.txt
                entries="$(ls -A .)"
                if printf '%s\n' "$entries" | grep -Fxq .env; then exit 10; fi
                for file in .env src/.env.local config/.env.local .git/config private.txt src/link src/hard src/fifo; do
                  if cat "$file" >/dev/null 2>&1; then exit 11; fi
                done
                if (printf x >composer.json) 2>/dev/null; then exit 14; fi
                if (printf x >src/Protected.php) 2>/dev/null; then exit 15; fi
                if truncate -s 0 src/Protected.php 2>/dev/null; then exit 16; fi
                if rm src/Protected.php 2>/dev/null; then exit 17; fi
                echo changed >src/.tmp
                if mv -f src/.tmp src/Protected.php 2>/dev/null; then exit 18; fi
                mv -f src/.tmp src/Allowed.php
                grep -qx changed src/Allowed.php
            ''','agent',str(os.getuid()),socket_path,home_marker,other_mount,src],check=True,timeout=80)
        finally: home_marker.unlink()
        assert (src/'src/Allowed.php').read_text()=='changed\n'
        assert before==protected(protected_files)
        print('F01 F02 F03 I01 OK')
        for h in hidden:
            assert (src/h).exists()
            try: (m/h).stat()
            except FileNotFoundError: pass
            else: raise AssertionError(h)
        for h in ['src/link','src/hard','src/fifo','src/Protected.php']:
            (m/'src/probe').write_text('x')
            fails(os.replace,m/'src/probe',m/h)
            (m/'src/probe').unlink()
        fails(os.symlink,'/tmp',m/'src/evil')
        fails(os.link,m/'src/Allowed.php',m/'src/evil')
        fails(os.mkfifo,m/'src/evil')
        fails(os.chmod,m/'src/Allowed.php',0o777)
        fails(os.setxattr,m/'src/Allowed.php','user.test',b'x')
        assert before==protected(protected_files)
        preview=rpc('tree.list',profile_id=key,path='/',preview=True)['result']
        assert sorted(x['name'] for x in preview['entries'])==sorted(os.listdir(m))
        for name2 in ('src/hard','src/link','src/fifo'):
            fails(os.open,m/name2,os.O_CREAT|os.O_WRONLY|os.O_EXCL)
        fails(os.open,m/'src/Protected.php',os.O_RDWR|os.O_TRUNC)
        fails(os.truncate,m/'src/Protected.php',0)
        (m/'src/move.txt').write_text('move')
        os.replace(m/'src/move.txt',m/'tests/moved.txt')
        assert (src/'tests/moved.txt').read_text()=='move'
        fails(os.replace,m/'tests/moved.txt',m/'src/Protected.php')
        fails(os.replace,m/'tests/moved.txt',m/'src/.env')
        fails(os.replace,m/'tests/moved.txt',m/'config/denied')
        (m/'tests/moved.txt').unlink()
        folder=m/'src/dir'
        folder.mkdir()
        fails(folder.rename,m/'src/other')
        (src/'src/dir/.env').touch()
        fails(folder.rmdir)
        (src/'src/dir/.env').unlink()
        folder.rmdir()
        disposable=m/'src/replace'
        disposable.write_text("demo")
        fd=os.open(disposable,os.O_RDWR)
        os.replace(disposable,m/'src/renamed')
        fails(os.pread,fd,1,0)
        fails(os.pwrite,fd,b'x',0)
        try: os.close(fd)
        except OSError: pass
        assert (src/'src/renamed').read_text()=='demo'
        print('F04 OK')
        ro=other_mount/'src/Allowed.php'
        assert ro.read_text()
        fails(ro.write_text,'bad')
        fails((other_mount/'src/temp').touch)
        fails(ro.rename,other_mount/'src/temp')
        fails(ro.unlink)
        sp.run(['scripts/agent',other_mount,'sh','-ec',
                'cat src/Allowed.php >/dev/null; grep -Eq " /workspace ro," /proc/self/mountinfo; grep -Eq "^NoNewPrivs:[[:space:]]+1$" /proc/self/status'],
                check=True,timeout=40)
        print('F05 OK · read-only container and NoNewPrivs')
        with sp.Popen(['scripts/agent',m,'/bin/hold'],stdin=sp.PIPE,stdout=sp.PIPE,bufsize=0) as proc:
            try:
                wait(proc,b'ready')
                result=json.loads(cli('revoke',name))
                assert result['status']=='blocked_busy',result
                denied=sp.run(['scripts/agent',m,'sh','-c','exit 0'],capture_output=True,timeout=30)
                assert denied.returncode==1 and b'Keine aktive' in denied.stderr
                proc.stdin.write(b'a')
                wait(proc,b'blocked')
                fresh=mount(name)
                assert fresh!=m
                proc.stdin.write(b'b')
                wait(proc,b'blocked')
                assert proc.wait(40)==0
                assert (fresh/'src/Allowed.php').read_text()=='changed\n'
            finally:
                if proc.poll() is None: proc.kill()
        cli('cleanup',name)
        print('F06 OK')
        large=src/'src/large'
        large.mkdir()
        for i in range(600): (large/str(i)).touch()
        for i in range(100): (large/f'.env{i}').touch()
        assert sorted(os.listdir(fresh/'src/large'))==sorted(map(str,range(600)))
        rows=[]
        while True:
            page=rpc('tree.list',profile_id=key,path='/src/large',preview=True,offset=len(rows) if not rows else page['next'])['result']
            assert len(page['entries'])<=200
            rows.extend(e['name'] for e in page['entries'])
            if page['next'] is None: break
        assert rows==sorted(map(str,range(600)))
        def loop(i):
            path=fresh/f'src/item{i}'
            tmp=fresh/f'src/tmp{i}'
            for k in range(12):
                tmp.write_text(str(k))
                tmp.replace(path)
                assert path.read_text()==str(k)
        with concurrent.futures.ThreadPoolExecutor(4) as pool:list(pool.map(loop,range(4)))
        print('F08 OK')
        assert before==protected(protected_files)
        assert json.loads(cli('audit',name,'--limit','20'))
    finally:
        for n in names:
            cli('revoke',n)
            cli('cleanup',n)
            cli('profile','delete',n)
        if with_mount: sp.run(['sudo','umount',submount],check=True)
with tempfile.TemporaryDirectory(prefix='scopefs-test-') as base:
    exercise(Path(base))
