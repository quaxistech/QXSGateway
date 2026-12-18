#!/usr/bin/env python3
"""Контракты приватных чтений UTA и Stock+, включая read-only POST."""
import copy
import json
import re
import sys
import unittest
from collections import Counter
from functools import cache
from pathlib import Path

from jsonschema import Draft202012Validator

import bitget_review_expectations as review_expected

ROOT = Path(__file__).resolve().parents[2]
EX = ROOT / "exchanges/bitget"
FIX = ROOT / "tests/unit/fixtures/bitget"
sys.path.insert(0, str(ROOT / "scripts"))
import bitget_documentation as d


def load(path):
    return json.loads((EX / path).read_text())


class SignedReadContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r10-review.json');cls.new={r['id']:r for r in cls.review['records']}
    @cache
    def schema(self,n):
        schema=load(EX/'schemas'/n);Draft202012Validator.check_schema(schema);return Draft202012Validator(schema)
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


class SignedReadsAndOrderEffects(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r11-review.json');cls.new={r['id']:r for r in cls.review['records']}
    @cache
    def schema(self,n):
        schema=load(EX/'schemas'/n);Draft202012Validator.check_schema(schema);return Draft202012Validator(schema)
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
                digest=review_expected.SOURCE_BEFORE_R26.get((src['group'],src['id']),d.digest(raw))
                self.assertEqual(digest,r['source_sha256']); self.assertEqual((o['method'],o['path']),(src['method'],src['path']));self.assertIn(o['source'],src['source_urls'])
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


class AccountAndInstitutionalReads(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r12-review.json');cls.new={r['id']:r for r in cls.review['records']}
    @cache
    def schema(self,n):
        schema=load(EX/'schemas'/n);Draft202012Validator.check_schema(schema);return Draft202012Validator(schema)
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


class StockPlusReadContracts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r14-review.json');cls.new={r['id']:r for r in cls.review['records']}
    @cache
    def schema(self,n):
        s=load(EX/'schemas'/n);Draft202012Validator.check_schema(s);return Draft202012Validator(s)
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


if __name__ == "__main__":
    unittest.main(verbosity=2)
