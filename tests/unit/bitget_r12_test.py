#!/usr/bin/env python3
"""r12: source provenance, exact request/response variants and effect boundary."""
from collections import Counter
import bitget_review_expectations as review_expected
from pathlib import Path
import json, re, sys, unittest
from jsonschema import Draft202012Validator as Validator
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget';FIX=ROOT/'tests/unit/fixtures/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d

def load(p):return json.loads(p.read_text())
class R12(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r12-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        schema=load(EX/'schemas'/n);Validator.check_schema(schema);return Validator(schema)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(len(self.new),32)
        self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertEqual(Counter(o['auth'] for o in self.ops.values()),review_expected.AUTH)
        self.assertEqual({r['id'] for r in load(EX/'coverage.json')},set(self.ops))
        self.assertFalse(self.review['review_complete']);self.assertFalse(self.review['activated'])
        self.assertEqual(Counter(r['group'] for r in self.new.values()),{'affiliate':9,'broker':8,'p2p':12,'trading':3})
        registry=(ROOT/'src/exchanges/bitget/reviewed_rest.hpp').read_text()
        self.assertEqual(set(re.findall(r'\{"(bitget\.uta\.[^"]+)","(/api/v3/[^"]+)","([^"]+)"\}',registry)),{(o['id'],o['path'],o['permissions'][0]) for o in self.ops.values() if o['auth']!='none'})
    def test_sources(self):
        for r in self.new.values():
            with self.subTest(id=r['id']):
                o=self.ops[r['id']];src=self.source[r['group'],r['source_id']];raw=src['source_operation']
                self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((o['method'],o['path']),(src['method'],src['path']));self.assertIn(o['source'],src['source_urls'])
                self.assertEqual(o['permissions'],[r['permission']]);self.assertEqual(o['effect'],'read')
                self.assertEqual(o['rate_limits'],[{'group':o['id'],'scope':'uid','max':r['local_rate'],'weight':1,'window_ms':1000}])
                self.assertLessEqual(r['local_rate'],r['documented_rate']);self.assertRegex(raw['description'],rf'Rate limit: {r["documented_rate"]}\b')
                req=self.schema(o['request_schema']);res=self.schema(o['response_variants']['success']);self.assertFalse(req.schema['additionalProperties'])
                self.assertEqual(set(req.schema['properties']),{x['name'] for x in o['parameters']})
                if o['method']=='GET':
                    self.assertEqual(o['parameters'],[{'name':x['name'],'in':x['in']} for x in raw['parameters']]);self.assertEqual(req.schema['required'],[x['name'] for x in raw['parameters'] if x['required']]);self.assertEqual(o['retry'],'safe_read')
                else:
                    body=raw['requestBody']['content'][0]['schema'];self.assertEqual(set(body['properties']),set(req.schema['properties']));self.assertEqual(req.schema['required'],body['required']);self.assertTrue(all(x['in']=='body' for x in o['parameters']));self.assertEqual((o['body_format'],o['retry']),('json','none'))
                stem=r['fixture'];req.validate(load(EX/'examples'/f'{stem}.request.json'));res.validate(load(EX/'examples'/f'{stem}.success.json'))
                official=raw['responses'][0]['content'][0]['examples'];self.assertEqual(bool(official),r['official_response_example'])
                if official:self.assertEqual(d.digest(d.load(EX/'examples'/f'{stem}.success.json')),d.digest(official[0]['value']))
                self.assertFalse(r['review_complete'])
    def test_negatives(self):
        requests=load(FIX/'r12-negative-request.json');responses=load(FIX/'r12-negative-response.json');self.assertEqual((len(requests),len(responses)),(420,200))
        for r in requests:self.assertEqual(self.schema(self.ops[r['id']]['request_schema']).is_valid(r['params']),r['semantic'],r['id'])
        for r in responses:self.assertFalse(self.schema(self.ops[r['id']]['response_variants']['success']).is_valid(r['payload']),r['id'])
    def test_boundaries(self):
        self.assertEqual(self.ops['bitget.uta.broker.query-sub-apikey']['effect'],'credential')
        self.assertEqual({o['id'] for o in self.ops.values() if o['effect']=='write'},{'bitget.uta.trade.place-order','bitget.uta.trade.cancel-order','bitget.uta.trade.place-batch','bitget.uta.trade.cancel-batch'}|review_expected.EXTERNAL_WRITES|review_expected.DEMO_WRITES)
        post={o['id'] for o in self.ops.values() if o['method']=='POST' and o['effect']=='read'}
        self.assertEqual(post,{'bitget.uta.account.max-open-available','bitget.uta.trade.grid.validate','bitget.uta.trade.grid.validate-neutral','bitget.uta.p2p.fee-simulate'})
        for id in self.new:
            op=self.ops[id]
            if id.startswith(('bitget.uta.broker.','bitget.uta.affiliate.')):self.assertEqual(op['permissions'],['signed-key-master'])
            if id.startswith('bitget.uta.p2p.'):self.assertEqual(op['permissions'],['signed-key'])
            if id in post:self.assertEqual(op['retry'],'none')
        self.assertEqual(self.ops['bitget.uta.broker.sub-list']['pagination'],{'kind':'last_item_cursor','request_parameter':'cursor','response_path':['data','subList','subUid']})
        self.assertEqual(self.ops['bitget.uta.affiliate.sub-customer-list']['pagination']['response_path'],['data','minId'])
        self.assertEqual(self.ops['bitget.uta.p2p.all-orders']['pagination']['response_path'],['data','nextId'])
        # Exact conflicting official shapes; do not broaden them to arbitrary JSON.
        envelope={'code':'00000','msg':'success','requestTime':1797004800000}
        for id,data in [('bitget.uta.affiliate.customer-kyc-result',{'uid':'1','kycResult':'passed','endId':'2'}),('bitget.uta.affiliate.sub-customer-list',{'uid':'1','registerTime':'2'}),('bitget.uta.affiliate.customer-list',[{'uid':'1','registerTime':'2'}])]:
            self.schema(self.ops[id]['response_variants']['success']).validate(dict(envelope,data=data))
        # New catalog revision must preserve the reviewed r11 reconciliation rule.
        text=(ROOT/'src/exchanges/bitget/private_rest.cpp').read_text();self.assertIn('{"bitget-2026-12-13-r11","bitget-2026-12-13-r12","bitget-2026-12-13-r13","bitget-2026-12-13-r14","bitget-2026-12-14-r15"}',text)
if __name__=='__main__':unittest.main(verbosity=2)
