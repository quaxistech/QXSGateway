#!/usr/bin/env python3
"""r18: независимый набор UTA CFD, Copy Trading и Crypto Loans.

Сверяем точные method/path/permission/quota, source hash, schema и wire
формат. Никаких сетевых финансовых операций при запуске тестов.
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
import bitget_review_expectations as expectations

# Не вычисляем ожидаемый эффект/permission из generated header или descriptor.
EXPECTED = {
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


def load(p):
    return json.loads(p.read_text())


class R18(unittest.TestCase):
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
        self.assertEqual(set(self.rows), {'bitget.uta.'+k for k in EXPECTED})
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
        self.assertEqual({i for i in self.rows if i in expectations.EXTERNAL_TRANSFERS},
                         {'bitget.uta.'+k for k, (_, e, _) in EXPECTED.items() if e == 'transfer'})

    def test_contracts_and_fixtures(self):
        for id, row in self.rows.items():
            with self.subTest(id=id):
                o = self.ops[id]
                source = self.source[row['group'], row['source_id']]
                raw = source['source_operation']
                permission, effect, rate = EXPECTED[id.removeprefix('bitget.uta.')]
                self.assertEqual((o['method'], o['path']), (source['method'], source['path']))
                self.assertEqual(d.digest(raw), row['source_sha256'])
                self.assertIn(o['source'], source['source_urls'])
                self.assertEqual((o['auth'], o['permissions'], o['effect'], o['retry'], o['body_format']),
                                 ('bitget-rest-v1', [permission], effect, 'none', 'json'))
                self.assertEqual(o['rate_limits'], [{'group':id,'scope':'uid','max':rate,'weight':1,'window_ms':1000}])
                self.assertEqual(row['hook'], 'external_'+effect)
                self.assertEqual(expectations.ROWS[id]['status'], 'DOCUMENTED')
                req = load(EX/'schemas'/o['request_schema'])
                res = load(EX/'schemas'/o['response_variants']['success'])
                V.check_schema(req)
                V.check_schema(res)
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
                v = V(req)
                v.validate(a)
                V(res).validate(b)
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
                self.assertFalse(V(res).is_valid(dict(b,code='40006')))
                if effect == 'transfer':
                    for key in ('targetUid', 'subUid', 'toUserId', 'address', 'clientOid'):
                        self.assertFalse(v.is_valid(dict(a, **{key:'999'})), key)

    def test_documented_conflict(self):
        row = self.rows['bitget.uta.copy.futures.unfollow']
        self.assertIn('source_conflict', row)
        v = V(load(EX/'schemas/private-copy-futures-unfollow-request.json'))
        for close_type in ('market_close', 'instant_close'):
            self.assertFalse(v.is_valid({'projectId':'123','closeType':close_type}))
        self.assertTrue(v.is_valid({'projectId':'123','closeType':'follow_close'}))
        self.assertTrue(v.is_valid({'projectId':'123'}))


if __name__ == '__main__':
    unittest.main(verbosity=2)
