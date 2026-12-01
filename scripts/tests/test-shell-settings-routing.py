#!/usr/bin/env python3
"""Check how the OHOS shell routes commands and updates profile preferences."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
SHELL = ROOT / 'overlay/chrome/browser/ui/ohos'


class SettingsRoutingTest(unittest.TestCase):
    def test_all_settings_commands_reach_the_settings_dispatcher(self):
        settings = (SHELL / 'shell_settings_ohos.cc').read_text()
        services = (SHELL / 'shell_services_ohos.cc').read_text()
        handlers = re.findall(r'\{"([^"]+)",\s*&[\w:]+\}', settings)
        routes = re.findall(r'\{"([^"]+)",\s*&HandleSettingsCommand\}', services)
        self.assertTrue(handlers, 'No settings command handlers found')
        self.assertEqual(len(handlers), len(set(handlers)), 'Duplicate settings handlers')
        self.assertEqual(len(routes), len(set(routes)), 'Duplicate settings routes')
        self.assertEqual(set(handlers), set(routes),
                         'A settings handler is unreachable or a service route has no handler')

    def test_applying_download_directory_preserves_save_prompt(self):
        # The startup switch, a URI queued before the profile exists, and
        # later setDownloadDirectory commands all use this implementation.
        directory = (SHELL / 'shell_downloads_prefs_ohos.cc').read_text()
        prefs_written = set(re.findall(r'\b(?:Set\w*|ClearPref)\(\s*prefs::(k\w+)', directory))
        self.assertIn('kDownloadDefaultDirectory', prefs_written)
        self.assertIn('kSaveFileDefaultDirectory', prefs_written)
        self.assertNotIn('kPromptForDownload', prefs_written,
                         'Applying the shell directory must preserve the saved prompt setting')


if __name__ == '__main__':
    unittest.main()
