#!/usr/bin/env python3
"""r13: проверка источников, wire-shape и fail-closed границ batch."""
from collections import Counter
import bitget_review_expectations as review_expected
from pathlib import Path
import copy,json,sys,unittest
from jsonschema import Draft202012Validator as Validator
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d

def load(p):return json.loads(p.read_text())
class R13(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r13-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        schema=load(EX/'schemas'/n);Validator.check_schema(schema);return Validator(schema)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertEqual({r['id'] for r in load(EX/'coverage.json')},set(self.ops))
        self.assertFalse(self.review['review_complete']);self.assertFalse(self.review['activated']);self.assertEqual(len(self.new),3)
    def test_sources_and_shapes(self):
        for id,r in self.new.items():
            with self.subTest(id=id):
                o=self.ops[id];src=self.source[r['group'],r['source_id']];raw=src['source_operation']
                self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((o['method'],o['path']),(src['method'],src['path']));self.assertIn(o['source'],src['source_urls'])
                self.assertFalse(r['review_complete']);self.assertEqual(o['retry'],'none');self.assertEqual(o['pagination'],'none')
                req=self.schema(o['request_schema']);res=self.schema(o['response_variants']['success'])
                stem=r['fixture'];example=load(EX/'examples'/f'{stem}.request.json');req.validate(example)
                res.validate(load(EX/'examples'/f'{stem}.success.json'))
                self.assertEqual(d.digest(d.load(EX/'examples'/f'{stem}.success.json')),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                if o['effect']=='write':
                    self.assertEqual(o['body_format'],'json_array');self.assertEqual(o['permissions'],['uta_trade_write'])
                    self.assertEqual(o['parameters'],[{'name':'orders','in':'body'}]);self.assertEqual(req.schema['required'],['orders'])
                    rows=req.schema['properties']['orders'];self.assertEqual((rows['minItems'],rows['maxItems']),(1,20))
                    doc=raw['requestBody']['content'][0]['schema'];self.assertEqual(set(rows['items']['properties']),set(doc['properties']));self.assertEqual(rows['items']['required'],doc['required'])
                    self.assertEqual(o['rate_limits'][0]['max'],5);self.assertIn('5/sec/UID',raw['description']);self.assertIn('20 orders',raw['description'])
                else:
                    self.assertEqual(o['permissions'],['signed-key-write']);self.assertEqual(o['body_format'],'json');self.assertEqual(o['rate_limits'][0]['max'],10)
                    self.assertEqual(o['parameters'],[{'name':p['name'],'in':'body'} for p in raw['parameters']]);self.assertEqual(req.schema['required'],[p['name'] for p in raw['parameters'] if p['required']])
                    self.assertIn('Fee-Simulate',r['supplemental_source'])
    def test_schema_mutants(self):
        # JSON-schema negatives: отдельно от cross-field semantics в native test.
        for id,r in self.new.items():
            with self.subTest(id=id):
                o=self.ops[id];req=self.schema(o['request_schema']);res=self.schema(o['response_variants']['success']);stem=r['fixture']
                request=load(EX/'examples'/f'{stem}.request.json');response=load(EX/'examples'/f'{stem}.success.json')
                for key in req.schema['required']:
                    x=copy.deepcopy(request);del x[key];self.assertFalse(req.is_valid(x))
                x=dict(request,unknown='unexpected');self.assertFalse(req.is_valid(x))
                if o['effect']=='write':
                    self.assertFalse(req.is_valid({'orders':[]}));self.assertFalse(req.is_valid({'orders':[request['orders'][0]]*21}))
                    self.assertFalse(req.is_valid(request['orders']))
                    for key in req.schema['properties']['orders']['items']['required']:
                        x=copy.deepcopy(request);del x['orders'][0][key];self.assertFalse(req.is_valid(x))
                    self.assertFalse(res.is_valid(dict(response,data={})));self.assertFalse(res.is_valid(dict(response,data=[{}])))
                else:
                    self.assertFalse(req.is_valid(dict(request,side='invalid')));self.assertFalse(req.is_valid(dict(request,amount=1)))
                for key in res.schema['required']:
                    x=copy.deepcopy(response);del x[key];self.assertFalse(res.is_valid(x))
    def test_boundaries(self):
        self.assertEqual({id for id,o in self.ops.items() if o['effect']=='write'},{'bitget.uta.trade.place-order','bitget.uta.trade.cancel-order','bitget.uta.trade.place-batch','bitget.uta.trade.cancel-batch'}|review_expected.EXTERNAL_WRITES|review_expected.DEMO_WRITES)
        self.assertEqual(self.ops['bitget.uta.trade.batch-modify-order']['effect'],'write')
        self.assertEqual(self.ops['bitget.uta.account.transfer']['effect'],'transfer')
        self.assertEqual(self.ops['bitget.uta.broker.query-sub-apikey']['effect'],'credential')
        registry=(ROOT/'src/exchanges/bitget/private_rest.cpp').read_text()
        self.assertIn('{"bitget-2026-12-13-r11","bitget-2026-12-13-r12","bitget-2026-12-13-r13","bitget-2026-12-13-r14","bitget-2026-12-14-r15"}',registry)
if __name__=='__main__':unittest.main(verbosity=2)
