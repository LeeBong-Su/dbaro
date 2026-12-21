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
- **AI assistant.** DBaro talks to the Anthropic API (`api.anthropic.com`, or the address you set) only when you use the AI assistant with your own API key. It sends your request and what the assistant reads to answer it, such as SQL, table structure and query results. This is processed under your Anthropic account and the [Anthropic privacy policy](https://www.anthropic.com/legal/privacy).
- **Claude Code.** If you register `dbaro-cli mcp` in Claude Code, DBaro answers Claude Code on your PC. Claude Code, not DBaro, then sends what it reads to Anthropic under your Claude account.
- **Nothing else.** DBaro has no telemetry, usage statistics, crash reporting or automatic update check.
- **Local storage.** Saved connections and settings stay on your PC. Passwords are kept in the Windows Credential Manager.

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
  - 보내는 것은 요청과, 답하려고 읽은 SQL·테이블 구조·조회 결과다.
  - 사용자의 Anthropic 계정과 [Anthropic 개인정보 처리방침](https://www.anthropic.com/legal/privacy)에 따라 처리된다.
- **Claude Code:** Claude Code에 `dbaro-cli mcp`를 등록하면 DBaro는 사용자 PC 안에서 Claude Code에 답한다. 읽은 내용을 Anthropic으로 보내는 것은 DBaro가 아니라 사용자의 Claude 계정으로 동작하는 Claude Code다.
- **그 밖에는 없음:** 사용 통계, 원격 측정, 오류 보고, 자동 업데이트 확인이 없다.
- **PC에 저장하는 것:** 저장한 연결과 설정은 사용자 PC에 남는다. 비밀번호는 Windows 자격 증명 관리자에 둔다.
