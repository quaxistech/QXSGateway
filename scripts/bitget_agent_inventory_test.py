#!/usr/bin/env python3
"""Offline regression tests for bounded search-only inventory (synthetic responses)."""
import json
from pathlib import Path
import tempfile
import unittest
import bitget_agent_inventory as inv


def response(data):
    return {'status': 'OK', 'raw_json': json.dumps({'jsonrpc':'2.0','id':'1','result':{'content':[{'type':'text','text':json.dumps(data)}]}})}


class InventoryTest(unittest.TestCase):
    def test_extract(self):
        doc = {'groups': [{'name': 'market'}, 'account'], 'results': [{'name': 'getTickers', 'tool': 'read', 'login': False, 'params': {}, 'call': {'name':'getTickers'}, 'notes': ''}], 'more': ['otherName', 'not an identifier'], 'call': {'name':'ignore', 'tool':'write'}}
        docs = inv.documents(inv.decode(response(doc)['raw_json']))
        names, groups, details = inv.candidates(docs)
        self.assertEqual(names, {'getTickers','otherName'})
        self.assertEqual(groups, {'market','account'})
        self.assertEqual(details, {'getTickers'})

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
        review=inv.decode((inv.EVIDENCE/'mcp-tools.json').read_bytes())
        self.assertEqual(len(review['operations']),1)
        self.assertEqual(review['operations'][0]['descriptor'],next(x for x in evidence['tools'] if x['name']=='search'))


if __name__=='__main__':
    unittest.main()
