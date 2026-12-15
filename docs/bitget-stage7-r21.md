# Bitget UTA — r21 JSON public WebSocket

Base: accepted r20 `0a4b9144b41a9e3f7e6dd0f5a19102946977c3c9`, tree `aaeea493a8768249540139031c2611bbe2d0e9a5`. This is a candidate checkpoint, not Stage 7 acceptance.

## Executable scope

17 new anonymous JSON stream descriptors; 18 including existing ticker. Three SBE streams remain unchanged. Five-exchange catalog: 336 REST, 25 streams, 1 public Binance RPC, 39 profiles. No new transport, scheduler, polling loop or library dependency.

| Topics | Stream semantics | Input |
|---|---|---|
| books, books50, rpi-books | snapshot + delta | symbol, instrument_type |
| books1, books5, rpi-books1, rpi-books5, rpi-books50 | repeated snapshots | symbol, instrument_type |
| publicTrade | events | symbol, instrument_type |
| kline | events (snapshot/update compatibility) | symbol, instrument_type, interval |
| funding-rate, open-interest-limit, position-tier | raw snapshot/update messages | symbol, futures instrument_type |
| instruments | category-wide raw messages | instrument_type |
| liquidation | category-wide events | futures instrument_type |
| margin-coins, margin-loan | raw snapshot/update messages | coin |

`instrument_type` defaults to spot for symbol-scoped non-futures-only channels. Futures-only and category-wide require explicit type; margin channels encode `instType=uta`. `publicTrade` uses local ID `bitget.uta.ws.public-trade`. Kline interval is part of the upstream subscription identity. Liquidation uses category scope only: source subscribe example has a symbol, but ACK and push omit it; no invented per-symbol routing. Clients filter event symbols locally. Event messages are raw, not materialized state. Quiet channels may be stale; ACK alone never implies LIVE.

Depth validation preserves exact unsigned 64-bit sequence values and decimal strings, checks levels and side shape, requires a snapshot before forwarding deltas. First update may overlap the snapshot sequence per official Depth Channel rules; subsequent update requires exact predecessor. Gap clears queues and requests a fresh snapshot through the existing unsubscribe/subscribe path; late subscribers also require fresh baseline. RPI and regular book subscriptions have independent sequence state. No synthetic orderbook or historical replay. Ordinary public ticker remains snapshot-only. New channels share the existing physical public JSON session, IP and connection quotas and bounded fanout queues. All 17 routes are statically trusted and gated by existing ACL; no auto activation.

Sources: retained official protocol corpus `exchanges/bitget/research/contracts/protocols.json`, explicit evidence ledger `ws-r21-review.json` records exact source digest per channel. Depth, RPI, Kline, public trades and funding documentation reviewed against official pages. All 17 new channels are DOCUMENTED; real endpoint behavior requires target probes. Live probe expands to 15 streams across exchanges (adds books/books1/books5/books50/publicTrade/kline/funding-rate). Quiet and entitlement-sensitive streams not made mandatory for this checkpoint. No authenticated operations dispatched.

REST remains 322/338, with all 322 previous review records unchanged. `/api/v3/account/switch` explicitly excluded from UTA-only dispatch (source hash in `rest-scope-exclusions.json`); still counted in original source baseline, not fabricated as implemented. Remaining 15 in-scope REST routes: credential management, P2P, tax, agent; P2P provider permission is not guessed, credential output/input security remains unresolved. Reality gated public WS, private WS, trading RPC and MCP/OAuth remain open. No stage 7 closure. QXSLib and SPEC unchanged. Target acceptance includes 49 tests per Debug/Release/ASan and 7 TSan (154 total), 64 HTTP, 15 WS, 1 RPC, 19 raw diagnostics.
