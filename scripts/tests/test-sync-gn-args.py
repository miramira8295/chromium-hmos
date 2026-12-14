#!/usr/bin/env python3
"""Verify GN argument synchronization and idempotent gn gen behavior."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('sync_gn_args', Path(__file__).resolve().parents[1] / 'sync-gn-args.py')
sync_gn_args = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sync_gn_args)


class SyncGnArgsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.src = self.root / 'src'
        self.out = 'out/ohos_arm64'
        self.out_dir = self.src / self.out
        self.status_dir = self.root / 'status'
        self.out_dir.mkdir(parents=True)
        self.config_path = self.root / 'args.plan_kirin_pc.gn'
        self.config_path.write_text(
            'use_icf = true\n'
            'enable_background_mode = false\n'
            'enable_oop_printing = false\n',
            encoding='utf-8',
        )

    def test_updates_and_appends_while_preserving_runner_args_and_idempotency(self):
        args_path = self.out_dir / 'args.gn'
        args_path.write_text(
            '# retained runner args\n'
            'target_cpu = "arm64"\n'
            'use_icf = false\n'
            'v8_builtins_profiling_log_file = "tools/builtins-pgo/profiles/x64.profile"\n',
            encoding='utf-8',
        )
        (self.out_dir / 'build.ninja').write_text('# existing ninja\n', encoding='utf-8')

        with patch.object(sync_gn_args.subprocess, 'run') as run_mock:
            report = sync_gn_args.sync_args(self.src, self.out, self.status_dir, config_path=self.config_path)

        run_mock.assert_called_once_with(
            [str(self.src / 'buildtools/linux64/gn'), 'gen', self.out],
            cwd=self.src,
            check=True,
        )
        self.assertTrue(report['gn_gen_ran'])
        self.assertEqual(report['changed'], ['use_icf', 'enable_background_mode', 'enable_oop_printing'])
        self.assertEqual(
            report['synced'],
            {
                'use_icf': 'true',
                'enable_background_mode': 'false',
                'enable_oop_printing': 'false',
            },
        )
        updated = args_path.read_text(encoding='utf-8')
        self.assertEqual(
            updated,
            '# retained runner args\n'
            'target_cpu = "arm64"\n'
            'use_icf = true\n'
            'v8_builtins_profiling_log_file = "tools/builtins-pgo/profiles/x64.profile"\n'
            'enable_background_mode = false\n'
            'enable_oop_printing = false\n',
        )

        # Second run with existing build.ninja should be a no-op and preserve args.gn mtime.
        before_mtime = args_path.stat().st_mtime_ns
        with patch.object(sync_gn_args.subprocess, 'run') as run_mock:
            second_report = sync_gn_args.sync_args(self.src, self.out, self.status_dir, config_path=self.config_path)

        run_mock.assert_not_called()
        self.assertFalse(second_report['gn_gen_ran'])
        self.assertEqual(second_report['changed'], [])
        self.assertEqual(args_path.stat().st_mtime_ns, before_mtime)
        status_json = json.loads((self.status_dir / 'gn-args-sync.json').read_text(encoding='utf-8'))
        self.assertEqual(status_json, second_report)

    def test_duplicate_keys_rejected(self):
        args_path = self.out_dir / 'args.gn'
        args_path.write_text('use_icf = false\nuse_icf = true\n', encoding='utf-8')
        with self.assertRaises(ValueError):
            sync_gn_args.sync_args(self.src, self.out, self.status_dir, config_path=self.config_path)

        args_path.write_text('use_icf = false\n', encoding='utf-8')
        self.config_path.write_text(
            'use_icf = true\n'
            'use_icf = false\n'
            'enable_background_mode = false\n'
            'enable_oop_printing = false\n',
            encoding='utf-8',
        )
        with self.assertRaises(ValueError):
            sync_gn_args.sync_args(self.src, self.out, self.status_dir, config_path=self.config_path)


if __name__ == '__main__':
    unittest.main()
