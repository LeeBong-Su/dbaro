#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlSplitter.h"

#include <QCborArray>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QWidget>

#include <functional>

class EngineClient;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QuerySession;
class ResultPanel;
class SqlEditor;

// 여러 DB에 같은 SQL 실행 탭: 저장된 연결 중 고른 것마다 세션을 따로 열어 같은 스크립트를 실행한다 (한 번에 넷까지).
// 연결마다 상태(성공·실패·건너뜀, 행 수, 시간, 오류)를 보이고, 결과 집합은 맨 앞에 연결 이름을 붙여 한 표로 모은다
// (컬럼은 이름으로 맞추고 없는 컬럼은 NULL). 스크립트는 연결마다 그 DB 방언으로 나눈다.
// 데이터를 바꿀 수 있는 스크립트는 먼저 묻고(운영 연결을 따로 알린다), 읽기 전용 연결에서는 실행하지 않는다.
// 자동 커밋을 끄면 실행 뒤 모두 커밋·모두 롤백으로 끝낸다.
class MultiRunTab : public QWidget
{
    Q_OBJECT

public:
    // 연결 하나의 접속 설정을 만든다 (비밀번호를 물을 수 있다). 만들지 못했으면(취소) false
    using SpecProvider = std::function<bool(const ConnectionProfile &profile, bool autoCommit, ConnectSpec *spec)>;

    enum class State { Waiting, Connecting, Running, Done, Failed, Skipped, Cancelled };

    MultiRunTab(EngineClient *engine, const QList<ConnectionProfile> &profiles, const QString &currentId, SpecProvider provider,
                QWidget *parent = nullptr);
    ~MultiRunTab() override;

    void setProfiles(const QList<ConnectionProfile> &profiles); // 연결 목록이 바뀌었다 (고른 것은 그대로)
    void setSql(const QString &sql);
    QString sql() const;
    void setChecked(const QString &connectionId, bool checked);
    QStringList checkedConnections() const; // 목록 차례

    void run();
    void cancel();
    void commitAll();
    void rollbackAll();
    bool isRunning() const { return m_running; }
    bool hasPendingTransactions() const;

    // 결과 (테스트, 상태 표)
    State stateOf(const QString &connectionId) const;
    QString messageOf(const QString &connectionId) const;
    int resultCount() const; // 고를 수 있는 결과 집합 수 (문장마다)
    void showResultOf(int choice); // 결과 고르기 (0부터)

    SqlEditor *editor() const { return m_editor; }
    QListWidget *connectionList() const { return m_connections; }
    QTableWidget *statusTable() const { return m_status; }
    ResultPanel *resultPanel() const { return m_result; }
    QComboBox *resultBox() const { return m_resultBox; }
    QCheckBox *autoCommitBox() const { return m_autoCommit; }
    QSpinBox *maxRowsBox() const { return m_maxRows; }
    QPushButton *runButton() const { return m_runButton; }
    QPushButton *commitButton() const { return m_commitButton; }
    QPushButton *rollbackButton() const { return m_rollbackButton; }
    QString summaryText() const;

    // 데이터를 바꿀 수 있는 스크립트를 실행하기 전에 묻는 대신 (테스트)
    void setConfirmHook(std::function<bool(const QString &question)> hook) { m_confirmHook = std::move(hook); }

signals:
    void runFinished(int succeeded, int failed, int skipped);
    void transactionStateChanged();

private:
    struct Result
    {
        bool ok = false;
        bool resultSet = false;
        QCborArray columns;
        QCborArray rows;
        bool hasMore = false;
        qint64 affected = -1;
        QString error;
    };

    struct Target
    {
        ConnectionProfile profile;
        QList<SqlStatement> statements;
        ConnectSpec spec;
        State state = State::Waiting;
        QString message;
        qint64 rows = 0;     // 마지막 결과 집합의 행 수
        qint64 affected = -1; // 바꾼 행 수의 합 (DML이 없으면 -1)
        qint64 elapsedMs = 0;
        QElapsedTimer timer;
        QList<Result> results;
        // 지금 문장의 결과 집합 (statementFinished 전에 온다)
        bool pendingResultSet = false;
        QCborArray pendingColumns;
        QCborArray pendingRows;
        bool pendingHasMore = false;
        QString lastError;
    };

    Target *target(const QString &connectionId);
    const Target *target(const QString &connectionId) const;
    QuerySession *sessionFor(const QString &connectionId);
    void fillConnections(const QList<ConnectionProfile> &profiles, const QStringList &checked);
    void applyFilter();
    void startNext();
    void startTarget(Target &t);
    void runTarget(const QString &connectionId);
    void finishTarget(Target &t, State state, const QString &message = {});
    void onStatementFinished(const QString &connectionId, bool ok, qint64 rows, const QString &error);
    void onSessionState(const QString &connectionId);
    void finishRun();
    void updateStatusRow(const Target &t);
    void buildResultChoices();
    void updateButtons();
    bool confirm(const QString &question);
    void setSummary(const QString &text, bool error = false);

    EngineClient *m_engine = nullptr;
    SpecProvider m_provider;
    QList<ConnectionProfile> m_profiles;
    QHash<QString, QuerySession *> m_sessions;
    QList<Target> m_targets;
    QList<int> m_choices; // 결과 고르기의 문장 차례
    bool m_running = false;
    bool m_cancelled = false;
    QElapsedTimer m_runTimer;
    std::function<bool(const QString &)> m_confirmHook;

    QLineEdit *m_filter = nullptr;
    QListWidget *m_connections = nullptr;
    SqlEditor *m_editor = nullptr;
    QPushButton *m_runButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QCheckBox *m_autoCommit = nullptr;
    QSpinBox *m_maxRows = nullptr;
    QPushButton *m_commitButton = nullptr;
    QPushButton *m_rollbackButton = nullptr;
    QLabel *m_summary = nullptr;
    QTableWidget *m_status = nullptr;
    QLabel *m_resultLabel = nullptr;
    QComboBox *m_resultBox = nullptr;
    ResultPanel *m_result = nullptr;
};
