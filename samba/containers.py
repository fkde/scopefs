"""Reclaim only our own abandoned auto-remove container, under platform.lock."""
import json
import re
import subprocess as sp


def abandoned_id(record, helper, name):
    state = record.get('State') or {}
    config = record.get('Config') or {}
    cid = record.get('Id', '')
    launcher = any(
        m.get('Type') == 'bind' and m.get('Destination') == '/platform.py'
        and m.get('Source') == str(helper) and m.get('RW') is False
        for m in record.get('Mounts') or [])
    if (record.get('Name') == name and re.fullmatch('[a-f0-9]{64}', cid)
            and record.get('ImageName') == 'localhost/scopefs-samba:1'
            and config.get('Cmd') == ['/platform.py']
            and config.get('Entrypoint') in ('/usr/bin/python3', ['/usr/bin/python3'])
            and (record.get('HostConfig') or {}).get('AutoRemove') is True
            and state.get('Status') in ('created', 'configured', 'exited', 'stopped')
            and state.get('Running') is False and state.get('Pid') == 0 and launcher):
        return cid
    return None


def prepare(helper, name='scopefs-platform'):
    # After an unclean reboot Podman can retain a --rm container as "created".
    # Never use --replace on a fixed name. A foreign or live container wins.
    result = sp.run(['podman', 'container', 'inspect', name], capture_output=True, timeout=20)
    if result.returncode:
        # The normal case is a free name. podman run still checks atomically.
        return
    try:
        record, = json.loads(result.stdout)
        cid = abandoned_id(record, helper, name)
    except (ValueError, TypeError, AttributeError) as error:
        raise OSError('Containerstatus konnte nicht geprüft werden') from error
    if not cid:
        raise OSError('Containername belegt. Laufender oder fremder Container bleibt unverändert.')
    # Use the verified immutable ID without --force or --volumes so another
    # container taking this name between inspect and rm cannot be affected.
    removed = sp.run(['podman', 'rm', cid], stdout=sp.DEVNULL, timeout=30)
    if removed.returncode:
        raise OSError('Alter Samba-Container konnte nicht freigegeben werden')
