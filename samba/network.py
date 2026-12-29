"""Publish the local SMB server on one private IPv4 subnet for a GUI session."""
import asyncio
import ipaddress
import json
import os
import re
import socket
import stat
import subprocess
import threading
import time


PRIVATE = tuple(map(ipaddress.ip_network, ('10.0.0.0/8', '172.16.0.0/12', '192.168.0.0/16')))
SERVICE = '_smb._tcp.local.'
SMB_PORT = 445
CLIENTS = 64
# A device needs only a few connections and must not occupy every place.
CLIENTS_PER_DEVICE = 16


def listener(address):
    # No capability is applied to Python, Podman, Samba or a user service.
    parent, child = socket.socketpair()
    with parent, child:
        result = subprocess.run(['/usr/lib/scopefs/bind445', str(address)], stdout=child,
                                stdin=subprocess.DEVNULL, timeout=5)
        child.close()
        if result.returncode:
            raise OSError('TCP 445 ist belegt oder nicht verfügbar')
        _, fds, _, _ = socket.recv_fds(parent, 1, 1)
        if len(fds) != 1:
            raise OSError('TCP 445 konnte nicht geöffnet werden')
        sock = socket.socket(fileno=fds[0])
        try:
            if (sock.getsockname() != (str(address), SMB_PORT) or
                    not sock.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN)):
                raise OSError('Unerwarteter TCP-Listener für ScopeFS')
            return sock
        except BaseException:
            sock.close()
            raise


def keep_alive(writer):
    # A sleeping or unplugged device never says goodbye. Samba only sees this
    # proxy, so without a check its place would stay occupied for good.
    sock = writer.get_extra_info('socket')
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPIDLE, 60)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPINTVL, 15)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_KEEPCNT, 4)


def extends(previous, current):
    return (previous and current and previous[:2] == current[:2]
            and previous[2].items() <= current[2].items())


def selection(path):
    """A missing file means local only. Never widen a missing or invalid choice."""
    try:
        meta = path.lstat()
    except FileNotFoundError:
        return None
    if (not stat.S_ISREG(meta.st_mode) or meta.st_uid != os.getuid()
            or meta.st_mode & 0o077 or meta.st_size > 65536):
        raise ValueError('Ungültige Netzwerkauswahl')
    obj = json.loads(path.read_text())
    if not isinstance(obj, dict):
        raise ValueError('Ungültige Netzwerkauswahl')
    name, address, prefix = obj.get('interface'), obj.get('address'), obj.get('prefix')
    if not isinstance(name, str) or not name or not isinstance(address, str) or type(prefix) is not int:
        raise ValueError('Netzwerk fehlt')
    iface = ipaddress.IPv4Interface(f'{address}/{prefix}')
    if not any(iface.network.subnet_of(net) for net in PRIVATE) or prefix > 30:
        raise ValueError('Kein privates LAN')
    sessions = obj.get('sessions')
    if not isinstance(sessions, dict) or not sessions or not all(
            isinstance(v, str) and re.fullmatch('[0-9a-f]{32}', v)
            for pair in sessions.items() for v in pair):
        raise ValueError('Ungültige Sitzungen')
    return name, iface, sessions


def connected(name, iface):
    from ifaddr import get_adapters
    return any(adapter.name == name and addr.ip == str(iface.ip)
               and addr.network_prefix == iface.network.prefixlen
               for adapter in get_adapters() for addr in adapter.ips if addr.is_IPv4)


class Network:
    """The proxy only forwards encrypted SMB bytes to ScopeFS on loopback.

    Additions on the same approved network can retain established clients.
    A revoked session or a different interface always disconnects them.
    """
    def __init__(self, runtime, port, demo=False):
        self.demo = demo
        self.config = runtime / 'lan.json'
        self.status = runtime / 'lan-state.json'
        self.endpoint = runtime / 'platform.json'
        self.port = port
        self.stop = threading.Event()
        self.thread = threading.Thread(target=lambda: asyncio.run(self.monitor()),
                                       name='ScopeFS LAN', daemon=True)
        self.reported = None
        self.last = 0
        self.clients = {}
        self.locals = {}
        self.server = self.discovery = self.active = None
        self.local = self.loop = self.target = None
        self.local_blocked = False
        self.started = threading.Event()
        self.name = ''

    def choice(self):
        if not self.demo:
            return selection(self.config)
        # Only the marked, isolated QEMU image. User networking delivers
        # loopback forwards via its virtual gateway, even after guest reboot.
        if self.target:
            return 'enp0s2', ipaddress.IPv4Interface('10.0.2.15/24'), self.target
        return None

    def prepare(self, sessions):
        if not self.started.wait(5) or not self.thread.is_alive():
            raise OSError('SMB-Netzwerkdienst nicht verfügbar')
        asyncio.run_coroutine_threadsafe(self.stage(sessions), self.loop).result(timeout=12)

    async def stage(self, sessions):
        # Called BEFORE publishing a new share. An existing connection may
        # only survive an extension approved for the exact same network.
        self.target = sessions
        self.local_blocked = False
        if sessions and not self.local:
            try:
                self.local = await self.listen('127.0.0.1', self.accept_local)
            except (OSError, subprocess.SubprocessError):
                self.local_blocked = True
                raise
        if not sessions and self.local:
            await self.disconnect(self.local, self.locals)
            self.local = None
        if self.active:
            choice = self.choice()
            if not self.authorized(choice) or not connected(*choice[:2]):
                await self.disable()

    def authorized(self, choice):
        return bool(extends(self.active, choice) and self.target
                    and self.active[2].items() <= self.target.items() <= choice[2].items())

    async def listen(self, ip, callback):
        sock = listener(ip)
        try:
            return await asyncio.start_server(callback, sock=sock)
        except BaseException:
            sock.close()
            raise

    def ready(self, choice):
        # A stale request or a partially started batch must never publish a
        # new set of shares, even when the profile names and ports match.
        if not choice:
            return False
        try:
            server = json.loads(self.endpoint.read_text())
        except FileNotFoundError:
            return False
        return (isinstance(server, dict) and server.get('sessions') == choice[2]
                and (self.target is None or self.target == choice[2]))

    def start(self):
        self.thread.start()

    def close(self):
        self.stop.set()
        self.thread.join(timeout=8)

    async def accept_local(self, reader, writer):
        await self.accept(reader, writer, local=True)

    async def accept(self, reader, writer, local=False):
        async def copy(source, destination):
            while chunk := await source.read(65536):
                destination.write(chunk)
                await destination.drain()

        clients = self.locals if local else self.clients
        own = asyncio.current_task()
        peer = writer.get_extra_info('peername')
        upstream = None
        tasks = []
        try:
            if (not self.target or not peer or len(clients) >= CLIENTS
                    or not self.endpoint.exists()):
                return
            if local:
                if peer[0] != '127.0.0.1':
                    return
            elif (not self.active
                    or (self.demo and peer[0] != "10.0.2.2")
                    or ipaddress.ip_address(peer[0]) not in self.active[1].network
                    or not self.ready(self.active) or self.choice() != self.active):
                return
            # Every client of the demo arrives through the same gateway.
            elif (not self.demo
                    and list(clients.values()).count(peer[0]) >= CLIENTS_PER_DEVICE):
                return
            clients[own] = peer[0]
            keep_alive(writer)
            source, upstream = await asyncio.wait_for(
                asyncio.open_connection('127.0.0.1', self.port), timeout=3)
            tasks = [asyncio.create_task(copy(reader, upstream)),
                     asyncio.create_task(copy(source, writer))]
            await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        except (ValueError, OSError, asyncio.TimeoutError):
            pass
        except asyncio.CancelledError:
            # A stalled client may never read what is still buffered for it.
            writer.transport.abort()
            raise
        finally:
            clients.pop(own, None)
            for task in tasks:
                task.cancel()
            if upstream:
                upstream.close()
            writer.close()
            await asyncio.gather(*tasks, return_exceptions=True)

    async def disconnect(self, server, clients):
        # Since Python 3.12 wait_closed() also waits for open connections.
        # End them first, otherwise a single idle client blocks revocation.
        server.close()
        pending = tuple(clients)
        for task in pending:
            task.cancel()
        await asyncio.gather(*pending, return_exceptions=True)
        await server.wait_closed()

    async def disable(self):
        self.active = None
        if self.server:
            await self.disconnect(self.server, self.clients)
            self.server = None
        if self.discovery:
            discovery, self.discovery = self.discovery, None
            await discovery.async_close()

    async def announce(self, ip):
        from zeroconf import IPVersion, ServiceInfo
        from zeroconf.asyncio import AsyncZeroconf
        self.discovery = AsyncZeroconf(interfaces=[str(ip)], ip_version=IPVersion.V4Only)
        info = ServiceInfo(SERVICE, 'ScopeFS.' + SERVICE, addresses=[ip.packed],
                           port=SMB_PORT, server='scopefs.local.')
        await self.discovery.async_register_service(info, allow_name_change=False)
        return info.name[:-len(SERVICE)-1]

    def report(self, **state):
        now = time.monotonic()
        if self.reported == state and now - self.last < 2:
            return
        tmp = self.status.with_suffix('.tmp')
        tmp.write_text(json.dumps(state))
        tmp.replace(self.status)
        self.reported, self.last = state, now

    async def monitor(self):
        self.loop = asyncio.get_running_loop()
        self.started.set()
        try:
            while not self.stop.is_set():
                try:
                    choice = None if self.local_blocked else self.choice()
                    ready = self.ready(choice)
                    available = choice and connected(*choice[:2])
                    if self.active and (not available or not self.endpoint.exists()
                                        or not self.authorized(choice)):
                        await self.disable()
                    if self.local_blocked:
                        self.report(state='port_unavailable', address='127.0.0.1',
                                    port=SMB_PORT, sessions=self.target)
                    elif not choice:
                        self.report(state='local')
                    elif not available:
                        # Losing an interface invalidates consent. A return to a
                        # different network with the same address needs a new choice.
                        if not self.demo and selection(self.config) == choice:
                            self.config.unlink(missing_ok=True)
                        self.report(state='unavailable')
                    elif not ready:
                        self.report(state='waiting')
                    else:
                        iface = choice[1]
                        if not self.server:
                            try:
                                self.server = await self.listen(iface.ip, self.accept)
                            except (OSError, subprocess.SubprocessError):
                                self.report(state='port_unavailable', address=str(iface.ip),
                                            port=SMB_PORT, interface=choice[0],
                                            prefix=iface.network.prefixlen, sessions=choice[2])
                                await asyncio.sleep(2)
                                continue
                            self.active = choice
                            try:
                                self.name = '' if self.demo else await self.announce(iface.ip)
                            except Exception:
                                # A missing mDNS responder must not hide a working direct URL.
                                self.name = ''
                        self.active = choice
                        self.report(state='active', name=self.name, address=str(iface.ip), port=SMB_PORT,
                                    interface=choice[0], prefix=iface.network.prefixlen, sessions=choice[2])
                except (ImportError, ValueError, OSError):
                    await self.disable()
                    self.report(state='error')
                await asyncio.sleep(0.7)
        finally:
            await self.disable()
            if self.local:
                self.target = None
                await self.disconnect(self.local, self.locals)
            self.status.unlink(missing_ok=True)
