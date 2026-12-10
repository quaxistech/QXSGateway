#!/usr/bin/env python3
"""Офлайн-проверка экстрактора. HTML — синтетические тестовые документы."""
import csv
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('research_bitget', ROOT / 'scripts/research_bitget.py')
r = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = r
spec.loader.exec_module(r)

BASE = 'https://www.bitget.com'
GROUP = BASE + '/docs/catalog/test'
MODERN = '''<html><body><main><h1>Trading</h1><h2>History</h2>
<p><span>GET</span> <code>/api/v3/test/history</code></p><p>Rate limit: 20/s/UID</p>
<p>Permission: read</p><h3>Request Parameters</h3><table><tr><th>Name</th><th>Type</th></tr>
<tr><td>cursor</td><td>String</td></tr><tr><td>qty</td><td>String</td></tr></table>
<h3>Response Example</h3><pre>{"qty":0.000000000000000000123,"id":18446744073709551616}</pre>
<h3>Another example</h3><pre>{"data":null}</pre><h2>Place</h2>
<p>POST /api/v3/test/place</p><h3>Request Example</h3><pre>curl https://api.bitget.com/api/v3/other</pre>
</main></body></html>'''

class ResearchTests(unittest.TestCase):
    def test_inventory(self):
        p = ROOT / 'exchanges/bitget/research/sources.json'
        d = json.loads(p.read_text())
        self.assertEqual([sum(g['advertised_count'] for g in x['groups']) for x in d['rest']], [308, 330])
        groups = [g['source'] for x in d['rest'] for g in x['groups']]
        self.assertEqual(len(set(groups)), 60)
        self.assertTrue(all(r.canonical(BASE, x) == x for x in groups))
        with p.with_name('sdk-uta-index.tsv').open(newline='') as f:
            entries = list(csv.DictReader(f, delimiter='\t'))
        self.assertEqual(len(entries), 109)
        self.assertEqual(len({(x['method'], x['path']) for x in entries}), 109)

    def test_scope(self):
        self.assertEqual(r.canonical(GROUP, 'market#part'), BASE + '/docs/catalog/market')
        for url in ('https://api.bitget.com/api/v3/order', 'https://evil.example/docs/a',
                    'https://www.bitget.com@evil.example/docs/a', 'http://www.bitget.com/docs/a',
                    'https://www.bitget.com/docs/%2e%2e/a', 'https://www.bitget.com/account'):
            self.assertIsNone(r.canonical(BASE, url))

    def test_modern(self):
        out = r.rest_operations(list(r.blocks(r.article(r.tree(MODERN)))), GROUP, 'uta-v3')
        self.assertEqual([(x['method'], x['path']) for x in out], [('GET','/api/v3/test/history'),('POST','/api/v3/test/place')])
        self.assertEqual(out[0]['rate_limit_evidence'], ['20/s/UID'])
        self.assertEqual(out[0]['permission_evidence'], ['read'])
        self.assertEqual(len(out[0]['examples']), 2)
        self.assertIn('0.000000000000000000123', out[0]['examples'][0]['raw'])
        self.assertEqual(out[0]['examples'][0]['format'], 'json')
        self.assertTrue(out[0]['pagination_evidence'])
        self.assertTrue(out[0]['financial_evidence'])
        self.assertFalse(out[1]['executable'])

    def test_legacy(self):
        h = '''<article><h1>Example</h1><p>Frequency limit: 20/s/UID</p><h2>HTTP Request​</h2>
        <pre>GET /api/v2/test/history</pre><h2>Request Example</h2><pre>curl https://api.bitget.com/api/v2/other</pre></article>'''
        out = r.rest_operations(list(r.blocks(r.article(r.tree(h)))), BASE+'/legacy-docs/classic/test', 'classic-v2')
        self.assertEqual(len(out), 1)
        self.assertEqual(out[0]['path'], '/api/v2/test/history')
        self.assertEqual(out[0]['rate_limit_evidence'], ['20/s/UID'])

    def test_strict_examples(self):
        self.assertEqual(r.example_kind('{"x":1,"x":2}'), 'json_like_unparsed')
        self.assertEqual(r.example_kind('{"x":NaN}'), 'json_like_unparsed')
        self.assertEqual(r.example_kind('{"x":1e-100}'), 'json')

    def test_tabs_and_cards(self):
        d = r.tree('<a href="/docs/catalog/test"><span>Market</span><span>2 endpoints</span></a><button role="tab" aria-controls="hidden">More</button>')
        self.assertEqual(r.index_cards(d, BASE), {GROUP:2})
        self.assertEqual(r.tab_gaps(d), [{'title':'More','panel':'hidden'}])

    def test_protocol(self):
        h = '''<article><pre>{"op":"subscribe","args":[{"topic":"ticker","instType":"spot"}]}</pre>
        <pre>&lt;sbe:messageSchema xmlns:sbe="urn:sbe" id="1" version="5" byteOrder="littleEndian"&gt;&lt;sbe:message name="Depth" id="1001"/&gt;&lt;/sbe:messageSchema&gt;</pre></article>'''
        ev = r.evidence(list(r.blocks(r.article(r.tree(h)))))
        found = r.protocol_evidence(BASE+'/docs/uta/websocket/sbe/example', ev)
        self.assertEqual(found[0]['channel']['topic'], 'ticker')
        self.assertEqual(found[1]['templates'], [{'name':'Depth','id':'1001'}])

    def test_offline_audit(self):
        with tempfile.TemporaryDirectory() as temp:
            p = Path(temp)
            index = BASE + '/docs/uta/catalog'
            sources = {'rest':[{'profile':'uta-v3','source':index,'groups':[{'name':'test','source':GROUP,'advertised_count':2}]}], 'legacy_roots':[], 'extra_pages':[]}
            r.write_json(p/'sources.json', sources)
            (p/'sdk-uta-index.tsv').write_text('method\tpath\toperation_id\nGET\t/api/v3/test/history\thistory\n')
            args = SimpleNamespace(sources=p/'sources.json', output=p/'out', offline=True, refresh=False, render=False, delay=1,timeout=1,max_pages=10)
            f = r.Fetcher(args.output,args)
            for url,html in ((index,'<a href="'+GROUP+'">Test 2 endpoints</a>'),(GROUP,MODERN)):
                r.write_json(f.cache/(f.key(url)+'.json'), {'html':html,'final_url':url,'retrieved_at':'test','mode':'http'})
            self.assertEqual(r.run(args), 0)
            report = json.loads((args.output/'summary.json').read_text())
            self.assertEqual(report['unique_rest_candidates'], 2)
            self.assertFalse(report['full_endpoint_review_complete'])
            self.assertEqual(report['reviewed_contracts'], 0)
            self.assertEqual(report['executable_operations'], 0)
            sources['rest'][0]['groups'][0]['advertised_count']=3
            r.write_json(p/'sources.json',sources)
            self.assertEqual(r.run(args), 2)

if __name__ == '__main__':
    unittest.main()
