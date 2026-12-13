# Этап 7: Bitget UTA V3 — кандидат r8 (2026-12-13)

> r9 candidate: r8 106/106 offline; 54/65 HTTP, 5/5 WS, 1/1 RPC. 10 public schema conflicts corrected from exact RAW; collateral remains disabled, 1d rejected. Added 17 signed GET (95/338 REST), not stage acceptance. See `docs/bitget-stage7-r9.md`.

Статус: подготовленный кандидат, не production acceptance. Baseline GitHub
`078ccf775a26649f6fdac7542ff3029f9f35ae33`, локально установлены r6+r7.
QXSLib v0.2.0 `6ecfd3a908aad2d6e89d1acf7f9e3f7dfb7870c3` без изменений.

## Результат r7 и корректировка public

Целевая машина: 100/100 CTest, 50/53 HTTP, 5/5 WS, 1/1 RPC. ACK отписок и
естественное освобождение сессий подтверждены. Два дополнительных запроса
`period=1d` получили `40034 Parameter 1d does not exist`, а `5m` — success.
В r8 1d исключён только из runtime enum futures-account-long-short и
futures-position-long-short; corpus не изменён. Не делаем fallback на
другой period. Отдельная диагностика сохраняет обе исходные ошибки.

`coins` и `cash-dividend-records`: фактический ответ 200/00000 не прошёл
schema validation. RAW не приложен, поэтому не меняем success-схему и
не подменяем ошибку успехом. `custom-collateral-coins`: официальный каталог
описывает public, фактический запрос без ключа вернул 40006 Invalid ACCESS_KEY.
Все три сохраняются DOCUMENTED, исключены из service allowlist, но остаются
обязательными strict live probes. Не подписываем их автоматически.

`python3 -B scripts/bitget_public_diagnostics.py --output <новый каталог>`
собирает 7 фиксированных публичных GET без credentials, cookies, redirect,
proxy из окружения и без записи в exchange. TLS проверяется. Максимум 2 MiB
на ответ. В report.json — UTC, HTTP/code, SHA-256 исходных bytes и JSON Pointer
нарушений схемы. Сбор evidence не считается acceptance. Не присылать ключи,
access.json или приватные ответы. Содержимое raw — только публичное.

Исправлена классификация public GET: фильтр учитывает явное `Permission: None`.
В исходном corpus выявлены 12 Reality GET, ранее пропущенных. Добавлены
схемы, статическая регистрация, fixtures и probes; stock-info.tradingPeriod
имеет подтверждённое противоречие string/array в описании и примере: два
явных варианта только этого поля. У всех 12 — отдельный лимит IP по источнику
и общий лимит Bitget 8000/IP/min. Фактический результат Reality неизвестен.

## Подписанные read operations

25 статически зарегистрированных live UTA V3 GET (account, trade, market).
Никакие POST/PUT/DELETE, перевод средств, торговые команды, смена ключей,
демо или institutional profile не добавлены. Источник, hash, параметры,
quota, схема и пример зафиксированы в `research/contracts/rest-r8-review.json`.
Список ID/paths находится в `rest/uta-v3/private-reads.json` и в C++
`private_rest.cpp`; совпадение проверяет native test. Уровень покрытия
DOCUMENTED, а не READY/LIVE_VERIFIED/ACCESS_REQUIRED. Приватный live не
выполняется автоматически. Доступ только по явной ACL, без fallback на master.

### Подпись и ключи

Используются QXSLib HMAC-SHA256 и RSA PKCS#1 v1.5 SHA-256; Base64 standard padded.
Preimage: timestamp (ms) + GET + path + при непустом query `?` + exact encoded
query. Ключи query сортируются по ASCII, значения не перекодируются. Именно
эти байты отправляются через существующий Transport. Заголовки ACCESS-KEY,
ACCESS-PASSPHRASE, ACCESS-TIMESTAMP, ACCESS-SIGN. Для GET без body не добавляется
выдуманный JSON body. Проверяется live origin и private read identity. Временная
неопределённость не больше 2s, sample age не больше 30s — локальная политика,
не утверждение о биржевых лимитах. ClockRefresh использует текущий public time.

Формат защищённого credential file, LF, размер <= 16384, права 0600:

```text
QXG-BITGET-REST-1
HMAC-SHA256
<API key>
<API passphrase>
<API secret>
```

Для RSA вторая строка RSA-SHA256, после четвёртой — unencrypted RSA PEM
PKCS#8 или traditional. Это отдельный формат secret store, не параметры SDK.
Не записывать ключи в репозиторий или команды shell history. Тестовые ключи
в `tests/unit/fixtures/bitget` синтетические и непригодны для биржи.
Поддержка demo/новых алгоритмов не подразумевается.

### Identity, permissions и quota

Local policy объявляет реальный `uid`, master account и subaccount. Для
каждого разрешённого GET требуется ACL `effect: read`, конкретный account_ref,
credential. Для того же account_ref и ТОГО ЖЕ credential нужен отдельный
read-grant `bitget.uta.account.info` (без делегирования более сильному ключу).
Перед первым вызовом выполняется signed GET `/api/v3/account/info` через тот
же transport, limiter и clock. Сверяем `data.userId`, `parentId`, `permType`
и `permissions`. Для master parentId пуст, для sub — реальный UID master.
`uta_mgt` / `uta_trade` требуются согласно endpoint. `signed-key` — локальное
имя требования самого account.info, не биржевая permission. Unknown shape,
неверный UID/master или отсутствие разрешения блокируют downstream request.
Ошибка самого proof не возвращает клиенту его RAW. Явный info проверяется
каждый раз. Успешные claims кешируются на 30s по (account, credential,
generation), без содержимого ответа/секретов. Кеш ограничен 8192 entries,
очищается при policy publication. ACL и binding проверяются под shared lock
до сетевого admission и при завершении. Нет объединения concurrent proof
requests: они расходуют реальную общую/UID квоту; локальный лимитер защищает.
Remote permission change может не отразиться в локальном кеше до TTL; биржа
продолжает проверять права каждого запроса. Для live используй read-only key.

Для приватных history применяются документированные string limit, ordering
start/end, ограничение 30d для рассмотренных запросов, cursor там, где он
описан. Дробные финансовые значения не вычисляются в double; RAW остаётся
первичным. Варианты/условия без достаточного доказательства не считаются
полным endpoint review. Динамические retention и доступ к историческим
данным зависят от API. Квота UID не разделяется между несколькими ключами.

## Приёмка

Текущий кандидат: 78/338 уникальных REST (53 публичных по документации,
из них 3 заблокированы; 25 signed read), 260 отсутствуют. Все существующие
94 stage-6 и 6 stage-7 тестов сохранены; 2 новые CTest группы на 3 конфигурации:
33 Debug + 33 Release + 33 ASan/UBSan + 7 TSan = 106 ожидаемых тестов.
Новые native tests: 37 request/response fixtures, 117 отрицательных запросов,
25 совпадений static identity, HMAC и RSA vectors, UID/parent/permission proof,
cache, denial без network, проверка подписанных bytes через fake transport.
Python — source hashes, quotas, coverage, known conflicts. 65 public live
probes включают три незакрытых случая, 5 WS и 1 RPC независимы. Нельзя считать
прошедшим то, что не выполнено. Signed live, demo, write reconciliation,
remaining REST, WS/RPC/SBE/MCP/OAuth и полная приёмка этапа 7 ещё не завершены.
Поставка не перезапускает daemon, не вызывает приватный live и не отправляет
финансовые команды. Git commit/push только после всех обязательных проверок.

Официальные источники: https://www.bitget.com/docs/uta/quick-start ,
https://www.bitget.com/docs/uta/guide ,
https://www.bitget.com/docs/catalog/account/account-settings ,
https://www.bitget.com/docs/catalog/account/assets-balance ,
https://www.bitget.com/docs/catalog/reality/basic-info и source_urls для
каждого endpoint в сохранённом корпусе.
