#!/usr/bin/env python3
"""Independent endpoint, permission and schema checks for r20; never sends HTTP."""
import json
from pathlib import Path
import sys
import unittest
from jsonschema import Draft202012Validator as V
ROOT = Path(__file__).resolve().parents[2]
EX = ROOT / 'exchanges/bitget'
sys.path.insert(0,str(ROOT/'scripts'))
sys.dont_write_bytecode=True
import bitget_documentation as d
import bitget_review_expectations as exp

EXPECTED = {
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

def load(p): return json.loads(p.read_text())

class R20(unittest.TestCase):
 @classmethod
 def setUpClass(cls):
  groups,_=d.baseline(EX);cls.source=d.by_record(groups)
  cls.review=load(EX/'research/contracts/rest-r20-review.json')
  cls.rows={x['id']:x for x in cls.review['records']}
  cls.ops={o['id']:o for n in load(EX/'manifest.json')['operations'] for o in load(EX/n)}
 def test_inventory(self):
  self.assertEqual(len(self.rows),len(self.review['records']))
  self.assertEqual(set(self.rows),{'bitget.uta.'+k.replace('/','.') for k in EXPECTED})
  self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
  self.assertEqual(len(self.ops),exp.COUNT)
  self.assertEqual(len({(o['method'],o['path']) for o in self.ops.values()}),exp.UNIQUE)
 def test_contracts(self):
  for path,(method,effect,permission,rate,scope) in EXPECTED.items():
   id='bitget.uta.'+path.replace('/','.')
   with self.subTest(id=id):
    row=self.rows[id];o=self.ops[id];r=self.source[row['group'],row['source_id']];raw=r['source_operation']
    self.assertEqual((o['method'],o['path']),(method,'/api/v3/'+path))
    self.assertEqual((r['method'],r['path']),(method,o['path']))
    self.assertIn(o['source'],r['source_urls']);self.assertEqual(d.digest(raw),row['source_sha256'])
    self.assertEqual((o['permissions'],o['effect'],o['auth'],o['retry']),([permission],effect,'bitget-rest-v1','none'))
    self.assertEqual(row['scope'],scope)
    self.assertEqual(exp.ROWS[id]['status'],'DOCUMENTED')
    self.assertEqual(exp.ROWS[id]['hook'],'external_get_admin' if method=='GET' else 'external_'+effect)
    self.assertEqual(o['body_format'],'none' if method=='GET' else 'json')
    self.assertEqual(o['rate_limits'][0],{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000})
    req=load(EX/'schemas'/o['request_schema']);res=load(EX/'schemas'/o['response_variants']['success'])
    V.check_schema(req);V.check_schema(res)
    a=load(EX/'examples'/(row['fixture']+'.request.json'));b=load(EX/'examples'/(row['fixture']+'.success.json'))
    v=V(req);v.validate(a);V(res).validate(b)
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

if __name__=='__main__':unittest.main()
