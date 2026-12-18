#!/usr/bin/env python3
"""Independent coverage/evidence check, no real network."""
import hashlib,json,unittest
from collections import Counter
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]/'exchanges/bitget'
def read(p):return json.loads((ROOT/p).read_text())
class Review(unittest.TestCase):
 def test_review(self):
  source={r['source']:r for r in read('research/contracts/protocols.json')}
  review=read('research/contracts/ws-r21-review.json')
  self.assertEqual(review['revision'], 'bitget-2026-12-17-r25')  # Revision observed over IPC.
  self.assertEqual(review['transport'], 'gatewayd-unix-ipc')
  self.assertRegex(review['observed_at'], r'^\d{4}-\d{2}-\d{2}$')
  records=review['records']
  expected={'books','books1','books5','books50','rpi-books','rpi-books1','rpi-books5','rpi-books50','kline','publicTrade','funding-rate','instruments','liquidation','margin-coins','margin-loan','open-interest-limit','position-tier'}
  self.assertEqual(len(records),17);self.assertEqual({r['topic'] for r in records},expected)
  streams=read('protocols.json')['streams']
  public=[r['channel'] for r in streams if r['profile']=='uta-ws-public']
  reality=[r['channel'] for r in streams if r['profile']=='uta-ws-reality']
  self.assertCountEqual(public, expected|{'ticker'})
  self.assertCountEqual(reality, ['reality-fills','reality-orderbook','reality-orderbook-segmented'])
  self.assertEqual(Counter(r['evidence'] for r in records), {'LIVE_VERIFIED': 16, 'READY': 1})
  for r in records:
   self.assertTrue(r['reason'].strip())
   topic=r['topic']
   expected_observation='snapshot' if topic.startswith(('books','rpi-books')) or topic=='position-tier' else 'event'
   if topic=='instruments':
    self.assertEqual((r['evidence'],r['observation']), ('READY','ack_only'))
    self.assertIn('no data frame',r['reason'])
   else:
    self.assertEqual((r['evidence'],r['observation']), ('LIVE_VERIFIED',expected_observation))
   self.assertEqual(r['source_sha256'],hashlib.sha256(json.dumps(source[r['source']],sort_keys=True,separators=(',',':'),ensure_ascii=False).encode()).hexdigest())
   self.assertEqual(r['mode'],'delta' if r['topic'] in ('books','books50','rpi-books') else 'snapshot' if r['topic'].startswith(('books','rpi-books')) else 'event')
 def test_classic_exclusion(self):
  records=read('research/contracts/rest-scope-exclusions.json')['records'];self.assertEqual(len(records),1)
  r=records[0];self.assertEqual((r['method'],r['path'],r['disposition']),('POST','/api/v3/account/switch','EXCLUDED_CLASSIC_MODE'))
  source=next(x for x in read('research/contracts/groups/account.json') if x['path']==r['path'] and x['method']==r['method'])
  self.assertIn('only used for switching to classic account mode',source['source_operation']['description'])
  self.assertEqual(r['source_sha256'],hashlib.sha256(json.dumps(source,sort_keys=True,separators=(',',':'),ensure_ascii=False).encode()).hexdigest())
  for file in read('manifest.json')['operations']:
   self.assertNotIn((r['method'],r['path']),{(x['method'],x['path']) for x in read(file)})
if __name__=='__main__':unittest.main()
