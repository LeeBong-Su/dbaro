#pragma once

#include "core/ConnectionProfile.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QStringList>

#include <functional>
#include <memory>

namespace AiBridge {
class Call;
}
class AiDbTools;
class ConnectionStore;
class EngineClient;
class MetadataService;

// dbaro-cli mcp: DBaro의 DB 도구를 MCP(Model Context Protocol) 서버로 낸다 (표준 입출력, 줄마다 JSON-RPC 2.0).
// 사용자가 자기 Claude Code·Claude Desktop에 등록해 자기 로그인으로 쓴다. DBaro는 Claude를 부르지 않는다.
//
//   claude mcp add --transport stdio --scope user dbaro -- "C:\...\dbaro-cli.exe" mcp
//
// - 도구: list_connections, list_schemas, list_tables, describe_table, get_ddl, run_query, explain_query, open_in_dbaro.
//   그리고 진단 도구(AiDiagnostics). PostgreSQL 연결이 있으면 list_databases와 database 인자 (같은 서버의 다른 DB로 따로 접속한다)
//   GUI의 AI 도우미와 같은 코드(AiDbTools)라 읽기 전용 검사·행 수 제한·결과 형식이 같다
// - 연결은 DBaro에 저장한 것 (연결 목록 파일, 자격 증명 관리자의 비밀번호). 비밀번호를 저장하지 않은 연결은 못 쓴다
//   (표준 입력이 프로토콜이라 물을 수 없다. DBARO_PASSWORD가 있으면 그것)
// - 운영 연결의 run_query는 실행 중인 DBaro가 창을 띄워 사용자에게 묻는다. DBaro가 꺼져 있으면 막는다
//   (--allow-production이면 묻지 않는다). 구조 읽기와 예상 계획은 묻지 않는다
// - 실행 중인 DBaro에서 읽는 것 (AiBridge): read_editor, read_result, show_chart. save_note는 DBaro가 묻고 저장한다
// - 프롬프트(prompts): Claude Code에서 /mcp__dbaro__tune_sql 처럼 부르는 정해 둔 질문
// - 데이터를 바꾸는 SQL은 실행하지 않고 open_in_dbaro로 DBaro의 새 쿼리 탭에 넣는다
// - 표준 출력에는 프로토콜 메시지만 쓴다. 안내·오류는 표준 오류로
class McpServer : public QObject
{
    Q_OBJECT

public:
    struct Options
    {
        QStringList connections; // 쓸 연결 (이름 또는 id). 비면 저장된 연결 모두
        bool allowProduction = false;
        int maxRows = 100;
        bool sendRows = true;
        QString connectionsFile; // 비면 DBaro의 연결 목록
    };
    using Writer = std::function<void(const QByteArray &line)>;
    // open_in_dbaro: DBaro를 이 인자로 실행한다 (이미 떠 있으면 그 창이 받는다). 테스트 도구가 바꾼다
    using Launcher = std::function<bool(const QStringList &arguments, QString *error)>;

    explicit McpServer(QObject *parent = nullptr);
    ~McpServer() override;

    // 명령줄: dbaro-cli mcp [옵션]. 표준 입력이 닫힐 때까지 돈다
    int run(const QStringList &arguments);
    static QString usage();

    // 옵션과 연결을 읽는다 (run이 부른다. 테스트는 직접). 안 되면 false와 error
    bool setUp(const Options &options, QString *error);
    // 받은 줄 하나 처리. 답은 writer로 (알림이면 답이 없다)
    void handleLine(const QByteArray &line);
    void setWriter(Writer writer) { m_writer = std::move(writer); }
    void setLauncher(Launcher launcher) { m_launcher = std::move(launcher); }

    QJsonArray toolDefinitions() const;
    QString instructions() const;
    static QJsonArray promptDefinitions();

private:
    struct Call
    {
        QJsonValue id;
        QString name;
        QJsonObject arguments;
    };
    using Done = std::function<void(const QString &text, bool isError)>;

    void reply(const QJsonValue &id, const QJsonObject &result);
    void replyError(const QJsonValue &id, int code, const QString &message);
    void startNext();
    void runTool(const Call &call, Done done);
    void runDatabaseTool(const Call &call, const ConnectionProfile &profile, const QString &database, Done done);
    // 실행 중인 DBaro에 묻는다 (AiBridge). done의 reached가 거짓이면 DBaro가 없다
    void askDbaro(QJsonObject request, int timeoutMs, std::function<void(bool reached, const QJsonObject &reply)> done);
    void runWindowTool(const Call &call, const ConnectionProfile *profile, Done done); // read_editor, read_result, show_chart, save_note
    void approveQuery(const ConnectionProfile &profile, const QString &database, const QString &sql, std::function<void(const QString &problem)> done);
    void getPrompt(const QJsonValue &id, const QJsonObject &params);
    void listConnections(Done done);
    void openInDbaro(const ConnectionProfile &profile, const QString &database, const QJsonObject &arguments, Done done);
    void listDatabases(const ConnectionProfile &profile, Done done);
    bool hasDatabases() const; // 다른 DB로 바꿀 수 있는 연결(PostgreSQL)이 있다
    const ConnectionProfile *findProfile(const QString &key, QString *error) const;
    bool passwordFor(const ConnectionProfile &profile, QString *password, QString *error) const;
    // database: PostgreSQL에서 접속 설정과 다른 DB (비면 접속 설정의 DB). 도구·기본 스키마는 DB마다 따로 둔다
    AiDbTools *toolsFor(const ConnectionProfile &profile, const QString &database);
    void withDefaultSchema(const QString &metadataId, std::function<void()> next);
    bool launchDbaro(const QStringList &arguments, QString *error) const;

    Options m_options;
    std::unique_ptr<ConnectionStore> m_store;
    QList<ConnectionProfile> m_profiles;
    EngineClient *m_engine = nullptr;
    MetadataService *m_metadata = nullptr;
    QHash<QString, AiDbTools *> m_tools;          // 메타데이터 id(연결 id, 다른 DB면 #db=DB) → 도구 (자기 읽기 전용 세션)
    QHash<QString, QString> m_defaultSchemas;      // 메타데이터 id → 접속했을 때의 스키마
    QString m_callSchema;                          // 지금 도구 호출의 schema 인자
    QList<Call> m_queue;                           // 도구 호출은 하나씩
    bool m_busy = false;
    QJsonValue m_running;                          // 처리하는 호출의 id
    QPointer<AiBridge::Call> m_bridgeCall;         // DBaro의 답을 기다리는 중
    double m_readResult = 0;                       // 마지막에 읽은 결과의 번호 (show_chart, 다른 행 읽기)
    Writer m_writer;
    Launcher m_launcher;
};
