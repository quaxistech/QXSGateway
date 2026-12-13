#!/usr/bin/env python3
"""Настоящие Unix/TLS соединения к production server. Без обращения к биржам."""
import base64
import hashlib
import http.client
import json
import os
import pathlib
import socket
import shutil
import ssl
import struct
import subprocess
import sys
import tempfile
import time

DAEMON, CLI, ROOT, OPENSSL, FIXTURE, NATIVE = sys.argv[1:]

def check(condition, message):
    if not condition:
        raise RuntimeError(message)

class UnixHTTP(http.client.HTTPConnection):
    def __init__(self, path):
        super().__init__('localhost', timeout=5)
        self.path = str(path)
    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self.path)

OWNER = "c" * 64

def req(path, method, route, body=None, headers=None):
    c = UnixHTTP(path)
    try:
        h={"Authorization":"Bearer "+OWNER};h.update(headers or {})
        c.request(method, route, body=body, headers=h)
        response = c.getresponse()
        return response.status, json.loads(response.read())
    finally:
        c.close()

def read_exact(sock, n):
    result = bytearray()
    while len(result) < n:
        piece = sock.recv(n-len(result))
        check(piece, 'unexpected EOF')
        result.extend(piece)
    return bytes(result)

def ws_connect(path, auth=None):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(5)
    s.connect(str(path))
    key = base64.b64encode(os.urandom(16)).decode()
    request = ('GET /v1/stream HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
               f'Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n' + (f'Authorization: {auth}\r\n' if auth else '') + '\r\n')
    s.sendall(request.encode())
    response = bytearray()
    while not response.endswith(b'\r\n\r\n'):
        response.extend(read_exact(s, 1))
        check(len(response) < 8192, 'oversized upgrade')
    check(response.startswith(b'HTTP/1.1 101'), 'upgrade failed')
    return s

def ws_send(sock, obj):
    data = json.dumps(obj).encode()
    mask = os.urandom(4)
    check(len(data) < 65536, 'fixture frame size')
    size = bytes([0x80 | len(data)]) if len(data) < 126 else bytes([0xfe]) + struct.pack('!H', len(data))
    sock.sendall(bytes([0x81])+size+mask+bytes(v ^ mask[i % 4] for i,v in enumerate(data)))

def ws_read(sock):
    head = read_exact(sock, 2)
    check(head[0] in (0x81,0x82) and head[1] < 128, 'unexpected server frame')
    n = head[1]
    if n == 126:
        n = struct.unpack('!H',read_exact(sock,2))[0]
    elif n == 127:
        n = struct.unpack('!Q',read_exact(sock,8))[0]
    check(n < 1024*1024, 'oversized frame')
    raw=read_exact(sock,n)
    if head[0]==0x82:
        check(len(raw)>=4,'binary prefix');size=struct.unpack('!I',raw[:4])[0]
        check(0<size<=65536 and size<=len(raw)-4,'binary metadata length')
        obj=json.loads(raw[4:4+size]);check(obj['format']=='binary','binary format');obj['payload']=raw[4+size:];return obj
    return json.loads(raw)

def write_policy(path, data):
    path.write_text(json.dumps(data), encoding='utf-8')
    path.chmod(0o600)

def run_cli(path, *args, input_text=None, expected=0):
    auth = [] if '--token-file' in args else ['--token-file',str(path.parent/'owner-token')]
    p = subprocess.run([CLI,'--socket',str(path),*auth,*args],input=input_text,text=True,capture_output=True,timeout=10)
    check(p.returncode == expected, f'CLI {args}: {p.returncode} {p.stderr}')
    return json.loads(p.stdout)

def start(path, config, fake=False, root=ROOT):
    command=[FIXTURE,str(root),str(config),str(path)] if fake else [DAEMON,'--serve',str(config),'--catalog-root',str(root),'--socket',str(path)]
    p = subprocess.Popen(command,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        deadline=time.monotonic()+15
        while time.monotonic()<deadline:
            if p.poll() is not None:
                raise RuntimeError('server exited: '+p.stderr.read())
            try:
                if req(path,'GET','/v1/health')[0]==200:
                    return p
            except (OSError,ValueError,http.client.HTTPException):
                pass
            time.sleep(.05)
        raise RuntimeError('server not ready')
    except BaseException:
        p.kill();p.wait();raise

def stop(p,path):
    p.terminate()
    try:
        p.wait(timeout=35)
        check(p.returncode == 0, 'daemon shutdown failed: '+p.stderr.read())
        check(not path.exists(), 'socket not removed')
    finally:
        if p.poll() is None:
            p.kill();p.wait()
        p.stdout.close();p.stderr.close()

def openssl(*args):
    subprocess.run([OPENSSL,*map(str,args)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,timeout=10)

def certs(d):
    ca=d/'ca.pem';ca_key=d/'ca.key'
    openssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=Gateway Test CA','-keyout',ca_key,'-out',ca)
    result={}
    for name in ('server','good','other'):
        key=d/(name+'.key');csr=d/(name+'.csr');cert=d/(name+'.pem')
        openssl('req','-newkey','rsa:2048','-nodes','-subj','/CN='+name,'-keyout',key,'-out',csr)
        ext=d/(name+'.ext');ext.write_text('subjectAltName=IP:127.0.0.1\nextendedKeyUsage=serverAuth\n' if name=='server' else 'extendedKeyUsage=clientAuth\n')
        openssl('x509','-req','-in',csr,'-CA',ca,'-CAkey',ca_key,'-CAcreateserial','-days','2','-extfile',ext,'-out',cert)
        key.chmod(0o600);result[name]=(cert,key)
    return ca,result

with tempfile.TemporaryDirectory(prefix='qxg-secure-') as name:
    directory=pathlib.Path(name);directory.chmod(0o700)
    sock=directory/'gateway.sock';config=directory/'access.json';token_file=directory/'token';token='a'*64
    token_file.write_text(token);token_file.chmod(0o600)
    owner_file=directory/'owner-token';owner_file.write_text(OWNER);owner_file.chmod(0o600)
    policy={'accounts':[],'account_refs':[],'credentials':[],'principals':[
        {'id':'owner','uid':os.geteuid(),'token_sha256':hashlib.sha256(OWNER.encode()).hexdigest(),'admin':True,'grants':[{'operation':'bitget.uta.market.time','effect':'read'}]},
        {'id':'limited','uid':os.geteuid(),'token_sha256':hashlib.sha256(token.encode()).hexdigest(),'grants':[]}], 'remote':None}
    write_policy(config,policy)
    p=start(sock,config)
    try:
        check((sock.stat().st_mode & 0o777)==0o600,'socket mode')
        check(run_cli(sock,'health')['ready'],'SDK health')
        check(run_cli(sock,'capabilities')['operations']==['bitget.uta.market.time'],'owner capabilities')
        check(run_cli(sock,'--token-file',str(token_file),'capabilities')['operations']==[],'separate app identity')
        check(req(sock,'GET','/v1/health',headers={'Authorization':'Bearer '+'b'*64})[0]==403,'invalid token fallback')
        check(req(sock,'GET','/v1/health',headers={'Origin':'https://example.test'})[0]==403,'browser origin denied')
        call=json.dumps({'request_id':'x','operation':'bitget.uta.market.time','params':{}})
        check(req(sock,'POST','/v1/call',call,{'Authorization':'Bearer '+token})[0]==403,'ACL before dispatch')
        check(req(sock,'POST','/v1/call',json.dumps({'request_id':'x','operation':'bitget.uta.market.time','params':{},'url':'https://example.test'}))[0]==400,'SSRF unknown field')
        check(req(sock,'POST','/v1/admin/reload','{}',{'Authorization':'Bearer '+token})[0]==403,'admin denied')
        with ws_connect(sock,'Bearer '+token) as ws:
            ws_send(ws,{'type':'ping','request_id':'p'});check(ws_read(ws)['type']=='pong','IPC ping')
            ws_send(ws,{'type':'subscribe','request_id':'s','operation':'bingx.swap.ws.depth5','params':{'symbol':'BTC-USDT'}});check(ws_read(ws)['status']=='ACCESS_DENIED','stream ACL')
        policy['principals'][0]['grants']=[];write_policy(config,policy)
        check(run_cli(sock,'reload')['status']=='OK','atomic reload')
        check(run_cli(sock,'capabilities')['operations']==[],'revoked policy')
        check(req(sock,'POST','/v1/call',call)[0]==403,'revoked operation denied')
        check(run_cli(sock,'status')['http_dispatches']==0,'no external calls')
        policy['principals'][0]['grants']=[{'operation':'bitget.uta.market.time','effect':'read'}];write_policy(config,policy)
        check(req(sock,'POST','/v1/admin/reload','{}')[0]!=200,'reload must not expand rights')
        check(run_cli(sock,'capabilities')['operations']==[],'failed reload preserves old snapshot')
    finally:
        stop(p,sock)
    ca, pairs=certs(directory)
    good_cert,good_key=pairs['good'];server_cert,server_key=pairs['server']
    fingerprint=hashlib.sha256(ssl.PEM_cert_to_DER_cert(good_cert.read_text())).hexdigest()
    with socket.socket() as reserve:
        reserve.bind(('127.0.0.1',0));port=reserve.getsockname()[1]
    policy['remote']={'address':'127.0.0.1','port':port,'host':f'127.0.0.1:{port}','certificate':str(server_cert),'key':str(server_key),'ca':str(ca)}
    policy['principals'].append({'id':'remote-good','certificate_sha256':fingerprint,'grants':[]})
    write_policy(config,policy);p=start(sock,config)
    try:
        remote=[CLI,'--remote',f'https://127.0.0.1:{port}',str(ca),str(good_cert),str(good_key),'health']
        good=subprocess.run(remote,capture_output=True,text=True,timeout=10);check(good.returncode==0,'mTLS SDK good client: '+good.stderr)
        other_cert,other_key=pairs['other'];bad=subprocess.run([CLI,'--remote',f'https://127.0.0.1:{port}',str(ca),str(other_cert),str(other_key),'health'],capture_output=True,text=True,timeout=10);check(bad.returncode!=0,'unknown valid-CA cert denied')
        context=ssl.create_default_context(cafile=str(ca));c=http.client.HTTPSConnection('127.0.0.1',port,context=context,timeout=5)
        try:
            c.request('GET','/v1/health');r=c.getresponse();check(r.status!=200,'missing cert denied')
        except (OSError,http.client.HTTPException):
            pass
        finally:
            c.close()
    finally:
        stop(p,sock)
    # Fake upstream is injected only by the separately compiled test runner.
    # Both real IPC clients go through the production ACL, scheduler and engine.
    policy['remote']=None;policy['principals'].pop()
    public_ops=['binance.spot.market.time','binance.spot.ws.book-ticker','binance.spot.ws.time']
    policy['principals'][0]['grants']=[{'operation':op,'effect':'read'} for op in public_ops]
    policy['principals'][1]['grants']=[{'operation':public_ops[1],'effect':'read'}]
    write_policy(config,policy);p=start(sock,config,fake=True)
    try:
        call=json.dumps({'request_id':'http-1','operation':public_ops[0],'params':{}})
        result=run_cli(sock,'call',input_text=call)
        check(result['status']=='OK' and '9007199254740993' in result['raw_json'],'real IPC exact RAW')
        check('Set-Cookie' not in result['upstream_headers'],'header allowlist')
        rpc=json.dumps({'request_id':'rpc-1','operation':public_ops[2],'params':{}})
        check(run_cli(sock,'call',input_text=rpc)['status']=='OK','IPC WS RPC')
        with ws_connect(sock,'Bearer '+OWNER) as a, ws_connect(sock,'Bearer '+token) as b:
            request={'type':'subscribe','request_id':'s','operation':public_ops[1],'params':{'symbol':'BTCUSDT'}}
            ws_send(a,request);ws_send(b,request)
            def first_data(conn):
                subscription=None
                for _ in range(16):
                    frame=ws_read(conn)
                    if frame['type']=='subscribed':
                        subscription=frame['subscription_id']
                    if frame['type']=='data':
                        check(subscription==frame['subscription_id'],'data only after subscribed')
                        return subscription,frame['payload']
                raise RuntimeError('no market data')
            id_a,raw_a=first_data(a);id_b,raw_b=first_data(b)
            check(id_a!=id_b and raw_a==raw_b and '9007199254740993' in raw_a,'two IPC consumers share exact market data')
            stats=run_cli(sock,'status');check(stats['ws_channels']==1 and stats['ws_consumers']==2,'one shared stream')
            check(stats['budget_clients']==2 and stats['budget_pending']==0 and stats['budget_bytes']>=2*1024*1024,'shared resource admission')
            # Revoking limited principal must not disconnect owner or reset pools.
            policy['principals'][1]['grants']=[];write_policy(config,policy)
            check(run_cli(sock,'reload')['status']=='OK','active ACL revoke')
            stats=run_cli(sock,'status');check(stats['ws_channels']==1 and stats['ws_consumers']==1,'revocation isolates other consumer')
            check(stats['budget_clients']==1,'revocation releases client lease')
            ws_send(a,{'type':'unsubscribe','request_id':'u','subscription_id':id_a})
            for _ in range(32):
                if ws_read(a)['type']=='unsubscribed':break
            else:raise RuntimeError('unsubscribe missing')
    finally:
        stop(p,sock)
    # Synthetic private contract, only in the temporary test directory and
    # injected fake transport. No request can reach a real exchange.
    root=directory/'fixture-catalog';shutil.copytree(ROOT,root)
    bd=root/'binance';manifest=bd/'manifest.json';ops=bd/'rest/spot-v3/market.json';coverage=bd/'coverage.json'
    def load(path): return json.loads(path.read_text())
    def save(path,obj): path.write_text(json.dumps(obj),encoding='utf-8')
    m=load(manifest);m['revision']='binance-fixture-r1';m['schemas'].extend(['fixture-request.json','fixture-reconcile-request.json','fixture-reconcile-success.json']);save(manifest,m)
    (root/'fixture-ws-enabled').touch()
    protocols=bd/'protocols.json';protocol_doc=load(protocols)
    protocol_doc['profiles'].extend(['fixture-ws-rpc','fixture-ws-stream']);save(protocols,protocol_doc)
    save(bd/'schemas/fixture-request.json',{'type':'object','properties':{'clientId':{'type':'string'},'amount':{'type':'string'},'mode':{'type':'string'}},'required':['clientId','amount','mode'],'additionalProperties':False})
    save(bd/'schemas/fixture-reconcile-request.json',{'type':'object','properties':{'clientId':{'type':'string'}},'required':['clientId'],'additionalProperties':False})
    save(bd/'schemas/fixture-reconcile-success.json',{'type':'object','properties':{'clientId':{'type':'string'},'terminal':{'type':'string'}},'required':['clientId','terminal'],'additionalProperties':False})
    entries=load(ops);source=entries[0]['source'];date=entries[0]['verified_at'];op='binance.fixture.write'
    entries.append({'id':op,'profile':'spot-v3','kind':'rest','method':'POST','path':'/api/v3/qxg-fixture-write','auth':'fixture-hmac','permissions':['fixture-write'],'effect':'write','body_format':'json',
        'parameters':[{'name':name,'in':'body'} for name in ('clientId','amount','mode')],
        'request_schema':'fixture-request.json','response_variants':{'success':'time-success.json','exchange_error':'rest-error.json'},
        'rate_limits':[{'group':'local.fixture.account','scope':'account','max':3,'weight':1,'window_ms':60000}],
        'retry':'none','pagination':'none','source':source,'verified_at':date})
    read_op='binance.fixture.reconcile'
    entries.append({'id':read_op,'profile':'spot-v3','kind':'rest','method':'GET','path':'/api/v3/qxg-fixture-reconcile','auth':'fixture-hmac','permissions':['fixture-read'],'effect':'read',
        'parameters':[{'name':'clientId','in':'query'}],'request_schema':'fixture-reconcile-request.json','response_variants':{'success':'fixture-reconcile-success.json','exchange_error':'rest-error.json'},
        'rate_limits':[{'group':'local.fixture.reconcile','scope':'account','max':8,'weight':1,'window_ms':60000}],'retry':'safe_read','pagination':'none','source':source,'verified_at':date});save(ops,entries)
    cv=load(coverage);cv.extend({'id':oid,'status':'DOCUMENTED','source':source,'verified_at':date,'reason':'Synthetic test only, never a real Binance operation.'} for oid in (op,read_op));save(coverage,cv)
    def key(name,value):
        file=directory/name;file.write_text(value);file.chmod(0o600);return str(file)
    policy['accounts']=[{'id':i,'master':'master','exchange':'binance','uid':uid,'profile':'spot-v3','environment':'live'} for i,uid in [('master','100'),('sub-a','101'),('sub-b','102')]]
    for account in policy['accounts']:account['additional_profiles']=['fixture-ws-rpc','fixture-ws-stream']
    policy['account_refs']=[{'ref':'a','account':'sub-a'},{'ref':'b','account':'sub-b'}]
    policy['credentials']=[{'id':i,'account':a,'generation':1,'file':key(i,'fixture-key-'+k),'effects':['read','trade']} for i,a,k in [('key-a','sub-a','A'),('key-b','sub-a','B'),('key-c','sub-b','C')]]
    policy['principals'][0]['grants']=[{'operation':public_ops[0],'effect':'read'},{'operation':op,'account_ref':'a','credential':'key-a','effect':'trade'},{'operation':op,'account_ref':'b','credential':'key-c','effect':'trade'}]
    policy['principals'][0]['grants'].extend([{'operation':read_op,'account_ref':'a','credential':'key-a','effect':'read'},{'operation':read_op,'account_ref':'b','credential':'key-c','effect':'read'}])
    policy['principals'][1]['grants']=[{'operation':op,'account_ref':'a','credential':'key-b','effect':'trade'},{'operation':read_op,'account_ref':'a','credential':'key-b','effect':'read'}]
    write_policy(config,policy)
    ws_op='binance.fixture.ws.write';ws_stream='binance.fixture.ws.stream'
    for principal,ref,cred in [(0,'a','key-a'),(0,'b','key-c'),(1,'a','key-b')]:
        policy['principals'][principal]['grants'].extend([{'operation':ws_op,'account_ref':ref,'credential':cred,'effect':'trade'},
            {'operation':ws_stream,'account_ref':ref,'credential':cred,'effect':'read'}])
    write_policy(config,policy)
    def ws_command(cid,account='a',mode='ok',auth=OWNER):
        body=json.dumps({'request_id':'req-'+cid,'operation':ws_op,'account_ref':account,'command_id':cid,'params':{'clientId':cid,'mode':mode}})
        return req(sock,'POST','/v1/call',body,{'Authorization':'Bearer '+auth})[1]
    def ws_sub(conn,account):
        ws_send(conn,{'type':'subscribe','request_id':'private','operation':ws_stream,'account_ref':account,'params':{'topic':'binary'}})
        accepted=None
        for _ in range(32):
            frame=ws_read(conn)
            if frame['type']=='subscribed':accepted=frame['subscription_id']
            if frame['type']=='data':
                check(accepted==frame['subscription_id'],'data only after subscription ACK')
                check(frame['format']=='binary' and frame['epoch']>0 and frame['sequence']>0,'binary metadata');return frame['payload']
            if frame['type']=='error':raise RuntimeError(f'private subscribe error {frame}')
        raise RuntimeError('private stream data missing')
    def command(cid,account='a',mode='ok',amount='0.00000000000000000001',auth=OWNER):
        body=json.dumps({'request_id':'req-'+cid,'operation':op,'account_ref':account,'command_id':cid,'params':{'clientId':cid,'amount':amount,'mode':mode}})
        return req(sock,'POST','/v1/call',body,{'Authorization':'Bearer '+auth})[1]
    disabled=directory/'clock-disabled'
    disabled.touch()
    p=start(sock,config,fake=True,root=root)
    try:
        cold=command('cold');check(cold['status']=='UNAVAILABLE',f'no wall-clock fallback: {cold}')
        disabled.unlink()
        # Первый write сам синхронизирует время через общий public engine.
        first=command('one');check(first['command_state']=='CONFIRMED' and json.loads(first['raw_json'])['key']=='A','durable signed write')
        read=json.dumps({'request_id':'retry-read','operation':read_op,'account_ref':'a','params':{'clientId':'retry'}})
        retry=req(sock,'POST','/v1/call',read,{'Authorization':'Bearer '+OWNER})[1]
        check(retry['status']=='OK' and retry['attempts']==2,f'safe private retry: {retry}')
        duplicate=command('one');check(duplicate['command_state']=='CONFIRMED' and duplicate['attempts']==0,'no duplicate send')
        check(command('one',amount='0.00000000000000000002')['status']=='COMMAND_CONFLICT','different canonical bytes rejected')
        check(command('deny',account='b',auth=token)['status']=='ACCESS_DENIED','other subaccount denied')
        check(command('two',mode='not-sent',auth=token)['command_state']=='NOT_SENT','durable not sent')
        check(command('three',mode='unknown',auth=token)['command_state']=='UNKNOWN_OUTCOME','ambiguous result')
        check(command('three',mode='unknown',auth=token)['attempts']==0,'ambiguous write never replayed')
        # New credential generation, same account quota. No fallback to master.
        policy['credentials'][0]['file']=key('key-a-v2','fixture-key-D');policy['credentials'][0]['generation']=2
        write_policy(config,policy);check(run_cli(sock,'reload')['status']=='OK','credential rotation')
        check(command('one')['command_state']=='CONFIRMED','dedup stable across rotation')
        check(command('four')['status']=='RATE_LIMITED','account quota shared across two keys and rotation')
        other=command('other',account='b');check(other['command_state']=='CONFIRMED' and json.loads(other['raw_json'])['key']=='C','subaccount isolation')
    finally: stop(p,sock)
    p=start(sock,config,fake=True,root=root)
    try:
        # Duplicates are resolved before clock/quota, including after restart.
        check(command('one')['attempts']==0 and command('one')['command_state']=='CONFIRMED','confirmed after restart')
        check(command('two',mode='not-sent',auth=token)['command_state']=='NOT_SENT','NOT_SENT after restart')
        check(command('three',mode='unknown',auth=token)['command_state']=='UNKNOWN_OUTCOME','unknown after restart')
        listing=run_cli(sock,'recovery',input_text=json.dumps({'after':'','limit':100}))
        check(listing['status']=='OK' and len(listing['commands'])==1,f'recovery list: {listing}')
        item=listing['commands'][0];check(item['reference']=='three' and item['principal']=='limited','stored recovery binding')
        check(req(sock,'POST','/v1/admin/recovery',json.dumps({'after':'','limit':100}),{'Authorization':'Bearer '+token})[0]==403,'non-admin recovery denied')
        check(req(sock,'POST','/v1/admin/reconcile',json.dumps({'id':item['id'],'outcome':'CONFIRMED'}))[0]==400,'no caller-supplied evidence')
        rec=run_cli(sock,'reconcile',input_text=json.dumps({'id':item['id']}))
        check(rec.get('command_state')=='CONFIRMED',f'read-only reconcile: {rec}')
        reconciled=command('three',mode='unknown',auth=token);check(reconciled['command_state']=='CONFIRMED' and reconciled['attempts']==0,'reconciled duplicate never sent')
        rotated=command('new-key');check(rotated['command_state']=='CONFIRMED' and json.loads(rotated['raw_json'])['key']=='D','new generation used')
        policy['principals'][0]['grants']=[g for g in policy['principals'][0]['grants'] if g.get('account_ref')!='a']
        write_policy(config,policy);check(run_cli(sock,'reload')['status']=='OK','private revoke')
        check(command('new-key')['status']=='ACCESS_DENIED','revoked principal gets no old private result')
    finally: stop(p,sock)
    # New session after existing REST revoke tests. Owner retains b, limited retains a.
    p=start(sock,config,fake=True,root=root)
    try:
        check(ws_command('ws-deny',account='a')['status']=='ACCESS_DENIED','RPC revoked account')
        first=ws_command('ws-ok',account='b');check(first['command_state']=='CONFIRMED' and json.loads(first['raw_json'])['key']=='C','authenticated durable WS RPC')
        check(ws_command('ws-ok',account='b')['attempts']==0,'WS duplicate not sent')
        check(ws_command('ws-ok',account='b',mode='reject')['status']=='COMMAND_CONFLICT','WS conflicting command')
        rejected=ws_command('ws-reject',account='b',mode='reject');check(rejected['command_state']=='REJECTED','WS rejection evidence')
        lost=ws_command('ws-recover',account='b',mode='unknown');check(lost['command_state']=='UNKNOWN_OUTCOME','WS ambiguous result')
        check(ws_command('ws-recover',account='b',mode='unknown')['attempts']==0,'ambiguous WS not replayed')
        native=subprocess.run([NATIVE,str(sock),str(owner_file),'b','C'],capture_output=True,text=True,timeout=40)
        check(native.returncode==0,'native Unix SDK: '+native.stderr)
        with ws_connect(sock,'Bearer '+OWNER) as a, ws_connect(sock,'Bearer '+token) as b:
            check(ws_sub(a,'b')==b'\x00\xffC','binary upstream bytes account b')
            check(ws_sub(b,'a')==b'\x00\xffB','private key isolation')
            # Rotate one credential without exposing payload from other account.
            policy['credentials'][2]['file']=key('key-c-v2','fixture-key-D');policy['credentials'][2]['generation']=2
            write_policy(config,policy);check(run_cli(sock,'reload')['status']=='OK','WS credential rotation')
            with ws_connect(sock,'Bearer '+OWNER) as fresh:
                check(ws_sub(fresh,'b')==b'\x00\xffD','rotated WS login')
            for _ in range(32):
                frame=ws_read(b)
                if frame['type']=='data':check(frame['payload']==b'\x00\xffB','unaffected private session');break
            else:raise RuntimeError('unaffected stream missing')
    finally:stop(p,sock)
    policy['remote']={'address':'127.0.0.1','port':port,'host':f'127.0.0.1:{port}','certificate':str(server_cert),'key':str(server_key),'ca':str(ca)}
    policy['principals'].append({'id':'remote-good','certificate_sha256':fingerprint,'grants':[
        {'operation':ws_stream,'account_ref':'b','credential':'key-c','effect':'read'}]})
    write_policy(config,policy)
    p=start(sock,config,fake=True,root=root)
    try:
        native=subprocess.run([NATIVE,f'https://127.0.0.1:{port}',str(ca),str(good_cert),str(good_key),'b','D'],capture_output=True,text=True,timeout=40)
        check(native.returncode==0,'native WSS mTLS SDK: '+native.stderr)
        check(ws_command('ws-ok',account='b')['attempts']==0,'WS dedup after restart')
        listing=run_cli(sock,'recovery',input_text=json.dumps({'after':'','limit':100}))
        item=next(x for x in listing['commands'] if x['reference']=='ws-recover')
        result=run_cli(sock,'reconcile',input_text=json.dumps({'id':item['id']}))
        check(result.get('command_state')=='CONFIRMED','WS independent REST read reconciliation')
        check(ws_command('ws-recover',account='b',mode='unknown')['attempts']==0,'reconciled WS no replay')
    finally:stop(p,sock)
print('Unix IPC / principals / mTLS / shared WS / private gate / durable dedup / rotation / quotas / shutdown OK')
