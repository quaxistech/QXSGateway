#!/usr/bin/env python3
"""Проверки r9: неизменяемые публичные RAW, source hashes и signed GET.
Никаких live-запросов, credentials или финансовых действий.
"""
import bitget_review_expectations as review_expected
from pathlib import Path
import hashlib
import json
import re
import sys
import unittest
from collections import Counter
from jsonschema import Draft202012Validator as Validator
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d
EX=ROOT/'exchanges/bitget'; EVIDENCE=ROOT/'tests/unit/fixtures/bitget/live-r8'
class R9(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=d.load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in d.load(EX/n)}
        cls.review=d.load(EX/'research/contracts/rest-r9-review.json')
        cls.coverage={row['id']:row for row in d.load(EX/'coverage.json')}
    def schema(self,name):
        schema=json.loads((EX/'schemas'/name).read_text());Validator.check_schema(schema);return Validator(schema)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(set(self.ops),set(self.coverage))
        self.assertEqual(Counter(o['auth'] for o in self.ops.values()),review_expected.AUTH)
        self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter(o['effect'] for o in self.ops.values()),review_expected.EFFECT)
        self.assertEqual({r['status'] for r in self.coverage.values()},{'DOCUMENTED','LIVE_VERIFIED'})
        self.assertFalse(self.review['review_complete']);self.assertFalse(self.review['activated'])
        self.assertEqual(len(self.review['records']),17)
        service=(ROOT/'src/exchanges/bitget/reviewed_rest.hpp').read_text();allow=re.search(r'public_reads\[\]\{(.*?)\};',service,re.S)
        self.assertIsNotNone(allow);ids=set(re.findall(r'\{"([^"\n]+)"',allow.group(1)))
        expected={id for id,o in self.ops.items() if o['auth']=='none'}-{'bitget.uta.account.custom-collateral-coins'}
        self.assertEqual({x for x in ids if x.startswith('bitget.')},expected)
        self.assertEqual(len(ids),review_expected.HOOKS['public_read'])
    def test_source_contracts(self):
        for row in self.review['records']:
            with self.subTest(id=row['id']):
                r=self.source[row['group'],row['source_id']];op=self.ops[row['id']];raw=r['source_operation']
                self.assertEqual(d.digest(raw),row['source_sha256']);self.assertEqual((op['method'],op['path']),(r['method'],r['path']))
                self.assertIn(op['source'],r['source_urls']);self.assertEqual(op['parameters'],[{'name':p['name'],'in':p['in']} for p in raw['parameters']])
                self.assertEqual(op['permissions'],[row['permission']]);self.assertEqual(op['auth'],'bitget-rest-v1')
                quota=op['rate_limits'][0];self.assertEqual((quota['scope'],int(quota['max']),int(quota['weight']),int(quota['window_ms'])),('uid',int(row['rate']),1,1000));self.assertIn(f"{int(row['rate'])}/sec/UID",raw['description'])
                req=self.schema(op['request_schema']);self.assertFalse(req.schema['additionalProperties']);self.assertEqual(set(req.schema['properties']),{p['name'] for p in raw['parameters']});self.assertEqual(req.schema['required'],[p['name'] for p in raw['parameters'] if p['required']])
                for name in (op['request_schema'],op['response_variants']['success']):self.assertIn(name,self.manifest['schemas'])
                req.validate(json.loads((EX/'examples'/f"{row['fixture']}.request.json").read_text()))
                response=json.loads((EX/'examples'/f"{row['fixture']}.success.json").read_text());self.assertEqual(d.digest(d.load(EX/'examples'/f"{row['fixture']}.success.json")),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                self.schema(op['response_variants']['success']).validate(response)
                self.assertFalse(row['review_complete'])
    def test_raw(self):
        report=json.loads((EVIDENCE/'report.json').read_text())['results'];self.assertEqual(len(report),19)
        self.assertEqual(Counter(r['expected_status'] for r in report),{'OK':16,'AUTH_FAILED':1,'UPSTREAM_ERROR':2})
        # Source codec preserves numeric lexemes as Number objects; compare
        # canonical JSON, not Python object identity or lossy float conversion.
        self.assertEqual(d.encode(d.load(EVIDENCE/'report.json')['results']),
                         d.encode(self.review['public_evidence']))
        for r in report:
            with self.subTest(case=r['case']):
                raw=(EVIDENCE/(r['case']+'.raw')).read_bytes();self.assertEqual(hashlib.sha256(raw).hexdigest(),r['sha256']);self.assertEqual(len(raw),r['bytes'])
                obj=json.loads(raw);self.assertEqual(obj['code'],r['exchange_code']);op=self.ops[r['id']]
                if r['http_status']==200:self.schema(op['response_variants']['success']).validate(obj)
                else:
                    self.assertFalse(self.schema(op['response_variants']['success']).is_valid(obj))
                    self.schema(op['response_variants']['exchange_error']).validate(obj)
        negatives=json.loads((EVIDENCE/'negative.json').read_text());self.assertEqual(len(negatives),31)
        for n in negatives:
            with self.subTest(case=n['case']):self.assertFalse(self.schema(self.ops[n['id']]['response_variants']['success']).is_valid(n['payload']))
    def test_cursor_metadata(self):
        for slug in ('deposit-records','withdrawal-records'):
            self.assertEqual(self.ops['bitget.uta.account.'+slug]['pagination'],{'kind':'min_item_cursor','request_parameter':'cursor','response_path':['data','orderId']})
        sub=self.ops['bitget.uta.user.sub-list'];self.assertEqual(sub['permissions'],['uta_mgt_master']);self.assertEqual(sub['pagination']['has_more_path'],['data','hasNext'])
        for slug in ('history-position','adl-rank'):self.assertEqual(self.ops['bitget.uta.position.'+slug]['permissions'],['uta_trade_write'])
        for slug in ('copy-profit-details','copy-transfer-record'):self.assertEqual(self.ops['bitget.uta.copy.'+slug]['pagination']['response_path'],['data','nextCursor'])
if __name__=='__main__':unittest.main(verbosity=2)
