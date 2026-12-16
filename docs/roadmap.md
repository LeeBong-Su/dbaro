# 개선 계획

해야 할 일과 진행 상황. 끝낸 항목은 `[x]`로 표시하고 어떻게 했는지 한 줄 남긴다.

## 우선개선

- [x] 연결을 고르면 바로 DB에 연결
  연결 창을 열면(연결 선택 창, 점프 목록, 시작할 때 다시 열기) 지금 탭이 곧바로 접속하고 탐색기도 펼친다. 다른 탭은 고를 때 접속, 접속 중에 실행하면 접속 뒤 실행. 비밀번호 입력을 취소하거나 실패하면 다시 실행할 때까지 묻지 않는다.
- [x] Oracle 스키마 바꾸기 (목록에서 고르기)
  탭 위 연결 정보 막대의 Schema 목록 → 엔진 `setSchema`(Oracle·Tibero `ALTER SESSION SET CURRENT_SCHEMA`, PostgreSQL `search_path`, MySQL `USE`). 직접 실행한 문장도 반영, 탭마다 기억해서 다시 접속·재시작해도 적용. 자동완성·DDL·테이블 상세·계획 객체 정보도 그 스키마 기준(`currentSchema`).
- [x] CLI 함께 쓰기 (GUI와 CLI 병행)
  `dbaro-cli`: GUI와 같은 연결·비밀번호·실행 기록. 인자·파일·파이프·대화형(`\schema`, `\format`, `\gui` 등), 표(한글 폭 맞춤)·CSV·TSV·JSON, `-o` 파일, Ctrl+C 취소, `--gui`로 GUI 창 열기. 배포 스크립트에 포함.
- [x] 두 번 클릭한 단어와 같은 단어를 모두 표시
  찾기로 찾은 것처럼 같은 단어(대소문자 무시, 단어 단위, `$`·Oracle `#` 포함)를 칠하고 상태 표시줄에 개수. 선택이 바뀌거나 Esc면 지운다.
- [x] Log 창 비우기
  Log·Output 오른쪽 클릭 → Clear.
- [x] 탐색기에서 쿼리 탭으로 끌어다 놓으면 이름이 들어가게
  놓은 자리에 `스키마.이름`(필요하면 따옴표)이 들어가고 에디터로 초점이 옮겨 간다.
- [x] 탐색기에서 여러 객체를 함께 골라 끌어다 놓거나 이름 복사
  Ctrl·Shift+클릭, 트리 순서로 `, `로 잇는다. Ctrl+C, 오른쪽 클릭 Copy N Names·Insert N Names into Editor.
- [x] 예상 실행 계획 트리에서 오퍼레이션을 누르면 쓰인 객체 정보(테이블·인덱스)를 별도 창으로
  엔진이 계획 단계마다 객체를 알려 주고(`object`), `planObject`가 인덱스→테이블, 인덱스·컬럼·통계를 준다. 쓴 인덱스는 칠하고 그 컬럼은 굵게. 창은 하나를 계속 쓰고 Table Details로 이어 간다.
- [x] 예상 실행 계획 트리의 줄 높이를 조금 더 크게
  줄 위아래 여백 4px.
- [x] Oracle 예상 계획을 SYS.PLAN_TABLE$로 (DELETE 없이)
  `EXPLAIN PLAN SET STATEMENT_ID = 'DBARO<시각><순번>' INTO SYS.PLAN_TABLE$`, 읽기도 `DBMS_XPLAN.DISPLAY('SYS.PLAN_TABLE$', ...)`. PUBLIC에 열린 세션 임시 표라 지우지 않는다(세션이 끝나면 사라짐). 스키마에 예전 형식의 개인 PLAN_TABLE이 있어도 쓰지 않고, DELETE를 막거나 기록하는 접근 제어에도 걸리지 않는다. 그 표를 막아 둔 DB(ORA-00942·01031)와 Tibero는 예전처럼 PLAN_TABLE에 넣고 지운다.
- [x] CLI를 GUI 안에서 탭으로
  Alt+F12(File → New CLI Tab, 탐색기 연결 오른쪽 클릭). `dbaro-cli` 대화형과 같은 코드(`CliApp`, 비동기로 바꿈)를 GUI 엔진의 새 세션으로 돌린다. 터미널처럼 프롬프트 뒤에 바로 입력(지난 출력은 고칠 수 없음), 입력 기록, 여러 줄 붙여 넣기, Ctrl+C 취소, 형식·Stop·Clear, 실행 기록(F8)·위험 문장 확인·커밋 안 된 변경 확인은 쿼리 탭과 같다.

- [x] 탭 뒤로 가기 (Ctrl+Shift+Tab)
  창 단축키 Next Tab(Ctrl+Tab, Ctrl+PgDn)·Previous Tab(Ctrl+Shift+Tab, Ctrl+PgUp). 에디터가 Ctrl+Shift+Tab을 내어쓰기로 먹던 것을 고쳤다.
- [x] SQL 탭·CLI에서 Ctrl+마우스 휠로 글자 크기
  에디터·CLI 따로, 모든 탭에 바로 적용하고 다음 실행에도 유지.

- [x] CLI 탭: Ctrl+드래그 사각형 선택·복사, 지웠다 쓴 글자가 파란색이 되던 것, 커서는 입력 자리에만, 자르지 않고 모두 출력
  Alt+드래그도 사각형 선택. 창 안에서는 모든 행·긴 값 그대로(`\max`, `\width`로 제한), 명령줄 프로그램에 `--max-width`.

- [x] CLI에서 DBMS별 SQL 파일 실행
  DBMS별 스크립트 폴더(Database → Script Folders..., CLI 탭 Scripts, `\scripts`), `@파일명`·`@@`·`START`와 인자(`&1`), SQL*Plus 명령(PROMPT, SET ECHO/DEFINE, WHENEVER SQLERROR, DEFINE, EXEC, EXIT ...), 치환 변수, 오류 위치 `파일:줄`. MySQL `DELIMITER`. 명령줄 `-f`도 같다.
- [x] CLI에서 `\G`로 끝내면 세로(레코드) 보기 (MySQL처럼)
- [x] SQL*Plus로 쓰던 운영 스크립트 호환
  SET 줄여 쓰기(`SET HEAD`), `SET HEADING OFF`·`PAGESIZE 0`, `ACCEPT ... PROMPT/DEFAULT/HIDE`, `VARIABLE`·`PRINT`·`:바인드`(엔진 위치 바인드, PL/SQL은 OUT으로 돌려받음), 스크립트 오류는 기본 계속(`WHENEVER SQLERROR EXIT`, `--stop-on-error`).

- [x] 오래 걸리는 쿼리·F4 DDL·테이블 상세를 기다리는 동안 SQL 탭에 표시
  0.4초가 넘으면 결과 영역에 카드(돌아가는 원호, 하는 일, 문장, 흐르는 시간, Cancel. 결과는 흐리게, Log·Output은 오른쪽 위에 작게), 탭 아이콘에 돌아가는 원호, F4는 에디터 오른쪽 위 알림.

- [x] 연결 선택 창 목록: 컬럼별 정렬, 너비·순서 바꾸기, 그 상태 저장
  머리글을 누르면 오름 → 내림 → 최근 순(대소문자 무시, 숫자는 크기대로, 환경은 개발 → 운영 순). 같은 값은 최근 순서 유지. 끌어서 순서·너비 변경(이름 컬럼도), 머리글 오른쪽 클릭 Reset Columns. 설정 `launcher/columns`에 저장, 시작할 때는 정렬과 상관없이 마지막에 연 연결을 고른다.

- [x] PostgreSQL 쿼리 탭에서 데이터베이스 바꾸기
  연결 정보 막대의 Database 목록(엔진 `metaDatabases`). 세션 안에서는 못 바꿔서 그 탭만 그 DB로 다시 접속한다(커밋 안 된 변경은 먼저 확인). 탭마다 기억해서 다시 켜도 유지, 자동완성·스키마 목록·DDL·테이블 상세는 그 탭의 DB, 탐색기·새 탭·CLI 탭은 지금 탭의 DB를 따른다. 개발용 두 번째 DB `dbaro_archive`(`dev/seed/postgres/02-archive-db.sql`).

- [x] 세션·락 모니터, 세션 종료
  Database → Session Monitor(Ctrl+Alt+M)·Lock Waits. 모니터 탭이 자기 세션으로 세션 목록(대기, 막힌·막는 세션 색, 실행 중·마지막 SQL, 트랜잭션 시간)과 락 대기 트리·잡힌 락을 5초마다 읽는다. Kill Session·Cancel Statement(확인, 운영 경고, 읽기 전용이면 막음). Oracle `V$SESSION`, PostgreSQL `pg_stat_activity`·`pg_blocking_pids`, MySQL `data_lock_waits`, MariaDB `INNODB_LOCK_WAITS`. 권한이 모자라면 무엇이 필요한지 알린다. Tibero는 같은 이름의 뷰로 맞췄지만 확인하지 못했다.
- [x] 테이블스페이스·DB 크기 사용량
  Database → Space Usage. 테이블스페이스 사용률 막대(할당 대비, 자동 확장이면 최대 대비도), DB·스키마 크기, 큰 테이블·세그먼트 50개. Oracle `DBA_DATA_FILES`·`DBA_FREE_SPACE`·`DBA_SEGMENTS`, PostgreSQL `pg_database_size`·`pg_total_relation_size`, MySQL `information_schema.FILES`·`TABLES`.
- [x] Top SQL 모니터, SQL_ID로 찾기 (Oracle은 SQL과 바인드 변수 값을 쿼리 탭에)
  Database → Top SQL (모니터 탭의 Top SQL 페이지). 경과 시간·CPU·읽기(Oracle buffer gets, PostgreSQL shared 블록, MySQL 살펴본 행)·디스크 읽기·실행 횟수·행 수·한 번 실행 시간으로 상위 20~200개, 전체에서 차지하는 몫 막대, 시스템 스키마 빼기(PostgreSQL은 모든 DB), 글로 찾기(MySQL 다이제스트는 공백·백틱·`<>`와 `!=` 차이 무시), SQL ID(Oracle SQL_ID는 자식 커서마다, PostgreSQL queryid, MySQL digest)로 찾기. 아래에 통계(대기, 계획 해시, 처음·마지막 실행)와 전문, Plan 탭에 계획: Oracle은 공유 풀 커서의 `DBMS_XPLAN.DISPLAY_CURSOR`를 계획 해시마다(계획이 여럿이면 Plans 칸에 표시, peeked 바인드 포함), PostgreSQL은 `$1`을 둔 채 일반 계획(PREPARE + `plan_cache_mode = force_generic_plan`, 12+), MySQL은 값이 든 예시 문장의 `EXPLAIN FORMAT=TREE`(읽기 전용 트랜잭션, 문장 하나만, 되돌림). SQL ID를 누르면 새 쿼리 탭에 연다: Oracle은 전문과 `V$SQL_BIND_CAPTURE`(없으면 계획의 peeked 바인드) 값을 맨 위 주석으로 보이고 그 탭의 바인드 값으로 넣어 탭 오른쪽 바인드 변수 패널에 그 값을 바로 보이고 실행할 때 채우며, 탭은 그 SQL을 파싱한 스키마로 바꾼다. 세션 모니터의 Oracle 세션에서 오른쪽 클릭 Show SQL_ID in Top SQL. Oracle `V$SQLAREA`·`V$SQL`, PostgreSQL `pg_stat_statements`(없으면 켜는 법과 SQL을 보인다), MySQL·MariaDB `performance_schema.events_statements_summary_by_digest`(꺼져 있으면 설정을 보인다, 권한이 없으면 필요한 GRANT). AWR(`DBA_HIST_*`)은 Diagnostics Pack 라이선스가 있어야 해서 읽지 않는다. 엔진 테스트로 네 DB에서 순위·찾기·계획·바인드를 확인했다.
- [x] 바인드 변수 값을 SQL 탭 오른쪽 패널에서 받기 (따로 뜨던 창 대신)
  실행(Ctrl+Enter, F5)·실행 계획(Ctrl+E, Alt+X) 전에 바인드 변수가 있으면 에디터 오른쪽에 패널이 열려 값을 기다린다(결과 영역은 전체 너비 그대로). Enter·Ctrl+Enter·Execute(계획이면 Explain)로 이어서 실행하고, Esc·Cancel은 실행하지 않는다. 기다리는 동안 SQL을 고치면 실행하지 않고 다시 실행하게 한다(문장 위치가 어긋나므로). 실행한 뒤에도 넣은 값을 보이고, 다음 실행에는 그 탭 패널에 넣었던 값(고치다 만 값도) → 탭의 값(SQL_ID) → 앱 전체에서 마지막에 넣은 값 순으로 채운다. × 로 닫아도 다음에 바인드 변수가 있으면 다시 열리고, 너비는 기억한다.
- [x] Ctrl+W로 SQL 탭·CLI 탭 닫기, 연결 선택 창 Esc로 닫기
  Close Tab이 Qt 표준 키 하나(Windows에서는 Ctrl+F4만)였던 것을 Ctrl+W와 플랫폼 키(Ctrl+F4)를 모두 받게 했다. 연결 선택 창은 Esc가 검색어를 먼저 지우고, 비어 있으면 닫기 단추처럼 닫는다.
- [x] SQL 탭에서 고른 글자를 대문자·소문자로 (오른쪽 클릭 메뉴)
  오른쪽 클릭 메뉴의 To Uppercase(Ctrl+Shift+U)·To Lowercase(Ctrl+Shift+L). 여러 줄, 세로(블록) 선택도 되고, 바꾼 글자는 고른 채로 남아 바로 반대로 바꿀 수 있다. 실행 취소 한 번에 되돌아간다. 고른 것이 없거나 읽기 전용이면 쓸 수 없다.
- [x] 한국어 화면 (기본은 영어)
  메뉴·창·메시지·툴팁 약 1,300개 글을 한국어로(Qt Linguist `app/translations/dbaro_ko.ts`, Qt 기본 창·메뉴는 qtbase_ko). 기본은 영어이고 Windows 언어를 따르지 않는다. View → Language(English, 한국어)에서 바꾸면 다음 실행부터 쓴다. MSI 설치 화면은 영어로 바꾸고, 중간에 DBaro 화면 언어(English 기본, Korean)를 고르게 했다(`UILANGUAGE=ko`). dbaro-cli 출력, AI에게 돌려주는 도구 결과, MCP 서버 글, 엔진 오류 메시지는 영어 그대로다.
- [x] DB 접근 제어 솔루션(Chakra Max 등)의 접속 단추로 DBaro 바로 접속 (`dbaro.exe --connect ...`)
  넘어온 접속 정보와 같은 DB·계정의 저장된 연결이 있으면 그 연결로, 없으면 새로 저장(비밀번호는 저장하지 않음)해서 바로 접속한다. 서비스 이름처럼 꼭 필요한 값이 없으면 연결 편집 창에서 채운다. Chakra Max 실행 인자 예는 README에 있다. Oracle sysdba·sysoper 접속은 아직 없다. 게이트웨이가 SSL 없이 중계하는 MySQL 8(caching_sha2_password)은 서버 로그인 캐시가 비면 "Public Key Retrieval is not allowed"로 접속하지 못하던 것을 MySQL·MariaDB 드라이버 모두 `allowPublicKeyRetrieval`로 서버 공개 키를 받아 접속하게 했다 (엔진 테스트: FLUSH PRIVILEGES 뒤 sslMode=DISABLED 로그인).
- [x] IP로 적은 MySQL 접속이 사내망에서 시간 초과로 실패하던 것 (MySQL 드라이버 8.4.0 → 9.7.0)
  Connector/J 8.4.0~9.1.0은 로그인한 뒤 서버 IP를 역방향 DNS로 조회한다(MySQL Bug #115586). 역방향 조회가 응답하지 않는 망에서는 조회가 15초쯤 걸려 DBaro의 접속 제한 시간(연결 시간 제한 + 5초)을 넘었다. MariaDB 드라이버는 이 조회를 하지 않아 같은 DB에 붙었다. 9.2.0부터는 OpenTelemetry를 쓸 때만 조회한다. 역방향 조회가 15초 걸리는 주소로 붙여 8.4.0은 15.6초, 9.7.0은 0.55초. 이미 받아 둔 8.4.0 jar는 쓰지 않고 첫 MySQL 연결 때 9.7.0을 새로 받는다(폐쇄망 jar 목록도 고침).
- [x] 맨 위에 여러 줄 `/* */` 주석이 있는 SQL*Plus 스크립트가 CLI에서 실행되지 않던 것
  한 줄씩 받는 CLI가 `/*` 줄만 보고 "주석뿐인 문장"이 끝났다고 여겨, 주석 안의 줄부터 다음 `;`까지를 한 문장으로 묶었다. 그래서 ACCEPT·VARIABLE·EXEC가 실행되지 않고 `&이름`을 따로 묻거나 "Bind variable ... not declared"로 실패했다. 이제 `SqlSplitter::split`이 닫히지 않은 `/*` 주석을 알려 주고, CLI는 주석이 닫힐 때까지 다음 줄을 명령이나 문장으로 보지 않는다(`dbaro_splitter_tests`, 개발용 Oracle에서 CRLF·탭 구분 스크립트로 확인).
- [x] 바인드 변수 패널에서 값을 넣고 Ctrl+E(Alt+X, F5)를 누르면 실행 계획 대신 패널만 다시 열리던 것
  패널은 Enter·Ctrl+Enter만 실행으로 받았고, 창의 Ctrl+E는 같은 패널을 다시 열어 값을 또 기다렸다. 이제 패널에서 값을 넣던 중(포커스가 패널 안)에 실행 단축키로 같은 변수를 다시 물으면(`BindPanel::askOrRun`) 넣던 값으로 바로 실행한다. 에디터에서 누르면 전처럼 값을 기다린다.
- [x] New Connection으로 연결 창을 연 뒤 다른 연결을 Duplicate하고 Save하면 "New connection: Service name is required"로 저장되지 않던 것
  창이 열리며 만든 빈 "New connection"도 저장할 때 검사했다. 이제 Add로 만들고 아무것도 넣지 않은 채 다른 연결로 옮겨 간 연결은 검사하지 않고 버린다. 빈 연결을 보고 있는 채로 Save하면 전처럼 무엇이 빠졌는지 알려 주고, 무엇이든 넣었으면 다른 연결로 옮겨 가도 검사한다(`dbaro_connection_dialog_tests`).
- [x] Oracle CLI에서 `EXEC :v := ...`로 바인드 변수에 값만 넣는 스크립트를 실행한 뒤 탭을 닫으면 "Uncommitted Changes"를 묻던 것
  CLI는 수동 커밋에서 EXEC·BEGIN·DECLARE·CALL로 시작하는 문장을 모두 데이터를 바꿨을 수 있다고 보고, 쿼리 탭은 반대로 INSERT·UPDATE·DELETE·MERGE만 보아 PL/SQL 안의 UPDATE를 놓쳤다(둘 다 글로 짐작). 이제 Oracle은 DML이 아닌 문장(PL/SQL 블록, DDL, COMMIT 등) 뒤에 엔진이 `DBMS_TRANSACTION.LOCAL_TRANSACTION_ID`로 트랜잭션이 열려 있는지 물어 `inTransaction`으로 돌려주고, CLI 탭·쿼리 탭은 그 값으로 표시한다. 값만 넣은 EXEC는 켜지 않고, PL/SQL 안에서 바꾸면 켜고, DDL은 Oracle이 커밋하므로 끈다. DML 뒤에는 묻지 않는다(스크립트의 DML마다 한 번 더 주고받지 않게). 다른 DB는 전과 같다(`RealDbTest.tellsWhetherATransactionIsOpenAfterPlSqlAndCommit`).
- [x] DB 연결이 끊긴 뒤 쿼리 탭·탐색기가 다시 접속하지 않던 것
  세션이 종료되거나(KILL, `pg_terminate_backend`), DB가 다시 켜지거나, 방화벽·DB의 유휴 시간 제한으로 연결이 끊겨도 쿼리 탭은 "연결됨" 그대로 실행할 때마다 오류만 냈고, 탐색기는 새로 고칠 방법도 F5도 없었다(F5는 창의 스크립트 실행). 이제 엔진이 끊긴 연결을 알아 오류에 `connectionLost`를 붙이고(JDBC 연결 예외, SQLState 08xxx·57P0x, 그 밖의 DB 오류 뒤에는 `isValid`로 확인), 15초 넘게 쉰 세션은 실행 전에 연결을 확인해 끊겼으면 실행하지 않고 `notRun`으로 알린다. 쿼리 탭은 같은 설정·지금 스키마·커밋 방식으로 저절로 다시 접속하고, 실행 전에 끊긴 것을 알았으면 그 문장을 그대로 실행한다. 실행 중에 끊긴 문장은 실행됐는지 모르므로 다시 보내지 않고 알린다(바꾸는 문장이면 확인하라고). 커밋하지 않은 변경이 있었으면 DB가 되돌렸다고 알리고 이어서 실행하지 않는다. 탐색기는 F5(오른쪽 클릭 Refresh)로 고른 항목을 새로 고치고(연결이면 그 연결의 캐시를 모두 비움), 메타데이터 세션이 끊겼으면 버리고 다시 접속해서 한 번 더 묻는다(`ServerTest.reportsLostConnections`·`checksIdleConnectionsBeforeRunning`, `dbaro_session_tests.reconnectAfterKill`·`explorerRefreshReconnects`: 실제 PostgreSQL·MySQL·MariaDB에서 세션을 끊고 확인).
- [x] MySQL·MariaDB `SHOW CREATE TABLE` 결과가 한 줄로 나오고 SQL 정렬도 되지 않던 것
  CLI 표는 값 안의 줄바꿈을 공백으로 바꿔 DDL이 한 줄로 길게 나왔고, 결과 표에서 칸 하나를 복사해도 줄바꿈이 공백이 되었다. SQL 정렬(Ctrl+Shift+F)은 DML만 정렬해 CREATE TABLE은 그대로 두었다. 이제 CLI 표는 여러 줄 값을 줄마다 표의 한 줄로 그리고 이어지는 줄이 있는 칸 끝에 `+`를 붙인다(psql처럼). 결과 표의 칸 하나 복사는 값 그대로다. SQL 정렬은 CREATE TABLE을 컬럼·제약 한 줄에 하나씩(앞쪽 쉼표, 컬럼 이름 맞춤) 정렬하고, CREATE VIEW와 CREATE TABLE ... AS는 AS 뒤의 SELECT를 정렬한다(`dbaro_formatter_tests`, `dbaro_session_tests.cliShowCreateTable`: 실제 MySQL·MariaDB).
- [x] 수동 커밋에서 SELECT만 했는데 다른 세션의 TRUNCATE가 메타데이터 잠금을 기다리던 것
  MySQL·MariaDB·PostgreSQL은 수동 커밋의 SELECT도 트랜잭션을 열어 읽은 테이블의 잠금(MySQL·MariaDB 메타데이터 잠금, PostgreSQL ACCESS SHARE)을 커밋·롤백할 때까지 쥔다. DB가 원래 그렇게 동작하지만, 바꾼 것이 없어 DBaro는 아무것도 보이지 않았고 왜 막혔는지 알기 어려웠다. 이제 연결 막대에 "트랜잭션 열림"(툴팁에 까닭), 상태 표시줄·CLI 탭 제목에도 보인다. COMMIT·ROLLBACK 문장·버튼, 자동 커밋 켜기, MySQL·MariaDB의 스스로 커밋하는 DDL이 지운다. 직접 친 COMMIT·ROLLBACK이 PostgreSQL·MySQL 쿼리 탭의 "커밋 안 된 변경"을 지우지 않던 것도 함께 고쳤다. 새 창의 커밋 방식은 Oracle만 수동 커밋, 다른 DB(Tibero 포함)는 자동 커밋으로 시작한다(`dbaro_session_tests`: 실제 PostgreSQL·MariaDB에서 열린 트랜잭션이 다른 세션의 TRUNCATE를 막고 COMMIT 뒤에 풀리는지, `SqlInspectTest.transactionEffect`).
- [x] `SELECT ... FOR UPDATE`로 행을 잠가도 "커밋 안 된 변경"으로 표시하지 않던 것
  수동 커밋에서 행을 잠근 SELECT는 결과 표를 돌려주는 문장이라 쿼리 탭·CLI 탭 모두 표시하지 않았고, 탭을 닫을 때도 묻지 않았다(잠금은 커밋·롤백할 때까지 남는다). 이제 Oracle은 `FOR UPDATE` 조회 뒤에도 엔진이 열린 트랜잭션을 물어 표시한다(잠긴 행이 없어도 Oracle은 트랜잭션을 연다). 다른 DB는 문장 글로 본다: `FOR UPDATE`·`FOR SHARE`·`FOR NO KEY UPDATE`·`FOR KEY SHARE`, MySQL `LOCK IN SHARE MODE`. 그냥 SELECT는 전처럼 표시를 바꾸지 않는다(`dbaro_session_tests`: 쿼리 탭·CLI 탭을 실제 Oracle·PostgreSQL·MySQL로, `OracleRealDbTest.tellsWhetherATransactionIsOpenAfterPlSqlAndCommit`).
- [x] Oracle 세션 모니터가 세션이 많은 DB에서 오래 걸리던 것
  세션마다 SQL 글을 `V$SQLAREA`에서 `NVL(sql_id, prev_sql_id)`로 찾았는데, 식으로 찾으면 SQL_ID 인덱스를 쓰지 못해 SQL_ID마다 공유 풀 전체를 훑었다(FIXED TABLE FULL). 개발용 Oracle에서 세션 81개에 1.55초, 세션 3천 개인 운영 DB에서는 훨씬 길었다. 이제 `CASE`로 sql_id·prev_sql_id 컬럼을 그대로 넘겨 `V$SQL`을 인덱스로 찾고 첫 자식 커서에서 멈춘다(같은 조건 0.01초). Locks 페이지의 기다리는·막는 세션 SQL도 같다. 실제 DB 테스트가 두 문장의 계획에 공유 풀 전체 읽기가 없는지 확인한다(`OracleRealDbTest.monitorsSessionsLocksAndKillsTheBlocker`).
- [x] 연결 선택 창 목록 오른쪽 클릭 메뉴(Open·Edit...·New Connection...), Ctrl+N으로 새 연결
  Edit... 단추는 지금 고른 연결로 연결 창을 열지만, 오른쪽 클릭한 행을 바로 고쳐 열 방법이 없었다. 이제 오른쪽 클릭한 연결을 골라 Open·Edit...을 하고, 빈 곳에서는 New Connection...만 보인다. Ctrl+N은 검색란·목록·단추 어디서나 New Connection 단추와 같다(`dbaro_launcher_tests`).

## 2차개선

- [x] 리버스 엔지니어링 (DB 구조 → 모델·ERD·DDL 스크립트)
  Database → Reverse Engineer, 탐색기 스키마 오른쪽 클릭. 스키마·테이블을 고르면 탭에 ERD(PK·FK 표시, 외래 키 선, 가리켜지는 테이블을 왼쪽에 두는 자동 배치, 끌어 옮기기, Ctrl+휠 확대, 컬럼 전부·키만·이름만, PNG·SVG 내보내기는 흰 바탕), 테이블 정의(컬럼·키·참조·코멘트·인덱스·FK, 엑셀·CSV·Markdown 테이블 정의서), 스키마 DDL(외래 키 순서, 저장·쿼리 탭으로). 모델은 스키마 단위 시스템 뷰로 한 번에 읽어 빠르다. Oracle 스키마 DDL은 한꺼번에 만든다(`OracleSchemaDdl`: 본문은 PL/SQL 블록 하나에서 25개씩 GET_DDL, 코멘트·인덱스·트리거·권한은 종류마다 OPEN/FETCH_DDL 한 번, 시노님·인덱스 목록은 조회 한 번. 객체별로 만든 F4 DDL과 같은 글인지 테스트로 확인). 테이블 150개·뷰 20개에서 94초 → 8~9초, 시드 스키마 2.9초 → 1.2~1.8초, Cancel은 실행 중인 블록도 멈춘다. 끌어 옮긴 ERD 배치는 연결·스키마·보기(컬럼 전부·키만·이름만)마다 저장해서 다시 열면 그 자리(`erd-layouts.json`, 저장한 뒤 생긴 테이블은 아래에 줄지어), Arrange는 자동 배치로 돌아가며 저장한 배치를 지운다. 테이블을 고른 채 다시 읽거나 탭을 닫으면 죽던 것도 고쳤다.
- [x] 외래 키(FK) 기반 JOIN 자동 완성 (`JOIN dept d ON ` 뒤에 `d.DEPT_ID = e.DEPT_ID`, `JOIN ` 뒤에 `DEPT d ON ...` 처럼 이어진 테이블까지. 양쪽 방향·여러 컬럼 키)
- [x] 이름 바꾸기 리팩토링: 테이블·컬럼 이름을 바꿀 때 그 객체를 참조하는 SQL 파일·뷰·프로시저를 찾아 함께 고친다
  탐색기 테이블·컬럼 오른쪽 클릭 → Rename. 새 이름을 넣고 Find References: DB 객체(엔진 `renameImpact`: Oracle `ALL_DEPENDENCIES`·시노님, PostgreSQL 함수 본문(뷰·제약 조건은 PostgreSQL이 스스로), MySQL 뷰·루틴·트리거), 스크립트 폴더의 SQL 파일, 열린 쿼리 탭. 찾기는 `SqlRename`(주석은 건너뛰고 문자열 안은 기본 끔, 따옴표 이름은 대소문자 그대로, 다른 스키마로 한정한 이름은 제외, 컬럼은 그 테이블을 쓰는 문장 안에서만·별칭(`FROM emp e`)·NEW·OLD로 한정하면 확실, 다른 한정자면 끔). 곳마다 체크하고 전·후 줄 미리보기. Apply: 파일은 바로 쓰고(인코딩 유지, 찾은 뒤 바뀐 파일은 건너뜀), 탭은 한 번의 편집(Ctrl+Z), DB는 이름 바꾸는 문장 + 다시 만드는 객체를 새 쿼리 탭에 연다(실행해야 바뀐다). MariaDB는 `CREATE OR REPLACE`, MySQL은 지우고 다시 만들며 원래 정의를 주석으로 남긴다. Oracle·PostgreSQL·MySQL·MariaDB에서 바꾸고 되돌리는 왕복 확인.
- [x] AI 에이전트형 DB 도구 (AI 모델 연결)
  Database → AI Assistant(Ctrl+Alt+I), 오른쪽 도크. Claude(Opus 5.5 기본, Sonnet·Haiku 5.5)와 대화하며 AI가 도구로 이 DB를 직접 살핀다: 스키마·테이블 목록, 테이블 구조(컬럼·키·참조·인덱스·코멘트), DDL, 읽기 전용 조회(문장 하나, 따로 연 읽기 전용 세션, 기본 100행, WITH 안의 DELETE·SELECT INTO·FOR UPDATE도 막음), 예상 실행 계획. 데이터·구조를 바꾸는 SQL은 실행하지 않고 제안만 해서 사용자가 쿼리 탭에서 연다. 빠른 작업: 에디터 SQL 설명(Explain SQL)·성능 검토(Tune SQL)·마지막 오류 고치기(Fix Error). 처음 쓸 때 무엇이 전송되는지 안내하고 동의를 받는다. 운영 DB는 조회마다 승인, 결과 값을 보내지 않는 설정(컬럼 이름·행 수만). API 키는 자격 증명 관리자, 회사 게이트웨이 주소 지정 가능. 가짜 API 서버로 스트리밍·도구 루프 단위 테스트(`dbaro_ai_tests`), Oracle·PostgreSQL·MySQL에서 도구 확인. 실제 API 호출은 키가 있어야 확인할 수 있다.
  Claude 구독으로 쓰기: Database → Use with Claude Code... 로 `dbaro-cli mcp`(MCP 서버)를 사용자의 Claude Code·Claude Desktop에 등록하면 API 키 없이 같은 도구를 쓴다(연결 고르기, 운영 연결은 조회 막음, 바꾸는 SQL은 `open_in_dbaro`로 DBaro 새 쿼리 탭에). PostgreSQL은 `list_databases`와 도구마다 `database` 인자로 같은 서버의 다른 DB를 읽는다(그 DB로 따로 접속, `open_in_dbaro`도 그 DB의 탭으로). `describe_table`·`get_ddl`은 `스키마.이름`으로 줘도 된다. 프로토콜·도구 단위 테스트, 표준 입출력으로 Oracle·PostgreSQL(다른 DB 포함)·MySQL 도구 확인.
  Open Claude Code(Ctrl+Alt+C, AI 도우미의 Claude Code 버튼): 지금 연결·스키마를 알려 준 채로 사용자의 Claude Code를 새 터미널에서 연다(작업 폴더는 스크립트 폴더). AI 도우미의 Ask를 Claude Code로 두면 Explain·Tune·Fix Error와 입력란의 질문이 그 터미널의 첫 질문으로 열린다(API 키 없이). 써 보고 부족하면 DBaro 안의 범용 터미널 탭(ConPTY + VT 에뮬레이터)을 검토한다.
- [x] 실제 실행 계획 (실행해서 얻은 계획과 통계), 단축키 Alt+X: Oracle `V$SQL_PLAN_STATISTICS_ALL`·`DISPLAY_CURSOR ADVANCED ALLSTATS LAST`, PostgreSQL `EXPLAIN ANALYZE`, MySQL `EXPLAIN ANALYZE`, MariaDB `ANALYZE`. DML은 실행 후 되돌림, 예상과 크게 다른 행 수는 칠함, Oracle은 ADVANCED ALLSTATS LAST 글을 먼저 보임. Tibero는 아직
- [x] 스키마 비교 (개발 ↔ 운영 DDL 차이)
  Database → Schema Compare, 탐색기 스키마 오른쪽 클릭. 두 연결(같은 연결의 두 스키마, PostgreSQL은 다른 DB도)을 골라 테이블·컬럼(타입·길이·NULL·기본값)·PK·UK·FK·CHECK·인덱스·뷰·시퀀스·루틴(프로시저·함수·패키지)·트리거·코멘트를 비교해 원본에만·대상에만·다름·같음으로 나누고, 객체마다 변경 목록과 DDL 나란히 보기(바뀐 줄 칠하기, 이전·다음 차이, DB가 만든 DDL로 바꿔 보기). 체크한 변경으로 대상을 원본에 맞추는 CREATE·ALTER·DROP 스크립트를 대상 연결 창의 새 쿼리 탭에 연다(실행하지 않음, DROP은 처음에 꺼 둠, 실패할 수 있거나 다시 만드는 변경은 `-- WARNING:`, 지우지 않은 객체는 끝에 목록). 시스템이 지은 제약·인덱스 이름은 정의로 짝짓고, PostgreSQL에서 뷰가 쓰는 컬럼의 타입을 바꾸면 그 뷰를 지웠다 다시 만들고, MariaDB는 MODIFY가 지우는 컬럼 CHECK를 다시 붙인다. 엔진 `schemaCompare`(두 세션에서 동시에 읽음, Cancel 가능). Oracle 23·PostgreSQL 17·MySQL 8.4·MariaDB 11.4에서 일부러 다르게 만든 스키마(`dev/seed/compare`)로 비교 → 스크립트 실행 → 다시 비교하면 모두 같음을 확인. Tibero는 Oracle 규칙을 따르며 검증하지 않았다. 같은 종류 DB끼리만 비교하고, 컬럼 이름 바꿈 알아보기·권한·시노님·DB 링크·잡·파티션 목록·보고서 내보내기는 아직이다.
- [x] 데이터 비교 (두 스키마의 같은 테이블 행 차이 → 맞추는 INSERT·UPDATE·DELETE)
  Database → Data Compare, 탐색기 스키마·테이블 오른쪽 클릭(여러 테이블을 고르면 그 테이블들). 비교 창의 Data 모드에서 원본·대상(같은 종류 DB, 같은 연결의 두 스키마도)과 테이블(거르기·모두 선택), 뺄 컬럼 패턴(`%_DT, UPDATED_AT`), 테이블당 행 수(기본 1000)를 고른다. 행은 기본 키(없으면 NOT NULL 고유 키)로 짝짓고, 엔진 `dataCompare`가 두 세션에서 키 순서로 흘려 읽으며 맞대어 가므로 큰 테이블도 메모리에 모으지 않는다(다른 행 수는 끝까지 세고 목록은 테이블당 정한 수까지, Cancel 가능). 글자 키는 두 쪽 DB의 콜레이션이 달라도 바이트·코드 포인트 순으로 읽고, 숫자·날짜·시간대·LOB·바이너리·NCHAR는 값의 뜻으로 비교한다. 탭 왼쪽은 테이블별 결과(같음·다름·키 없음·대상에 없음과 원본·대상 행 수, 원본에만·다름·대상에만), 오른쪽은 다른 행(바뀐 칸 칠하기, 추가·수정·삭제로 거르기)과 고른 행의 컬럼별 원본·대상 값. 행·테이블마다 체크해서(DELETE는 처음에 꺼 둠) Sync Script를 누르면 대상을 원본에 맞추는 문장을 대상 연결의 새 쿼리 탭에 연다(실행하지 않음, 외래 키 순서: INSERT·UPDATE는 부모부터, DELETE는 자식부터, UPDATE는 바뀐 컬럼만, PostgreSQL identity는 `OVERRIDING SYSTEM VALUE`와 시퀀스 옮기기, MySQL은 `FOREIGN_KEY_CHECKS`, Oracle 긴 글은 `TO_CLOB` 조각, 넣을 수 없는 값은 `-- WARNING:`). 생성 컬럼·지원하지 않는 타입·한쪽에만 있는 컬럼은 알려 주고 문장에서 뺀다. Oracle 23·PostgreSQL 17·MySQL 8.4·MariaDB 11.4에서 일부러 다르게 넣은 데이터(`dev/seed/compare/data-*.sql`)로 비교 → 스크립트 실행 → 다시 비교하면 모두 같음을 확인. Tibero는 Oracle 규칙을 따르며 검증하지 않았다.
- [x] 데이터 비교 보강: WHERE 조건, 키 없는 테이블, 다른 종류 DB끼리
  비교 창의 테이블 목록에 테이블마다 조건(WHERE) 칸: 두 쪽 모두 그 행만 읽는다(조건을 쓰면 그 테이블을 고르고, 원본 연결·스키마·테이블마다 기억). 결과 탭에서 고른 테이블의 조건을 바꿔 Apply(Enter)를 누르면 그 테이블만 다시 비교한다(다른 테이블의 결과와 고른 행은 그대로, 조건으로 거른 테이블은 "다름 (조건)"). 조건은 식 하나만(문자열·주석 밖의 `;`, 짝이 맞지 않는 괄호는 받지 않음, `WHERE (조건⏎)`로 넣어 끝의 `--` 주석도 된다). 키가 없는 테이블(NULL을 받는 고유 키만 있는 테이블도)은 정렬할 수 있는 모든 컬럼으로 짝짓는다: 같은 행이 여럿이면 그 수만큼 맞대고(NULL은 맨 앞으로 정렬), 값이 바뀐 행은 삭제와 추가로, DELETE는 한 행만 지운다(Oracle `ROWNUM = 1`, PostgreSQL `ctid`, MySQL `LIMIT 1`). LOB처럼 정렬할 수 없는 컬럼은 비교하지 않고 INSERT에만 쓴다. 원본·대상의 DB 종류가 달라도 된다(Oracle ↔ PostgreSQL ↔ MySQL·MariaDB): 컬럼 이름은 대소문자를 무시해 짝짓고, 값은 대상 컬럼 형식으로 맞춰 비교하며(날짜만 ↔ 자정의 DATE, boolean ↔ NUMBER(1)·tinyint(1), text ↔ CLOB, bytea ↔ BLOB, 숫자·날짜 ↔ 글자 컬럼은 글로), 스크립트는 대상 DB 문법(Oracle DATE에 소수 초가 있으면 `CAST(TIMESTAMP … AS DATE)`). 시간대가 있는 쪽과 없는 쪽처럼 맞지 않는 형식은 비교하지 않는다고 알린다. 한쪽만 Oracle이면 글자 키를 코드 포인트 순서로 맞대고, U+FFFF 너머 글자 때문에 순서가 어긋나면 그 테이블은 오류로 멈춘다. 엔진 테스트: Oracle·PostgreSQL·MySQL·MariaDB에서 키 없는 테이블(같은 행 여럿, NULL)과 조건 왕복, PostgreSQL→Oracle·Oracle→MariaDB·MariaDB→PostgreSQL에서 비교 → 스크립트 실행 → 다시 비교하면 같음(`CrossDbDataCompareTest`).
- [x] SQL 스니펫 (줄임말 + Tab으로 펼치는 SQL 틀, 자주 쓰는 SQL 저장)
  에디터에서 `sel`처럼 줄임말을 치고 Tab을 누르면 `SELECT *` / `FROM table`로 펼치고 채울 자리(`table` → `*`)를 Tab·Shift+Tab으로 옮겨 다닌다. 같은 번호의 자리는 함께 바뀌고(`grp`의 SELECT·GROUP BY 컬럼), Esc나 자리 밖을 누르면 끝나며, 펼친 것은 실행 취소 한 번에 줄임말로 돌아간다. Enter는 지금처럼 자동 완성 항목(SELECT)을 넣고, 스니펫도 목록 끝에 보인다. 목록에서 고른 것이 같은 이름의 컬럼(size, lock 등)이면 Tab도 그 컬럼을 넣는다. 문자열·주석·`별칭.` 뒤에서는 펼치지 않는다. Edit → Insert Snippet(Ctrl+J)은 스니펫만 보이는 목록(줄임말·설명으로 찾기), 에디터 오른쪽 클릭 → Save as Snippet은 고른 SQL로 새 스니펫. Edit → Manage Snippets에서 줄임말·설명·DB(모든 DB, Oracle·Tibero, PostgreSQL, MySQL·MariaDB)·본문을 고치고(`${1:기본}`, `$0`, `\$`), 같은 줄임말이면 그 DB용이 먼저 쓰인다. 기본 스니펫: sel·selw·cnt·grp·dup·ins·upd·del·lim(Oracle은 FETCH FIRST), DB별 진단 쿼리 sess(실행 중인 세션)·lock(락 대기)·size(큰 테이블)·ts·plan(Oracle). 진단 쿼리는 Oracle 23·PostgreSQL 17·MySQL 8.4·MariaDB 11.4에서 실행해 확인. 앱 데이터 폴더의 `snippets.json`에 저장하고, 기본 스니펫 되돌리기는 직접 만든 것을 남긴다(`dbaro_snippet_tests`).
- [x] 결과를 차트로 (막대·가로 막대·선·영역·원·점)
  결과 도구 막대의 Chart를 누르면 표 대신 차트를 그린다(Qt Charts 없이 직접 그림). 처음에는 값을 보고 알아서 고른다: 날짜 컬럼이 있으면 날짜별 선, 글자 컬럼이 있으면 항목별 막대, 숫자 컬럼은 값(번호 컬럼 `*_ID`·`*_NO`는 다른 숫자가 있으면 빼고). 위의 막대에서 종류, X(행 번호도), 값 컬럼(여러 개 → 나란히 비교), 쌓기(막대·가로 막대·영역)를 바꾼다. 선·영역·점은 X가 숫자·날짜면 그 값의 자리에 놓고 X 순서로 잇는다(날짜 눈금은 초~년, 날짜만 있으면 하루 단위부터). 원은 첫 값 컬럼만, 조각이 많으면 큰 것 11개와 그 밖. 숫자 글자(NUMERIC)·날짜 글자도 읽고, NULL은 건너뛴다. 거르기·정렬한 행을 그 순서대로 그리고(막대 500개, 선·점 5만 개까지), 다 가져오지 않았으면 그렇다고 알린다. 마우스를 올리면 값(쌓으면 합계), 두 번 누르면 표의 그 행으로. 같은 컬럼의 결과를 다시 받으면 고른 차트를 그대로 두고, 편집 중에는 쓸 수 없다. Copy Image·Save Image(PNG, 2배 해상도). 다크·라이트 테마 색(`dbaro_chart_tests`).
- [x] 모니터 추이 차트 (세션 수·대기별 활성 세션)
  세션 모니터 위에 Trend 차트: 세션 목록을 읽을 때마다(자동 새로 고침) 전체 세션·활성 세션·락을 기다리는 세션 수를 모아 선으로 그린다(DB 백그라운드 프로세스와 모니터 자신의 세션은 빼고). Active Sessions by Wait는 활성 세션을 대기 이벤트별로 쌓은 영역(Oracle ON CPU·PostgreSQL 대기 없음은 CPU, 이 동안 많았던 대기 6개와 그 밖). 최근 5·15·30·60분, 탭이 열려 있는 동안만 최대 1시간 모으고, 읽지 않은 동안(다른 페이지, 자동 새로 고침 간격의 세 배 이상)은 선을 끊는다. 마우스를 올리면 그 시각의 값, Copy Image·Clear, 체크로 숨기기(`monitor/showTrend`). Oracle·PostgreSQL docker에서 모니터 탭으로 확인했다(`dbaro_trend_tests`).
- [x] 실행 계획 비교 (튜닝 전후, 개발 ↔ 운영, 같은 SQL_ID의 다른 계획)
  Ctrl+E·Alt+X로 받은 계획은 앱이 켜져 있는 동안 최근 30개를 모아 둔다(모든 창이 함께: 개발 창과 운영 창의 계획도 견줄 수 있다). 계획 탭의 Compare...(또는 Query → Compare Plans)를 누르면 계획 비교 탭에서 그 탭의 마지막 계획을 B, 바로 앞 계획을 A로 놓고, 비교 탭이 이미 있으면 A는 그대로 두어 SQL을 고칠 때마다 처음 계획과 견준다. 위의 두 목록에서 어느 계획이든 A·B로 고르고 ⇄로 바꾼다. 단계는 화면 순서로 펴서 무엇을 하는지(오퍼레이션 + 객체, 스키마와 `SYS_C0012345`·`VW_NSO_1` 같은 시스템 이름의 숫자는 빼서 다른 DB의 같은 계획도 맞는다)로 가장 긴 공통 부분열을 찾아 같은 단계를 같은 줄에 두고(없는 쪽은 빈 줄), 값이 바뀐 칸(예상 값은 조금만 달라도, 시간·버퍼·메모리는 10% 넘게, 풍선 도움말에 A → B와 증감률), 다른 단계로 바뀐 줄, 한쪽에만 있는 단계, 다른 깊이로 옮겨 간 단계를 칠한다. 위에는 무엇이 몇 개 달라졌는지와 계획 전체(맨 위 단계)의 Cost·Buffers·Reads·시간, 실제 계획의 실행 시간 변화(`Cost 172 → 5 (−97%)`), 예상 계획과 실제 계획을 견주면 함께 있는 컬럼만 본다는 안내. 이전·다음 차이로 옮겨 다니고, Text로 바꾸면 DBMS_XPLAN·EXPLAIN 글을 줄 단위로 견준다. Oracle·Tibero Top SQL에서 계획이 둘 이상인 SQL_ID는 Compare Plans로 공유 풀의 계획들(`V$SQL_PLAN` 단계, 계획 해시마다)을 가장 오래전에 쓴 것(A)과 가장 최근에 쓴 것(B)으로 견준다(갑자기 느려진 문장의 계획이 바뀌었는지). Oracle·PostgreSQL·MySQL에서 기본 키로 찾는 문장과 식을 씌운 문장의 예상·실제 계획, Oracle에서 `optimizer_index_cost_adj`를 바꿔 실행해 한 SQL_ID에 생긴 두 계획으로 확인.
- [x] 테스트 데이터 만들기 (컬럼에 맞는 값을 미리 보고 넣기, INSERT 스크립트)
  탐색기 테이블 오른쪽 클릭 → Generate Test Data. 컬럼마다 값 만드는 방법을 이름·타입·제약으로 골라 둔다: 기본 키 숫자는 지금 최댓값 다음부터 차례로, 외래 키는 부모 테이블에 있는 값(두 컬럼 외래 키는 같은 행에서, 자기 참조는 앞서 만든 행도), 고유 컬럼은 겹치지 않게, CHECK의 IN 목록·범위·enum은 그 안에서, 길이·자릿수·NOT NULL에 맞게, 이름·이메일·전화·주소·회사·URL·날짜·UUID·JSON은 그럴듯하게(한국어·영어, 예시 도메인 example.com과 문서용 IP만), identity·생성 컬럼·시퀀스 기본값은 DB에 맡긴다. (주문, 줄 번호)처럼 외래 키와 번호로 된 고유 키는 부모마다 번호를 매긴다. 방법·설정(범위, `JOB-{n:4}` 같은 틀, 목록, 날짜 범위와 형식)·NULL 비율을 바꾸면 20행을 바로 미리 보고, 설정이 틀린 컬럼은 칠해 알려 준다. Insert는 그 쿼리 탭의 트랜잭션에서 5,000행씩 넣고(진행 창, 취소, 묶음마다 다 넣거나 하나도 넣지 않거나, 수동 커밋이면 끝에 커밋할지 묻는다, 넣지 못한 행 번호와 값), Open as SQL은 INSERT 문장(1만 행까지)을 새 탭에 연다. 같은 값으로 다시 만들 수 있고(미리 본 행 = 넣은 처음 행), New Values로 바꾼다. 엔진 `testDataPlan`·`testData`(최대 100만 행). 엔진 테스트와 앱 테스트로 네 DB에서 emp·orders·order_item·shipment·여러 자료형 테이블에 넣어 키·제약에 맞는지 확인했다.
- [x] 사용자·권한 보기 (권한을 주고 거두는 GRANT·REVOKE 문장)
  Database → Users and Privileges, 탐색기 연결 오른쪽 클릭. 사용자·롤 목록(상태·만든 날·만료·마지막 로그인·기본 테이블스페이스, 시스템 계정은 숨김, 거르기)과 고른 것의 시스템 권한(PostgreSQL은 롤 속성, MySQL은 전역 권한)·받은 롤·객체 권한(스키마·테이블·컬럼·루틴)·롤 멤버·다시 만드는 스크립트(CREATE USER·ROLE + GRANT, 비밀번호는 `change_me`로, 해시는 읽지 않는다). 행을 골라 Revoke Selected, Grant...(객체 이름과 권한, 롤, 시스템 권한을 골라 미리 보기), 사용자 만들기·잠그기·지우기 틀은 모두 새 쿼리 탭에 문장으로 열 뿐 실행하지 않는다. 테이블 상세에 Privileges 페이지(그 테이블에 누가 무엇을 받았나, MySQL은 DB 전체·서버 전체 권한도). Oracle·Tibero는 `DBA_*`(SELECT_CATALOG_ROLE이 없으면 `USER_*`·`ALL_*`로 내 것만), PostgreSQL은 `pg_roles`·`pg_auth_members`와 지금 DB의 ACL, MySQL·MariaDB는 `mysql.user`·롤 표·`information_schema`·`SHOW GRANTS`(못 읽으면 자기 계정만, 까닭을 알린다). 엔진 테스트로 네 DB에서 사용자·롤을 만들어 권한을 읽고 만든 REVOKE·GRANT를 그대로 실행해 확인했다. Tibero는 Oracle 규칙을 따르며 확인하지 못했다.
- [x] SQL 검사 (편집기에서 쓰는 동안 바로)
  고친 뒤 잠시 쉬거나 스크롤하면 보이는 문장을 검사해 물결 밑줄로 보인다: 없는 테이블·뷰, 테이블에 없는 컬럼(비슷한 이름 제안), 여러 테이블에 있는 컬럼(별칭으로 한정 제안)은 빨강, WHERE 없는 UPDATE·DELETE는 노랑. 마우스를 올리면 이유가 나오고, Alt+Enter·오른쪽 클릭 메뉴로 빠른 수정과 리팩토링(`SELECT *`를 컬럼 목록으로 펼치기, 테이블 별칭 붙이기, 컬럼 앞에 별칭 붙이기)을 고른다. 고친 것은 실행 취소 한 번에 되돌아간다. 테이블이 있는지는 엔진 `metaResolve`가 메타데이터 세션에서 `SELECT * FROM 이름 WHERE 1=0`(PostgreSQL·MySQL은 `LIMIT 0`)을 실행해 실제 실행과 똑같이 판단한다(시노님·PUBLIC 시노님·search_path·임시 테이블·권한). 컬럼을 알 수 없는 문법(테이블 함수, DB 링크, PIVOT 등)이 있는 곳은 판단하지 않아 틀린 밑줄을 피한다. View → Inspect SQL로 끈다(`dbaro_inspect_tests`, `dbaro_editor_tests`, 엔진 `RealDbTest` 네 DB). 남은 것: Tibero의 '테이블 없음' 오류 코드(8033)는 실제 DB로 확인하지 못했다. MySQL·MariaDB는 없는 DB의 테이블도 권한 없음(1142)으로 답해서, INSERT 권한만 있는 테이블과 구별할 수 없어 밑줄을 긋지 않는다.

- [x] 실제 DB(Oracle Free, PostgreSQL, MySQL, MariaDB 컨테이너)로 확인하는 환경
  `dev/docker-compose.yml`을 띄우면 샘플 스키마(`dev/seed`: FK·두 컬럼 FK·자기 참조, 10만 행, 파티션, 여러 자료형, 뷰·루틴·트리거, 다른 스키마)가 들어가고, `dev/.env`가 있으면 엔진 테스트가 네 DB로도 돈다(`RealDbTest`). 확인하며 고친 것: Oracle 실제 계획 OMem·1Mem·Used-Mem이 1024배로 나오던 것(바이트였음), MySQL·MariaDB 계획의 테이블이 별칭으로 나와 객체 정보가 안 열리던 것, BIGINT UNSIGNED 최댓값·BIT(n)·YEAR 값, PostgreSQL 분할 테이블 DDL(PARTITION BY·파티션)과 프로시저 종류, Oracle DDL에 제약 인덱스가 따로 나와 다시 실행하면 오류 나던 것, PostgreSQL 자동완성에 인덱스가 테이블처럼 나오던 것, PostgreSQL 분할 테이블의 인덱스가 탐색기 객체 목록에 테이블로 나오던 것(JDBC가 relkind 'I'에 종류를 주지 않음). 오래 띄운 Oracle 컨테이너는 밤마다 도는 자동 통계 작업이 히스토그램을 만들어 실제 계획 테스트의 '빗나간 예상'이 사라졌다 → 시드가 스키마 통계 설정을 `SIZE 1`로 두고, 테스트도 히스토그램이 생겼으면 다시 모은다. 앱 화면(자동완성 FK JOIN, 실행 중 표시·취소, Alt+X, 결과 편집)도 네 DB에서 확인했다.

## 그 밖의 후보

- MSI 다시 빌드해서 설치 확인 (작업 표시줄 고정 아이콘·점프 목록)
- 코드 서명 인증서 마련 (스크립트는 `DBARO_SIGN_ARGS`로 서명할 준비가 돼 있다. 스마트 앱 제어가 켜진 PC는 서명이 없으면 실행을 막는다)
- macOS·Linux 빌드
