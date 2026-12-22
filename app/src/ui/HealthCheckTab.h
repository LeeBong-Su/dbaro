#pragma once

#include "DbToolTab.h"

#include <QCborArray>
#include <QElapsedTimer>
#include <QHash>
#include <QDateTime>

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QToolButton;

// DB 점검 리포트 탭: 엔진 healthCheck의 점검(INVALID 객체, 쓸 수 없는 인덱스, 실패한 작업, 찬 테이블스페이스, 한도에 가까운
// 시퀀스, 인덱스 없는 외래 키, 기본 키 없는 테이블, 오래된 통계, 꺼 둔 제약, 위험한 설정, 겹치는·쓰지 않는 인덱스, 죽은 행)을
// 하나씩 돌려 왼쪽에 점검마다 찾은 수, 오른쪽에 찾은 것과 고치는 문장을 보인다. 고치는 문장은 쿼리 탭에 열 뿐 실행하지 않는다.
// 리포트는 HTML·Markdown으로 저장한다.
class HealthCheckTab : public DbToolTab
{
    Q_OBJECT

public:
    // 엔진이 돌리는 차례 (이 DB에 맞지 않는 점검은 뺀다)
    static QStringList checksFor(DbType type);
    static QString checkTitle(const QString &check);
    static QString checkDescription(const QString &check);
    static QString severityLabel(const QString &severity);
    // 찾은 것 한 줄의 설명 (tip: 풍선 도움말로 보일 긴 글)
    static QString detailText(const QString &check, const QCborMap &item, QString *tip = nullptr);
    // 고치는 문장: 점검별 머리 주석과 찾은 것마다 한 줄 주석. 고치는 문장이 없는 것은 뺀다
    static QString fixScript(DbType type, const QList<QPair<QString, QCborMap>> &items);
    // 리포트: results는 엔진이 돌려준 점검들 (id, applicable, items, notes, error)
    struct ReportInfo
    {
        QString connection;
        QString database; // DB 종류와 버전 등
        QString schema;
        QDateTime when;
    };
    static QString reportHtml(const ReportInfo &info, const QCborArray &results);
    static QString reportMarkdown(const ReportInfo &info, const QCborArray &results);

    HealthCheckTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent = nullptr);

    void start(const ConnectSpec &spec);
    void run();    // 고른 스키마를 처음부터 다시 점검한다 (F5)
    void cancel(); // 지금 점검이 끝나면 멈춘다
    void setSchema(const QString &schema);
    QString schema() const { return m_schema; }
    bool selectCheck(const QString &check);
    void openFixScript(bool selectedOnly);
    void openAllFixes();
    bool saveReport(const QString &path); // 확장자가 .md면 Markdown, 아니면 HTML
    QString aiQuestion() const;           // AI 도우미에게 보낼 질문 (결과와 고치는 문장을 줄여 넣는다)
    void activateItem(int row);           // 찾은 것을 연다 (openRequested)

    bool isRunning() const { return !m_pending.isEmpty() || m_current >= 0; }
    bool isFinished() const { return m_finished; }
    QCborArray results() const; // 점검한 차례대로
    QCborMap result(const QString &check) const { return m_results.value(check); }
    QString currentCheck() const { return m_shown; }
    QComboBox *schemaBox() const { return m_schemaBox; }
    QTableWidget *checksTable() const { return m_checks; }
    QTableWidget *itemsTable() const { return m_items; }
    QLabel *summaryLabel() const { return m_summary; }

signals:
    void finished();
    void openSqlRequested(const QString &sql, const QString &title);
    // 찾은 것을 여는 곳은 창이 고른다 (소스·작업·파라미터·통계·모니터·테이블 정보)
    void openRequested(const QString &check, const QCborMap &item);
    void askAiRequested(const QString &question, const QString &title); // AI 도우미에게 묻는다 (창이 도우미를 열어 보낸다)

private:
    void loadSchemas();
    void runNext();
    void showChecks();
    void updateCheckRow(const QString &check);
    void showItems();
    void updateSummary();
    void updateButtons();
    QList<QPair<QString, QCborMap>> selectedItems() const;

    QString m_schema;
    QStringList m_order;               // 이 DB에서 돌리는 점검
    QHash<QString, QCborMap> m_results; // 점검 → 엔진 결과
    QStringList m_pending;
    int m_current = -1; // 지금 돌리는 점검 (m_order 안 번호)
    int m_serial = 0;   // 다시 돌리면 늘려, 늦게 온 앞 결과는 버린다
    QString m_shown;    // 오른쪽에 보이는 점검
    QString m_ranSchema;
    QDateTime m_ranAt;
    QElapsedTimer m_clock;
    bool m_finished = false;
    bool m_cancelled = false;

    QComboBox *m_schemaBox = nullptr;
    QPushButton *m_run = nullptr;
    QPushButton *m_cancel = nullptr;
    QPushButton *m_save = nullptr;
    QPushButton *m_askAi = nullptr;
    QLabel *m_summary = nullptr;
    QTableWidget *m_checks = nullptr;
    QLabel *m_title = nullptr;
    QLabel *m_description = nullptr;
    QTableWidget *m_items = nullptr;
    QToolButton *m_fix = nullptr;
};
