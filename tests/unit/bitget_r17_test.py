#!/usr/bin/env python3
"""Контрактные проверки нового набора внешне сверяемых команд UTA."""
import copy,json,sys,unittest
from pathlib import Path
from jsonschema import Draft202012Validator as V
ROOT=Path(__file__).resolve().parents[2];EX=ROOT/'exchanges/bitget'
sys.path.insert(0,str(ROOT/'scripts'));sys.dont_write_bytecode=True
import bitget_documentation as d
import bitget_review_expectations as expectations

EXPECTED={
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
def load(p):return json.loads(p.read_text())
class R17(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX);cls.source=d.by_record(groups)
        cls.ops={o['id']:o for name in load(EX/'manifest.json')['operations'] for o in load(EX/name)}
        cls.review=load(EX/'research/contracts/rest-r17-review.json')
    def test_exact_review(self):
        self.assertEqual({r['id'] for r in self.review['records']},{'bitget.uta.'+k for k in EXPECTED})
        self.assertFalse(self.review['activated']);self.assertFalse(self.review['review_complete'])
        self.assertTrue({'bitget.uta.'+k for k in EXPECTED} <= expectations.EXTERNAL_WRITES|expectations.EXTERNAL_ADMINS)
        for r in self.review['records']:
            with self.subTest(id=r['id']):
                id=r['id'];op=self.ops[id];source=self.source[r['group'],r['source_id']];raw=source['source_operation']
                self.assertEqual(d.digest(raw),r['source_sha256']);self.assertEqual((op['method'],op['path']),(source['method'],source['path']))
                self.assertIn(op['source'],source['source_urls']);permission,effect,rate=EXPECTED[id.removeprefix('bitget.uta.')]
                self.assertEqual((op['permissions'],op['effect'],op['auth'],op['retry']),([permission],effect,'bitget-rest-v1','none'))
                self.assertEqual(op['rate_limits'],[{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000}])
                self.assertTrue(r['external_reconciliation_reason']);self.assertEqual(expectations.ROWS[id]['status'],'DOCUMENTED')
                req=load(EX/'schemas'/op['request_schema']);res=load(EX/'schemas'/op['response_variants']['success'])
                V.check_schema(req);V.check_schema(res);body=raw['requestBody']['content'][0]['schema']
                self.assertEqual(set(req['properties']),set(body['properties']));self.assertEqual(set(req.get('required',[])),set(body.get('required',[]))-{'clientOid'})
                request=load(EX/'examples'/(r['fixture']+'.request.json'));reply=load(EX/'examples'/(r['fixture']+'.success.json'))
                v=V(req);v.validate(request);V(res).validate(reply)
                self.assertFalse(v.is_valid(dict(request,unknown=1)))
                for key in req.get('required',[]):
                    bad=copy.deepcopy(request);del bad[key];self.assertFalse(v.is_valid(bad),key)
                self.assertFalse(V(res).is_valid(dict(reply,code='40006')))
if __name__=='__main__':unittest.main(verbosity=2)
