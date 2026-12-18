#!/usr/bin/env python3
"""Контракты торговых, административных, денежных и credential-операций UTA."""
import copy
import json
import sys
import unittest
from collections import Counter
from pathlib import Path

from jsonschema import Draft202012Validator

import bitget_review_expectations as review_expected

ROOT = Path(__file__).resolve().parents[2]
EX = ROOT / "exchanges/bitget"
sys.path.insert(0, str(ROOT / "scripts"))
import bitget_documentation as d


def load(path):
    return json.loads((EX / path).read_text())


class BatchCommandsAndFeeSimulation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r13-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        schema=load(EX/'schemas'/n);Draft202012Validator.check_schema(schema);return Draft202012Validator(schema)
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


class TransfersAndAccountSettings(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups);cls.manifest=load(EX/'manifest.json')
        cls.ops={o['id']:o for n in cls.manifest['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r15-review.json');cls.new={r['id']:r for r in cls.review['records']}
    def schema(self,n):
        s=load(EX/'schemas'/n);Draft202012Validator.check_schema(s);return Draft202012Validator(s)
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
                op=self.ops[id];src=self.source[r['group'],r['source_id']];raw=src['source_operation']
                digest=review_expected.SOURCE_BEFORE_R26.get((src['group'],src['id']),d.digest(raw))
                self.assertEqual(digest,r['source_sha256']);self.assertEqual((op['method'],op['path']),(src['method'],src['path']));self.assertIn(op['source'],src['source_urls'])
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


RECONCILED_COMMANDS={
    'account.borrow':('uta_trade_write','write',1),
    'account.repay':('uta_mgt_write','write',5),
    'account.set-margin':('uta_mgt_write','write',10),
    'account.deposit-account':('uta_mgt_write','admin',1),
    'trade.cancel-symbol-order':('uta_trade_write','write',5),
    'trade.close-positions':('uta_trade_write','write',5),
    'trade.countdown-cancel-all':('uta_trade_write','write',1),
    **{'trade.grid.'+leaf:('uta_trade_write','write',1) for leaf in (
        'add-investment','close-bot','create-bot','create-neutral-bot','modify-bot',
        'modify-grid-interval','modify-neutral-bot','modify-neutral-grid-interval')},
}

class ExternallyReconciledCommands(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups)
        cls.ops={o['id']:o for name in load(EX/'manifest.json')['operations'] for o in load(EX/name)}
        cls.review=load(EX/'research/contracts/rest-r17-review.json')
    def test_exact_review(self):
        self.assertEqual({r['id'] for r in self.review['records']},{'bitget.uta.'+k for k in RECONCILED_COMMANDS})
        self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
        self.assertTrue({'bitget.uta.'+k for k in RECONCILED_COMMANDS} <= review_expected.EXTERNAL_WRITES|review_expected.EXTERNAL_ADMINS)
        for r in self.review['records']:
            with self.subTest(id=r['id']):
                id=r['id'];op=self.ops[id];source=self.source[r['group'],r['source_id']];raw=source['source_operation']
                self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((op['method'],op['path']),(source['method'],source['path']))
                self.assertIn(op['source'],source['source_urls']);permission,effect,rate=RECONCILED_COMMANDS[id.removeprefix('bitget.uta.')]
                self.assertEqual((op['permissions'],op['effect'],op['auth'],op['retry']),([permission],effect,'bitget-rest-v1','none'))
                self.assertEqual(op['rate_limits'],[{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000}])
                self.assertTrue(r['external_reconciliation_reason']);self.assertEqual(review_expected.ROWS[id]['status'],'READY')
                req=load(EX/'schemas'/op['request_schema']);res=load(EX/'schemas'/op['response_variants']['success'])
                Draft202012Validator.check_schema(req);Draft202012Validator.check_schema(res);body=raw['requestBody']['content'][0]['schema']
                self.assertEqual(set(req['properties']),set(body['properties']));self.assertEqual(set(req.get('required',[])),set(body.get('required',[]))-{'clientOid'})
                request=load(EX/'examples'/(r['fixture']+'.request.json'));reply=load(EX/'examples'/(r['fixture']+'.success.json'))
                v=Draft202012Validator(req);v.validate(request);Draft202012Validator(res).validate(reply)
                self.assertFalse(v.is_valid(dict(request,unknown=1)))
                for key in req.get('required',[]):
                    bad=copy.deepcopy(request);del bad[key];self.assertFalse(v.is_valid(bad),key)
                self.assertFalse(Draft202012Validator(res).is_valid(dict(reply,code='40006')))


CFD_COPY_AND_LOAN_OPERATIONS = {
    'cfd.account.transfer': ('uta_mgt_write', 'transfer', 1),
    'cfd.trade.cancel-all': ('uta_trade_write', 'write', 1),
    'cfd.trade.cancel-order': ('uta_trade_write', 'write', 1),
    'cfd.trade.close-all-positions': ('uta_trade_write', 'write', 1),
    'cfd.trade.close-positions': ('uta_trade_write', 'write', 10),
    'cfd.trade.modify-order': ('uta_trade_write', 'write', 1),
    'cfd.trade.place-order': ('uta_trade_write', 'write', 1),
    'copy.futures.cancel-tpsl': ('uta_trade_write', 'write', 1),
    'copy.futures.close-all': ('uta_trade_write', 'write', 1),
    'copy.futures.close-positions': ('uta_trade_write', 'write', 1),
    'copy.futures.copy-transfer': ('uta_mgt_write', 'transfer', 1),
    'copy.futures.follower-settings': ('uta_trade_write', 'write', 1),
    'copy.futures.modify-follower-settings': ('uta_trade_write', 'write', 1),
    'copy.futures.modify-tpsl': ('uta_trade_write', 'write', 1),
    'copy.futures.place-tpsl': ('uta_trade_write', 'write', 1),
    'copy.futures.transfer': ('copy_futures_order_write', 'transfer', 1),
    'copy.futures.unfollow': ('uta_trade_write', 'write', 1),
    'loan.borrow': ('uta_mgt_write', 'write', 10),
    'loan.repay': ('uta_mgt_write', 'write', 10),
    'loan.revise-pledge': ('uta_mgt_write', 'write', 10),
}

class CfdCopyAndLoanCommands(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups, _ = d.baseline(EX)
        cls.source = d.by_record(groups)
        cls.ops = {o['id']: o for n in load(EX/'manifest.json')['operations']
                   for o in load(EX/n)}
        cls.review = load(EX/'research/contracts/rest-r18-review.json')
        cls.rows = {r['id']: r for r in cls.review['records']}

    def test_inventory(self):
        self.assertEqual(len(self.rows), len(self.review['records']))
        self.assertEqual(set(self.rows), {'bitget.uta.'+k for k in CFD_COPY_AND_LOAN_OPERATIONS})
        self.assertFalse(self.review['activated'])
        self.assertFalse(self.review['review_complete'])
        self.assertTrue(set(self.rows) <= set(self.ops))
        # Все операции трех групп из source baseline имеют дескриптор,
        # но это НЕ свидетельство успешной private live verification.
        routes = {(o['method'], o['path']) for o in self.ops.values()}
        groups = {'cfd-account', 'cfd-trade', 'copy-trading', 'crypto-loans'}
        self.assertTrue(all((s['method'], s['path']) in routes
                            for s in self.source.values() if s['group'] in groups))
        self.assertEqual(sum(r['query_to_body'] for r in self.rows.values()), 10)
        self.assertEqual({i for i in self.rows if i in review_expected.EXTERNAL_TRANSFERS},
                         {'bitget.uta.'+k for k, (_, e, _) in CFD_COPY_AND_LOAN_OPERATIONS.items() if e == 'transfer'})

    def test_contracts_and_fixtures(self):
        for id, row in self.rows.items():
            with self.subTest(id=id):
                o = self.ops[id]
                source = self.source[row['group'], row['source_id']]
                raw = source['source_operation']
                permission, effect, rate = CFD_COPY_AND_LOAN_OPERATIONS[id.removeprefix('bitget.uta.')]
                self.assertEqual((o['method'], o['path']), (source['method'], source['path']))
                self.assertEqual(d.digest(raw), row['source_sha256'])
                self.assertIn(o['source'], source['source_urls'])
                self.assertEqual((o['auth'], o['permissions'], o['effect'], o['retry'], o['body_format']),
                                 ('bitget-rest-v1', [permission], effect, 'none', 'json'))
                self.assertEqual(o['rate_limits'], [{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000}])
                self.assertEqual(row['hook'], 'external_'+effect)
                self.assertEqual(review_expected.ROWS[id]['status'], 'READY')
                req = load(EX/'schemas'/o['request_schema'])
                res = load(EX/'schemas'/o['response_variants']['success'])
                Draft202012Validator.check_schema(req)
                Draft202012Validator.check_schema(res)
                body = raw['requestBody']['content']
                if row['query_to_body']:
                    self.assertFalse(body)
                    self.assertIn('/legacy-docs/uta/copy/', row['wire_source'])
                    props = {p['name'] for p in raw['parameters']}
                    required = {p['name'] for p in raw['parameters'] if p['required']}
                else:
                    props = set(body[0]['schema']['properties'])
                    required = set(body[0]['schema'].get('required', []))
                if id == 'bitget.uta.loan.revise-pledge':
                    required.add('reviseType')
                self.assertEqual(set(req['properties']), props)
                self.assertEqual(set(req['required']), required)
                self.assertEqual({(p['name'],p['in']) for p in o['parameters']}, {(k,'body') for k in props})
                a = load(EX/'examples'/(row['fixture']+'.request.json'))
                b = load(EX/'examples'/(row['fixture']+'.success.json'))
                v = Draft202012Validator(req)
                v.validate(a)
                Draft202012Validator(res).validate(b)
                if not row['query_to_body']:
                    self.assertEqual(d.digest(d.load(EX/'examples'/(row['fixture']+'.request.json'))),
                                     d.digest(body[0]['examples'][0]['value']))
                self.assertEqual(d.digest(d.load(EX/'examples'/(row['fixture']+'.success.json'))),
                                 d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                self.assertFalse(v.is_valid(dict(a, unknown='1')))
                for key in required:
                    bad = copy.deepcopy(a)
                    del bad[key]
                    self.assertFalse(v.is_valid(bad), key)
                self.assertFalse(Draft202012Validator(res).is_valid(dict(b,code='40006')))
                if effect == 'transfer':
                    for key in ('targetUid', 'subUid', 'toUserId', 'address', 'clientOid'):
                        self.assertFalse(v.is_valid(dict(a, **{key:'999'})), key)

    def test_documented_conflict(self):
        row = self.rows['bitget.uta.copy.futures.unfollow']
        self.assertIn('source_conflict', row)
        v = Draft202012Validator(load(EX/'schemas/private-copy-futures-unfollow-request.json'))
        for close_type in ('market_close', 'instant_close'):
            self.assertFalse(v.is_valid({'projectId':'123','closeType':close_type}))
        self.assertTrue(v.is_valid({'projectId':'123','closeType':'follow_close'}))
        self.assertTrue(v.is_valid({'projectId':'123'}))


ADMIN_AND_ORDER_OPERATIONS = {
    'account/set-leverage': ('uta_mgt_write','admin',10),
    'account/adjust-account-mode': ('uta_mgt_write','admin',1),
    'account/set-collateral-type': ('uta_mgt_write','admin',2),
    'convert/small-assets-trade': ('uta_trade_write','write',10),
    'user/create-sub': ('uta_mgt_master_write','admin',10),
    'user/create-custody-sub': ('uta_mgt_master_write','admin',1),
    'account/create-stp-groups': ('uta_mgt_master_write','admin',20),
    'user/delete-sub': ('uta_mgt_master_write','admin',10),
    'user/freeze-sub': ('uta_mgt_master_write','admin',10),
    'account/add-groups-members': ('uta_mgt_master_write','admin',20),
    'account/remove-groups-members': ('uta_mgt_master_write','admin',20),
    'user/set-rate-limit-quota': ('uta_mgt_write','admin',5),
    'earn/cashplus/redeem': ('uta_mgt_write','write',1),
    'earn/elite-subscribe': ('uta_mgt_write','write',5),
    'earn/elite-redeem': ('uta_mgt_write','write',5),
    'earn/savings/redeem': ('uta_mgt_write','write',10),
    'earn/savings/subscribe': ('uta_mgt_write','write',10),
    'earn/sharkfin/subscribe': ('uta_mgt_write','write',10),
    'trade/modify-order': ('uta_trade_write','write',10),
    'trade/batch-modify-order': ('uta_trade_write','write',10),
    'trade/cancel-strategy-order': ('uta_trade_write','write',10),
    'trade/modify-strategy-order': ('uta_trade_write','write',10),
    'stockplus/asset/transfer': ('uta_mgt_trade_write','transfer',5),
    'stockplus/trade/place-order': ('uta_trade_write','write',30),
    'stockplus/trade/modify-order': ('uta_trade_write','write',30),
    'stockplus/trade/cancel-order': ('uta_trade_write','write',30),
}

SCOPES = {'account/adjust-account-mode':'optional_target', 'user/delete-sub':'sub_uid',
          'user/freeze-sub':'sub_uid','account/add-groups-members':'csv_uids',
          'account/remove-groups-members':'csv_uids','user/set-rate-limit-quota':'quota_uids'}

class AccountAdministrationAndOrders(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX)
        cls.source=d.by_record(groups)
        cls.ops={o['id']:o for n in load(EX/'manifest.json')['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r19-review.json')
        cls.rows={r['id']:r for r in cls.review['records']}
    def test_inventory(self):
        self.assertEqual(len(self.rows),len(self.review['records']))
        self.assertEqual(set(self.rows),{'bitget.uta.'+k.replace('/','.') for k in ADMIN_AND_ORDER_OPERATIONS})
        self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
        routes={(o['method'],o['path']) for o in self.ops.values()}
        self.assertTrue(all((s['method'],s['path']) in routes for s in self.source.values() if s['group'] in ('stock-plus','stp-group','institutional-rate-limit')))
        self.assertTrue(set(self.rows)<=set(self.ops))
    def test_wire_and_schema(self):
        for path,(permission,effect,rate) in ADMIN_AND_ORDER_OPERATIONS.items():
            id='bitget.uta.'+path.replace('/','.')
            with self.subTest(id=id):
                row=self.rows[id];o=self.ops[id];r=self.source[row['group'],row['source_id']];raw=r['source_operation']
                self.assertEqual((o['method'],o['path']),('POST','/api/v3/'+path))
                self.assertEqual((o['method'],o['path']),(r['method'],r['path']))
                digest=review_expected.SOURCE_BEFORE_R26.get((r['group'],r['id']),d.digest(raw))
                self.assertIn(o['source'],r['source_urls']);self.assertEqual(digest,row['source_sha256'])
                self.assertEqual((o['permissions'],o['effect'],o['auth'],o['retry']),([permission],effect,'bitget-rest-v1','none'))
                self.assertEqual(review_expected.ROWS[id]['status'],'READY');self.assertEqual(review_expected.ROWS[id]['hook'],'external_'+effect)
                self.assertEqual(row['scope'],SCOPES.get(path,'self'))
                if path.startswith('stockplus/trade/'):
                    self.assertEqual(o['rate_limits'],[{'group':'bitget.stockplus.trade','scope':'uid','max':30,'weight':1,'window_ms':30000},{'group':'local.bitget.stockplus.trade.spacing','scope':'uid','max':1,'weight':1,'window_ms':20}])
                else:
                    self.assertEqual(o['rate_limits'][0],{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000})
                    if path=='earn/savings/redeem':
                        self.assertEqual(o['rate_limits'][1]['window_ms'],60001)
                req=load(EX/'schemas'/o['request_schema']);res=load(EX/'schemas'/o['response_variants']['success'])
                Draft202012Validator.check_schema(req);Draft202012Validator.check_schema(res)
                a=load(EX/'examples'/(row['fixture']+'.request.json'));b=load(EX/'examples'/(row['fixture']+'.success.json'))
                v=Draft202012Validator(req);v.validate(a);Draft202012Validator(res).validate(b)
                self.assertEqual(d.digest(d.load(EX/'examples'/(row['fixture']+'.success.json'))),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                body=raw['requestBody']['content'];props=set(body[0]['schema']['properties']) if body else {p['name'] for p in raw['parameters']}
                self.assertEqual(row['query_to_body'],not bool(body))
                self.assertEqual(o['body_format'],'json_array' if path=='trade/batch-modify-order' else 'json')
                if path=='trade/batch-modify-order':
                    self.assertEqual(set(req['properties']['orders']['items']['properties']),props)
                    self.assertEqual(o['parameters'],[{'name':'orders','in':'body'}]);self.assertFalse(v.is_valid({'orders':[]}))
                    self.assertFalse(v.is_valid({'orders':a['orders']*11}))
                else:
                    self.assertEqual(set(req['properties']),props)
                    self.assertEqual({(p['name'],p['in']) for p in o['parameters']},{(k,'body') for k in props})
                self.assertFalse(v.is_valid(dict(a,unknown='1')))
                for key in req['required']:
                    bad=copy.deepcopy(a);del bad[key];self.assertFalse(v.is_valid(bad),key)
                self.assertFalse(Draft202012Validator(res).is_valid(dict(b,code='40006')))
                if effect=='transfer':
                    self.assertFalse(v.is_valid(dict(a,address='other')));self.assertFalse(v.is_valid(dict(a,targetUid='999')))


SCOPED_FINANCIAL_OPERATIONS = {
 'account/sub-master-transfer': ('POST','transfer','uta_mgt_write',5,'sub_to_master'),
 'account/move-positions': ('POST','transfer','uta_trade_master_write',1,'directed_pair'),
 'earn/cashplus/subscribe': ('POST','write','uta_mgt_write',1,'self'),
 'trade/place-reality-order': ('POST','write','uta_trade_write',5,'self'),
 'trade/cancel-reality-order': ('POST','write','uta_trade_write',5,'self'),
 'trade/place-strategy-order': ('POST','write','uta_trade_write',10,'self'),
 'broker/create-sub': ('POST','admin','uta_mgt_master_write',20,'self'),
 'broker/modify-sub': ('POST','admin','uta_mgt_master_write',20,'child'),
 'broker/modify-subaccount-email': ('POST','admin','uta_mgt_master_write',10,'child'),
 'broker/sub-deposit-address': ('POST','admin','uta_mgt_master_write',20,'child'),
 'ins-loan/bind-uid': ('POST','admin','uta_mgt',3,'risk_pair'),
 'account/deposit-address': ('GET','admin','uta_mgt',10,'self'),
 'account/sub-deposit-address': ('GET','admin','uta_mgt_master',10,'child'),
 'account/cancel-withdrawal': ('POST','withdraw','withdraw_write',1,'self'),
 'account/withdrawal': ('POST','withdraw','withdraw_write',1,'withdraw_destination'),
 'broker/sub-withdrawal': ('POST','withdraw','withdraw_master_write',20,'withdraw_child_destination'),
}

class ScopedFinancialCommands(unittest.TestCase):
 @classmethod
 def setUpClass(cls):
  groups,_=d.baseline(EX);cls.source=d.by_record(groups)
  cls.review=load(EX/'research/contracts/rest-r20-review.json')
  cls.rows={x['id']:x for x in cls.review['records']}
  cls.ops={o['id']:o for n in load(EX/'manifest.json')['operations'] for o in load(EX/n)}
 def test_inventory(self):
  self.assertEqual(len(self.rows),len(self.review['records']))
  self.assertEqual(set(self.rows),{'bitget.uta.'+k.replace('/','.') for k in SCOPED_FINANCIAL_OPERATIONS})
  self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
  self.assertEqual(len(self.ops),review_expected.COUNT)
  self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),review_expected.UNIQUE)
 def test_contracts(self):
  for path,(method,effect,permission,rate,scope) in SCOPED_FINANCIAL_OPERATIONS.items():
   id='bitget.uta.'+path.replace('/','.')
   with self.subTest(id=id):
    row=self.rows[id];o=self.ops[id];r=self.source[row['group'],row['source_id']];raw=r['source_operation']
    self.assertEqual((o['method'],o['path']),(method,'/api/v3/'+path))
    self.assertEqual((r['method'],r['path']),(method,o['path']))
    self.assertIn(o['source'],r['source_urls']);self.assertEqual(d.digest(raw),row['source_sha256'])
    self.assertEqual((o['permissions'],o['effect'],o['auth'],o['retry']),([permission],effect,'bitget-rest-v1','none'))
    self.assertEqual(row['scope'],scope)
    self.assertEqual(review_expected.ROWS[id]['status'],'READY')
    self.assertEqual(review_expected.ROWS[id]['hook'],'external_get_admin' if method=='GET' else 'external_'+effect)
    self.assertEqual(o['body_format'],'none' if method=='GET' else 'json')
    self.assertEqual(o['rate_limits'][0],{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000})
    req=load(EX/'schemas'/o['request_schema']);res=load(EX/'schemas'/o['response_variants']['success'])
    Draft202012Validator.check_schema(req);Draft202012Validator.check_schema(res)
    a=load(EX/'examples'/(row['fixture']+'.request.json'));b=load(EX/'examples'/(row['fixture']+'.success.json'))
    v=Draft202012Validator(req);v.validate(a);Draft202012Validator(res).validate(b)
    self.assertFalse(v.is_valid(dict(a,unknown_field='injected')))
    self.assertEqual({(p['name'],p['in']) for p in o['parameters']},{(k,'query' if method=='GET' else 'body') for k in req['properties']})
    self.assertEqual(d.digest(d.load(EX/'examples'/(row['fixture']+'.success.json'))),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
 def test_special_limits(self):
  op=self.ops['bitget.uta.account.move-positions'];self.assertEqual([(x['max'],x['window_ms']) for x in op['rate_limits']],[(1,1000),(1,30000),(100,86400000)])
  for action in ('place','cancel'):
   op=self.ops['bitget.uta.trade.'+action+'-reality-order'];self.assertEqual(op['rate_limits'][1]['group'],'bitget.uta.trade.'+action+'-order')
 def test_strategy_and_exact_decimal(self):
  op=self.ops['bitget.uta.trade.place-strategy-order'];s=load(EX/'schemas'/op['request_schema'])
  self.assertEqual(set(s['properties']['type']['enum']),{'tpsl','trigger','oco','trailing_stop','iceberg','twap'})
  for k in ('limitOffsetPercentage','limitOffsetSpread','twapTerminationPrice','twapTriggerPrice'):
   self.assertEqual(s['properties']['twapParams']['items']['properties'][k]['type'],'string')
  op=self.ops['bitget.uta.earn.cashplus.subscribe'];s=load(EX/'schemas'/op['request_schema'])
  self.assertEqual(s['properties']['amount']['type'],'string')


CREDENTIAL_P2P_AND_TAX_OPERATIONS={
 'user/sub-account/agent-create':('POST','credential',1),
 'user/create-sub-api':('POST','credential',10),
 'user/delete-sub-api':('POST','credential',10),
 'user/update-sub-api':('POST','credential',10),
 'broker/create-sub-apikey':('POST','credential',20),
 'broker/delete-sub-apikey':('POST','credential',20),
 'broker/query-sub-apikey':('GET','credential',20),
 'broker/modify-sub-apikey':('POST','credential',20),
 'user/create-custody-sub-api':('POST','credential',1),
 'p2p/ad-create':('POST','write',10),
 'p2p/ad-operate':('POST','write',10),
 'p2p/ad-update':('POST','write',3),
 'p2p/order-pay':('POST','write',10),
 'p2p/order-release':('POST','withdraw',10),
 'tax/records':('GET','read',1),
}

class CredentialP2pAndTaxContracts(unittest.TestCase):
 def test_full_scope(self):
  groups,_=d.baseline(EX);source=d.by_record(groups)
  ops={o['id']:o for n in load('manifest.json')['operations'] for o in load(n)}
  review=load('research/contracts/rest-r23-review.json')['records']
  self.assertEqual(len(review),15);self.assertEqual({r['id'] for r in review},{'bitget.uta.'+k.replace('/','.') for k in CREDENTIAL_P2P_AND_TAX_OPERATIONS})
  actual={(o['method'],o['path']) for o in ops.values()};official={(r['method'],r['path']) for r in source.values() if r['path'].startswith('/api/v3/')}
  self.assertEqual(len(actual),344);self.assertEqual(official-actual,{('POST','/api/v3/account/switch')});self.assertFalse(actual-official)
  for r in review:
   with self.subTest(id=r['id']):
    o=ops[r['id']];raw=source[r['group'],r['source_id']]['source_operation'];path=o['path'][8:];method,effect,rate=CREDENTIAL_P2P_AND_TAX_OPERATIONS[path]
    self.assertEqual((o['method'],o['effect'],o['rate_limits'][0]['max']),(method,effect,rate))
    self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual(o['retry'],'none');self.assertEqual(review_expected.ROWS[o['id']]['status'],'READY')
    req=load('schemas/'+o['request_schema']);res=load('schemas/'+o['response_variants']['success'])
    a=load('examples/'+r['fixture']+'.request.json');b=load('examples/'+r['fixture']+'.success.json')
    Draft202012Validator.check_schema(req);Draft202012Validator.check_schema(res);Draft202012Validator(req).validate(a);Draft202012Validator(res).validate(b)
    self.assertFalse(Draft202012Validator(req).is_valid(dict(a,injected='unknown')))
    self.assertEqual(d.digest(b),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
    loc='body' if effect=='credential' and method=='POST' else 'query'
    self.assertEqual({(p['name'],p['in']) for p in o['parameters']},{(k,loc) for k in req['properties']})


class FixedLoanContracts(unittest.TestCase):
    def test_exact_wire_and_official_examples(self):
        groups, _ = d.baseline(EX)
        sources = {r['path']: r for r in groups['account'] if '/fixed-loan/' in r['path']}
        ops = load('rest/uta-v3/private-rest-r26.json')
        self.assertEqual(len(ops), 7)
        self.assertEqual({o['path'] for o in ops}, set(sources))
        for op in ops:
            with self.subTest(operation=op['id']):
                source = sources[op['path']]
                raw = source['source_operation']
                is_read = source['method'] == 'GET'
                rate, permission = (10, 'uta_mgt') if is_read else (2, 'uta_trade_write')
                self.assertEqual((op['method'], op['permissions'], op['auth']),
                                 (source['method'], [permission], 'bitget-rest-v1'))
                self.assertEqual(op['rate_limits'], [{
                    'group': op['id'], 'scope': 'uid', 'max': rate, 'weight': 1, 'window_ms': 1000,
                }])
                self.assertIn(f'{rate}/sec/UID', raw['description'])
                self.assertEqual(op['retry'], 'safe_read' if is_read else 'none')
                self.assertEqual(review_expected.ROWS[op['id']]['hook'], 'reads' if is_read else 'external_write')
                request = load('schemas/' + op['request_schema'])
                success = load('schemas/' + op['response_variants']['success'])
                stem = op['request_schema'].removesuffix('-request.json')
                args = load('examples/' + stem + '.request.json')
                response = load('examples/' + stem + '.success.json')
                validator = Draft202012Validator(request)
                validator.validate(args)
                Draft202012Validator(success).validate(response)
                self.assertEqual(d.digest(response), d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
                if is_read:
                    self.assertEqual(op['parameters'], [{'name': p['name'], 'in': p['in']} for p in raw['parameters']])
                    self.assertEqual(request['required'], [p['name'] for p in raw['parameters'] if p['required']])
                else:
                    body = raw['requestBody']['content'][0]
                    self.assertEqual(request['required'], body['schema']['required'])
                    self.assertEqual(args, body['examples'][0]['value'])
                    self.assertEqual(op['body_format'], 'json')
                    self.assertFalse(validator.is_valid(dict(args, clientOid='unsupported')))
                for key in request['required']:
                    self.assertFalse(validator.is_valid({k: v for k, v in args.items() if k != key}))

    def test_assets_shape(self):
        groups, _ = d.baseline(EX)
        assets = next(r for r in groups['account'] if r['id'] == 'assetsBalanceGetAccountAssets')
        schema = Draft202012Validator(load('schemas/private-account-assets-success.json'))
        example = assets['source_operation']['responses'][0]['content'][0]['examples'][0]['value']
        example = json.loads(d.encode(example))
        schema.validate(example)
        schema.validate(load('examples/private-account-assets.success.json'))
        example['data']['assets'][0]['loan'] = 1
        self.assertFalse(schema.is_valid(example))


if __name__ == "__main__":
    unittest.main(verbosity=2)
