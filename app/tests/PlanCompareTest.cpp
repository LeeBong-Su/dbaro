// 실행 계획 비교: 단계 맞대기·값 견주기(PlanDiff), 받아 둔 계획(PlanStore), 비교 탭, 계획 탭의 Compare,
// 실제 DB(DBARO_TEST_<DB>_USER·PASSWORD가 있으면)의 예상·실제 계획과 Oracle Top SQL의 공유 풀 계획

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/PlanDiff.h"
#include "core/PlanStore.h"
#include "core/SqlSplitter.h"
#include "ipc/EngineClient.h"
#include "ui/DdlDiffView.h"
#include "ui/MonitorTab.h"
#include "ui/PlanCompareTab.h"
#include "ui/PlanView.h"
#include "ui/QuerySession.h"
#include "ui/Theme.h"

#include <QCborArray>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>

#include <cmath>

using namespace PlanDiff;

namespace {

// Oracle 예상 계획 모양: columns + nodes {id, parent, cells}
QCborMap plan(const QStringList &columns, const QList<std::tuple<int, int, QStringList>> &steps, const QString &text = {},
              bool actual = false)
{
    QCborArray header;
    for (const QString &column : columns)
        header.append(column);
    QCborArray nodes;
    for (const auto &[id, parent, cells] : steps) {
        QCborArray values;
        for (const QString &cell : cells)
            values.append(cell);
        nodes.append(QCborMap{{QStringLiteral("id"), id}, {QStringLiteral("parent"), parent}, {QStringLiteral("cells"), values}});
    }
    QCborMap map{{QStringLiteral("columns"), header}, {QStringLiteral("nodes"), nodes}};
    if (!text.isEmpty())
        map.insert(QStringLiteral("text"), text);
    if (actual)
        map.insert(QStringLiteral("actual"), true);
    return map;
}

const QStringList kOracle{QStringLiteral("Operation"), QStringLiteral("Object"), QStringLiteral("Rows"), QStringLiteral("Cost"),
                          QStringLiteral("Predicates")};

// 튜닝 전: 해시 조인과 두 테이블 전체 읽기
QCborMap before()
{
    return plan(kOracle,
                {{0, -1, {"SELECT STATEMENT", "", "14", "10", ""}},
                 {1, 0, {"HASH JOIN", "", "14", "10", "access(\"E\".\"DEPT_ID\"=\"D\".\"DEPT_ID\")"}},
                 {2, 1, {"TABLE ACCESS FULL", "HR.DEPT", "4", "3", ""}},
                 {3, 1, {"TABLE ACCESS FULL", "HR.EMP", "14", "6", "filter(\"E\".\"SAL\">1000)"}}},
                QStringLiteral("Plan hash value: 1\n| 0 | SELECT STATEMENT |\n| 1 |  HASH JOIN |\n"));
}

// 튜닝 뒤: 인덱스로 찾는 중첩 루프 (다른 스키마의 같은 테이블)
QCborMap after()
{
    return plan(kOracle,
                {{0, -1, {"SELECT STATEMENT", "", "14", "4", ""}},
                 {1, 0, {"NESTED LOOPS", "", "14", "4", ""}},
                 {2, 1, {"TABLE ACCESS FULL", "PROD.DEPT", "4", "3", ""}},
                 {3, 1, {"TABLE ACCESS BY INDEX ROWID", "PROD.EMP", "3", "1", "filter(\"E\".\"SAL\">1000)"}},
                 {4, 3, {"INDEX RANGE SCAN", "PROD.EMP_DEPT_IX", "3", "0", "access(\"E\".\"DEPT_ID\"=\"D\".\"DEPT_ID\")"}}},
                QStringLiteral("Plan hash value: 2\n| 0 | SELECT STATEMENT |\n| 1 |  NESTED LOOPS |\n"));
}

PlanEntry entry(const QString &connection, const QCborMap &map, const QString &sql = {}, const QString &origin = {})
{
    PlanEntry e;
    e.connection = connection;
    e.sql = sql;
    e.origin = origin;
    e.plan = map;
    return e;
}

} // namespace

class PlanCompareTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroPlanCompareTest"));
        QSettings().clear();
    }

    void cleanupTestCase()
    {
        QSettings().clear();
    }

    void numbers()
    {
        QCOMPARE(number(QStringLiteral("1234")), 1234.0);
        QCOMPARE(number(QStringLiteral(" 0.00..123.45 ")), 123.45);
        QCOMPARE(number(QStringLiteral("00:01:05")), 65.0);
        QCOMPARE(number(QStringLiteral("12K")), 12288.0);
        QCOMPARE(number(QStringLiteral("1024K (0)")), 1048576.0);
        QCOMPARE(number(QStringLiteral("2M")), 2097152.0);
        QCOMPARE(number(QStringLiteral("shared hit=10 read=2 temp written=3")), 15.0);
        QCOMPARE(number(QStringLiteral("1,500")), 1500.0);
        QCOMPARE(number(QStringLiteral("-3.5")), -3.5);
        QVERIFY(std::isnan(number(QStringLiteral("never executed"))));
        QVERIFY(std::isnan(number(QString())));
        QVERIFY(std::isnan(number(QStringLiteral("HR.EMP"))));
    }

    void keys()
    {
        // 스키마는 빼고, 시스템이 지은 이름의 숫자는 지운다 (개발·운영 DB의 계획끼리도 맞도록)
        QCOMPARE(stepKey(kOracle, {"TABLE ACCESS FULL", "HR.EMP"}), stepKey(kOracle, {"TABLE ACCESS FULL", "PROD.EMP"}));
        QCOMPARE(stepKey(kOracle, {"INDEX UNIQUE SCAN", "HR.SYS_C0012345"}), stepKey(kOracle, {"INDEX UNIQUE SCAN", "PROD.SYS_C0099"}));
        QCOMPARE(stepKey(kOracle, {"VIEW", "VW_NSO_1"}), stepKey(kOracle, {"VIEW", "VW_NSO_2"}));
        QVERIFY(stepKey(kOracle, {"TABLE ACCESS FULL", "HR.EMP"}) != stepKey(kOracle, {"TABLE ACCESS FULL", "HR.DEPT"}));
        QVERIFY(stepKey(kOracle, {"TABLE ACCESS FULL", "HR.EMP"}) != stepKey(kOracle, {"TABLE ACCESS BY INDEX ROWID", "HR.EMP"}));
        const QStringList pg{QStringLiteral("Operation"), QStringLiteral("Object"), QStringLiteral("Rows")};
        QCOMPARE(stepKey(pg, {"Index Scan", "public.emp e using emp_pkey"}), stepKey(pg, {"Index Scan", "emp e using emp_pkey"}));
        // MySQL·MariaDB EXPLAIN 표: select_type + table
        const QStringList mysql{QStringLiteral("id"),   QStringLiteral("select_type"), QStringLiteral("table"),
                                QStringLiteral("type"), QStringLiteral("key"),         QStringLiteral("rows")};
        QCOMPARE(identityColumns(mysql), (QList<int>{1, 2}));
        QCOMPARE(stepKey(mysql, {"1", "SIMPLE", "e", "ALL", "", "14"}), stepKey(mysql, {"1", "SIMPLE", "e", "ref", "emp_ix", "3"}));
        QCOMPARE(identityColumns({QStringLiteral("QUERY PLAN")}), QList<int>{0});
    }

    void values()
    {
        // 예상 값은 조금만 달라도
        QVERIFY(valuesDiffer(QStringLiteral("Cost"), QStringLiteral("10"), QStringLiteral("11")));
        QVERIFY(!valuesDiffer(QStringLiteral("Cost"), QStringLiteral("0.00..10.50"), QStringLiteral("0.00..10.50")));
        QVERIFY(valuesDiffer(QStringLiteral("Cost"), QStringLiteral("0.00..10.50"), QStringLiteral("1.00..10.50")) == false);
        // 시간·버퍼처럼 잴 때마다 다른 값은 10% 넘게 (그리고 1 넘게)
        QVERIFY(!valuesDiffer(QStringLiteral("A-Time (ms)"), QStringLiteral("100"), QStringLiteral("105")));
        QVERIFY(valuesDiffer(QStringLiteral("A-Time (ms)"), QStringLiteral("100"), QStringLiteral("120")));
        QVERIFY(!valuesDiffer(QStringLiteral("Time (ms)"), QStringLiteral("0.20"), QStringLiteral("0.90")));
        QVERIFY(valuesDiffer(QStringLiteral("Buffers"), QStringLiteral("shared hit=10"), QStringLiteral("shared hit=200")));
        // 글은 공백만 다르면 같다
        QVERIFY(!valuesDiffer(QStringLiteral("Predicates"), QStringLiteral("filter(a  > 1)"), QStringLiteral(" filter(a > 1)")));
        QVERIFY(valuesDiffer(QStringLiteral("Predicates"), QStringLiteral("filter(a > 1)"), QStringLiteral("filter(a > 2)")));
        QVERIFY(valuesDiffer(QStringLiteral("Rows"), QStringLiteral("never executed"), QStringLiteral("12")));
    }

    void flattensInShownOrder()
    {
        // 자식이 부모보다 먼저 와도 부모 먼저, 같은 부모의 자식은 받은 순서, 깊이
        const Plan p = flatten(plan(kOracle, {{3, 1, {"TABLE ACCESS FULL", "EMP"}},
                                              {0, -1, {"SELECT STATEMENT"}},
                                              {2, 1, {"TABLE ACCESS FULL", "DEPT"}},
                                              {1, 0, {"HASH JOIN"}}}));
        QCOMPARE(p.steps.size(), 4);
        QCOMPARE(p.steps[0].id, 0);
        QCOMPARE(p.steps[1].id, 1);
        QCOMPARE(p.steps[2].id, 3); // 받은 순서: 3이 2보다 먼저
        QCOMPARE(p.steps[3].id, 2);
        QCOMPARE(p.steps[2].depth, 2);
        QCOMPARE(p.steps[0].cells.size(), kOracle.size()); // 모자란 칸은 빈 칸
        QCOMPARE(p.operationColumn, 0);
        // 서로를 부모로 가리키는 잘못된 계획도 멈추지 않는다
        const Plan loop = flatten(plan(kOracle, {{1, 2, {"A"}}, {2, 1, {"B"}}}));
        QCOMPARE(loop.steps.size(), 2);
    }

    void comparesSteps()
    {
        const Result r = compare(before(), after());
        // SELECT STATEMENT(비용만 다름) / HASH JOIN → NESTED LOOPS / DEPT 같음 / EMP 전체 → 인덱스로 / 인덱스는 B에만
        QCOMPARE(r.rows.size(), 5);
        QCOMPARE(r.rows[0].kind, Kind::Changed);
        QCOMPARE(r.rows[0].leftColumns, QList<int>{3}); // Cost
        QCOMPARE(r.rows[1].kind, Kind::Replaced);
        QCOMPARE(r.left.steps[r.rows[1].left].cells[0], QStringLiteral("HASH JOIN"));
        QCOMPARE(r.right.steps[r.rows[1].right].cells[0], QStringLiteral("NESTED LOOPS"));
        QCOMPARE(r.rows[2].kind, Kind::Same); // HR.DEPT ↔ PROD.DEPT: 스키마는 보지 않는다
        QCOMPARE(r.rows[3].kind, Kind::Replaced);
        QCOMPARE(r.rows[4].kind, Kind::Added);
        QCOMPARE(r.rows[4].left, -1);
        QCOMPARE(r.right.steps[r.rows[4].right].depth, 3);
        QCOMPARE(r.same, 1);
        QCOMPARE(r.changed, 1);
        QCOMPARE(r.replaced, 2);
        QCOMPARE(r.added, 1);
        QCOMPARE(r.removed, 0);
        QVERIFY(!r.identical());
        QCOMPARE(differenceStarts(r), (QList<int>{0, 3}));
        // 계획 전체: 맨 위 단계의 비용
        QCOMPARE(r.totals.size(), 1);
        QCOMPARE(r.totals[0].column, QStringLiteral("Cost"));
        QCOMPARE(r.totals[0].left, 10.0);
        QCOMPARE(r.totals[0].right, 4.0);

        // 거꾸로: 한쪽에만 있는 단계는 A에만
        const Result back = compare(after(), before());
        QCOMPARE(back.removed, 1);
        QCOMPARE(back.added, 0);

        // 같은 계획
        const Result same = compare(before(), before());
        QVERIFY(same.identical());
        QCOMPARE(same.same, 4);
        QVERIFY(differenceStarts(same).isEmpty());

        // 같은 단계가 다른 깊이로 옮겨 가면 오퍼레이션 칸이 바뀐 것
        const Result moved = compare(plan(kOracle, {{0, -1, {"SELECT STATEMENT"}}, {1, 0, {"TABLE ACCESS FULL", "EMP"}}}),
                                     plan(kOracle, {{0, -1, {"SELECT STATEMENT"}}, {1, 0, {"SORT ORDER BY"}}, {2, 1, {"TABLE ACCESS FULL", "EMP"}}}));
        QCOMPARE(moved.rows.size(), 3);
        QCOMPARE(moved.rows[1].kind, Kind::Added);
        QCOMPARE(moved.rows[2].kind, Kind::Changed);
        QCOMPARE(moved.rows[2].leftColumns, QList<int>{0});
    }

    void comparesEstimatedWithActual()
    {
        // 예상 계획과 실제 계획: 같은 이름의 컬럼만 견주고, 실행 시간도 계획 전체 값으로
        const QStringList actualColumns{QStringLiteral("Operation"), QStringLiteral("Object"), QStringLiteral("Starts"),
                                        QStringLiteral("E-Rows"),    QStringLiteral("A-Rows"), QStringLiteral("A-Time (ms)"),
                                        QStringLiteral("Buffers")};
        QCborMap actualA = plan(actualColumns, {{0, -1, {"SELECT STATEMENT", "", "1", "", "14", "12.5", "100"}},
                                                {1, 0, {"TABLE ACCESS FULL", "HR.EMP", "1", "14", "14", "12.0", "100"}}},
                                {}, true);
        actualA.insert(QStringLiteral("executionMs"), 13.25);
        QCborMap actualB = plan(actualColumns, {{0, -1, {"SELECT STATEMENT", "", "1", "", "14", "1.0", "4"}},
                                                {1, 0, {"TABLE ACCESS FULL", "HR.EMP", "1", "14", "14", "0.9", "4"}}},
                                {}, true);
        actualB.insert(QStringLiteral("executionMs"), 1);
        const Result r = compare(actualA, actualB);
        QCOMPARE(r.changed, 2);
        QCOMPARE(r.totals.size(), 3); // Buffers, A-Time (ms), executionMs
        QCOMPARE(r.totals.last().column, QStringLiteral("executionMs"));
        QCOMPARE(r.totals.last().left, 13.25);

        const Result mixed = compare(before(), actualA);
        QVERIFY(!mixed.sameColumns());
        QVERIFY(mixed.left.actual != mixed.right.actual);
    }

    void storesPlans()
    {
        PlanStore store;
        QSignalSpy changed(&store, &PlanStore::changed);
        QCOMPARE(store.latest(), 0);
        const int a = store.add(entry(QStringLiteral("dev"), before(), QStringLiteral("SELECT *\n  FROM emp e JOIN dept d ON e.dept_id = d.dept_id"),
                                      QStringLiteral("tab1")));
        const int b = store.add(entry(QStringLiteral("prod"), after(), QStringLiteral("SELECT 1"), QStringLiteral("tab2")));
        const int c = store.add(entry(QStringLiteral("dev"), after(), QStringLiteral("SELECT 2"), QStringLiteral("tab1")));
        QCOMPARE(changed.count(), 3);
        QCOMPARE(store.latest(), c);
        QCOMPARE(store.latest(QStringLiteral("tab2")), b);
        QCOMPARE(store.previous(c), a); // 같은 탭의 앞 계획이 먼저
        QCOMPARE(store.previous(b), a); // 그 탭의 앞 계획이 없으면 바로 앞
        QCOMPARE(store.previous(a), 0);
        const PlanEntry *first = store.find(a);
        QVERIFY(first);
        QVERIFY2(first->label().contains(QStringLiteral("Estimated plan")) && first->label().contains(QStringLiteral("dev"))
                     && first->label().contains(QStringLiteral("SELECT * FROM emp e JOIN")),
                 qPrintable(first->label()));
        QVERIFY(first->details().contains(QStringLiteral("JOIN dept d")));
        // 최근 kMaxEntries개만
        for (int i = 0; i < PlanStore::kMaxEntries; ++i)
            store.add(entry(QStringLiteral("dev"), before()));
        QCOMPARE(store.entries().size(), PlanStore::kMaxEntries);
        QVERIFY(!store.find(a));
        store.clear();
        QVERIFY(store.entries().isEmpty());

        // Top SQL: 단계가 있는 계획만, 가장 오래전에 쓴 것이 A, 가장 최근에 쓴 것이 B
        QCborMap p1 = before();
        p1.insert(QStringLiteral("planHash"), QStringLiteral("111"));
        p1.insert(QStringLiteral("child"), 0);
        p1.insert(QStringLiteral("lastActive"), QStringLiteral("2026-12-16 10:00:00"));
        QCborMap p2 = after();
        p2.insert(QStringLiteral("planHash"), QStringLiteral("222"));
        p2.insert(QStringLiteral("child"), 1);
        p2.insert(QStringLiteral("lastActive"), QStringLiteral("2026-12-16 09:00:00"));
        const QCborMap noSteps{{QStringLiteral("planHash"), QStringLiteral("333")}, {QStringLiteral("text"), QStringLiteral("x")}};
        const QCborMap statement{{QStringLiteral("sqlId"), QStringLiteral("4r5s6kb97cs8n")}, {QStringLiteral("sql"), QStringLiteral("SELECT 1 FROM dual")},
                                 {QStringLiteral("schema"), QStringLiteral("HR")}};
        const auto [left, right] = store.addCursorPlans(QStringLiteral("prod"), statement, QCborArray{p1, noSteps, p2});
        QCOMPARE(store.entries().size(), 2);
        QCOMPARE(store.find(left)->plan.value(QStringLiteral("planHash")).toString(), QStringLiteral("222"));
        QCOMPARE(store.find(right)->plan.value(QStringLiteral("planHash")).toString(), QStringLiteral("111"));
        QVERIFY2(store.find(right)->label().contains(QStringLiteral("SQL_ID 4r5s6kb97cs8n · plan hash 111 · child 0")),
                 qPrintable(store.find(right)->label()));
        QCOMPARE(store.find(right)->kindText(), QStringLiteral("Shared pool plan"));
        QCOMPARE(store.find(right)->schema, QStringLiteral("HR"));
        QCOMPARE(store.addCursorPlans(QStringLiteral("prod"), statement, QCborArray{p1}), (QPair<int, int>{0, 0}));
    }

    void tab()
    {
        PlanStore store;
        PlanCompareTab tab(&store);
        tab.resize(1200, 600);
        QVERIFY2(tab.summaryText().contains(QStringLiteral("No plans yet")), qPrintable(tab.summaryText()));
        QCOMPARE(tab.leftCombo()->count(), 1);

        const int a = store.add(entry(QStringLiteral("dev"), before(), QStringLiteral("SELECT * FROM emp")));
        const int b = store.add(entry(QStringLiteral("prod"), after(), QStringLiteral("SELECT * FROM emp")));
        QCOMPARE(tab.leftCombo()->count(), 3); // 고르기 + 두 계획 (최근 것이 위)
        QCOMPARE(tab.leftCombo()->itemData(1).toInt(), b);
        QVERIFY(tab.summaryText().contains(QStringLiteral("Choose two plans")));

        tab.setPlans(a, b);
        QCOMPARE(tab.leftId(), a);
        QCOMPARE(tab.rightId(), b);
        QVERIFY2(tab.summaryText().startsWith(QStringLiteral("A has 4 step(s), B 5: 1 step(s) with different values, 2 step(s) replaced by another, 1 only in B.")),
                 qPrintable(tab.summaryText()));
        QCOMPARE(tab.totalsText(), QStringLiteral("Cost 10 → 4 (−60%)"));
        // 두 쪽 줄 수가 같고(없는 쪽은 빈 줄), 들여 쓴 오퍼레이션, 바뀐 칸·바뀐 줄·한쪽에만 있는 줄을 칠한다
        QTreeWidget *left = tab.leftTree();
        QTreeWidget *right = tab.rightTree();
        QCOMPARE(left->topLevelItemCount(), 5);
        QCOMPARE(right->topLevelItemCount(), 5);
        QCOMPARE(left->headerItem()->text(0), QStringLiteral("#"));
        QCOMPARE(left->headerItem()->text(1), QStringLiteral("Operation"));
        QCOMPARE(right->topLevelItem(4)->text(1), QStringLiteral("      INDEX RANGE SCAN"));
        QCOMPARE(left->topLevelItem(4)->text(1), QString());
        QCOMPARE(right->topLevelItem(4)->background(1).color(), Theme::insertedRowColor());
        QVERIFY(left->topLevelItem(4)->background(1).color().isValid());
        QCOMPARE(left->topLevelItem(1)->background(1).color(), Theme::deletedRowColor());
        QCOMPARE(right->topLevelItem(1)->background(1).color(), Theme::insertedRowColor());
        QCOMPARE(left->topLevelItem(0)->background(4).color(), Theme::editedCellColor()); // Cost
        QCOMPARE(left->topLevelItem(0)->background(3).style(), Qt::NoBrush);               // Rows는 같다
        QCOMPARE(left->topLevelItem(0)->toolTip(4), QStringLiteral("A → B: 10 → 4 (−60%)"));
        QCOMPARE(left->topLevelItem(2)->background(1).style(), Qt::NoBrush);
        QCOMPARE(left->topLevelItem(2)->text(2), QStringLiteral("HR.DEPT"));
        QCOMPARE(right->topLevelItem(2)->text(2), QStringLiteral("PROD.DEPT"));

        // 차이로 옮겨 다니기: 두 쪽이 같은 줄을 고른다
        QCOMPARE(tab.differenceCount(), 2);
        tab.nextDifference();
        QCOMPARE(left->indexOfTopLevelItem(left->currentItem()), 0);
        tab.nextDifference();
        QCOMPARE(left->indexOfTopLevelItem(left->currentItem()), 3);
        QCOMPARE(right->indexOfTopLevelItem(right->currentItem()), 3);
        tab.nextDifference();
        QCOMPARE(tab.currentDifference(), 0);
        tab.previousDifference();
        QCOMPARE(tab.currentDifference(), 1);
        right->setCurrentItem(right->topLevelItem(2));
        QCOMPARE(left->indexOfTopLevelItem(left->currentItem()), 2);

        // 바꾸기
        tab.swapButton()->click();
        QCOMPARE(tab.leftId(), b);
        QCOMPARE(tab.rightId(), a);
        QVERIFY(tab.summaryText().contains(QStringLiteral("1 only in A")));
        QCOMPARE(tab.totalsText(), QStringLiteral("Cost 4 → 10 (+150%)"));
        tab.swap();

        // 글 보기: DB 고유 형식의 계획 글을 줄 단위로
        tab.setMode(PlanCompareTab::Mode::Text);
        QCOMPARE(tab.mode(), PlanCompareTab::Mode::Text);
        QVERIFY(tab.textView()->isVisibleTo(&tab));
        QVERIFY(tab.textView()->changedLines() > 0);
        QCOMPARE(QSettings().value(QStringLiteral("planCompare/mode")).toInt(), 0); // setMode는 기억하지 않는다 (사용자가 고를 때만)
        tab.setMode(PlanCompareTab::Mode::Steps);

        // 글이 없는 계획끼리는 글 보기를 고를 수 없다
        const int c = store.add(entry(QStringLiteral("dev"), plan(kOracle, {{0, -1, {"SELECT STATEMENT"}}})));
        QCOMPARE(tab.leftId(), a); // 새 계획이 들어와도 고른 것은 그대로
        tab.setPlans(a, c);
        tab.setMode(PlanCompareTab::Mode::Text);
        QCOMPARE(tab.mode(), PlanCompareTab::Mode::Steps);

        // 같은 계획, 고르지 않음
        tab.setPlans(a, a);
        QCOMPARE(tab.summaryText(), QStringLiteral("A and B are the same plan."));
        QVERIFY(tab.totalsText().isEmpty());
        tab.setPlans(0, a);
        QVERIFY(tab.summaryText().startsWith(QStringLiteral("Choose two plans")));
        QCOMPARE(tab.leftTree()->topLevelItemCount(), 0);

        // 예상 계획과 실제 계획
        QCborMap actual = before();
        actual.insert(QStringLiteral("actual"), true);
        const int d = store.add(entry(QStringLiteral("dev"), actual));
        tab.setPlans(a, d);
        QVERIFY2(tab.summaryText().contains(QStringLiteral("estimated plan and the other an actual plan")), qPrintable(tab.summaryText()));

        // 계획 하나는 지워져도 (최근 30개만 남는다) 빈 쪽으로
        store.clear();
        QCOMPARE(tab.leftId(), 0);
        QVERIFY(tab.summaryText().contains(QStringLiteral("No plans yet")));
    }

    void tabScreenshot()
    {
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (shot.isEmpty())
            QSKIP("DBARO_TEST_SHOT is not set");
        PlanStore store;
        const int a = store.add(entry(QStringLiteral("dev-ora"), before(), QStringLiteral("SELECT * FROM emp e JOIN dept d ON e.dept_id = d.dept_id")));
        const int b = store.add(entry(QStringLiteral("prod-ora"), after(), QStringLiteral("SELECT * FROM emp e JOIN dept d ON e.dept_id = d.dept_id")));
        PlanCompareTab tab(&store);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1300, 420);
        tab.show();
        tab.setPlans(a, b);
        tab.nextDifference();
        QTest::qWait(100);
        QVERIFY(tab.grab().save(shot));
    }

    // 계획 탭의 Compare: 계획을 보일 때만 있고, 누르면 compareRequested
    void planViewButton()
    {
        PlanView view;
        QVERIFY(!view.compareButton()->isVisibleTo(&view));
        view.setPlan(before());
        QVERIFY(view.compareButton()->isVisibleTo(&view));
        QSignalSpy spy(&view, &PlanView::compareRequested);
        view.compareButton()->click();
        QCOMPARE(spy.count(), 1);
        view.clear();
        QVERIFY(!view.compareButton()->isVisibleTo(&view));
        QVERIFY(PlanView::isNumericColumn(QStringLiteral("Cost")));
        QVERIFY(!PlanView::isNumericColumn(QStringLiteral("Operation")));
    }

    void realQueryTabPlans_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("env");
        QTest::addColumn<int>("port");
        QTest::addColumn<QString>("database");
        QTest::newRow("oracle") << int(DbType::Oracle) << QStringLiteral("ORACLE") << 1521 << QStringLiteral("FREEPDB1");
        QTest::newRow("postgres") << int(DbType::PostgreSQL) << QStringLiteral("PG") << 5432 << QStringLiteral("dbaro");
        QTest::newRow("mysql") << int(DbType::MySQL) << QStringLiteral("MYSQL") << 3307 << QStringLiteral("dbaro");
    }

    // 실제 DB: 인덱스로 찾는 문장과 인덱스를 쓰지 못하는 문장의 예상 계획, 그리고 실제 계획을 견준다
    void realQueryTabPlans()
    {
        QFETCH(int, type);
        QFETCH(QString, env);
        QFETCH(int, port);
        QFETCH(QString, database);
        QuerySession *session = nullptr;
        EngineClient engine;
        ConnectionProfile profile;
        ConnectSpec spec;
        if (!open(DbType(type), env, port, database, &engine, &profile, &spec))
            return;
        QuerySession query(&engine);
        session = &query;
        bool done = false, connected = false;
        query.connectTo(spec, profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY(connected);

        PlanStore store;
        QString failure;
        connect(session, &QuerySession::planReceived, &store,
                [&store](const QCborMap &plan) { store.add(entry(QStringLiteral("real"), plan, plan.value(QStringLiteral("sql")).toString())); });
        connect(session, &QuerySession::statementFailed, &store, [&failure](const SqlStatement &, const EngineError &e) { failure = e.message; });
        const SqlDialect dialect = sqlDialectFor(DbType(type));
        auto explain = [&](const QString &sql, bool actual) {
            const qsizetype count = store.entries().size();
            session->explain(SqlSplitter::split(sql, dialect).first(), actual);
            return QTest::qWaitFor([&] { return store.entries().size() > count || !failure.isEmpty(); }, 60000) && failure.isEmpty();
        };
        // 기본 키 앞 컬럼으로 찾으면 인덱스, 식을 씌우면 테이블 전체
        QVERIFY2(explain(QStringLiteral("SELECT MAX(qty) FROM order_item WHERE order_id = 7"), false), qPrintable(failure));
        QVERIFY2(explain(QStringLiteral("SELECT MAX(qty) FROM order_item WHERE order_id + 0 = 7"), false), qPrintable(failure));
        QVERIFY2(explain(QStringLiteral("SELECT MAX(qty) FROM order_item WHERE order_id + 0 = 7"), true), qPrintable(failure));
        const QList<PlanEntry> &entries = store.entries();
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries[0].sql, QStringLiteral("SELECT MAX(qty) FROM order_item WHERE order_id = 7"));

        PlanCompareTab tab(&store);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1300, 500);
        tab.show();
        tab.setPlans(entries[0].id, entries[1].id);
        const Result &r = tab.result();
        QVERIFY2(!r.identical(), qPrintable(tab.summaryText()));
        QString leftSteps;
        for (const Step &step : r.left.steps)
            leftSteps += step.cells.join(u' ') + u'\n';
        QString rightSteps;
        for (const Step &step : r.right.steps)
            rightSteps += step.cells.join(u' ') + u'\n';
        const QString index = DbType(type) == DbType::MySQL ? QStringLiteral("PRIMARY") : QStringLiteral("index");
        QVERIFY2(leftSteps.contains(index, Qt::CaseInsensitive) && !rightSteps.contains(index, Qt::CaseInsensitive),
                 qPrintable(leftSteps + QStringLiteral("---\n") + rightSteps));
        if (DbType(type) == DbType::MySQL)
            QVERIFY2(r.changed > 0, qPrintable(tab.summaryText())); // 같은 테이블 줄: type·key·rows가 다르다
        else
            QVERIFY2(r.replaced + r.removed + r.added > 0, qPrintable(tab.summaryText()));
        if (DbType(type) != DbType::MySQL)
            QVERIFY2(tab.totalsText().startsWith(QStringLiteral("Cost ")), qPrintable(tab.totalsText()));
        // 글 보기
        if (!r.left.text.isEmpty() && !r.right.text.isEmpty()) {
            tab.setMode(PlanCompareTab::Mode::Text);
            QVERIFY(tab.textView()->changedLines() > 0);
            tab.setMode(PlanCompareTab::Mode::Steps);
        }
        // 예상 계획과 실제 계획: 같은 단계에 같은 컬럼만
        tab.setPlans(entries[1].id, entries[2].id);
        QVERIFY(tab.result().right.actual);
        if (DbType(type) != DbType::MySQL) // MySQL 실제 계획은 EXPLAIN ANALYZE 트리라 표 모양의 예상 계획과 단계가 다르다
            QVERIFY2(tab.summaryText().contains(QStringLiteral("estimated plan and the other an actual plan")), qPrintable(tab.summaryText()));

        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            tab.setPlans(entries[0].id, entries[1].id);
            tab.nextDifference();
            QTest::qWait(100);
            QVERIFY(tab.grab().save(QString(shot).replace(QStringLiteral(".png"), QStringLiteral("-%1.png").arg(QString::fromLatin1(QTest::currentDataTag())))));
        }
    }

    // 실제 Oracle: 인덱스 비용을 아주 싸게·비싸게 두고 같은 문장을 실행하면 한 SQL_ID에 계획이 둘.
    // Top SQL에서 그 문장을 고르고 Compare Plans를 누르면 두 계획(단계 포함)이 온다
    void realTopSqlPlans()
    {
        EngineClient engine;
        ConnectionProfile profile;
        ConnectSpec spec;
        if (!open(DbType::Oracle, QStringLiteral("ORACLE"), 1521, QStringLiteral("FREEPDB1"), &engine, &profile, &spec))
            return;
        QuerySession query(&engine);
        bool done = false, connected = false;
        query.connectTo(spec, profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY(connected);
        const QString marker = QStringLiteral("plans_%1").arg(QDateTime::currentMSecsSinceEpoch() % 100000000);
        const QString sql = QStringLiteral("SELECT MAX(qty) AS %1 FROM order_item WHERE product_id = 7").arg(marker);
        for (const QString &statement : {QStringLiteral("ALTER SESSION SET optimizer_index_cost_adj = 1"), sql,
                                         QStringLiteral("ALTER SESSION SET optimizer_index_cost_adj = 10000"), sql,
                                         QStringLiteral("ALTER SESSION SET optimizer_index_cost_adj = 100")}) {
            query.run(SqlSplitter::split(statement, SqlDialect::Oracle));
            QVERIFY(QTest::qWaitFor([&query] { return !query.isBusy(); }, 30000));
        }

        QSettings().setValue(QStringLiteral("monitor/autoRefreshSeconds"), 0);
        MonitorTab tab(&engine, profile);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1100, 700);
        tab.show();
        tab.showPage(MonitorTab::Page::TopSql);
        tab.start(spec);
        auto *contains = tab.findChild<QLineEdit *>(QStringLiteral("topSqlContains"));
        QVERIFY(contains);
        QTRY_VERIFY_WITH_TIMEOUT(tab.topSqlTable()->rowCount() > 0 || tab.statusText().startsWith(QStringLiteral("Could not")), 60000);
        contains->setText(marker);
        QTest::keyClick(contains, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(tab.topSqlTable()->rowCount() == 1 && tab.topSqlCompareButton()->isEnabled(), 60000);
        QVERIFY(tab.topSqlCompareButton()->isVisible());

        QSignalSpy spy(&tab, &MonitorTab::comparePlansRequested);
        tab.topSqlCompareButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 60000);
        const QCborMap statement = spy.first().at(0).value<QCborMap>();
        const QCborArray plans = spy.first().at(1).value<QCborArray>();
        QVERIFY2(statement.value(QStringLiteral("sql")).toString().contains(marker), qPrintable(statement.value(QStringLiteral("sql")).toString()));
        QCOMPARE(plans.size(), 2);

        PlanStore store;
        const auto [left, right] = store.addCursorPlans(QStringLiteral("real"), statement, plans);
        QVERIFY(left && right);
        PlanCompareTab compare(&store);
        compare.setPlans(left, right);
        const Result &r = compare.result();
        QVERIFY2(r.replaced + r.removed + r.added > 0, qPrintable(compare.summaryText()));
        QString all;
        for (const Plan *p : {&r.left, &r.right}) {
            for (const Step &step : p->steps)
                all += step.cells.join(u' ') + u'\n';
        }
        QVERIFY2(all.contains(QStringLiteral("ORDER_ITEM_PRODUCT_IX")) && all.contains(QStringLiteral("TABLE ACCESS FULL")), qPrintable(all));
        QVERIFY(compare.totalsText().startsWith(QStringLiteral("Cost ")));
        QSettings().remove(QStringLiteral("monitor/autoRefreshSeconds"));
    }

private:
    static bool open(DbType type, const QString &env, int port, const QString &database, EngineClient *engine,
                     ConnectionProfile *profile, ConnectSpec *spec)
    {
        const QString user = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_USER").arg(env)));
        if (user.isEmpty()) {
            QTest::qSkip("DBARO_TEST_<DB>_USER and DBARO_TEST_<DB>_PASSWORD are not set", __FILE__, __LINE__);
            return false;
        }
        *profile = ConnectionProfile::create(type);
        profile->id = QStringLiteral("real");
        profile->name = QStringLiteral("real");
        profile->host = QStringLiteral("localhost");
        profile->port = port;
        profile->database = database;
        profile->user = user;
        *spec = ConnectSpec::fromProfile(*profile, qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_PASSWORD").arg(env))), false);
        QString program, error;
        QStringList arguments;
        if (!EngineClient::locateDefault(&program, &arguments, &error)) {
            QTest::qSkip(qPrintable(error), __FILE__, __LINE__);
            return false;
        }
        engine->setCommand(program, arguments);
        return true;
    }
};

QTEST_MAIN(PlanCompareTest)
#include "PlanCompareTest.moc"
