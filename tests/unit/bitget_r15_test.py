#!/usr/bin/env python3
"""Проверки контрактов переводов и административных команд."""
from collections import Counter
import bitget_review_expectations as review_expected
from pathlib import Path
import copy,json,sys,unittest
from jsonschema import Draft202012Validator as V
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d

def load(p):return json.loads(p.read_text())
class R15(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r15-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        s=load(EX/'schemas'/n);V.check_schema(s);return V(s)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertEqual({i for i,o in self.ops.items() if o['effect']=='write'},{'bitget.uta.trade.'+x for x in ('place-order','cancel-order','place-batch','cancel-batch')}|review_expected.EXTERNAL_WRITES|review_expected.DEMO_WRITES)
        self.assertEqual({i for i,o in self.ops.items() if o['effect'] in ('transfer','admin')},{'bitget.uta.account.'+x for x in ('transfer','sub-transfer','set-hold-mode','set-repay-mode','switch-deduct')}|review_expected.EXTERNAL_ADMINS|review_expected.EXTERNAL_TRANSFERS)
        self.assertEqual(len(self.new),6);self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
    def test_sources(self):
        for id,r in self.new.items():
            with self.subTest(id=id):
                op=self.ops[id];src=self.source[r['group'],r['source_id']];raw=src['source_operation'];self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((op['method'],op['path']),(src['method'],src['path']));self.assertIn(op['source'],src['source_urls'])
                req=self.schema(op['request_schema']);res=self.schema(op['response_variants']['success']);stem=r['fixture']
                if op['method']=='GET':keys={x['name'] for x in raw['parameters']};required={x['name'] for x in raw['parameters'] if x['required']}
                else:
                    body=raw['requestBody']['content'][0]['schema'];keys=set(body['properties']);required=set(body.get('required',[]))-{'clientOid'}
                    if id.endswith('.transfer'):keys.remove('symbol')
                self.assertEqual(set(req.schema['properties']),keys);self.assertEqual(set(req.schema['required']),required)
                req.validate(load(EX/'examples'/f'{stem}.request.json'));res.validate(load(EX/'examples'/f'{stem}.success.json'))
                self.assertEqual(d.digest(d.load(EX/'examples'/f'{stem}.success.json')),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                self.assertFalse(r['review_complete'])
    def test_boundaries(self):
        for id,r in self.new.items():
            op=self.ops[id];req=self.schema(op['request_schema']);res=self.schema(op['response_variants']['success']);stem=r['fixture'];a=load(EX/'examples'/f'{stem}.request.json');b=load(EX/'examples'/f'{stem}.success.json')
            self.assertFalse(req.is_valid(dict(a,unknown=1)))
            for k in req.schema['required']:
                x=copy.deepcopy(a);del x[k];self.assertFalse(req.is_valid(x))
            self.assertFalse(res.is_valid(dict(b,code='40006')));self.assertFalse(res.is_valid(dict(b,data=None)))
            if op['effect']=='transfer':
                for patch in ({'fromType':'isolated_margin'},{'toType':'futures'},{'clientOid':'external-id'},{'allowBorrow':'true'},{'amount':1}):self.assertFalse(req.is_valid(dict(a,**patch)))
    def test_permissions(self):
        for id,r in self.new.items():
            op=self.ops[id];self.assertEqual(op['permissions'],[r['permission']]);self.assertEqual(op['auth'],'bitget-rest-v1')
            self.assertEqual(op['rate_limits'],[{'group':id,'scope':'uid','max':r['documented_rate'],'weight':1,'window_ms':1000}])
            if op['method']=='POST':self.assertEqual(op['retry'],'none');self.assertEqual(op['body_format'],'json')
            else:self.assertEqual(op['effect'],'read');self.assertEqual(op['pagination']['response_path'],['data','cursor'])
        self.assertEqual(self.ops['bitget.uta.account.sub-master-transfer']['effect'],'transfer')
        self.assertEqual(self.ops['bitget.uta.account.withdrawal']['effect'],'withdraw')
if __name__=='__main__':unittest.main(verbosity=2)
