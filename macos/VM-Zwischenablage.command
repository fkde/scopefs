#!/usr/bin/python3
"""Share only new text copied in this local demo, until the SSH session ends."""
import argparse
import base64
import fcntl
import os
from pathlib import Path
import re
import select
import subprocess
import time

from AppKit import NSPasteboard, NSPasteboardItem, NSPasteboardTypeString
from objc import autorelease_pool

scripts = Path(__file__).resolve().parent
vm = scripts.parent / '.vm'
lock_path = vm / 'clipboard.lock'
autostart = vm / 'clipboard-autostart'


class Destination:
    def __init__(self, board):
        self.board = board
        self.secret = None
        self.deadline = 0

    def expire(self, force=False):
        if self.secret is not None and (force or time.monotonic() >= self.deadline):
            # Never erase anything the Mac user copied in the meantime.
            if self.board.changeCount() == self.secret:
                self.board.clearContents()
            self.secret = None

    def put(self, text, password=False):
        item = NSPasteboardItem.alloc().init()
        item.setString_forType_(text, NSPasteboardTypeString)
        password = password or re.fullmatch('[a-f0-9]{32}', text) is not None
        if password:
            item.setData_forType_(b'', 'org.nspasteboard.ConcealedType')
            item.setData_forType_(b'', 'org.nspasteboard.TransientType')
        self.board.clearContents()
        if not self.board.writeObjects_([item]):
            raise SystemExit('macOS konnte den Text nicht übernehmen.')
        self.secret = self.board.changeCount() if password else None
        self.deadline = time.monotonic() + 30


def receive(proc, target, active, testing):
    buf = b''
    started = False
    while active():
        target.expire()
        if not select.select([proc.stdout], [], [], 0.4)[0]:
            continue
        chunk = os.read(proc.stdout.fileno(), 65536)
        if not chunk:
            if not started or proc.wait() != 0:
                raise ConnectionError('Verbindung zur VM beendet. Ist der Desktop gestartet?')
            return
        buf += chunk
        while b'\n' in buf:
            line, buf = buf.split(b'\n', 1)
            if line == b'READY':
                started = True
                if not testing:
                    print('Aktiv bis zum Ausschalten der VM. Ubuntu → Mac, nur neuer Text. '
                          'Mit Ctrl+C beenden.', flush=True)
            elif started and line.startswith((b'TEXT ', b'SECRET ')):
                try:
                    text = base64.b64decode(line.split(b' ', 1)[1], validate=True).decode('utf-8')
                except ValueError:
                    continue
                if text and len(text) <= 1024 * 1024:
                    with autorelease_pool():
                        target.put(text, line.startswith(b'SECRET '))
        if len(buf) > 1500000:
            raise SystemExit('Zu große Nachricht aus der Demo.')


def run(testing, parent=None):
    if testing:
        return session(True, lambda: True)
    with lock_path.open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print('Die Übertragung ist schon aktiv.')
            return

        def active():
            return os.fstat(lock.fileno()).st_nlink and (
                parent is None or (os.getppid() == parent and parent > 1 and autostart.is_file()))

        # The GUI and sshd become ready separately. Reconnect after a guest
        # reboot, but never outlive this particular QEMU process or --stop.
        while active():
            try:
                session(False, active)
            except ConnectionError as error:
                if parent is None:
                    raise SystemExit(str(error))
            if parent is None:
                return
            time.sleep(2)


def session(testing, active):
    board = NSPasteboard.pasteboardWithUniqueName() if testing else NSPasteboard.generalPasteboard()
    target = Destination(board)
    source = (scripts / 'vm-clipboard-guest.py').read_bytes()
    # Send only the helper over stdin. Keeping stdin open lets the guest
    # notice immediately when this process exits, even without another copy.
    remote = ('NO_AT_BRIDGE=1 DISPLAY=:0 XAUTHORITY="$HOME/.Xauthority" python3 -I -u -c '
              f"'import sys; exec(sys.stdin.buffer.read({len(source)}))'")
    if testing:
        remote += ' --test'
    cmd = ['/usr/bin/ssh', '-T', '-F', '/dev/null', '-i', vm / 'key',
           '-o', 'IdentitiesOnly=yes', '-o', 'BatchMode=yes',
           '-o', 'StrictHostKeyChecking=yes', '-o', f'UserKnownHostsFile={vm / "known_hosts"}',
           '-o', 'ConnectTimeout=6', '-o', 'ServerAliveInterval=10',
           '-p', '22491', 'demo@127.0.0.1', remote]
    with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        try:
            proc.stdin.write(source)
            proc.stdin.flush()
            receive(proc, target, active, testing)
            if testing:
                assert board.stringForType_(NSPasteboardTypeString) == 'ScopeFS · Grüße\nZeile 2 🐧'
                target.put('ScopeFS · test', True)
                target.expire(force=True)
                assert board.stringForType_(NSPasteboardTypeString) is None
                target.put('b' * 32)
                board.clearContents()
                board.setString_forType_('Mac', NSPasteboardTypeString)
                target.expire(force=True)
                assert board.stringForType_(NSPasteboardTypeString) == 'Mac'
                print('Isolated X11 → macOS text, password expiry and local copy protection OK')
        finally:
            target.expire(force=True)
            if testing:
                board.releaseGlobally()
            proc.stdin.close()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.terminate()


if __name__ == '__main__':
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--test', action='store_true')
    mode.add_argument('--stop', action='store_true')
    mode.add_argument('--autostart', choices=['on', 'off'])
    mode.add_argument('--vm-pid', type=int, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.autostart == 'on':
        autostart.touch(mode=0o600)
        print('Automatischer Start für diese grafische Demo aktiviert.')
    elif args.autostart == 'off':
        autostart.unlink(missing_ok=True)
        lock_path.unlink(missing_ok=True)
        print('Übertragung und automatischer Start deaktiviert.')
    elif args.stop:
        lock_path.unlink(missing_ok=True)
    else:
        try:
            run(args.test, args.vm_pid)
        except KeyboardInterrupt:
            pass
