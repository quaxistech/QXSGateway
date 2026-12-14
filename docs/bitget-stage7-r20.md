# Bitget UTA — r20 (candidate, 2026-12-15)

Base `b8bdf961dcd9e268b741e856a5e429399f62edf4`, tree `5186b3a57605fa71428577e8d94e680a58d827bf`. Accepted r19-fix1: 145 offline, 64 HTTP, 8 WS, 1 RPC, 19 RAW diagnostics (16 success, 3 expected rejects). QXSLib unchanged. SPEC unchanged.

## Reviewed routes

| Method / path | Effect | Permission | Scope | Source and local wire decision |
|---|---|---|---|---|
| `POST /api/v3/account/sub-master-transfer` | `transfer` | `uta_mgt_write` | `sub_to_master` | [Source](https://www.bitget.com/docs/catalog/account/deposit-withdrawal); Sub key only; explicit pair from registered sub to registered parent; stable clientOid. |
| `POST /api/v3/account/move-positions` | `transfer` | `uta_trade_master_write` | `directed_pair` | [Source](https://www.bitget.com/docs/catalog/trading/position-management); Master-only whitelist; cross margin, USDT/USDC; provider enforces MMR/funding conditions. Conservative quotas count all dispatches. |
| `POST /api/v3/earn/cashplus/subscribe` | `write` | `uta_mgt_write` | `self` | [Source](https://www.bitget.com/docs/catalog/earn/cashplus); Exact decimal IPC string converted to JSON numeric token; stable idempotentNo; no binary floating point. |
| `POST /api/v3/trade/place-reality-order` | `write` | `uta_trade_write` | `self` | [Source](https://www.bitget.com/docs/catalog/reality/trading); Trading alias documents JSON body; Reality catalog exposes query parameters. Use JSON; conservative 5/s plus shared crypto quota; provider entitlement not assumed. |
| `POST /api/v3/trade/cancel-reality-order` | `write` | `uta_trade_write` | `self` | [Source](https://www.bitget.com/docs/catalog/reality/trading); Trading alias documents JSON body. Local selector is exclusive; ACK not terminal. |
| `POST /api/v3/trade/place-strategy-order` | `write` | `uta_trade_write` | `self` | [Source](https://www.bitget.com/docs/catalog/trading/strategy-trading); Six variants; matrix and conditional validation. Four TWAP fields use exact numeric tokens. Stable clientOid; ACK not terminal. |
| `POST /api/v3/broker/create-sub` | `admin` | `uta_mgt_master_write` | `self` | [Source](https://www.bitget.com/docs/catalog/broker/broker); ND Broker eligibility provider-enforced; local master management RW required. No credentials returned. |
| `POST /api/v3/broker/modify-sub` | `admin` | `uta_mgt_master_write` | `child` | [Source](https://www.bitget.com/docs/catalog/broker/broker); ND Broker; single documented permission token; no invented multi-value encoding. |
| `POST /api/v3/broker/modify-subaccount-email` | `admin` | `uta_mgt_master_write` | `child` | [Source](https://www.bitget.com/docs/catalog/broker/broker); Local explicit master and child UID; provider entitlement remains provider-controlled. |
| `POST /api/v3/broker/sub-deposit-address` | `admin` | `uta_mgt_master_write` | `child` | [Source](https://www.bitget.com/docs/catalog/broker/broker); Potential address creation; journalled admin, no read retry. |
| `POST /api/v3/ins-loan/bind-uid` | `admin` | `uta_mgt` | `risk_pair` | [Source](https://www.bitget.com/docs/catalog/institutional-loan); Provider UTA mgt read permission; local admin grant and directed registered pair; lending entitlement provider-enforced. |
| `GET /api/v3/account/deposit-address` | `admin` | `uta_mgt` | `self` | [Source](https://www.bitget.com/docs/catalog/account/deposit-withdrawal); May generate an address or Lightning invoice; explicit admin scope and command ID even though GET, no caching or retry. |
| `GET /api/v3/account/sub-deposit-address` | `admin` | `uta_mgt_master` | `child` | [Source](https://www.bitget.com/docs/catalog/account/deposit-withdrawal); Master identity and explicit child UID, provider UTA management read permission. |
| `POST /api/v3/account/cancel-withdrawal` | `withdraw` | `withdraw_write` | `self` | [Source](https://www.bitget.com/docs/catalog/account/deposit-withdrawal); Withdrawal effect required; one selector. ACK does not prove cancellation completed. |
| `POST /api/v3/account/withdrawal` | `withdraw` | `withdraw_write` | `withdraw_destination` | [Source](https://www.bitget.com/docs/catalog/account/deposit-withdrawal); Local destination allowlist exact coin/type/chain/recipient/tag; provider wallet/whitelist, travel rule, invoice rules remain enforced upstream. Stable clientOid. |
| `POST /api/v3/broker/sub-withdrawal` | `withdraw` | `withdraw_master_write` | `withdraw_child_destination` | [Source](https://www.bitget.com/docs/catalog/broker/broker); ND Broker master and withdraw permission enforced locally; exact child/destination grant, explicit chain for on-chain. No live calls. |

## Security and semantics

- All financial mutations use existing PrivateExecutor, account proof, ACL, shared rate limiter, durable intent and external reconciliation. ACK is not final execution proof. No replay after ambiguous dispatch. Compatible prior revision set restricted to unchanged reviewed contracts.
- `transfer_pairs`: directed registered UIDs in the same master group, same environment and UTA profile. `sub-master-transfer` only from bound child to its registered parent. `move-positions` uses master key, both UIDs explicitly granted, cross-margin USDT/USDC and at most ten entries; local conservative 1/30s and 100/24h quotas count dispatch attempts.
- `target_uids`: exact registered children for master-scoped broker and sub-deposit-address operations. Institutional bind requires explicit risk-unit/target pair. Provider entitlements remain upstream requirements.
- `withdrawal_destinations`: exact destination tuples, not wildcard. Required for withdrawal creation; cancellation separately uses withdraw effect and explicit operation grant. Example synthetic grant field:

```json
[{"coin":"USDT","method":"on_chain","chain":"ERC20","address":"synthetic-address","tag":""}]
```

For broker withdrawal include exact `sub_uid` of registered child. Internal transfer uses `method: internal_transfer`, `inner_type: uid` (or email/mobile for ordinary withdrawal), exact `address`, and `area_code` for mobile. On-chain chain must be explicit, including invoice-specific authorization for Lightning. Provider whitelist, travel rules and balance checks still apply. No real destination, payment or secret is included in tests.
- Both deposit-address GETs can generate address/invoice. Explicit reviewed GET-admin exception, no cache/retry, durable command. Requires admin grant plus exact provider management claim; not ordinary public/read access.
- Six strategy variants (`tpsl`, `trigger`, `oco`, `trailing_stop`, `iceberg`, `twap`) registered. Cash+ and TWAP exact decimal IPC strings rendered as JSON numbers without binary floating-point conversion. Reality uses official JSON body example and conservative shared place/cancel quotas. Broker modify-sub supports documented single permission token; no invented multi-value encoding. All new private operations remain DOCUMENTED pending authenticated evidence.

## Scope still open

322/338 source-baseline REST paths registered (95.27%). 52 historical public LIVE_VERIFIED, 270 DOCUMENTED. Remaining 16 source-baseline paths:

| Method | Path | Boundary |
|---|---|---|
| GET | `/api/v3/broker/query-sub-apikey` | Credential output and exact child/key ACL |
| GET | `/api/v3/tax/records` | Dedicated tax-key proof |
| POST | `/api/v3/account/switch` | Classic-mode switch; outside UTA-only execution scope, needs explicit disposition |
| POST | `/api/v3/broker/create-sub-apikey` | Protected secret input/output and exact credential ACL |
| POST | `/api/v3/broker/delete-sub-apikey` | Exact credential ACL |
| POST | `/api/v3/broker/modify-sub-apikey` | Protected secret input and exact credential ACL |
| POST | `/api/v3/p2p/ad-create` | P2P-specific provider permission proof |
| POST | `/api/v3/p2p/ad-operate` | P2P-specific provider permission proof |
| POST | `/api/v3/p2p/ad-update` | P2P-specific provider permission proof |
| POST | `/api/v3/p2p/order-pay` | P2P-specific provider permission and payment evidence |
| POST | `/api/v3/p2p/order-release` | P2P-specific provider permission and verified payment, provider IP whitelist |
| POST | `/api/v3/user/create-custody-sub-api` | Protected credential lifecycle |
| POST | `/api/v3/user/create-sub-api` | Protected credential lifecycle |
| POST | `/api/v3/user/delete-sub-api` | Exact credential ACL |
| POST | `/api/v3/user/sub-account/agent-create` | Specialized agent-account contract and entitlement |
| POST | `/api/v3/user/update-sub-api` | Protected credential lifecycle |

No source path is promoted simply by parsing documentation. Full WS JSON/RPC, MCP/OAuth, final status/evidence and production acceptance are still open.

## Acceptance

Native harness GCC 14.2 / Boost 1.83 with actual QXSLib sources; 12 native suites, 19 Python scripts and strict syntax-only Service/Private WS. See delivery logs. Full daemon and target sanitizer matrix not run in this environment. Target 47 Debug + 47 Release + 47 ASan/UBSan + 7 TSan = 148; public probes 64 HTTP, 8 WS, 1 RPC, RAW 16 successful + 3 expected rejects. No real financial operations or secrets. Stage 7 remains OPEN.
