#!/usr/bin/env python3
"""Independent reviewed registration and rejection regression."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'scripts'))
import compile_bitget_rest as compiler

class ReviewCompiler(unittest.TestCase):
    def test_exact_generation(self):
        before=compiler.run(ROOT)
        self.assertEqual(before['source_unique'],345)
        self.assertEqual((before['descriptors'],before['missing'],before['demo_descriptors']),(358,1,14))
        self.assertEqual(before['hooks'].get('blocked',0),0)
        evidence=json.loads((compiler.EX/compiler.GATEWAY_LIVE).read_text())
        self.assertEqual(before['live_public_evidence'],53)
        self.assertEqual(before['live_private_evidence'],len(evidence['signed_reads']))
        self.assertEqual(before['access_required'],len(evidence['access_denials']))
        self.assertIn('bitget.uta.account.info',evidence['signed_reads'])
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp);ex=root/'exchanges/bitget'
            shutil.copytree(compiler.EX,ex)
            target=root/compiler.GENERATED;target.parent.mkdir(parents=True)
            compiler.run(root,True);stamp=target.stat().st_mtime_ns
            self.assertEqual(compiler.run(root,True),before)
            self.assertEqual(stamp,target.stat().st_mtime_ns)
            target.write_text('broken')
            with self.assertRaises(ValueError):compiler.run(root)
            compiler.run(root,True);self.assertEqual(compiler.run(root),before)
            manifest=json.loads((ex/'manifest.json').read_text())
            def reject(path,mutate):
                original=path.read_bytes()
                try:
                    obj=json.loads(original);mutate(obj);path.write_text(json.dumps(obj))
                    with self.assertRaises((ValueError,KeyError)):compiler.run(root,True)
                finally:path.write_bytes(original)
            path=ex/manifest['operations'][0]
            for field,value in [('path','/api/v3/unknown'),('permissions',['invented']),('effect','write')]:
                reject(path,lambda a:a[0].__setitem__(field,value))
            reject(ex/'profiles.json',lambda a:a[0].__setitem__('id','altered'))
            reject(ex/manifest['errors'],lambda a:a.clear())
            schema=json.loads(path.read_text())[0]['request_schema']
            reject(ex/'schemas'/schema,lambda a:a.__setitem__('additionalProperties',True))
            reject(ex/compiler.REVIEW,lambda a:a['records'].pop())
            reject(ex/compiler.REVIEW,lambda a:next(r for r in a['records'] if r['hook']=='public_read').update(status='ACCESS_REQUIRED'))
            reject(ex/compiler.REVIEW,lambda a:next(r for r in a['records'] if r['status']=='READY').update(status='DOCUMENTED'))
            reject(ex/'research/contracts/rest-live-r15.json',lambda a:a['records'].clear())
            reject(ex/'research/contracts/rest-scope-exclusions.json',lambda a:a['records'].clear())
            reject(ex/compiler.GATEWAY_LIVE,lambda a:a['signed_reads']['bitget.uta.account.info'].update(schema_valid=False))
            self.assertEqual(compiler.run(root),before)

if __name__=='__main__':unittest.main()
