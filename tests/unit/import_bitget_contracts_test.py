#!/usr/bin/env python3
"""Тесты извлечения источников и опубликованных бинарных примеров."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import import_bitget_contracts as importer
import audit_bitget_protocols as protocol

DATA = ROOT / "exchanges/bitget/research/contracts"


class ImportTests(unittest.TestCase):
    def test_exact_numeric_tokens(self):
        raw = '[18446744073709551616,0.00100,-0,1e-38,1.0]'
        self.assertEqual(importer.encode(importer.loads(raw)), raw)
        for invalid in ('NaN', 'Infinity', '{"x":1,"x":2}'):
            with self.assertRaises(ValueError):
                importer.loads(invalid)

    def test_embedded_is_data_only(self):
        self.assertIsNone(importer.embedded('<p>window.ZUDOKU_DATA = {"queries":[]}</p>'))
        self.assertEqual(importer.embedded('<script>window.ZUDOKU_DATA = {"queries":[]};</script>'), {"queries": []})
        for invalid in ('<script>window.ZUDOKU_DATA = {"queries":[]}; alert(1)</script>',
                        '<script>window.ZUDOKU_DATA = {"queries":[],"queries":[]}</script>'):
            with self.assertRaises(ValueError):
                importer.embedded(invalid)

    def test_projection_fails_closed(self):
        flags = set()
        self.assertIsNone(importer.project({"type": "string", "pattern": "x"}, flags, "#"))
        self.assertTrue(any("unsupported_keyword" in f for f in flags))
        self.assertEqual(importer.project({"type": "string", "nullable": True}, set(), "#"), {"type": ["string", "null"]})

    def test_conflict_and_missing_navigation(self):
        url = 'https://www.bitget.com/docs/catalog/trading/order-management'
        c = importer.Corpus([{"source": url, "profile": "uta-v3", "advertised": 1}])
        op = {"operationId": "example", "method": "get", "path": "/api/v3/example", "slug": "x",
              "parameters": [], "responses": []}
        c.put_nav("trading", op, "orders", url)
        self.assertEqual(c.missing("trading"), ["example"])
        c.put_contract("trading", op, "Orders", url, None)
        self.assertEqual(c.missing("trading"), [])
        c.put_contract("trading", dict(op, description="different"), "Orders", url, None)
        self.assertEqual(len(c.conflicts), 1)
        with self.assertRaises(ValueError):
            c.identity(dict(op, path='/api/../secret'))
        with self.assertRaises(ValueError):
            importer.source_url(url, 'https://other.invalid/docs/catalog/trading')

    def test_duplicate_zip(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'data.zip'
            import warnings
            with warnings.catch_warnings():
                warnings.simplefilter('ignore', UserWarning)
                with zipfile.ZipFile(p, 'w') as z:
                    z.writestr('x', 'one')
                    z.writestr('x', 'two')
            with self.assertRaisesRegex(ValueError, 'duplicate ZIP'):
                importer.archive_files(p)

    def test_real_corpus(self):
        def read(name):
            return importer.loads((DATA / name).read_text(encoding='utf-8'))
        manifest = read('manifest.json')
        self.assertFalse(manifest['activated'])
        self.assertEqual(len(manifest['groups']), 60)
        report = read('report.json')
        self.assertEqual(report['contracts'].raw, '676')
        self.assertEqual(report['missing_groups'], [])
        self.assertEqual(report['source_errors'], [])
        self.assertEqual(report['source_conflicts'].raw, '0')
        records = [r for g in manifest['groups'] for r in read(g['file'])]
        self.assertEqual(len(records), 676)
        uta = [r for r in records if r['profile'] == 'uta-v3']
        self.assertEqual(len(uta), 342)
        self.assertEqual(len({(r['method'], r['path']) for r in uta}), 338)
        self.assertTrue(all(r['path'].startswith('/api/v3/') for r in uta))
        copies = [r for r in uta if r['group'] == 'copy-trading']
        self.assertEqual(len(copies), 27)
        self.assertTrue(any(r['path'] == '/api/v3/copy/futures/follower-settings' for r in copies))
        self.assertTrue(any(r['path'] == '/api/v3/copy/futures/current-copy' for r in copies))
        self.assertTrue(all(g['state'] == 'NAVIGATION_MATCHED' for g in read('groups.json')))
        self.assertTrue(all(not r['executable'] for r in records))
        order = next(r for r in records if r['id'] == 'utaTradeOrderPlaceOrder')
        props = order['source_operation']['requestBody']['content'][0]['schema']['properties']
        self.assertIn('[0.001, 0.05]', props['slippageTolerance']['description'])
        self.assertIn('quote coin', props['qty']['description'])
        audit = read('structural-audit.json')
        self.assertEqual(len(audit['source_example_conflicts']), 63)
        self.assertFalse(audit['semantic_approval'])

    def test_real_sbe_and_ws(self):
        report = json.loads((DATA / 'protocol-audit.json').read_text(encoding='utf-8'))
        self.assertEqual(report['ws_example_count'], 186)
        self.assertEqual([x['root_bytes'] for x in report['current_xml']['templates']], [40, 64, 16])
        samples = {s['header']['template_id']: s for s in report['binary_samples']}
        for s in samples.values():
            raw = bytes.fromhex(s['frame_hex'])
            self.assertEqual(protocol.decode_documented_sample(raw)['header'], s['header'])
            with self.assertRaises((ValueError, UnicodeError)):
                protocol.decode_documented_sample(raw[:-1])
        self.assertEqual(samples[1001]['issues'], [])
        self.assertTrue(any(x.get('wire') == '65682.74' for x in samples[1003]['issues']))
        self.assertTrue(all(not s['production_fixture_approved'] for s in samples.values()))


if __name__ == '__main__':
    unittest.main()
