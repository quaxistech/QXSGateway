#!/usr/bin/env python3
"""Проверки r10: официальный источник, fixtures, quota, статический ACL."""
import bitget_review_expectations as review_expected
from pathlib import Path
from collections import Counter
import json,re,sys,unittest
from jsonschema import Draft202012Validator as Validator
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget';FIX=ROOT/'tests/unit/fixtures/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d

def load(p):return json.loads(p.read_text())
class R10(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r10-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        schema=load(EX/'schemas'/n);Validator.check_schema(schema);return Validator(schema)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION);self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(len(self.new),56)
        self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter(o['auth'] for o in self.ops.values()),review_expected.AUTH)
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertFalse(self.review['review_complete']);self.assertFalse(self.review['activated'])
        registry=(ROOT/'src/exchanges/bitget/reviewed_rest.hpp').read_text()
        self.assertEqual(set(re.findall(r'\{"(bitget\.uta\.[^"]+)","(/api/v3/[^"]+)","([^"]+)"\}',registry)),{(o['id'],o['path'],o['permissions'][0]) for o in self.ops.values() if o['auth']!='none'})
    def test_sources(self):
        for r in self.new.values():
            with self.subTest(id=r['id']):
                o=self.ops[r['id']];src=self.source[r['group'],r['source_id']];raw=src['source_operation'];self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((o['method'],o['path']),(src['method'],src['path']));self.assertIn(o['source'],src['source_urls'])
                self.assertEqual(o['parameters'],[{'name':p['name'],'in':p['in']} for p in raw['parameters']]);self.assertEqual(o['permissions'],[r['permission']]);self.assertEqual(o['rate_limits'],[{'group':o['id'],'scope':'uid','max':r['rate'],'weight':1,'window_ms':1000}])
                req=self.schema(o['request_schema']);res=self.schema(o['response_variants']['success']);self.assertEqual(req.schema['required'],[p['name'] for p in raw['parameters'] if p['required']]);self.assertFalse(req.schema['additionalProperties'])
                stem=r['fixture'];req.validate(load(EX/'examples'/f'{stem}.request.json'));res.validate(load(EX/'examples'/f'{stem}.success.json'))
                examples=raw['responses'][0]['content'][0].get('examples',[])
                if r['fixture_kind']=='official-example':self.assertEqual(d.digest(d.load(EX/'examples'/f'{stem}.success.json')),d.digest(examples[0]['value']))
                else:self.assertEqual(r['fixture_kind'],'synthetic-from-schema');self.assertFalse(examples)
                self.assertFalse(r['review_complete'])
        self.assertEqual(Counter(r['fixture_kind'] for r in self.new.values()),{'official-example':52,'synthetic-from-schema':4})
    def test_negatives(self):
        requests=load(FIX/'r10-negative-request.json');responses=load(FIX/'r10-negative-response.json');self.assertEqual((len(requests),len(responses)),(353,224))
        for r in requests:
            self.assertEqual(self.schema(self.ops[r['id']]['request_schema']).is_valid(r['params']),r['semantic'],r['id'])
        for r in responses:self.assertFalse(self.schema(self.ops[r['id']]['response_variants']['success']).is_valid(r['payload']),r['id'])
    def test_pagination(self):
        self.assertEqual(self.ops['bitget.uta.trade.strategy-sub-orders']['pagination'],{'kind':'cursor','request_parameter':'cursor','response_path':['data','cursor'],'cursor_value_type':'uint64'})
        self.assertEqual(self.ops['bitget.uta.account.sub-unified-assets']['pagination'],{'kind':'uniform_item_cursor','request_parameter':'cursor','response_path':['data','cursor']})
        self.assertEqual(self.ops['bitget.uta.account.move-position-history']['permissions'],['uta_trade_master'])
if __name__=='__main__':unittest.main(verbosity=2)
