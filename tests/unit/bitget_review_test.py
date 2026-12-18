#!/usr/bin/env python3
"""Проверка принятого снимка источника и десяти runtime-кандидатов.

Без сети, без credentials. C++ conformance отдельно проверяет фактическую
подготовку wire, schemas, quota charges и fake upstream.
"""
import bitget_review_expectations as review_expected
from pathlib import Path
import sys
import unittest
from collections import Counter

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'))
sys.dont_write_bytecode=True
import bitget_documentation as d

EX=ROOT/'exchanges/bitget'
CORPUS=EX/'research/contracts'
STATS='rest/uta-v3/trading-stats.json'
PERIODS={
    'futures-account-long-short':['5m','15m','30m','1h','2h','4h','6h','12h'],
    'futures-position-long-short':['5m','15m','30m','1h','2h','4h','6h','12h'],
    'futures-active-buy-sell':['5m','15m','30m','1h','2h','4h','6h','12h','1d'],
    'futures-long-short':['5m','15m','30m','1h','2h','4h','6h','12h','1Dutc'],
    'margin-isolated-borrow':['24h','30d'],
    'margin-long-short':['24h','30d'],
    'margin-loan-growth':['24h','30d'],
    'spot-fund-flow':['15m','30m','1h','2h','4h','1d'],
}
CHANGES={('account','marginBorrowRepay'),('market','tradingStatsGetFuturesAccountLongShort'),
    ('market','tradingStatsGetFuturesLongShort'),('market','tradingStatsGetFuturesPositionLongShort'),
    ('trading','utaTradePositionGetPositionADLRank'),('market','publicGetAnnouncements')}

class ReviewTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        groups,_=d.baseline(EX)
        cls.records=groups;cls.by_record=d.by_record(groups)
        cls.report=d.load(CORPUS/'rest-review-20261213.json')
        cls.ops=d.load(EX/STATS)

    def test_exact_current_corpus(self):
        report=self.report
        self.assertIs(report['activated'],False)
        self.assertIs(report['semantic_review_complete'],False)
        expected={(r['group'],r['id']):r for r in report['records']}
        self.assertEqual(len(expected),len(report['records']))
        self.assertEqual(len(expected),342)
        self.assertEqual(set(self.by_record)-set(expected),{
            ('account','marginBorrowFixedLoan'+name) for name in
            ('Borrow','GetHistoryOrders','GetMaxRenewable','GetOrders','GetRates','Renew','Repay')
        })
        self.assertLessEqual(expected.keys(),self.by_record.keys())
        self.assertEqual({k for k,r in expected.items() if r['old_sha256']!=r['current_sha256']},CHANGES)
        self.assertEqual({(r['group'],r['id']) for r in report['changes']},CHANGES)
        changed=set()
        for k,row in expected.items():
            with self.subTest(key=k):
                current=self.by_record[k]
                self.assertEqual((current['method'],current['path']),(row['method'],row['path']))
                if d.digest(current['source_operation'])!=row['current_sha256']:
                    changed.add(k)
        self.assertEqual(changed,review_expected.R26_SOURCE_UPDATES)
        self.assertTrue(all(r['executable'] is False for r in self.by_record.values()))
        for r in report['changes']:
            self.assertEqual(d.digest(r['current']['source_operation']),expected[(r['group'],r['id'])]['current_sha256'])

    def test_derived_evidence(self):
        repay=self.by_record['account','marginBorrowRepay']
        self.assertEqual([x['description'] for x in repay['financial_evidence'] if x.get('field')=='repayAmount'],['Repayment amount (USD)'])
        adl=self.by_record['trading','utaTradePositionGetPositionADLRank']
        case=next(x for x in adl['structural_cases'] if x['name']=='response-0-0')
        # Сохраняем источник и его известное противоречие, не делаем его READY.
        self.assertEqual(case['schema']['properties']['data']['type'],'object')
        self.assertEqual(case['schema']['properties']['data']['properties']['adlPositionRank'],{'type':'string'})
        self.assertEqual(case['examples'][0]['value']['data'][0]['adlPositionRank'],'0.9400')
        for k in CHANGES:
            if k[1].startswith('tradingStats'):
                self.assertEqual(self.by_record[k]['rate_evidence'],['10/sec/IP'])

    def test_trading_stats_complete(self):
        source={r['path']:r for r in self.records['market'] if r['tag']=='trading-stats'}
        self.assertEqual(len(self.ops),10)
        self.assertEqual(len(source),10)
        self.assertEqual({r['path'] for r in self.ops},set(source))
        self.assertEqual(len({r['id'] for r in self.ops}),10)
        manifest=d.load(EX/'manifest.json')
        self.assertIn(STATS,manifest['operations'])
        self.assertEqual(manifest['revision'],review_expected.REVISION)
        coverage={r['id']:r for r in d.load(EX/'coverage.json')}
        self.assertEqual(len(coverage),review_expected.COUNT)
        for op in self.ops:
            slug=op['path'].rsplit('/',1)[1]
            with self.subTest(operation=slug):
                self.assertEqual((op['method'],op['auth'],op['permissions'],op['effect'],op['retry'],op['pagination']),('GET','none',[],'read','safe_read','none'))
                upstream=source[op['path']]['source_operation']
                self.assertEqual(op['parameters'],[{'name':p['name'],'in':p['in']} for p in upstream['parameters']])
                req=d.load(EX/'schemas'/op['request_schema'])
                self.assertEqual(set(req['properties']),{p['name'] for p in upstream['parameters']})
                self.assertEqual(req['required'],['symbol'])
                self.assertIs(req['additionalProperties'],False)
                if slug in PERIODS:
                    self.assertEqual(req['properties']['period']['enum'],PERIODS[slug])
                else:self.assertNotIn('period',req['properties'])
                rate=op['rate_limits'][0]
                self.assertEqual(int(rate['max']),10 if slug in ('futures-account-long-short','futures-position-long-short','futures-long-short') else 1)
                self.assertEqual(rate['scope'],'ip');self.assertEqual(rate['group'],op['id']);self.assertEqual(int(rate['window_ms']),1000)
                self.assertEqual(int(rate['weight']),1)
                self.assertIn(f"{int(rate['max'])}/sec/IP",upstream['description'])
                self.assertEqual(coverage[op['id']]['status'],'LIVE_VERIFIED')
                self.assertEqual(coverage[op['id']]['source'],op['source'])
                response_schema=d.load(EX/'schemas'/op['response_variants']['success'])
                self.assertEqual(response_schema['properties']['data']['type'],'object' if slug=='spot-fund-flow' else 'array')
                fixture=d.load(EX/'examples'/f'{slug}.success.json')
                self.assertEqual(d.digest(fixture),d.digest(upstream['responses'][0]['content'][0]['examples'][0]['value']))
                self.assertIn(op['request_schema'],manifest['schemas'])
                self.assertIn(op['response_variants']['success'],manifest['schemas'])

    def test_coverage_and_no_false_activation(self):
        ledger=d.ledger(EX,self.records)
        self.assertEqual((ledger['rest_unique'],ledger['rest_catalogued'],ledger['rest_uncatalogued']),(review_expected.BASELINE,review_expected.UNIQUE,review_expected.BASELINE-review_expected.UNIQUE))
        self.assertIs(ledger['full_review_complete'],False)
        self.assertIs(ledger['mcp_tools_verified'],False)
        self.assertEqual(Counter(x['catalog_status'] for r in ledger['rest'] for x in r['runtime_records']),review_expected.STATUS)
        self.assertTrue(all(not r['executable'] for r in ledger['rest']))

if __name__=='__main__':unittest.main(verbosity=2)
