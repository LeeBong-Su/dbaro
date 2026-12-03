// 스키마 비교: 줄 맞춤 diff, 고른 변경으로 스크립트 만들기, 비교 탭(목록·체크·DDL 나란히·스크립트 열기)
#include "core/SchemaSync.h"
#include "core/TextDiff.h"
#include "ipc/EngineClient.h"
#include "ui/DdlDiffView.h"
#include "ui/SchemaCompareDialog.h"
#include "ui/Language.h"
#include "ui/SchemaCompareTab.h"

#include <QCborArray>
#include <QFile>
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
