#!/usr/bin/env python3
"""Проверяем все публичные REST-кандидаты и привязку к принятому корпусу.

Сеть, API keys и jsonschema как runtime dependency не нужны. Нативные
conformance tests отдельно выполняют wire compiler, schema и fake upstream.
"""
import bitget_review_expectations as review_expected
from pathlib import Path
import sys
import unittest
import re
from collections import Counter

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'))
sys.dont_write_bytecode=True
import bitget_documentation as d
EX=ROOT/'exchanges/bitget'
CORPUS=EX/'research/contracts'
SIGNED_COLLATERAL='bitget.uta.account.custom-collateral-coins'

class PublicContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX)
        cls.groups=groups
        cls.by_source=d.by_record(groups)
        cls.manifest=d.load(EX/'manifest.json')
        cls.ops=[op for name in cls.manifest['operations'] for op in d.load(EX/name)]
        cls.by_id={op['id']:op for op in cls.ops}
        cls.coverage={row['id']:row for row in d.load(EX/'coverage.json')}
        cls.report=d.load(CORPUS/'public-rest-review-20261213.json')

    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT)
        self.assertEqual(len(self.by_id),review_expected.COUNT)
        self.assertEqual(set(self.by_id),set(self.coverage))
        # В рамках принятого snapshot market/прочих групп сверяем публичный
        # IP-контур отдельно. Не делаем из null security разрешение private.
        expected={(r['method'],r['path']) for rows in self.groups.values() for r in rows
                  if r['method']=='GET' and re.search(r'\d+/sec/IP',r['source_operation']['description'] or '')
                  and ('permission' not in (r['source_operation']['description'] or '').lower() or re.search(r'permission\s*:\s*none\b',r['source_operation']['description'] or '',re.I))}
        actual={(op['method'],op['path']) for op in self.ops if op['auth']=='none'}
        collateral=('GET','/api/v3/account/custom-collateral-coins')
        self.assertIn(collateral,expected)
        self.assertEqual(expected-{collateral},actual)
        self.assertNotIn(('GET','/api/v3/market/interest-rate-history'),actual)
        self.assertEqual(Counter(x['status'] for x in self.coverage.values()),review_expected.STATUS)
        ledger=d.ledger(EX,self.groups)
        self.assertEqual((ledger['rest_unique'],ledger['rest_catalogued'],ledger['rest_uncatalogued']),(review_expected.BASELINE,review_expected.UNIQUE,review_expected.BASELINE-review_expected.UNIQUE))
        self.assertFalse(ledger['full_review_complete'])
        self.assertFalse(self.report['activated'])
        self.assertFalse(self.report['semantic_review_complete'])
        self.assertEqual(len(self.report['records']),27)
        self.assertEqual(len({r['id'] for r in self.report['records']}),27)

    def test_source_and_fixtures(self):
        for entry in self.report['records']:
            with self.subTest(id=entry['id']):
                source=self.by_source[entry['group'],entry['source_id']]
                op=self.by_id[entry['id']]
                upstream=source['source_operation']
                self.assertEqual(d.digest(upstream),entry['source_sha256'])
                self.assertEqual((op['method'],op['path']),(source['method'],source['path']))
                auth,permissions=('bitget-rest-v1',['signed-key']) if op['id']==SIGNED_COLLATERAL else ('none',[])
                self.assertEqual((op['auth'],op['permissions'],op['effect'],op['retry']),(auth,permissions,'read','safe_read'))
                self.assertEqual(op['parameters'],[{'name':p['name'],'in':p['in']} for p in upstream['parameters']])
                self.assertIn(op['source'],source['source_urls'])
                quota=op['rate_limits'][0]
                self.assertEqual(len(op['rate_limits']),1)
                self.assertEqual((quota['scope'],quota['group'],int(quota['weight']),int(quota['window_ms'])),('ip',op['id'],1,1000))
                self.assertIn(f"{int(quota['max'])}/sec/IP",upstream['description'])
                request=d.load(EX/'schemas'/op['request_schema'])
                self.assertFalse(request['additionalProperties'])
                self.assertEqual(set(request['properties']),{p['name'] for p in upstream['parameters']})
                self.assertEqual(request['required'],[p['name'] for p in upstream['parameters'] if p['required']])
                slug=op['path'].rsplit('/',1)[-1]
                fixture=d.load(EX/'examples'/f'{slug}.success.json')
                self.assertEqual(d.digest(fixture),d.digest(upstream['responses'][0]['content'][0]['examples'][0]['value']))
                self.assertIn(op['request_schema'],self.manifest['schemas'])
                self.assertIn(op['response_variants']['success'],self.manifest['schemas'])
                self.assertEqual(self.coverage[op['id']]['source'],op['source'])

    def test_pagination_modes(self):
        def op(slug):return next(r for r in self.ops if r['path'].endswith('/'+slug))
        for slug in ('history-fund-rate','cash-dividend-records'):
            self.assertEqual(op(slug)['pagination'],'page')
        for slug in ('candles','history-candles'):
            self.assertEqual(op(slug)['pagination'],'time_range')
        self.assertEqual(op('liquidations')['pagination'],{'kind':'cursor','request_parameter':'cursor','response_path':['data','cursor']})
        self.assertEqual(op('annoucements')['pagination'],{'kind':'last_item_cursor','request_parameter':'cursor','response_path':['data','annId']})

    def test_response_shapes(self):
        for slug,width in [('candles',7),('history-candles',7),('orderbook',2),('rpi-orderbook',3)]:
            schema=d.load(EX/'schemas'/f'{slug}-success.json')['properties']['data']
            levels=[schema['items']] if width==7 else [schema['properties'][x]['items'] for x in ('a','b')]
            for level in levels:
                self.assertEqual(int(level['minItems']),width)
                self.assertEqual(int(level['maxItems']),width)
                self.assertEqual(level['items']['type'],'string' if width==7 else 'number')
        data=d.load(EX/'schemas/current-fund-rate-success.json')['properties']['data']['items']['properties']
        for name in ('cashDividend','cashDividendNextUpdate'):
            self.assertEqual(data[name]['type'],['string','null'])

if __name__=='__main__':unittest.main(verbosity=2)
