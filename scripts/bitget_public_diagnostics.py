#!/usr/bin/env python3
"""Ограниченный сбор RAW для известных публичных противоречий Bitget.
Не читает credentials/config, не подписывает запросы, не меняет схемы.
Выход — evidence, а не approval. Только фиксированные GET на api.bitget.com.
"""
from pathlib import Path
import argparse
import datetime
import hashlib
import json
import ssl
import urllib.error
import urllib.request
import time

MAX_BYTES = 2 * 1024 * 1024
ORIGIN = 'https://api.bitget.com'
CASES = (
    ('coins-btc','/api/v3/market/coins?coin=BTC','coins-success.json'),
    ('coins-usdt','/api/v3/market/coins?coin=USDT','coins-success.json'),
    ('dividends-paid','/api/v3/market/cash-dividend-records?symbol=AAPLUSDT&type=paid&cursor=1&limit=2','cash-dividend-records-success.json'),
    ('dividends-pending','/api/v3/market/cash-dividend-records?symbol=AAPLUSDT&type=pending&cursor=1&limit=2','cash-dividend-records-success.json'),
    ('collateral','/api/v3/account/custom-collateral-coins','custom-collateral-coins-success.json'),
    ('account-long-short-1d','/api/v3/market/futures-account-long-short?symbol=BTCUSDT&period=1d','futures-account-long-short-success.json'),
    ('position-long-short-1d','/api/v3/market/futures-position-long-short?symbol=BTCUSDT&period=1d','futures-position-long-short-success.json'),
    ('reality-company-overview', '/api/v3/reality/market/company-overview?code=MU', 'reality-company-overview-success.json'),
    ('reality-dividends', '/api/v3/reality/market/dividends?code=MU&limit=2', 'reality-dividends-success.json'),
    ('reality-earnings-forecast', '/api/v3/reality/market/earnings-forecast?code=MU', 'reality-earnings-forecast-success.json'),
    ('reality-executive-shareholdings', '/api/v3/reality/market/executive-shareholdings?code=MU&limit=2', 'reality-executive-shareholdings-success.json'),
    ('reality-inner-trades', '/api/v3/reality/market/inner-trades?code=MU&limit=2', 'reality-inner-trades-success.json'),
    ('reality-share-capital-change', '/api/v3/reality/market/share-capital-change?code=MU', 'reality-share-capital-change-success.json'),
    ('reality-sharehold-detail', '/api/v3/reality/market/sharehold-detail?code=MU&limit=2', 'reality-sharehold-detail-success.json'),
    ('reality-suspension-resumption-info', '/api/v3/reality/market/suspension-resumption-info?code=MU', 'reality-suspension-resumption-info-success.json'),
    ('reality-valuation-indicators', '/api/v3/reality/market/valuation-indicators?code=MU', 'reality-valuation-indicators-success.json'),
    ('reality-calendar', '/api/v3/reality/market/calendar', 'reality-calendar-success.json'),
    ('reality-states', '/api/v3/reality/market/states', 'reality-states-success.json'),
    ('reality-stock-info', '/api/v3/reality/market/stock-info?symbol=RAAPLUSDT', 'reality-stock-info-success.json'),
)
# Это отрицательные upstream-наблюдения, а НЕ успешно выполненные API.
# Изменение кода/статуса или внезапный success требует нового review.
EXPECTED_REJECTIONS = {
    'collateral': (400, '40006', 'Invalid ACCESS_KEY'),
    'account-long-short-1d': (400, '40034', 'Parameter 1d does not exist'),
    'position-long-short-1d': (400, '40034', 'Parameter 1d does not exist'),
}
class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self,req,fp,code,msg,headers,newurl):
        return None

def pointer(parts):
    return ''.join('/'+str(p).replace('~','~0').replace('/','~1') for p in parts)

def unique(pairs):
    out={}
    for key,value in pairs:
        if key in out:raise ValueError('duplicate key')
        out[key]=value
    return out

def invalid_number(_):raise ValueError('non-finite JSON')

def main():
    from decimal import Decimal
    from jsonschema import Draft202012Validator
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output',type=Path,required=True)
    args=p.parse_args();output=args.output.resolve();output.mkdir(parents=True,exist_ok=False)
    schemas=Path(__file__).resolve().parents[1]/'exchanges/bitget/schemas'
    # Без proxy из окружения и без cookies/redirects. TLS верифицируется.
    opener=urllib.request.build_opener(urllib.request.ProxyHandler({}),NoRedirect(),urllib.request.HTTPSHandler(context=ssl.create_default_context()))
    results=[]
    for name,target,schema in CASES:
        row={'case':name,'target':target,'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'verified':False}
        try:
            request=urllib.request.Request(ORIGIN+target,method='GET',headers={'Accept':'application/json','User-Agent':'QXSGateway-public-contract-diagnostic/1'})
            try:response=opener.open(request,timeout=12)
            except urllib.error.HTTPError as error:response=error
            with response:
                row['http_status']=response.status
                body=response.read(MAX_BYTES+1)
            if len(body)>MAX_BYTES:raise ValueError('response exceeds bound')
            (output/(name+'.raw')).write_bytes(body)
            row['sha256']=hashlib.sha256(body).hexdigest();row['bytes']=len(body)
            value=json.loads(body,parse_float=Decimal,object_pairs_hook=unique,parse_constant=invalid_number)
            if isinstance(value,dict):row['exchange_code']=value.get('code');row['exchange_message']=str(value.get('msg',''))[:512]
            if row.get('exchange_code')=='00000':
                validator=Draft202012Validator(json.loads((schemas/schema).read_text()))
                # No values copied into diagnostics; the separate RAW is authoritative.
                row['schema_issues']=[{'instance':pointer(e.absolute_path),'schema':pointer(e.absolute_schema_path),'keyword':str(e.validator)} for e in validator.iter_errors(value)][:200]
                row['verified']=response.status==200 and not row['schema_issues']
        except (OSError,ValueError,TypeError) as error:row['error']=type(error).__name__
        expected=EXPECTED_REJECTIONS.get(name)
        row['expected_rejection']=expected is not None
        row['matches_expected']=('error' not in row and 'sha256' in row and (
            (row.get('http_status'),row.get('exchange_code'),row.get('exchange_message'))==expected
            if expected else row['verified']))
        results.append(row);print(json.dumps(row,ensure_ascii=False),flush=True);time.sleep(0.25)
    (output/'report.json').write_text(json.dumps({'kind':'PUBLIC_EVIDENCE_CHECK_NOT_STAGE_ACCEPTANCE','results':results},ensure_ascii=False,indent=2)+'\n')
    return 0 if len(results)==19 and all(row['matches_expected'] for row in results) else 1
if __name__=='__main__':raise SystemExit(main())
