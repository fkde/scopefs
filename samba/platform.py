"""Initialise Samba or append shares to the live, rootless server."""
import json
import os
from pathlib import Path
import re
import subprocess as sp
import sys

os.umask(0o077)
data = json.load(sys.stdin)
with open(os.devnull, 'rb') as null:
    os.dup2(null.fileno(), sys.stdin.fileno())
path = Path('/etc/samba/smb.conf')
template = Path('/run/scopefs.template')
adding = sys.argv[1:] == ['--add']
if not adding:
    template.write_text(path.read_text())
base, sep, section = template.read_text().partition('[workspace]')
if not sep:
    raise ValueError('Missing share template')
base = base.replace('netbios name = SCOPEFS', 'netbios name = SCOPEFS\n   server string = ScopeFS')
# Older bundled images disabled oplocks but retained Samba's level II default.
section = section.replace('   oplocks = no', '   oplocks = no\n   level2 oplocks = no')
exports = Path('/exports')
views = exports/'.views'


def account(name, password):
    if not re.fullmatch('[a-z][a-z0-9_-]{0,30}', name):
        raise ValueError('Invalid account')
    # Existing users retain both their password and SID across reloads.
    if name not in existing:
        sp.run(['useradd', '--no-user-group', '--no-create-home', '--shell', '/usr/sbin/nologin', name], check=True)
        sp.run(['smbpasswd', '-s', '-a', name], input=(password+'\n')*2, text=True,
               stdout=sp.DEVNULL, check=True)
    info = sp.check_output(['pdbedit', '-L', '-v', '-u', name], text=True)
    return next(s.split(':',1)[1].strip() for s in info.splitlines() if s.startswith('User SID:'))


owner_name = data['owner_user']
logins = {}
for item in data['volumes']:
    user, password = item['user'], item['password']
    if user == owner_name or logins.setdefault(user, password) != password:
        raise ValueError('Conflicting SMB accounts')
    if not re.fullmatch('[a-f0-9]{32}', item['session']) or not os.path.ismount(views/item['session']):
        raise ValueError('Missing filtered view')
    if not re.fullmatch(r'[\w-][\w .-]*', item['name']):
        raise ValueError('Invalid share name')

if not adding:
    path.write_text(base)
existing = {row.split(':', 1)[0] for row in sp.check_output(['pdbedit', '-L'], text=True).splitlines()}
owner = account(owner_name, data['owner'])
sids = {user: account(user, password) for user, password in logins.items()}
# Only the read-only owner overview follows our relative directory links.
# Hide the internal directory and suppress enumeration of its IDs.
# Project shares point directly at immutable session IDs and keep follow symlinks = no, even when a display name is reused.
overview = section.replace('path = /workspace', 'path = /exports')
overview = overview.replace('valid users = agent', 'valid users = '+owner_name)
overview = overview.replace('follow symlinks = no', 'follow symlinks = yes\n   hide files = /.views/\n   dont descend = .views')
config = base + '[Volumes]\n   browseable = no\n' + overview + '\n'
rules = {}
for item in data['volumes']:
    user, share, session = item['user'], item['name'], item['session']
    block = section.replace('path = /workspace', 'path = /exports/.views/'+session)
    block = block.replace('valid users = agent', 'valid users = '+owner_name+' '+user)
    if item['write']:
        block = block.replace('read only = yes', 'read only = no')
    config += '['+share+']\n   access based share enum = yes\n'+block+'\n'
    if not (exports/share).is_symlink():
        rules[share] = ','.join(v+':ALLOWED/0/FULL' for v in (owner,sids[user]))
    elif os.readlink(exports/share) != '.views/'+session:
        raise ValueError('Share identity changed')

candidate = path.with_suffix('.next')
candidate.write_text(config)
sp.run(['testparm', '-s', candidate], stdout=sp.DEVNULL, check=True)
for share, acl in rules.items():
    sp.run(['sharesec', '--configfile='+str(candidate), share, '-R', acl], check=True)
candidate.replace(path)
for item in data['volumes']:
    if item['name'] in rules:
        (exports/item['name']).symlink_to('.views/'+item['session'])
if adding:
    sp.run(['smbcontrol', 'all', 'reload-config'], check=True)
else:
    os.execvp('smbd', ['smbd','--foreground','--no-process-group','--debug-stdout'])
