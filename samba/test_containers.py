"""Regression tests for the shared server after a VM power loss."""
from copy import deepcopy
import json
import unittest
from unittest.mock import patch
from subprocess import CompletedProcess

import containers

HELPER = '/usr/share/scopefs/samba/platform.py'
OLD = dict(Name='scopefs-platform', Id='a'*64, ImageName='localhost/scopefs-samba:1',
           State=dict(Running=False, Pid=0, Status='created'), HostConfig=dict(AutoRemove=True),
           Config=dict(Cmd=['/platform.py'], Entrypoint='/usr/bin/python3'),
           Mounts=[dict(Type='bind', Source=HELPER, Destination='/platform.py', RW=False)])


class Recovery(unittest.TestCase):
    @patch('containers.sp.run')
    def test_free(self, run):
        run.return_value = CompletedProcess([], 125)
        containers.prepare(HELPER)
        self.assertEqual(run.call_count, 1)

    @patch('containers.sp.run')
    def test_orphan_after_reboot(self, run):
        run.side_effect = [CompletedProcess([], 0, json.dumps([OLD])), CompletedProcess([], 0)]
        containers.prepare(HELPER)
        self.assertEqual(run.call_args_list[1].args[0], ['podman', 'rm', OLD['Id']])

    @patch('containers.sp.run')
    def test_refuse_unrelated_or_active(self, run):
        for path, value in [('Name', 'other'), ('Id', 'short'), ('ImageName', 'different'),
                            ('State.Status', 'running'), ('State.Pid', 99), ('State.Running', True),
                            ('HostConfig.AutoRemove', False), ('Mounts', []),
                            ('Config.Cmd', ['other']), ('Config.Entrypoint', '/bin/sh')]:
            with self.subTest(path=path):
                data = deepcopy(OLD)
                owner, _, key = path.rpartition('.')
                (data[owner] if owner else data)[key] = value
                run.reset_mock()
                run.return_value = CompletedProcess([], 0, json.dumps([data]))
                with self.assertRaises(OSError):
                    containers.prepare(HELPER)
                self.assertEqual(run.call_count, 1)


if __name__ == '__main__':
    unittest.main()
