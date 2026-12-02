// SQL 에디터: 고른 글자를 대문자로·소문자로 (오른쪽 클릭 메뉴, Ctrl+Shift+U·L, 세로 선택)
#include "ui/SqlEditor.h"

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
};

QTEST_MAIN(SqlEditorCaseTest)
#include "SqlEditorCaseTest.moc"
