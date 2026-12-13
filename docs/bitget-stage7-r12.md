# Bitget UTA V3 — r12: специализированные чтения и read-only POST

База: `16246f9d5c08b46d4bf3adcc8f243841df122335`. r11-fix1 принят пользователем: 115/115 CTest, 64/64 public HTTP, 5/5 WS, 1/1 RPC, 16 успешных RAW и 3 ожидаемых upstream-отказа. QXSLib v0.2.0 остаётся неизменной. Этап 7 не принят.

## Объём

32 новых контракта (29 GET и 3 POST с эффектом read): Affiliate 9, Broker 8, P2P 12, Account max-open-available 1, Grid validate/validate-neutral 2. Всего 215/338 уникальных REST method/path, включая 53 public, 157 private GET, 3 private POST-read, 2 private POST-write. Все кандидаты остаются DOCUMENTED до полной проверки. 32 пары схем, 30 официальных примеров ответов и два синтетических примера Grid (источник не содержит примеров), 420 отрицательных request fixtures и 200 response fixtures. Полная исходная семантика/источник/хэш фиксируются в `research/contracts/rest-r12-review.json` и неизменённом официальном корпусе.

## Специализированные permissions

В текущем документированном `account/info` отсутствуют точные значения permission tokens для Affiliate, Broker и UTA P2P. Не добавляем выдуманные upstream permissions. Локальный `signed-key-master` означает только доказанную master identity с совпадением UID и отсутствующим parentId. Для Affiliate/Broker обязательна эта identity (консервативная локальная политика для всех операций); для P2P обязательна подписанная проверка UID и родительского аккаунта (`signed-key`). Каждая операция требует отдельный явный ACL, тот же credential для account.info, существующую credential isolation. Специализированная авторизация самого endpoint остаётся на стороне биржи. При невозможности доказать identity, включая специализированные ключи, не допускающие account.info, запрос не отправляется. Никакого fallback на master, другого ключа или Classic API. Успешный synthetic fixture не подтверждает наличие entitlement в реальном аккаунте. P2P payment data и Affiliate/Broker сведения выдаются только соответствующему авторизованному principal; не публичные, не кешируемые между аккаунтами. `broker/query-sub-apikey` намеренно не входит в поставку: официальный пример содержит secretKey, нужен отдельный credential-handling контракт и запрет обычной raw выдачи.

## Read-only POST

`POST /api/v3/account/max-open-available` (5/sec/UID, UTA trade read) вычисляет доступный объём и остатки. `POST /api/v3/trade/grid/validate` и `POST /api/v3/trade/grid/validate-neutral` (1/sec/UID, UTA trade read-and-write) валидируют параметры без создания стратегии. Эти три точных method/path имеют `effect=read`, `retry=none`; никакого command_id, durable write reservation или автоматического POST retry. Signer разрешает только статически зарегистрированные пары id/path, подписывает POST и точные байты body. Не создаёт отдельные пулы, лимитеры или клиенты. Отдельно проверены числовые строки, диапазон minPrice/maxPrice без floating point, наличие обязательных параметров, уникальность монет инвестиции и quote coin нейтрального futures grid. Консервативные локальные границы (gridNum <=10000, массив <=100, строка <=256, P2P limit<=10 при отсутствии upstream max) документируются как локальные, не являются заявлением о максимуме Bitget. Изменения баланса не выполняются, обычные place/cancel продолжают использовать журнал и reconciliation. Правило восстановления r11 явно включено в список совместимых ревизий для этих неизменённых операций; fingerprint прежнего intent не пересоздаётся.

## Пагинация и противоречия

Номерные страницы Affiliate/Broker/P2P и cursor endId/minId/nextId; broker/sub-list использует документированный последний subUid. Сохраняются точные типы из корпуса: для affiliate/customer-list uid string или integer (противоречие schema/example), affiliate/customer-kyc-result flat или userList (endId), affiliate/sub-customer-list flat или list/minId, broker/sub-list subaccountEmail string/null. Если документированный flat вариант не содержит cursor, Gateway не угадывает следующий токен. Для broker/order-commission используется более строгий предел 30 дней вместо противоречащих ему 180 дней в описании параметров. Доступность исторических дат и реальные specialized entitlements проверяются биржей.

## Приёмка

37 Debug + 37 Release + 37 ASan/UBSan + 7 TSan = 118 CTest; TSan scope прежний. 64 public HTTP, 5 WS, 1 RPC, 16 RAW success, 3 известных upstream-отказа. Нативные тесты используют fake upstream и synthetic credentials; проверяют master denial, signed identity, read POST без journal и retry даже при timeout, точную подпись, отсутствие разрешения на подмену POST path, схемы и семантику. Ни один приватный live или финансовый вызов не выполняется.

## Оставшиеся ограничения

123 REST-дескриптора остаются, включая финансовые transfer/withdrawal, bulk trade, управление ключами, Stock+ (отдельные entitlement и ограничения одновременных запросов), Tax (специальный ключ), депозитные/withdrawal address endpoints. Расширенные WS/RPC/SBE/MCP, demo/VIP/institutional, private live, collateral и полная stage acceptance остаются открытыми. r12 не является production-ready этапом 7.
