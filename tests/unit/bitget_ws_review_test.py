#!/usr/bin/env python3
"""Independent coverage/evidence check, no real network."""
import hashlib,json,unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]/'exchanges/bitget'
def read(p):return json.loads((ROOT/p).read_text())
class Review(unittest.TestCase):
 def test_review(self):
  source={r['source']:r for r in read('research/contracts/protocols.json')}
  records=read('research/contracts/ws-r21-review.json')['records']
  expected={'books','books1','books5','books50','rpi-books','rpi-books1','rpi-books5','rpi-books50','kline','publicTrade','funding-rate','instruments','liquidation','margin-coins','margin-loan','open-interest-limit','position-tier'}
  self.assertEqual(len(records),17);self.assertEqual({r['topic'] for r in records},expected)
  streams=[r for r in read('protocols.json')['streams'] if r['profile']=='uta-ws-public']
  self.assertEqual({r['channel'] for r in streams},expected|{'ticker','reality-fills','reality-orderbook','reality-orderbook-segmented'});self.assertEqual(len(streams),21)
  for r in records:
   self.assertEqual(r['evidence'],'DOCUMENTED')
   self.assertEqual(r['source_sha256'],hashlib.sha256(json.dumps(source[r['source']],sort_keys=True,separators=(',',':'),ensure_ascii=False).encode()).hexdigest())
   self.assertEqual(r['mode'],'delta' if r['topic'] in ('books','books50','rpi-books') else 'snapshot' if r['topic'].startswith(('books','rpi-books')) else 'event')
  self.assertEqual(len(read('research/contracts/rest-execution-review.json')['records']),351)
 def test_classic_exclusion(self):
  records=read('research/contracts/rest-scope-exclusions.json')['records'];self.assertEqual(len(records),1)
  r=records[0];self.assertEqual((r['method'],r['path'],r['disposition']),('POST','/api/v3/account/switch','EXCLUDED_CLASSIC_MODE'))
  source=next(x for x in read('research/contracts/groups/account.json') if x['path']==r['path'] and x['method']==r['method'])
  self.assertIn('only used for switching to classic account mode',source['source_operation']['description'])
  self.assertEqual(r['source_sha256'],hashlib.sha256(json.dumps(source,sort_keys=True,separators=(',',':'),ensure_ascii=False).encode()).hexdigest())
  for file in read('manifest.json')['operations']:
   self.assertNotIn((r['method'],r['path']),{(x['method'],x['path']) for x in read(file)})
if __name__=='__main__':unittest.main()
