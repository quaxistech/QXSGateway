#!/usr/bin/env python3
import hashlib
import http.client
import json
import os
import tempfile
import threading
import unittest
import urllib.parse as url
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'scripts'))
import bitget_agent_oauth as o

ISS='https://auth.example.invalid/tenant'
ORIGIN='https://auth.example.invalid'
PRM={'resource':o.RESOURCE,'authorization_servers':[ISS],'scopes_supported':['market','account']}
AS={'issuer':ISS,'authorization_endpoint':ORIGIN+'/authorize','token_endpoint':ORIGIN+'/token',
    'registration_endpoint':ORIGIN+'/register','revocation_endpoint':ORIGIN+'/revoke',
    'code_challenge_methods_supported':['S256'],'response_types_supported':['code'],
    'grant_types_supported':['authorization_code','refresh_token'],'token_endpoint_auth_methods_supported':['none'],
    'scopes_supported':['market','account']}

class Fake:
    origins={'https://agent.bitget.com',ORIGIN}
    def __init__(self):self.calls=[];self.prm=PRM.copy();self.as_doc=AS.copy();self.token={'token_type':'Bearer','access_token':'fixture-A','refresh_token':'fixture-R','expires_in':3600,'scope':'market'};self.revocation_status=200
    def __call__(self,method,endpoint,body=None,headers=None):
        o.https_endpoint(endpoint,self.origins)
        self.calls.append((method,endpoint,body,headers))
        if method=='GET':
            if endpoint==o.resource_locations()[0]:return 404,[],b''
            if endpoint==o.resource_locations()[1]:return 200,[],json.dumps(self.prm).encode()
            if endpoint==o.issuer_locations(ISS)[0]:return 200,[],json.dumps(self.as_doc).encode()
        if method=='POST' and endpoint==AS['token_endpoint']:return 200,[],json.dumps(self.token).encode()
        if method=='POST' and endpoint==AS['revocation_endpoint']:
            hint = url.parse_qs(body.decode())['token_type_hint'][0]
            return getattr(self, hint + '_status', self.revocation_status), [], b''
        if method=='POST' and endpoint==AS['registration_endpoint']:
            request=json.loads(body);return 201,[],json.dumps({'client_id':'registered-client','redirect_uris':request['redirect_uris'],'token_endpoint_auth_method':'none'}).encode()
        raise AssertionError('unexpected request')

class OAuthTest(unittest.TestCase):
    def test_metadata(self):
        http=Fake();prm=o.public_metadata(http);self.assertEqual(prm,PRM);self.assertEqual(o.server_metadata(http,prm,ISS),AS)
        self.assertEqual(len(http.calls),3)
        for bad in ['https://evil.invalid/token','http://auth.example.invalid/token','https://auth.example.invalid@evil.invalid/token','https://auth.example.invalid/token#frag','https://auth.example.invalid:444/token']:
            http.as_doc['token_endpoint']=bad
            with self.assertRaises(o.OAuthError):o.server_metadata(http,prm,ISS)
        http.as_doc=AS.copy();http.as_doc['code_challenge_methods_supported']=['plain']
        with self.assertRaises(o.OAuthError):o.server_metadata(http,prm,ISS)
        http.prm['resource']='https://evil.invalid/mcp'
        with self.assertRaises(o.OAuthError):o.public_metadata(http)

    def test_bitget_cross_origin_consent(self):
        prm = {'resource': o.RESOURCE, 'authorization_servers': [o.BITGET_ISSUER]}
        metadata = {**AS, 'issuer': o.BITGET_ISSUER, 'authorization_endpoint': o.BITGET_CONSENT,
                    'token_endpoint': o.BITGET_ISSUER + '/token',
                    'registration_endpoint': o.BITGET_ISSUER + '/register',
                    'revocation_endpoint': o.BITGET_ISSUER + '/revoke',
                    'scopes_supported': ['code'], 'authorization_response_iss_parameter_supported': True}

        def http(method, endpoint):
            self.assertEqual(method, 'GET')
            self.assertEqual(endpoint, o.AGENT_ORIGIN + '/.well-known/oauth-authorization-server/oauth')
            return 200, [], json.dumps(metadata).encode()

        http.origins = {o.AGENT_ORIGIN}
        self.assertEqual(o.server_metadata(http, prm, o.BITGET_ISSUER), metadata)
        with self.assertRaises(o.OAuthError):
            o.https_endpoint(o.BITGET_CONSENT, http.origins)
        for field in ('token_endpoint', 'registration_endpoint', 'revocation_endpoint'):
            with self.subTest(field=field):
                original = metadata[field]
                metadata[field] = o.BITGET_CONSENT
                with self.assertRaises(o.OAuthError):
                    o.server_metadata(http, prm, o.BITGET_ISSUER)
                metadata[field] = original
        http.origins.add(ORIGIN)
        for field, value in (('token_endpoint', ORIGIN + '/token'),
                             ('revocation_endpoint', o.BITGET_ISSUER + '/token'),
                             ('authorization_response_iss_parameter_supported', False)):
            original = metadata[field]
            metadata[field] = value
            with self.assertRaises(o.OAuthError):
                o.server_metadata(http, prm, o.BITGET_ISSUER)
            metadata[field] = original
        metadata['authorization_endpoint'] = o.BITGET_CONSENT + '?state=other'
        with self.assertRaises(o.OAuthError):
            o.server_metadata(http, prm, o.BITGET_ISSUER)
    def test_pkce_and_scope(self):
        v,c=o.pkce();self.assertEqual(c,o.b64url(hashlib.sha256(v.encode()).digest()));self.assertGreaterEqual(len(v),43);self.assertNotEqual(v,o.pkce()[0])
        redirect='http://127.0.0.1:12345/oauth/callback';q=url.parse_qs(url.urlsplit(o.authorization_url(AS,'client',redirect,c,'state','market')).query)
        self.assertEqual(q['resource'],[o.RESOURCE]);self.assertEqual(q['code_challenge_method'],['S256']);self.assertEqual(q['redirect_uri'],[redirect]);self.assertNotIn('code_verifier',q)
        with self.assertRaises(o.OAuthError):o.checked_scope('trade',PRM,AS)
        with self.assertRaises(o.OAuthError):o.append_query(ORIGIN+'/authorize?state=bad',{'state':'good'})
    def test_callback(self):
        with o.callback_listener('fixture-state',ISS,0,True) as (server,result,redirect):
            port=server.server_port
            def request(params,host=None):
                thread=threading.Thread(target=server.handle_request);thread.start()
                conn=http.client.HTTPConnection('127.0.0.1',port,timeout=3)
                conn.request('GET','/oauth/callback?'+url.urlencode(params),headers={'Host':host or f'127.0.0.1:{port}'})
                r=conn.getresponse();r.read();conn.close();thread.join(3);self.assertFalse(thread.is_alive());return r.status
            self.assertEqual(request({'state':'bad','code':'fixture-code','iss':ISS}),400)
            self.assertEqual(request({'state':'é','code':'fixture-code','iss':ISS}),400)
            self.assertEqual(request({'state':'fixture-state','code':'fixture-code'}),400)
            self.assertEqual(request({'state':'fixture-state','code':'fixture-code','iss':ISS},'evil.invalid'),400)
            self.assertEqual(result,{})
            self.assertEqual(request({'state':'fixture-state','code':'fixture-code','iss':ISS}),200)
            self.assertEqual(result,{'code':'fixture-code'})
            self.assertEqual(request({'state':'fixture-state','code':'another-code','iss':ISS}),400)
            self.assertEqual(result,{'code':'fixture-code'})
    def test_refresh_revoke(self):
        with tempfile.TemporaryDirectory() as td:
            path=Path(td)/'agent.json';http=Fake();bundle=o.token_bundle(http.token,'client',ISS,'market','123',now=10)
            o.secure_write(path,bundle);self.assertEqual(o.secure_read(path),bundle);self.assertEqual(path.stat().st_mode&0o777,0o600)
            with o.bundle_lock(path):
                with self.assertRaises(OSError):
                    with o.bundle_lock(path):self.fail('second writer')
            http.token={'token_type':'bearer','access_token':'new-A','refresh_token':'new-R','expires_in':50}
            o.refresh(http,AS,path);updated=o.secure_read(path);self.assertEqual(updated['refresh_token'],'new-R');self.assertEqual(updated['account_uid'],'123')
            fields=url.parse_qs(http.calls[-1][2].decode());self.assertEqual(fields['resource'],[o.RESOURCE]);self.assertEqual(fields['refresh_token'],['fixture-R'])
            http.token['scope']='market trade'
            with self.assertRaises(o.OAuthError):o.refresh(http,AS,path)
            self.assertEqual(o.secure_read(path),updated)
            http.revocation_status=500
            with self.assertRaises(o.OAuthError):o.revoke(http,AS,path)
            self.assertTrue(path.exists());http.revocation_status=200;o.revoke(http,AS,path);self.assertFalse(path.exists())
    def test_partial_revoke_no_refresh_or_automatic_retry(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / 'agent.json'
            http = Fake()
            o.secure_write(path, o.token_bundle(http.token, 'client', ISS, 'market', '123'))
            with self.assertRaises(o.OAuthError):
                o.revoke(http, {**AS, 'revocation_endpoint_auth_methods_supported': 'none'}, path)
            self.assertFalse(http.calls)
            http.access_token_status = 429
            with self.assertRaisesRegex(o.OAuthError, 'HTTP 429'):
                o.revoke(http, AS, path)
            remaining = o.secure_read(path)
            self.assertIsNone(remaining['refresh_token'])
            self.assertEqual(remaining['expires_at'], 0)
            with self.assertRaises(o.OAuthError):
                o.refresh(http, AS, path)
            self.assertEqual(len(http.calls), 2)
            http.access_token_status = 200
            o.revoke(http, AS, path)
            self.assertFalse(path.exists())
            self.assertEqual([url.parse_qs(c[2].decode())['token'][0] for c in http.calls],
                             ['fixture-R', 'fixture-A', 'fixture-A'])

    def test_registration_and_file_security(self):
        http=Fake();self.assertEqual(o.register(http,AS,'http://127.0.0.1:12345/oauth/callback'),'registered-client')
        with tempfile.TemporaryDirectory() as td:
            path=Path(td)/'token.json';o.secure_write(path,{'fixture':'value'});path.chmod(0o644)
            with self.assertRaises(o.OAuthError):o.secure_read(path)
            path.chmod(0o600);link=Path(td)/'link';link.symlink_to(path)
            with self.assertRaises(OSError):o.secure_read(link)
            other=Path(td)/'hard';os.link(path,other)
            with self.assertRaises(o.OAuthError):o.secure_read(path)
        with self.assertRaises(o.OAuthError):o.decode(b'{"a":1,"a":2}')
        with self.assertRaises(o.OAuthError):o.token_bundle({'token_type':'Bearer','access_token':'a','expires_in':0},'client',ISS,'','1')

if __name__=='__main__':unittest.main()
