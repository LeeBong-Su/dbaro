# DBaro (디비바로)

DB를 바로 다루는 크로스플랫폼 DB 접속 툴.
Oracle, MariaDB, MySQL, PostgreSQL, Tibero를 지원한다.

- 내려받기: [GitHub Releases](https://github.com/LeeBong-Su/dbaro/releases) (Windows MSI·ZIP)
- 라이선스: [Apache License 2.0](LICENSE)
- 코드 서명: Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/) (신청 중). [코드 서명 정책과 개인정보 처리](CODE_SIGNING_POLICY.md)

## 폴더 구조

```
dbaro/
├─ app/        Qt 6 (C++) 데스크톱 앱: 에디터, 결과 그리드, 객체 탐색기, 파서·자동완성
├─ engine/     Kotlin/JVM 드라이버 호스트: JDBC 연결, 실행·취소, 메타데이터 조회
├─ protocol/   앱과 엔진 사이 통신 규약
├─ dev/        개발·테스트용 DB (Docker Compose)
├─ bench/      성능 기준과 측정
├─ packaging/  배포본에 넣는 안내문, 제3자 라이선스 고지와 전문
├─ scripts/    빌드·배포 스크립트
├─ .github/    GitHub Actions (Windows 빌드·서명·릴리스)
└─ docs/       설계 문서
```

## 개발 환경

| 도구 | 버전 | 용도 |
|---|---|---|
| Qt | 6.8 이상 (개발 PC는 6.10.3) | 앱 |
| CMake | 3.21 이상 | 앱 빌드 |
| C++ 컴파일러 | C++20 지원 (MSVC 2022, Clang, GCC) | 앱 빌드 |
| JDK | 21 | 엔진 (Gradle은 Wrapper가 받아 쓴다) |
| Docker 호환 도구 | Compose v2 | 테스트용 DB |

Windows 설치 방법은 [docs/dev-setup-windows.md](docs/dev-setup-windows.md)에 있다.
빌드 방법은 `app/README.md`, `engine/README.md`에 있다.

## 배포본 만들기 (Windows)

```powershell
.\scripts\package-windows.ps1            # 엔진 테스트까지 하려면 -RunTests
```

`dist\DBaro-<버전>-windows-x64\` 폴더와 같은 이름의 ZIP이 만들어진다. 사용자 PC에는 Java나 Qt를 설치할 필요가 없다.

| 들어가는 것 | 내용 |
|---|---|
| `dbaro.exe`, `dbaro-cli.exe`, `Qt6*.dll`, 플러그인 폴더 | 앱, 명령줄 도구, Qt (`windeployqt`로 수집) |
| `vcruntime140*.dll`, `msvcp140*.dll` 등 | MSVC 런타임 (앱 옆에 두는 방식) |
| `engine\lib\*.jar` | 엔진 |
| `runtime\` | `jlink`로 만든 Java 21 런타임 (JDBC·TLS·한국어 문자셋에 필요한 모듈만) |
| `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `licenses\`, `BUILD-INFO.txt` | 안내문, DBaro 라이선스, 제3자 라이선스 고지와 전문(LGPL-3.0, GPL-3.0), 빌드에 쓴 버전 |

스크립트는 마지막에 배포본의 Java로 엔진을 띄워 응답하는지 확인한다. JDBC 드라이버는 넣지 않는다 (첫 연결 때 내려받거나 사용자가 지정).

### MSI 설치 프로그램

```powershell
.\scripts\build-msi-windows.ps1            # 배포 폴더까지 새로 만든다. 이미 있으면 -SkipPackage
```

`dist\DBaro-<버전>-windows-x64.msi`가 만들어진다 (WiX v5, `packaging\windows\DBaro.wxs`).

- 더블클릭하면 관리자 권한 없이 사용자별로 설치된다 (`%LOCALAPPDATA%\Programs\DBaro`). 시작 메뉴와 바탕 화면에 바로 가기를 만든다.
- 설치 화면은 영어이고, 중간에 DBaro 화면 언어(English 기본, Korean)를 고른다. 완료 화면에 설치 위치와 만든 바로 가기를 보여 주고, "Launch DBaro"를 체크한 채 마치면 바로 실행한다.
- 한국어 화면으로 설치: `msiexec /i DBaro-<버전>-windows-x64.msi UILANGUAGE=ko` (설치 화면에서 Korean을 골라도 같다. 앱의 View → Language에서도 바꾼다)
- 전체 사용자용: `msiexec /i DBaro-<버전>-windows-x64.msi ALLUSERS=1` (관리자, `Program Files`에 설치)
- 바탕 화면 바로 가기 없이: `msiexec /i DBaro-<버전>-windows-x64.msi DESKTOPSHORTCUT=0`
- 화면 글은 `packaging\windows\DBaro.en-US.wxl`, 화면 그림은 `packaging\windows\installer-*.png`(빌드할 때 BMP로 바꾼다)에 있다.
- 새 버전 MSI를 설치하면 이전 버전을 대신한다. 제거해도 사용자 데이터(연결 정보, 비밀번호, 설정)는 남는다.
- WiX는 v5를 쓴다. v6 이상은 매출 기준 유지보수 비용과 EULA 동의 조건이 있다.

### 코드 서명

스마트 앱 제어가 켜진 Windows 11은 Microsoft 신뢰 루트 프로그램에 속한 인증 기관의 인증서로 서명하지 않은 exe를 실행하지 못하게 막는다.
배포본에서 서명이 없는 파일은 `dbaro.exe`, `dbaro-cli.exe`뿐이다 (Qt, Java 런타임, MSVC 런타임은 이미 서명돼 있다).

서명 설정은 저장소에 두지 않고 환경 변수로 준다. 설정하면 두 스크립트가 exe와 MSI에 서명하고, 배포본의 모든 exe·dll이 유효하게 서명됐는지 확인한다.
설정하지 않으면 서명 없이 만들고 경고만 한다.

```powershell
$env:DBARO_SIGN_ARGS = '/sha1 <인증서 지문>'   # Windows 인증서 저장소(하드웨어 토큰 포함)의 코드 서명 인증서
.\scripts\build-msi-windows.ps1
```

- Azure Artifact Signing은 `/dlib <경로>\Azure.CodeSigning.Dlib.dll /dmdf <경로>\metadata.json`을 넣고 `DBARO_SIGN_TIMESTAMP`를 `http://timestamp.acs.microsoft.com`으로 바꾼다.
- 타임스탬프 서버 기본값은 `http://timestamp.digicert.com`이다 (서명할 때 파일 해시를 보낸다).
- 자체 서명 인증서는 스마트 앱 제어가 받아 주지 않는다. 스크립트도 신뢰할 수 없는 서명이면 실패한다. 자세한 내용은 `scripts\sign-windows.ps1` 머리말에 있다.

### GitHub Actions 빌드와 SignPath 서명

[`.github/workflows/windows.yml`](.github/workflows/windows.yml)이 GitHub 호스팅 러너(windows-2022)에서 MSI와 ZIP을 만든다.

- main에 푸시하거나 PR을 열면 서명 없는 MSI·ZIP을 빌드 결과물(artifact)로 올린다.
- `v<버전>` 태그를 푸시하면 같은 빌드를 하고, 태그가 `app/CMakeLists.txt`의 버전과 다르면 실패한다.
  SignPath가 설정돼 있으면 서명을 요청하고, 서명된(또는 아직 설정 전이면 서명 없는) 파일로 GitHub 릴리스 초안을 만든다.
  릴리스 초안은 내용을 확인한 뒤 손으로 게시한다.
- 새 버전: `app/CMakeLists.txt`의 `project(dbaro VERSION …)`과 엔진 버전(`engine/build.gradle.kts`, `Support.kt`)을 올리고,
  새 기능을 `docs/releases/<버전>.md`에 영어로 적는다 (릴리스 설명에 붙는다). 커밋한 뒤 `v<버전>` 태그를 푸시한다.
- SignPath는 [SignPath Foundation](https://signpath.org/)의 무료 오픈소스 서명을 쓴다. 인증서의 게시자는 SignPath Foundation이다.
  서명 요청은 SignPath 웹에서 승인해야 진행된다 (워크플로는 최대 1시간 기다린다).
- 저장소 설정 (Settings → Secrets and variables → Actions):

| 이름 | 종류 | 값 |
|---|---|---|
| `SIGNPATH_API_TOKEN` | Secret | SignPath에서 만든 CI 사용자(submitter 권한)의 API 토큰 |
| `SIGNPATH_ORGANIZATION_ID` | Variable | SignPath 조직 ID. 이 값이 있어야 서명 단계가 돈다 |
| `SIGNPATH_PROJECT_SLUG` | Variable | SignPath 프로젝트 슬러그 (없으면 `dbaro`) |
| `SIGNPATH_SIGNING_POLICY_SLUG` | Variable | 서명 정책 슬러그 (없으면 `release-signing`) |

- SignPath 프로젝트의 기본 아티팩트 구성에는 [`packaging/windows/signpath-artifact-configuration.xml`](packaging/windows/signpath-artifact-configuration.xml)을 넣는다.
  MSI 안과 ZIP 안의 `dbaro.exe`, `dbaro-cli.exe`에 서명한 뒤 MSI에 서명하고, 제품 이름(DBaro)과 버전이 맞는지 확인한다.
- 서명된 파일은 `scripts\verify-signatures-windows.ps1`이 MSI와 ZIP을 풀어 모든 exe·dll의 서명을 확인한다.

## 다른 프로그램에서 바로 접속 (`--connect`)

DB 접근 제어 솔루션(Chakra Max 등)의 "접속" 단추나 다른 프로그램이 `dbaro.exe`를 실행하며 접속 정보를 넘기면, DBaro가 그 DB에 바로 붙는다.

```text
dbaro.exe --connect --type=Oracle --host=10.0.0.5 --port=1521 --db=ORCLPDB --user=scott --password=tiger
```

- 같은 DB·계정(종류, 호스트, 포트, 계정, 서비스 이름·DB)의 저장된 연결이 있으면 그 연결 창을 연다. 없으면 연결을 새로 저장하고 바로 접속한다.
- 넘어온 비밀번호는 DBaro가 켜져 있는 동안만 쓰고 저장하지 않는다 (새로 저장하는 연결은 비밀번호 저장을 끈다).
- Oracle 서비스 이름처럼 꼭 필요한 값이 없거나 DB 종류를 모르면 연결 편집 창이 열린다. 채우고 OK면 접속, 취소하면 만든 연결을 지운다.
- 값은 늘 `--이름=값` 꼴이다: `type`(Oracle, Tibero, MySQL, MariaDB, PostgreSQL), `host`, `port`, `db`(Oracle·Tibero 서비스 이름, 그 밖의 DB 이름), `user`, `password`, `role`(Oracle default·sysdba·sysoper: 아직 default만), `name`(새로 저장할 때의 이름).
  바뀌지 않은 템플릿 자리(`<%database%>`)는 빈 값으로 보고, 따옴표째 넘어와도 벗긴다.
- DBaro가 이미 켜져 있으면 그 DBaro로 넘긴다. 다른 사용자 계정의 프로그램은 실행 인자(비밀번호 포함)를 볼 수 없지만, 같은 사용자의 프로그램은 볼 수 있다.

Chakra Max Universal Client는 데이터베이스 목록에서 오른쪽 클릭 → 프로그램 설정 → 사용자 정의에 프로그램 경로(`%LOCALAPPDATA%\Programs\DBaro\dbaro.exe`)와 실행 인자를 이렇게 넣는다.

```text
--connect "--type=<%driver_name%>" "--host=<%address%>" "--port=<%port%>" "--db=<%database%>" "--user=<%account%>" "--password=<%password%>" "--role=<%mode%>"
```

## 문서

- [아키텍처](docs/architecture.md)
- [통신 규약](protocol/README.md)
- [성능 기준](bench/README.md)
