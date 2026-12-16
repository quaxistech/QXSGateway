#!/usr/bin/env python3
"""Offline regression tests for bounded search-only inventory (synthetic responses)."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
import bitget_agent_inventory as inv


def response(data):
    return {'status': 'OK', 'raw_json': json.dumps({'jsonrpc':'2.0','id':'1','result':{'content':[{'type':'text','text':json.dumps(data)}]}})}


class InventoryTest(unittest.TestCase):
    def test_extract(self):
        doc = {
            'groups': [{'group': 'market', 'reads': 2, 'writes': 0, 'some': ['getTickers']},
                       {'group': 'data/crypto', 'reads': 1, 'writes': 0, 'some': ['crypto_spot_ticker']}],
            'results': [{'group': 'market', 'name': 'getTickers', 'tool': 'read', 'login': False, 'params': [],
                         'call': {'tool': 'read', 'arguments': {'name': 'getTickers', 'params': {}}}}],
            'more': ['otherName', 'not an identifier'],
            'call': {'name': 'ignore', 'tool': 'write'},
        }
        docs = inv.documents(inv.decode(response(doc)['raw_json']))
        names, groups, details, advertised = inv.candidates(docs)
        self.assertEqual(names, {'getTickers', 'otherName', 'crypto_spot_ticker'})
        self.assertEqual(groups, {'market', 'data/crypto'})
        self.assertEqual(details, {('market', 'read', 'getTickers')})
        self.assertEqual(advertised['data/crypto'], {'read': 1, 'write': 0})

    def test_resume_archive_does_not_repeat_queries(self):
        args = {'query': '', 'domain': '', 'kind': '', 'limit': 10}
        doc = {'groups': [{'group': 'data/crypto', 'reads': 2, 'writes': 0, 'some': ['crypto_spot_ticker']}]}
        with tempfile.TemporaryDirectory() as name:
            path = Path(name)
            archive = path / 'evidence.zip'
            with zipfile.ZipFile(archive, 'w') as evidence:
                evidence.writestr('public-inventory/search-0001.json',
                                  json.dumps({'arguments': args, 'response': response(doc)}))
                evidence.writestr('status.json', '{}')
            seen = []

            def call(values):
                seen.append(values)
                return response({'results': []})

            summary = inv.collect(call, path, 32, pause=0, previous=inv.archived_replies(archive))
            self.assertNotIn(args, seen)
            self.assertIn({'query': '', 'domain': 'data/crypto', 'kind': 'read', 'limit': 10}, seen)
            self.assertEqual(summary['reused_requests'], 1)
            self.assertEqual(summary['advertised_group_differences'], {'data/crypto': {'read': 2, 'write': 0}})
            self.assertFalse(summary['advertised_counts_match'])
            self.assertFalse(summary['coverage_proven'])

    def test_raw_and_bound(self):
        with tempfile.TemporaryDirectory() as name:
            p = Path(name)
            seen = []
            def call(args):
                seen.append(args)
                return response({'more':['otherName']})
            result = inv.collect(call,p,2,pause=0)
            self.assertEqual(result['requests'],2)
            self.assertGreater(result['queue_remaining'],0)
            self.assertFalse(result['coverage_proven'])
            self.assertEqual(result['production_operations_approved'],0)
            self.assertEqual(inv.decode((p/'search-0001.json').read_text())['response'],response({'more':['otherName']}))
            self.assertTrue(all(set(x)=={'query','domain','kind','limit'} for x in seen))

    def test_error_stop(self):
        with tempfile.TemporaryDirectory() as name:
            result=inv.collect(lambda _: {'status':'RATE_LIMITED'},Path(name),20,pause=0)
            self.assertEqual(result['failed_requests'],[1,2,3])
            self.assertGreater(result['queue_remaining'],0)

    def test_duplicates(self):
        with self.assertRaises(RuntimeError):
            inv.decode('{"name":"a","name":"b"}')

    def test_plain_text(self):
        self.assertEqual(inv.documents({'jsonrpc':'2.0','result':{'content':[{'type':'text','text':'plain prose'}]}}),[])

    def test_evidence(self):
        evidence=inv.decode((inv.EVIDENCE/'current-tools.json').read_bytes())
        self.assertEqual(evidence['version'],'2025-11-25')
        self.assertEqual({x['name'] for x in evidence['tools']},{'search','read','write'})
        review = inv.decode(inv.REVIEWED_TOOLS.read_bytes())
        self.assertEqual(len({entry['id'] for entry in review['operations']}), len(review['operations']))
        by_name = {descriptor['name']: descriptor for descriptor in evidence['tools']}
        search = [entry for entry in review['operations'] if entry['id'] == inv.OP]
        self.assertEqual(len(search), 1)
        self.assertEqual(search[0]['descriptor'], by_name['search'])
        for entry in review['operations']:
            with self.subTest(operation=entry['id']):
                name = entry['descriptor']['name']
                self.assertEqual(entry['descriptor'], by_name[name])
                self.assertEqual((entry['access'], entry['effect']), ('public', 'read'))
                if name == 'read':
                    selector = entry['fixed_arguments']['name']
                    self.assertEqual(entry['action_request_schema']['properties']['name']['const'], selector)
                    self.assertEqual(entry['action_success_schema']['properties']['operationId']['const'], selector)


if __name__=='__main__':
    unittest.main()
