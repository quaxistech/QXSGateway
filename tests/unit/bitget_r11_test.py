#!/usr/bin/env python3
"""r11: точный официальный корпус, новые схемы и границы исполнения."""
import bitget_review_expectations as review_expected
from pathlib import Path
from collections import Counter
import json, re, sys, unittest
from jsonschema import Draft202012Validator as Validator
ROOT=Path(__file__).resolve().parents[2]; EX=ROOT/'exchanges/bitget'; FIX=ROOT/'tests/unit/fixtures/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d

def load(p):return json.loads(p.read_text())
class R11(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r11-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        schema=load(EX/'schemas'/n);Validator.check_schema(schema);return Validator(schema)
    def test_inventory(self):
        self.assertEqual(self.manifest['revision'],review_expected.REVISION)
        self.assertEqual(len(self.ops),review_expected.COUNT);self.assertEqual(len(self.new),32)
        self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
        self.assertEqual(Counter((o['method'],o['effect']) for o in self.ops.values()),review_expected.METHOD_EFFECT)
        self.assertEqual(Counter(o['auth'] for o in self.ops.values()),review_expected.AUTH)
        self.assertFalse(self.review['review_complete']);self.assertFalse(self.review['activated'])
        self.assertEqual({o['id'] for o in self.ops.values() if o['effect']=='write'},{'bitget.uta.trade.place-order','bitget.uta.trade.cancel-order','bitget.uta.trade.place-batch','bitget.uta.trade.cancel-batch'}|review_expected.EXTERNAL_WRITES|review_expected.DEMO_WRITES)
        registry=(ROOT/'src/exchanges/bitget/reviewed_rest.hpp').read_text()
        self.assertEqual(set(re.findall(r'\{"(bitget\.uta\.[^"]+)","(/api/v3/[^"]+)","([^"]+)"\}',registry)),{(o['id'],o['path'],o['permissions'][0]) for o in self.ops.values() if o['auth']!='none'})
    def test_sources(self):
        for r in self.new.values():
            with self.subTest(id=r['id']):
                o=self.ops[r['id']]; src=self.source[r['group'],r['source_id']];raw=src['source_operation']
                self.assertEqual(d.digest(raw),r['source_sha256']); self.assertEqual((o['method'],o['path']),(src['method'],src['path']));self.assertIn(o['source'],src['source_urls'])
                self.assertEqual(o['permissions'],[r['permission']]);self.assertEqual(o['rate_limits'],[{'group':o['id'],'scope':'uid','max':r['local_rate'],'weight':1,'window_ms':1000}]);self.assertLessEqual(r['local_rate'],r['documented_rate'])
                req=self.schema(o['request_schema']);res=self.schema(o['response_variants']['success']);self.assertFalse(req.schema['additionalProperties'])
                self.assertEqual(set(req.schema['properties']),{x['name'] for x in o['parameters']})
                if o['method']=='GET':
                    self.assertEqual(o['parameters'],[{'name':x['name'],'in':x['in']} for x in raw['parameters']]);self.assertEqual(req.schema['required'],[x['name'] for x in raw['parameters'] if x['required']]);self.assertEqual(o['retry'],'safe_read')
                else:
                    self.assertTrue(all(x['in']=='body' for x in o['parameters']));self.assertEqual(o['body_format'],'json');self.assertEqual(o['retry'],'none');self.assertIn('category',req.schema['required'])
                stem=r['fixture'];req.validate(load(EX/'examples'/f'{stem}.request.json'));res.validate(load(EX/'examples'/f'{stem}.success.json'))
                self.assertEqual(d.digest(d.load(EX/'examples'/f'{stem}.success.json')),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                self.assertFalse(r['review_complete'])
    def test_negatives(self):
        requests=load(FIX/'r11-negative-request.json');responses=load(FIX/'r11-negative-response.json');self.assertEqual((len(requests),len(responses)),(193,128))
        for r in requests:self.assertEqual(self.schema(self.ops[r['id']]['request_schema']).is_valid(r['params']),r['semantic'],r['id'])
        for r in responses:self.assertFalse(self.schema(self.ops[r['id']]['response_variants']['success']).is_valid(r['payload']),r['id'])
    def test_boundaries(self):
        management_writes={'bitget.uta.account.repay','bitget.uta.account.set-margin','bitget.uta.loan.borrow','bitget.uta.loan.repay','bitget.uta.loan.revise-pledge','bitget.uta.earn.cashplus.redeem','bitget.uta.earn.cashplus.subscribe','bitget.uta.earn.elite-subscribe','bitget.uta.earn.elite-redeem','bitget.uta.earn.savings.redeem','bitget.uta.earn.savings.subscribe','bitget.uta.earn.sharkfin.subscribe'}
        for o in self.ops.values():
            if o['effect']=='write' and not o['id'].startswith('bitget.uta.p2p.'):self.assertEqual((o['permissions'],o['pagination'],o['retry']),(['uta_mgt_write' if o['id'] in management_writes else 'uta_trade_write'],'none','none'))
        # Исторические девять lead GET сохраняют исходные права. Новые
        # follower/lead mutations проверяются независимо в r18.
        lead=[o for o in self.ops.values() if o['id'].startswith('bitget.uta.copy.futures.') and o['effect']=='read'];self.assertEqual(len(lead),9)
        self.assertEqual(Counter(o['permissions'][0] for o in lead),{'copy_futures_order':8,'copy_futures_position':1})
        self.assertEqual(self.ops['bitget.uta.cfd.account.financial-records']['pagination'],'none')
if __name__=='__main__':unittest.main(verbosity=2)
