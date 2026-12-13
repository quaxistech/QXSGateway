#!/usr/bin/env python3
"""Офлайн-регрессия по наблюдавшемуся формату Zudoku, без сети."""
from pathlib import Path
import sys
import tempfile
import unittest
import json
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import bitget_documentation as d

URL='https://www.bitget.com/docs/catalog/market/market-data'
GROUP='https://www.bitget.com/docs/catalog/market'

def operation(oid='price',path='/api/v3/market/price',**extra):
    return {'operationId':oid,'method':'get','path':path,'slug':oid,
            'parameters':[],'responses':[{'statusCode':'200'}],**extra}

def html(nav,ops,links=(),with_nav=True):
    def query(key,schema):
        return {'queryKey':[key], 'state':{'data':{'schema':schema}}}
    q=[query('query OperationsForTag(x)',{'tag':{'name':'Data','operations':ops}})]
    if with_nav:
        q.append(query('query GetNavigationOperations(x)',{'tags':[{'slug':'data','operations':nav}]}))
    return ''.join(f'<a href="{x}">link</a>' for x in links)+'<script>window.ZUDOKU_DATA='+json.dumps({'queries':q})+';</script>'

class Tests(unittest.TestCase):
    def test_numeric(self):
        s='{"a":9007199254740993,"b":0.00000000000000000001,"c":-0.00e+2,"d":"1"}'
        self.assertEqual(d.encode(d.DECODER.decode(s)),s)
        self.assertNotEqual(d.digest(d.DECODER.decode('1')),d.digest('1'))
    def test_bad_json(self):
        for s in ('{"a":1,"a":2}','NaN'):
            with self.assertRaises(ValueError):d.DECODER.decode(s)
    def test_urls(self):
        for url in ('http://www.bitget.com/docs/catalog/market','https://bitget.com/docs/catalog/market','https://www.bitget.com/docs/catalog/classic-spot','https://www.bitget.com/docs/catalog/market?x=1','https://www.bitget.com/docs/catalog/market/../account'):
            self.assertIsNone(d.group_of(url))
        self.assertEqual(d.group_of(URL),'market')
    def test_scope(self):
        for path in ('/api/v2/spot/test','/api/v1/test','/api/v3/market/test.','/api/v3/../test'):
            with self.assertRaises(ValueError):d.endpoint('GET',path)
    def test_current(self):
        a=operation();g=d.Group('market');g.ingest(URL,html([a],[a]));r=g.verify()
        self.assertEqual(len(r),1);self.assertFalse(r[0]['executable'])
    def test_missing(self):
        a,b=operation(),operation('b','/api/v3/market/b');g=d.Group('market');g.ingest(URL,html([a,b],[a]))
        with self.assertRaises(ValueError):g.verify()
    def test_extra(self):
        a,b=operation(),operation('b','/api/v3/market/b');g=d.Group('market');g.ingest(URL,html([a],[a,b]))
        with self.assertRaises(ValueError):g.verify()
    def test_conflict(self):
        a=operation();g=d.Group('market');g.ingest(URL,html([a],[a]))
        with self.assertRaises(ValueError):g.ingest(URL,html([a],[dict(a,description='changed')]))
    def test_method_conflict(self):
        a=operation();g=d.Group('market');g.ingest(URL,html([a],[dict(a,method='post')]))
        with self.assertRaises(ValueError):g.verify()
    def test_deprecated(self):
        a,b=operation(),operation('old','/api/v3/market/old',deprecated=True);g=d.Group('market');g.ingest(URL,html([a,b],[a,b]))
        self.assertEqual([r['id'] for r in g.verify()],['price'])
    def test_redirect(self):
        g=d.Group('market');g.ingest(GROUP,'<script>window.location.href = "/docs/catalog/market/market-data";</script>')
        self.assertEqual(g.links,{URL})
    def test_collect_all(self):
        a,b=operation(),operation('b','/api/v3/market/b');url2=GROUP+'/more'
        pages={d.CATALOG:f'<a href="{GROUP}">Market</a><a href="https://www.bitget.com/docs/catalog/classic-spot">Old</a>',GROUP:f'<a href="{URL}">Data</a>',URL:html([a],[a],[url2]),url2:html([a,b],[b])}
        r=d.collect(pages.__getitem__,[])
        self.assertEqual(len(r['market']),2)
    def test_bad_suffix(self):
        with self.assertRaises(ValueError):d.embedded(d.parse_html('<script>window.ZUDOKU_DATA={"queries":[]};foo()</script>'))
    def test_diff(self):
        a=operation();row={'id':'price','source_operation':a};old={'market':[row]};new={'market':[dict(row,source_operation=dict(a,description='changed'))]}
        self.assertEqual(d.compare(old,new)['changed'],[('market','price')])
    def test_ledger(self):
        with tempfile.TemporaryDirectory() as tmp:
            ex=Path(tmp);root=ex/'research/contracts';(root/'groups').mkdir(parents=True)
            a=operation();b=operation('b','/api/v3/market/b');rows=[{'profile':'uta-v3','group':'market','id':op['operationId'],'method':'GET','path':op['path'],'source_urls':[URL],'source_operation':op,'executable':False} for op in (a,b)]
            d.save(root/'manifest.json',{'groups':[{'group':'market','file':'groups/market.json','contracts':2}]})
            d.save(root/'groups.json',[{'group':'market','structured_count':2,'navigation_count':2,'missing_operation_ids':[],'extra_operation_ids':[]}])
            d.save(root/'groups/market.json',rows)
            d.save(root/'aliases.json',[])
            d.save(root/'legacy-evidence.json',[{'method':'POST','path':a['path']}])
            d.save(root/'protocols.json',[{'source':'https://www.bitget.com/docs/uta/websocket/public/Tickers-Channel'}])
            d.save(root/'protocol-audit.json',{'ws_example_count':3,'current_xml':{'version':5},'live_mcp_tools_verified':False})
            d.save(ex/'manifest.json',{'operations':['rest.json'],'coverage':'coverage.json'})
            d.save(ex/'rest.json',[{'id':'runtime.a','profile':'uta-v3','method':'GET','path':a['path']}])
            d.save(ex/'coverage.json',[{'id':'runtime.a','status':'DOCUMENTED'}])
            records,_=d.baseline(ex);out=d.ledger(ex,records)
            self.assertEqual((out['rest_unique'],out['rest_catalogued'],out['rest_uncatalogued']),(2,1,1))
            self.assertEqual(len(out['unmatched_uta_evidence']),1)
            self.assertFalse(out['full_review_complete'])
            (root/'aliases.json').unlink()
            d.save(root/'aliases.json',[{'profile':'uta-v3','method':'GET','path':a['path'],'records':[]}])
            with self.assertRaises(ValueError):d.ledger(ex,records)

if __name__=='__main__':unittest.main(verbosity=2)
