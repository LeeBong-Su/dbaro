#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlBinds.h"

#include <QCborArray>
#include <QCborMap>
#include <QHash>
#include <QWidget>

#include <functional>

class EngineClient;
class MonitorTrendPanel;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;
class QTreeWidget;
class QuerySession;
struct EngineError;

// 모니터 탭: 세션, 락 대기, Top SQL(많이 쓴 SQL, SQL_ID로 찾기), 용량(테이블스페이스·DB·큰 객체).
// 자기 DB 세션을 따로 열어(자동 커밋) 쿼리 탭이 실행 중이어도 본다. 세션·락은 정한 간격마다 다시 읽고
// (탭이 보일 때만), Top SQL과 용량은 처음 볼 때와 Refresh를 누를 때 읽는다.
// 세션 페이지 위의 추이 차트(Trend)는 세션 목록을 읽을 때마다 세션 수·실행 중·락 대기·대기별 수를 모아 시간에 따라 그린다.
// Top SQL의 SQL ID를 누르면 그 SQL을 새 쿼리 탭에 연다 (Oracle은 DB가 잡아 둔 바인드 값과 파싱한 스키마까지).
// 세션 종료·문장 취소는 확인을 받고 하며, 읽기 전용 연결에서는 막는다 (엔진 Monitor: protocol/README.md).
class MonitorTab : public QWidget
{
    Q_OBJECT

public:
    enum class Page { Sessions, Locks, TopSql, Space };

    MonitorTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~MonitorTab() override;

    // 접속하고 지금 페이지를 읽는다. 끊기면 Refresh 때 같은 정보로 다시 접속한다.
    void start(const ConnectSpec &spec);
    void showPage(Page page);
    Page page() const;
    void refresh(); // 지금 페이지를 다시 읽는다

    QuerySession *session() const { return m_session; }
    QTableWidget *sessionsTable() const { return m_sessions; }
    MonitorTrendPanel *trendPanel() const { return m_trend; }
    QCheckBox *trendToggle() const { return m_showTrend; }
    QTreeWidget *waitsTree() const { return m_waits; }
    QTableWidget *heldTable() const { return m_held; }
    QTableWidget *tablespacesTable() const { return m_tablespaces; }
    QTableWidget *databasesTable() const { return m_databases; }
    QTableWidget *objectsTable() const { return m_objects; }
    QString statusText() const;
    QString selectedSessionId() const;
    void selectSession(const QString &id);

    // Top SQL
    QTableWidget *topSqlTable() const { return m_topSql; }
    QPlainTextEdit *topSqlText() const { return m_topSqlText; }
    QPlainTextEdit *topSqlPlan() const { return m_topSqlPlan; }
    QPushButton *topSqlCompareButton() const { return m_topCompare; }
    void compareTopSqlPlans(); // 고른 SQL_ID의 계획들을 읽어 comparePlansRequested
    QTabWidget *topSqlDetail() const { return m_topDetail; }
    QWidget *topSqlSetup() const { return m_topSetup; }
    QString topSqlSummary() const;
    QString selectedStatementId() const;
    void selectStatement(const QString &id);
    void findSqlId(const QString &sqlId);     // Top SQL 페이지에서 SQL ID(Oracle SQL_ID, PostgreSQL queryid, MySQL digest)로 찾는다
    void openStatement(const QString &id);    // 새 쿼리 탭에 (SQL ID를 누른 것과 같다)

signals:
    void openSqlRequested(const QString &sql); // 고른 세션의 SQL을 새 쿼리 탭에
    // Oracle SQL_ID의 글(맨 위에 SQL_ID·바인드 값 주석)을 새 쿼리 탭에. binds는 그 탭이 실행할 때 묻는 창에 채울 값,
    // schema는 그 SQL을 파싱한 스키마
    void openSqlWithBindsRequested(const QString &sql, const QString &title, const QString &schema,
                                   const QHash<QString, SqlBinds::Value> &binds);
    // Oracle·Tibero Top SQL: 한 SQL_ID의 공유 풀 계획들을 견준다. statement는 Top SQL 한 줄(sqlId, sql, schema ...),
    // plans는 monitorSqlPlan의 plans 중 단계(nodes)가 있는 것 (둘 이상)
    void comparePlansRequested(const QCborMap &statement, const QCborArray &plans);
    // AI 도우미에게 묻는다 (세션이 무엇을 하는지, Top SQL 한 문장 튜닝). 창이 도우미를 열어 보낸다
    void askAiRequested(const QString &question, const QString &title);

protected:
    void showEvent(QShowEvent *event) override;

private:
    QString aiSummary(const QCborMap &row) const; // AI에게 보낼 세션·문장 요약

private:
    QWidget *buildSessionsPage();
    QWidget *buildLocksPage();
    QWidget *buildSpacePage();
    QWidget *buildTopSqlPage();
    QCborMap topSqlParams() const;
    void showTopSql(const QCborMap &result);
    void updateTopSqlDetails();
    void loadTopSqlPlan();
    void updateTopSqlColumns(const QCborMap &result);
    void connectThen(std::function<void()> work, std::function<void()> failed = {});
    void load(Page page);
    void showSessions(const QCborMap &result);
    void showLocks(const QCborMap &result);
    void showSpace(const QCborMap &result);
    void showError(Page page, const EngineError &error);
    void applySessionFilter();
    void updateSessionDetails();
    void updateButtons();
    void kill(const QString &id, bool cancelQuery);
    QString lockSelectionId() const;
    void setStatus(const QString &text, bool error = false);
    void setAutoRefresh(int seconds);

    QuerySession *m_session = nullptr;
    ConnectionProfile m_profile;
    ConnectSpec m_spec;
    bool m_started = false;
    bool m_loading[4] = {false, false, false, false};
    bool m_spaceLoaded = false;
    bool m_topSqlLoaded = false;
    QHash<QString, QCborMap> m_sessionData; // 세션 id → 엔진이 준 값

    QPushButton *m_refresh = nullptr;
    QComboBox *m_autoRefresh = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_timer = nullptr;
    QTabWidget *m_pages = nullptr;

    // 세션
    QLineEdit *m_filter = nullptr;
    QCheckBox *m_activeOnly = nullptr;
    QCheckBox *m_showBackground = nullptr;
    QCheckBox *m_showTrend = nullptr;
    MonitorTrendPanel *m_trend = nullptr;
    QLabel *m_sessionCount = nullptr;
    QLabel *m_sessionNotes = nullptr;
    QTableWidget *m_sessions = nullptr;
    QPlainTextEdit *m_sessionSql = nullptr;
    QPushButton *m_kill = nullptr;
    QPushButton *m_cancelQuery = nullptr;
    QPushButton *m_openSql = nullptr;

    // 락
    QLabel *m_locksSummary = nullptr;
    QTreeWidget *m_waits = nullptr;
    QTableWidget *m_held = nullptr;
    QLabel *m_locksError = nullptr;
    QPushButton *m_killLocker = nullptr;

    // 용량
    QLabel *m_spaceSummary = nullptr;
    QLabel *m_tablespacesTitle = nullptr;
    QLabel *m_databasesTitle = nullptr;
    QLabel *m_objectsTitle = nullptr;
    QTableWidget *m_tablespaces = nullptr;
    QTableWidget *m_databases = nullptr;
    QTableWidget *m_objects = nullptr;

    // Top SQL
    QComboBox *m_topOrder = nullptr;
    QComboBox *m_topLimit = nullptr;
    QCheckBox *m_topScope = nullptr; // Oracle·MySQL: 시스템 스키마 빼기, PostgreSQL: 모든 DB
    QLineEdit *m_topContains = nullptr;
    QLineEdit *m_topSqlId = nullptr;
    QLabel *m_topSummary = nullptr;
    QLabel *m_topNotes = nullptr;
    QWidget *m_topSetup = nullptr;
    QLabel *m_topSetupText = nullptr;
    QPlainTextEdit *m_topSetupSql = nullptr;
    QPushButton *m_topSetupOpen = nullptr;
    QTableWidget *m_topSql = nullptr;
    QTabWidget *m_topDetail = nullptr;
    QPlainTextEdit *m_topSqlText = nullptr;
    QPlainTextEdit *m_topSqlPlan = nullptr;
    QPushButton *m_topCompare = nullptr;
    QPushButton *m_topOpen = nullptr;
    QHash<QString, QCborMap> m_topData;  // 문장 id → 엔진이 준 값
    QHash<QString, QString> m_planCache; // 문장 id → 계획 글
    QString m_planRequested;             // 읽는 중인 계획의 문장 id
};
