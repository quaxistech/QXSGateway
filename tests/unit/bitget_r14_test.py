#!/usr/bin/env python3
"""Проверка полного read-only Stock+ контура и источников."""
from collections import Counter
import bitget_review_expectations as review_expected
from pathlib import Path
import copy,json,sys,unittest
from jsonschema import Draft202012Validator as V
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d

def load(p):return json.loads(p.read_text())
class R14(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r14-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        s=load(EX/'schemas'/n);V.check_schema(s);return V(s)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(len(self.new),21);self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertEqual({o['path'] for o in self.ops.values() if o['path'].startswith('/api/v3/stockplus/') and o['method']=='GET'},{r['path'] for (group,_),r in self.source.items() if group=='stock-plus' and r['method']=='GET'})
    def test_sources(self):
        for id,r in self.new.items():
            with self.subTest(id=id):
                op=self.ops[id];src=self.source[r['group'],r['source_id']];raw=src['source_operation'];self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((op['method'],op['path']),(src['method'],src['path']));self.assertIn(op['source'],src['source_urls'])
                self.assertEqual((op['auth'],op['permissions'],op['effect'],op['retry']),('bitget-rest-v1',['signed-key'],'read','none'))
                req=self.schema(op['request_schema']);res=self.schema(op['response_variants']['success']);stem=r['fixture']
                self.assertEqual(set(req.schema['properties']),{p['name'] for p in raw['parameters']});self.assertEqual(set(req.schema['required']),{p['name'] for p in raw['parameters'] if p['required']})
                req.validate(load(EX/'examples'/f'{stem}.request.json'));res.validate(load(EX/'examples'/f'{stem}.success.json'))
                self.assertEqual(d.digest(d.load(EX/'examples'/f'{stem}.success.json')),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                self.assertFalse(r['review_complete'])
    def test_negatives(self):
        for id,r in self.new.items():
            with self.subTest(id=id):
                op=self.ops[id];req=self.schema(op['request_schema']);res=self.schema(op['response_variants']['success']);stem=r['fixture'];a=load(EX/'examples'/f'{stem}.request.json');b=load(EX/'examples'/f'{stem}.success.json')
                self.assertFalse(req.is_valid(dict(a,unknown=1)))
                for k in req.schema['required']:
                    x=copy.deepcopy(a);del x[k];self.assertFalse(req.is_valid(x))
                for k in a:
                    x=copy.deepcopy(a);x[k]=None;self.assertFalse(req.is_valid(x))
                for k in res.schema['required']:
                    x=copy.deepcopy(b);del x[k];self.assertFalse(res.is_valid(x))
                self.assertFalse(res.is_valid(dict(b,code='40006')));self.assertFalse(res.is_valid(dict(b,data=None)))
    def test_quotas(self):
        for id in self.new:
            op=self.ops[id];q=op['rate_limits'];self.assertTrue(all(x['scope']=='uid' for x in q))
            if '.market.' in id:self.assertEqual([(x['group'],x['max'],x['window_ms']) for x in q],[('bitget.stockplus.market',10,1000),('local.bitget.stockplus.market.inflight',5,1)])
            elif '.trade.' in id:self.assertEqual([(x['group'],x['max'],x['window_ms']) for x in q],[('bitget.stockplus.trade',30,30000),('local.bitget.stockplus.trade.spacing',1,20)])
        for leaf in ('today-orders','history-orders'):
            op=self.ops['bitget.uta.stockplus.trade.'+leaf];self.assertIn({'name':'status','in':'query','serialization':'repeated'},op['parameters'])
        self.assertEqual(self.ops['bitget.uta.stockplus.trade.place-order']['effect'],'write')
if __name__=='__main__':unittest.main(verbosity=2)
