# Code signing policy (코드 서명 정책)

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

Status: the application to the SignPath Foundation is in progress. Release files are unsigned until it is approved.

## What is signed

- Only DBaro's own files are signed:
  - `dbaro.exe` and `dbaro-cli.exe`, both inside the MSI installer and inside the ZIP;
  - the MSI installer itself.
- The files are built from this repository by GitHub Actions ([`.github/workflows/windows.yml`](.github/workflows/windows.yml)) on GitHub-hosted runners, for a release tag (`v<version>`).
- Third-party files in the package keep their publishers' own signatures: Qt, the Java runtime and the Microsoft Visual C++ runtime. See [THIRD_PARTY_NOTICES](packaging/THIRD_PARTY_NOTICES.md).
- Every signing request is approved by hand in SignPath. The approver checks that the request comes from the workflow run of a release tag in this repository.

## Team roles

| Role | Members |
|---|---|
| Committers and reviewers | [LeeBong-Su](https://github.com/LeeBong-Su) |
| Approvers | [LeeBong-Su](https://github.com/LeeBong-Su) |

A committer reviews changes from other contributors before merging them. Team members use multi-factor authentication for GitHub and SignPath.

## Privacy policy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

In detail:

- **Databases.** DBaro connects only to the databases you set up.
- **JDBC drivers.** The first time you connect to Oracle, MySQL, MariaDB or PostgreSQL without choosing a driver file, DBaro downloads the driver from Maven Central (`repo1.maven.org`). Nothing about you or your databases is sent. To avoid the download, choose a driver file in the connection settings.
- **AI assistant.** DBaro talks to the Anthropic API (`api.anthropic.com`, or the address you set) only when you use the AI assistant with your own API key. DBaro shows what is sent and asks for your consent before the first question. What is sent is processed under your Anthropic account and the [Anthropic privacy policy](https://www.anthropic.com/legal/privacy).
  - It sends your request, your notes for the connection, and what the assistant reads to answer it: SQL and errors from the editor, table structure and comments, results of the read-only queries it runs, and database status such as sessions and the SQL they run.
  - When you ask about a query result, DBaro computes statistics of its columns on your PC and sends those with the first rows, not the whole result. The assistant can read more rows if it needs them.
- **Claude Code and Claude Desktop.** If you register `dbaro-cli mcp` there, DBaro answers them on your PC. Claude Code or Claude Desktop, not DBaro, then sends what it reads to Anthropic under your Claude account.
  - It can read the same things as the AI assistant through your saved connections, including your notes. While DBaro is open, it can also read the SQL and the last error in your query tab and the result shown there.
  - On connections marked Production, DBaro asks you before it runs a query or reads a result, unless you registered it with `--allow-production`. A result you already allowed, or asked the AI assistant about, is not asked for again.
- **Personal data in results.** For both, values that look like a Korean resident registration number or phone number, a card number or an email address, and the columns listed in the AI settings, are masked before they are handed over. You can change the columns or turn masking off. Other values, such as names of people, are not masked, and SQL you write is passed on as it is. To keep all result values on your PC, turn off "Send query results to the AI" in the AI settings. Up to version 0.2.0 this covers only the AI assistant, so also register Claude Code with `--no-rows`; later versions apply it to both.
- **Nothing else.** DBaro has no telemetry, usage statistics, crash reporting or automatic update check.
- **Local storage.** Saved connections and settings stay on your PC. Passwords and the Anthropic API key are kept in the Windows Credential Manager.
  - Conversations with the AI assistant and your notes are saved on your PC, not encrypted. Rows of query results the assistant read and passwords in SQL are left out of saved conversations, but an answer can quote values the assistant saw. You can turn off saving conversations in the AI settings and delete saved ones in Chats.

---

## 한국어

무료 코드 서명은 [SignPath.io](https://about.signpath.io/)가 제공하고, 인증서는 [SignPath Foundation](https://signpath.org/)이 발급한다.

상태: SignPath Foundation에 신청하는 중이다. 승인되기 전 배포본에는 서명이 없다.

### 서명하는 것

- DBaro 자체 파일만 서명한다:
  - MSI 설치 프로그램과 ZIP 안의 `dbaro.exe`, `dbaro-cli.exe`;
  - MSI 설치 프로그램 자체.
- 이 파일들은 릴리스 태그(`v<버전>`)에서 GitHub Actions가 GitHub 호스팅 러너로 이 저장소를 빌드해 만든다.
- 배포본의 제3자 파일(Qt, Java 런타임, Microsoft Visual C++ 런타임)은 원래 배포자의 서명을 그대로 둔다.
- 서명 요청은 모두 SignPath에서 손으로 승인한다. 승인자는 그 요청이 이 저장소의 릴리스 태그 빌드에서 왔는지 확인한다.

### 팀 역할

- 커미터·리뷰어: [LeeBong-Su](https://github.com/LeeBong-Su)
- 승인자: [LeeBong-Su](https://github.com/LeeBong-Su)

다른 기여자의 변경은 커미터가 검토한 뒤 합친다. 팀원은 GitHub와 SignPath에 다단계 인증을 쓴다.

### 개인정보 처리

이 프로그램은 사용자나 설치·운영하는 사람이 요청하지 않으면 다른 네트워크 시스템에 정보를 보내지 않는다.

- **DB:** 사용자가 설정한 DB에만 접속한다.
- **JDBC 드라이버:** Oracle, MySQL, MariaDB, PostgreSQL에 드라이버 파일을 정하지 않고 처음 연결하면 Maven Central(`repo1.maven.org`)에서 드라이버를 받는다.
  - 사용자나 DB에 관한 정보는 보내지 않는다.
  - 연결 설정에서 드라이버 파일을 정하면 받지 않는다.
- **AI 도우미:** 사용자가 자기 API 키로 AI 도우미를 쓸 때만 Anthropic API(`api.anthropic.com` 또는 사용자가 정한 주소)에 보낸다.
  - 첫 질문 전에 무엇을 보내는지 보여 주고 동의를 받는다.
  - 보내는 것은 요청, 그 연결의 메모, 답하려고 읽은 것이다: 편집기의 SQL과 오류, 테이블 구조와 코멘트, AI가 실행한 읽기 전용 조회의 결과, 세션과 그 SQL 같은 DB 상태.
  - 조회 결과에 대해 물으면 컬럼 통계를 사용자 PC에서 계산해 앞의 몇 행과 함께 보낸다. 결과 전체를 보내지는 않으며, AI가 필요하면 다른 행을 더 읽을 수 있다.
  - 사용자의 Anthropic 계정과 [Anthropic 개인정보 처리방침](https://www.anthropic.com/legal/privacy)에 따라 처리된다.
- **Claude Code와 Claude Desktop:** `dbaro-cli mcp`를 등록하면 DBaro는 사용자 PC 안에서 이들에게 답한다. 읽은 내용을 Anthropic으로 보내는 것은 DBaro가 아니라 사용자의 Claude 계정으로 동작하는 Claude Code나 Claude Desktop이다.
  - 저장한 연결로 AI 도우미와 같은 것을 읽을 수 있고, 메모도 읽는다. DBaro가 켜져 있으면 쿼리 탭의 SQL과 마지막 오류, 그 탭에 보이는 결과도 읽을 수 있다.
  - 운영으로 지정한 연결에서는 조회를 실행하거나 결과를 읽기 전에 DBaro가 묻는다. `--allow-production`으로 등록했으면 묻지 않는다. 이미 허락했거나 AI 도우미에게 물어본 결과는 다시 묻지 않는다.
- **결과 속 개인 정보:** 둘 다 주민등록번호·국내 전화번호·카드 번호·이메일로 보이는 값과 AI 설정에 적힌 컬럼을 가린 뒤 넘긴다. 컬럼 목록은 고칠 수 있고 가리기를 끌 수도 있다.
  - 사람 이름 같은 다른 값은 가리지 않으며, 사용자가 쓴 SQL은 그대로 넘긴다.
  - 결과 값을 전혀 내보내지 않으려면 AI 설정에서 "쿼리 결과를 AI에 보내기"를 끈다. 0.2.0까지는 이 설정이 AI 도우미에만 적용되므로 Claude Code는 `--no-rows`로도 등록해야 한다. 그다음 버전부터는 둘 다에 적용된다.
- **그 밖에는 없음:** 사용 통계, 원격 측정, 오류 보고, 자동 업데이트 확인이 없다.
- **PC에 저장하는 것:** 저장한 연결과 설정은 사용자 PC에 남는다. 비밀번호와 Anthropic API 키는 Windows 자격 증명 관리자에 둔다.
  - AI 도우미와 나눈 대화와 메모도 사용자 PC에 암호화하지 않고 저장한다. 저장한 대화에서 AI가 읽은 조회 결과의 행과 SQL 속 비밀번호는 빼지만, AI의 답이 본 값을 인용했으면 그 값은 남는다.
  - 대화 저장은 AI 설정에서 끌 수 있고, 저장한 대화는 대화 목록에서 지울 수 있다.
