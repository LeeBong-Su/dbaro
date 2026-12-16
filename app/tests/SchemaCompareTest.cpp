// 스키마 비교: 줄 맞춤 diff, 고른 변경으로 스크립트 만들기, 비교 탭(목록·체크·DDL 나란히·스크립트 열기)
// 데이터 비교: 고른 행으로 스크립트 만들기(외래 키 순서), 비교 탭(테이블·행·값), 비교 창의 Data 모드
#include "core/DataSync.h"
#include "core/SchemaSync.h"
#include "core/TextDiff.h"
#include "ipc/EngineClient.h"
#include "ui/DataCompareTab.h"
#include "ui/DdlDiffView.h"
#include "ui/SchemaCompareDialog.h"
#include "ui/Language.h"
#include "ui/SchemaCompareTab.h"

#include <QCborArray>
#include <QFile>
#include <QComboBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>
#include <QTreeWidget>

using TextDiff::Kind;

namespace {

QCborMap statement(const QString &sql, int phase)
{
    QCborMap s;
    s.insert(QStringLiteral("sql"), sql);
    s.insert(QStringLiteral("phase"), phase);
    return s;
}

QCborMap change(qint64 id, const QString &what, const QString &name, const QString &verb, const QList<QCborMap> &statements,
                bool destructive = false, const QString &warning = {})
{
    QCborMap c;
    c.insert(QStringLiteral("id"), id);
    c.insert(QStringLiteral("what"), what);
    if (!name.isEmpty())
        c.insert(QStringLiteral("name"), name);
    c.insert(QStringLiteral("change"), verb);
    QCborArray list;
    for (const QCborMap &s : statements)
        list.append(s);
    c.insert(QStringLiteral("statements"), list);
    c.insert(QStringLiteral("destructive"), destructive);
    if (!warning.isEmpty())
        c.insert(QStringLiteral("warning"), warning);
    return c;
}

QCborMap object(const QString &kind, const QString &name, const QString &status, const QString &sourceDdl, const QString &targetDdl,
                const QList<QCborMap> &changes, const QString &detail = {})
{
    QCborMap o;
    o.insert(QStringLiteral("kind"), kind);
    o.insert(QStringLiteral("name"), name);
    if (!detail.isEmpty())
        o.insert(QStringLiteral("detail"), detail);
    o.insert(QStringLiteral("status"), status);
    if (!sourceDdl.isEmpty())
        o.insert(QStringLiteral("sourceDdl"), sourceDdl);
    if (!targetDdl.isEmpty())
        o.insert(QStringLiteral("targetDdl"), targetDdl);
    QCborArray list;
    for (const QCborMap &c : changes)
        list.append(c);
    o.insert(QStringLiteral("changes"), list);
    return o;
}

// PostgreSQL 비교 결과 흉내: emp 다름(컬럼 추가·지우기, 인덱스 바뀜), bonus 원본에만, old_v 대상에만, dept 같음
QCborMap sampleResult()
{
    QCborArray objects;
    objects.append(object(QStringLiteral("TABLE"), QStringLiteral("emp"), QStringLiteral("different"),
                          QStringLiteral("CREATE TABLE emp (\n  id integer NOT NULL,\n  ename varchar(40),\n  email varchar(100)\n);"),
                          QStringLiteral("CREATE TABLE emp (\n  id integer NOT NULL,\n  ename varchar(20),\n  old_flag char(1)\n);"),
                          {change(1, QStringLiteral("column"), QStringLiteral("email"), QStringLiteral("add"),
                                  {statement(QStringLiteral("ALTER TABLE emp ADD COLUMN email varchar(100);"), 5)}),
                           change(2, QStringLiteral("column"), QStringLiteral("old_flag"), QStringLiteral("drop"),
                                  {statement(QStringLiteral("ALTER TABLE emp DROP COLUMN old_flag;"), 13)}, true),
                           change(3, QStringLiteral("index"), QStringLiteral("emp_ename_ix"), QStringLiteral("modify"),
                                  {statement(QStringLiteral("DROP INDEX emp_ename_ix;"), 6),
                                   statement(QStringLiteral("CREATE INDEX emp_ename_ix ON emp (ename, dept_id);"), 6)},
                                  false, QStringLiteral("Index is rebuilt.\nIt may take a while."))}));
    objects.append(object(QStringLiteral("TABLE"), QStringLiteral("bonus"), QStringLiteral("sourceOnly"),
                          QStringLiteral("CREATE TABLE bonus (\n  amount numeric\n);"), {},
                          {change(4, QStringLiteral("object"), {}, QStringLiteral("add"),
                                  {statement(QStringLiteral("CREATE TABLE bonus (\n  amount numeric\n);"), 4)})}));
    objects.append(object(QStringLiteral("VIEW"), QStringLiteral("old_v"), QStringLiteral("targetOnly"), {},
                          QStringLiteral("CREATE VIEW old_v AS SELECT 1;"),
                          {change(5, QStringLiteral("object"), {}, QStringLiteral("drop"),
                                  {statement(QStringLiteral("DROP VIEW IF EXISTS old_v;"), 1)}, true)}));
    objects.append(object(QStringLiteral("TABLE"), QStringLiteral("dept"), QStringLiteral("same"),
                          QStringLiteral("CREATE TABLE dept (id integer);"), QStringLiteral("CREATE TABLE dept (id integer);"), {}));
    QCborMap result;
    result.insert(QStringLiteral("objects"), objects);
    result.insert(QStringLiteral("prologue"), QCborArray{QStringLiteral("SET search_path TO tgt, public;")});
    result.insert(QStringLiteral("epilogue"), QCborArray{});
    result.insert(QStringLiteral("notes"), QCborArray{QStringLiteral("Source: PostgreSQL 17.2\n(dev)")});
    return result;
}

QCborMap dataRow(qint64 id, const QString &change, const QCborArray &source, const QCborArray &target, const QList<int> &changed,
                 const QString &sql)
{
    QCborMap row;
    row.insert(QStringLiteral("id"), id);
    row.insert(QStringLiteral("change"), change);
    row.insert(QStringLiteral("source"), source.isEmpty() ? QCborValue(QCborValue::Null) : QCborValue(source));
    row.insert(QStringLiteral("target"), target.isEmpty() ? QCborValue(QCborValue::Null) : QCborValue(target));
    QCborArray list;
    for (int c : changed)
        list.append(c);
    row.insert(QStringLiteral("changed"), list);
    row.insert(QStringLiteral("sql"), sql);
    return row;
}

QCborMap dataTable(const QString &name, const QString &status, int order, const QStringList &columns, const QList<QCborMap> &rows,
                   const QStringList &after = {}, const QStringList &warnings = {})
{
    QCborMap t;
    t.insert(QStringLiteral("name"), name);
    t.insert(QStringLiteral("targetName"), name);
    t.insert(QStringLiteral("status"), status);
    t.insert(QStringLiteral("order"), order);
    QCborArray cols;
    for (int i = 0; i < columns.size(); ++i)
        cols.append(QCborMap{{QStringLiteral("name"), columns[i]}, {QStringLiteral("type"), QStringLiteral("integer")}, {QStringLiteral("key"), i == 0}});
    t.insert(QStringLiteral("columns"), cols);
    t.insert(QStringLiteral("key"), QCborArray{columns.value(0)});
    qint64 inserts = 0, updates = 0, deletes = 0;
    QCborArray list;
    for (const QCborMap &row : rows) {
        list.append(row);
        const QString change = row.value(QStringLiteral("change")).toString();
        inserts += change == QLatin1String("insert");
        updates += change == QLatin1String("update");
        deletes += change == QLatin1String("delete");
    }
    if (status == QLatin1String("same") || status == QLatin1String("different")) {
        t.insert(QStringLiteral("rows"), list);
        t.insert(QStringLiteral("sourceOnly"), inserts);
        t.insert(QStringLiteral("different"), updates);
        t.insert(QStringLiteral("targetOnly"), deletes);
        t.insert(QStringLiteral("same"), 5);
        t.insert(QStringLiteral("sourceRows"), 5 + inserts + updates);
        t.insert(QStringLiteral("targetRows"), 5 + deletes + updates);
    } else {
        t.insert(QStringLiteral("message"), QStringLiteral("The table has no primary key."));
    }
    t.insert(QStringLiteral("after"), QCborArray::fromStringList(after));
    t.insert(QStringLiteral("warnings"), QCborArray::fromStringList(warnings));
    return t;
}

// 데이터 비교 결과 흉내: emp(dept를 가리킴, 원본에만·다름·대상에만), dept(원본에만·대상에만), log(키 없음), codes(같음)
QCborMap sampleDataResult()
{
    QCborArray tables;
    tables.append(dataTable(QStringLiteral("emp"), QStringLiteral("different"), 1, {QStringLiteral("id"), QStringLiteral("name")},
                            {dataRow(10, QStringLiteral("insert"), {4, QStringLiteral("Choi")}, {}, {}, QStringLiteral("INSERT INTO emp VALUES (4, 'Choi');")),
                             dataRow(11, QStringLiteral("update"), {2, QStringLiteral("Lee")}, {2, QStringLiteral("Lee2")}, {1},
                                     QStringLiteral("UPDATE emp SET name = 'Lee' WHERE id = 2;")),
                             dataRow(12, QStringLiteral("delete"), {}, {6, QCborValue(QCborValue::Null)}, {}, QStringLiteral("DELETE FROM emp WHERE id = 6;"))},
                            {QStringLiteral("SELECT setval('emp_id_seq', 5);")}, {QStringLiteral("Only the first 3 of 9 differences are listed.")}));
    tables.append(dataTable(QStringLiteral("dept"), QStringLiteral("different"), 0, {QStringLiteral("id"), QStringLiteral("name")},
                            {dataRow(20, QStringLiteral("insert"), {30, QStringLiteral("Ops")}, {}, {}, QStringLiteral("INSERT INTO dept VALUES (30, 'Ops');")),
                             dataRow(21, QStringLiteral("delete"), {}, {40, QStringLiteral("Legacy")}, {}, QStringLiteral("DELETE FROM dept WHERE id = 40;"))}));
    tables.append(dataTable(QStringLiteral("log"), QStringLiteral("noKey"), 2, {}, {}));
    tables.append(dataTable(QStringLiteral("codes"), QStringLiteral("same"), 3, {QStringLiteral("code"), QStringLiteral("label")}, {}));
    QCborMap result;
    result.insert(QStringLiteral("tables"), tables);
    result.insert(QStringLiteral("prologue"), QCborArray{QStringLiteral("SET FOREIGN_KEY_CHECKS = 0;")});
    result.insert(QStringLiteral("epilogue"), QCborArray{QStringLiteral("SET FOREIGN_KEY_CHECKS = 1;")});
    result.insert(QStringLiteral("notes"), QCborArray{});
    result.insert(QStringLiteral("elapsedMs"), 1500);
    return result;
}

SchemaCompareSide side(const QString &id, const QString &name, const QString &database, const QString &schema)
{
    SchemaCompareSide s;
    s.profile.id = id;
    s.profile.name = name;
    s.profile.type = DbType::PostgreSQL;
    s.connectionId = id;
    s.database = database;
    s.schema = schema;
    return s;
}

QTreeWidgetItem *findItem(QTreeWidget *tree, const QString &text)
{
    const QList<QTreeWidgetItem *> found = tree->findItems(text, Qt::MatchStartsWith | Qt::MatchRecursive, 0);
    return found.isEmpty() ? nullptr : found.first();
}

} // namespace

class SchemaCompareTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // 사용자의 설정을 건드리지 않는다 (비교 창은 마지막 대상과 옵션을 기억한다)
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroSchemaCompareTest"));
        QCoreApplication::setApplicationName(QStringLiteral("DBaroSchemaCompareTest"));
        QSettings().clear();
    }

    void cleanupTestCase()
    {
        QSettings().clear();
    }

    void alignsChangedAddedAndRemovedLines()
    {
        const QStringList left = {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("d")};
        const QStringList right = {QStringLiteral("a"), QStringLiteral("x"), QStringLiteral("c"), QStringLiteral("d"), QStringLiteral("e")};
        const QList<TextDiff::Row> rows = TextDiff::align(left, right, false);
        QCOMPARE(rows.size(), 5);
        QCOMPARE(int(rows[0].kind), int(Kind::Same));
        QCOMPARE(int(rows[1].kind), int(Kind::Changed));
        QCOMPARE(rows[1].left, 1);
        QCOMPARE(rows[1].right, 1);
        QCOMPARE(int(rows[4].kind), int(Kind::Added));
        QCOMPARE(rows[4].left, -1);
        QCOMPARE(rows[4].right, 4);
        QCOMPARE(TextDiff::hunkStarts(rows), (QList<int>{1, 4}));
        QCOMPARE(TextDiff::changedRows(rows), 2);

        // 지운 줄만
        const QList<TextDiff::Row> removed = TextDiff::align({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")},
                                                             {QStringLiteral("a"), QStringLiteral("c")}, false);
        QCOMPARE(removed.size(), 3);
        QCOMPARE(int(removed[1].kind), int(Kind::Removed));
        QCOMPARE(removed[1].left, 1);
        QCOMPARE(removed[1].right, -1);

        // 한쪽이 비면 모두 한쪽에만
        const QList<TextDiff::Row> added = TextDiff::align({}, {QStringLiteral("a"), QStringLiteral("b")}, false);
        QCOMPARE(added.size(), 2);
        QCOMPARE(int(added[0].kind), int(Kind::Added));
        QCOMPARE(TextDiff::hunkStarts(added), (QList<int>{0}));
    }

    void pairsChangedLinesByFirstWord()
    {
        // 원본에만 있는 email이 다음 컬럼 sal과 짝지어지지 않는다
        const QStringList left = {QStringLiteral("CREATE TABLE emp ("), QStringLiteral("  ename varchar(40),"),
                                  QStringLiteral("  email varchar(100),"), QStringLiteral("  sal numeric DEFAULT 1000,"), QStringLiteral(");")};
        const QStringList right = {QStringLiteral("CREATE TABLE emp ("), QStringLiteral("  ename varchar(20),"),
                                   QStringLiteral("  \"SAL\" numeric DEFAULT 500,"), QStringLiteral(");")};
        const QList<TextDiff::Row> rows = TextDiff::align(left, right, true);
        QCOMPARE(rows.size(), 5);
        QCOMPARE(int(rows[1].kind), int(Kind::Changed));
        QCOMPARE(int(rows[2].kind), int(Kind::Removed));
        QCOMPARE(rows[2].left, 2);
        QCOMPARE(int(rows[3].kind), int(Kind::Changed));
        QCOMPARE(rows[3].left, 3);
        QCOMPARE(rows[3].right, 2);

        // 첫 낱말이 모두 다르면 앞에서부터 짝짓는다
        const QList<TextDiff::Row> other = TextDiff::align({QStringLiteral("x 1"), QStringLiteral("y 2")}, {QStringLiteral("z 3")}, false);
        QCOMPARE(other.size(), 2);
        QCOMPARE(int(other[0].kind), int(Kind::Changed));
        QCOMPARE(int(other[1].kind), int(Kind::Removed));
    }

    void ignoresWhitespaceWhenAsked()
    {
        const QStringList left = {QStringLiteral("CREATE TABLE t ("), QStringLiteral("  id   integer"), QStringLiteral(");")};
        const QStringList right = {QStringLiteral("CREATE TABLE t ("), QStringLiteral("    id integer  "), QStringLiteral(");")};
        QCOMPARE(TextDiff::changedRows(TextDiff::align(left, right, true)), 0);
        QCOMPARE(TextDiff::changedRows(TextDiff::align(left, right, false)), 1);
    }

    void largeTextsKeepEveryLineOnce()
    {
        QStringList left;
        QStringList right;
        for (int i = 0; i < 3000; ++i) {
            left << QStringLiteral("line %1").arg(i);
            if (i % 7 == 0)
                right << QStringLiteral("changed %1").arg(i);
            else if (i % 11 != 0)
                right << QStringLiteral("line %1").arg(i);
        }
        for (int i = 0; i < 50; ++i)
            right << QStringLiteral("extra %1").arg(i);
        // 아주 다른 글 (편집 거리가 상한을 넘음): 가운데를 통째로 바뀜으로
        QStringList other;
        for (int i = 0; i < 5000; ++i)
            other << QStringLiteral("other %1").arg(i);

        for (const QStringList &b : {right, other}) {
            const QList<TextDiff::Row> rows = TextDiff::align(left, b, false);
            int nextLeft = 0;
            int nextRight = 0;
            for (const TextDiff::Row &row : rows) {
                if (row.left >= 0)
                    QCOMPARE(row.left, nextLeft++);
                if (row.right >= 0)
                    QCOMPARE(row.right, nextRight++);
                if (row.kind == Kind::Same)
                    QCOMPARE(left.at(row.left), b.at(row.right));
            }
            QCOMPARE(nextLeft, int(left.size()));
            QCOMPARE(nextRight, int(b.size()));
        }
    }

    void defaultSelectionLeavesDropsOut()
    {
        const QSet<qint64> selected = SchemaSync::defaultSelection(sampleResult());
        QCOMPARE(selected, (QSet<qint64>{1, 3, 4}));
    }

    void statementsInPhaseOrder()
    {
        const QCborMap result = sampleResult();
        const QList<SchemaSync::Statement> list = SchemaSync::statements(result, {1, 2, 3, 4, 5});
        QStringList sql;
        for (const SchemaSync::Statement &s : list)
            sql << s.sql.section(u'\n', 0, 0);
        QCOMPARE(sql, (QStringList{
                          QStringLiteral("DROP VIEW IF EXISTS old_v;"),                 // 뷰 지우기 (1)
                          QStringLiteral("CREATE TABLE bonus ("),                       // 테이블 (4)
                          QStringLiteral("ALTER TABLE emp ADD COLUMN email varchar(100);"), // 컬럼 (5)
                          QStringLiteral("DROP INDEX emp_ename_ix;"),                   // 키·인덱스 (6), 객체 안 순서대로
                          QStringLiteral("CREATE INDEX emp_ename_ix ON emp (ename, dept_id);"),
                          QStringLiteral("ALTER TABLE emp DROP COLUMN old_flag;"),      // 컬럼 지우기 (13)
                      }));
        QCOMPARE(SchemaSync::describe(QCborMap{{QStringLiteral("what"), QStringLiteral("column")},
                                               {QStringLiteral("name"), QStringLiteral("ENAME")},
                                               {QStringLiteral("change"), QStringLiteral("modify")}}),
                 QStringLiteral("column ENAME: modify"));
        QCOMPARE(SchemaSync::describe(QCborMap{{QStringLiteral("what"), QStringLiteral("object")}, {QStringLiteral("change"), QStringLiteral("add")}}),
                 QStringLiteral("add"));
    }

    void scriptHasHeaderWarningsAndNotDropped()
    {
        const QCborMap result = sampleResult();
        SchemaSync::Header header{QStringLiteral("dev · src"), QStringLiteral("test · tgt"), QStringLiteral("2026-01-02T03:04:05")};
        const QString script = SchemaSync::script(result, SchemaSync::defaultSelection(result), header);
        QVERIFY(script.startsWith(QStringLiteral("-- Schema sync: make test · tgt match dev · src\n")));
        QVERIFY(script.contains(QStringLiteral("-- Generated by DBaro at 2026-01-02T03:04:05.\n")));
        QVERIFY(script.contains(QStringLiteral("-- 3 change(s) selected.\n")));
        QVERIFY(script.contains(QStringLiteral("-- Note: Source: PostgreSQL 17.2 (dev)\n"))); // 한 줄로
        // 앞 문장은 첫 문장보다 먼저
        const qsizetype prologue = script.indexOf(QStringLiteral("SET search_path TO tgt, public;"));
        QVERIFY(prologue > 0);
        QVERIFY(prologue < script.indexOf(QStringLiteral("CREATE TABLE bonus")));
        QVERIFY(script.contains(QStringLiteral("-- TABLE emp · index emp_ename_ix: modify\n-- WARNING: Index is rebuilt. It may take a while.\nDROP INDEX emp_ename_ix;\n")));
        QCOMPARE(script.count(QStringLiteral("-- WARNING:")), 1); // 변경마다 한 번
        QVERIFY(!script.contains(QStringLiteral("DROP VIEW")));
        QVERIFY(!script.contains(QStringLiteral("DROP COLUMN")));
        QVERIFY(script.contains(QStringLiteral("-- Not dropped (only in the target, not selected):\n--   VIEW old_v\n")));
        QVERIFY(script.contains(QStringLiteral("-- 1 other change(s) were not selected.\n")));

        // 고른 것이 없으면 머리 주석만
        const QString empty = SchemaSync::script(result, {}, header);
        QVERIFY(empty.contains(QStringLiteral("-- 0 change(s) selected.")));
        QVERIFY(!empty.contains(QStringLiteral("SET search_path")));
    }

    void diffViewAlignsBothSides()
    {
        DdlDiffView view;
        view.setTexts(QStringLiteral("a\nb\nc\n"), QStringLiteral("a\nc\nd"));
        // a / b(지움) / c / d(넣음): 양쪽 줄 수가 같다
        QCOMPARE(view.leftEditor()->document()->blockCount(), 4);
        QCOMPARE(view.rightEditor()->document()->blockCount(), 4);
        QCOMPARE(view.leftEditor()->toPlainText(), QStringLiteral("a\nb\nc\n"));
        QCOMPARE(view.rightEditor()->toPlainText(), QStringLiteral("a\n\nc\nd"));
        QCOMPARE(view.hunkCount(), 2);
        QCOMPARE(view.currentHunk(), 0);
        QCOMPARE(view.leftEditor()->extraSelections().size(), 2);
        view.nextHunk();
        QCOMPARE(view.currentHunk(), 1);
        view.nextHunk(); // 끝에서 처음으로
        QCOMPARE(view.currentHunk(), 0);
        view.previousHunk();
        QCOMPARE(view.currentHunk(), 1);

        // 한쪽에만 있는 객체: 칠하지 않는다
        view.setTexts(QStringLiteral("CREATE VIEW v AS SELECT 1;"), QString());
        QCOMPARE(view.rightEditor()->toPlainText(), QString());
        QVERIFY(view.leftEditor()->extraSelections().isEmpty());
        QCOMPARE(view.changedLines(), 0);
    }

    void tabListsObjectsAndOpensScript()
    {
        EngineClient engine; // 띄우지 않는다: 결과는 showResult로 넣는다
        SchemaCompareTab tab(&engine, side(QStringLiteral("c1"), QStringLiteral("dev"), {}, QStringLiteral("src")),
                             side(QStringLiteral("c2"), QStringLiteral("test"), QStringLiteral("hr"), QStringLiteral("tgt")),
                             {QStringLiteral("TABLE"), QStringLiteral("VIEW")}, QCborMap{}, {});
        tab.resize(1200, 800);
        tab.showResult(sampleResult());
        QVERIFY(tab.isLoaded());
        QCOMPARE(tab.selectedChanges(), (QSet<qint64>{1, 3, 4}));
        QVERIFY(tab.summaryText().contains(QStringLiteral("1 different")));
        QVERIFY(tab.summaryText().contains(QStringLiteral("3 change(s) selected")));
        QVERIFY(tab.notesText().contains(QStringLiteral("PostgreSQL 17.2")));
        QVERIFY(tab.scriptButton()->isEnabled());

        QTreeWidget *tree = tab.objectTree();
        QCOMPARE(tree->topLevelItemCount(), 4);
        QTreeWidgetItem *emp = findItem(tree, QStringLiteral("emp"));
        QTreeWidgetItem *oldView = findItem(tree, QStringLiteral("old_v"));
        QTreeWidgetItem *dept = findItem(tree, QStringLiteral("dept"));
        QVERIFY(emp && oldView && dept);
        QCOMPARE(emp->checkState(0), Qt::PartiallyChecked); // 컬럼 지우기만 빠짐
        QCOMPARE(oldView->checkState(0), Qt::Unchecked);    // 지우기는 처음에 빠져 있다
        QVERIFY(!(dept->flags() & Qt::ItemIsUserCheckable)); // 같은 객체는 고를 것이 없다
        QVERIFY(emp->parent()->text(0).startsWith(QStringLiteral("Different (1)")));
        QVERIFY(!dept->parent()->isExpanded());

        // 처음에는 바뀐 객체를 보인다: 변경 목록과 DDL 나란히
        QCOMPARE(tree->currentItem(), emp);
        QTreeWidget *changes = tab.changeList();
        QCOMPARE(changes->topLevelItemCount(), 3);
        QCOMPARE(changes->topLevelItem(0)->text(0), QStringLiteral("Column email: add"));
        QCOMPARE(changes->topLevelItem(1)->checkState(0), Qt::Unchecked);
        QCOMPARE(changes->topLevelItem(1)->text(1), QStringLiteral("Drops it from the target."));
        QVERIFY(tab.diffView()->hunkCount() > 0);
        QVERIFY(tab.diffView()->leftEditor()->toPlainText().contains(QStringLiteral("varchar(40)")));
        QVERIFY(tab.diffView()->rightEditor()->toPlainText().contains(QStringLiteral("varchar(20)")));

        // 변경 하나를 체크 → 객체가 모두 체크됨
        changes->topLevelItem(1)->setCheckState(0, Qt::Checked);
        QCOMPARE(tab.selectedChanges(), (QSet<qint64>{1, 2, 3, 4}));
        QCOMPARE(emp->checkState(0), Qt::Checked);
        // 객체 체크를 풀면 그 변경이 모두 빠진다
        emp->setCheckState(0, Qt::Unchecked);
        QCOMPARE(tab.selectedChanges(), (QSet<qint64>{4}));
        QCOMPARE(changes->topLevelItem(0)->checkState(0), Qt::Unchecked);
        // 묶음 체크: 대상에만 있는 것 모두 지우기
        oldView->parent()->setCheckState(0, Qt::Checked);
        QCOMPARE(tab.selectedChanges(), (QSet<qint64>{4, 5}));
        QCOMPARE(oldView->checkState(0), Qt::Checked);

        // 대상에만 있는 객체를 고르면 오른쪽만
        tab.selectObject(QStringLiteral("VIEW"), QStringLiteral("old_v"));
        QCOMPARE(tree->currentItem(), oldView);
        QVERIFY(tab.diffView()->leftEditor()->toPlainText().isEmpty());
        QVERIFY(tab.diffView()->rightEditor()->toPlainText().contains(QStringLiteral("old_v")));

        // 필터
        auto *filter = tab.findChild<QLineEdit *>();
        QVERIFY(filter);
        filter->setText(QStringLiteral("bon"));
        QVERIFY(emp->isHidden());
        QVERIFY(!findItem(tree, QStringLiteral("bonus"))->isHidden());
        QVERIFY(emp->parent()->isHidden());
        filter->clear();
        QVERIFY(!emp->isHidden());

        // 스크립트: 대상 연결·DB로
        QSignalSpy opened(&tab, &SchemaCompareTab::openSqlRequested);
        tab.openScript();
        QCOMPARE(opened.count(), 1);
        const QString script = opened.at(0).at(0).toString();
        QVERIFY(script.startsWith(QStringLiteral("-- Schema sync: make test/hr · tgt match dev · src")));
        QVERIFY(script.contains(QStringLiteral("CREATE TABLE bonus")));
        QVERIFY(script.contains(QStringLiteral("DROP VIEW IF EXISTS old_v;")));
        QVERIFY(!script.contains(QStringLiteral("ADD COLUMN email")));
        QCOMPARE(opened.at(0).at(1).toString(), QStringLiteral("Sync tgt"));
        QCOMPARE(opened.at(0).at(2).toString(), QStringLiteral("c2"));
        QCOMPARE(opened.at(0).at(3).toString(), QStringLiteral("hr"));

        // 아무것도 고르지 않으면 열 수 없다
        for (qint64 id : tab.selectedChanges())
            tab.setChangeSelected(id, false);
        QVERIFY(!tab.scriptButton()->isEnabled());
        tab.openScript();
        QCOMPARE(opened.count(), 1);
    }

    void dialogChecksTheTargetAndRemembersIt()
    {
        ConnectionProfile dev = ConnectionProfile::create(DbType::PostgreSQL);
        dev.id = QStringLiteral("a");
        dev.name = QStringLiteral("dev");
        dev.database = QStringLiteral("app");
        ConnectionProfile prod = ConnectionProfile::create(DbType::PostgreSQL);
        prod.id = QStringLiteral("b");
        prod.name = QStringLiteral("sales-prod");
        prod.database = QStringLiteral("app");
        prod.environment = Environment::Production;
        ConnectionProfile oracle = ConnectionProfile::create(DbType::Oracle);
        oracle.id = QStringLiteral("c");
        oracle.name = QStringLiteral("ora");
        const QList<ConnectionProfile> profiles = {dev, prod, oracle};

        SchemaCompareDialog dialog(profiles, nullptr, QStringLiteral("a"), QStringLiteral("src"));
        QCOMPARE(dialog.source().connectionId, QStringLiteral("a"));
        QCOMPARE(dialog.source().schema, QStringLiteral("src"));
        QVERIFY(dialog.source().database.isEmpty()); // 접속 설정의 DB
        QVERIFY(!dialog.compareButton()->isEnabled()); // 대상 스키마가 없다

        dialog.setTarget(QStringLiteral("a"), {}, QStringLiteral("src"));
        QVERIFY(dialog.problem().contains(QStringLiteral("same schema")));
        dialog.setTarget(QStringLiteral("c"), {}, QStringLiteral("SCOTT"));
        QVERIFY(dialog.problem().contains(QStringLiteral("same kind")));
        QVERIFY(!dialog.compareButton()->isEnabled());
        dialog.setTarget(QStringLiteral("b"), QStringLiteral("hr"), QStringLiteral("tgt"));
        QVERIFY2(dialog.problem().isEmpty(), qPrintable(dialog.problem()));
        QVERIFY(dialog.compareButton()->isEnabled());
        QVERIFY(dialog.warning().contains(QStringLiteral("production")));
        QCOMPARE(dialog.target().connectionId, QStringLiteral("b"));
        QCOMPARE(dialog.target().database, QStringLiteral("hr"));
        QCOMPARE(dialog.target().schema, QStringLiteral("tgt"));
        QVERIFY(dialog.options().value(QStringLiteral("ignoreSystemNames")).toBool());
        QVERIFY(!dialog.options().value(QStringLiteral("ignoreCase")).toBool());
        QCOMPARE(dialog.kinds().size(), 5);

        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            dialog.setAttribute(Qt::WA_DontShowOnScreen);
            dialog.show();
            QVERIFY(dialog.grab().save(shot + QStringLiteral("-dialog.png")));
        }

        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        // 같은 원본으로 다시 열면 마지막 대상
        SchemaCompareDialog again(profiles, nullptr, QStringLiteral("a"), QStringLiteral("src"));
        QCOMPARE(again.target().connectionId, QStringLiteral("b"));
        QCOMPARE(again.target().database, QStringLiteral("hr"));
        QCOMPARE(again.target().schema, QStringLiteral("tgt"));
    }

    void dataSyncScriptOrdersTables()
    {
        const QCborMap result = sampleDataResult();
        // 대상에만 있는 행을 지우는 DELETE는 처음에 빠져 있다
        QCOMPARE(DataSync::defaultSelection(result), (QSet<qint64>{10, 11, 20}));
        // INSERT·UPDATE는 가리켜지는 dept부터, DELETE는 가리키는 emp부터, 시퀀스는 INSERT 뒤
        QCOMPARE(DataSync::statements(result, {10, 11, 12, 20, 21}),
                 (QStringList{QStringLiteral("SET FOREIGN_KEY_CHECKS = 0;"), QStringLiteral("INSERT INTO dept VALUES (30, 'Ops');"),
                              QStringLiteral("INSERT INTO emp VALUES (4, 'Choi');"), QStringLiteral("UPDATE emp SET name = 'Lee' WHERE id = 2;"),
                              QStringLiteral("DELETE FROM emp WHERE id = 6;"), QStringLiteral("DELETE FROM dept WHERE id = 40;"),
                              QStringLiteral("SELECT setval('emp_id_seq', 5);"), QStringLiteral("SET FOREIGN_KEY_CHECKS = 1;")}));
        // emp의 INSERT를 고르지 않으면 시퀀스 문장도 없다
        QVERIFY(!DataSync::statements(result, {11, 20}).contains(QStringLiteral("SELECT setval('emp_id_seq', 5);")));
        QVERIFY(DataSync::statements(result, {}).isEmpty());

        DataSync::Header header{QStringLiteral("dev · src"), QStringLiteral("test · tgt"), QStringLiteral("2026-12-15T10:00:00")};
        const QString script = DataSync::script(result, {20, 21}, header);
        QVERIFY(script.startsWith(QStringLiteral("-- Data sync: make the rows of test · tgt match dev · src\n")));
        QVERIFY(script.contains(QStringLiteral("-- 2 row(s) selected.")));
        QVERIFY(script.contains(QStringLiteral("-- 3 other row(s) were not selected.")));
        QVERIFY(script.contains(QStringLiteral("-- dept: insert 1 row(s)\nINSERT INTO dept VALUES (30, 'Ops');")));
        QVERIFY(script.contains(QStringLiteral("-- dept: delete 1 row(s)\nDELETE FROM dept WHERE id = 40;")));
        // 고른 행이 없는 emp의 알릴 것은 넣지 않는다
        QVERIFY(!script.contains(QStringLiteral("WARNING")));
        QVERIFY(DataSync::script(result, {10}, header).contains(QStringLiteral("-- WARNING: emp: Only the first 3 of 9 differences are listed.")));
        QVERIFY(!DataSync::script(result, {}, header).contains(QStringLiteral("INSERT")));
    }

    void dataTabListsTablesAndOpensScript()
    {
        EngineClient engine; // 띄우지 않는다: 결과는 showResult로 넣는다
        DataCompareTab tab(&engine, side(QStringLiteral("c1"), QStringLiteral("dev"), {}, QStringLiteral("src")),
                           side(QStringLiteral("c2"), QStringLiteral("test"), QStringLiteral("hr"), QStringLiteral("tgt")),
                           {QStringLiteral("emp"), QStringLiteral("dept"), QStringLiteral("log"), QStringLiteral("codes")}, {}, 1000);
        tab.resize(1300, 800);
        tab.showResult(sampleDataResult());
        QVERIFY(tab.isLoaded());
        QCOMPARE(tab.selectedRows(), (QSet<qint64>{10, 11, 20}));
        QVERIFY2(tab.summaryText().contains(QStringLiteral("2 table(s) different · 1 same · 1 not compared · 3 row(s) selected")),
                 qPrintable(tab.summaryText()));
        QVERIFY(tab.scriptButton()->isEnabled());

        QTreeWidget *tables = tab.tableTree();
        QCOMPARE(tables->topLevelItemCount(), 4);
        QTreeWidgetItem *emp = findItem(tables, QStringLiteral("emp"));
        QTreeWidgetItem *dept = findItem(tables, QStringLiteral("dept"));
        QTreeWidgetItem *log = findItem(tables, QStringLiteral("log"));
        QVERIFY(emp && dept && log);
        QCOMPARE(emp->text(1), QStringLiteral("Different"));
        QCOMPARE(log->text(1), QStringLiteral("No key"));
        QCOMPARE(emp->text(4), QStringLiteral("1")); // 원본에만
        QCOMPARE(emp->text(6), QStringLiteral("1")); // 대상에만
        QCOMPARE(emp->checkState(0), Qt::PartiallyChecked); // DELETE만 빠짐
        QVERIFY(!(log->flags() & Qt::ItemIsUserCheckable));

        // 처음에는 다른 첫 테이블: 행과 값
        QCOMPARE(tables->currentItem(), emp);
        QTreeWidget *rows = tab.rowList();
        QCOMPARE(rows->topLevelItemCount(), 3);
        QCOMPARE(rows->headerItem()->text(1), QStringLiteral("id"));
        QCOMPARE(rows->topLevelItem(0)->text(0), QStringLiteral("Insert"));
        QCOMPARE(rows->topLevelItem(1)->text(2), QStringLiteral("Lee"));
        QVERIFY(rows->topLevelItem(1)->toolTip(2).contains(QStringLiteral("Target: Lee2")));
        QCOMPARE(rows->topLevelItem(2)->text(2), QStringLiteral("NULL")); // 지울 행은 대상 값
        QCOMPARE(rows->topLevelItem(2)->checkState(0), Qt::Unchecked);
        QVERIFY(tab.tableText().contains(QStringLiteral("Key: id")));
        QVERIFY(tab.tableText().contains(QStringLiteral("Only the first 3 of 9")));

        // 다른 행을 고르면 컬럼별 원본·대상 값
        rows->setCurrentItem(rows->topLevelItem(1));
        QTreeWidget *detail = tab.detailList();
        QCOMPARE(detail->topLevelItemCount(), 2);
        QCOMPARE(detail->topLevelItem(1)->text(1), QStringLiteral("Lee"));
        QCOMPARE(detail->topLevelItem(1)->text(2), QStringLiteral("Lee2"));
        QVERIFY(detail->topLevelItem(1)->font(0).bold());

        // 거르기: 대상에만 있는 행
        tab.setRowFilter(DataCompareTab::RowFilter::Delete);
        QCOMPARE(rows->topLevelItemCount(), 1);
        rows->topLevelItem(0)->setCheckState(0, Qt::Checked);
        QCOMPARE(tab.selectedRows(), (QSet<qint64>{10, 11, 12, 20}));
        QCOMPARE(emp->checkState(0), Qt::Checked);
        tab.setRowFilter(DataCompareTab::RowFilter::All);
        // 테이블 체크를 풀면 그 행이 모두 빠진다
        emp->setCheckState(0, Qt::Unchecked);
        QCOMPARE(tab.selectedRows(), (QSet<qint64>{20}));
        QCOMPARE(rows->topLevelItem(0)->checkState(0), Qt::Unchecked);

        // 키 없는 테이블은 까닭을 보인다
        tab.selectTable(QStringLiteral("log"));
        QCOMPARE(rows->topLevelItemCount(), 0);
        QVERIFY(tab.tableText().contains(QStringLiteral("no primary key")));

        // 스크립트: 대상 연결·DB로
        QSignalSpy opened(&tab, &DataCompareTab::openSqlRequested);
        tab.setTableSelected(QStringLiteral("dept"), true);
        tab.openScript();
        QCOMPARE(opened.count(), 1);
        const QString script = opened.at(0).at(0).toString();
        QVERIFY(script.startsWith(QStringLiteral("-- Data sync: make the rows of test/hr · tgt match dev · src")));
        QVERIFY(script.contains(QStringLiteral("DELETE FROM dept WHERE id = 40;")));
        QVERIFY(!script.contains(QStringLiteral("emp")));
        QCOMPARE(opened.at(0).at(1).toString(), QStringLiteral("Data Sync tgt"));
        QCOMPARE(opened.at(0).at(2).toString(), QStringLiteral("c2"));
        QCOMPARE(opened.at(0).at(3).toString(), QStringLiteral("hr"));

        tab.setTableSelected(QStringLiteral("dept"), false);
        QVERIFY(!tab.scriptButton()->isEnabled());
        tab.openScript();
        QCOMPARE(opened.count(), 1);
    }

    void dataDialogNeedsTables()
    {
        ConnectionProfile dev = ConnectionProfile::create(DbType::MySQL);
        dev.id = QStringLiteral("m1");
        dev.name = QStringLiteral("dev-my");
        ConnectionProfile test = ConnectionProfile::create(DbType::MariaDB);
        test.id = QStringLiteral("m2");
        test.name = QStringLiteral("test-maria");
        const QList<ConnectionProfile> profiles = {dev, test};

        SchemaCompareDialog dialog(profiles, nullptr, QStringLiteral("m1"), QStringLiteral("shop"), nullptr, SchemaCompareDialog::Mode::Data,
                                   {QStringLiteral("orders")});
        QCOMPARE(dialog.windowTitle(), QStringLiteral("Data Compare"));
        QVERIFY(dialog.tableList());
        QVERIFY(dialog.kinds().isEmpty());
        dialog.setTarget(QStringLiteral("m2"), {}, QStringLiteral("shop"));
        QVERIFY2(dialog.problem().contains(QStringLiteral("table")), qPrintable(dialog.problem()));

        // 목록(메타데이터가 없어 직접 넣는다)에서 테이블을 체크하면 비교할 수 있다
        dialog.addTable(QStringLiteral("orders"), false);
        QTreeWidgetItem *items = dialog.addTable(QStringLiteral("items"), false);
        QCOMPARE(dialog.tableList()->columnCount(), 2);
        dialog.tableList()->topLevelItem(0)->setCheckState(0, Qt::Checked);
        QVERIFY2(dialog.problem().isEmpty(), qPrintable(dialog.problem()));
        QCOMPARE(dialog.tables(), QStringList{QStringLiteral("orders")});
        QVERIFY(dialog.conditions().isEmpty());
        // 조건을 쓰면 그 테이블을 고른다. 조건은 고른 테이블의 것만
        items->setText(1, QStringLiteral("  qty > 0 "));
        QCOMPARE(items->checkState(0), Qt::Checked);
        QCOMPARE(dialog.tables(), (QStringList{QStringLiteral("orders"), QStringLiteral("items")}));
        QCOMPARE(dialog.conditions(), (QMap<QString, QString>{{QStringLiteral("items"), QStringLiteral("qty > 0")}}));
        // 이름 칸은 고치지 못한다
        QVERIFY(!dialog.tableList()->itemDelegateForColumn(0)->createEditor(dialog.tableList(), {}, {}));
        auto *exclude = dialog.findChild<QLineEdit *>(QStringLiteral("dataCompareExcludeColumns"));
        QVERIFY(exclude);
        exclude->setText(QStringLiteral("%_dt, updated_at ,"));
        QCOMPARE(dialog.excludeColumns(), (QStringList{QStringLiteral("%_dt"), QStringLiteral("updated_at")}));
        QCOMPARE(dialog.maxRows(), 1000);
        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));

        // 데이터 비교의 마지막 대상과 뺀 컬럼을 기억한다 (스키마 비교와 따로)
        SchemaCompareDialog again(profiles, nullptr, QStringLiteral("m1"), QStringLiteral("shop"), nullptr, SchemaCompareDialog::Mode::Data);
        QCOMPARE(again.target().connectionId, QStringLiteral("m2"));
        QCOMPARE(again.excludeColumns(), (QStringList{QStringLiteral("%_dt"), QStringLiteral("updated_at")}));
        SchemaCompareDialog schema(profiles, nullptr, QStringLiteral("m1"), QStringLiteral("shop"));
        QCOMPARE(schema.target().connectionId, QStringLiteral("m1"));
        // 조건은 원본 연결·스키마·테이블마다 기억한다
        QCOMPARE(QSettings().value(QStringLiteral("dataCompare/conditions/m1")).toMap().value(QStringLiteral("shop\titems")).toString(),
                 QStringLiteral("qty > 0"));
    }

    // 데이터 비교는 DB 종류가 달라도 된다 (스키마 비교는 안 된다)
    void dataDialogAcrossKinds()
    {
        ConnectionProfile pg = ConnectionProfile::create(DbType::PostgreSQL);
        pg.id = QStringLiteral("p1");
        pg.name = QStringLiteral("dev-pg");
        ConnectionProfile ora = ConnectionProfile::create(DbType::Oracle);
        ora.id = QStringLiteral("o1");
        ora.name = QStringLiteral("dev-ora");
        const QList<ConnectionProfile> profiles = {pg, ora};

        SchemaCompareDialog data(profiles, nullptr, QStringLiteral("p1"), QStringLiteral("public"), nullptr, SchemaCompareDialog::Mode::Data);
        data.setTarget(QStringLiteral("o1"), {}, QStringLiteral("HR"));
        data.addTable(QStringLiteral("emp"), true);
        QVERIFY2(data.problem().isEmpty(), qPrintable(data.problem()));
        QVERIFY2(data.warning().contains(QStringLiteral("different kinds")), qPrintable(data.warning()));
        QVERIFY(data.compareButton()->isEnabled());

        SchemaCompareDialog schema(profiles, nullptr, QStringLiteral("p1"), QStringLiteral("public"));
        schema.setTarget(QStringLiteral("o1"), {}, QStringLiteral("HR"));
        QVERIFY2(schema.problem().contains(QStringLiteral("same kind")), qPrintable(schema.problem()));
    }

    // 실제 엔진과 개발용 docker PostgreSQL (dev/seed/compare/data-postgres.sql을 넣은 뒤).
    // DBARO_TEST_PG_USER·DBARO_TEST_PG_PASSWORD가 없으면 건너뛴다. DBARO_TEST_SHOT이 있으면 탭 화면을 그 PNG로 남긴다.
    void realPostgresData()
    {
        const QString user = qEnvironmentVariable("DBARO_TEST_PG_USER");
        if (user.isEmpty())
            QSKIP("DBARO_TEST_PG_USER and DBARO_TEST_PG_PASSWORD are not set");
        QString program;
        QStringList arguments;
        QString error;
        if (!EngineClient::locateDefault(&program, &arguments, &error))
            QSKIP(qPrintable(error));
        EngineClient engine;
        engine.setCommand(program, arguments);
        const bool korean = qEnvironmentVariable("DBARO_TEST_LANGUAGE") == QLatin1String("ko") && Language::install(QStringLiteral("ko"));

        ConnectionProfile profile = ConnectionProfile::create(DbType::PostgreSQL);
        profile.id = QStringLiteral("pg");
        profile.name = QStringLiteral("dev-pg");
        profile.host = QStringLiteral("localhost");
        profile.port = 5432;
        profile.database = QStringLiteral("dbaro");
        profile.user = user;
        const ConnectSpec spec = ConnectSpec::fromProfile(profile, qEnvironmentVariable("DBARO_TEST_PG_PASSWORD"), true);
        const SchemaCompareSide source{profile, profile.id, {}, QStringLiteral("dbaro_dc_src"), spec};
        const SchemaCompareSide target{profile, profile.id, {}, QStringLiteral("dbaro_dc_dst"), spec};
        DataCompareTab tab(&engine, source, target,
                           {QStringLiteral("emp"), QStringLiteral("dept"), QStringLiteral("emp_role"), QStringLiteral("codes"),
                            QStringLiteral("same_t"), QStringLiteral("nokey_log")},
                           {}, 1000);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1500, 900);
        tab.show();
        tab.start();
        QTRY_VERIFY_WITH_TIMEOUT(!tab.isLoading(), 120000);
        QVERIFY2(tab.isLoaded(), qPrintable(tab.statusText()));

        QHash<QString, QCborMap> tables;
        for (const QCborValue &value : tab.result().value(QStringLiteral("tables")).toArray())
            tables.insert(value.toMap().value(QStringLiteral("name")).toString(), value.toMap());
        QCOMPARE(tables.value(QStringLiteral("emp")).value(QStringLiteral("different")).toInteger(), 3);
        QCOMPARE(tables.value(QStringLiteral("dept")).value(QStringLiteral("status")).toString(), QStringLiteral("different"));
        QCOMPARE(tables.value(QStringLiteral("same_t")).value(QStringLiteral("status")).toString(), QStringLiteral("same"));
        // 키 없는 테이블은 모든 컬럼으로
        QCOMPARE(tables.value(QStringLiteral("nokey_log")).value(QStringLiteral("status")).toString(), QStringLiteral("different"));
        QVERIFY(tables.value(QStringLiteral("nokey_log")).value(QStringLiteral("matchAll")).toBool());
        tab.selectTable(QStringLiteral("nokey_log"));
        QVERIFY2(tab.tableText().contains(korean ? QStringLiteral("키") : QStringLiteral("No key")), qPrintable(tab.tableText()));
        QCOMPARE(tab.rowList()->topLevelItemCount(), 5);
        QCOMPARE(tab.rowList()->columnCount(), 3); // 바뀐 것, line, n (앞 테이블의 머리글이 남지 않는다)

        tab.selectTable(QStringLiteral("emp"));
        QCOMPARE(tab.rowList()->topLevelItemCount(), 5);
        QVERIFY(tab.tableText().contains(korean ? QStringLiteral("email") : QStringLiteral("Columns only in source: email")));

        const QString script = tab.script();
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            QTest::qWait(100); // 글이 바뀐 라벨의 자리를 다시 잡는다
            QVERIFY(tab.grab().save(shot));
            QFile file(shot + QStringLiteral(".sql"));
            if (file.open(QIODevice::WriteOnly))
                file.write(script.toUtf8());
        }
        QVERIFY(script.contains(QStringLiteral("INSERT INTO dbaro_dc_dst.dept (id, name) VALUES (30, 'Ops');")));
        QVERIFY(script.contains(QStringLiteral("OVERRIDING SYSTEM VALUE")));
        QVERIFY(script.contains(QStringLiteral("SELECT setval(pg_get_serial_sequence('dbaro_dc_dst.emp', 'id')")));
        QVERIFY(!script.contains(QStringLiteral("DELETE FROM"))); // 지우기는 처음에 빠져 있다

        // 한 테이블만 조건으로 다시 비교: emp는 id 3까지 (2·3번이 다르다). 다른 테이블의 결과·고른 행은 그대로
        tab.selectTable(QStringLiteral("emp"));
        QVERIFY(tab.whereEdit()->isEnabled());
        const qsizetype selectedBefore = tab.selectedRows().size();
        tab.whereEdit()->setText(QStringLiteral("id <= 3"));
        QTest::keyClick(tab.whereEdit(), Qt::Key_Return);
        QVERIFY(tab.isLoading());
        QTRY_VERIFY_WITH_TIMEOUT(!tab.isLoading(), 60000);
        auto table = [&tab](const QString &name) {
            for (const QCborValue &value : tab.result().value(QStringLiteral("tables")).toArray()) {
                if (value.toMap().value(QStringLiteral("name")).toString() == name)
                    return value.toMap();
            }
            return QCborMap();
        };
        QVERIFY2(tab.statusText().startsWith(QStringLiteral("Compared emp")) || korean, qPrintable(tab.statusText()));
        QCOMPARE(table(QStringLiteral("emp")).value(QStringLiteral("different")).toInteger(), 2);
        QCOMPARE(table(QStringLiteral("emp")).value(QStringLiteral("sourceOnly")).toInteger(), 0);
        QCOMPARE(table(QStringLiteral("emp")).value(QStringLiteral("where")).toString(), QStringLiteral("id <= 3"));
        QCOMPARE(table(QStringLiteral("dept")).value(QStringLiteral("status")).toString(), QStringLiteral("different"));
        QCOMPARE(tab.tableTree()->currentItem()->text(0), QStringLiteral("emp"));
        QCOMPARE(tab.rowList()->topLevelItemCount(), 2);
        QCOMPARE(tab.whereEdit()->text(), QStringLiteral("id <= 3"));
        QCOMPARE(tab.conditions().value(QStringLiteral("emp")), QStringLiteral("id <= 3"));
        if (!shot.isEmpty()) {
            QTest::qWait(100);
            QVERIFY(tab.grab().save(QString(shot).replace(QStringLiteral(".png"), QStringLiteral("-where.png"))));
            tab.selectTable(QStringLiteral("nokey_log"));
            QTest::qWait(100);
            QVERIFY(tab.grab().save(QString(shot).replace(QStringLiteral(".png"), QStringLiteral("-nokey.png"))));
            tab.selectTable(QStringLiteral("emp"));
        }
        // emp의 행 3개(insert 1, update 3 중 id 4·5 빠짐) → update 2: 다른 테이블의 고른 행은 그대로
        QCOMPARE(tab.selectedRows().size(), selectedBefore - 4 + 2);
        // 새 행 id는 겹치지 않는다
        QSet<qint64> ids;
        int rowCount = 0;
        for (const QCborValue &value : tab.result().value(QStringLiteral("tables")).toArray()) {
            for (const QCborValue &row : value.toMap().value(QStringLiteral("rows")).toArray()) {
                ids.insert(row.toMap().value(QStringLiteral("id")).toInteger());
                ++rowCount;
            }
        }
        QCOMPARE(int(ids.size()), rowCount);
        // 받지 않는 조건(;)이면 앞의 결과와 조건이 그대로
        tab.compareTable(QStringLiteral("emp"), QStringLiteral("1=1; DELETE FROM emp"));
        QTRY_VERIFY_WITH_TIMEOUT(!tab.isLoading(), 60000);
        QVERIFY2(tab.statusText().contains(QStringLiteral("one expression")) || korean, qPrintable(tab.statusText()));
        QCOMPARE(tab.conditions().value(QStringLiteral("emp")), QStringLiteral("id <= 3"));
        QCOMPARE(table(QStringLiteral("emp")).value(QStringLiteral("different")).toInteger(), 2);
        // 조건을 지우면 모든 행
        tab.compareTable(QStringLiteral("emp"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!tab.isLoading(), 60000);
        QCOMPARE(table(QStringLiteral("emp")).value(QStringLiteral("different")).toInteger(), 3);
        QVERIFY(tab.conditions().isEmpty());
    }

    // 실제 엔진과 개발용 docker PostgreSQL (dev/seed/compare/postgres.sql을 넣은 뒤).
    // DBARO_TEST_PG_USER·DBARO_TEST_PG_PASSWORD가 없으면 건너뛴다. DBARO_TEST_SHOT이 있으면 탭 화면을 그 PNG로 남긴다.
    // DBARO_TEST_LANGUAGE=ko면 한국어 화면으로 (글이 넘치지 않는지 볼 때).
    void realPostgres()
    {
        const QString user = qEnvironmentVariable("DBARO_TEST_PG_USER");
        if (user.isEmpty())
            QSKIP("DBARO_TEST_PG_USER and DBARO_TEST_PG_PASSWORD are not set");
        QString program;
        QStringList arguments;
        QString error;
        if (!EngineClient::locateDefault(&program, &arguments, &error))
            QSKIP(qPrintable(error));
        EngineClient engine;
        engine.setCommand(program, arguments);
        const bool korean = qEnvironmentVariable("DBARO_TEST_LANGUAGE") == QLatin1String("ko") && Language::install(QStringLiteral("ko"));

        ConnectionProfile profile = ConnectionProfile::create(DbType::PostgreSQL);
        profile.id = QStringLiteral("pg");
        profile.name = QStringLiteral("dev-pg");
        profile.host = QStringLiteral("localhost");
        profile.port = 5432;
        profile.database = QStringLiteral("dbaro");
        profile.user = user;
        const ConnectSpec spec = ConnectSpec::fromProfile(profile, qEnvironmentVariable("DBARO_TEST_PG_PASSWORD"), true);
        const SchemaCompareSide source{profile, profile.id, {}, QStringLiteral("dbaro_cmp_src"), spec};
        const SchemaCompareSide target{profile, profile.id, {}, QStringLiteral("dbaro_cmp_dst"), spec};
        SchemaCompareTab tab(&engine, source, target,
                             {QStringLiteral("TABLE"), QStringLiteral("VIEW"), QStringLiteral("SEQUENCE"), QStringLiteral("ROUTINE"),
                              QStringLiteral("TRIGGER")},
                             QCborMap{{QStringLiteral("ignoreWhitespace"), true}}, {});
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1500, 900);
        tab.show();
        tab.start();
        QTRY_VERIFY_WITH_TIMEOUT(!tab.isLoading(), 120000);
        QVERIFY2(tab.isLoaded(), qPrintable(tab.statusText()));

        QHash<QString, QString> status;
        for (const QCborValue &value : tab.result().value(QStringLiteral("objects")).toArray()) {
            const QCborMap o = value.toMap();
            status.insert(o.value(QStringLiteral("name")).toString(), o.value(QStringLiteral("status")).toString());
        }
        QCOMPARE(status.value(QStringLiteral("dept")), QStringLiteral("same"));
        QCOMPARE(status.value(QStringLiteral("emp")), QStringLiteral("different"));
        QCOMPARE(status.value(QStringLiteral("bonus")), QStringLiteral("sourceOnly"));
        QCOMPARE(status.value(QStringLiteral("legacy")), QStringLiteral("targetOnly"));

        tab.selectObject(QStringLiteral("TABLE"), QStringLiteral("emp"));
        QStringList changes;
        for (int i = 0; i < tab.changeList()->topLevelItemCount(); ++i)
            changes << tab.changeList()->topLevelItem(i)->text(0);
        QVERIFY2(changes.contains(korean ? QStringLiteral("컬럼 email: 추가") : QStringLiteral("Column email: add")), qPrintable(changes.join(u'|')));
        QVERIFY(tab.diffView()->hunkCount() > 0);

        // DB가 만든 DDL로 바꿔 보기
        tab.setDdlMode(SchemaCompareTab::DdlMode::Database);
        QTRY_VERIFY_WITH_TIMEOUT(tab.diffView()->leftEditor()->toPlainText().contains(QStringLiteral("CREATE TABLE")), 30000);
        QVERIFY(tab.diffView()->rightEditor()->toPlainText().contains(QStringLiteral("CREATE TABLE")));
        tab.setDdlMode(SchemaCompareTab::DdlMode::Compare);

        const QString script = tab.script();
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            QTest::qWait(100); // 글이 바뀐 라벨의 자리를 다시 잡는다
            QVERIFY(tab.grab().save(shot));
            QFile file(shot + QStringLiteral(".sql"));
            if (file.open(QIODevice::WriteOnly))
                file.write(script.toUtf8());
        }

        QVERIFY(script.contains(QStringLiteral("SET search_path TO dbaro_cmp_dst")));
        QVERIFY(script.contains(QStringLiteral("CREATE TABLE dbaro_cmp_dst.bonus")));
        QVERIFY(!script.contains(QStringLiteral("DROP TABLE dbaro_cmp_dst.legacy"))); // 지우기는 처음에 빠져 있다

    }
};

QTEST_MAIN(SchemaCompareTest)
#include "SchemaCompareTest.moc"
