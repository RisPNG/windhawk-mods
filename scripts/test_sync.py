import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import install_mod
import sync_mods


class ModSyncTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.app = self.root / 'AppData'
        self.stage = self.root / 'stage'
        self.mods = self.app / 'Engine/Mods'
        self.backup = self.app / 'ModTrials/sample'
        self.config = self.mods / 'sample.ini'
        self.installed = self.app / 'ModsSource/sample.wh.cpp'
        self.local = self.mods / 'local@sample.ini'
        self.storage = self.app / 'Engine/ModsWritable'
        self.library = 'local@sample_1.0_123456.dll'
        for folder in [self.mods / '64', self.storage, self.installed.parent,
                       self.stage / '64', self.stage / 'source', self.stage / 'author']:
            folder.mkdir(parents=True)
        self.config.write_text(
            '[Mod]\nLibraryFileName=sample.dll\nDisabled=0\nVersion=1.0\n'
            'Include=explorer.exe\nExclude=\nIncludeCustom=fixture.exe\n'
            'Architecture=x86-64\nSettingsChangeTime=1\n[Settings]\nDisabled=0\nvalue=42\n',
            encoding='utf-16')
        self.original = self.config.read_bytes()
        (self.storage / 'sample.ini').write_text('[LocalStorage]\npickCount=3\n', encoding='utf-16', newline='\r\n')
        self.source = ('// ==WindhawkMod==\n// @id sample\n// @version 1.0\n'
                       '// @github https://github.com/m417z\n// @architecture x86-64\n'
                       '// @include explorer.exe\n// ==/WindhawkMod==\n')
        self.installed.write_text(self.source, encoding='utf-8')
        (self.stage / 'source/sample.wh.cpp').write_text(self.source + 'int revised;\n', encoding='utf-8')
        (self.stage / '64' / self.library).write_bytes(b'fixture')

    def test_same_version_trial_and_rollback(self):
        with patch('install_mod.time.sleep'):
            install_mod.trial(self.app, self.backup, 'sample', self.stage)
            self.assertIn('Disabled=1', self.config.read_text(encoding='utf-16'))
            local = self.local.read_text(encoding='utf-16')
            self.assertIn('IncludeCustom=fixture.exe', local)
            self.assertIn('[Settings]\nDisabled=0\nvalue=42', local)
            self.assertEqual((self.storage / self.local.name).read_bytes(),
                             (self.storage / self.config.name).read_bytes())
            with self.assertRaises(FileExistsError):
                install_mod.trial(self.app, self.backup, 'sample', self.stage)
            install_mod.restore(self.app, self.backup, 'sample')
        self.assertEqual(self.config.read_bytes(), self.original)
        for path in (self.backup, self.local, self.mods / '64' / self.library,
                     self.installed.with_name('local@sample.wh.cpp'), self.storage / self.local.name):
            self.assertFalse(path.exists(), path)

    def test_restore_preserves_edits_made_during_trial(self):
        with patch('install_mod.time.sleep'):
            install_mod.trial(self.app, self.backup, 'sample', self.stage)
        changed = self.local.read_text(encoding='utf-16').replace('value=42', 'value=55')
        self.local.write_text(changed, encoding='utf-16')
        with self.assertRaises(ValueError):
            install_mod.restore(self.app, self.backup, 'sample')
        self.assertEqual(self.local.read_text(encoding='utf-16'), changed)
        self.assertTrue(self.backup.exists())

    def test_local_update_retains_live_storage_and_leaves_remote_alone(self):
        old = 'local@sample_1.0_654321.dll'
        (self.mods / '64' / old).write_bytes(b'original')
        original = install_mod.update_config(self.original, {'LibraryFileName': old})
        self.local.write_bytes(original)
        source = self.installed.with_name('local@sample.wh.cpp')
        source.write_bytes(self.installed.read_bytes())
        self.config.write_bytes(install_mod.update_config(self.original, {'Disabled': 1}))
        storage = self.storage / self.local.name
        storage.write_text('[LocalStorage]\ncount=2\n[SymbolCache]\npdb_123=error:timeout\n',
                           encoding='utf-16')
        with patch('install_mod.time.sleep'):
            install_mod.trial(self.app, self.backup, 'sample', self.stage)
            values = storage.read_text(encoding='utf-16')
            self.assertNotIn('error:timeout', values)
            storage.write_text(values.replace('count=2', 'count=3'), encoding='utf-16')
            revised = install_mod.update_config(self.config.read_bytes(), {'Version': '1.1'})
            self.config.write_bytes(revised)
            install_mod.restore(self.app, self.backup, 'sample')
        self.assertEqual(self.config.read_bytes(), revised)
        self.assertIn('count=3', storage.read_text(encoding='utf-16'))
        self.assertEqual(self.local.read_bytes(), original)
        self.assertEqual(source.read_bytes(), self.installed.read_bytes())
        self.assertEqual((self.mods / '64' / old).read_bytes(), b'original')
        self.assertFalse((self.mods / '64' / self.library).exists())

    def test_remote_replaces_inactive_local_and_can_be_restored(self):
        inactive = install_mod.update_config(self.original, {'Disabled': 1, 'IncludeCustom': 'inactive.exe'})
        self.local.write_bytes(inactive)
        source = self.installed.with_name('local@sample.wh.cpp')
        source.write_bytes(b'previous')
        with patch('install_mod.time.sleep'):
            install_mod.trial(self.app, self.backup, 'sample', self.stage)
            self.assertIn('IncludeCustom=fixture.exe', self.local.read_text(encoding='utf-16'))
            install_mod.restore(self.app, self.backup, 'sample')
        self.assertEqual(self.config.read_bytes(), self.original)
        self.assertEqual(self.local.read_bytes(), inactive)
        self.assertEqual(source.read_bytes(), b'previous')

    def test_failed_activation_restores_remote(self):
        publish = install_mod.publish

        def fail_local_activation(path, data):
            if path == self.local:
                raise PermissionError(path)
            publish(path, data)

        with patch('install_mod.publish', side_effect=fail_local_activation), patch('install_mod.time.sleep'):
            with self.assertRaises(PermissionError):
                install_mod.trial(self.app, self.backup, 'sample', self.stage)
        self.assertEqual(self.config.read_bytes(), self.original)
        self.assertFalse(self.backup.exists())
        self.assertFalse(self.local.exists())

    def test_changed_defaults_leave_original_active(self):
        (self.stage / 'source/sample.wh.cpp').write_text(
            self.source + '// ==WindhawkModSettings==\n/*\n- on: true\n*/\n// ==/WindhawkModSettings==\n')
        with self.assertRaises(ValueError):
            install_mod.trial(self.app, self.backup, 'sample', self.stage)
        self.assertEqual(self.config.read_bytes(), self.original)
        self.assertFalse(self.backup.exists())

    def test_scan_pins_the_author_file_even_without_a_version_change(self):
        revision = 'a' * 40
        history = json.dumps([{'sha': revision, 'author': {'login': 'm417z'}}])
        source = (self.source + 'int revised;\n').encode()
        with patch.object(subprocess, 'check_output', side_effect=[history, source, b'']) as run:
            result = sync_mods.check_source('sample', self.installed, self.stage)
        self.assertIn('review', result)
        self.assertIn(f'ref={revision}', run.call_args_list[1].args[0][2])
        self.assertEqual((self.stage / 'author/sample.wh.cpp').read_bytes(), source)
        self.assertFalse(self.local.exists())

    def test_rejects_other_authors_before_downloading_source(self):
        history = json.dumps([{'sha': 'a' * 40, 'author': {'login': 'someone-else'}}])
        with patch.object(subprocess, 'check_output', return_value=history) as run:
            with self.assertRaises(ValueError):
                sync_mods.check_source('sample', self.installed, self.stage)
        self.assertEqual(run.call_count, 1)


if __name__ == '__main__':
    unittest.main()
