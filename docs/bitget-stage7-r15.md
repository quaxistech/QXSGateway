# Bitget UTA V3 — кандидат r15: переводы и настройки аккаунта

База: `14bdc0eaa2b58bdd2c4a4287bb6fe8640e893f90` (r14 принят, 124 офлайн-теста, публичная live-матрица). QXSLib v0.2.0 без изменений. Шесть новых контрактов доводят каталог до 245 из 338 уникальных REST method/path. Статус DOCUMENTED до подтверждения приватной live-приёмки.

## Контракты

| Метод и path | Effect | Recovery / локальные ограничения |
|---|---|---|
| POST `/api/v3/account/transfer` | transfer | sub-transfer-record, master UID, только spot ↔ uta |
| POST `/api/v3/account/sub-transfer` | transfer | sub-transfer-record, master credential, явная направленная пара UID, только spot/uta |
| POST `/api/v3/account/set-hold-mode` | admin | account/settings, holdMode |
| POST `/api/v3/account/set-repay-mode` | admin | account/settings, repayMode |
| POST `/api/v3/account/switch-deduct` | admin | account/deduct-info, deduct |
| GET `/api/v3/account/withdraw-address` | read | адресная книга, cursor, до 10 строк, не вывод средств |

Источники и SHA-256 исходных записей: `exchanges/bitget/research/contracts/rest-r15-review.json`. Структурированный каталог и закреплённые официальные source URL находятся в реестре. Ограничения `uta_mgt_master_write` и `uta_mgt_write` — локальные claims, полученные из подтверждённых `uta_mgt`, `permType=read-and-write`, UID и parentId. Для адресной книги `signed-key` и отдельный read grant; биржа проверяет собственное wallet-разрешение. Никаких предположений о новых permission tokens.

## ACL межаккаунтных переводов

Пример одного grant в существующей policy (оба UID должны быть зарегистрированы в одном master, exchange, environment и UTA profile):

```json
{"operation":"bitget.uta.account.sub-transfer","account_ref":"master-ref","credential":"master-key","effect":"transfer","transfer_pairs":[{"from_uid":"101","to_uid":"100"}]}
```

Пара направленная. Обратный перевод требует другого элемента. Отсутствие пары, wildcard, чужой UID и незарегистрированный аккаунт запрещены. Master UID подтверждается account.info тем же ключом. Обязательны отдельные grants на account.info и sub-transfer-record. Reload не расширяет разрешения; отзыв допустим. Перед восстановлением повторно проверяются актуальные grant, пара UID, account, credential и identity. Реальный перевод не тестируется без явного согласования.

## Durable execution

Command ID детерминированно привязан к principal, account, UID и environment. Для переводов формируется 32-символьный clientOid, внешняя подмена запрещена. Отсутствующий allowBorrow становится no; yes — явное согласие вызывающего приложения на возможность заимствования, при наличии разрешений биржи. Сумма передаётся строкой; нормализация выполняется только для сравнения evidence без float/double. В журнале сохраняются ID и SHA-256 от канонической суммы, валюты и направлений, а не ключи или тело. History: `uta` и `unified` нормализуются в один тип. Результат подтверждается только при совпадении clientOid, обоих UID, суммы, валюты, направлений и допустимого transferId. Successful → CONFIRMED, Failed → REJECTED, Processing/нет записи/дубликат/расхождение → UNKNOWN_OUTCOME. Запрос history фильтруется по clientOid, проверяется возвращённая страница (не предполагается полнота произвольной истории). ACK и timeout не доказывают исход; автоматического повторного POST нет.

Административные setters подтверждают наблюдаемое целевое состояние, **не причинную атрибуцию** запроса. Для holdMode/repayMode проверяется UID из settings; deduct-info привязан к тому же подтверждённому аккаунту и credential. Противоположное состояние не считается окончательным отказом.

## Незакрытые ограничения

Обычный transfer ограничен master, поскольку доступный recovery endpoint требует master; sub-master-transfer не подключён, пока не реализована проверенная отдельная авторизация восстановления. Не подключены withdrawal, генерация депозитных адресов, Classic-only режимы или смена API-ключей. Stock+ и private live не подтверждены. Штатная матрица: 40 тестов Debug/Release/ASan, 7 TSan, всего 127, 64 публичных HTTP, 5 WS, 1 RPC, 16 успешных RAW и 3 известных отклонения. Этап 7 открыт.

## Исправление r15-fix1: атомарное получение RPC результата

При первой штатной приёмке r15 Debug 40/40 и Release 40/40, ASan/UBSan 39/40: `gateway.secure_service` вернул UNKNOWN_OUTCOME на ожидавшемся успешном authenticated WS RPC. TSan не запускался, публикации не было. Выявлена гонка порядка наблюдения: `next()` и `state()` брали mutex отдельно, хотя доставка пакета и terminal=true публикуются одновременно. Ответ мог оказаться в очереди после пустого next(), но до проверки terminal.

`WsEngine::poll_rpc()` атомарно получает состояние и извлекает пакет. Тип RPC хранится в Consumer даже после удаления Channel. Private worker, public IPC RPC и live probe используют новый метод; пакет имеет приоритет над terminal. RPC evidence остаётся доступен доверенному worker после revoke для durable journal, выдача клиенту по-прежнему проверяет актуальный ACL. Не меняются timeout, критерии CONFIRMED, quota, signing, journal, схемы API или retry. Реальный разрыв до ответа остаётся неопределённым; отправка не повторяется.

Детерминированная регрессия в `gateway.ws_engine`: управляемая задержка ответа, проверка pending, terminal+packet, корреляция ID, principal isolation, запрет stream handle, ровно одно извлечение и disconnect без подтверждения. `gateway.secure_service` не ослаблен. Полная целевая матрица остаётся обязательной. SPEC v1.5 не изменён.

## r15-fix2: бюджет офлайн-проверки каталога

Штатная приёмка fix1: Debug 40/40, Release 40/40, ASan/UBSan 39/40 (secure_service PASS, lifecycle TimeoutExpired при --check-catalog через 10 секунд). TSan не запускался. Изменены исключительно лимиты тестовых процессов: lifecycle catalog 60 с (обычные CLI и signal handshake прежние 10 с); успешные catalog_cli 60 с (негативные 20 с); CTest lifecycle 120 с, catalog_cli 480 с, catalog/multi_catalog 120 с. Это конечные watchdog, не целевые показатели производительности. Проверки exit code, JSON, readiness, shutdown, секретов, числа операций и все финансовые правила сохранены. C++ и QXSLib без изменений относительно fix1. Полная матрица остаётся обязательной.
