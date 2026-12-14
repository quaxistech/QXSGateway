#!/usr/bin/env python3
"""Independent r19 acceptance of reviewed contracts, scope and wire choices.

All requests are synthetic fixtures. Running this test never contacts Bitget.
"""
import copy
import json
from pathlib import Path
import sys
import unittest
from jsonschema import Draft202012Validator as V
ROOT = Path(__file__).resolve().parents[2]
EX = ROOT / 'exchanges/bitget'
sys.path.insert(0, str(ROOT / 'scripts'))
sys.dont_write_bytecode = True
import bitget_documentation as d
import bitget_review_expectations as exp

# Expected permission/effect/rate is independent of the runtime descriptors.
EXPECTED = {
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

def load(p): return json.loads(p.read_text())

class R19(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX)
        cls.source=d.by_record(groups)
        cls.ops={o['id']:o for n in load(EX/'manifest.json')['operations'] for o in load(EX/n)}
        cls.review=load(EX/'research/contracts/rest-r19-review.json')
        cls.rows={r['id']:r for r in cls.review['records']}
    def test_inventory(self):
        self.assertEqual(len(self.rows),len(self.review['records']))
        self.assertEqual(set(self.rows),{'bitget.uta.'+k.replace('/','.') for k in EXPECTED})
        self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
        routes={(o['method'],o['path']) for o in self.ops.values()}
        self.assertTrue(all((s['method'],s['path']) in routes for s in self.source.values() if s['group'] in ('stock-plus','stp-group','institutional-rate-limit')))
        self.assertTrue(set(self.rows)<=set(self.ops))
    def test_wire_and_schema(self):
        for path,(permission,effect,rate) in EXPECTED.items():
            id='bitget.uta.'+path.replace('/','.')
            with self.subTest(id=id):
                row=self.rows[id];o=self.ops[id];r=self.source[row['group'],row['source_id']];raw=r['source_operation']
                self.assertEqual((o['method'],o['path']),('POST','/api/v3/'+path))
                self.assertEqual((o['method'],o['path']),(r['method'],r['path']))
                self.assertIn(o['source'],r['source_urls']);self.assertEqual(d.digest(raw),row['source_sha256'])
                self.assertEqual((o['permissions'],o['effect'],o['auth'],o['retry']),([permission],effect,'bitget-rest-v1','none'))
                self.assertEqual(exp.ROWS[id]['status'],'DOCUMENTED');self.assertEqual(exp.ROWS[id]['hook'],'external_'+effect)
                self.assertEqual(row['scope'],SCOPES.get(path,'self'))
                if path.startswith('stockplus/trade/'):
                    self.assertEqual(o['rate_limits'],[{'group':'bitget.stockplus.trade','scope':'uid','max':30,'weight':1,'window_ms':30000},{'group':'local.bitget.stockplus.trade.spacing','scope':'uid','max':1,'weight':1,'window_ms':20}])
                else:
                    self.assertEqual(o['rate_limits'][0],{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000})
                    if path=='earn/savings/redeem':
                        self.assertEqual(o['rate_limits'][1]['window_ms'],60001)
                req=load(EX/'schemas'/o['request_schema']);res=load(EX/'schemas'/o['response_variants']['success'])
                V.check_schema(req);V.check_schema(res)
                a=load(EX/'examples'/(row['fixture']+'.request.json'));b=load(EX/'examples'/(row['fixture']+'.success.json'))
                v=V(req);v.validate(a);V(res).validate(b)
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
                self.assertFalse(V(res).is_valid(dict(b,code='40006')))
                if effect=='transfer':
                    self.assertFalse(v.is_valid(dict(a,address='other')));self.assertFalse(v.is_valid(dict(a,targetUid='999')))

if __name__=='__main__':unittest.main(verbosity=2)
