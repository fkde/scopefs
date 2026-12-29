#!/usr/bin/python3
"""Mount active ScopeFS demo projects for Finder and native folder pickers."""
import argparse
import fcntl
from pathlib import Path
import json
import os
import re
import subprocess as sp
import sys
from urllib.parse import quote, unquote

ROOT = Path(__file__).resolve().parents[1]
VM = ROOT / '.vm'
BASE = Path.home() / 'ScopeFS'
def demo_host():
    result = sp.run([ROOT/'scripts/vm-ip'], text=True, stdout=sp.PIPE, timeout=20)
    if result.returncode:
        raise SystemExit('Bitte die ScopeFS-Demo mit Netzwerk starten.')
    return result.stdout.strip()

# Fetch the scoped credentials from the authenticated demo only. Never use
# the personal owner account for a project or put passwords in URLs or argv.
GUEST = r'''
import json, os, socket, sys
from pathlib import Path
if socket.gethostname() != 'scopefs-demo' or Path.home() != Path('/home/demo'):
    sys.exit(1)
root = Path(os.environ["XDG_RUNTIME_DIR"]) / 'scopefs'
def request(method, **params):
    with socket.socket(socket.AF_UNIX) as s:
        s.settimeout(10)
        s.connect(str(root / 'control.sock'))
        s.sendall(json.dumps(dict(id='mac', v=1, method=method, params=params)).encode()+b'\n')
        return json.loads(s.makefile('rb').readline())['result']

if not (root / 'orb-network').is_file():
    sys.exit(1)
server = json.loads((root / 'platform.json').read_text())
items = []
for session in request('session.list'):
    key = session['profile_id']
    if key not in server['projects']:
        continue
    user = server['projects'][key]
    if session['status'] != 'active' or server['sessions'][key] != session['session_id']:
        sys.exit(1)
    access = request('share.credentials', profile_id=key)
    if user != access['user'] or not access['locked'] or user == server['owner']:
        sys.exit(1)
    items.append((user,server['links'][key],access['password'],session['mode']))
if len(items) != len(server['projects']) or not items:
    sys.exit(1)
print(json.dumps(items))
'''

# mount_smbfs prompts on a terminal. Give each share a separate session (-s)
# and answer its password prompt over a private pty. No transcript is kept.
LOGIN = r'''
log_user 0
set timeout 25
fconfigure stdin -encoding binary -translation lf
if {[gets stdin secret] < 1} {exit 1}
spawn -noecho /sbin/mount_smbfs -s -o $env(flags) $env(remote) $env(here)
expect {
    -glob "*assword for $env(host):*" {
      after 300
      fconfigure $spawn_id -encoding binary -translation binary
      puts -nonewline $spawn_id "$secret\r"
      flush $spawn_id
    }
    eof {exit [lindex [wait] 3]}
    timeout {exit 3}
}
unset secret
expect {
    timeout {exit 4}
    eof {exit [lindex [wait] 3]}
}
'''


def projects():
    if not (VM/'monitor').is_socket() or not (VM/'shares').is_file():
        raise SystemExit('Bitte die ScopeFS-Demo mit Freigaben starten.')
    cmd = ['/usr/bin/ssh', '-T', '-F', '/dev/null', '-i', VM/'key',
           '-o', 'IdentitiesOnly=yes', '-o', 'BatchMode=yes',
           '-o', 'StrictHostKeyChecking=yes', '-o', 'UserKnownHostsFile='+str(VM/'known_hosts'),
           '-o', 'ConnectTimeout=6', '-p', '22491', 'demo@127.0.0.1', 'python3 -I -']
    info = sp.run(cmd, input=GUEST, text=True, stdout=sp.PIPE, stderr=sp.DEVNULL, timeout=30)
    if info.returncode:
        raise SystemExit('Die Demo ist noch nicht bereit. Bitte die Freigaben in ScopeFS prüfen.')
    host = demo_host()
    rows = {}
    prefix = 'smb://127.0.0.1/'  # canonical Linux URL, independent of the Mac transport
    for user, url, password, mode in json.loads(info.stdout):
        name = unquote(url[len(prefix):])
        if (not url.startswith(prefix) or not re.fullmatch(r'[\w .-]+', name)
                or name != name.strip(' .') or not name or name in rows
                or not re.fullmatch(r'[a-z][a-z0-9_-]{0,30}', user)
                or not password or len(password.encode('utf-8')) > 96
                or re.search(r'[\x00-\x1f\x7f-\x9f]', password)
                or mode not in ('read_only', 'direct')):
            raise SystemExit('Ungültige Projektfreigabe.')
        rows[name] = ('//'+user+'@'+host+'/'+quote(name), password, mode)
    return rows


def mounted(path):
    marker = ' on '+str(path)+' (smbfs,'
    for row in sp.check_output(['/sbin/mount'], text=True).splitlines():
        if marker in row:
            return row.split(marker,1)[0]
    return None


def attach(path, row):
    remote, password, mode = row
    if path.is_symlink():
        raise SystemExit(f'Kein Einbinden über einen symbolischen Link möglich: {path}')
    current = mounted(path)
    if current:
        if unquote(current) != unquote(remote):
            raise SystemExit(f'Anderes Volume an diesem Pfad. Bitte im Finder prüfen: {path}')
        # A disconnected mount can still have a mount-table entry. Never
        # cover it up or disconnect someone else's open files automatically.
        try:
            with os.scandir(path) as entries:
                next(entries, None)
        except OSError:
            raise SystemExit(f'{path.name} antwortet nicht. Bitte im Finder auswerfen und erneut öffnen.')
        return False
    path.mkdir(mode=0o700, exist_ok=True)
    if path.stat().st_uid != os.getuid() or any(path.iterdir()) or path.is_mount():
        raise SystemExit(f'Der lokale Ordner ist belegt: {path}')
    # Keep the actual directory visible in ~/ScopeFS, without advertising a
    # second Finder server/volume item that prompts the user to reconnect.
    flags = 'nodev,nosuid,noexec,soft,sessionencrypt,nobrowse'
    if mode == 'read_only':
        flags += ',ro'
    result = sp.run(['/usr/bin/expect', '-c', LOGIN], input=password+'\n', text=True,
                    env=dict(os.environ, host=remote.split("@", 1)[1].split("/", 1)[0], remote=remote, here=str(path), flags=flags),
                    stdout=sp.DEVNULL, timeout=60)
    if result.returncode or unquote(mounted(path) or '') != unquote(remote):
        raise SystemExit(f'{path.name} konnte nicht verbunden werden (Status {result.returncode}). Bitte die Freigabe prüfen.')
    return True


def eject(name, *, base=BASE):
    if not re.fullmatch(r'[\w .-]+', name) or name != name.strip(' .'):
        raise SystemExit('Bitte nur den Namen eines Projekts angeben.')
    path = base/name
    remote = mounted(path)
    if not remote or not re.fullmatch(r'//[a-z][a-z0-9_-]{0,30}@'+re.escape(demo_host()+'/'+name),
                                      unquote(remote)):
        raise SystemExit(f'Kein ScopeFS-Projekt unter {path} verbunden.')
    if sp.run(['/sbin/umount', path]).returncode:
        raise SystemExit('Bitte offene Dateien schließen und erneut versuchen.')
    print('Getrennt', path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--no-open', action='store_true')
    parser.add_argument('--eject', metavar='PROJEKT', help='Nur dieses Projekt vom Mac trennen')
    args = parser.parse_args()
    if sys.platform != 'darwin':
        raise SystemExit('Nur für die Mac-Demo.')
    os.umask(0o077)
    if not VM.is_dir():
        raise SystemExit('Bitte die ScopeFS-Demo starten.')
    lock = (VM / 'projects.lock').open('a')
    fcntl.flock(lock, fcntl.LOCK_EX)
    if BASE.is_symlink() or BASE.is_mount():
        raise SystemExit('Bitte den Ordner ~/ScopeFS prüfen.')
    BASE.mkdir(mode=0o700, exist_ok=True)
    if BASE.stat().st_uid != os.getuid():
        raise SystemExit('Der Ordner ~/ScopeFS gehört einem anderen Benutzer.')
    if args.eject is not None:
        return eject(args.eject)
    shares = projects()
    for name in sorted(shares):
        path = BASE / name
        created = attach(path, shares[name])
        print('Verbunden' if created else 'Bereits verbunden', path, flush=True)
    if not args.no_open:
        sp.run(['/usr/bin/open', BASE], check=True)
    print('Im Ordnerdialog mit ⌘⇧G direkt zum Projektpfad gehen. „Verbinden als“ wechselt das Konto.')
    print('Die Ordner bleiben verbunden. Zum Trennen im Terminal diesen Starter mit --eject und dem Projektnamen aufrufen.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, sp.SubprocessError, ValueError):
        raise SystemExit('Die Verbindung ist nicht verfügbar. Bitte die Demo und die aktiven Freigaben prüfen.')
