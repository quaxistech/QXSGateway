"""Expectations from the independent reviewed REST ledger, not the runtime JSON."""
import json
from collections import Counter
from pathlib import Path
CORPUS=Path(__file__).resolve().parents[2]/'exchanges/bitget/research/contracts'
REVIEW=json.loads((CORPUS/'rest-execution-review.json').read_text())
R26_SOURCE_UPDATES={
    ('account','assetsBalanceGetAccountAssets'),
    ('account','depositWithdrawalGetWithdrawalRecords'),
    ('account','marginBorrowSetRepayMode'),
    ('account','subAccountsCreateSubAccount'),
    ('trading','utaTradeOrderGetOrderDetails'),
    ('trading','utaTradeOrderGetOrderHistory'),
    ('trading','utaTradeOrderGetOrderPending'),
    ('trading','utaTradeOrderPlaceOrder'),
}
SOURCE_BEFORE_R26={
    (r['group'],r['id']):r['current_sha256']
    for r in json.loads((CORPUS/'rest-review-20261213.json').read_text())['records']
    if (r['group'],r['id']) in R26_SOURCE_UPDATES
}
ROWS={row['id']:row for row in REVIEW['records']}
REVISION=REVIEW['revision']
COUNT=len(ROWS)
DEMO={id for id in ROWS if id.startswith("bitget.uta.demo.")}
UNIQUE=COUNT-len(DEMO)
DEMO_WRITES={id for id in DEMO if ROWS[id]["hook"] in ("writes","external_write")}
BASELINE=REVIEW['source_baseline_unique']
STATUS=Counter(row['status'] for row in ROWS.values())
HOOKS=Counter(row['hook'] for row in ROWS.values())
METHOD_EFFECT=Counter()
for hook,(method,effect) in {'public_read':('GET','read'),'blocked':('GET','read'),'reads':('GET','read'),'post_reads':('POST','read'),'writes':('POST','write'),'transfers':('POST','transfer'),'settings':('POST','admin'),'external_write':('POST','write'),'external_admin':('POST','admin'),'external_transfer':('POST','transfer'),'external_get_admin':('GET','admin'),'external_withdraw':('POST','withdraw'),'external_credential':('POST','credential'),'external_get_credential':('GET','credential'),'external_query_write':('POST','write'),'external_query_withdraw':('POST','withdraw')}.items():
    if HOOKS[hook]:METHOD_EFFECT[method,effect]+=HOOKS[hook]
EFFECT=Counter()
for (_,effect),count in METHOD_EFFECT.items():EFFECT[effect]+=count
AUTH={'none':HOOKS['public_read']+HOOKS['blocked'],'bitget-rest-v1':COUNT-HOOKS['public_read']-HOOKS['blocked']}

EXTERNAL_WRITES={id for id,row in ROWS.items() if row["hook"] in ("external_write","external_query_write")}
EXTERNAL_ADMINS={id for id,row in ROWS.items() if row["hook"] in ("external_admin","external_get_admin")}

EXTERNAL_TRANSFERS={id for id,row in ROWS.items() if row["hook"]=="external_transfer"}
