#!/usr/bin/env python3
"""Проверка точного остатка UTA REST. Сеть и реальные секреты не используются."""
import json,sys,unittest
from pathlib import Path
from jsonschema import Draft202012Validator as V
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget'
sys.path.insert(0,str(ROOT/'scripts'))
import bitget_documentation as d
import bitget_review_expectations as exp
EXPECTED={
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
def load(p):return json.loads((EX/p).read_text())
class R23(unittest.TestCase):
 def test_full_scope(self):
  groups,_=d.baseline(EX);source=d.by_record(groups)
  ops={o['id']:o for n in load('manifest.json')['operations'] for o in load(n)}
  review=load('research/contracts/rest-r23-review.json')['records']
  self.assertEqual(len(review),15);self.assertEqual({r['id'] for r in review},{'bitget.uta.'+k.replace('/','.') for k in EXPECTED})
  actual={(o['method'],o['path']) for o in ops.values()};official={(r['method'],r['path']) for r in source.values() if r['path'].startswith('/api/v3/')}
  self.assertEqual(len(actual),337);self.assertEqual(official-actual,{('POST','/api/v3/account/switch')});self.assertFalse(actual-official)
  for r in review:
   with self.subTest(id=r['id']):
    o=ops[r['id']];raw=source[r['group'],r['source_id']]['source_operation'];path=o['path'][8:];method,effect,rate=EXPECTED[path]
    self.assertEqual((o['method'],o['effect'],o['rate_limits'][0]['max']),(method,effect,rate))
    self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual(o['retry'],'none');self.assertEqual(exp.ROWS[o['id']]['status'],'DOCUMENTED')
    req=load('schemas/'+o['request_schema']);res=load('schemas/'+o['response_variants']['success'])
    a=load('examples/'+r['fixture']+'.request.json');b=load('examples/'+r['fixture']+'.success.json')
    V.check_schema(req);V.check_schema(res);V(req).validate(a);V(res).validate(b)
    self.assertFalse(V(req).is_valid(dict(a,injected='unknown')))
    self.assertEqual(d.digest(b),d.digest(raw['responses'][0]['content'][0]['examples'][0]['value']))
    loc='body' if effect=='credential' and method=='POST' else 'query'
    self.assertEqual({(p['name'],p['in']) for p in o['parameters']},{(k,loc) for k in req['properties']})
if __name__=='__main__':unittest.main()
