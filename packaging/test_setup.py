"""Offline checks for the packaged first-run helper. These do not use host Podman."""
from pathlib import Path
import runpy
import subprocess as sp
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


class FirstLaunch(unittest.TestCase):
    def setUp(self):
        helper = runpy.run_path(str(Path(__file__).with_name('setup')))
        self.image = helper['ensure_image']
        self.services = helper['start_services']
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name)
        for name in ('Containerfile', 'smb.conf', 'start'):
            (self.directory/name).write_text(name)
        self.tag = ''
        self.label = ''
        self.enabled = set()
        self.active = set()
        self.calls = []
        self.sessions = '[]'
        self.mapped = True
        self.build_id = 'b' * 64
        change = patch.dict(self.image.__globals__, run=self.run_fake, RECIPE=self.directory)
        change.start()
        self.addCleanup(change.stop)

    def run_fake(self, *args, **kwargs):
        self.calls.append(args)
        result = sp.CompletedProcess(args, 0, stdout='')
        command = args[2]
        if args == ('/usr/bin/scopefsctl', 'status', '--json'):
            result.stdout = self.sessions
        elif args[:2] == ('/usr/bin/podman', '--remote=false'):
            if command == 'image':
                result.stdout = self.tag + ' ' + self.label
            elif command == 'info':
                result.stdout = 'true'
            elif command == 'unshare':
                result.stdout = '0 1000 1\n' + ('1 100000 65536\n' if self.mapped else '')
            elif command == 'build':
                self.assertEqual(args[-1], str(self.directory))
                self.assertIn('--pull=always', args)
                self.assertIn('--no-cache', args)
                self.assertEqual(args[args.index('--tag')+1], 'localhost/scopefs-samba:1')
                self.label = args[args.index('--label')+1].split('=')[1]
                Path(args[args.index('--iidfile')+1]).write_text('sha256:' + 'b' * 64)
                self.tag = self.build_id
            else:
                self.fail(f'unexpected Podman command {command}')
        elif args[:2] == ('/usr/bin/systemctl', '--user'):
            if command == 'show':
                result.stdout = '0'
            elif command == 'is-enabled':
                result.returncode = int(args[-1] not in self.enabled)
            elif command == 'is-active':
                result.returncode = int(args[-1] not in self.active)
            elif command == 'enable':
                self.enabled.add(args[-1])
            elif command in ('start', 'restart'):
                self.active.update(args[3:])
            else:
                self.assertEqual(command, 'daemon-reload')
        else:
            self.fail(f'unexpected executable {args[0]}')
        return result

    def test_build_only_once_and_start_both_services(self):
        for _ in range(2):
            self.image()
            self.services()
        self.assertEqual(self.enabled, {'scopefsd.service', 'scopefs-platform.service'})
        self.assertEqual(self.active, self.enabled)
        self.assertEqual([cmd[2] for cmd in self.calls].count('build'), 1)
        self.assertEqual([cmd[2] for cmd in self.calls].count('start'), 1)

    def test_repair_stale_tag(self):
        self.tag = 'c' * 64
        self.image()
        self.assertEqual(self.tag, 'b' * 64)

    def test_changed_recipe_triggers_a_fresh_build(self):
        self.image()
        for name in ('smb.conf', 'start', 'Containerfile'):
            before = self.label
            (self.directory/name).write_text('changed')
            self.image()
            self.assertNotEqual(before, self.label)
        self.assertEqual([cmd[2] for cmd in self.calls].count('build'), 4)

    def test_update_only_restarts_an_idle_daemon(self):
        self.services()
        with patch.dict(self.services.__globals__, outdated_daemon=lambda: True):
            self.sessions = '[{"status":"active"}]'
            self.services()
            self.assertNotIn('restart', [cmd[2] for cmd in self.calls])
            self.sessions = '[]'
            self.services()
            self.assertEqual([cmd[2] for cmd in self.calls].count('restart'), 1)

    def test_missing_mapping_stops_before_build(self):
        self.mapped = False
        with self.assertRaisesRegex(SystemExit, 'subuid'):
            self.image()
        self.assertNotIn('build', [cmd[2] for cmd in self.calls])

    def test_built_image_id_must_match(self):
        self.build_id = 'c' * 64
        with self.assertRaisesRegex(SystemExit, 'Samba-Image'):
            self.image()


if __name__ == '__main__':
    unittest.main()
