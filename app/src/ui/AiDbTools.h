#pragma once

#include "ai/AiAgent.h"
#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlDialect.h"

#include <QCborMap>
#include <QJsonArray>
#include <QObject>
#include <QPointer>

#include <functional>

class EngineClient;
class MetadataService;
class QuerySession;
class ResultMasker;
class QMessageBox;
class QWidget;

// AI 도우미가 쓰는 DB 도구. 모두 DBaro가 이 PC에서 실행하고 결과 글만 모델에 돌려준다.
// GUI의 AI 도우미 창과 MCP 서버(dbaro-cli mcp, 사용자의 Claude Code·Claude Desktop이 부른다)가 함께 쓴다.
// - list_schemas, list_tables, describe_table, get_ddl: 메타데이터 세션 (탐색기·자동완성과 같은 캐시)
// - run_query: 문장 하나, 읽기 전용(SELECT·WITH·SHOW·DESCRIBE·EXPLAIN)만. 자기 세션(읽기 전용 연결, 자동 커밋)에서
//   최대 maxRows행. 운영 DB이거나 설정에서 켜면 실행 전에 사용자에게 묻는다. 결과 값을 보내지 않게 설정할 수 있다.
//   개인 정보로 보이는 값은 가린다 (SensitiveData, 설정에서 끄거나 컬럼 이름 목록을 고친다)
// - explain_query: 예상 실행 계획 (문장은 실행하지 않는다)
// - 진단 도구 (AiDiagnostics): health_check, list_sessions, lock_waits, top_sql, sql_plan, table_stats, list_parameters,
//   space_usage, list_jobs. 시스템 뷰를 읽는 엔진 메서드를 자기 세션에서 부른다. 결과 값을 보내지 않으면 SQL 안의 값을 가린다
// - propose_sql: 실행하지 않고 사용자에게 보여 준다 (쿼리 탭에서 열기). 데이터·구조를 바꾸는 SQL은 이것으로만
class AiDbTools : public QObject
{
    Q_OBJECT

public:
    struct Context
    {
        MetadataService *metadata = nullptr;
        EngineClient *engine = nullptr;
        std::function<QString()> metadataId;    // 지금 보고 있는 DB의 메타데이터 id
        std::function<QString()> currentSchema; // 지금 쿼리 탭의 스키마
        std::function<bool(ConnectSpec *spec)> connectSpec; // 비밀번호를 물어 접속 정보를 만든다
        std::function<ConnectionProfile()> profile;
        QWidget *dialogParent = nullptr;

        // run_query의 행 수와 결과 값 보내기. 없으면 AI 도우미 설정(AiSettings)
        struct QueryPolicy
        {
            int maxRows = 100;
            bool sendRows = true;
            bool maskPersonal = true;
            QStringList sensitiveColumns; // SensitiveData의 목록
        };
        std::function<QueryPolicy()> policy;
        // run_query 실행 전 확인. false면 실행하지 않고 reason을 돌려준다.
        // 없으면 설정(조회마다 묻기)·운영 DB에 따라 확인 창을 띄운다 (GUI). MCP 서버처럼 창이 없으면 꼭 정한다
        std::function<bool(const QString &sql, QString *reason)> approve;
    };

    explicit AiDbTools(const Context &context, QObject *parent = nullptr);
    ~AiDbTools() override;

    static QJsonArray definitions();
    void run(const QString &name, const QJsonObject &input, AiAgent::ToolDone done);
    void disconnectSession();
    QuerySession *session() const { return m_session; }
    // 묻는 창: 문장은 글자 그대로 보이고(꾸밈으로 읽지 않는다), 길면 모두를 자세히 보기에. 기본은 거절
    static QMessageBox *approvalBox(QWidget *parent, const QString &question, const QString &detail, const QString &accept);
    // 사용자에게 물어야 하면(context의 approve, 없으면 운영 DB이거나 조회마다 묻는 설정) 묻는다. 거절이면 false와 모델에 돌려줄 까닭
    bool approved(const QString &question, const QString &sql, const QString &accept, QString *reason) const;
    Context::QueryPolicy queryPolicy() const; // 지금 설정 (context의 policy, 없으면 AI 도우미 설정)
    // Claude Code가 읽을 때: dbaro-cli mcp의 행 수·--no-rows에 DBaro의 AI 설정(값 보내기, 가리기)을 더한다.
    // 어느 한쪽이라도 값을 보내지 않으면 보내지 않는다. 설정은 부를 때마다 읽는다
    static Context::QueryPolicy claudeCodePolicy(int maxRows, bool sendRows);

    // 결과 한 칸을 모델이 읽을 글로: 개인 정보를 가리고, 줄바꿈을 바꾸고, 긴 값을 자른다
    static QString cellText(const QCborValue &value, int column, ResultMasker *masker);

    // 읽기 전용으로 실행해도 되는 문장인지. 안 되면 이유를 돌려준다
    static QString readOnlyProblem(const QString &sql, SqlDialect dialect);
    // 실행 계획을 볼 수 있는 문장인지 (문장 하나, SELECT·DML). 안 되면 이유
    static QString explainProblem(const QString &sql, SqlDialect dialect);

signals:
    void sqlProposed(const QString &sql, const QString &title, const QString &explanation);

private:
    void metadataCall(const QString &method, const QCborMap &params, bool refresh,
                      std::function<void(const QCborMap &result, const QString &error)> done);
    void withSession(std::function<void()> work, std::function<void(const QString &)> fail);
    void withSchemaSession(std::function<void()> work, std::function<void(const QString &)> fail); // 지금 스키마로 맞춘 뒤
    void runQuery(const QJsonObject &input, AiAgent::ToolDone done);
    void explain(const QJsonObject &input, AiAgent::ToolDone done);
    void diagnose(const QString &name, const QJsonObject &input, AiAgent::ToolDone done);
    QString schemaOr(const QJsonObject &input) const;

    Context m_context;
    QuerySession *m_session = nullptr;
    QString m_sessionKey; // 접속한 메타데이터 id (DB가 바뀌면 다시 접속)
};
