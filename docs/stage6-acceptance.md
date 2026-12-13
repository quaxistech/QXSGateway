# Stage 6 — результаты целевой приёмки

UTC: 2026-12-13T04:41:36+00:00. QXSLib v0.2.0: `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3`.
SHA-256 манифеста проверенных файлов (до записи этой документации): `ce0b0e9ef6d11d7bc78b4eef26353e4adbe64b2263815d7aa0b0191e0a668ee3`.

| Проверка | Результат |
|---|---:|
| Debug | 29/29 |
| Release | 29/29 |
| ASan/UBSan | 29/29 |
| TSan (defined scope) | 7/7 |
| Distinct non-root UID group IPC | PASS |
| Offline catalogs | 5/5 |
| Live public HTTP | 15/15 |
| Live public WS streams | 5/5 |
| Live public WS RPC | 1/1 |

Чистая сборка каждого из четырёх профилей, без зарегистрированных предупреждений
компилятора/линкера/CMake в configure/build logs.
WS natural drain, ACK и нулевые residual sessions/channels/consumers/queued bytes подтверждены.
TSan покрывает domain/ResourceBudget/Runtime/RateLimiter/CommandJournal/Upgrade grant/fair admission;
JSON/Config, catalog, HTTP/WS scheduler/transport, PolicySlot, daemon и SDK не заявлены TSan-проверенными.
Private REST/WS/RPC и credential lifecycle проверяются синтетическими contracts; реальные private APIs
и production write не активированы. Специфические внешние контракты пяти бирж относятся к этапам 7–11.
Все результаты записаны только после проверки JUnit, group IPC и live summary, не из ожидаемых значений.
