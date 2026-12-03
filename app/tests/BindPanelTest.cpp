// 쿼리 탭 오른쪽의 바인드 변수 패널: 값 채우기, Execute·Cancel·Esc, 기다리는 동안 SQL을 고치면 실행하지 않기
#include "ui/BindPanel.h"

#include <QAction>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QTest>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

using Type = SqlBinds::Value::Type;

class BindPanelTest : public QObject
{
    Q_OBJECT

private:
    struct Outcome
    {
        int executed = 0;
        int cancelled = 0;
        QList<SqlBinds::Value> values;
    };

    static BindVariable named(const QString &name)
    {
        BindVariable variable;
        variable.name = name;
        return variable;
    }

    static BindPanel::Request request(const QList<BindVariable> &variables, const QHash<QString, SqlBinds::Value> &known,
                                      Outcome *outcome, QTextDocument *document = nullptr)
    {
        BindPanel::Request r;
        r.variables = variables;
        r.known = known;
        r.actionText = QStringLiteral("Execute");
        r.document = document;
        r.onExecute = [outcome](const QList<SqlBinds::Value> &values) {
            ++outcome->executed;
            outcome->values = values;
        };
        r.onCancel = [outcome] { ++outcome->cancelled; };
        return r;
    }

    static QLineEdit *field(BindPanel &panel, int index)
    {
        return panel.findChild<QLineEdit *>(QStringLiteral("bindValue%1").arg(index));
    }
    static QComboBox *type(BindPanel &panel, int index)
    {
        return panel.findChild<QComboBox *>(QStringLiteral("bindType%1").arg(index));
    }

private slots:
    void fillsKnownValuesAndExecutes()
    {
        BindPanel panel;
        panel.show();
        Outcome outcome;
        panel.ask(request({named(QStringLiteral("id")), named(QStringLiteral("name"))},
                          {{QStringLiteral(":ID"), {Type::Auto, QStringLiteral("5")}},
                           {QStringLiteral(":NAME"), {Type::Text, QStringLiteral("KIM")}}},
                          &outcome));
        QVERIFY(panel.isWaiting());
        QVERIFY(panel.findChild<QPushButton *>(QStringLiteral("bindExecute"))->isVisible());
        QCOMPARE(field(panel, 0)->text(), QStringLiteral("5"));
        QCOMPARE(type(panel, 1)->currentData().toInt(), int(Type::Text));

        field(panel, 0)->setText(QStringLiteral("7"));
        QTest::mouseClick(panel.findChild<QPushButton *>(QStringLiteral("bindExecute")), Qt::LeftButton);
        QCOMPARE(outcome.executed, 1);
        QCOMPARE(outcome.values.size(), 2);
        QCOMPARE(outcome.values[0].text, QStringLiteral("7"));
        QCOMPARE(outcome.values[1].text, QStringLiteral("KIM"));
        QVERIFY(!panel.isWaiting());
        QVERIFY(!panel.findChild<QPushButton *>(QStringLiteral("bindExecute"))->isVisible());
        panel.execute(); // 기다리지 않을 때는 아무 일도 하지 않는다
        QCOMPARE(outcome.executed, 1);

        // 다음에 물을 때는 이 패널에 넣었던 값이 앱이 기억한 값보다 먼저
        panel.ask(request({named(QStringLiteral("id"))}, {{QStringLiteral(":ID"), {Type::Auto, QStringLiteral("9")}}}, &outcome));
        QCOMPARE(field(panel, 0)->text(), QStringLiteral("7"));
    }

    void enterExecutesAndEscapeCancels()
    {
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *panel = new BindPanel(&window);
        layout->addWidget(panel);
        // 창의 Ctrl+Enter(실행) 단축키: 패널이 값을 기다릴 때는 패널이 받는다
        auto *run = new QAction(&window);
        run->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        window.addAction(run);
        int windowRuns = 0;
        connect(run, &QAction::triggered, &window, [&windowRuns] { ++windowRuns; });
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));

        Outcome outcome;
        panel->ask(request({named(QStringLiteral("id"))}, {}, &outcome));
        QTest::keyClicks(field(*panel, 0), QStringLiteral("42"));
        QTest::keyClick(field(*panel, 0), Qt::Key_Return);
        QCOMPARE(outcome.executed, 1);
        QCOMPARE(outcome.values[0].text, QStringLiteral("42"));

        panel->ask(request({named(QStringLiteral("id"))}, {}, &outcome));
        QTest::keyClick(field(*panel, 0), Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(outcome.executed, 2);
        QCOMPARE(windowRuns, 0);
        // 기다리지 않을 때 Ctrl+Enter는 창의 단축키로 간다
        field(*panel, 0)->setFocus();
        QTest::keyClick(field(*panel, 0), Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(windowRuns, 1);
        QCOMPARE(outcome.executed, 2);

        panel->ask(request({named(QStringLiteral("id"))}, {}, &outcome));
        QTest::keyClick(type(*panel, 0), Qt::Key_Escape);
        QCOMPARE(outcome.cancelled, 1);
        QCOMPARE(outcome.executed, 2);
        QVERIFY(!panel->isWaiting());
    }

    void editingTheSqlCancelsTheRun()
    {
        QTextDocument document(QStringLiteral("SELECT * FROM emp WHERE id = :id;"));
        BindPanel panel;
        panel.show();
        Outcome outcome;
        panel.ask(request({named(QStringLiteral("id"))}, {}, &outcome, &document));

        // 서식만 바뀌면(하이라이트 등) 그대로 기다린다
        QTextCursor cursor(&document);
        cursor.select(QTextCursor::Document);
        QTextCharFormat bold;
        bold.setFontWeight(QFont::Bold);
        cursor.mergeCharFormat(bold);
        QVERIFY(panel.isWaiting());

        QTextCursor(&document).insertText(QStringLiteral("-- changed\n"));
        QVERIFY(!panel.isWaiting());
        QCOMPARE(outcome.cancelled, 1);
        QVERIFY2(panel.statusText().contains(QStringLiteral("changed")), qPrintable(panel.statusText()));
        panel.execute();
        QCOMPARE(outcome.executed, 0);

        // 새 요청이 오면 기다리던 요청은 알리지 않고 버린다
        panel.ask(request({named(QStringLiteral("id"))}, {}, &outcome, &document));
        Outcome second;
        panel.ask(request({named(QStringLiteral("id"))}, {}, &second, &document));
        panel.execute();
        QCOMPARE(outcome.cancelled, 1);
        QCOMPARE(outcome.executed, 0);
        QCOMPARE(second.executed, 1);
    }

    void presentShowsValuesWithoutWaiting()
    {
        BindPanel panel;
        panel.show();
        BindVariable substitution;
        substitution.kind = BindVariable::Kind::Substitution;
        substitution.name = QStringLiteral("dept");
        panel.present({named(QStringLiteral("1")), named(QStringLiteral("2")), substitution},
                      {{QStringLiteral(":1"), {Type::Text, QStringLiteral("NEW")}}, {QStringLiteral(":2"), {Type::Null, {}}}},
                      QStringLiteral("Captured"));
        QVERIFY(!panel.isWaiting());
        QVERIFY(!panel.findChild<QPushButton *>(QStringLiteral("bindExecute"))->isVisible());
        QCOMPARE(panel.statusText(), QStringLiteral("Captured"));
        QCOMPARE(field(panel, 0)->text(), QStringLiteral("NEW"));
        QVERIFY(!field(panel, 1)->isEnabled()); // NULL
        QVERIFY(type(panel, 2)->isHidden());    // 치환 변수는 형식을 고르지 않는다

        // 실행할 때는 보이던 값으로 채운다
        Outcome outcome;
        panel.ask(request({named(QStringLiteral("1"))}, {}, &outcome));
        QCOMPARE(field(panel, 0)->text(), QStringLiteral("NEW"));
        QCOMPARE(type(panel, 0)->currentData().toInt(), int(Type::Text));
    }

    void runShortcutWhileTyping()
    {
        // 값을 넣던 패널에서 Ctrl+E·Alt+X·F5를 누르면 창이 같은 변수로 다시 묻는다(askOrRun).
        // 그때는 다시 기다리지 않고 넣던 값으로 바로 실행한다. 예전에는 패널만 다시 열리고 실행되지 않았다.
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *editor = new QLineEdit(&window); // 쿼리 탭 에디터 대신
        auto *panel = new BindPanel(&window);
        layout->addWidget(editor);
        layout->addWidget(panel);
        window.show();
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));

        Outcome waiting;
        panel->ask(request({named(QStringLiteral("id"))}, {}, &waiting));
        QTRY_VERIFY(field(*panel, 0)->hasFocus());
        QTest::keyClicks(field(*panel, 0), QStringLiteral("42"));

        Outcome explain;
        panel->askOrRun(request({named(QStringLiteral("id"))}, {}, &explain));
        QCOMPARE(explain.executed, 1);
        QCOMPARE(explain.values.value(0).text, QStringLiteral("42"));
        QCOMPARE(waiting.executed, 0); // 기다리던 요청은 새 요청이 대신한다
        QCOMPARE(waiting.cancelled, 0);
        QVERIFY(!panel->isWaiting());

        // 다른 변수를 물으면 값을 기다린다 (넣던 값은 채워 둔다)
        panel->ask(request({named(QStringLiteral("id"))}, {}, &waiting));
        QTRY_VERIFY(field(*panel, 0)->hasFocus());
        Outcome other;
        panel->askOrRun(request({named(QStringLiteral("id")), named(QStringLiteral("name"))}, {}, &other));
        QCOMPARE(other.executed, 0);
        QVERIFY(panel->isWaiting());
        QCOMPARE(field(*panel, 0)->text(), QStringLiteral("42"));

        // 에디터에서 누르면(포커스가 패널 밖) 같은 변수라도 다시 값을 기다린다
        editor->setFocus();
        QTRY_VERIFY(editor->hasFocus());
        Outcome fromEditor;
        panel->askOrRun(request({named(QStringLiteral("id")), named(QStringLiteral("name"))}, {}, &fromEditor));
        QCOMPARE(fromEditor.executed, 0);
        QVERIFY(panel->isWaiting());
    }

    void closingCancels()
    {
        BindPanel panel;
        panel.show();
        Outcome outcome;
        panel.ask(request({named(QStringLiteral("id"))}, {}, &outcome));
        QTest::mouseClick(panel.findChild<QWidget *>(QStringLiteral("bindPanelClose")), Qt::LeftButton);
        QCOMPARE(outcome.cancelled, 1);
        QVERIFY(panel.isHidden());
    }
};

QTEST_MAIN(BindPanelTest)
#include "BindPanelTest.moc"
