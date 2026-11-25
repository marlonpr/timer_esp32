#!/usr/bin/env python3
"""Host tests for catalog extraction. Fixtures are metadata, not hardware builds."""
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

from generate_firmware_release_catalog import build_record, update_catalog


VERSION = '6.24.9-rc1'


class CatalogTests(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.addCleanup(self.scratch.cleanup)
        self.root = Path(self.scratch.name)
        self.output = self.root / 'catalog.json'

    def build(self, board='ESP01', version=VERSION, name='one'):
        path = self.root / name
        (path / 'config').mkdir(parents=True)
        (path / 'config/sdkconfig.json').write_text(json.dumps({'FACTORY_DEVICE_ID': board}))
        (path / 'project_description.json').write_text(json.dumps({'project_name': 'factory_countdown_timer',
            'project_version': version, 'app_bin': 'app.bin', 'app_elf': 'app.elf'}))
        elf = b'\x7fELF metadata fixture ' + board.encode() + name.encode()
        (path / 'app.elf').write_bytes(elf)
        digest = hashlib.sha256(elf).digest()
        data = bytearray(288)
        data[0] = 0xE9; data[1] = 1
        struct.pack_into('<I', data, 28, 256)
        struct.pack_into('<I', data, 32, 0xABCD5432)
        data[48:48 + len(version)] = version.encode()
        project = b'factory_countdown_timer'
        data[80:80 + len(project)] = project
        data[176:208] = digest
        (path / 'app.bin').write_bytes(data)
        return path, digest.hex()

    def test_extracts_exact_hash_from_binary_and_actual_elf(self):
        path, sha = self.build()
        self.assertEqual({'deviceId': 'ESP01', 'buildId': sha[:8], 'elfSha256': sha}, build_record(path, VERSION))

    def test_merges_per_board_and_preserves_same_release_rebuilds(self):
        one, sha1 = self.build()
        two, sha2 = self.build('ESP02', name='two')
        update_catalog([one], self.output, VERSION)
        result = update_catalog([two], self.output, VERSION)
        self.assertEqual([('ESP01', sha1[:8]), ('ESP02', sha2[:8])], [(r['deviceId'], r['buildId']) for r in result['builds']])
        self.assertEqual(2, len(update_catalog([one], self.output, VERSION)['builds']))

    def test_old_release_build_cannot_enter_current_catalog(self):
        path, _ = self.build(version='6.24.8-rc1')
        with self.assertRaises(ValueError):
            update_catalog([path], self.output, VERSION)
        self.assertFalse(self.output.exists())

    def test_rejects_wrong_device_identity(self):
        path, _ = self.build(board='ESP16')
        with self.assertRaises(ValueError):
            build_record(path, VERSION)

    def test_mismatched_elf_does_not_overwrite_existing_catalog(self):
        good, _ = self.build()
        update_catalog([good], self.output, VERSION)
        previous = self.output.read_bytes()
        bad, _ = self.build('ESP02', name='bad')
        (bad / 'app.elf').write_bytes(b'different ELF')
        with self.assertRaises(ValueError):
            update_catalog([good, bad], self.output, VERSION)
        self.assertEqual(previous, self.output.read_bytes())

    def test_truncated_or_nonapplication_images_are_rejected(self):
        path, _ = self.build()
        for data in (b'', bytes(288), b'\xe9\x01' + bytes(64)):
            (path / 'app.bin').write_bytes(data)
            with self.assertRaises(ValueError):
                build_record(path, VERSION)

    def test_new_release_discards_older_release_catalog(self):
        self.output.write_text(json.dumps({'schemaVersion': 1, 'firmwareVersion': '6.24.8-rc1',
            'builds': [{'deviceId': 'ESP15', 'buildId': 'abcdef12', 'elfSha256': 'abcdef12' + 'a' * 56}]}))
        path, _ = self.build()
        self.assertEqual(['ESP01'], [r['deviceId'] for r in update_catalog([path], self.output, VERSION)['builds']])

    def test_invalid_existing_catalog_does_not_get_overwritten(self):
        path, _ = self.build()
        self.output.write_text('{broken')
        previous = self.output.read_bytes()
        with self.assertRaises(ValueError):
            update_catalog([path], self.output, VERSION)
        self.assertEqual(previous, self.output.read_bytes())


if __name__ == '__main__':
    unittest.main()
