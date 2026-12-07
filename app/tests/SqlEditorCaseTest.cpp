// SQL 에디터: 고른 글자를 대문자로·소문자로 (오른쪽 클릭 메뉴, Ctrl+Shift+U·L, 세로 선택),
// SQL 검사의 밑줄과 빠른 수정 (연결 없이 볼 수 있는 것)
#include "core/ConnectSpec.h"
#include "ipc/EngineClient.h"
#include "ui/MetadataService.h"
#include "ui/SqlEditor.h"
#include "ui/SqlInspector.h"

#include <QAction>
#include <QMenu>
#include <QTest>
#include <QTextCursor>

class SqlEditorCaseTest : public QObject
{
    Q_OBJECT

private:
    static void select(SqlEditor &editor, int from, int to)
    {
        QTextCursor cursor(editor.document());
        cursor.setPosition(from);
        cursor.setPosition(to, QTextCursor::KeepAnchor);
        editor.setTextCursor(cursor);
    }

    static QAction *action(QMenu *menu, const QString &name)
    {
        for (QAction *a : menu->actions()) {
            if (a->objectName() == name)
                return a;
        }
        return nullptr;
    }

private slots:
    void changesTheSelectionAndKeepsItSelected()
    {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("select emp_name from emp where dept = 'Sales';"));
        select(editor, 0, 20); // "select emp_name from"
        editor.changeCase(true);
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT EMP_NAME FROM emp where dept = 'Sales';"));
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("SELECT EMP_NAME FROM"));

        // 같은 선택으로 다시 소문자로, 실행 취소 한 번에 하나씩 되돌아간다
        editor.changeCase(false);
        QCOMPARE(editor.toPlainText(), QStringLiteral("select emp_name from emp where dept = 'Sales';"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT EMP_NAME FROM emp where dept = 'Sales';"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), QStringLiteral("select emp_name from emp where dept = 'Sales';"));

        // 뒤에서 앞으로 고른 선택도 방향 그대로
        select(editor, 46, 38); // "'Sales';" 를 거꾸로
        editor.changeCase(true);
        QCOMPARE(editor.toPlainText(), QStringLiteral("select emp_name from emp where dept = 'SALES';"));
        QCOMPARE(editor.textCursor().position(), 38);
        QCOMPARE(editor.textCursor().anchor(), 46);
    }

    void keysAndMultipleLines()
    {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("select a\nfrom t\nwhere b = 1"));
        editor.selectAll();
        QTest::keyClick(&editor, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT A\nFROM T\nWHERE B = 1"));
        QTest::keyClick(&editor, Qt::Key_L, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor.toPlainText(), QStringLiteral("select a\nfrom t\nwhere b = 1"));
        QCOMPARE(editor.document()->blockCount(), 3);

        // 고른 것이 없으면 아무 일도 하지 않는다
        select(editor, 3, 3);
        QTest::keyClick(&editor, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor.toPlainText(), QStringLiteral("select a\nfrom t\nwhere b = 1"));
    }

    void columnSelection()
    {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("select a\nselect b\nselect c"));
        select(editor, 0, 0);
        // Alt+Shift+방향키: 세로(블록) 선택 — 세 줄의 "select"
        for (int i = 0; i < 6; ++i)
            QTest::keyClick(&editor, Qt::Key_Right, Qt::AltModifier | Qt::ShiftModifier);
        QTest::keyClick(&editor, Qt::Key_Down, Qt::AltModifier | Qt::ShiftModifier);
        QTest::keyClick(&editor, Qt::Key_Down, Qt::AltModifier | Qt::ShiftModifier);
        QVERIFY(editor.hasExtraCursors());
        QVERIFY(editor.hasSelectedText());
        // 오른쪽 클릭(메뉴를 열 때)은 세로 선택을 지우지 않는다
        QTest::mousePress(editor.viewport(), Qt::RightButton, {}, QPoint(40, 5));
        QTest::mouseRelease(editor.viewport(), Qt::RightButton, {}, QPoint(40, 5));
        QVERIFY(editor.hasExtraCursors());
        QTest::keyClick(&editor, Qt::Key_U, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT a\nSELECT b\nSELECT c"));
        QVERIFY(editor.hasExtraCursors()); // 세로 선택은 그대로
        editor.undo();
        QCOMPARE(editor.toPlainText(), QStringLiteral("select a\nselect b\nselect c"));
    }

    void contextMenu()
    {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("select 1 from dual"));
        select(editor, 0, 6);
        QMenu *menu = editor.createEditorContextMenu(QPoint(5, 5));
        QAction *upper = action(menu, QStringLiteral("toUppercase"));
        QAction *lower = action(menu, QStringLiteral("toLowercase"));
        QVERIFY(upper && lower);
        QVERIFY(upper->isEnabled());
        QCOMPARE(upper->shortcut(), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_U));
        // 모두 선택 앞에 있다
        const QList<QAction *> actions = menu->actions();
        const int selectAll = int(actions.indexOf(action(menu, QStringLiteral("select-all"))));
        QVERIFY(selectAll > actions.indexOf(lower));
        upper->trigger();
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT 1 from dual"));
        delete menu;

        // 고른 것이 없거나 읽기 전용이면 쓸 수 없다
        select(editor, 2, 2);
        menu = editor.createEditorContextMenu(QPoint(5, 5));
        QVERIFY(!action(menu, QStringLiteral("toUppercase"))->isEnabled());
        delete menu;
        editor.setReadOnly(true);
        select(editor, 0, 6);
        menu = editor.createEditorContextMenu(QPoint(5, 5));
        QVERIFY(!action(menu, QStringLiteral("toLowercase"))->isEnabled());
        delete menu;
        editor.changeCase(false);
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT 1 from dual"));
    }

    void inspection()
    {
        SqlEditor editor;
        editor.setDialect(SqlDialect::Oracle);
        editor.setPlainText(QStringLiteral("select * from (select 1 a, 2 b from dual) x;\ndelete from emp;"));
        editor.inspector()->inspectNow();
        // 연결이 없으면 테이블은 묻지 않고 WHERE 없는 DELETE만 경고한다
        QCOMPARE(editor.inspectionMarks().size(), 1);
        const SqlEditor::InspectionMark mark = editor.inspectionMarks().first();
        QVERIFY(mark.warning);
        QVERIFY2(mark.message.contains(QStringLiteral("DELETE")), qPrintable(mark.message));
        QVERIFY(mark.cursor.selectionStart() > int(editor.toPlainText().indexOf(u';')));

        // * 자리의 빠른 수정: 서브쿼리의 컬럼으로 펼치고, 실행 취소 한 번에 되돌아간다
        QMenu menu;
        QAction *expand = nullptr;
        for (QAction *a : editor.inspector()->actionsAt(7, &menu)) {
            if (a->text().startsWith(QStringLiteral("Expand")))
                expand = a;
        }
        QVERIFY(expand);
        expand->trigger();
        QVERIFY2(editor.toPlainText().startsWith(QStringLiteral("select a, b from (select 1 a, 2 b from dual) x;")),
                 qPrintable(editor.toPlainText()));
        editor.undo();
        QCOMPARE(editor.toPlainText(), QStringLiteral("select * from (select 1 a, 2 b from dual) x;\ndelete from emp;"));

        // 일반 SQL은 검사하지 않고 고칠 것도 없다
        editor.setDialect(SqlDialect::Generic);
        editor.inspector()->inspectNow();
        QVERIFY(editor.inspectionMarks().isEmpty());
        QVERIFY(editor.inspector()->actionsAt(7, &menu).isEmpty());
    }

    // 실제 엔진과 개발용 docker DB (dev/seed의 emp·dept): 엔진 metaResolve로 묻고 답이 오면 밑줄을 긋는다.
    // DBARO_TEST_PG_USER·_PASSWORD, DBARO_TEST_ORACLE_USER·_PASSWORD(FREEPDB1)가 없으면 그 DB는 건너뛴다.
    void inspectionOnRealDatabase_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("env");
        QTest::addColumn<QString>("database");
        QTest::newRow("postgres") << int(DbType::PostgreSQL) << QStringLiteral("PG") << QStringLiteral("dbaro");
        QTest::newRow("oracle") << int(DbType::Oracle) << QStringLiteral("ORACLE") << QStringLiteral("FREEPDB1");
    }

    void inspectionOnRealDatabase()
    {
        QFETCH(int, type);
        QFETCH(QString, env);
        QFETCH(QString, database);
        const QString user = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_USER").arg(env)));
        const QString password = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_PASSWORD").arg(env)));
        if (user.isEmpty())
            QSKIP(qPrintable(QStringLiteral("DBARO_TEST_%1_USER and DBARO_TEST_%1_PASSWORD are not set").arg(env)));
        QString program;
        QStringList arguments;
        QString error;
        if (!EngineClient::locateDefault(&program, &arguments, &error))
            QSKIP(qPrintable(error));
        EngineClient engine;
        engine.setCommand(program, arguments);
        ConnectionProfile profile = ConnectionProfile::create(DbType(type));
        profile.id = QStringLiteral("real");
        profile.name = QStringLiteral("real");
        profile.host = QStringLiteral("localhost");
        profile.port = Db::defaultPort(DbType(type));
        profile.database = database;
        profile.user = user;
        MetadataService metadata(&engine);
        metadata.setSpecProvider([password](const ConnectionProfile &p, ConnectSpec *spec, bool) {
            *spec = ConnectSpec::fromProfile(p, password, true);
            return true;
        });
        metadata.setProfiles({profile});

        SqlEditor editor;
        editor.setDialect(type == int(DbType::Oracle) ? SqlDialect::Oracle : SqlDialect::PostgreSql);
        const QString sql = QStringLiteral("select e.emp_name, e.nope from emp e;\n"
                                           "select * from missing_tab;\n"
                                           "select d.dept_name from dept d where d.dept_id = 1;\n"
                                           "select * from dept;");
        editor.setPlainText(sql);
        editor.inspector()->setConnection(&metadata, profile.id);
        editor.inspector()->inspectNow();
        // 답이 오기 전에는 이름 검사를 미룬다
        QVERIFY(editor.inspectionMarks().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(editor.inspectionMarks().size(), 2, 60000);
        QStringList marked;
        for (const SqlEditor::InspectionMark &mark : editor.inspectionMarks()) {
            QVERIFY(!mark.warning);
            marked << mark.cursor.selectedText();
        }
        QCOMPARE(marked, (QStringList{QStringLiteral("nope"), QStringLiteral("missing_tab")}));
        // DBARO_TEST_SHOT이 있으면 밑줄 그린 편집기를 그 이름(-postgres.png 등)으로 남긴다
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            editor.setAttribute(Qt::WA_DontShowOnScreen);
            editor.resize(620, 160);
            editor.show();
            QVERIFY(editor.grab().save(QStringLiteral("%1-%2.png").arg(shot, QString::fromLatin1(QTest::currentDataTag()))));
            editor.hide();
        }

        // 실제 컬럼으로 * 펼치기
        QMenu menu;
        QAction *expand = nullptr;
        for (QAction *a : editor.inspector()->actionsAt(int(sql.lastIndexOf(u'*')), &menu)) {
            if (a->text().startsWith(QStringLiteral("Expand")))
                expand = a;
        }
        QVERIFY(expand);
        expand->trigger();
        QVERIFY2(editor.toPlainText().endsWith(QStringLiteral("select dept_id, dept_name, location from dept;")),
                 qPrintable(editor.toPlainText()));
    }
};

QTEST_MAIN(SqlEditorCaseTest)
#include "SqlEditorCaseTest.moc"
