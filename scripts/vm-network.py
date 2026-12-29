"""Private TCP 445 endpoint for the Ubuntu demo in OrbStack, no SMB handling."""
import asyncio
import ipaddress
from pathlib import Path
import socket
import struct


def peers():
    # OrbStack forwards the container domain via the gateway. Direct traffic
    # from macOS uses the adjacent bridge address. Reject other containers.
    for row in Path('/proc/net/route').read_text().splitlines()[1:]:
        device, dest, gateway, *_ = row.split()
        if device == 'eth0' and dest == '00000000':
            ip = ipaddress.IPv4Address(struct.pack('<I', int(gateway, 16)))
            if ip.is_private and int(ip) & 255 == 1:
                return {str(ip), str(ip - 1)}
    raise RuntimeError('No private OrbStack gateway')


async def pump(reader, writer):
    while chunk := await reader.read(131072):
        writer.write(chunk)
        await writer.drain()


async def serve():
    allowed = peers()
    active = set()

    async def accept(client, stream):
        upstream = None
        tasks = []
        try:
            if stream.get_extra_info('peername')[0] not in allowed or len(active) >= 64:
                return
            active.add(stream)
            server, upstream = await asyncio.wait_for(
                asyncio.open_connection('host.docker.internal', 1445, family=socket.AF_INET), 5)
            tasks = [asyncio.create_task(pump(client, upstream)),
                     asyncio.create_task(pump(server, stream))]
            await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
        except (OSError, TimeoutError):
            pass
        finally:
            active.discard(stream)
            for task in tasks:
                task.cancel()
            stream.close()
            if upstream:
                upstream.close()
            await asyncio.gather(*tasks, return_exceptions=True)

    async with await asyncio.start_server(accept, socket.gethostbyname(socket.gethostname()), 445) as server:
        print('ScopeFS network ready', flush=True)
        await server.serve_forever()


if __name__ == '__main__':
    asyncio.run(serve())
