// SQL 스니펫: 자리 표시 읽기, 저장·불러오기, 에디터에서 줄임말 + Tab으로 펼치기·자리 옮기기·같은 번호 따라 바뀌기,
// 자동완성 목록(Ctrl+J 포함), 관리 창
#include "core/SqlSnippets.h"
#include "ui/SnippetDialog.h"
#include "ui/SqlCompleter.h"
#include "ui/SqlEditor.h"

#include <QComboBox>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

using SqlSnippets::Field;

namespace {

QList<int> numbers(const SqlSnippets::Expansion &expansion)
{
    QList<int> list;
    for (const Field &field : expansion.fields)
        list << field.number;
    return list;
}

QString fieldText(const SqlSnippets::Expansion &expansion, int index)
{
    const Field &field = expansion.fields.at(index);
    return expansion.text.mid(field.start, field.length);
}

void typeAndTab(SqlEditor &editor, const QString &text)
{
    QTest::keyClicks(&editor, text);
    QTest::keyClick(&editor, Qt::Key_Tab);
}

} // namespace

class SqlSnippetTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    QString m_path;

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_path = m_dir.filePath(QStringLiteral("snippets.json"));
        SqlSnippets::setLibraryPath(m_path); // 사용자의 스니펫을 건드리지 않는다
    }

    void init()
    {
        QFile::remove(m_path);
        SqlSnippets::setLibraryPath(m_path); // 기본 스니펫으로 시작
    }

    void expandReadsFields()
    {
        // 번호 순서가 아닌 글 순서로 자리를 돌려준다. 둘째 줄부터 들여쓰기
        const auto e = SqlSnippets::expand(QStringLiteral("SELECT ${2:*}\nFROM ${1:table}$0"), QStringLiteral("  "));
        QCOMPARE(e.text, QStringLiteral("SELECT *\n  FROM table"));
        QCOMPARE(numbers(e), (QList<int>{2, 1, 0}));
        QCOMPARE(fieldText(e, 0), QStringLiteral("*"));
        QCOMPARE(fieldText(e, 1), QStringLiteral("table"));
        QCOMPARE(e.fields.at(2).start, int(e.text.size()));
        QCOMPARE(e.fields.at(2).length, 0);

        // 같은 번호는 첫 기본 글자를 함께 쓴다. 기본 글자가 없는 $1, 두 자리 번호
        const auto mirrors = SqlSnippets::expand(QStringLiteral("SELECT $3, ${1}, ${12:x} GROUP BY ${3:col}, $3"));
        QCOMPARE(mirrors.text, QStringLiteral("SELECT col, , x GROUP BY col, col"));
        QCOMPARE(numbers(mirrors), (QList<int>{3, 1, 12, 3, 3}));
        QCOMPARE(fieldText(mirrors, 1), QString());

        // 자리 표시가 아닌 $는 그대로: V$SESSION, $$ 본문, 닫히지 않은 ${, \$ 와 기본 글자 안의 \}
        const auto plain = SqlSnippets::expand(QStringLiteral("SELECT * FROM v$session WHERE x = $$a$$ AND ${x} AND \\$1 AND ${1:a\\}b} ${2"));
        QCOMPARE(plain.text, QStringLiteral("SELECT * FROM v$session WHERE x = $$a$$ AND ${x} AND $1 AND a}b ${2"));
        QCOMPARE(numbers(plain), QList<int>{1});

        // 기본 글자에 줄바꿈이 있으면 그것도 들여쓴다. 윈도 줄바꿈은 \n으로
        const auto lines = SqlSnippets::expand(QStringLiteral("BEGIN\r\n  ${1:NULL;\nNULL;}\r\nEND;"), QStringLiteral("\t"));
        QCOMPARE(lines.text, QStringLiteral("BEGIN\n\t  NULL;\n\tNULL;\n\tEND;"));
        QCOMPARE(fieldText(lines, 0), QStringLiteral("NULL;\n\tNULL;"));
    }

    void defaultsAndLookups()
    {
        const QList<SqlSnippet> defaults = SqlSnippets::defaults();
        QVERIFY2(SqlSnippets::problem(defaults).isEmpty(), qPrintable(SqlSnippets::problem(defaults)));
        // 같은 줄임말이면 그 DB용이 먼저
        QCOMPARE(SqlSnippets::find(defaults, QStringLiteral("LIM"), SqlDialect::Oracle)->body,
                 QStringLiteral("FETCH FIRST ${1:100} ROWS ONLY$0"));
        QCOMPARE(SqlSnippets::find(defaults, QStringLiteral("lim"), SqlDialect::PostgreSql)->body, QStringLiteral("LIMIT ${1:100}$0"));
        QCOMPARE(SqlSnippets::find(defaults, QStringLiteral("sess"), SqlDialect::MySql)->dialect, QStringLiteral("mysql"));
        QVERIFY(!SqlSnippets::find(defaults, QStringLiteral("ts"), SqlDialect::PostgreSql));
        QVERIFY(!SqlSnippets::find(defaults, QStringLiteral("nope"), SqlDialect::Oracle));

        const QList<SqlSnippet> oracle = SqlSnippets::available(defaults, SqlDialect::Oracle);
        QStringList triggers;
        for (const SqlSnippet &s : oracle)
            triggers << s.trigger;
        QCOMPARE(triggers.count(QStringLiteral("lim")), 1);
        QVERIFY(triggers.contains(QStringLiteral("ts")));
        QVERIFY(std::is_sorted(triggers.begin(), triggers.end()));
        for (const SqlSnippet &s : oracle)
            QVERIFY(s.dialect.isEmpty() || s.dialect == QLatin1String("oracle"));
    }

    void problems()
    {
        QList<SqlSnippet> list{{QStringLiteral("a"), {}, QStringLiteral("SELECT 1"), {}}};
        QVERIFY(SqlSnippets::problem(list).isEmpty());
        list.append({QString(), {}, QStringLiteral("SELECT 2"), {}});
        QVERIFY(SqlSnippets::problem(list).contains(QStringLiteral("abbreviation")));
        list.last().trigger = QStringLiteral("2x");
        QVERIFY(SqlSnippets::problem(list).contains(QStringLiteral("2x")));
        list.last().trigger = QStringLiteral("A"); // 대소문자만 다른 같은 줄임말
        QVERIFY(SqlSnippets::problem(list).contains(QStringLiteral("twice")));
        list.last().dialect = QStringLiteral("oracle"); // 다른 DB용은 괜찮다 (그 DB에서는 이것이 먼저)
        QVERIFY(SqlSnippets::problem(list).isEmpty());
        list.last().body = QStringLiteral("  \n");
        QVERIFY(SqlSnippets::problem(list).contains(QStringLiteral("no SQL")));
    }

    void loadSaveAndRestore()
    {
        // 파일이 없거나 깨졌으면 기본 스니펫
        QCOMPARE(SqlSnippets::load(m_path), SqlSnippets::defaults());
        {
            QFile file(m_path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{ not json");
        }
        QCOMPARE(SqlSnippets::load(m_path), SqlSnippets::defaults());

        QList<SqlSnippet> mine = SqlSnippets::defaults();
        mine.removeIf([](const SqlSnippet &s) { return s.trigger == QLatin1String("cnt"); });
        mine.first().body = QStringLiteral("SELECT 'changed' FROM dual");
        mine.append({QStringLiteral("emps"), QStringLiteral("직원 목록"), QStringLiteral("SELECT *\nFROM emp\nWHERE dept_id = ${1:10}"),
                     QStringLiteral("oracle")});
        QVERIFY(SqlSnippets::setLibrary(mine));
        QCOMPARE(SqlSnippets::library(), mine);
        SqlSnippets::setLibraryPath(m_path); // 다시 읽어도 같다 (한글 포함)
        QCOMPARE(SqlSnippets::library(), mine);

        // 기본 스니펫 되돌리기: 고친 것은 처음대로, 지운 것은 다시, 사용자가 만든 것은 그대로
        const QList<SqlSnippet> restored = SqlSnippets::restoreDefaults(mine);
        QCOMPARE(restored.first(), SqlSnippets::defaults().first());
        QVERIFY(SqlSnippets::find(restored, QStringLiteral("cnt"), SqlDialect::Oracle));
        QCOMPARE(SqlSnippets::find(restored, QStringLiteral("emps"), SqlDialect::Oracle)->description, QStringLiteral("직원 목록"));
        QCOMPARE(restored.size(), SqlSnippets::defaults().size() + 1);
    }

    void tabExpandsAndMovesThroughFields()
    {
        SqlEditor editor;
        editor.setDialect(SqlDialect::Oracle);
        typeAndTab(editor, QStringLiteral("sel"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT *\nFROM table"));
        QVERIFY(editor.isSnippetActive());
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("table")); // 자리 1부터

        QTest::keyClicks(&editor, QStringLiteral("emp"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT *\nFROM emp"));
        editor.completer()->hide(); // 자동완성 목록이 열려 있으면 Tab은 목록이 받는다
        QTest::keyClick(&editor, Qt::Key_Tab);
        QVERIFY(editor.isSnippetActive());
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("*"));
        QTest::keyClick(&editor, Qt::Key_Backtab); // 앞 자리로
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("emp"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QTest::keyClicks(&editor, QStringLiteral("ename"));
        editor.completer()->hide();
        QTest::keyClick(&editor, Qt::Key_Tab); // 마지막 자리 다음: $0(끝)으로 가고 끝난다
        QVERIFY(!editor.isSnippetActive());
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT ename\nFROM emp"));
        QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().size()));

        // Esc로 끝내면 그 자리에 그대로
        SqlEditor escaped;
        typeAndTab(escaped, QStringLiteral("del"));
        escaped.completer()->hide();
        QTest::keyClick(&escaped, Qt::Key_Escape);
        QVERIFY(!escaped.isSnippetActive());
        QCOMPARE(escaped.textCursor().selectedText(), QStringLiteral("table"));

        // 펼친 것은 실행 취소 한 번에 줄임말로 돌아간다. 들여쓴 줄에서는 둘째 줄도 들여쓴다
        SqlEditor indented;
        indented.setPlainText(QStringLiteral("BEGIN\n    "));
        QTextCursor end = indented.textCursor();
        end.movePosition(QTextCursor::End);
        indented.setTextCursor(end);
        typeAndTab(indented, QStringLiteral("cnt"));
        QCOMPARE(indented.toPlainText(), QStringLiteral("BEGIN\n    SELECT COUNT(*)\n    FROM table"));
        indented.undo();
        QCOMPARE(indented.toPlainText(), QStringLiteral("BEGIN\n    cnt"));
        QVERIFY(!indented.isSnippetActive());
    }

    void sameNumberFollowsAndLeavingEnds()
    {
        SqlEditor editor;
        editor.setDialect(SqlDialect::PostgreSql);
        typeAndTab(editor, QStringLiteral("grp"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT column, COUNT(*)\nFROM table\nGROUP BY column\nORDER BY 2 DESC"));
        QTest::keyClicks(&editor, QStringLiteral("t1"));
        editor.completer()->hide();
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.currentSnippetField(), 1);
        QTest::keyClicks(&editor, QStringLiteral("dept_id"));
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT dept_id, COUNT(*)\nFROM t1\nGROUP BY dept_id\nORDER BY 2 DESC"));
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT"); // 채울 자리 칠한 모습
        if (!shot.isEmpty()) {
            editor.completer()->hide();
            editor.setAttribute(Qt::WA_DontShowOnScreen);
            editor.resize(560, 160);
            editor.show();
            QVERIFY(editor.grab().save(shot + QStringLiteral("-fields.png")));
        }
        // 한 글자씩 지워도 따라간다
        editor.completer()->hide();
        QTest::keyClick(&editor, Qt::Key_Backspace);
        QTest::keyClick(&editor, Qt::Key_Backspace);
        QTest::keyClick(&editor, Qt::Key_Backspace);
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT dept, COUNT(*)\nFROM t1\nGROUP BY dept\nORDER BY 2 DESC"));

        // 자리 밖으로 커서를 옮기면 끝난다
        QTextCursor outside = editor.textCursor();
        outside.movePosition(QTextCursor::End);
        editor.setTextCursor(outside);
        QVERIFY(!editor.isSnippetActive());
        QTest::keyClicks(&editor, QStringLiteral(" x"));
        QVERIFY(editor.toPlainText().endsWith(QStringLiteral("DESC x")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("GROUP BY dept\n")));
    }

    void notInsideNamesStringsOrComments()
    {
        // Tab은 보통처럼 들여쓴다 (펼치지 않음)
        const QStringList texts = {QStringLiteral("SELECT 'sel"), QStringLiteral("-- sel"), QStringLiteral("SELECT e.sel"),
                                   QStringLiteral("SELECT v$sel"), QStringLiteral("SELECT nosel")};
        for (const QString &text : texts) {
            SqlEditor editor;
            editor.setPlainText(text);
            QTextCursor end = editor.textCursor();
            end.movePosition(QTextCursor::End);
            editor.setTextCursor(end);
            editor.completer()->hide();
            QTest::keyClick(&editor, Qt::Key_Tab);
            QVERIFY2(editor.toPlainText().startsWith(text) && !editor.isSnippetActive(), qPrintable(editor.toPlainText()));
        }
        // 이 DB에 없는 스니펫(PostgreSQL의 ts)과 꺼 둔 에디터
        SqlEditor pg;
        pg.setDialect(SqlDialect::PostgreSql);
        typeAndTab(pg, QStringLiteral("ts"));
        QVERIFY(!pg.toPlainText().contains(QStringLiteral("tablespace")));
        SqlEditor off;
        off.setSnippetsEnabled(false);
        typeAndTab(off, QStringLiteral("sel"));
        QVERIFY(off.toPlainText().startsWith(QStringLiteral("sel")));
    }

    void dialectAndMyOwnSnippets()
    {
        SqlEditor oracle;
        oracle.setDialect(SqlDialect::Oracle);
        typeAndTab(oracle, QStringLiteral("lim"));
        QCOMPARE(oracle.toPlainText(), QStringLiteral("FETCH FIRST 100 ROWS ONLY"));
        QCOMPARE(oracle.textCursor().selectedText(), QStringLiteral("100"));

        // 자리가 없는 스니펫: 펼친 뒤 커서는 끝
        SqlEditor mysql;
        mysql.setDialect(SqlDialect::MySql);
        typeAndTab(mysql, QStringLiteral("sess"));
        QVERIFY(mysql.toPlainText().startsWith(QStringLiteral("SELECT id, user, host")));
        QVERIFY(!mysql.isSnippetActive());
        QCOMPARE(mysql.textCursor().position(), int(mysql.toPlainText().size()));

        QList<SqlSnippet> mine = SqlSnippets::library();
        mine.append({QStringLiteral("Emps"), QStringLiteral("직원"), QStringLiteral("SELECT * FROM emp WHERE name = '${1:홍길동}'"), {}});
        QVERIFY(SqlSnippets::setLibrary(mine));
        SqlEditor editor;
        typeAndTab(editor, QStringLiteral("emps")); // 대소문자 무시
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT * FROM emp WHERE name = '홍길동'"));
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("홍길동"));
    }

    void completionLists()
    {
        SqlEditor editor;
        editor.setDialect(SqlDialect::Oracle);
        editor.setAttribute(Qt::WA_DontShowOnScreen);
        editor.show();
        // 입력하는 동안: 줄임말이 입력한 글자로 시작하면 키워드와 함께
        QTest::keyClicks(&editor, QStringLiteral("se"));
        QStringList items = editor.completer()->suggestions();
        QVERIFY2(items.contains(QStringLiteral("SELECT")) && items.contains(QStringLiteral("sel")) && items.contains(QStringLiteral("sess")),
                 qPrintable(items.join(u',')));
        QVERIFY(items.indexOf(QStringLiteral("SELECT")) < items.indexOf(QStringLiteral("sel"))); // Enter는 키워드
        // 목록에서 스니펫을 고르면 펼친다
        QVERIFY(editor.completer()->isPopupVisible());
        {
            QAbstractItemView *popup = editor.completer()->popup();
            for (int row = 0; row < popup->model()->rowCount(); ++row) {
                if (popup->model()->index(row, 0).data().toString() == QLatin1String("selw"))
                    popup->setCurrentIndex(popup->model()->index(row, 0));
            }
            QTest::keyClick(popup, Qt::Key_Return);
            QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT *\nFROM table\nWHERE condition"));
            QVERIFY(editor.isSnippetActive());
        }

        // Ctrl+J: 스니펫만, 커서 앞 글자로 줄임말이나 설명을 찾는다
        SqlEditor list;
        list.setDialect(SqlDialect::Oracle);
        list.setAttribute(Qt::WA_DontShowOnScreen);
        list.show();
        list.showSnippetList();
        items = list.completer()->suggestions();
        QVERIFY(items.contains(QStringLiteral("cnt")) && items.contains(QStringLiteral("ts")));
        QVERIFY(!items.contains(QStringLiteral("SELECT")));
        QVERIFY(list.completer()->isShowingSnippets());
        QTest::keyClicks(&list, QStringLiteral("table"));
        items = list.completer()->suggestions();
        QVERIFY2(items.contains(QStringLiteral("ts")) && items.contains(QStringLiteral("size")) && !items.contains(QStringLiteral("sel")),
                 qPrintable(items.join(u',')));
    }

    void dialogMakesAndSavesSnippets()
    {
        SnippetDialog dialog(SqlDialect::PostgreSql, QStringLiteral("SELECT now()"));
        const int count = int(SqlSnippets::defaults().size());
        QCOMPARE(dialog.snippets().size(), count + 1);
        QCOMPARE(dialog.currentIndex(), count);
        QCOMPARE(dialog.bodyEdit()->toPlainText(), QStringLiteral("SELECT now()"));
        QCOMPARE(dialog.dialectBox()->currentData().toString(), QStringLiteral("postgresql"));
        QVERIFY(dialog.problem().contains(QStringLiteral("abbreviation")));
        QVERIFY(!dialog.okButton()->isEnabled());

        QTest::keyClicks(dialog.triggerEdit(), QStringLiteral("sel"));
        QVERIFY(dialog.problem().isEmpty()); // PostgreSQL용 sel은 모든 DB용 sel보다 먼저 (겹치지 않음)
        dialog.triggerEdit()->clear();
        QTest::keyClicks(dialog.triggerEdit(), QStringLiteral("now 1")); // 띄어쓰기는 받지 않는다
        QCOMPARE(dialog.triggerEdit()->text(), QStringLiteral("now1"));
        dialog.descriptionEdit()->setText(QStringLiteral("지금 시각")); // keyClicks는 영문만
        emit dialog.descriptionEdit()->textEdited(dialog.descriptionEdit()->text());
        QVERIFY(dialog.okButton()->isEnabled());
        QVERIFY(dialog.list()->item(count)->text().startsWith(QStringLiteral("now1  —  지금 시각")));

        // 같은 DB에 같은 줄임말
        dialog.addSnippet(QStringLiteral("SELECT 2"));
        QTest::keyClicks(dialog.triggerEdit(), QStringLiteral("NOW1"));
        QVERIFY(dialog.problem().contains(QStringLiteral("twice")));
        dialog.removeCurrent();
        QVERIFY(dialog.problem().isEmpty());

        // 기본 스니펫을 지웠다가 되돌리기
        dialog.selectSnippet(0);
        const QString first = dialog.snippets().first().trigger;
        dialog.removeCurrent();
        QCOMPARE(dialog.snippets().size(), count);
        dialog.restoreDefaults();
        QCOMPARE(dialog.snippets().size(), count + 1);
        QVERIFY(SqlSnippets::find(dialog.snippets(), first, SqlDialect::PostgreSql));

        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            const QList<SqlSnippet> list = dialog.snippets(); // 값으로 돌려주므로 한 번 받아 둔다
            dialog.selectSnippet(int(SqlSnippets::find(list, QStringLiteral("grp"), SqlDialect::PostgreSql) - list.constData()));
            dialog.setAttribute(Qt::WA_DontShowOnScreen);
            dialog.show();
            QVERIFY(dialog.grab().save(shot + QStringLiteral("-dialog.png")));
        }
        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        SqlSnippets::setLibraryPath(m_path);
        const SqlSnippet *saved = SqlSnippets::find(SqlSnippets::library(), QStringLiteral("now1"), SqlDialect::PostgreSql);
        QVERIFY(saved);
        QCOMPARE(saved->description, QStringLiteral("지금 시각"));
        QVERIFY(!SqlSnippets::find(SqlSnippets::library(), QStringLiteral("now1"), SqlDialect::Oracle));

        // 취소하면 바꾸지 않는다
        SnippetDialog cancel(SqlDialect::Oracle);
        cancel.removeCurrent();
        cancel.reject();
        QCOMPARE(SqlSnippets::library().size(), count + 1);
    }
};

QTEST_MAIN(SqlSnippetTest)
#include "SqlSnippetTest.moc"
