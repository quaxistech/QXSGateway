#!/usr/bin/env python3
"""Проверка соответствия r8 принятому corpus (без сети и реальных ключей)."""
import bitget_review_expectations as review_expected
from pathlib import Path
import sys
import unittest
import re
from collections import Counter
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d
EX=ROOT/'exchanges/bitget'
class R8(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=d.load(EX/'manifest.json')
        cls.ops={o['id']:o for name in cls.manifest['operations'] for o in d.load(EX/name)}
        cls.coverage={r['id']:r for r in d.load(EX/'coverage.json')}
        cls.review=d.load(EX/'research/contracts/rest-r8-review.json')
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(set(self.ops),set(self.coverage))
        self.assertEqual(len({(x['method'],x['path']) for x in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter(o['auth'] for o in self.ops.values()),review_expected.AUTH)
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertEqual({r['status'] for r in self.coverage.values()},{'DOCUMENTED','LIVE_VERIFIED'})
        self.assertFalse(self.review['activated']);self.assertEqual(len(self.review['records']),37)
    def test_sources(self):
        for r in self.review['records']:
            with self.subTest(id=r['id']):
                source=self.source[r['group'],r['source_id']];op=self.ops[r['id']];raw=source['source_operation']
                self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((op['method'],op['path']),(source['method'],source['path']))
                self.assertIn(op['source'],source['source_urls']);self.assertEqual(op['parameters'],[{'name':p['name'],'in':p['in']} for p in raw['parameters']])
                self.assertEqual(op['permissions'],[r['permission']] if r['access']=='private' else [])
                quota=op['rate_limits'][0];self.assertEqual((int(quota['max']),int(quota['weight']),int(quota['window_ms'])),(int(r['rate']),1,1000));self.assertEqual(quota['scope'],'uid' if r['access']=='private' else 'ip')
                self.assertEqual(quota['group'],op['id']);self.assertIn(f"{int(r['rate'])}/sec/"+('UID' if r['access']=='private' else 'IP'),raw['description'])
                request=d.load(EX/'schemas'/op['request_schema']);self.assertFalse(request['additionalProperties']);self.assertEqual(set(request['properties']),{p['name'] for p in raw['parameters']})
                self.assertEqual(request['required'],[p['name'] for p in raw['parameters'] if p['required']])
                for name in (op['request_schema'],op['response_variants']['success']):self.assertIn(name,self.manifest['schemas'])
                self.assertFalse(r['review_complete'])
    def test_conflicts(self):
        for slug in ('futures-account-long-short','futures-position-long-short'):
            req=d.load(EX/'schemas'/f'{slug}-request.json');self.assertNotIn('1d',req['properties']['period']['enum']);self.assertIn('5m',req['properties']['period']['enum'])
        service=(ROOT/'src/exchanges/bitget/reviewed_rest.hpp').read_text();allow=re.search(r'public_reads\[\]\{(.*?)\};',service,re.S)
        if allow is None: self.fail('missing public allowlist')
        ids=set(re.findall(r'\{"([^"\n]+)"',allow.group(1)))
        for id in ('bitget.uta.market.coins','bitget.uta.market.cash-dividend-records'):
            self.assertIn(id,ids);self.assertEqual(self.coverage[id]['status'],'LIVE_VERIFIED')
        self.assertNotIn('bitget.uta.account.custom-collateral-coins',ids)
        self.assertEqual(self.coverage['bitget.uta.account.custom-collateral-coins']['status'],'DOCUMENTED')
        self.assertTrue(all(id not in ids for id,o in self.ops.items() if o['auth']!='none'))
        self.assertTrue(all(id in ids for id in self.ops if id.startswith('bitget.uta.reality.')))
if __name__=='__main__':unittest.main(verbosity=2)
