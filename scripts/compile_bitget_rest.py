#!/usr/bin/env python3
"""Offline compiler of explicitly reviewed REST registrations; never approves a source.

The runtime descriptors remain ordinary Gateway JSON. The independent review
ledger pins exact descriptor, schema and official source digests, including
alias records. A changed input is an error, not an automatic approval.
"""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import re
import sys
import tempfile
import os
import bitget_documentation as source

ROOT = Path(__file__).resolve().parents[1]
EX = ROOT / 'exchanges/bitget'
REVIEW = 'research/contracts/rest-execution-review.json'
GATEWAY_LIVE = 'research/contracts/rest-gateway-live.json'
GENERATED = 'src/exchanges/bitget/reviewed_rest.hpp'
HOOKS = {'reads': ('GET', 'read'), 'post_reads': ('POST', 'read'),
         'writes': ('POST', 'write'), 'transfers': ('POST', 'transfer'),
         'settings': ('POST', 'admin'), 'external_write': ('POST', 'write'),
         'external_admin': ('POST', 'admin'), 'external_transfer': ('POST', 'transfer'),
         'external_get_admin': ('GET', 'admin'), 'external_withdraw': ('POST', 'withdraw'), 'public_read': ('GET', 'read'),
         'blocked': ('GET', 'read'), 'external_credential': ('POST','credential'), 'external_get_credential': ('GET','credential'), 'external_query_write': ('POST','write'), 'external_query_withdraw': ('POST','withdraw')}
REVIEW_STATUSES = {'READY': 'ready', 'LIVE_VERIFIED': 'live_verified',
                   'ACCESS_REQUIRED': 'access_required'}

def check(condition, message):
    if not condition:
        raise ValueError(message)

def exact_keys(obj, keys):
    check(isinstance(obj, dict) and set(obj) == set(keys), 'unexpected review fields')

def literal(value):
    check(isinstance(value, str) and re.fullmatch(r'[A-Za-z0-9_./:-]*', value) is not None, 'unsafe C++ literal')
    return '"' + value + '"'

def load_model(exchange=EX):
    manifest = source.load(exchange / 'manifest.json')
    review = source.load(exchange / REVIEW)
    review_fields = ('format','baseline_commit','revision','source_baseline_unique','profiles',
                     'records','errors_sha256','live_evidence_sha256')
    if 'gateway_live_evidence_sha256' in review:
        review_fields += ('gateway_live_evidence_sha256',)
    exact_keys(review, review_fields)
    check(int(review['format']) == 1 and review['revision'] == manifest['revision'], 'review revision mismatch')
    groups, _ = source.baseline(exchange)
    corpus = defaultdict(list)
    for r in source.by_record(groups).values():
        corpus[r['method'],r['path']].append(r)
    aliases = source.load(exchange/'research/contracts/aliases.json')
    observed = {k:sorted((r['group'],r['id']) for r in v) for k,v in corpus.items() if len(v)>1}
    expected_aliases = {(a['method'],a['path']):sorted((r['group'],r['id']) for r in a['records']) for a in aliases}
    check(len(expected_aliases)==len(aliases) and all(a['profile']=='uta-v3' for a in aliases) and observed==expected_aliases, 'source alias inventory mismatch')
    check(len(corpus)==int(review['source_baseline_unique']), 'official baseline size changed')
    ops = {}
    routes = set()
    for filename in manifest['operations']:
        for op in source.load(exchange / filename):
            route = op['profile'],op['method'],op['path']
            check(op['id'] not in ops and route not in routes, 'duplicate descriptor')
            ops[op['id']] = op
            routes.add(route)
    demo_ids = {'bitget.uta.demo.'+x for x in ('market.instruments','account.info','account.assets','position.current-position','trade.order-info','trade.fills','trade.history-orders','trade.unfilled-orders','trade.place-order','trade.cancel-order','trade.modify-order','trade.place-batch','trade.cancel-batch','trade.batch-modify-order')}
    check({i for i,o in ops.items() if o['profile']=='uta-v3-demo'} == demo_ids, 'demo profile scope drift')
    for id in demo_ids:
        base=id.replace('bitget.uta.demo.','bitget.uta.',1)
        check(source.digest(dict(ops[id],id=base,profile='uta-v3'))==source.digest(ops[base]), 'demo semantic drift: '+id)
    profiles = {p['id']:source.digest(p) for p in source.load(exchange/'profiles.json')}
    check(profiles == review['profiles'], 'profile quota/source drift')
    evidence = source.load(exchange/'research/contracts/rest-live-r15.json')
    check(evidence['commit']==review['baseline_commit'], 'live evidence commit mismatch')
    check(source.digest(evidence)==review['live_evidence_sha256'], 'live evidence drift')
    check(source.digest(source.load(exchange/manifest['errors']))==review['errors_sha256'], 'error classification drift')
    public_live = evidence['records']
    private_live, access_denials = {}, {}
    if 'gateway_live_evidence_sha256' in review:
        evidence = source.load(exchange/GATEWAY_LIVE)
        exact_keys(evidence, ('catalog_revision','date','public_reads','signed_reads','access_denials'))
        check(evidence['catalog_revision']==review['revision'] and re.fullmatch(r'\d{4}-\d{2}-\d{2}',evidence['date']),
              'gateway evidence revision/date mismatch')
        check(source.digest(evidence)==review['gateway_live_evidence_sha256'], 'gateway live evidence drift')
        private_live = evidence['signed_reads']
        new_public_live = evidence['public_reads']
        check(isinstance(new_public_live,dict) and not (set(new_public_live)&set(public_live)),
              'duplicate public live evidence')
        for id, ev in new_public_live.items():
            exact_keys(ev, ('http_status','exchange_code','delivery','raw_bytes','clock_sample'))
            check(ev['clock_sample'] is True, 'missing Demo clock sample: '+id)
        public_live = {**public_live, **{id:[ev] for id,ev in new_public_live.items()}}
        check(isinstance(private_live,dict) and bool(private_live), 'missing signed read records')
        for id, ev in private_live.items():
            exact_keys(ev, ('http_status','exchange_code','delivery','raw_bytes','schema_valid'))
            check(ev['schema_valid'] is True, 'private response did not pass the contract schema: '+id)
        access_denials = evidence['access_denials']
        check(isinstance(access_denials,dict), 'invalid access evidence')
        for id, ev in access_denials.items():
            exact_keys(ev, ('http_status','exchange_code','delivery','raw_bytes'))
            check(int(ev['http_status'])==400 and ev['exchange_code'] in ('40025','25657') and
                  ev['delivery']=='RESPONSE_RECEIVED' and int(ev['raw_bytes'])>0, 'unverified account restriction: '+id)
    check(not (set(public_live)&set(private_live)), 'public and private evidence overlap')
    check((set(public_live)|set(private_live)|set(access_denials))<=set(ops), 'live evidence includes an unknown operation')
    decisions = {}
    for row in review['records']:
        exact_keys(row, ('id','hook','descriptor_sha256','sources','schemas','status','reason','source_url_exception'))
        id = row['id']
        check(id in ops and id not in decisions, 'unknown/duplicate reviewed ID: '+id)
        op = ops[id]
        check(source.digest(op)==row['descriptor_sha256'], 'descriptor drift: '+id)
        check(op['kind']=='rest' and op['profile'] in profiles, 'profile mismatch: '+id)
        src = corpus[op['method'],op['path']]
        expected = [{'group':r['group'],'id':r['id'],'sha256':source.digest(r['source_operation'])}
                    for r in sorted(src,key=lambda r:(r['group'],r['id']))]
        check(expected and expected==row['sources'], 'official source drift: '+id)
        exception=row['source_url_exception']
        check((exception is None and any(op['source'] in r['source_urls'] for r in src)) or
              (exception==op['source'] and exception.startswith('https://www.bitget.com/docs/catalog/')), 'unreviewed source URL mismatch: '+id)
        names = {op['request_schema'],*op['response_variants'].values()}
        check(names<=set(manifest['schemas']), 'missing declared schema: '+id)
        check(row['schemas']=={n:source.digest(source.load(exchange/'schemas'/n)) for n in names}, 'schema drift: '+id)
        hook=row['hook']
        check(hook in HOOKS and HOOKS[hook]==(op['method'],op['effect']), 'hook/effect mismatch: '+id)
        if hook in ('public_read','blocked'):
            check(op['auth']=='none' and not op['permissions'], 'public auth mismatch: '+id)
        else:
            check(op['auth']=='bitget-rest-v1' and len(op['permissions'])==1, 'private permission mismatch: '+id)
        check(row['status'] in REVIEW_STATUSES, 'unreviewed readiness status: '+id)
        if row['status']=='LIVE_VERIFIED':
            if hook=='public_read':
                observations = public_live.get(id,[])
            else:
                check(hook in ('reads','post_reads') and id in private_live, 'no verified private read evidence: '+id)
                observations = [private_live[id]]
            check(bool(observations) and (id in public_live)==(hook=='public_read'), 'no live evidence: '+id)
            for ev in observations:
                check(int(ev['http_status'])==200 and ev['exchange_code']=='00000' and ev['delivery']=='RESPONSE_RECEIVED' and int(ev['raw_bytes'])>0, 'invalid live evidence: '+id)
        else:
            check(id not in public_live and id not in private_live, 'unaccounted live evidence: '+id)
            check(isinstance(row['reason'],str) and bool(row['reason'].strip()), 'missing readiness reason: '+id)
        if row['status']=='ACCESS_REQUIRED':
            check(hook in ('reads','post_reads') and isinstance(row['reason'],str) and bool(row['reason'].strip()),
                  'access-required read must have a reviewed binding and reason: '+id)
            if 'gateway_live_evidence_sha256' in review:
                check(id in access_denials, 'no verified access restriction: '+id)
        else:
            check(id not in access_denials, 'unaccounted access restriction: '+id)
        decisions[id]=row
    check(set(decisions)==set(ops), 'review/descriptor inventory mismatch')
    uncatalogued = set(corpus) - {(method,path) for profile,method,path in routes if profile=='uta-v3'}
    exclusions = source.load(exchange/'research/contracts/rest-scope-exclusions.json')['records']
    check(len(exclusions)==len(uncatalogued) and
          {(row['method'],row['path']) for row in exclusions}==uncatalogued,
          'official REST baseline must have a runtime descriptor or an explicit exclusion')
    for row in exclusions:
        records = corpus[row['method'],row['path']]
        check(any(r['id']==row['source_id'] and source.digest(r)==row['source_sha256'] for r in records)
              and row['reason'].strip() and row['disposition']=='EXCLUDED_CLASSIC_MODE',
              'unverified REST scope exclusion: '+row['path'])
    baseline = {'rest_unique':len(corpus),'rest_uncatalogued':len(uncatalogued)}
    return manifest, ops, decisions, baseline, review

def render_header(manifest, ops, decisions, review):
    out=['// Generated by scripts/compile_bitget_rest.py from explicit review; DO NOT EDIT.',
         '#pragma once', '#include <string_view>', '#include <cstddef>', '#include "catalog/catalog.hpp"',
         'namespace quaxis::gateway::bitget::reviewed {',
         '    inline constexpr std::string_view revision='+literal(manifest['revision'])+';',
         '    struct Reviewed {const char* id;const char* path;const char* permission;};']
    for hook in HOOKS:
        if hook in ('blocked','public_read'): continue
        out.append('    inline constexpr Reviewed '+hook+'[]{')
        for id,row in sorted(decisions.items()):
            if row['hook']==hook:
                op=ops[id];out.append('        {'+','.join(map(literal,(id,op['path'],op['permissions'][0])))+'},')
        out.append('    };')
    out.append('    inline void apply_trust(catalog::Trust& trust) {')
    out.append('        trust.reviewed_errors_sha256='+literal(review['errors_sha256'])+';')
    for id,row in sorted(decisions.items()):
        op=ops[id];status=REVIEW_STATUSES[row['status']]
        schemas=','.join('{'+literal(n)+','+literal(h)+'}' for n,h in sorted(row['schemas'].items()))
        out.append('        trust.reviewed.emplace('+literal(id)+',catalog::ReviewedOperation{catalog::Coverage::'+status+','+literal(row['descriptor_sha256'])+','+literal(review['profiles'][op['profile']])+',{'+schemas+'}});')
    for id,row in sorted(decisions.items()):
        if row['hook'] in ('external_get_admin','external_get_credential'):out.append('        trust.reviewed_get_mutations.emplace('+literal(id)+');')
    out.append('    }')
    out.append('    struct PublicReview {std::string_view id,path;};')
    out.append('    inline constexpr PublicReview public_reads[]{')
    for id,row in sorted(decisions.items()):
        if row['hook']=='public_read':out.append('        {'+literal(id)+','+literal(ops[id]['path'])+'},')
    out.append('    };')
    out.append('    inline constexpr std::size_t descriptor_count='+str(len(ops))+';')
    out.append('    inline constexpr std::size_t registered_private_count='+str(sum(r['hook'] not in ('blocked','public_read') for r in decisions.values()))+';')
    out.append('    inline constexpr std::size_t live_public_count='+str(sum(r['status']=='LIVE_VERIFIED' and r['hook']=='public_read' for r in decisions.values()))+';')
    out.append('}')
    return '\n'.join(out)+'\n'

def run(root=ROOT, generate=False):
    manifest,ops,decisions,baseline,review=load_model(root/'exchanges/bitget')
    expected=render_header(manifest,ops,decisions,review)
    exchange=root/'exchanges/bitget'
    coverage=[{'id':id,'source':ops[id]['source'],'verified_at':ops[id]['verified_at'],'status':row['status'],'reason':row['reason']} for id in ops for row in (decisions[id],)]
    inventory=source.load(exchange/'inventory.json')
    inventory['descriptors_in_this_revision']=len(ops)
    inventory['live_verified']=sum(r['status']=='LIVE_VERIFIED' for r in decisions.values())
    inventory['ready']=sum(r['status']=='READY' for r in decisions.values())
    inventory['access_required']=sum(r['status']=='ACCESS_REQUIRED' for r in decisions.values())
    # Preserve the reviewed inventory metadata not derived from REST registration.
    outputs={root/GENERATED:expected, exchange/manifest['coverage']:json.dumps(coverage,indent=2,ensure_ascii=False)+'\n', exchange/'inventory.json':json.dumps(json.loads(source.encode(inventory)),indent=2,ensure_ascii=False)+'\n'}
    for path,expected in outputs.items():
      if generate:
        if not path.exists() or path.read_text()!=expected:
            with tempfile.NamedTemporaryFile(mode='w',encoding='utf-8',dir=path.parent,delete=False) as f:
                temp=Path(f.name);f.write(expected)
            try:
                os.chmod(temp,0o644);os.replace(temp,path)
            finally:temp.unlink(missing_ok=True)
      else:
        check(path.is_file() and path.read_text()==expected,'generated artifact drift: '+str(path)+'; run --generate after explicit review')
    return {'revision':manifest['revision'],'source_unique':baseline['rest_unique'],'descriptors':len(ops),'demo_descriptors':sum(o['profile']=='uta-v3-demo' for o in ops.values()),
            'missing':baseline['rest_uncatalogued'],'hooks':dict(Counter(r['hook'] for r in decisions.values())),
            'live_public_evidence':sum(r['status']=='LIVE_VERIFIED' and r['hook']=='public_read' for r in decisions.values()),
            'live_private_evidence':sum(r['status']=='LIVE_VERIFIED' and r['hook'] in ('reads','post_reads') for r in decisions.values()),
            'ready':inventory['ready'],
            'access_required':inventory['access_required']}

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--generate',action='store_true');a=p.parse_args()
    try: print(json.dumps(run(generate=a.generate),sort_keys=True));return 0
    except (ValueError,OSError,KeyError,TypeError) as e: print('review compiler: '+str(e),file=sys.stderr);return 1
if __name__=='__main__':raise SystemExit(main())
