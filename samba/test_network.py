"""Network settings tests. No network devices or Samba required."""
import asyncio
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import AsyncMock, Mock, patch

import network

SESSIONS = {"a"*32: "b"*32}


class Settings(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)/'lan.json'

    def write(self, address='192.168.77.1', prefix=24, interface='testlan'):
        self.path.write_text(json.dumps(dict(interface=interface, address=address, prefix=prefix, sessions=SESSIONS)))
        self.path.chmod(0o600)

    def test_private_session_file(self):
        self.assertIsNone(network.selection(self.path))
        self.write()
        name, iface, sessions = network.selection(self.path)
        self.assertEqual(sessions, SESSIONS)
        self.assertEqual(name, 'testlan')
        self.assertEqual(str(iface.network), '192.168.77.0/24')
        self.path.chmod(0o644)
        with self.assertRaises(ValueError):
            network.selection(self.path)
        self.path.chmod(0o600)
        link = self.path.with_suffix('.link')
        link.symlink_to(self.path)
        with self.assertRaises(ValueError):
            network.selection(link)

    def test_no_stale_or_partial_shares(self):
        lan = network.Network(self.path.parent, 1445)
        self.write()
        obj = json.loads(self.path.read_text())
        for invalid in [None, {}, {'a': 'b'}, {'a'*32: None}]:
            self.path.write_text(json.dumps(dict(obj, sessions=invalid)))
            with self.assertRaises(ValueError):
                network.selection(self.path)
        self.write()
        approved = network.selection(self.path)
        for actual in [None, {}, {'a'*32: 'c'*32}, {**SESSIONS, 'd'*32: 'e'*32}]:
            lan.endpoint.write_text(json.dumps(dict(sessions=actual)))
            self.assertFalse(lan.ready(approved))
        lan.endpoint.write_text(json.dumps(dict(sessions=SESSIONS)))
        self.assertTrue(lan.ready(approved))

    def test_private_subnets_only(self):
        for addr, prefix in [('192.168.1.1', 15), ('172.16.0.1', 11), ('10.0.0.1', 7),
                             ('0.0.0.0', 0), ('127.0.0.1', 24), ('192.0.2.1', 24),
                             ('192.168.1.1', True), ('192.168.1.1', 32), ('::1', 24)]:
            with self.subTest(address=addr, prefix=prefix), self.assertRaises(ValueError):
                self.write(addr, prefix)
                network.selection(self.path)


class Listener(unittest.IsolatedAsyncioTestCase):
    async def test_listener_verifies_socket_from_helper(self):
        def give_socket(args, stdout, **kwargs):
            network.socket.send_fds(stdout, [b'S'], [test.fileno()])
            return Mock(returncode=0)
        with network.socket.socket() as test, \
             patch.object(network.subprocess, 'run', side_effect=give_socket):
            test.bind(('127.0.0.1', 0))
            self.assertEqual(network.SMB_PORT, 445)
            with self.assertRaises(OSError):
                network.listener('127.0.0.1')
            with patch.object(network, 'SMB_PORT', test.getsockname()[1]):
                with self.assertRaises(OSError):
                    network.listener('127.0.0.1')
                test.listen()
                with self.assertRaises(OSError):
                    network.listener('192.168.77.1')
                with network.listener('127.0.0.1') as sock:
                    self.assertEqual(sock.getsockname(), test.getsockname())

    async def test_port_busy_then_available(self):
        with tempfile.TemporaryDirectory() as tmp:
            lan = network.Network(Path(tmp), 1445, demo=True)
            lan.endpoint.write_text(json.dumps(dict(sessions=SESSIONS)))
            local = Mock(wait_closed=AsyncMock())
            remote = Mock(wait_closed=AsyncMock())
            lan.listen = AsyncMock(side_effect=[OSError(), local, OSError(), remote])
            with self.assertRaises(OSError):
                await lan.stage(SESSIONS)
            reports = []
            def report(**data):
                reports.append(data)
                if len(reports) == 3:
                    lan.stop.set()
            async def tick(_):
                if len(reports) == 1:
                    await lan.stage(SESSIONS)
            lan.report = report
            with patch.object(network, 'connected', return_value=True), \
                 patch.object(asyncio, 'sleep', side_effect=tick):
                await lan.monitor()
            self.assertEqual([(r['state'], r['address']) for r in reports],
                             [('port_unavailable', '127.0.0.1'),
                              ('port_unavailable', '10.0.2.15'), ('active', '10.0.2.15')])
            for r in reports:
                self.assertEqual(r['sessions'], SESSIONS)
                self.assertEqual(r['port'], 445)
            local.close.assert_called_once()
            remote.close.assert_called_once()

    async def test_session_extension(self):
        with tempfile.TemporaryDirectory() as tmp:
            lan = network.Network(Path(tmp), 1445)
            iface = network.ipaddress.IPv4Interface('10.1.1.1/24')
            lan.active = ('eth0', iface, SESSIONS)
            lan.local = Mock()
            lan.disable = AsyncMock()
            extended = {**SESSIONS, 'c'*32: 'd'*32}
            with patch.object(lan, 'choice', return_value=('eth0', iface, extended)), \
                 patch.object(network, 'connected', return_value=True):
                await lan.stage(extended)
                lan.disable.assert_not_awaited()
                self.assertFalse(lan.authorized(('eth1', iface, extended)))
                self.assertFalse(lan.authorized(('eth0', iface, SESSIONS)))
                await lan.stage({'a'*32: 'e'*32})
                lan.disable.assert_awaited_once()

    async def test_only_while_active_and_connected(self):
        with tempfile.TemporaryDirectory() as tmp:
            lan = network.Network(Path(tmp), 1445)
            states = []
            lan.config.write_text(json.dumps(dict(interface='testlan', address='10.1.1.1', prefix=24, sessions=SESSIONS)))
            lan.config.chmod(0o600)
            def report(**data):
                states.append(data['state'])
                if states == ['waiting']:
                    lan.endpoint.write_text(json.dumps(dict(sessions=SESSIONS)))
                elif states == ['waiting', 'active']:
                    connected.return_value = False
                else:
                    lan.stop.set()
            lan.report = report
            lan.announce = AsyncMock(return_value='ScopeFS')
            server = Mock(wait_closed=AsyncMock())
            lan.target = SESSIONS
            lan.listen = AsyncMock(return_value=server)
            with patch.object(network, 'connected', return_value=True) as connected, \
                 patch.object(asyncio, 'sleep', new=AsyncMock()):
                await lan.monitor()
            self.assertEqual(states, ['waiting', 'active', 'unavailable'])
            self.assertFalse(lan.config.exists())
            lan.listen.assert_awaited_once_with(network.ipaddress.ip_address('10.1.1.1'), lan.accept)
            server.close.assert_called_once()
            server.wait_closed.assert_awaited_once()
            self.assertIsNone(lan.active)

    async def test_one_device_cannot_take_every_place(self):
        async def upstream(reader, writer):
            writer.write(b'S')
            await reader.read()
            writer.close()

        with tempfile.TemporaryDirectory() as tmp:
            backend = await asyncio.start_server(upstream, '127.0.0.1', 0)
            self.addCleanup(backend.close)
            lan = network.Network(Path(tmp), backend.sockets[0].getsockname()[1])
            lan.endpoint.write_text(json.dumps(dict(sessions=SESSIONS)))
            lan.target = SESSIONS
            iface = network.ipaddress.IPv4Interface('127.0.0.1/8')
            lan.active = ('lo', iface, SESSIONS)
            lan.choice = Mock(return_value=lan.active)
            server = await asyncio.start_server(lan.accept, '127.0.0.1', 0)
            writers = []

            async def answer(source):
                reader, writer = await asyncio.open_connection(
                    *server.sockets[0].getsockname(), local_addr=(source, 0))
                writers.append(writer)
                return await asyncio.wait_for(reader.read(1), 3)

            alive = []
            def keep_alive(writer, original=network.keep_alive):
                original(writer)
                alive.append(writer.get_extra_info('socket').getsockopt(
                    network.socket.SOL_SOCKET, network.socket.SO_KEEPALIVE))
            try:
                with patch.object(network, 'CLIENTS_PER_DEVICE', 2), \
                     patch.object(network, 'keep_alive', keep_alive):
                    self.assertEqual([await answer('127.0.0.1') for _ in range(3)],
                                     [b'S', b'S', b''])
                    self.assertEqual(await answer('127.0.0.2'), b'S')
                    writers[0].close()
                    while len(lan.clients) == 3:
                        await asyncio.sleep(0.01)
                    self.assertEqual(await answer('127.0.0.1'), b'S')
                    # The demo sees all its clients behind one gateway.
                    lan.demo = True
                    self.assertEqual(await answer('127.0.0.1'), b'')
                self.assertTrue(len(alive) == 4 and all(alive))
            finally:
                await lan.disconnect(server, lan.clients)
                for writer in writers:
                    writer.transport.abort()

    async def test_revocation_disconnects_open_clients(self):
        # Real sockets on purpose. Since Python 3.12 wait_closed() also waits
        # for established connections, which a mocked server cannot show.
        async def upstream(reader, writer):
            try:
                if await reader.read(1) == b'!':
                    writer.write(bytes(32 << 20))
                await reader.read()
            except ConnectionError:
                pass
            writer.close()

        async def finish(lan):
            lan.stop.set()
            await lan.monitor()

        async def withdraw(lan):
            await lan.stage({})

        backend = await asyncio.start_server(upstream, '127.0.0.1', 0)
        self.addCleanup(backend.close)
        for local, end in [(True, withdraw), (True, finish), (False, finish)]:
            for request in (b'?', b'!'):
                with self.subTest(local=local, end=end.__name__, request=request), \
                     tempfile.TemporaryDirectory() as tmp:
                    lan = network.Network(Path(tmp), backend.sockets[0].getsockname()[1])
                    lan.endpoint.write_text(json.dumps(dict(sessions=SESSIONS)))
                    lan.target = SESSIONS
                    callback = lan.accept_local if local else lan.accept
                    server = await asyncio.start_server(callback, '127.0.0.1', 0)
                    if local:
                        lan.local = server
                    else:
                        lan.server = server
                        iface = network.ipaddress.IPv4Interface('127.0.0.1/8')
                        lan.active = ('lo', iface, SESSIONS)
                        lan.choice = Mock(return_value=lan.active)
                    reader, writer = await asyncio.open_connection(
                        *server.sockets[0].getsockname(), limit=1024)
                    try:
                        # An idle client and one that stops reading a transfer.
                        writer.write(request)
                        await writer.drain()
                        clients = lan.locals if local else lan.clients
                        while not clients:
                            await asyncio.sleep(0.01)
                        await asyncio.sleep(0.2)
                        await asyncio.wait_for(end(lan), 3)
                        self.assertFalse(clients)
                        self.assertFalse(server.is_serving())
                    finally:
                        writer.transport.abort()


if __name__ == '__main__':
    unittest.main()
