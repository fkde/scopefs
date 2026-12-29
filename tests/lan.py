"""Run in the disposable Manjaro VM with a private testlan/peer veth pair.

As the test user run 'start', then 'client' in the peer network namespace,
then 'stop' in the original namespace. Both use the same test account so the
client harness can disable the listener during the open-connection check.
"""
import contextlib
import json
import os
from pathlib import Path
import socket
import sys
import subprocess
import tempfile

from agent_platform import request
from volumes import call, wait_until

assert __debug__ and os.environ.get('SCOPEFS_TEST_LAN') == '1'
state = Path(os.environ['XDG_RUNTIME_DIR'])/'scopefs/lan-state.json'
choice = state.with_name('lan.json')
endpoint = state.with_name('platform.json')
server = '192.168.77.1'
address = server, 445

def selection():
    return dict(interface='testlan', address=server, prefix=24,
                sessions=json.loads(endpoint.read_text())['sessions'])


def report():
    return json.loads(state.read_text()) if state.exists() else {}


def mount(root, name, previous=None):
    path = root/name
    path.mkdir()
    (path/'project.txt').write_text(name)
    (path/'.env').write_text('hidden')
    profile = dict(schema=1, name=name, source=str(path), mode='read_only',
                   rules=[dict(path='/', scope='subtree', visible='allow', read='allow')])
    item = call('profile.save', profile=profile, with_access=True)
    assert item['configured']
    row, = call('share.start', projects=[dict(profile_id=item['id'],expected_revision=1)],
                extend_network=previous)
    return row


@contextlib.contextmanager
def hold_port(host):
    parent, child = socket.socketpair()
    with parent, child:
        subprocess.run(['/usr/lib/scopefs/bind445', host], stdout=child, check=True)
        child.close()
        _, fds, _, _ = socket.recv_fds(parent, 1, 1)
        assert len(fds) == 1
        with socket.socket(fileno=fds[0]) as blocker:
            assert blocker.getsockname() == (host, 445)
            yield


def start():
    assert not choice.exists() and not call('session.list') and not call('profile.list')
    wait_until(lambda: not endpoint.exists())
    assert socket.if_nametoindex('testlan')
    with socket.socket() as test:
        assert test.connect_ex(address) != 0
    root = Path(tempfile.mkdtemp(prefix='scopefs-test-lan-', dir=Path.home()))
    with hold_port('127.0.0.1'):
        mount(root, 'Alpha')
        wait_until(lambda: report().get('state') == 'port_unavailable', 180)
        assert report()['address'] == '127.0.0.1' and not endpoint.exists()
    wait_until(lambda: endpoint.exists() and
               len(json.loads(endpoint.read_text())['projects']) == 1, 180)
    assert report()['state'] == 'local'
    print('Local port conflict reported, no alternate URL, automatic retry succeeded')
    with socket.socket() as test:
        assert test.connect_ex(address) != 0
    with hold_port(server):
        call('network.set',network=selection(),sessions=selection()['sessions'])
        wait_until(lambda: report().get('state') == 'port_unavailable', 20)
        assert report()['port'] == 445 and report()['sessions'] == selection()['sessions']
        with socket.create_connection(('127.0.0.1', 445), timeout=5):
            pass
    wait_until(lambda: report().get('state') == 'active')
    assert report().get('name') == 'ScopeFS' and report()['port'] == 445
    print('LAN port conflict reported, local access retained, retry on 445 succeeded')
    key = call('profile.get', name='Alpha')['id']
    access = call('share.credentials', profile_id=key)
    code, out = request(access['user'], access['password'], '//'+server+'/Alpha',
                        '-c', 'ls; get project.txt /tmp/read')
    assert not code and 'project.txt' in out and '.env' not in out, out
    print('Encrypted read using the LAN IP on the Linux server itself OK')
    print('Local only by default, first volume online, ScopeFS announced')


def client():
    from zeroconf import Zeroconf, IPVersion
    service = '_smb._tcp.local.'
    assert socket.if_nametoindex('peer')
    with Zeroconf(interfaces=['192.168.77.2'], ip_version=IPVersion.V4Only) as zc:
        info = zc.get_service_info(service, 'ScopeFS.' + service, timeout=15000)
        assert info and info.server == "scopefs.local." and info.port == 445 and info.parsed_addresses() == [server], info
    print('Independent peer resolved ScopeFS via mDNS at 192.168.77.1:445')
    for port in (1445, 24449):
        with socket.socket() as test:
            test.settimeout(3)
            assert test.connect_ex((server, port)) != 0
    with socket.create_connection(address, timeout=6, source_address=('192.168.78.2',0)) as denied:
        assert denied.recv(1) == b''
    print('Client outside the selected subnet disconnected')
    # Exercise the same ordering as the GUI. A client on the first volume
    # must stay connected while a new FUSE mount propagates and Samba reloads.
    with socket.create_connection(address, timeout=10) as held:
        old = selection()
        root = Path(call('profile.get', name='Alpha')['profile']['source']).parent
        assert root.parent == Path.home() and root.name.startswith('scopefs-test-lan-')
        added = mount(root, 'Gamma', old)
        old['sessions'][added['profile_id']] = added['session_id']
        wait_until(lambda: report().get('sessions') == old['sessions'], 90)
        assert selection() == old
        held.settimeout(0.6)
        try:
            held.recv(1)
            raise AssertionError('TCP connection lost during extension')
        except TimeoutError:
            pass
    print('Existing TCP connection retained while adding the second volume')
    owner = call('share.credentials', profile_id='')
    code, out = request(owner['user'], owner['password'], '//'+server+'/Volumes', '-c',
                        'ls; get Alpha/project.txt /tmp/read; get Gamma/project.txt /tmp/added')
    assert not code and 'Alpha' in out and 'Gamma' in out, out
    key = call('profile.get', name='Alpha')['id']
    access = call('share.credentials', profile_id=key)
    user = json.loads(endpoint.read_text())['projects'][key]
    code, out = request(user, access['password'], '//'+server+'/Alpha',
                        '-c', 'ls; get project.txt /tmp/read')
    assert not code and 'project.txt' in out and '.env' not in out, out
    code, out = request(user, access['password'], '//'+server+'/Gamma', '-c', 'ls')
    assert code and 'ACCESS_DENIED' in out, out
    print('Encrypted LAN overview, volume-specific read and account separation OK')
    assert json.loads(choice.read_text()) == selection()
    with socket.create_connection(address, timeout=10) as test:
        assert test.getsockname()[0] == '192.168.77.2'
        test.settimeout(0.6)
        try:
            test.recv(1)
            raise AssertionError('Socket closed before LAN was disabled')
        except TimeoutError:
            pass
        test.settimeout(10)
        call('network.set',network=None,sessions=selection()['sessions'])
        assert test.recv(1) == b''
    wait_until(lambda: report()['state'] == 'local')
    with socket.socket() as test:
        assert test.connect_ex(address) != 0
    assert len(call('session.list')) == 2
    print('LAN off closes existing and new connections, local sessions retained')


def stop():
    if choice.exists():
        assert json.loads(choice.read_text()) == selection()
        call('network.set',network=None,sessions=selection()['sessions'])
    rows = call('profile.list')
    for row in rows:
        assert row['name'] in ('Alpha', 'Gamma')
        src = Path(call('profile.get', profile_id=row['id'])['profile']['source'])
        assert src.parent.parent == Path.home() and src.parent.name.startswith('scopefs-test-lan-')
    def stop_shares():
        return json.loads(subprocess.check_output(
            ['scopefsctl', 'revoke-shares', '--json']))['revoked']

    before = len(call('session.list'))
    assert before == 2 and stop_shares() == before
    wait_until(lambda: not call('session.list'))
    assert stop_shares() == 0
    print('Desktop shortcut command stopped both shares, repeated call OK')
    for row in rows:
        call('profile.delete', profile_id=row['id'], expected_revision=1)
    print('LAN test sessions stopped')


if __name__ == '__main__':
    {'start':start, 'client':client, 'stop':stop}[sys.argv[1]]()
