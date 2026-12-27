#!/usr/bin/env python3
"""Настоящие Unix/TLS соединения к production server. Без обращения к биржам."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import http.client
import json
import os
import pathlib
import socket
import shutil
import ssl
import subprocess
import sys
import tempfile
import time

from ws_fixture_client import ws_connect, ws_send, ws_read, expect_close

DAEMON, CLI, ROOT, OPENSSL, FIXTURE, NATIVE = sys.argv[1:]

def check(condition, message):
    if not condition:
        raise RuntimeError(message)

def summary(obj):
    if not isinstance(obj,dict):return {'type':type(obj).__name__}
    return {key:obj[key] for key in ('request_id','operation','status','delivery','command_state','attempts') if key in obj}

def field(obj,key):
    check(isinstance(obj,dict) and key in obj,f'missing {key}: {summary(obj)}')
    return obj[key]

class UnixHTTP(http.client.HTTPConnection):
    def __init__(self, path, timeout=5):
        super().__init__('localhost', timeout=timeout)
        self.path = str(path)
    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(self.timeout)
        self.sock.connect(self.path)

OWNER = "c" * 64

def req(path, method, route, body=None, headers=None, timeout=5):
    c = UnixHTTP(path,timeout)
    try:
        h={"Authorization":"Bearer "+OWNER};h.update(headers or {})
        c.request(method, route, body=body, headers=h)
        response = c.getresponse()
        obj=json.loads(response.read())
        print(f'IPC {method} {route} HTTP {response.status}: {summary(obj)}',file=sys.stderr,flush=True)
        return response.status,obj
    finally:
        c.close()

def write_policy(path, data):
    path.write_text(json.dumps(data), encoding='utf-8')
    path.chmod(0o600)

def run_cli(path, *args, input_text=None, expected=0):
    auth = [] if '--token-file' in args else ['--token-file',str(path.parent/'owner-token')]
    # Reload заново проверяет весь каталог. На ASan проверка может занять
    # больше 10 секунд; CLI сам ограничивает ожидание запроса 70 секундами.
    timeout = 75 if args[-1] in ('reload','reload-checked') else 10
    p = subprocess.run([CLI,'--socket',str(path),*auth,*args],input=input_text,text=True,capture_output=True,timeout=timeout)
    obj=json.loads(p.stdout) if p.stdout else {}
    check(expected is None or p.returncode == expected, f'CLI {args}: {p.returncode} {summary(obj)} {p.stderr}')
    print(f'CLI response: {summary(obj)}',file=sys.stderr,flush=True)
    return obj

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
    silent_path=directory/'silent.sock'
    with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as silent:
        silent.bind(str(silent_path));silent_path.chmod(0o600);silent.listen(2)
        stalled=subprocess.run([NATIVE,str(silent_path),str(owner_file)],timeout=6)
        check(stalled.returncode==0,'SDK pre-cancel and ambiguous timeout')
        silent.settimeout(1)
        with silent.accept()[0] as sent:
            check(b'POST /v1/admin/reload' in sent.recv(4096),'timeout after actual send')
        with silent.accept()[0] as ws_sent:
            check(b'GET /v1/stream' in ws_sent.recv(4096),'silent Stream::open upgrade attempt')
        silent.setblocking(False)
        try:
            silent.accept()[0].close()
            raise RuntimeError('automatic replay after timeout')
        except BlockingIOError:
            pass
    policy={'accounts':[],'account_refs':[],'credentials':[],'principals':[
        {'id':'owner','uid':os.geteuid(),'token_sha256':hashlib.sha256(OWNER.encode()).hexdigest(),'admin':True,'grants':[{'operation':'bitget.uta.market.time','effect':'read'}]},
        {'id':'limited','uid':os.geteuid(),'token_sha256':hashlib.sha256(token.encode()).hexdigest(),'grants':[]}], 'remote':None}
    policy['instance_id']='first'
    policy['principals'][1]['observe']=True
    write_policy(config,policy)
    checked=subprocess.run([CLI,'config','validate','--access',str(config),'--catalog',str(ROOT)],capture_output=True,text=True,timeout=20)
    check(checked.returncode==0,'offline config validation: '+checked.stderr)
    invalid=subprocess.run([CLI,'config','validate','--access',str(directory/'absent.json')],capture_output=True,text=True,timeout=20)
    check(invalid.returncode!=0,'offline invalid config rejected')
    p=start(sock,config)
    try:
        check((sock.stat().st_mode & 0o777)==0o600,'socket mode')
        check(run_cli(sock,'health')['ready'],'SDK health')
        initial=run_cli(sock,'snapshot')
        next_snapshot=time.monotonic()+0.5
        check(initial['fresh'] and initial['instance_id']=='first' and initial['config_revision']==1
              and initial['boot_id']==run_cli(sock,'health')['boot_id'],'identified first service')
        check(initial.get('journal')=='DISABLED' and initial.get('recovery')=='DISABLED'
              and initial.get('degraded') is False and initial.get('can_reconcile') is False,
              f'public read-only journal disabled and healthy: {initial}')
        check(isinstance(initial.get('call_errors_by_status'),dict) and isinstance(initial.get('recent_errors'),list),
              'error diagnostics fields exposed to admin')
        observer=run_cli(sock,'--token-file',str(token_file),'snapshot')
        check(not observer['can_reload'] and 'if_match' not in observer and not observer['profiles']
              and all(word not in json.dumps(observer) for word in (OWNER,token,'account_ref','raw_json')),
              'bounded observer projection')
        guard=json.dumps({'if_match':initial['if_match']})
        check(run_cli(sock,'reload-checked',input_text='{}',expected=1)=={},'no checked downgrade')
        check(req(sock,'POST','/v1/admin/reload',guard,{'Authorization':'Bearer '+token})[0]==403,
              'observer cannot use owner condition')
        caps=run_cli(sock,'capabilities')
        check(caps['operations']==['bitget.uta.market.time'],'owner capabilities')
        detail,=caps['details']
        check(detail['available'] and detail['effect']=='read' and 'account_ref' not in detail and
              'success' in detail['schemas']['responses'],'public capability metadata')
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
        denied=json.dumps({'type':'subscribe','request_id':'s','operation':'bingx.swap.ws.depth5',
                           'params':{'symbol':'BTC-USDT'}}).encode()
        for mode in ('subscribe','subscribe-frames'):
            proc=subprocess.run([CLI,'--socket',str(sock),'--token-file',str(owner_file),mode],
                                input=denied,capture_output=True,timeout=10)
            raw=proc.stdout
            if mode=='subscribe-frames':
                check(raw[:1]==b'\0' and int.from_bytes(raw[1:5],'big')==len(raw)-5,'CLI error frame')
                raw=raw[5:]
            check(proc.returncode==1 and json.loads(raw)['status']=='ACCESS_DENIED','CLI terminal denial')
        policy['principals'][1]['observe']=False
        policy['principals'][0]['grants']=[];write_policy(config,policy)
        check(run_cli(sock,'reload-checked',input_text=guard)['config_revision']==2,'atomic reload')
        check(req(sock,'POST','/v1/admin/reload',guard)[0]==409,'stale reload')
        check(run_cli(sock,'--token-file',str(token_file),'snapshot',expected=1)['status']=='ACCESS_DENIED',
              'immediate observer revocation')
        caps=run_cli(sock,'capabilities')
        check(not caps['operations'] and not caps['details'],'revoked policy')
        check(req(sock,'POST','/v1/call',call)[0]==403,'revoked operation denied')
        check(run_cli(sock,'status')['http_dispatches']==0,'no external calls')
        policy['principals'][0]['grants']=[{'operation':'bitget.uta.market.time','effect':'read'}];write_policy(config,policy)
        check(req(sock,'POST','/v1/admin/reload','{}')[0]!=200,'reload must not expand rights')
        check(run_cli(sock,'capabilities')['operations']==[],'failed reload preserves old snapshot')
        time.sleep(max(0,next_snapshot-time.monotonic()))
        check(run_cli(sock,'snapshot')['config_revision']==2,'failed reload preserves revision')
    finally:
        stop(p,sock)
    other=directory/'other';other.mkdir(mode=0o700)
    other_sock=other/'gateway.sock'
    write_policy(other/'access.json',dict(policy,instance_id='second'))
    shutil.copy(owner_file,other/'owner-token')
    tickers=['bitget.uta.ws.ticker','bybit.spot.ws.ticker']
    first=dict(policy,principals=[dict(policy['principals'][0],grants=[
        {'operation':op,'effect':'read'} for op in tickers])])
    write_policy(config,first)
    with ExitStack() as stack:
        p=start(sock,config,fake=True);stack.callback(stop,p,sock)
        q=start(other_sock,other/'access.json',fake=True)
        try:
            a=run_cli(sock,'snapshot');b=run_cli(other_sock,'snapshot')
            check(a['instance_id']=='first' and b['instance_id']=='second'
                  and len({a['boot_id'],b['boot_id'],initial['boot_id']})==3,'restart and instance isolation')
            for target in (sock,other_sock):
                check(req(target,'POST','/v1/admin/reload',guard)[0]==409,'foreign or pre-restart condition')
                stats=run_cli(target,'diagnostics')
                check(stats['http_dispatches']==stats['ws_connects']==0,'passive diagnostics')
            time.sleep(2.05)
            check(req(other_sock,'POST','/v1/admin/reload',json.dumps({'if_match':b['if_match']}))[0]==409,
                  'expired sample refused without a revision change')
            fresh=run_cli(other_sock,'snapshot')
            condition=json.dumps({'if_match':fresh['if_match']})
            hold=other/'hold-reload'
            hold.touch()
            with ws_connect(other_sock,'Bearer '+OWNER) as stream, ThreadPoolExecutor(max_workers=1) as pool:
                reload_job=pool.submit(req,other_sock,'POST','/v1/admin/reload',condition)
                try:
                    deadline=time.monotonic()+4
                    while not (other/'reload-started').exists():
                        check(time.monotonic()<deadline and not reload_job.done(),'reload worker entered')
                        time.sleep(.02)
                    time.sleep(.51)
                    busy=run_cli(other_sock,'snapshot')
                    check(busy['reloading'] and not busy['ready'] and 'if_match' not in busy and
                          not busy['can_reload'] and not busy['can_reconcile'],'no guard during publication')
                    check(req(other_sock,'POST','/v1/admin/reload',condition)[0]==409,'busy replay conflicts')
                    check(req(other_sock,'POST','/v1/admin/reload','{}')[0]==503,'legacy busy response')
                    ws_send(stream,{'type':'subscribe','request_id':'while-busy','operation':tickers[0],
                                    'params':{'symbol':'BTCUSDT'}})
                    failed=ws_read(stream)
                    check(failed['type']=='error' and failed['request_id']=='while-busy' and
                          failed['status']=='UNAVAILABLE','busy stream error correlation')
                finally:
                    hold.unlink()
                check(reload_job.result()[0]==200,'guarded reload completes')
            check(req(other_sock,'POST','/v1/admin/reload',condition)[0]==409,'consumed condition replay')
        finally:
            stop(q,other_sock)
        check(not run_cli(other_sock,'snapshot',expected=1) and run_cli(sock,'health')['live'],
              'disconnected server cannot return cached success')
        clients=[stack.enter_context(ws_connect(sock,'Bearer '+OWNER)) for _ in range(12)]
        def cpu_ticks():
            return sum(map(int,pathlib.Path(f'/proc/{p.pid}/stat').read_text().split()[13:15]))
        cpu=cpu_ticks();begin=time.monotonic()
        for conn in clients:
            for index,op in enumerate(tickers):
                ws_send(conn,{'type':'subscribe','request_id':str(index),'operation':op,
                              'params':{'symbol':'BTCUSDT'}})
        for conn in clients:
            ack={};seen=set()
            for _ in range(64):
                frame=ws_read(conn)
                if frame['type']=='subscribed':
                    ack[frame['subscription_id']]=frame['request_id']
                if frame['type']=='data':
                    index=ack[frame['subscription_id']]
                    check(('1.24' if index=='0' else '1.23') in frame['payload'],'cross-exchange isolation')
                    seen.add(index)
                    if len(seen)==2:break
            check(seen=={'0','1'},'ACK followed by actual data for both adapters')
        elapsed=time.monotonic()-begin
        stats=run_cli(sock,'status')
        check(len(stats['profiles'])==2 and all(view['open']==1 for view in stats['profiles'].values())
              and 'if_match' not in stats,'ordinary status reports active profiles without a guard')
        check(stats['ws_sessions']==stats['ws_channels']==stats['ws_connects']==2
              and stats['ws_consumers']==24 and not stats['ws_overflow'],'shared upstream fan-out')
        deadline=time.monotonic()+3
        while True:
            code,active=req(sock,'GET','/v1/status?snapshot=1')
            if code!=429:break
            check(time.monotonic()<deadline,'snapshot throttle never released')
            time.sleep(.1)
        check(code==200 and len(active['profiles'])==2 and all(
              row['live_channels']==row['open']==1 and row['consumers']==12
              and row['last_data_age_ms']>=0 for row in active['profiles'].values()),
              'authorized profile data and connection gauges')
        check(req(sock,'GET','/v1/status?snapshot=1')[0]==429,'bounded poll rate')
        rss=int(pathlib.Path(f'/proc/{p.pid}/statm').read_text().split()[1])*os.sysconf('SC_PAGE_SIZE')
        print('dual-fanout',dict(first_all_ms=round(elapsed*1000),rss_bytes=rss,
              cpu_ms=1000*(cpu_ticks()-cpu)/os.sysconf('SC_CLK_TCK'),budget_bytes=stats['budget_bytes']))
        # A transport drain can enqueue more than 16 frames before the service
        # gets a chance to send any of them to an otherwise responsive client.
        (directory/'spot-ticker-burst').touch()
        prices=[]
        for _ in range(128):
            frame=ws_read(clients[0])
            check(frame['type']!='error','bounded WS burst unexpectedly terminated a subscription')
            if frame['type']!='data':
                continue
            data=json.loads(frame['payload'])['data']
            if isinstance(data,dict) and data['lastPrice']!='1.23':
                prices.append(data['lastPrice'])
                if len(prices)==24:
                    break
        check(prices==list(map(str,range(101,125))),'complete ordered WS burst')
        check(run_cli(sock,'status')['ws_overflow']==0,'no overflow during bounded WS burst')
    write_policy(config,policy)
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
    bound=dict(policy,accounts=[],account_refs=[],credentials=[],principals=[
        dict(principal,grants=[]) for principal in policy['principals']])
    reads=[]
    for exchange,profile,read,proof,params in (
        ('bybit','v5','bybit.v5.account.wallet-balance','bybit.v5.user.apikey-info',{'accountType':'UNIFIED'}),
        ('bitget','uta-v3','bitget.uta.account.assets','bitget.uta.account.info',{})):
        bound['accounts'].append(dict(id=exchange,master=exchange,uid='100',exchange=exchange,
                                      profile=profile,environment='live'))
        bound['account_refs'].append(dict(ref=exchange,account=exchange))
        for suffix in ('-a','-b'):
            material=directory/(exchange+suffix)
            material.write_text('fixture-material-'+exchange+suffix)
            material.chmod(0o600)
            bound['credentials'].append(dict(id=exchange+suffix,account=exchange,file=str(material),
                                              generation=1,effects=['read']))
        reads.append(dict(request_id='proof-check',operation=read,account_ref=exchange,params=params))
        for principal in bound['principals']:
            principal['grants'].append(dict(operation=read,account_ref=exchange,
                                             credential=exchange+'-a',effect='read'))
        bound['principals'][0]['grants'].append(dict(operation=proof,account_ref=exchange,
                                                      credential=exchange+'-a',effect='read'))
        if exchange=='bybit':
            bound['principals'][1]['grants'].append(dict(operation=proof,account_ref=exchange,
                                                         credential=exchange+'-b',effect='read'))
    write_policy(config,bound);p=start(sock,config,fake=True)
    try:
        caps=run_cli(sock,'capabilities')
        allowed=caps['operations']
        check({d['account_ref'] for d in caps['details']}=={'bitget','bybit'} and
              all(d['effect']=='read' and 'credential' not in d for d in caps['details']),
              'only granted private bindings')
        check(all(r['operation'] in allowed for r in reads) and 'bybit.v5.user.apikey-info' not in allowed,
              'same-key grants enable reads but not internal proof')
        denied=run_cli(sock,'--token-file',str(token_file),'capabilities')
        check(not denied['operations'] and not denied['details'] and not denied['private_execution'],'missing or mismatched proof')
        for read in reads:
            check(req(sock,'POST','/v1/call',json.dumps(read),{'Authorization':'Bearer '+token})[0]==403,
                  'bound read denied before dispatch')
        check(run_cli(sock,'status')['http_dispatches']==0,'no proof traffic')
    finally:
        stop(p,sock)
    bingx = pathlib.Path(ROOT)/'bingx'
    bingx_ops = {}
    for product, profile, env, marker in (
        ('swap','swap-account','live','QXG-BINGX-SWAP-REST-1'),
        ('vst','swap-account-vst','demo','QXG-BINGX-SWAP-VST-1')
    ):
        key_file = directory/f'{product}-material'
        key_file.write_text(f'{marker}\nfixture-{product}-key\nfixture-{product}-secret\n')
        key_file.chmod(0o600)
        policy['accounts'].append({'id':product,'master':product,'uid':'10000001',
            'exchange':'bingx','profile':profile,'environment':env})
        policy['account_refs'].append({'ref':product,'account':product})
        policy['credentials'].append({'id':product,'account':product,'file':str(key_file),'generation':1,'effects':['read']})
        for descriptor in json.loads((bingx/'rest'/profile/'reads.json').read_text()):
            bingx_ops[descriptor['id']] = product
    policy['principals'][0]['grants'] = [
        {'operation':op,'effect':'read','account_ref':product,'credential':product} for op,product in bingx_ops.items()
    ]
    write_policy(config,policy);p=start(sock,config,fake=True)
    try:
        capabilities=run_cli(sock,'capabilities')
        check(set(capabilities['operations'])==set(bingx_ops) and not capabilities['writes_enabled'],
              'BingX private read capabilities')
        for op,product in bingx_ops.items():
            fixture=bingx/'examples'/op.removeprefix('bingx.').replace('.','-')
            call={'request_id':'bingx-read','operation':op,'account_ref':product,
                  'params':json.loads(fixture.with_suffix('.request.json').read_text())}
            result=run_cli(sock,'call',input_text=json.dumps(call),expected=None)
            if result.get('status')=='RATE_LIMITED':
                check(result['delivery']=='NOT_SENT','local quota stops dispatch')
                time.sleep(1.05)  # Wait for the shared one-second account read budget.
                result=run_cli(sock,'call',input_text=json.dumps(call))
            check(result['status']=='OK' and result['raw_json']==fixture.with_suffix('.success.json').read_text(),
                  f'{op}: exact signed read over SDK/Unix IPC: {summary(result)}')
        call['account_ref']='swap'
        check(req(sock,'POST','/v1/call',json.dumps(call))[0]==403,'VST cannot use live grant')
        call['account_ref']='vst'
        check(req(sock,'POST','/v1/call',json.dumps(call),{'Authorization':'Bearer '+token})[0]==403,
              'BingX principal cannot borrow account grant')
        (directory/'signed-throttle').touch()
        time.sleep(1.05)  # Separate the upstream 429 from local per-second admission.
        limited=run_cli(sock,'call',input_text=json.dumps(call))
        check(limited['status']=='RATE_LIMITED' and limited['retry_after_ms']==120000 and
              limited['upstream_headers']=={'retry-after':'120'} and 'fixture-private' not in json.dumps(limited),
              'signed response retry metadata and header filtering')
        counters=run_cli(sock,'diagnostics')
        check(counters['http_429_responses']==1 and counters['call_errors']>=1 and
              counters['last_call_latency_us']>=0 and counters['calls_completed']>=1 and
              'fixture-private' not in json.dumps(counters),'safe rate-limit diagnostics')
    finally:
        stop(p,sock)
        for key in ('accounts','account_refs','credentials'):
            policy[key].clear()
    # Отдельная сессия IPC MCP с проверенным тестовым контрактом.
    mcp_id='bitget.uta.mcp.fixture.market'
    revision=json.loads((pathlib.Path(ROOT)/'bitget/manifest.json').read_text())['revision']
    descriptor={'name':'search','inputSchema':{'type':'object','properties':{'symbol':{'type':'string'}},'required':['symbol'],'additionalProperties':False}}
    mcp_config=directory/'mcp-tools.json'
    write_policy(mcp_config,{'catalog_revision':revision,'issuer':'','operations':[{'id':mcp_id,'access':'public','effect':'read','descriptor':descriptor,'fixed_arguments':{},'action_success_schema':descriptor['inputSchema']}]})
    policy['principals'][0]['grants']=[{'operation':mcp_id,'effect':'read'}]
    policy['principals'][1]['grants']=[]
    write_policy(config,policy);p=start(sock,config,fake=True)
    try:
        caps=run_cli(sock,'capabilities')
        check(caps['operations']==[mcp_id] and caps['details'][0]['schemas']['request']==descriptor['inputSchema']
              and caps['details'][0]['schemas']['responses']['success']==descriptor['inputSchema']
              and 'fixed_arguments' not in json.dumps(caps),'reviewed MCP capability')
        call={'request_id':'mcp-1','operation':mcp_id,'params':{'symbol':'BTC'}}
        result=run_cli(sock,'call',input_text=json.dumps(call))
        raw_mcp=json.loads(result['raw_json'])
        check(result['status']=='OK' and raw_mcp['jsonrpc']=='2.0' and isinstance(raw_mcp['id'],str) and raw_mcp['result']['content'][0]['text']=='fixture-mcp-response','real IPC MCP exact JSON-RPC envelope')
        mcp_throttle=directory/'mcp-throttle'
        mcp_throttle.touch()
        try:
            mcp_before=run_cli(sock,'diagnostics')['http_429_responses']
            limited_mcp=run_cli(sock,'call',input_text=json.dumps(call))
            check(limited_mcp['status']=='RATE_LIMITED' and limited_mcp.get('upstream_http_status')==429 and
                  'raw_json' not in limited_mcp,'MCP upstream 429 status')
            check(run_cli(sock,'diagnostics')['http_429_responses']==mcp_before+1,
                  'MCP upstream 429 counted in http_429_responses')
        finally:
            mcp_throttle.unlink(missing_ok=True)
        check(req(sock,'POST','/v1/call',json.dumps(call),{'Authorization':'Bearer '+token})[0]==403,'MCP principal isolation')
        call['operation']='bitget.uta.mcp.unknown'
        check(req(sock,'POST','/v1/call',json.dumps(call))[1]['status']=='UNSUPPORTED_OPERATION','unknown MCP operation rejected')
        policy['principals'][0]['grants']=[];write_policy(config,policy)
        check(run_cli(sock,'reload')['status']=='OK','revoke MCP grant')
        check(run_cli(sock,'capabilities')['operations']==[],'MCP revoked capability')
    finally:
        stop(p,sock)
        mcp_config.unlink()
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
            def revoked_public(frame):
                check(frame.get('subscription_id')==id_b and frame.get('type') in ('data','status'), 'unexpected revoked consumer frame')
                if frame['type']=='data':check(frame['payload']==raw_b,'revoked public backlog identity')
            expect_close(b,revoked_public)
            ws_send(a,{'type':'unsubscribe','request_id':'u','subscription_id':id_a})
            deadline=time.monotonic()+8
            drained=0
            while time.monotonic()<deadline:
                a.settimeout(max(.001,deadline-time.monotonic()))
                frame=ws_read(a);drained+=1
                check(drained<=4096,'unbounded data backlog before unsubscribe ACK')
                if frame['type']=='error':raise RuntimeError(f'unsubscribe error: {frame}')
                if frame['type']=='unsubscribed':
                    check(frame.get('request_id')=='u' and frame.get('subscription_id')==id_a,'unsubscribe correlation')
                    break
                check(frame.get('subscription_id')==id_a and frame['type'] in ('data','status'),'unexpected frame before unsubscribe ACK')
            else:raise RuntimeError(f'unsubscribe missing; drained={drained}')
            # FIFO barrier: после локального ACK не допускаются новые data
            # для удалённого consumer. Ping подтверждает живой IPC channel.
            a.settimeout(5)
            ws_send(a,{'type':'ping','request_id':'after-unsub'})
            barrier=ws_read(a)
            check(barrier.get('type')=='pong' and barrier.get('request_id')=='after-unsub','data after unsubscribe ACK or missing pong')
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
    session_op='binance.fixture.session'
    entries=load(ops)
    entries.append({'id':session_op,'profile':'spot-v3','kind':'rest','method':'GET','path':'/api/v3/qxg-fixture-session','auth':'fixture-hmac','permissions':['fixture-session'],'effect':'read',
        'parameters':[{'name':'clientId','in':'query'}],'request_schema':'fixture-reconcile-request.json','response_variants':{'success':'fixture-session-success.json','exchange_error':'rest-error.json'},
        'rate_limits':[{'group':'local.fixture.session','scope':'account','max':100,'weight':1,'window_ms':1000}],
        'retry':'none','pagination':'none','source':source,'verified_at':date});save(ops,entries)
    m=load(manifest);m['schemas'].append('fixture-session-success.json');save(manifest,m)
    save(bd/'schemas/fixture-session-success.json',{'type':'object','properties':{'grant':{'type':'string'}},'required':['grant'],'additionalProperties':False})
    session_issue='binance.fixture.session.issue'
    entries=load(ops)
    entries.append({'id':session_issue,'profile':'spot-v3','kind':'rest','method':'POST','path':'/api/v3/qxg-fixture-session-issue','auth':'fixture-hmac','permissions':['fixture-session-issue'],'effect':'credential','body_format':'json',
        'parameters':[{'name':'clientId','in':'body'}],'request_schema':'fixture-reconcile-request.json','response_variants':{'success':'time-success.json','exchange_error':'rest-error.json'},
        'rate_limits':[{'group':'local.fixture.session.issue','scope':'account','max':100,'weight':1,'window_ms':1000}],
        'retry':'none','pagination':'none','source':source,'verified_at':date});save(ops,entries)
    cv=load(coverage);cv.extend({'id':oid,'status':'DOCUMENTED','source':source,'verified_at':date,'reason':'Synthetic test only, never a real Binance operation.'} for oid in (op,read_op,session_op,session_issue));save(coverage,cv)
    def key(name,value):
        file=directory/name;file.write_text(value);file.chmod(0o600);return str(file)
    policy['accounts']=[{'id':i,'master':'master','exchange':'binance','uid':uid,'profile':'spot-v3','environment':'live'} for i,uid in [('master','100'),('sub-a','101'),('sub-b','102')]]
    for account in policy['accounts']:account['additional_profiles']=['fixture-ws-rpc','fixture-ws-stream']
    policy['account_refs']=[{'ref':'a','account':'sub-a'},{'ref':'b','account':'sub-b'}]
    policy['credentials']=[{'id':i,'account':a,'generation':1,'file':key(i,'fixture-key-'+k),'effects':['read','trade','credential']} for i,a,k in [('key-a','sub-a','A'),('key-b','sub-a','B'),('key-c','sub-b','C')]]
    policy['principals'][0]['grants']=[{'operation':public_ops[0],'effect':'read'},{'operation':op,'account_ref':'a','credential':'key-a','effect':'trade'},{'operation':op,'account_ref':'b','credential':'key-c','effect':'trade'}]
    policy['principals'][0]['grants'].extend([{'operation':read_op,'account_ref':'a','credential':'key-a','effect':'read'},{'operation':read_op,'account_ref':'b','credential':'key-c','effect':'read'}])
    policy['principals'][1]['grants']=[{'operation':op,'account_ref':'a','credential':'key-b','effect':'trade'},{'operation':read_op,'account_ref':'a','credential':'key-b','effect':'read'}]
    write_policy(config,policy)
    ws_op='binance.fixture.ws.write';ws_stream='binance.fixture.ws.stream'
    for principal,ref,cred in [(0,'a','key-a'),(0,'b','key-c'),(1,'a','key-b')]:
        policy['principals'][principal]['grants'].extend([{'operation':ws_op,'account_ref':ref,'credential':cred,'effect':'trade'},
            {'operation':ws_stream,'account_ref':ref,'credential':cred,'effect':'read'},
            {'operation':session_op,'account_ref':ref,'credential':cred,'effect':'read'},
            {'operation':session_issue,'account_ref':ref,'credential':cred,'effect':'credential'}])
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
    # Отдельный fixture lifetime: нагрузочный тест не должен расходовать
    # IP quota сценариев durable write ниже (общий профиль 10 requests/1s).
    # Warmup получает валидный sample до запуска трёх конкурентных workers.
    p=start(sock,config,fake=True,root=root)
    try:
        warm=json.dumps({'request_id':'warm-stress','operation':read_op,
            'account_ref':'a','params':{'clientId':'warm-stress'}})
        warmed=req(sock,'POST','/v1/call',warm)[1]
        check(warmed.get('status')=='OK',f'stress clock warmup: {summary(warmed)}')
        # Three ordinary workers are held in real async private transport.
        # Fourth worker remains available for local admin recovery. Requests
        # waiting in fair admission retain deadlines and resource leases.
        hold=directory/'hold-private';hold.touch()
        def fair_read(cid,auth=OWNER,timeout_ms=15000):
            body=json.dumps({'request_id':cid,'operation':read_op,'account_ref':'a','timeout_ms':timeout_ms,'params':{'clientId':cid}})
            return req(sock,'POST','/v1/call',body,{'Authorization':'Bearer '+auth},timeout=20)[1]
        with ThreadPoolExecutor(max_workers=6) as pool:
            jobs=[]
            try:
                for i in range(3):jobs.append(pool.submit(fair_read,f'fair-active-{i}'))
                until=time.monotonic()+8
                while time.monotonic()<until and not all((directory/f'started-fair-active-{i}').exists() for i in range(3)):time.sleep(.02)
                check(all((directory/f'started-fair-active-{i}').exists() for i in range(3)),'three ordinary transport slots active')
                jobs.append(pool.submit(fair_read,'fair-owner-queued'))
                jobs.append(pool.submit(fair_read,'fair-limited-queued',token))
                expired=pool.submit(fair_read,'fair-expired',OWNER,250)
                result=expired.result(timeout=5)
                check(result['status']=='TIMEOUT' and result['delivery']=='NOT_SENT','queued timeout without dispatch')
                check(not (directory/'started-fair-expired').exists(),'expired request never reaches transport')
                listing=run_cli(sock,'recovery',input_text=json.dumps({'after':'','limit':100}))
                check(listing['status']=='OK' and hold.exists(),'reserved admin worker available under saturation')
                check(not any((directory/name).exists() for name in ('started-fair-owner-queued','started-fair-limited-queued')),'ordinary workers cannot consume control reserve')
            finally:hold.unlink(missing_ok=True)
            for future in jobs:check(future.result(timeout=15)['status']=='OK','fair queued call completes')
    finally:stop(p,sock)

    disabled=directory/'clock-disabled'
    disabled.touch()
    p=start(sock,config,fake=True,root=root)
    try:
        cold=command('cold');check(cold['status']=='UNAVAILABLE',f'no wall-clock fallback: {cold}')
        disabled.unlink()
        # Первый write сам синхронизирует время через общий public engine.
        first=command('one');check(field(first,'command_state')=='CONFIRMED' and json.loads(first['raw_json'])['key']=='A','durable signed write')
        read=json.dumps({'request_id':'retry-read','operation':read_op,'account_ref':'a','params':{'clientId':'retry'}})
        retry=req(sock,'POST','/v1/call',read,{'Authorization':'Bearer '+OWNER})[1]
        check(retry['status']=='OK' and field(retry,'attempts')==2,f'safe private retry: {retry}')
        duplicate=command('one');check(field(duplicate,'command_state')=='CONFIRMED' and field(duplicate,'attempts')==0,'no duplicate send')
        check(command('one',amount='0.00000000000000000002')['status']=='COMMAND_CONFLICT','different canonical bytes rejected')
        check(command('deny',account='b',auth=token)['status']=='ACCESS_DENIED','other subaccount denied')
        check(field(command('two',mode='not-sent',auth=token),'command_state')=='NOT_SENT','durable not sent')
        check(field(command('three',mode='unknown',auth=token),'command_state')=='UNKNOWN_OUTCOME','ambiguous result')
        check(field(command('three',mode='unknown',auth=token),'attempts')==0,'ambiguous write never replayed')
        # New credential generation, same account quota. No fallback to master.
        policy['credentials'][0]['file']=key('key-a-v2','fixture-key-D');policy['credentials'][0]['generation']=2
        write_policy(config,policy);check(run_cli(sock,'reload')['status']=='OK','credential rotation')
        check(field(command('one'),'command_state')=='CONFIRMED','dedup stable across rotation')
        check(command('four')['status']=='RATE_LIMITED','account quota shared across two keys and rotation')
        other=command('other',account='b');check(field(other,'command_state')=='CONFIRMED' and json.loads(other['raw_json'])['key']=='C','subaccount isolation')
    finally: stop(p,sock)
    p=start(sock,config,fake=True,root=root)
    try:
        # Duplicates are resolved before clock/quota, including after restart.
        check(field(command('one'),'attempts')==0 and field(command('one'),'command_state')=='CONFIRMED','confirmed after restart')
        check(field(command('two',mode='not-sent',auth=token),'command_state')=='NOT_SENT','NOT_SENT after restart')
        check(field(command('three',mode='unknown',auth=token),'command_state')=='UNKNOWN_OUTCOME','unknown after restart')
        listing=run_cli(sock,'recovery',input_text=json.dumps({'after':'','limit':100}))
        check(listing['status']=='OK' and len(listing['commands'])==1,f'recovery list: {listing}')
        item=listing['commands'][0];check(item['reference']=='three' and item['principal']=='limited','stored recovery binding')
        check(req(sock,'POST','/v1/admin/recovery',json.dumps({'after':'','limit':100}),{'Authorization':'Bearer '+token})[0]==403,'non-admin recovery denied')
        check(req(sock,'POST','/v1/admin/reconcile',json.dumps({'id':item['id'],'outcome':'CONFIRMED'}))[0]==400,'no caller-supplied evidence')
        for bad_match in ('', None, 123):
            st_r, body_r = req(sock,'POST','/v1/admin/reload',json.dumps({'if_match':bad_match}))
            check(st_r==400 and body_r.get('status')=='INVALID_REQUEST',f'malformed reload if_match {bad_match!r}: {st_r} {body_r}')
            st_c, body_c = req(sock,'POST','/v1/admin/reconcile',json.dumps({'id':item['id'],'if_match':bad_match}))
            check(st_c==400 and body_c.get('status')=='INVALID_REQUEST',f'malformed reconcile if_match {bad_match!r}: {st_c} {body_c}')
        st=run_cli(sock,'status')
        snap=run_cli(sock,'snapshot')
        check('degraded' in st and 'degraded' in snap and st['degraded']==snap['degraded'],
              f'consistent degraded field: {st.get("degraded")} vs {snap.get("degraded")}')
        reconcile_input=json.dumps({'id':item['id'],'if_match':snap['if_match']})
        rec=run_cli(sock,'reconcile-checked',input_text=reconcile_input)
        check(req(sock,'POST','/v1/admin/reconcile',reconcile_input)[0]==409,'reconcile replay')
        check(rec.get('command_state')=='CONFIRMED',f'read-only reconcile: {rec}')
        reconciled=command('three',mode='unknown',auth=token);check(field(reconciled,'command_state')=='CONFIRMED' and field(reconciled,'attempts')==0,'reconciled duplicate never sent')
        rotated=command('new-key');check(field(rotated,'command_state')=='CONFIRMED' and json.loads(rotated['raw_json'])['key']=='D','new generation used')
        policy['principals'][0]['grants']=[g for g in policy['principals'][0]['grants'] if g.get('account_ref')!='a']
        write_policy(config,policy);check(run_cli(sock,'reload')['status']=='OK','private revoke')
        check(command('new-key')['status']=='ACCESS_DENIED','revoked principal gets no old private result')
    finally: stop(p,sock)
    # New session after existing REST revoke tests. Owner retains b, limited retains a.
    p=start(sock,config,fake=True,root=root)
    try:
        check(ws_command('ws-deny',account='a')['status']=='ACCESS_DENIED','RPC revoked account')
        first=ws_command('ws-ok',account='b');check(field(first,'command_state')=='CONFIRMED' and json.loads(first['raw_json'])['key']=='C','authenticated durable WS RPC')
        check('upstream_http_status' not in first,'WS RPC has no HTTP response status')
        check(field(ws_command('ws-ok',account='b'),'attempts')==0,'WS duplicate not sent')
        check(ws_command('ws-ok',account='b',mode='reject')['status']=='COMMAND_CONFLICT','WS conflicting command')
        rejected=ws_command('ws-reject',account='b',mode='reject');check(field(rejected,'command_state')=='REJECTED','WS rejection evidence')
        lost=ws_command('ws-recover',account='b',mode='unknown');check(field(lost,'command_state')=='UNKNOWN_OUTCOME','WS ambiguous result')
        check(run_cli(sock,'diagnostics')['unknown_outcome_replies']>=1,'ambiguous write diagnostics')
        check(field(ws_command('ws-recover',account='b',mode='unknown'),'attempts')==0,'ambiguous WS not replayed')
        # A lifecycle-only contract cannot be invoked by external IPC,
        # even by a principal holding the exact lifecycle credential grant.
        direct=json.dumps({'request_id':'direct-issue','operation':session_issue,'account_ref':'b','command_id':'direct-issue','params':{'clientId':'direct-issue'}})
        check(req(sock,'POST','/v1/call',direct)[1]['status']=='UNSUPPORTED_OPERATION','internal lifecycle call denied')
        native=subprocess.run([NATIVE,str(sock),str(owner_file),'b','C'],capture_output=True,text=True,timeout=40)
        check(native.returncode==0,'native Unix SDK: '+native.stderr)
        with ws_connect(sock,'Bearer '+OWNER) as a, ws_connect(sock,'Bearer '+token) as b:
            check(ws_sub(a,'b')==b'\x00\xffC','binary upstream bytes account b')
            check(ws_sub(b,'a')==b'\x00\xffB','private key isolation')
            # Expiring upgrade grant must renew via a new physical session;
            # logical IPC subscription survives and old epoch bytes are lost.
            def renewed(conn,key_byte):
                first_epoch=None;deadline=time.monotonic()+12
                while time.monotonic()<deadline:
                    frame=ws_read(conn)
                    if frame['type']=='data':
                        check(frame['payload']==b'\x00\xff'+key_byte,'renewal isolates account bytes')
                        if first_epoch is None:first_epoch=frame['epoch']
                        elif frame['epoch']>first_epoch:return
                raise RuntimeError('upgrade renewal missing')
            before_clock=run_cli(sock,'status')['http_dispatches']
            renewed(a,b'C')
            check(run_cli(sock,'status')['http_dispatches']>before_clock,'expired per-message signing time refreshed')
            # Rotate one credential without exposing payload from other account.
            policy['credentials'][2]['file']=key('key-c-v2','fixture-key-D');policy['credentials'][2]['generation']=2
            write_policy(config,policy);check(run_cli(sock,'reload')['status']=='OK','WS credential rotation')
            with ws_connect(sock,'Bearer '+OWNER) as fresh:
                check(ws_sub(fresh,'b')==b'\x00\xffD','rotated WS login')
            def revoked_private(frame):
                check(frame.get('type') in ('data','status'),'unexpected rotated consumer frame')
                if frame['type']=='data':check(frame['payload']==b'\x00\xffC','old credential backlog isolation')
            expect_close(a,revoked_private)
            # Drain through a correlation barrier, then require fresh data.
            # A pre-reload buffered packet alone cannot prove survival.
            ws_send(b,{'type':'ping','request_id':'after-rotation'})
            deadline=time.monotonic()+8
            barrier=False
            for _ in range(4096):
                b.settimeout(max(.001,deadline-time.monotonic()))
                frame=ws_read(b)
                if frame.get('type')=='pong':
                    check(frame.get('request_id')=='after-rotation','rotation barrier correlation');barrier=True
                elif frame['type']=='data':
                    check(frame['payload']==b'\x00\xffB','unaffected private session')
                    if barrier:break
                else:check(frame['type']=='status','unexpected unaffected stream frame')
                check(time.monotonic()<deadline,'rotation barrier deadline')
            else:raise RuntimeError('unaffected stream missing')
    finally:stop(p,sock)
    policy['remote']={'address':'127.0.0.1','port':port,'host':f'127.0.0.1:{port}','certificate':str(server_cert),'key':str(server_key),'ca':str(ca)}
    policy['principals'].append({'id':'remote-good','certificate_sha256':fingerprint,'grants':[
        {'operation':ws_stream,'account_ref':'b','credential':'key-c','effect':'read'},
        {'operation':session_op,'account_ref':'b','credential':'key-c','effect':'read'},
        {'operation':session_issue,'account_ref':'b','credential':'key-c','effect':'credential'},
        {'operation':read_op,'account_ref':'b','credential':'key-c','effect':'read'}]})
    write_policy(config,policy)
    p=start(sock,config,fake=True,root=root)
    try:
        native=subprocess.run([NATIVE,f'https://127.0.0.1:{port}',str(ca),str(good_cert),str(good_key),'b','D'],capture_output=True,text=True,timeout=40)
        check(native.returncode==0,'native WSS mTLS SDK: '+native.stderr)
        check(field(ws_command('ws-ok',account='b'),'attempts')==0,'WS dedup after restart')
        listing=run_cli(sock,'recovery',input_text=json.dumps({'after':'','limit':100}))
        item=next(x for x in listing['commands'] if x['reference']=='ws-recover')
        result=run_cli(sock,'reconcile',input_text=json.dumps({'id':item['id']}))
        check(result.get('command_state')=='CONFIRMED','WS independent REST read reconciliation')
        check(field(ws_command('ws-recover',account='b',mode='unknown'),'attempts')==0,'reconciled WS no replay')
    finally:stop(p,sock)
    # New physical signed-login session with explicit NACK and absent ACK.
    # Journal may record a durable NOT_SENT, never CONFIRMED or UNKNOWN
    # when the actual business command could not have reached transport.
    policy['remote']=None;policy['principals'].pop();write_policy(config,policy)
    for marker in ('login-nack','login-drop'):
        (directory/marker).touch();p=start(sock,config,fake=True,root=root)
        try:
            body=json.dumps({'request_id':marker,'operation':ws_op,'account_ref':'b','command_id':marker,
                'timeout_ms':3000,'params':{'clientId':marker,'mode':'ok'}})
            result=req(sock,'POST','/v1/call',body)[1]
            # HTTP timeout may win the reply race. Durable dedup result after
            # drain must still be NOT_SENT; reissue the exact command ID.
            until=time.monotonic()+5
            while True:
                again=ws_command(marker,account='b')
                if again.get('command_state')=='NOT_SENT' or time.monotonic()>=until:break
                time.sleep(.05)
            check(again.get('command_state')=='NOT_SENT',f'no write before authenticated ACK: {result}, {again}')
            check(again.get('attempts')==0,'no automatic replay after login failure')
        finally:stop(p,sock);(directory/marker).unlink()
    # Lost response of an actual credential lifecycle side effect: durable
    # UNKNOWN_OUTCOME survives, no read-grant or Upgrade follows it.
    (directory/'session-drop').touch();p=start(sock,config,fake=True,root=root)
    try:
        with ws_connect(sock,'Bearer '+OWNER) as conn:
            ws_send(conn,{'type':'subscribe','request_id':'lost-session','operation':ws_stream,'account_ref':'b','params':{'topic':'binary'}})
            end=time.monotonic()+15
            while time.monotonic()<end:
                frame=ws_read(conn)
                check(frame['type'] not in ('subscribed','data'),'never upgrade after unknown issuance')
                if frame['type']=='error':break
            else:raise RuntimeError('missing credential issuance error')
        listing=run_cli(sock,'recovery',input_text=json.dumps({'after':'','limit':100}))
        unknown=[x for x in listing['commands'] if x['operation']==session_issue]
        check(len(unknown)==1 and field(unknown[0],'command_state')=='UNKNOWN_OUTCOME','one durable unknown credential issuance; no replay')
        check(run_cli(sock,'status')['ws_connects']==0,'no physical Upgrade after lost credential reply')
    finally:stop(p,sock);(directory/'session-drop').unlink()
    # Admission occurred, but provider never completes before the physical
    # connect deadline. Cancellation may leave UNKNOWN_OUTCOME in the journal.
    # The stream must terminate rather than provisioning a fresh command ID.
    (directory/'session-stall').touch();p=start(sock,config,fake=True,root=root)
    try:
        with ws_connect(sock,'Bearer '+OWNER) as conn:
            ws_send(conn,{'type':'subscribe','request_id':'stall-session','operation':ws_stream,'account_ref':'b','params':{'topic':'binary'}})
            deadline=time.monotonic()+30
            while time.monotonic()<deadline:
                conn.settimeout(max(.001,deadline-time.monotonic()))
                frame=ws_read(conn)
                check(frame['type'] not in ('subscribed','data'),'never upgrade after canceled issuance')
                if frame['type']=='error':
                    check(frame.get('request_id')=='stall-session','terminal provision correlation')
                    break
            else:raise RuntimeError('missing terminal timeout for credential issuance')
            # Worker records durable outcome independently of client timeout.
            deadline=time.monotonic()+8
            while True:
                listing=req(sock,'POST','/v1/admin/recovery',json.dumps({'after':'','limit':100}))[1]
                if listing.get('status')=='OK':
                    unknown=[x for x in listing['commands'] if x['operation']==session_issue]
                    if len(unknown)==2 and all(field(x,'command_state')=='UNKNOWN_OUTCOME' for x in unknown):break
                    check(len(unknown)<=2,'duplicate credential issuance: '+str([summary(x) for x in unknown]))
                else:
                    check(listing.get('status') in ('OVERLOADED','UNAVAILABLE'),'unexpected recovery result: '+str(summary(listing)))
                check(time.monotonic()<deadline,'credential timeout recovery did not settle')
                time.sleep(.05)
            check(run_cli(sock,'status')['ws_connects']==0,'no Upgrade after provision timeout')
            conn.settimeout(5)
            ws_send(conn,{'type':'ping','request_id':'after-stall'})
            pong=ws_read(conn)
            check(pong.get('type')=='pong' and pong.get('request_id')=='after-stall','terminal provision does not restart automatically')
    finally:stop(p,sock);(directory/'session-stall').unlink()

    # Separate protected policy directory with a real unavailable SQLite path.
    # Preserve the accepted test journal; no destructive migration or unlink.
    blocked=directory/'blocked-journal';blocked.mkdir(mode=0o700)
    (blocked/'commands.sqlite').mkdir(mode=0o700)
    denied_config=blocked/'access.json';write_policy(denied_config,policy)
    denied_sock=blocked/'gateway.sock';p=start(denied_sock,denied_config,fake=True,root=root)
    try:
        check(req(denied_sock,'GET','/v1/health')[0]==200,'health with failed journal')
        body=json.dumps({'request_id':'blocked','operation':ws_op,'account_ref':'b','command_id':'blocked',
            'params':{'clientId':'blocked','mode':'ok'}})
        result=req(denied_sock,'POST','/v1/call',body)[1]
        check(result['status'] in ('UNSUPPORTED_OPERATION','UNAVAILABLE'),'failed journal blocks WS write')
        failed_snap=run_cli(denied_sock,'--token-file',str(owner_file),'snapshot')
        check(failed_snap.get('journal')=='UNAVAILABLE' and failed_snap.get('recovery')=='UNAVAILABLE'
              and failed_snap.get('degraded') is True,'private policy with failed journal reports UNAVAILABLE/degraded')
    finally:stop(p,denied_sock)
    # Public read-only policy in a 0750 directory never opens commands.sqlite
    # and reports call_errors_by_status / recent_errors on failed calls.
    pubdir=directory/'public-only';pubdir.mkdir(mode=0o750)
    pub_run=directory/'public-run';pub_run.mkdir(mode=0o700)
    pub_cfg=pubdir/'access.json'
    write_policy(pub_cfg,{'accounts':[],'account_refs':[],'credentials':[],'principals':[
        {'id':'owner','uid':os.geteuid(),'token_sha256':hashlib.sha256(OWNER.encode()).hexdigest(),'admin':True,
         'grants':[{'operation':'bitget.uta.market.time','effect':'read'}]}],'remote':None})
    pub_sock=pub_run/'gateway.sock';p=start(pub_sock,pub_cfg,fake=True,root=root)
    try:
        pub_snap=run_cli(pub_sock,'--token-file',str(owner_file),'snapshot')
        check(pub_snap.get('journal')=='DISABLED' and pub_snap.get('recovery')=='DISABLED'
              and pub_snap.get('degraded') is False,'public policy in 0750 stays healthy')
        check(not (pubdir/'commands.sqlite').exists(),'public policy does not create commands.sqlite')
        # Force an upstream failure via short deadline or fixture call.
        err_reply=req(pub_sock,'POST','/v1/call',json.dumps({'request_id':'err-diag-1','operation':'bitget.uta.market.time','params':{},'timeout_ms':1}))[1]
        if err_reply.get('status')!='OK':
            after_err=run_cli(pub_sock,'--token-file',str(owner_file),'status')
            check(after_err.get('call_errors',0)>=1 and isinstance(after_err.get('call_errors_by_status'),dict)
                  and err_reply['status'] in after_err['call_errors_by_status']
                  and len(after_err.get('recent_errors',[]))>=1,
                  f'error diagnostics recorded: {after_err}')
    finally:stop(p,pub_sock)
print('Unix IPC / principals / mTLS / shared WS / private gate / durable dedup / rotation / quotas / shutdown OK')
