cmake_minimum_required(VERSION 3.21)

project(dbaro VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Qt 6.8 이상 (개발 PC는 6.10.3). LGPLv3로 쓰려면 동적 링크를 유지한다.
find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Network Svg)
# .xlsx(ZIP) 읽기에 Qt의 QZipReader를 쓴다 (Qt 비공개 API: Qt를 올릴 때 확인한다)
find_package(Qt6 6.8 REQUIRED COMPONENTS CorePrivate)
qt_standard_project_setup()

# 앱 코드 전체. 실행 파일과 이후의 테스트가 함께 링크한다.
qt_add_library(dbaro_lib STATIC
    src/cli/CliApp.cpp
    src/cli/CliApp.h
    src/cli/CliConsole.cpp
    src/cli/CliConsole.h
    src/cli/McpServer.cpp
    src/cli/McpServer.h
    src/core/ConnectSpec.cpp
    src/core/LaunchRequest.cpp
    src/core/LaunchRequest.h
    src/core/ConnectSpec.h
    src/core/ConnectionProfile.cpp
    src/core/ConnectionProfile.h
    src/core/ConnectionStore.cpp
    src/core/ConnectionStore.h
    src/core/DataImport.cpp
    src/core/DataImport.h
    src/core/ErdLayoutStore.cpp
    src/core/ErdLayoutStore.h
    src/core/CapturedSql.cpp
    src/core/CapturedSql.h
    src/core/MonitorTrend.cpp
    src/core/MonitorTrend.h
    src/core/PlanDiff.cpp
    src/core/PlanDiff.h
    src/core/PlanStore.cpp
    src/core/PlanStore.h
    src/core/QueryHistory.cpp
    src/core/QueryHistory.h
    src/core/ResultEdits.cpp
    src/core/ResultEdits.h
    src/core/ResultChart.cpp
    src/core/ResultChart.h
    src/core/ResultProfile.cpp
    src/core/ResultProfile.h
    src/core/ResultExport.cpp
    src/core/ResultExport.h
    src/core/ScriptFolders.cpp
    src/core/ScriptFolders.h
    src/core/SecretStore.cpp
    src/core/SecretStore.h
    src/core/SqlBinds.cpp
    src/core/SqlBinds.h
    src/core/SqlCompletion.cpp
    src/core/SqlCompletion.h
    src/core/SqlDialect.h
    src/core/SqlFormatter.cpp
    src/core/SqlFormatter.h
    src/core/SqlIdentifiers.cpp
    src/core/SqlIdentifiers.h
    src/core/SqlInspect.cpp
    src/core/SqlInspect.h
    src/core/SqlLexer.cpp
    src/core/SqlLexer.h
    src/core/SchemaSync.cpp
    src/core/SchemaSync.h
    src/core/DataSync.cpp
    src/core/DataSync.h
    src/core/SqlRename.cpp
    src/core/SqlRename.h
    src/core/SensitiveData.cpp
    src/core/SensitiveData.h
    src/core/SqlSafety.cpp
    src/core/SqlSafety.h
    src/core/SqlSnippets.cpp
    src/core/SqlSnippets.h
    src/core/SqlSplitter.cpp
    src/core/SqlSplitter.h
    src/core/TextDiff.cpp
    src/core/TextDiff.h
    src/core/TextFile.cpp
    src/core/TextFile.h
    src/core/TextTable.cpp
    src/core/TextTable.h
    src/core/WorkspaceStore.cpp
    src/core/WorkspaceStore.h
    src/ipc/EngineClient.cpp
    src/ipc/EngineClient.h
    src/ai/AiAgent.cpp
    src/ai/AiAgent.h
    src/ai/AiChatStore.cpp
    src/ai/AiChatStore.h
    src/ai/AiNoteStore.cpp
    src/ai/AiNoteStore.h
    src/ai/AiSettings.cpp
    src/ai/AiSettings.h
    src/ai/AiUsage.cpp
    src/ai/AiUsage.h
    src/ai/ClaudeClient.cpp
    src/ai/ClaudeClient.h
    src/ui/AiChatList.cpp
    src/ui/AiChatList.h
    src/ui/AiDbTools.cpp
    src/ui/AiDbTools.h
    src/ui/AiDiagnostics.cpp
    src/ui/AiEditBox.cpp
    src/ui/AiDiagnostics.h
    src/ui/AiEditBox.h
    src/ui/AiNotesDialog.cpp
    src/ui/AiNotesDialog.h
    src/ui/AiPanel.cpp
    src/ui/AiPanel.h
    src/ui/AiBridge.cpp
    src/ui/AiBridge.h
    src/ui/AiResultTools.cpp
    src/ui/AiResultTools.h
    src/ui/AiSettingsDialog.cpp
    src/ui/AiSettingsDialog.h
    src/ui/AppController.cpp
    src/ui/AppController.h
    src/ui/BindPanel.cpp
    src/ui/BlockSelectTextView.cpp
    src/ui/BlockSelectTextView.h
    src/ui/ClaudeCodeDialog.cpp
    src/ui/ClaudeCodeDialog.h
    src/ui/ClaudeCodeLauncher.cpp
    src/ui/ClaudeCodeLauncher.h
    src/ui/BindPanel.h
    src/ui/BusyIndicator.cpp
    src/ui/BusyIndicator.h
    src/ui/ConnectionBar.cpp
    src/ui/ConnectionBar.h
    src/ui/ConnectionDialog.cpp
    src/ui/ConsoleTab.cpp
    src/ui/ConsoleTab.h
    src/ui/ConnectionDialog.h
    src/ui/EditorTabs.cpp
    src/ui/EditorTabs.h
    src/ui/ExportDialog.cpp
    src/ui/ExportDialog.h
    src/ui/FindBar.cpp
    src/ui/FindBar.h
    src/ui/FontZoom.cpp
    src/ui/FontZoom.h
    src/ui/HistoryDialog.cpp
    src/ui/HistoryDialog.h
    src/ui/ImportDialog.cpp
    src/ui/ImportDialog.h
    src/ui/Language.cpp
    src/ui/Language.h
    src/ui/LauncherWindow.cpp
    src/ui/LauncherWindow.h
    src/ui/Icons.cpp
    src/ui/Icons.h
    src/ui/MainWindow.cpp
    src/ui/MainWindow.h
    src/ui/MetadataService.cpp
    src/ui/MetadataService.h
    src/ui/MonitorTab.cpp
    src/ui/MonitorTab.h
    src/ui/ErdView.cpp
    src/ui/ErdView.h
    src/ui/MonitorTrendPanel.cpp
    src/ui/MonitorTrendPanel.h
    src/ui/PlanCompareTab.cpp
    src/ui/PlanCompareTab.h
    src/ui/RenameDialog.cpp
    src/ui/RenameDialog.h
    src/ui/ReverseDialog.cpp
    src/ui/ReverseDialog.h
    src/ui/ReverseTab.cpp
    src/ui/ReverseTab.h
    src/ui/DdlDiffView.cpp
    src/ui/DdlDiffView.h
    src/ui/SchemaCompareDialog.cpp
    src/ui/SchemaCompareDialog.h
    src/ui/SchemaCompareTab.cpp
    src/ui/SchemaCompareTab.h
    src/ui/DataCompareTab.cpp
    src/ui/DataCompareTab.h
    src/ui/ObjectExplorer.cpp
    src/ui/ObjectExplorer.h
    src/ui/PlanView.cpp
    src/ui/PlanView.h
    src/ui/QuerySession.cpp
    src/ui/QuerySession.h
    src/ui/QueryTab.cpp
    src/ui/QueryTab.h
    src/ui/ChartPanel.cpp
    src/ui/ChartPanel.h
    src/ui/ChartView.cpp
    src/ui/ChartView.h
    src/ui/ResultModel.cpp
    src/ui/ResultModel.h
    src/ui/ResultPanel.cpp
    src/ui/ResultPanel.h
    src/ui/ScrollHelpers.cpp
    src/ui/ScrollHelpers.h
    src/ui/PlanObjectWindow.cpp
    src/ui/PlanObjectWindow.h
    src/ui/ScriptFoldersDialog.cpp
    src/ui/ScriptFoldersDialog.h
    src/ui/SingleInstance.cpp
    src/ui/SingleInstance.h
    src/ui/SnippetDialog.cpp
    src/ui/SnippetDialog.h
    src/ui/SqlCompleter.cpp
    src/ui/SqlCompleter.h
    src/ui/SqlEditor.cpp
    src/ui/SqlEditor.h
    src/ui/SqlInspector.cpp
    src/ui/SqlInspector.h
    src/ui/SqlHighlighter.cpp
    src/ui/SqlHighlighter.h
    src/ui/TableDetailTab.cpp
    src/ui/TableDetailTab.h
    src/ui/TestDataDialog.cpp
    src/ui/TestDataDialog.h
    src/ui/UsersTab.cpp
    src/ui/InvalidObjectsTab.cpp
    src/ui/SourceSearchTab.cpp
    src/ui/MultiRunTab.cpp
    src/ui/DbToolTab.cpp
    src/ui/ParametersTab.cpp
    src/ui/StatisticsTab.cpp
    src/ui/JobsTab.cpp
    src/ui/HealthCheckTab.cpp
    src/ui/UsersTab.h
    src/ui/InvalidObjectsTab.h
    src/ui/SourceSearchTab.h
    src/ui/MultiRunTab.h
    src/ui/DbToolTab.h
    src/ui/ParametersTab.h
    src/ui/StatisticsTab.h
    src/ui/JobsTab.h
    src/ui/HealthCheckTab.h
    src/ui/Theme.cpp
    src/ui/Theme.h
    src/ui/UiHelpers.h
    src/ui/WindowsIntegration.cpp
    src/ui/WindowsIntegration.h
)

# 자체 아이콘 (:/icons/<이름>.svg)
qt_add_resources(dbaro_lib "icons"
    PREFIX "/"
    BASE "resources"
    FILES
        resources/icons/add.svg
        resources/icons/ai.svg
        resources/icons/close.svg
        resources/icons/column.svg
        resources/icons/commit.svg
        resources/icons/connection-add.svg
        resources/icons/connections.svg
        resources/icons/console.svg
        resources/icons/database.svg
        resources/icons/dbaro.svg
        resources/icons/explain.svg
        resources/icons/explain-actual.svg
        resources/icons/folder.svg
        resources/icons/hide.svg
        resources/icons/key.svg
        resources/icons/monitor.svg
        resources/icons/object.svg
        resources/icons/rollback.svg
        resources/icons/routine.svg
        resources/icons/run-script.svg
        resources/icons/run.svg
        resources/icons/schema.svg
        resources/icons/snippet.svg
        resources/icons/stop.svg
        resources/icons/table.svg
        resources/icons/view.svg
)

# 화면 글 번역 (Qt Linguist). 기본은 영어이고, View → Language에서 한국어를 고르면 다음 실행부터 쓴다 (ui/Language).
# 소스의 tr() 글을 translations/dbaro_ko.ts 로 다시 뽑기: cmake --build <빌드 폴더> --target update_translations
# 빌드할 때 .qm으로 만들어 :/i18n/ 에 넣는다. Qt 기본 창·메뉴 번역(qtbase_ko.qm)도 함께 넣는다.
find_package(Qt6 6.8 REQUIRED COMPONENTS LinguistTools)
qt_add_translations(TARGETS dbaro_lib
    TS_FILES translations/dbaro_ko.ts
    RESOURCE_PREFIX "/i18n"
    LUPDATE_OPTIONS -locations none -no-obsolete
)
set(DBARO_QT_TRANSLATIONS "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_TRANSLATIONS}")
if(EXISTS "${DBARO_QT_TRANSLATIONS}/qtbase_ko.qm")
    configure_file("${DBARO_QT_TRANSLATIONS}/qtbase_ko.qm" "${CMAKE_CURRENT_BINARY_DIR}/i18n/qtbase_ko.qm" COPYONLY)
    qt_add_resources(dbaro_lib "qt_translations"
        PREFIX "/i18n"
        BASE "${CMAKE_CURRENT_BINARY_DIR}/i18n"
        FILES "${CMAKE_CURRENT_BINARY_DIR}/i18n/qtbase_ko.qm"
    )
else()
    message(WARNING "qtbase_ko.qm was not found in ${DBARO_QT_TRANSLATIONS}: Qt's own dialogs and menus stay in English in Korean.")
endif()

target_include_directories(dbaro_lib PUBLIC src)

target_link_libraries(dbaro_lib PUBLIC
    Qt6::Widgets
    Qt6::Network
    Qt6::Svg
)
target_link_libraries(dbaro_lib PRIVATE Qt6::CorePrivate)

if(WIN32)
    # SecretStore: Windows 자격 증명 관리자 (CredWriteW 등)
    # WindowsIntegration: 작업 표시줄 점프 목록(COM), 창 테두리 색(DWM)
    target_link_libraries(dbaro_lib PRIVATE Advapi32 Ole32 Shell32 Propsys Shlwapi Dwmapi User32)
endif()

qt_add_executable(dbaro
    src/main.cpp
)

target_link_libraries(dbaro PRIVATE dbaro_lib)
target_compile_definitions(dbaro PRIVATE DBARO_VERSION="${PROJECT_VERSION}")

if(WIN32)
    # 실행 파일 아이콘과 버전 정보 (탐색기, 작업 표시줄, 설치 프로그램에 보인다)
    set(DBARO_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/dbaro.ico")
    configure_file(resources/dbaro.rc.in "${CMAKE_CURRENT_BINARY_DIR}/dbaro.rc" @ONLY)
    target_sources(dbaro PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dbaro.rc")
endif()

set_target_properties(dbaro PROPERTIES
    WIN32_EXECUTABLE ON
    MACOSX_BUNDLE ON
)

# 명령줄 도구 (콘솔 프로그램). GUI와 같은 폴더에 두고 같은 연결 목록·비밀번호·실행 기록을 쓴다.
qt_add_executable(dbaro-cli
    src/cli/main.cpp
)
target_link_libraries(dbaro-cli PRIVATE dbaro_lib)
target_compile_definitions(dbaro-cli PRIVATE DBARO_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_sources(dbaro-cli PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/dbaro.rc")
endif()
set_target_properties(dbaro-cli PROPERTIES
    WIN32_EXECUTABLE OFF
    MACOSX_BUNDLE OFF
)

# 앱 단위 테스트 (ctest). 배포 스크립트는 실행 파일만 빌드하므로 배포본에는 들어가지 않는다.
option(DBARO_BUILD_TESTS "Build the app unit tests" ON)
if(DBARO_BUILD_TESTS)
    find_package(Qt6 6.8 COMPONENTS Test)
    if(Qt6Test_FOUND)
        enable_testing()
        qt_add_executable(dbaro_tests
            tests/SqlRenameTest.cpp
        )
        target_link_libraries(dbaro_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_tests COMMAND dbaro_tests)

        # 문장 나누기: CLI가 한 줄씩 받을 때 닫히지 않은 /* 주석 알아보기
        qt_add_executable(dbaro_splitter_tests
            tests/SqlSplitterTest.cpp
        )
        target_link_libraries(dbaro_splitter_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_splitter_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_splitter_tests COMMAND dbaro_splitter_tests)

        # AI 도우미: 가짜 Claude API 서버로 스트리밍·도구 루프 확인 (네트워크 밖으로 나가지 않는다)
        qt_add_executable(dbaro_ai_tests
            tests/AiAgentTest.cpp
        )
        target_link_libraries(dbaro_ai_tests PRIVATE dbaro_lib Qt6::Test Qt6::Network)
        set_target_properties(dbaro_ai_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_ai_tests COMMAND dbaro_ai_tests)

        # 개인 정보 가리기: 컬럼 이름 목록, 별칭·하위 조회·UNION 따라가기, 값의 모양, 번호 매기기
        qt_add_executable(dbaro_mask_tests
            tests/SensitiveDataTest.cpp
        )
        target_link_libraries(dbaro_mask_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_mask_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_mask_tests COMMAND dbaro_mask_tests)

        # 결과 분석: 컬럼 통계, 벗어난 값·빠진 날·중복, AI가 읽는 글과 차트 설정
        qt_add_executable(dbaro_profile_tests
            tests/ResultProfileTest.cpp
        )
        target_link_libraries(dbaro_profile_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_profile_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_profile_tests COMMAND dbaro_profile_tests)

        # Claude Code(MCP 서버)가 실행 중인 DBaro의 창을 읽고 묻는 길 (AiBridge)
        qt_add_executable(dbaro_bridge_tests
            tests/AiBridgeTest.cpp
        )
        target_link_libraries(dbaro_bridge_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_bridge_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_bridge_tests COMMAND dbaro_bridge_tests)

        # ERD 배치 저장 (저장소, 되살리기, 끌어 옮김 알림)
        qt_add_executable(dbaro_erd_tests
            tests/ErdLayoutTest.cpp
        )
        target_link_libraries(dbaro_erd_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_erd_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_erd_tests COMMAND dbaro_erd_tests)

        # Top SQL: Oracle SQL_ID를 쿼리 탭으로 열 때의 글과 바인드 값
        qt_add_executable(dbaro_topsql_tests
            tests/CapturedSqlTest.cpp
        )
        target_link_libraries(dbaro_topsql_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_topsql_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_topsql_tests COMMAND dbaro_topsql_tests)

        # 바인드 변수 패널: 값 채우기, Execute·Cancel·Esc, 기다리는 동안 SQL을 고치면 실행하지 않기
        qt_add_executable(dbaro_bind_tests
            tests/BindPanelTest.cpp
        )
        target_link_libraries(dbaro_bind_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_bind_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_bind_tests COMMAND dbaro_bind_tests)

        # SQL 에디터: 고른 글자 대문자로·소문자로 (오른쪽 클릭 메뉴, Ctrl+Shift+U·L, 세로 선택)
        qt_add_executable(dbaro_editor_tests
            tests/SqlEditorCaseTest.cpp
        )
        target_link_libraries(dbaro_editor_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_editor_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_editor_tests COMMAND dbaro_editor_tests)

        # 결과 차트: 값 읽기, 축·값 컬럼 고르기, 차트 데이터와 눈금, 결과 창의 차트 화면
        qt_add_executable(dbaro_chart_tests
            tests/ResultChartTest.cpp
        )
        target_link_libraries(dbaro_chart_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_chart_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_chart_tests COMMAND dbaro_chart_tests)

        # 모니터 추이: 세션 목록에서 표본 만들기, 끊긴 자리·기간, 차트 데이터, 추이 화면, 실제 DB의 모니터 탭
        qt_add_executable(dbaro_trend_tests
            tests/MonitorTrendTest.cpp
        )
        target_link_libraries(dbaro_trend_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_trend_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_trend_tests COMMAND dbaro_trend_tests)

        # 실행 계획 비교: 단계 맞대기, 값 견주기, 받아 둔 계획, 비교 탭, 실제 DB의 예상·실제·공유 풀 계획
        qt_add_executable(dbaro_plan_compare_tests
            tests/PlanCompareTest.cpp
        )
        target_link_libraries(dbaro_plan_compare_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_plan_compare_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_plan_compare_tests COMMAND dbaro_plan_compare_tests)

        # 테스트 데이터 만들기: 대화 상자(방법·미리보기·설정 오류), 나눠 넣기, 스크립트 (실제 DB가 있으면)
        qt_add_executable(dbaro_test_data_tests
            tests/TestDataTest.cpp
        )
        target_link_libraries(dbaro_test_data_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_test_data_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_test_data_tests COMMAND dbaro_test_data_tests)

        # 사용자·권한: GRANT 문장 만들기, 권한 주기 창, 사용자·권한 탭, 테이블 상세의 권한 (실제 DB가 있으면)
        qt_add_executable(dbaro_users_tests
            tests/UsersTest.cpp
        )
        target_link_libraries(dbaro_users_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_users_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_users_tests COMMAND dbaro_users_tests)

        # PL/SQL 편집·컴파일 (Oracle): 쿼리 탭 컴파일 오류 밑줄·탭, INVALID 객체 탭, 탐색기 패키지·INVALID 표시, CLI SHOW ERRORS
        qt_add_executable(dbaro_plsql_tests
            tests/PlSqlTest.cpp
        )
        target_link_libraries(dbaro_plsql_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_plsql_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_plsql_tests COMMAND dbaro_plsql_tests)

        # DB 안 소스 검색 (찾은 줄 찾아가기, 소스 검색 탭, 창에서 그 줄 열기), 여러 DB에 같은 SQL 실행 탭
        qt_add_executable(dbaro_multidb_tests
            tests/MultiDbTest.cpp
        )
        target_link_libraries(dbaro_multidb_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_multidb_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_multidb_tests COMMAND dbaro_multidb_tests)

        # 운영 도구 탭: 파라미터 보기·비교, 통계 정보, 작업(Job)
        qt_add_executable(dbaro_ops_tests
            tests/OpsTabsTest.cpp
        )
        target_link_libraries(dbaro_ops_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_ops_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_ops_tests COMMAND dbaro_ops_tests)

        # SQL 스니펫: 자리 표시, 저장·불러오기, 줄임말 + Tab으로 펼치기·자리 옮기기, 자동완성 목록, 관리 창
        qt_add_executable(dbaro_snippet_tests
            tests/SqlSnippetTest.cpp
        )
        target_link_libraries(dbaro_snippet_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_snippet_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_snippet_tests COMMAND dbaro_snippet_tests)

        # 쿼리 탭 세션: 수동 커밋의 "커밋 안 된 변경" 표시 (SELECT ... FOR UPDATE 포함, 실제 DB가 있으면)
        qt_add_executable(dbaro_session_tests
            tests/QuerySessionTest.cpp
        )
        target_link_libraries(dbaro_session_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_session_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_session_tests COMMAND dbaro_session_tests)

        # 화면 언어: 기본 영어, 한국어 번역(DBaro·Qt 기본 창)이 리소스에서 걸리는지
        qt_add_executable(dbaro_language_tests
            tests/LanguageTest.cpp
        )
        target_link_libraries(dbaro_language_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_language_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_language_tests COMMAND dbaro_language_tests)

        # --connect: 다른 프로그램이 넘긴 접속 정보 읽기, 저장된 연결 찾기, 새 연결
        qt_add_executable(dbaro_launch_tests
            tests/LaunchRequestTest.cpp
        )
        target_link_libraries(dbaro_launch_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_launch_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_launch_tests COMMAND dbaro_launch_tests)

        # 스키마 비교: 줄 맞춤 diff, 고른 변경으로 스크립트, 비교 탭 (엔진 없이 결과를 넣어서)
        qt_add_executable(dbaro_schema_compare_tests
            tests/SchemaCompareTest.cpp
        )
        target_link_libraries(dbaro_schema_compare_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_schema_compare_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_schema_compare_tests COMMAND dbaro_schema_compare_tests)

        # 연결 관리 창: Add로 만들고 비워 둔 연결은 저장할 때 버리기
        qt_add_executable(dbaro_connection_dialog_tests
            tests/ConnectionDialogTest.cpp
        )
        target_link_libraries(dbaro_connection_dialog_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_connection_dialog_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_connection_dialog_tests COMMAND dbaro_connection_dialog_tests)

        # 연결 선택 창: 목록 오른쪽 클릭 메뉴, Ctrl+N 새 연결
        qt_add_executable(dbaro_launcher_tests
            tests/LauncherWindowTest.cpp
        )
        target_link_libraries(dbaro_launcher_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_launcher_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_launcher_tests COMMAND dbaro_launcher_tests)

        # SQL 검사: 없는 테이블·컬럼, 모호한 컬럼, WHERE 없는 UPDATE·DELETE, 틀린 경고를 내지 않는지, 리팩토링
        qt_add_executable(dbaro_inspect_tests
            tests/SqlInspectTest.cpp
        )
        target_link_libraries(dbaro_inspect_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_inspect_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_inspect_tests COMMAND dbaro_inspect_tests)

        # SQL 정렬의 CREATE TABLE·VIEW, CLI 글자 표의 여러 줄 값
        qt_add_executable(dbaro_formatter_tests
            tests/SqlFormatterTest.cpp
        )
        target_link_libraries(dbaro_formatter_tests PRIVATE dbaro_lib Qt6::Test)
        set_target_properties(dbaro_formatter_tests PROPERTIES WIN32_EXECUTABLE OFF MACOSX_BUNDLE OFF)
        add_test(NAME dbaro_formatter_tests COMMAND dbaro_formatter_tests)
    endif()
endif()
