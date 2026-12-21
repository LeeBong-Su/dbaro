# protocol — 앱과 엔진 사이 통신 규약

## 전송 통로: 표준 입출력

앱(`app/src/ipc/EngineClient`)이 `QProcess`로 엔진을 띄우고 엔진의 표준 입력·출력으로 메시지를 주고받는다.
VS Code와 언어 서버(LSP)가 쓰는 방식과 같다.

- 포트를 열지 않으므로 방화벽과 보안 문제가 없다.
- Windows에서 Qt의 `QLocalSocket`은 named pipe를 쓰고, Java의 로컬 소켓은 AF_UNIX라 서로 바로 맞지 않는다.
  표준 입출력은 모든 OS에서 같은 방식으로 동작한다.
- 엔진의 표준 출력은 프로토콜 전용이다. 로그는 표준 오류로 보낸다. 엔진은 시작할 때 `System.out`을 표준 오류로 돌려서 드라이버가 출력해도 프로토콜이 깨지지 않게 한다.
- 앱이 표준 입력을 닫으면 엔진은 열린 세션을 롤백·종료하고 끝난다.

## 메시지 형식

메시지 하나 = **4바이트 길이(빅엔디언) + CBOR(RFC 8949) 맵**.
CBOR는 JSON처럼 다루기 쉬운 바이너리 형식이다. Qt에 기본으로 들어 있고(`QCborValue`), 엔진 쪽은 필요한 부분만 직접 구현했다(`engine/.../ipc/Cbor.kt`).

```
요청: { id: 정수, method: 문자열, params: 맵 }
응답: { id, result: 맵 }  또는  { id, error: { message, sqlState?, vendorCode?, position?, line?, connectionLost?, notRun? } }
```

- 응답은 요청 순서와 다르게 올 수 있다. `id`로 짝을 맞춘다.
- `error.position`은 실행한 문장 안의 0부터 시작하는 글자 위치(PostgreSQL, Oracle), `error.line`은 1부터 시작하는 줄(MySQL, MariaDB)이다. 앱은 이 위치로 에디터 커서를 옮긴다.
- `error.connectionLost`가 참이면 DB 연결이 끊겼다(세션 종료, DB 재시작, 유휴 시간 제한, 없는 `sessionId`). 앱은 다시 접속한다. `error.notRun`도 참이면 요청을 실행하기 전에 알았으므로(15초 넘게 쉰 세션은 요청 전에 연결을 확인한다) 다시 접속해서 그대로 다시 보내도 된다.

## 메서드

| 메서드 | params | result |
|---|---|---|
| `hello` | | `version`, `java` |
| `test` | 연결 설정 (아래) | `product`, `productVersion`, `driverName`, `driverVersion`, `elapsedMs` |
| `connect` | 연결 설정 | `sessionId`, 제품·드라이버 정보, `autoCommit`, `schema`(지금 스키마), `schemaError`(`schema`로 바꾸지 못했을 때. 접속은 그대로) |
| `disconnect` | `sessionId` | |
| `execute` | `sessionId`, `sql`, `pageSize`(기본 500), `queryTimeoutSec`, `binds`?: `[{value, type, out}]` | 아래 실행 결과. `binds`가 있으면 `sql`의 `?` 자리에 차례로 넣는다(`type`: VARCHAR, NUMERIC, CLOB). `out`이 있으면 CallableStatement로 실행해 그 자리를 OUT 파라미터로 받고, 결과 표 없이 `outBinds: [값...]`(OUT이 아닌 자리는 null)를 돌려준다 (CLI의 VARIABLE·EXEC) |
| `fetch` | `sessionId`, `cursorId`, `count` | `rows`, `hasMore`, `elapsedMs`(이번 페이지를 읽은 시간) |
| `explain` | `sessionId`, `sql`, `actual`(선택), `queryTimeoutSec`(선택) | 예상 실행 계획 (문장은 실행하지 않음). `actual`이면 실행해서 얻은 실제 계획 (바꾼 데이터는 되돌림, `cancel`로 멈춤). 아래 실행 계획 |
| `ddl` | `sessionId`, `schema`(없으면 `currentSchema`, 그것도 없으면 현재 스키마), `name`, `schemaQuoted`, `nameQuoted`, `currentSchema`(쿼리 탭에서 바꾼 스키마) | `schema`, `name`, `type`, `script`. 아래 DDL |
| `tableInfo` | `sessionId`, `schema`(없으면 `currentSchema`, 그것도 없으면 현재 스키마), `name`, `schemaQuoted`, `nameQuoted`, `currentSchema` | `schema`, `name`, `type`, `remarks`, `columns: [{name, type, typeName, numeric, temporal, nullable, primaryKey, default, remarks}]`, `primaryKey: [컬럼]`, `indexes: [{name, unique, columns}]`, `foreignKeys: [{name, columns, refSchema, refTable, refColumns}]`, `referencedBy: [{name, schema, table, columns, refColumns}]`. 이름은 DB 규칙대로 찾고(Oracle·Tibero는 시노님도 따라감) JDBC 메타데이터로 읽는다 |
| `executeBatch` | `sessionId`, `statements: [문장]`, `stopOnError`(기본 true) | `executed`, `failed`, `skipped`, `affected`, `stoppedAt`, `cancelled`, `errors: [{index, message}]`(최대 100), `elapsedMs`. 문장을 하나씩 실행한다(실패 지점을 정확히 알리려고 JDBC 배치는 쓰지 않음). `cancel`을 받으면 다음 문장 앞에서 멈춘다. PostgreSQL 수동 커밋에서 계속하기면 문장마다 세이브포인트로 트랜잭션을 지킨다 |
| `planObject` | `sessionId`, `name`, `schema`?, `type`?(TABLE, INDEX ...), `index`?(쓴 인덱스), `currentSchema`? | `table`(`tableInfo` 결과), `index`, `objectType`, `tableStats: [[이름, 값]...]`, `indexStats: {인덱스: [[이름, 값]...]}`. 실행 계획 단계의 객체 정보. INDEX면 그 인덱스의 테이블을 찾는다(Oracle·Tibero `ALL_INDEXES`, PostgreSQL `pg_index`, MySQL `STATISTICS`). 통계는 DB에 있는 것만 |
| `currentSchema` | `sessionId` | `schema`: 그 세션의 지금 스키마 (Oracle·Tibero `CURRENT_SCHEMA`, PostgreSQL `current_schema()`, MySQL `DATABASE()`) |
| `setSchema` | `sessionId`, `schema`(정확한 이름) | `schema`(바꾼 뒤), `sql`(실행한 문장). Oracle·Tibero `ALTER SESSION SET CURRENT_SCHEMA`, PostgreSQL `SET search_path TO 스키마, public`, MySQL·MariaDB `USE`, 그 밖은 JDBC `setSchema` |
| `closeCursor` | `sessionId`, `cursorId` | |
| `cancel` | `sessionId` | 실행 중인 문장을 바로 취소 (다른 요청을 기다리지 않음) |
| `commit` / `rollback` | `sessionId` | |
| `setAutoCommit` | `sessionId`, `autoCommit` | |
| `renameImpact` | `sessionId`, `schema`, `table`, `column`?(없으면 테이블 이름 바꾸기) | `objects: [{schema, name, type, source(다시 만드는 문장, 없으면 null), before: [먼저 실행할 문장], terminator(`;`, `delimiter`, 빈 값=소스에 들어 있음), autoUpdated(DB가 스스로 고침), note}]`, `notes`, `elapsedMs`. Oracle·Tibero `ALL_DEPENDENCIES`(뷰·루틴·패키지·트리거·타입 본문, DBMS_METADATA 소스)와 테이블을 가리키는 시노님, PostgreSQL 그 테이블에 기대는 뷰(autoUpdated)와 이름이 든 함수·프로시저(`pg_get_functiondef`), MySQL·MariaDB 이름이 든 뷰·루틴·트리거(`SHOW CREATE`, MariaDB는 `CREATE OR REPLACE`, MySQL은 `before`에 DROP). 소스 안에서 이름을 바꾸는 일은 앱이 한다 |
| `reverseModel` | `sessionId`, `schema`, `tables`?(정확한 이름 목록, 없으면 스키마 전체), `includeViews`(기본 true) | `schema`, `tables: [{name, type(TABLE/VIEW/PARTITIONED TABLE…), remarks, rows(추정), columns: [{name, type, nullable, default, remarks, primaryKey, foreignKey}], primaryKey: {name, columns}, uniqueKeys, foreignKeys: [{name, columns, refSchema, refTable, refColumns}], indexes: [{name, unique, columns}]}]`, `truncated`(3천 개 초과), `elapsedMs`. 키·인덱스는 스키마 단위 시스템 뷰 한 번씩(Oracle·Tibero `ALL_CONSTRAINTS`·`ALL_INDEXES`, PostgreSQL `pg_constraint`·`pg_index`, MySQL `KEY_COLUMN_USAGE`·`STATISTICS`), 컬럼은 JDBC `getColumns` 한 번. PostgreSQL 파티션 자식은 부모 하나로 |
| `schemaDdl` | `sessionId`, `schema`, `tables`?, `includeViews`, `includeRoutines`(시퀀스·함수·프로시저·패키지) | `script`(시퀀스 → 테이블(외래 키가 가리키는 테이블 먼저) → 뷰 → 루틴, 객체마다 `ddl`과 같은 스크립트), `objects`, `failed: [{name, message}]`, `cycle`(서로 가리켜 순서를 정할 수 없는 테이블), `cancelled`, `elapsedMs`. MySQL·MariaDB는 `SET FOREIGN_KEY_CHECKS = 0/1`로 감싼다. `cancel`을 받으면 다음 객체 앞에서 멈춘다 |
| `schemaCompare` | `sessionId`(원본), `targetSessionId`(대상), `schema`, `targetSchema`, `kinds`?(TABLE·VIEW·SEQUENCE·ROUTINE·TRIGGER, 없으면 모두), `exclude`?(뺄 이름 목록, `%`·`*` 아무 글자들, `_`·`?` 한 글자, 대소문자 무시), `options`?(`ignoreSystemNames`·`ignoreColumnOrder`·`compareComments`·`ignoreWhitespace`·`ignoreDefiner` 기본 true, `ignoreCase`·`includeStorage` 기본 false) | `objects: [{kind(TABLE, VIEW, MATERIALIZED VIEW, SEQUENCE, PROCEDURE, FUNCTION, PACKAGE, TYPE, TRIGGER), name(PostgreSQL 루틴은 인자까지), detail(트리거의 테이블), status(sourceOnly/targetOnly/different/same), sourceDdl, targetDdl(비교에 쓴 정의, 스키마 이름 없이), changes: [{id, what(object, column, comment, primaryKey, unique, foreignKey, check, index, definition, body, dependents …), name, change(add/drop/modify/rename), source, target, statements: [{sql, phase}], destructive, warning}]}]`, `prologue`·`epilogue`(스크립트 앞뒤 문장: 대상 스키마로 바꾸기, MySQL `FOREIGN_KEY_CHECKS`), `notes`, `truncated`(스키마마다 테이블 3천 개까지), `source`·`target: {type, product, version, schema}`, `cancelled`, `elapsedMs`. 같은 종류(Oracle·Tibero, PostgreSQL, MySQL·MariaDB)끼리만 비교한다. 두 세션에서 동시에 스냅샷을 읽고 원본 세션에서 비교하며(새 객체의 DDL은 원본 연결에서), 문장은 실행하지 않는다. 앱은 고른 변경의 문장을 (`phase`, 객체 순서, 변경 안 순서)로 늘어놓아 스크립트를 만든다. 어느 세션에 `cancel`을 보내도 멈추고 `cancelled` |
| `dataCompare` | `sessionId`(원본), `targetSessionId`(대상), `schema`, `targetSchema`, `tables`(비교할 원본 테이블 이름, 대상은 같은 이름·대소문자 무시로 찾음), `excludeColumns`?(비교하지 않을 컬럼 이름 패턴, `%`·`*`·`_`·`?`, 키 컬럼은 항상 비교), `maxRows`?(테이블마다 목록과 문장에 넣을 다른 행 수, 기본 1000, 1~100000), `conditions`?(테이블 이름 → WHERE 조건, 두 쪽에, 식 하나만), `firstId`?(행 id의 시작, 한 테이블만 다시 비교할 때) | `tables: [{name, targetName, order(외래 키 순서: 가리켜지는 테이블이 먼저), status(same/different/noKey/sourceMissing/targetMissing/error/cancelled), message, key, matchAll(키 없이 모든 컬럼으로), where, columns: [{name, type, key}], sourceOnlyColumns, targetOnlyColumns, skippedColumns: [{name, reason(generated/type)}], excludedColumns, unmatchedColumns(matchAll에서 정렬할 수 없어 비교하지 않은 컬럼), sourceRows, targetRows, same, sourceOnly, targetOnly, different, truncated, rows: [{id, change(insert/update/delete), source, target(컬럼 순서의 값, 화면용 글), changed(다른 컬럼 위치), sql, warning}], after(INSERT 뒤 문장: PostgreSQL identity·serial 시퀀스 옮기기), warnings, elapsedMs}]`, `prologue`·`epilogue`(대상이 MySQL이면 `FOREIGN_KEY_CHECKS`), `notes`, `source`·`target: {type, product, version, schema}`, `cancelled`, `elapsedMs`. DB 종류가 달라도 된다(값은 대상 컬럼 형식으로 맞춰 비교, 문장은 대상 문법). 키는 기본 키, 없으면 NOT NULL 컬럼만으로 된 고유 키, 그것도 없으면 정렬할 수 있는 모든 컬럼(`matchAll`: 같은 행이 여럿일 수 있고 UPDATE 대신 DELETE 한 행 + INSERT, 정렬할 컬럼이 없으면 `noKey`). 두 세션에서 키 순서(글자 키는 DB와 상관없이 바이트·코드 포인트 순)로 읽으며 맞대어 가므로 행을 메모리에 모으지 않는다. 생성 컬럼과 다룰 수 없는 타입은 비교하지 않고, 대상에 없는 컬럼은 문장에 넣지 않는다. 문장은 실행하지 않는다. 앱은 고른 행을 INSERT·UPDATE는 `order` 오름차순, DELETE는 내림차순으로 늘어놓는다. 어느 세션에 `cancel`을 보내도 멈추고 그때까지의 테이블과 `cancelled` |
| `testDataPlan` | `sessionId`, `schema`, `table`, `locale`?(ko·en, 기본 en) | `schema`, `table`, `rowCount`, `columns: [{name, type, nullable, key(PK/UK/FK), generator, options, nullPercent, unique, locked(생성·ALWAYS identity라 바꿀 수 없음), identity, generated, hasDefault, note}]`, `notes`, `maxRows`, `maxScriptRows`. 컬럼마다 값 만드는 방법(`generator`: default(DB에 맡김), null, fixed, sequence, number, text, pattern, list, boolean, date, uuid, bytes, json, name, firstName, lastName, email, phone, zip, address, city, company, url, ip, foreign)과 설정을 이름·타입·제약(기본·고유·외래 키, CHECK, enum)으로 고른다 |
| `testData` | `sessionId`, `schema`, `table`, `locale`?, `seed`, `total`(만들 전체 행 수, 최대 1,000,000), `columns: [{name, generator, options, nullPercent, unique}]`, `mode`(preview/script/insert), `offset`?, `count`? | preview: `columns`, `rows`(처음 20행), `errors: [{column, message}]`(설정이 틀린 컬럼), `notes`. script: `statements`(INSERT, 10,000행까지), `cancelled`. insert: `inserted`, `cancelled`, `error`?, `failedRow`, `failedValues`, `elapsedMs`. 값은 (seed, 행 번호, 컬럼)으로 정해져 `offset`으로 나눠 넣어도 이어진다. insert는 그 세션의 트랜잭션에서 배치로 넣고 묶음(`count`, 최대 20,000)마다 다 넣거나 하나도 넣지 않는다(수동 커밋이면 savepoint, 자동 커밋이면 묶음 끝에 커밋). `cancel`로 멈춘다 |
| `users` | `sessionId` | `principals: [{name, kind(user/role), status, locked, created, expires, lastLogin, defaultTablespace, temporaryTablespace, profile, authentication, attributes(PostgreSQL 롤 속성), comment, connectionLimit, passwordChanged, system(DB가 만든 계정·롤), current, grantee(문장에 쓸 이름), user·host(MySQL)}]`, `current`, `full`(모든 사용자를 읽었는지), `notes`. Oracle·Tibero `DBA_USERS`·`DBA_ROLES`(못 읽으면 `ALL_USERS`·`USER_ROLE_PRIVS`), PostgreSQL `pg_roles`, MySQL·MariaDB `mysql.user`(못 읽으면 지금 계정만). 비밀번호 해시는 읽지 않는다 |
| `userDetails` | `sessionId`, `name`(MySQL은 사용자 이름), `host`?(MySQL·MariaDB), `kind`?(user/role) | `name`, `kind`, `grantee`, `systemPrivileges: [{privilege, admin, grant, revoke}]`(PostgreSQL은 롤 속성과 `ALTER ROLE`, MySQL은 `ON *.*` 권한), `roles: [{role, admin, default, grant, revoke}]`, `members: [{grantee, admin, grant, revoke}]`(롤이면), `objectPrivileges: [{objectType(TABLE/VIEW/COLUMN/SCHEMA/DATABASE/SEQUENCE/FUNCTION/PROCEDURE…), schema, object, column, privilege, grantable, grantor, grant, revoke}]`, `quotas`(Oracle), `owns`(PostgreSQL: 가진 DB·스키마·테이블 수), `script`(CREATE USER·ROLE + GRANT, 비밀번호는 `change_me`, MySQL은 `SHOW GRANTS`에서 비밀번호를 지운 것), `notes`, `full`. PostgreSQL의 스키마·테이블·컬럼·함수 권한은 지금 DB의 ACL(`aclexplode`). 문장은 실행하지 않는다 |
| `objectGrants` | `sessionId`, `schema`, `name` | `grants: [{grantee, objectType, schema, object, column, privilege, grantable, grantor, grant, revoke}]`, `notes`. 그 테이블과 컬럼에 준 권한. MySQL·MariaDB는 그 DB(`DATABASE`)와 서버 전체(`GLOBAL`)에 준 테이블 권한도 |
| `objectSource` | `sessionId`, `schema`, `name`, `type`?(PROCEDURE, FUNCTION, PACKAGE, PACKAGE BODY, TRIGGER, TYPE, TYPE BODY, VIEW, MATERIALIZED VIEW, EVENT) | `schema`, `name`, `type`, `script`: 그 루틴을 고쳐 다시 실행할 문장(뷰·구체화 뷰는 F4 DDL과 같은 글, MySQL·MariaDB 이벤트는 `SHOW CREATE EVENT`). Oracle·Tibero는 `ALL_SOURCE` 그대로에 스키마를 붙인 `CREATE OR REPLACE … /`(패키지·타입은 명세와 본문, 꺼 둔 트리거는 `ALTER TRIGGER … DISABLE;`도), PostgreSQL은 `pg_get_functiondef`, MariaDB는 `CREATE OR REPLACE`로 바꾼 `SHOW CREATE`, MySQL은 `DROP … IF EXISTS` 뒤에 `SHOW CREATE`(루틴은 `DELIMITER $$`로 감쌈) |
| `compileErrors` | `sessionId`, `schema`, `name`, `types`?(ALL_ERRORS.TYPE 목록, 없으면 모두) | `errors: [{type, line, position, text, warning}]`. Oracle·Tibero만 (`ALL_ERRORS`, `warning`은 PLW- 경고) |
| `invalidObjects` | `sessionId`, `schema`?(없으면 Oracle이 관리하는 스키마를 뺀 모든 스키마) | `objects: [{schema, name, type, lastDdl, errors(오류 수)}]`, `dictionary`(DBA 또는 ALL: `DBA_OBJECTS`를 읽을 수 없으면 `ALL_OBJECTS`), `truncated`(1만 개 초과), `elapsedMs`. Oracle·Tibero만 |
| `compileObject` | `sessionId`, `schema`, `name`, `type` | `sql`(실행한 `ALTER … COMPILE`, 패키지·타입은 명세와 본문을 함께, `PACKAGE BODY`·`TYPE BODY`는 `COMPILE BODY`, PUBLIC 시노님은 `ALTER PUBLIC SYNONYM`), `status`(VALID·INVALID), `errors`(위와 같은 모양). 컴파일 오류가 있어도 성공으로 돌려준다. Oracle·Tibero만 |
| `searchSource` | `sessionId`, `text`, `schema`?(없으면 모든 스키마), `matchCase`?, `wholeWord`?(글자·숫자·`_`·`$`·`#`가 이어지지 않는 자리만), `types`?(PROCEDURE, FUNCTION, PACKAGE, PACKAGE BODY, TRIGGER, TYPE, TYPE BODY, VIEW, MATERIALIZED VIEW, EVENT 중, 없으면 모두), `maxMatches`?(기본 2000, 1~20000) | `matches: [{schema, name, type, line, column, text}]`(줄·칸은 1부터, 저장된 소스의 줄: Oracle·Tibero는 `ALL_SOURCE.LINE`, 패키지·타입 본문은 본문부터, PostgreSQL 함수는 본문 안, 뷰는 정의 안. 400자를 넘는 줄은 찾은 자리 앞뒤만 `…`로), `objects`(찾은 객체 수), `truncated`, `cancelled`(취소하면 찾은 데까지), `dictionary`(Oracle·Tibero의 DBA 또는 ALL), `elapsedMs`. `cancel`로 멈춘다 |
| `parameters` | `sessionId` | `parameters: [{name, value, defaultValue, isDefault, changeable, kind, unit, category, source, description, pendingRestart, …}]`(이름순, `changeable`은 session·immediate·deferred·reload·restart·readonly, `kind`는 boolean·integer·real·string·enum·list, DB마다 `spfileValue`·`min`·`max`·`values`·`persisted` 등을 덧붙임), `source`(읽은 곳), `version`, `notes`. Oracle `V$SYSTEM_PARAMETER`(없으면 `V$PARAMETER`·Tibero `V$PARAMETERS`·`NLS_DATABASE_PARAMETERS`)·`V$SPPARAMETER`, PostgreSQL `pg_settings`(값은 단위를 붙여 `128MB`처럼), MySQL `SHOW GLOBAL VARIABLES`·`performance_schema.variables_info`, MariaDB `information_schema.SYSTEM_VARIABLES` |
| `statsTables` | `sessionId`, `schema` | `tables: [{name, rows, blocks, bytes, avgRowLength, sampleSize, lastAnalyzed, modifications, changedPercent, changedAt, stale, staleReason, locked, temporary, partitioned, partitions, stalePartitions, …}]`(`staleReason`은 never·modified·truncated·flag, PostgreSQL은 `liveRows`·`deadRows`·`lastManual`·`lastAuto`·`analyzeThreshold`, MySQL은 `engine`·`persistent`도), `dictionary`(Oracle DBA 또는 ALL), `notes` |
| `statsDetails` | `sessionId`, `schema`, `table` | `indexes: [{name, unique, primary, indexType, rows, distinctKeys, leafBlocks, levels, clusteringFactor, sampleSize, lastAnalyzed, stale, locked, …}]`, `columns: [{name, dataType, distinct, nulls, nullFraction, density, buckets, histogram, avgLength, correlation, sampleSize, lastAnalyzed}]`(컬럼 순서), `partitions`, `notes` |
| `jobs` | `sessionId`, `includeSystem`?(Oracle 시스템 스키마의 작업도, 기본 false) | `jobs: [{kind, id, owner, name, enabled, state, jobType, schedule, start, lastStart, lastDuration, lastStatus, lastError, nextRun, runs, failures, action, comments, …}]`(`kind`는 scheduler·dbms_job·pg_cron·pgagent·event, `lastStatus`는 succeeded·failed·running·stopped 등, 시간은 `yyyy-MM-dd HH:mm:ss`), `notes`(pg_cron이 없음, `event_scheduler`가 꺼짐 등) |
| `healthCheck` | `sessionId`, `schema`, `checks`?(점검 id 목록, 없으면 모두: invalid_objects·unusable_indexes·failed_jobs·backups·archive_space·replication·tablespace_full·sequence_limit·xid_wraparound·fk_without_index·no_primary_key·stale_statistics·disabled·risky_settings·duplicate_index·unused_index·dead_rows) | `checks: [{id, applicable, severity, items: [{severity, schema, object, name, type, columns, value, limit, percent, reason, info, related, fix, parameter}], truncated, notes, error, elapsedMs}]`(`parameter`는 설정으로 고칠 때 그 파라미터 이름, 복제 항목은 `value`가 지연 초·`limit`이 뒤처진 바이트, `severity`는 error·warning·info, `applicable`이 false면 이 DB에 없는 점검이고 `notes`에 까닭, `error`는 그 점검만 실패, 작업·테이블스페이스·설정은 DB 전체, 점검마다 1000개까지) |
| `jobRuns` | `sessionId`, `kind`, `jobId`, `limit`?(기본 100, 1~1000) | `runs: [{start, end, duration, status, error, message}]`(최근 것부터, `duration`은 초), `notes`(MySQL·MariaDB 이벤트는 실행 기록이 없음 등) |
| `monitorSessions` | `sessionId` | `sessions: [{id, user, status, active, seconds, wait, idleWait, blockedBy: [id], database, client, osUser, program, module, sql, sqlId, sqlIsPrevious, logonTime, transactionSeconds, background, self}]`, `notes`(권한이 모자라 일부만 보일 때), `elapsedMs`. `id`는 종료할 때 쓰는 값(Oracle·Tibero `SID,SERIAL#`, PostgreSQL pid, MySQL·MariaDB 연결 id), `seconds`는 지금 상태로 지낸 시간(실행 중이면 실행 시간, 아니면 쉰 시간), `self`는 이 요청을 처리한 세션. Oracle `V$SESSION`·`V$SQLAREA`·`V$TRANSACTION`, PostgreSQL `pg_stat_activity`·`pg_blocking_pids`, MySQL·MariaDB processlist·`INNODB_TRX`·락 대기 뷰 |
| `monitorLocks` | `sessionId` | `waits: [{waiterId, waiterUser, waiterSeconds, waiterSql, waitEvent, lock, object, blockerId, blockerUser, blockerStatus, blockerSeconds, blockerSql}]`(기다리는 세션과 막는 세션 한 쌍씩), `held: [{id, user, object, mode, status, seconds, detail}]`(Oracle 잠긴 객체, PostgreSQL 이 DB의 AccessShareLock보다 센 테이블 락, MySQL InnoDB 테이블 락, MariaDB 락을 잡은 트랜잭션), `errors: {구역: 글}`, `elapsedMs` |
| `monitorSpace` | `sessionId` | `tablespaces: [{name, type, status, allocatedBytes, usedBytes, freeBytes, maxBytes, autoextend, files, location}]`(Oracle·Tibero `DBA_*`, PostgreSQL `pg_tablespace`, MySQL 공용 InnoDB 테이블스페이스, MariaDB는 빈 목록), `databases: [{name, bytes, ...}]`(Oracle은 DB 하나: 데이터·임시 파일·리두 로그, PostgreSQL DB별, MySQL·MariaDB 스키마별), `objects: [{schema, name, type, bytes, dataBytes, indexBytes, rows, tablespace, parts}]`(큰 것 50개), `errors`, `elapsedMs` |
| `monitorTopSql` | `sessionId`, `orderBy`(elapsed·cpu·reads·diskReads·executions·rows·avgElapsed, 기본 elapsed), `limit`(기본 50, 최대 500), `excludeSystem`(Oracle·MySQL, 기본 true), `allDatabases`(PostgreSQL, 기본 false), `contains`?(글에 든 말), `sqlId`?(있으면 다른 조건은 무시) | `statements: [{id, sqlId, child, sql, sample, normalized, kind, schema, user, database, module, executions, elapsedMs, avgElapsedMs, maxElapsedMs, cpuMs, ioWaitMs, lockWaitMs, concurrencyWaitMs, clusterWaitMs, logicalReads, physicalReads, rowsExamined, rows, planHash, plans, versions, parseCalls, sorts, sortRows, tempWrites, tmpDiskTables, noIndexUsed, planMs, firstSeen, lastActive, share, overflow}]`(DB가 쌓아 둔 누적 값, 순위대로), `available`(통계를 읽을 수 있음), `setup`·`setupSql`(켜는 법: pg_stat_statements, performance_schema), `since`, `orderBy`(실제로 쓴 기준), `notes`, `elapsedMs`. Oracle `V$SQLAREA`(`sqlId`면 `V$SQL` 자식 커서마다), PostgreSQL `pg_stat_statements`, MySQL·MariaDB `events_statements_summary_by_digest`. `share`는 정렬 기준에서 이 문장이 차지하는 몫(0~1) |
| `monitorSqlPlan` | `sessionId`, Oracle: `sqlId`, `child`?, PostgreSQL: `sql`, `database`?, MySQL: `sql`(예시 문장), `schema`? | `text`(계획 글), `plans: [{planHash, child, children, executions, elapsedMs, avgElapsedMs, lastActive, text, columns, nodes}]`(Oracle 계획 해시마다, 많이 쓴 것 5개. `columns`·`nodes`는 `V$SQL_PLAN`의 단계로 `explain`의 예상 계획과 같은 모양, 계획 비교에 쓴다. 읽지 못하면 없음), `found`. Oracle `DBMS_XPLAN.DISPLAY_CURSOR(sql_id, child, 'TYPICAL +PEEKED_BINDS')`, PostgreSQL `EXPLAIN`(`$1`이 있으면 `PREPARE` 후 `plan_cache_mode = force_generic_plan`으로 `EXPLAIN EXECUTE`), MySQL `EXPLAIN FORMAT=TREE`. EXPLAIN은 계획을 볼 수 있는 문장 하나만 받고 읽기 전용 트랜잭션(MySQL DML은 그냥 트랜잭션)에서 하고 되돌린다 |
| `monitorSqlBinds` | `sessionId`, `sqlId`, `child`? | Oracle·Tibero: `found`, `sqlId`, `child`, `sql`(전문), `schema`(파싱한 스키마), `planHash`, `lastActive`, `binds: [{name, position, dataType, value, known, source(captured·peeked), capturedAt}]`, `notes`. `V$SQL_BIND_CAPTURE`(자식을 주지 않으면 가장 최근에 잡은 자식), 잡지 못한 자리는 `V$SQL_PLAN.OTHER_XML`의 peeked 바인드 |
| `killSession` | `sessionId`, `targetId`(위 `id`), `cancelQuery`(기본 false) | `sql`(실행한 문장). 세션 끊기: Oracle `ALTER SYSTEM KILL SESSION '…' IMMEDIATE`, Tibero `ALTER SYSTEM KILL SESSION (…)`, PostgreSQL `pg_terminate_backend`, MySQL·MariaDB `KILL CONNECTION`. `cancelQuery`면 실행 중인 문장만: Oracle `ALTER SYSTEM CANCEL SQL`(18c+), PostgreSQL `pg_cancel_backend`, MySQL·MariaDB `KILL QUERY` (Tibero는 안 됨). id 형식이 맞지 않으면 실행하지 않는다 |
| `metaSchemas` | `sessionId` | `names`(정렬된 스키마 이름, MySQL·MariaDB는 데이터베이스), `current`(지금 접속한 스키마) |
| `metaDatabases` | `sessionId` | `names`(같은 서버에서 접속할 수 있는 데이터베이스, 템플릿 제외), `current`(지금 접속한 데이터베이스). PostgreSQL만, 다른 DB는 빈 목록. PostgreSQL은 세션 안에서 데이터베이스를 바꿀 수 없어서 앱이 그 데이터베이스로 새로 접속한다 |
| `metaObjects` | `sessionId`, `schema` | `objects`: `name`, `type`(드라이버가 주는 TABLE, VIEW, ... 와 FUNCTION, PROCEDURE. Oracle·Tibero는 `ALL_OBJECTS`의 PACKAGE, TRIGGER, TYPE도), `remarks`, `invalid`?(Oracle·Tibero에서 INVALID인 객체. 패키지·타입은 본문이 INVALID여도) / `truncated`(2만 개 초과) |
| `metaColumns` | `sessionId`, `schema`, `table` | `columns`: `name`, `type`(예: `VARCHAR2(40)`, `NUMBER(10,2)`), `nullable`, `primaryKey`, `default`, `remarks` |

연결 설정: `type`(oracle, tibero, mariadb, mysql, postgres), `url`, `user`, `password`, `driverPath`?, `driverClass`?, `autoCommit`, `readOnly`, `connectTimeoutSec`, `initSql`(문장 배열), `schema`?(접속 직후 `setSchema`처럼 바꿀 스키마. PostgreSQL 수동 커밋이면 바로 커밋해서 롤백해도 돌아가지 않게 한다).

실행 결과:

- 결과 집합: `kind: "resultSet"`, `columns: [{name, typeName, numeric}]`, `rows: [[값...]]`, `hasMore`, `cursorId`(남은 행이 있을 때)
- 그 밖: `kind: "update"`, `updateCount`, `inTransaction`?(Oracle 수동 커밋에서 INSERT·UPDATE·DELETE·MERGE가 아닌 문장 뒤에 DB에 물은 값: 트랜잭션이 열려 있으면 true. 앱은 이 값이 있으면 문장 글로 짐작하지 않고 "커밋 안 된 변경"을 이 값으로 표시한다)
- 공통: `elapsedMs`(전체), `executeMs`(문장 실행까지. 나머지는 첫 페이지를 읽은 시간), `warnings`(SQLWarning, PostgreSQL NOTICE 등), `output`(Oracle·Tibero의 DBMS_OUTPUT)
- `compiled`?(Oracle·Tibero): 성공한 문장이 PL/SQL 객체를 만들었거나(`CREATE [OR REPLACE] PROCEDURE·FUNCTION·PACKAGE [BODY]·TRIGGER·TYPE [BODY]·VIEW …`) 다시 컴파일했으면(`ALTER … COMPILE`) `{schema, name, type, status, errors: [{type, line, position, text, warning, offset?}]}`. `line`·`position`은 `ALL_ERRORS` 그대로(저장된 소스 기준: 종류 낱말이 있는 줄이 1번 줄, 트리거는 본문 블록의 DECLARE·BEGIN 줄)이고, `offset`은 그 자리를 `sql` 안의 글자 위치(0부터)로 바꾼 값(CREATE 문장만). 이때 오는 경고 ORA-17110은 `warnings`에서 뺀다

DESC (`execute`의 `sql`이 `DESC[RIBE] [schema.]object`일 때): SQL*Plus·psql의 클라이언트 명령이라 Oracle·Tibero·PostgreSQL 서버는 모른다. 엔진이 서버로 보내지 않고 딕셔너리를 조회해 결과 집합(`hasMore: false`, 커서 없음)으로 돌려준다. MySQL·MariaDB의 DESC는 서버 SQL이라 그대로 보낸다.

- Oracle·Tibero: 테이블·뷰·구체화 뷰는 `Name`, `Null?`, `Type`(SQL*Plus 표기, 예: `VARCHAR2(20 CHAR)`, `NUMBER(9,2)`), `Comment` (`ALL_TAB_COLUMNS`, `ALL_COL_COMMENTS`). 프로시저·함수는 `Argument`, `Type`, `In/Out`(반환값은 `RETURN`), `Default?`, 패키지는 앞에 `Subprogram`, `Overload`를 붙인다 (`ALL_ARGUMENTS`). 객체 타입은 속성(`ALL_TYPE_ATTRS`), 컬렉션 타입은 요소 타입(`ALL_COLL_TYPES`). 스키마가 없으면 현재 스키마 → 자기 시노님 → PUBLIC 시노님 순서로 찾고 시노님은 끝까지 따라간다 (DB 링크 시노님은 지원하지 않음)
- PostgreSQL: 테이블·뷰·구체화 뷰·외부 테이블·복합 타입은 `Name`, `Null?`, `Type`(`format_type`), `Default`(IDENTITY, 생성 컬럼 포함), `Comment`. 없으면 함수·프로시저를 오버로드마다 `Function`, `Arguments`, `Returns`, `Kind`로. 스키마가 없으면 search_path에서 보이는 객체 (psql `\d`와 같음). 트랜잭션 중이면 세이브포인트 안에서 조회해 실패해도 트랜잭션이 막히지 않는다
- 딕셔너리 컬럼은 DB 버전마다 달라서 있는 컬럼만 골라 조회한다

DDL (`ddl`): 객체 본문에 코멘트, 인덱스, 트리거, 그 객체를 가리키는 시노님, 권한 부여를 구역별 주석과 함께 붙인다. 따옴표로 감싸지 않은 이름은 DB 규칙에 맞춘다(Oracle 대문자, PostgreSQL 소문자, MySQL은 대소문자 무시).

- Oracle·Tibero: `DBMS_METADATA.GET_DDL`과 `GET_DEPENDENT_DDL`(COMMENT, INDEX, TRIGGER, OBJECT_GRANT), 시노님은 `ALL_SYNONYMS`에서 만든다. 권한이 없거나 지원하지 않으면 `ALL_TAB_COLUMNS`(JDBC), `ALL_VIEWS`, `ALL_SOURCE`, `ALL_TAB_COMMENTS`, `ALL_COL_COMMENTS`, `ALL_TAB_PRIVS`로 직접 만든다. 이름이 객체가 아니면 시노님(자기 스키마 → PUBLIC)으로 보고 가리키는 객체를 보여 준다
- MySQL·MariaDB: `SHOW CREATE TABLE/VIEW/PROCEDURE/FUNCTION/TRIGGER`(루틴·트리거는 `DELIMITER $$`로 감쌈), `information_schema.TABLE_PRIVILEGES`
- PostgreSQL: 카탈로그로 직접 만든다 (컬럼·기본값·IDENTITY, 제약 조건, 인덱스, 소유자, 코멘트, 권한, 트리거, 뷰·구체화 뷰·시퀀스·함수)
- 그 밖: JDBC 메타데이터 (컬럼, 기본 키, 인덱스, 코멘트, 권한, INFORMATION_SCHEMA.SYNONYMS)

실행 계획 (`explain`):

- `columns`: 표 머리글, `nodes: [{id, parent, cells, object}]`(`parent`가 -1이면 맨 위), `text`(DB 고유 형식의 계획 글, 없을 수 있음), `elapsedMs`
- `object`: 그 단계가 읽는 객체 `{schema, name, type, index}` 또는 null. Oracle·Tibero는 `OBJECT_OWNER`·`OBJECT_NAME`·`OBJECT_TYPE`(TABLE, INDEX), PostgreSQL은 `Relation Name`(+`Index Name`) 또는 `Index Name`만(Bitmap Index Scan), MySQL·MariaDB는 `table`과 `key`(`table`은 문장에 쓴 별칭이라 문장의 FROM·JOIN에서 찾은 실제 테이블과 스키마로 바꾼다. `<derived2>` 같은 임시 결과는 제외)
- Oracle·Tibero: `EXPLAIN PLAN SET STATEMENT_ID = ... FOR`로 PLAN_TABLE에 넣고 읽은 뒤 지운다. Oracle은 `DBMS_XPLAN.DISPLAY` 글도 함께
- PostgreSQL: `EXPLAIN (FORMAT JSON)`을 트리로, 기본 `EXPLAIN` 글도 함께
- MySQL·MariaDB와 그 밖: `EXPLAIN` 결과 표 그대로 (MySQL 8은 `EXPLAIN FORMAT=TREE` 글도 함께). 결과가 한 컬럼뿐이면 글로 준다

실제 실행 계획 (`explain`에 `actual: true`):

- 문장을 실제로 실행한다. SELECT·WITH·VALUES·TABLE과 INSERT·UPDATE·DELETE·MERGE·REPLACE만 받고 나머지는 실행하지 않고 오류로 돌려준다
- 트랜잭션 안에서 실행하고 되돌린다. 자동 커밋이면 잠시 꺼서 전부 되돌리고 다시 켜며, 수동 커밋이면 세이브포인트까지만 되돌려 그 전의 변경은 남긴다
- 예상 계획의 모양에 더해 `actual: true`, `rolledBack`(DML이라 변경을 되돌렸음), `resultRows`(돌려준 행 수, Oracle은 바꾼 행 수도. 모르면 없음), `executionMs`(double), `planningMs`(PostgreSQL)
- `actualRowsColumn`: 실제 행 수 컬럼 이름. 노드의 `rows: {estimated, actual}`(반복 전체 기준)로 앱이 예상과 크게 다른 단계를 칠한다
- `textFirst`: 트리보다 글을 먼저 보인다 (Oracle 실제 계획. `DISPLAY_CURSOR`가 실패하면 그 이유를 글로 주고 false)
- Oracle: 권한(`V$SESSION`, `V$SQL_PLAN_STATISTICS_ALL` 읽기)을 먼저 확인하고, `STATISTICS_LEVEL=ALL`로 실행해 결과 행을 모두 읽은 뒤 `V$SESSION.PREV_SQL_ID`로 커서를 찾는다. 트리는 `V$SQL_PLAN_STATISTICS_ALL`에서 `ALLSTATS LAST`와 같은 값(Starts, E-Rows, A-Rows, A-Time, Buffers, Reads, Writes, OMem, 1Mem, Used-Mem, Used-Tmp. 작업 영역 크기는 바이트라 `DISPLAY_CURSOR`처럼 K·M·G로 줄인다), 글은 `DBMS_XPLAN.DISPLAY_CURSOR(.., 'ADVANCED ALLSTATS LAST')`(Outline Data, Peeked Binds, Column Projection 등 포함. 앱은 글을 먼저 보인다). `STATISTICS_LEVEL`은 원래 값으로 돌린다
- PostgreSQL: `EXPLAIN (ANALYZE, BUFFERS, FORMAT JSON)` (실제 행 수·시간은 반복 횟수를 곱한 전체, 버퍼, Rows Removed by Filter 등)
- MySQL: `EXPLAIN ANALYZE`의 트리 글을 단계별로 나눈다 (예상 행 수, 실제 행 수, 반복, 시간, 비용). 글도 함께
- MariaDB: `ANALYZE` 결과 표 (`r_rows`, `r_filtered`)
- 그 밖(H2 등): `EXPLAIN ANALYZE` 글. Tibero는 아직 지원하지 않는다

값: 정수 → 정수(MySQL·MariaDB BIGINT UNSIGNED가 정수 범위를 넘으면 문자열), 실수 → double, 불리언(MySQL·MariaDB BIT(n>1)은 `10100101` 같은 0·1 문자열, YEAR는 정수), NULL, NUMERIC/DECIMAL → 문자열(정밀도 유지), 날짜·시간 → `yyyy-MM-dd HH:mm:ss[.f]` 문자열, 바이너리 → 바이트열(최대 64KB), 긴 문자열·CLOB → 최대 64K 글자.

## 동시성

- 엔진은 읽기 스레드 하나가 요청을 받아 나눠 준다.
- 세션마다 전용 스레드가 있어서 한 세션의 작업은 순서대로, 세션끼리는 동시에 실행된다.
- `cancel`은 읽기 스레드에서 바로 `Statement.cancel()`을 부른다.

## 이후 검토

결과가 아주 큰 경우 CBOR 행 배열이 병목이 되면 Arrow IPC 같은 컬럼 단위 형식을 검토한다.
