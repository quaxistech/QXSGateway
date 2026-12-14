# Этап 7: кандидат r18 — CFD, Copy Trading и Crypto Loans

База r17: `703cae42ab8e93c5ea27c13e3dbfda25f2449afc`, дерево `dcc1a3ee358cbdcca10218e4639b59dc7cb30642`. QXSLib v0.2.0 без изменений: `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`, дерево `bdd8bbab69a249e4dedadd0c002104699ca2dc2f`. Журнал приёмки владельца подтвердил 136 offline, 64 live HTTP, 8 live WS, 1 live RPC, 16 успешных RAW и 3 ожидаемых отклонения; принят commit r17. SBE Depth50/BBO/Trade используют одну сессию. Это checkpoint, не приёмка этапа 7.

## Контракты и проверенные источники

В текущем каталоге теперь 280 из 338 unique REST baseline (58 отсутствуют: 54 POST, 4 GET). Добавлено 20 POST, закрывающих наличие дескрипторов для групп `cfd-account`, `cfd-trade`, `copy-trading`, `crypto-loans` (включая ранее реализованные GET). Реальная private live verification и полная семантическая приёмка этих групп не выполнены. Все новые операции имеют статус DOCUMENTED. 260 предыдущих reviewed records, descriptors и схемы сохранены без семантических изменений; существующие 52 public LIVE_VERIFIED не изменены.

Официальная документация, сверенная 14.12.2026 UTC: [CFD Trade](https://www.bitget.com/docs/catalog/cfd-trade/cfd-trade), [CFD Account](https://www.bitget.com/docs/catalog/cfd-account/cfd-account), [Crypto Loans](https://www.bitget.com/docs/catalog/crypto-loans/crypto-loans), [Futures Trader](https://www.bitget.com/docs/catalog/copy-trading/public-private), [Account Info](https://www.bitget.com/docs/catalog/account/account-settings), [Change Log](https://www.bitget.com/legacy-docs/uta/changelog). Для follower API использованы сохраненный структурированный corpus и официальные UTA wire examples: [Create Copy](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Create-Copy), [Modify Follower Settings](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Modify-Follower-Settings), [Unfollow](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Unfollow), [Copy Transfer](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Copy-Transfer), [Close Positions](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Close-Positions), [Place TPSL](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Place-TPSL), [Modify TPSL](https://www.bitget.com/legacy-docs/uta/copy/futures-follower/Modify-TPSL), [Transfer](https://www.bitget.com/legacy-docs/uta/copy/futures-public/Transfer); точные ссылки на каждый из десяти wire examples, source ID, source hash, разрешение, quota, причина external reconciliation записаны в `research/contracts/rest-r18-review.json`. `/legacy-docs/uta/` используется как независимая официальная документация тех же `/api/v3/` методов, не как Classic API и не как fallback runtime.

| Method/path (все POST, `/api/v3/`) | Effect | Provider permission claim | Rate/UID |
|---|---|---|---:|
| `cfd/account/transfer` | transfer | `uta_mgt_write` | 1/s |
| `cfd/trade/place-order` | write | `uta_trade_write` | 1/s |
| `cfd/trade/modify-order` | write | `uta_trade_write` | 1/s |
| `cfd/trade/cancel-order` | write | `uta_trade_write` | 1/s |
| `cfd/trade/cancel-all` | write | `uta_trade_write` | 1/s |
| `cfd/trade/close-positions` | write | `uta_trade_write` | 10/s |
| `cfd/trade/close-all-positions` | write | `uta_trade_write` | 1/s |
| `copy/futures/follower-settings` | write | `uta_trade_write` | 1/s |
| `copy/futures/modify-follower-settings` | write | `uta_trade_write` | 1/s |
| `copy/futures/unfollow` | write | `uta_trade_write` | 1/s |
| `copy/futures/close-positions` | write | `uta_trade_write` | 1/s |
| `copy/futures/close-all` | write | `uta_trade_write` | 1/s |
| `copy/futures/place-tpsl` | write | `uta_trade_write` | 1/s |
| `copy/futures/modify-tpsl` | write | `uta_trade_write` | 1/s |
| `copy/futures/cancel-tpsl` | write | `uta_trade_write` | 1/s |
| `copy/futures/copy-transfer` | transfer | `uta_mgt_write` | 1/s |
| `copy/futures/transfer` | transfer | `copy_futures_order_write` | 1/s |
| `loan/borrow` | write | `uta_mgt_write` | 10/s |
| `loan/repay` | write | `uta_mgt_write` | 10/s |
| `loan/revise-pledge` | write | `uta_mgt_write` | 10/s |

У Copy Trading структурированный каталог помечает POST fields как query, но официальные UTA curl примеры посылают JSON body. В r18 используем JSON body по wire examples; не отправляем ни query, ни второй вариант запроса. Для `unfollow.closeType` корпус содержит `instant_close`, официальный UTA page — `market_close`. До подтверждения точного enum принимается только общий `follow_close` или документированное отсутствие параметра (не угадываем provider default); оба спорных явных значения отклоняются. `loan/revise-pledge` требует явного `reviseType=IN|OUT`, так как provider default не указан. CFD market order не получает limit price, modify требует хотя бы одного поля изменения. Для денежных полей — положительные точные decimal strings, без `double`; `loan/borrow` ровно один из `loanAmount`/`pledgeAmount`, `repayAll=no` требует amount. Copy fixed margin требует `marginPerOrder`, сумма подписки ≥50, границы leverage/entry slippage/margin ratio/max position — по документированным правилам. Списки источников средств допускают только документированные `funding,uta,otc` (без дублей), source account в transfer-in только при направлении `in`. Не определяем торговую стратегию, выбор плеча, фактические minQty/tick, наличие open positions, entitlement или прибыльность за клиента. Create Copy включает документированное auto allocation средств из счета вызывающего пользователя, поэтому отдельный точный grant на create-copy обязателен; произвольные transfer methods не получают grant автоматически.

## Общий executor, внутренний перевод и durable journal

Переиспользуются compiler, trusted review hashes, account proof, ACL, signer, HTTP engine, common/endpoint limiter, journal, reply authorization и r17 external reconciliation. Новый reviewed hook `external_transfer` предназначен для трех внутренних product transfers в области UID доказанного владельца ключа. Закрытые request schemas не разрешают чужой `targetUid`, `subUid`, `toUserId`, withdrawal address, произвольный ID запроса. Никаких cross-UID переводов, withdrawal, credential operations в этом hook. Старый account/sub-transfer и его направленная `transfer_pairs` ACL и readback не меняются. Переводы сохраняют отдельный Effect::transfer и требуют отдельного локального ACL и credential effect. `copy_futures_order_write` возникает только при доказанном `copy_futures_order` и `permType=read-and-write` из официального Account Info, не выводится из `uta_trade_write`, read-only или другого copy permission.

Как и r17, ни один из новых запросов не имеет документированного клиентского корреляционного идентификатора до отправки. Пример success ACK может содержать `trxId`, `orderId`, `strategyId`, `transferId`, но это не доказательство завершения операции. CFD transfer records позволяют проверить уже полученный exchange transferId, но не восстановить его при потере ACK. Без надёжного пред-dispatch correlation не делаем автоматического readback по приблизительному совпадению. Durable intent до отправки, единственный dispatch, `UNKNOWN_OUTCOME` при валидном ACK или неоднозначном результате, отсутствие retry, RAW успешного ответа только исходному авторизованному клиенту, без сохранения полного payload в журнале. Повтор/рестарт не отправляет новый POST. Ручная сверка остается ответственностью уполномоченного клиента/оператора; произвольная установка terminal state из API запрещена.

Ревизия r18 явно добавляет r17 в совместимость неизмененных order/batch/transfer/settings контрактов, а r17 external operations — только в их собственный набор предыдущих fingerprints. Новые 20 не получают совместимость с r17. Проверяем независимый канонический fingerprint старого journal; измененная команда при том же ID возвращает conflict, не replay. Формат journal и QXSLib не меняются.

## Приёмка

Тест `gateway.bitget_r18` проверяет 20 независимых ожидаемых method/effect/permission/quota, все 40 схем и примеров, source digests, JSON wire fields, исключение чужого UID и спорный enum. Нативный `gateway.bitget_private` проверяет все 35 внешне сверяемых операций (15 r17 + 20 r18) через настоящий SQLite journal, signer, fake upstream: валидный ACK, потеря ACK, неверная схема ответа, read-only key, отсутствующий proof grant, отсутствующий operation/effect grant, отсутствие journal и неверный provider permission. Для трех transfer дополнительно запрещается dispatch при наличии trade, но отсутствии transfer grant. Проверены рестарт, дубликат, прежняя ревизия и отсутствие фиктивного terminal state; старые тесты сохранены. Фактические результаты локальной native/Python проверки — в delivery logs. Целевая матрица: 44 Debug + 44 Release + 44 ASan/UBSan + 7 TSan = 139 offline; 64 HTTP, 8 WS, 1 RPC, 19 RAW diagnostics. Приёмка не вызывает реальные финансовые операции. Полная целевая матрица и live probes выполняются владельцем на Ubuntu.

Остаются 58 REST: account/credential/broker/custody/P2P/earn/Stock+/strategy/Reality/STP/institutional/tax, включая специальные credential effects, cross-account grants, precision и provider source conflicts. Private live evidence, collateral, специализированные permission/profiles, полный WS JSON/RPC, MCP/OAuth и итоговая приёмка T01–T25 открыты. Этап 7 не закрыт; к этапам 8–12 не переходим. SPEC.md не изменён.
