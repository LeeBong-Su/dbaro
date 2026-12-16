#pragma once

#include <QCborArray>
#include <QCborMap>
#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>

// 계획 비교에 쓸 실행 계획 하나 (쿼리 탭의 Ctrl+E·Alt+X, 또는 Top SQL의 공유 풀 계획).
struct PlanEntry
{
    int id = 0;          // 저장소가 매긴다
    QDateTime time;      // 받은 때
    QString connection;  // 연결 이름
    QString schema;      // 그때의 스키마 (PostgreSQL은 DB도)
    QString sql;         // 문장 (Top SQL은 SQL_ID의 글)
    QString source;      // Top SQL: "SQL_ID 4r5s6kb97cs8n · plan hash 127636965 · child 0", 쿼리 탭은 비움
    QString origin;      // 받은 쿼리 탭 (같은 탭의 앞 계획을 찾을 때)
    QCborMap plan;       // 엔진 explain 결과 (columns, nodes, text, actual ...)

    bool actual() const { return plan.value(QStringLiteral("actual")).toBool(); }
    QString kindText() const; // 예상 계획 · 실제 계획 · 공유 풀의 계획
    QString label() const;    // 목록에 보일 한 줄: 14:03:12 · 예상 계획 · dev-ora · SELECT * FROM emp ...
    QString details() const;  // 툴팁: 연결·스키마·때와 문장 전체
};

// 앱이 켜져 있는 동안 받은 실행 계획 (모든 창이 함께 쓴다: 개발 창과 운영 창의 계획을 견줄 수 있다).
// 최근 kMaxEntries개만 남기고 저장하지 않는다.
class PlanStore : public QObject
{
    Q_OBJECT

public:
    static constexpr int kMaxEntries = 30;

    using QObject::QObject;

    int add(PlanEntry entry); // 매긴 id
    // Top SQL: 한 SQL_ID의 공유 풀 계획들(monitorSqlPlan의 plans, statement는 Top SQL 한 줄)을 넣고
    // 가장 오래전에 쓴 계획과 가장 최근에 쓴 계획의 id를 (A, B)로. 단계가 있는 계획이 둘이 안 되면 (0, 0)
    QPair<int, int> addCursorPlans(const QString &connection, const QCborMap &statement, const QCborArray &plans);
    const QList<PlanEntry> &entries() const { return m_entries; } // 오래된 것이 앞
    const PlanEntry *find(int id) const;
    // 가장 최근 계획 (origin을 주면 그 탭의 것). 없으면 0
    int latest(const QString &origin = {}) const;
    // id보다 앞의 계획: 같은 탭의 것이 있으면 그것, 없으면 아무 탭의 바로 앞 것. 없으면 0
    int previous(int id) const;
    void clear();

signals:
    void changed();

private:
    QList<PlanEntry> m_entries;
    int m_nextId = 1;
};
