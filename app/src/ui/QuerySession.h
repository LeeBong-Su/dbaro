#pragma once

#include "core/ConnectSpec.h"
#include "core/SqlSplitter.h"
#include "ipc/EngineClient.h"

#include <QCborArray>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>

#include <functional>

// 마지막으로 실행한 문장의 결과 요약 (결과 영역 오른쪽 위에 보인다).
struct ExecutionInfo
{
    enum class Kind { None, ResultSet, Update, Other, Plan };

    Kind kind = Kind::None;
    qint64 rows = 0;       // ResultSet: 지금까지 받은 행 수, Update: 영향 받은 행 수
    bool hasMore = false;  // 아직 가져오지 않은 행이 남아 있음
    qint64 executeMs = 0;  // 문장 실행 시간
    qint64 fetchMs = 0;    // 행을 읽어 온 시간 (스크롤로 더 가져온 시간 포함)
    bool actualPlan = false; // Plan: 실행해서 얻은 실제 계획

    qint64 totalMs() const { return executeMs + fetchMs; }
};

// 쿼리 탭 하나의 DB 세션. 엔진의 세션 하나와 짝을 이룬다 (탭마다 별도 연결).
// 여러 문장은 차례로 실행하고, 오류가 나면 거기서 멈춘다.
class QuerySession : public QObject
{
    Q_OBJECT

public:
    explicit QuerySession(EngineClient *engine, QObject *parent = nullptr);
    ~QuerySession() override;

    bool isConnected() const { return !m_sessionId.isEmpty(); }
    bool isConnecting() const { return m_connecting; }
    bool isBusy() const { return m_busy; }
    bool autoCommit() const { return m_autoCommit; }
    bool hasPendingTransaction() const { return m_pendingTransaction; }
    // 수동 커밋에서 트랜잭션이 열려 읽은 테이블의 잠금을 쥐고 있다 (MySQL·MariaDB·PostgreSQL, 바꾼 데이터가 없어도).
    // 다른 세션의 TRUNCATE·ALTER가 커밋·롤백할 때까지 기다린다
    bool hasOpenTransaction() const { return m_openTransaction; }
    QString profileId() const { return m_profileId; }
    // 엔진의 세션 id (접속 전엔 빈 값). 두 세션을 쓰는 엔진 메서드(schemaCompare)에 넘긴다
    QString sessionId() const { return m_sessionId; }
    QString serverInfo() const { return m_serverInfo; }
    // 이 세션의 지금 스키마 (MySQL·MariaDB는 데이터베이스). 모르면 빈 값
    QString currentSchema() const { return m_currentSchema; }

    void connectTo(const ConnectSpec &spec, const QString &profileId, std::function<void(bool)> done = {});
    // 접속 중이면 접속이 끝난 뒤 callback(성공 여부)을 부른다. 이미 접속했으면 바로 true, 접속 중이 아니면 바로 false.
    void whenConnected(std::function<void(bool)> callback);
    // 기본 스키마를 바꾼다: Oracle·Tibero ALTER SESSION SET CURRENT_SCHEMA, PostgreSQL search_path, MySQL·MariaDB USE
    void setSchema(const QString &schema, std::function<void(bool ok)> done = {});
    // 서버에 지금 스키마를 다시 묻는다 (스키마를 바꾸는 문장을 직접 실행했거나 롤백한 뒤). done은 알아낸 스키마로 불린다.
    void refreshCurrentSchema(std::function<void(const QString &schema)> done = {});
    void disconnectFromServer();
    void run(const QList<SqlStatement> &statements, int pageSize = 500, int queryTimeoutSec = 0);
    void fetchMore(int count = 500);
    void cancel();
    // 바쁨 상태와 상관없이 엔진에 cancel을 보낸다 (call로 부른 긴 작업: 스키마 DDL 등)
    void interrupt();
    void commit();
    void rollback();
    void setAutoCommit(bool autoCommit);

    // 실행 계획. 결과는 planReceived, 실패는 statementFailed.
    // 보통은 예상 계획(문장은 실행하지 않음), actual이면 문장을 실행해서 얻은 실제 계획 (바꾼 데이터는 엔진이 되돌린다).
    void explain(const SqlStatement &statement, bool actual = false);
    // 엔진 메서드를 이 세션으로 부른다 (sessionId는 넣어 준다). 모니터 탭의 monitorSessions 등.
    // 접속하지 않았으면 바로 오류로 done을 부른다. 바쁨 상태는 바꾸지 않는다.
    void call(const QString &method, QCborMap params,
              std::function<void(const QCborMap &result, const EngineError &error)> done);
    // 문장 여러 개를 한 번에 엔진으로 보내 차례로 실행한다 (데이터 불러오기, 결과 편집 반영).
    // 결과: executed, failed, skipped, affected, stoppedAt, cancelled, errors[{index, message}], elapsedMs
    void executeBatch(const QStringList &statements, bool stopOnError,
                      std::function<void(const QCborMap &result, const EngineError &error)> done);
    // 테스트 데이터 한 묶음을 넣는다 (엔진 testData, mode insert). 바쁜 동안은 다른 문장을 실행하지 않는다.
    // 결과: inserted, cancelled, error(넣지 못한 까닭, 그 묶음은 되돌림), failedRow, failedValues
    void insertTestData(QCborMap params, std::function<void(const QCborMap &result, const EngineError &error)> done);

    ExecutionInfo executionInfo() const { return m_info; }
    // 바쁜 동안 하는 일 ("Running statement 2 of 5")과 그 문장. 실행 중 표시에 쓴다
    QString activityTitle() const { return m_activityTitle; }
    QString activityDetail() const { return m_activityDetail; }

signals:
    void stateChanged(); // 연결·실행·트랜잭션 상태가 바뀜
    void message(const QString &line, bool isError);
    void serverOutput(const QStringList &lines);
    void resultStarted(const QCborArray &columns);
    void rowsReceived(const QCborArray &rows, bool hasMore);
    void statementFailed(const SqlStatement &statement, const EngineError &error);
    void statementSucceeded(const SqlStatement &statement);
    // 실행한 문장 하나가 끝남 (실행 기록용). rows는 가져온 행 수나 영향 받은 행 수, 모르면 -1
    void statementFinished(const SqlStatement &statement, bool ok, qint64 elapsedMs, qint64 rows, const QString &error);
    void executionInfoChanged(const ExecutionInfo &info);
    void planReceived(const QCborMap &plan); // 엔진 explain 결과 + sql(계획을 얻은 문장)
    // 성공한 문장이 PL/SQL 객체를 만들었거나 컴파일했다 (Oracle·Tibero): 엔진 실행 결과의 compiled
    // {schema, name, type, status, errors: [{type, line, position, text, warning, offset?}]} (protocol/README.md)
    void compileFinished(const SqlStatement &statement, const QCborMap &compiled);
    void schemaChanged(const QString &schema); // 지금 스키마가 바뀜 (끊기면 빈 값)
    void activityChanged(const QString &title, const QString &detail); // 바쁜 동안 하는 일이 바뀜
    // DB 연결이 끊긴 것을 알았다 (곧 같은 설정으로 다시 접속한다). changesLost: 커밋하지 않은 변경을 DB가 되돌렸다
    void connectionLost(bool changesLost);

private:
    void runNext();
    void onExecuted(const QString &sessionId, const SqlStatement &statement, const QCborMap &result, const EngineError &error);
    // 끊긴 연결(lostSessionId)을 버리고 마지막 접속 설정으로 다시 접속한다. 탭의 스키마와 커밋 방식은 이어 간다.
    // 그 사이에 이미 다시 접속했으면 그 결과로 done을 부른다
    void reconnectAfterLoss(const QString &lostSessionId, std::function<void(bool ok)> done = {});
    // 요청이 연결이 끊겨 실패했으면 다시 접속을 시작한다
    void recoverIfLost(const QString &sessionId, const EngineError &error);
    // 실행하기 전에 끊긴 것을 알았고(notRun) 잃은 변경이 없어 다시 접속한 뒤 그대로 다시 보내도 되는지
    bool canRetryAfterLoss(const QString &sessionId, const EngineError &error) const;
    void finishRun();
    void closeCursor();
    void markDisconnected(const QString &reason);
    void setBusy(bool busy);
    void setActivity(const QString &title, const QString &detail = {});
    void setPendingTransaction(bool pending);
    void setOpenTransaction(bool open);
    void applyTransactionEffect(const QString &sql, bool succeeded); // 수동 커밋: 문장 뒤의 트랜잭션 상태
    void setCurrentSchemaValue(const QString &schema);
    QString progress() const;

    QPointer<EngineClient> m_engine;
    ConnectSpec m_spec; // 마지막 접속 설정 (연결이 끊기면 이것으로 다시 접속한다)
    QString m_sessionId;
    QString m_profileId;
    QString m_serverInfo;
    QString m_currentSchema;
    bool m_connecting = false;
    QList<std::function<void(bool)>> m_connectWaiters;
    bool m_busy = false;
    bool m_autoCommit = false;
    bool m_pendingTransaction = false;
    bool m_openTransaction = false;
    SqlDialect m_dialect = SqlDialect::Generic; // 접속한 DB (트랜잭션 상태를 문장으로 볼 때)

    QList<SqlStatement> m_queue;
    int m_total = 0;
    int m_done = 0;
    int m_pageSize = 500;
    int m_queryTimeoutSec = 0;
    QElapsedTimer m_lastLoss; // 마지막으로 연결이 끊긴 것을 안 때 (다시 접속하자마자 또 끊기면 다시 보내지 않는다)
    QString m_cursorId;
    bool m_fetching = false;
    ExecutionInfo m_info;
    QString m_activityTitle;
    QString m_activityDetail;
};
