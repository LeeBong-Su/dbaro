#include "ai/AiNoteStore.h"
#include "ai/AiSettings.h"
#include "cli/McpServer.h"
#include "core/ConnectionStore.h"
#include "ui/AiBridge.h"
#include "ui/AiDbTools.h"
#include "ui/AiPanel.h"
#include "ui/AppController.h"
#include "ui/ChartPanel.h"
#include "ui/ClaudeCodeDialog.h"
#include "ui/MainWindow.h"
#include "ui/QueryTab.h"
#include "ui/ResultPanel.h"
#include "ui/SqlEditor.h"

#include <QCborArray>
#include <QCborMap>
#include <QCheckBox>
#include <QDockWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QPushButton>
#include <QToolButton>
#include <QtTest>

// Claude Code(MCP 서버)가 실행 중인 DBaro의 창을 읽고, 사용자에게 묻고, 차트를 띄우는 길 (AiBridge).
// 진짜 창(접속은 하지 않는다)과 진짜 로컬 소켓으로
class AiBridgeTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    std::unique_ptr<McpServer> m_server;
    QList<QByteArray> m_lines;
    int m_id = 0;

    void send(const QString &method, const QJsonObject &params)
    {
        m_lines.clear();
        m_server->handleLine(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", ++m_id}, {"method", method}, {"params", params}}).toJson(QJsonDocument::Compact));
    }

    QString answer(bool *isError)
    {
        if (!QTest::qWaitFor([this] { return !m_lines.isEmpty(); }, 30000)) {
            *isError = true;
            return QStringLiteral("(no answer)");
        }
        const QJsonObject result = QJsonDocument::fromJson(m_lines.first()).object().value("result").toObject();
        *isError = result.value("isError").toBool();
        return result.value("content").toArray().first().toObject().value("text").toString();
    }

    QString tool(const QString &name, const QJsonObject &arguments, bool *isError)
    {
        send(QStringLiteral("tools/call"), QJsonObject{{"name", name}, {"arguments", arguments}});
        return answer(isError);
    }

    static QMessageBox *question()
    {
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            auto *box = qobject_cast<QMessageBox *>(widget);
            if (box && box->objectName() == u"aiBridgeQuestion" && box->isVisible())
                return box;
        }
        return nullptr;
    }

    // 도구를 부르고, DBaro가 묻는 창에 답한다. asked에 물은 글
    QString toolAnswering(const QString &name, const QJsonObject &arguments, QMessageBox::StandardButton button, bool *isError, QString *asked = nullptr)
    {
        send(QStringLiteral("tools/call"), QJsonObject{{"name", name}, {"arguments", arguments}});
        if (!QTest::qWaitFor([] { return question() != nullptr; }, 5000)) {
            const QString text = answer(isError);
            return QStringLiteral("(not asked) ") + text;
        }
        QMessageBox *box = question();
        if (asked)
            *asked = box->text() + u'\n' + box->informativeText();
        if (!qobject_cast<QPushButton *>(box->button(QMessageBox::No))->isDefault() || box->textFormat() != Qt::PlainText)
            return QStringLiteral("(unsafe question)");
        box->button(button)->click();
        return answer(isError);
    }

    static void fill(QueryTab *tab, const QString &sql, int rows)
    {
        tab->editor()->setPlainText(sql);
        ResultPanel *panel = tab->resultPanel();
        const QCborArray columns{QCborMap{{QStringLiteral("name"), QStringLiteral("DNAME")}, {QStringLiteral("typeName"), QStringLiteral("VARCHAR2")}, {QStringLiteral("numeric"), false}},
                                 QCborMap{{QStringLiteral("name"), QStringLiteral("SAL")}, {QStringLiteral("typeName"), QStringLiteral("NUMBER")}, {QStringLiteral("numeric"), true}}};
        panel->startResult(columns);
        panel->setResultSql(sql);
        QCborArray data;
        for (int i = 0; i < rows; ++i)
            data.append(QCborArray{QStringLiteral("D%1").arg(i), 1000 + i});
        panel->appendRows(data, false);
        panel->showResult();
    }

    std::unique_ptr<AppController> makeApp()
    {
        auto app = std::make_unique<AppController>();
        app->setAutoConnect(false);
        app->setBeforeShow([](QWidget *window) { window->setAttribute(Qt::WA_DontShowOnScreen); });
        return app;
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroBridgeTest"));
        QVERIFY(m_dir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_dir.path());
        AiNoteStore::setDefaultPath(m_dir.filePath("ai-notes.json"));
        // 사용자의 DBaro에 붙지 않는다
        AiBridge::setServerName(QStringLiteral("dbaro-bridge-test-%1").arg(QCoreApplication::applicationPid()));
        qputenv("DBARO_PASSWORD", "unused");

        ConnectionProfile dev;
        dev.id = QStringLiteral("dev-1");
        dev.name = QStringLiteral("Dev DB");
        dev.type = DbType::PostgreSQL;
        dev.host = QStringLiteral("localhost");
        dev.port = 1;
        dev.database = QStringLiteral("app");
        dev.user = QStringLiteral("u");
        ConnectionProfile prod = dev;
        prod.id = QStringLiteral("prod-1");
        prod.name = QStringLiteral("Prod DB");
        prod.type = DbType::Oracle;
        prod.environment = Environment::Production;
        ConnectionStore seed;
        seed.setProfiles({dev, prod});
        QVERIFY(seed.save());

        m_server = std::make_unique<McpServer>();
        m_server->setWriter([this](const QByteArray &line) { m_lines.append(line); });
        QString error;
        QVERIFY2(m_server->setUp({}, &error), qPrintable(error));
    }

    void cleanupTestCase()
    {
        m_server.reset();
        AiNoteStore::setDefaultPath({});
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
    }

    void dbaroNotRunning()
    {
        bool isError = false;
        QVERIFY(tool(QStringLiteral("read_editor"), {}, &isError).contains("DBaro is not running") && isError);
        QVERIFY(tool(QStringLiteral("save_note"), QJsonObject{{"connection", "Dev DB"}, {"note", "x"}}, &isError).contains("not running") && isError);
        const QString text = tool(QStringLiteral("run_query"), QJsonObject{{"connection", "Prod DB"}, {"sql", "SELECT 1 FROM dual"}}, &isError);
        QVERIFY2(isError && text.contains("production") && text.contains("not running"), qPrintable(text));
    }

    void readsWindow()
    {
        const auto app = makeApp();
        AiBridge::Host host(app.get());
        QVERIFY(host.listen());
        bool isError = false;
        QString text = tool(QStringLiteral("read_editor"), {}, &isError);
        QVERIFY2(isError && text.contains("none of your connections is open"), qPrintable(text));

        MainWindow *window = app->openConnection(QStringLiteral("dev-1"));
        auto *tab = window->findChild<QueryTab *>();
        QVERIFY(tab);
        fill(tab, QStringLiteral("SELECT dname, sal\nFROM v_sal"), 40);
        text = tool(QStringLiteral("read_editor"), {}, &isError);
        QVERIFY2(!isError && text.contains("connection \"Dev DB\" (PostgreSQL)") && text.contains("```sql\nSELECT dname, sal\nFROM v_sal\n```"), qPrintable(text));
        QVERIFY(text.contains("2 line(s)") && text.contains("read_result reads it"));
        // 고른 글만, all이면 모두
        QTextCursor cursor = tab->editor()->textCursor();
        cursor.setPosition(0);
        cursor.setPosition(12, QTextCursor::KeepAnchor);
        tab->editor()->setTextCursor(cursor);
        text = tool(QStringLiteral("read_editor"), {}, &isError);
        QVERIFY2(text.contains("```sql\nSELECT dname\n```") && text.contains("selected this part"), qPrintable(text));
        QVERIFY(tool(QStringLiteral("read_editor"), QJsonObject{{"all", true}}, &isError).contains("FROM v_sal"));
        // 열려 있지 않은 연결
        text = tool(QStringLiteral("read_editor"), QJsonObject{{"connection", "Prod DB"}}, &isError);
        QVERIFY2(isError && text.contains("no window open for this connection"), qPrintable(text));

        // 결과: 읽기 전에는 그리지 않는다
        text = tool(QStringLiteral("show_chart"), QJsonObject{{"type", "bar"}, {"x", "DNAME"}, {"y", QJsonArray{"SAL"}}}, &isError);
        QVERIFY(isError && text.contains("read_result first"));
        text = tool(QStringLiteral("read_result"), {}, &isError);
        QVERIFY2(!isError && text.contains("40 row(s), 2 column(s)") && text.contains("max 1039") && text.contains("\n30 | D29 | 1029\n"), qPrintable(text));
        QVERIFY(!text.contains("| D30 |"));

        // 탭을 바꿔도 읽은 결과의 다른 행과 차트는 그 결과로
        QueryTab *second = window->openSqlTab(QStringLiteral("SELECT 2"), QStringLiteral("Second"));
        fill(second, QStringLiteral("SELECT dname, sal FROM other"), 2);
        auto *tabs = window->findChild<QTabWidget *>();
        QCOMPARE(tabs->currentWidget(), second);
        text = tool(QStringLiteral("read_result"), QJsonObject{{"from_row", 39}}, &isError);
        QVERIFY2(!isError && text.contains("Rows 39-40 of 40") && text.contains("40 | D39 | 1039"), qPrintable(text));
        text = tool(QStringLiteral("show_chart"), QJsonObject{{"type", "horizontal_bar"}, {"x", "dname"}, {"y", QJsonArray{"SAL"}}}, &isError);
        QVERIFY2(!isError && text.contains("now sees this chart"), qPrintable(text));
        QCOMPARE(tabs->currentWidget(), tab);
        QVERIFY(tab->resultPanel()->isChartVisible());
        QCOMPARE(tab->resultPanel()->chartPanel()->spec(), (ResultChart::Spec{ResultChart::Type::HorizontalBar, 0, {1}, false}));
        // 다시 실행해 결과가 바뀌면 전에 읽은 것은 없다
        fill(tab, QStringLiteral("SELECT dname, sal FROM v_new"), 3);
        text = tool(QStringLiteral("read_result"), QJsonObject{{"from_row", 2}}, &isError);
        QVERIFY2(isError && text.contains("is gone"), qPrintable(text));
        text = tool(QStringLiteral("read_result"), {}, &isError);
        QVERIFY(!isError && text.contains("3 row(s)") && text.contains("v_new"));
        QVERIFY(!question()); // 개발 연결은 묻지 않는다
    }

    void asksInDbaro()
    {
        const auto app = makeApp();
        AiBridge::Host host(app.get());
        QVERIFY(host.listen());
        app->openConnection(QStringLiteral("dev-1"));
        MainWindow *window = app->openConnection(QStringLiteral("prod-1"));
        fill(window->findChild<QueryTab *>(), QStringLiteral("SELECT dname, sal FROM v_sal"), 5);

        // 운영 연결의 결과: 묻고, 허락한 결과는 다시 묻지 않는다. connection을 주지 않으면 마지막에 쓴 창
        bool isError = false;
        QString asked;
        QString text = toolAnswering(QStringLiteral("read_result"), {}, QMessageBox::No, &isError, &asked);
        QVERIFY2(isError && text.contains("did not allow") && !text.contains("1004"), qPrintable(text));
        QVERIFY2(asked.contains("Prod DB (PRODUCTION)") && asked.contains("FROM v_sal"), qPrintable(asked));
        text = toolAnswering(QStringLiteral("read_result"), {}, QMessageBox::Yes, &isError);
        QVERIFY2(!isError && text.contains("max 1004"), qPrintable(text));
        text = tool(QStringLiteral("read_result"), QJsonObject{{"from_row", 5}}, &isError);
        QVERIFY2(!isError && text.contains("5 | D4 | 1004"), qPrintable(text));

        // 메모는 사용자가 저장한다
        const QJsonObject note{{"connection", "Prod DB"}, {"note", "SAL is in USD"}};
        text = toolAnswering(QStringLiteral("save_note"), note, QMessageBox::No, &isError, &asked);
        QVERIFY(text.contains("did not save") && AiNoteStore().load(QStringLiteral("prod-1")).isEmpty());
        QVERIFY(asked.contains("Prod DB") && asked.contains("SAL is in USD"));
        text = toolAnswering(QStringLiteral("save_note"), note, QMessageBox::Yes, &isError);
        QVERIFY2(!isError && text.contains("saved the note"), qPrintable(text));
        QCOMPARE(AiNoteStore().load(QStringLiteral("prod-1")).connection, QStringList{"SAL is in USD"});
        QVERIFY(tool(QStringLiteral("save_note"), note, &isError).contains("already saved"));

        // 운영 연결의 조회: 고칠 수 있는 SQL은 묻기 전에 거절, 나머지는 SQL을 보이고 묻는다
        text = tool(QStringLiteral("run_query"), QJsonObject{{"connection", "Prod DB"}, {"sql", "DELETE FROM emp"}}, &isError);
        QVERIFY(isError && text.contains("open_in_dbaro") && !question());
        const QJsonObject query{{"connection", "Prod DB"}, {"sql", "SELECT '<b>x</b>' FROM dual"}};
        text = toolAnswering(QStringLiteral("run_query"), query, QMessageBox::No, &isError, &asked);
        QVERIFY2(isError && text.contains("declined"), qPrintable(text));
        QVERIFY2(asked.contains("SELECT '<b>x</b>' FROM dual") && asked.contains("PRODUCTION"), qPrintable(asked));

        // 기다리다 취소하면 묻던 창이 닫히고, 다음 호출은 된다
        send(QStringLiteral("tools/call"), QJsonObject{{"name", "run_query"}, {"arguments", query}});
        QTRY_VERIFY(question());
        QPointer<QMessageBox> box = question();
        m_server->handleLine(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"},
                                                       {"params", QJsonObject{{"requestId", m_id}}}}).toJson(QJsonDocument::Compact));
        QVERIFY(answer(&isError).contains("Cancelled"));
        QTRY_VERIFY(!box);
        QVERIFY(tool(QStringLiteral("read_editor"), {}, &isError).contains("Prod DB"));
    }

    // -c로 연결을 정한 서버는 다른 연결의 창을 보지 못한다
    void onlyItsConnections()
    {
        const auto app = makeApp();
        AiBridge::Host host(app.get());
        QVERIFY(host.listen());
        app->openConnection(QStringLiteral("dev-1"));
        MainWindow *window = app->openConnection(QStringLiteral("prod-1"));
        fill(window->findChild<QueryTab *>(), QStringLiteral("SELECT secret FROM t"), 2);
        McpServer::Options options;
        options.connections = QStringList{"Dev DB"};
        options.sendRows = false;
        std::unique_ptr<McpServer> all = std::move(m_server);
        m_server = std::make_unique<McpServer>();
        m_server->setWriter([this](const QByteArray &line) { m_lines.append(line); });
        QString error;
        const bool ok = m_server->setUp(options, &error);
        bool isError = false;
        const QString editor = tool(QStringLiteral("read_editor"), {}, &isError);
        const QString other = tool(QStringLiteral("read_editor"), QJsonObject{{"connection", "Prod DB"}}, &isError);
        // 값을 보내지 않는 서버
        fill(app->windowFor(QStringLiteral("dev-1"))->findChild<QueryTab *>(), QStringLiteral("SELECT dname, sal FROM v"), 4);
        const QString rows = tool(QStringLiteral("read_result"), {}, &isError);
        m_server = std::move(all);
        QVERIFY2(ok, qPrintable(error));
        QVERIFY2(editor.contains("Dev DB") && !editor.contains("secret"), qPrintable(editor));
        QVERIFY2(other.contains("No connection named"), qPrintable(other));
        QVERIFY2(rows.contains("4 row(s)") && !rows.contains("1003") && rows.contains("does not send result values"), qPrintable(rows));
    }

    // 결과 창의 Ask AI 단추가 AI 도우미로 이어진다
    // DBaro의 AI 설정에서 결과 보내기를 끄면 --no-rows 없이 등록한 Claude Code도 값을 받지 않는다. 다시 켜면 바로 받는다
    void settingTurnsRowsOff()
    {
        const auto app = makeApp();
        AiBridge::Host host(app.get());
        QVERIFY(host.listen());
        MainWindow *window = app->openConnection(QStringLiteral("dev-1"));
        fill(window->findChild<QueryTab *>(), QStringLiteral("SELECT dname, sal FROM v"), 4);
        bool isError = false;
        QVERIFY(tool(QStringLiteral("read_result"), {}, &isError).contains("max 1003"));
        const auto rowsOffShown = [] {
            ClaudeCodeDialog dialog;
            const bool shown = !dialog.findChild<QLabel *>(QStringLiteral("claudeCodeRowsOff"))->isHidden();
            // 설정이 꺼져 있다고 등록 명령에 --no-rows가 들어가지는 않는다
            return shown && !ClaudeCodeDialog::savedServerArguments().contains(QStringLiteral("--no-rows"));
        };
        QVERIFY(!rowsOffShown());

        AiSettings settings = AiSettings::load();
        settings.sendRows = false;
        settings.save();
        const QString off = tool(QStringLiteral("read_result"), {}, &isError);
        const QString more = tool(QStringLiteral("read_result"), QJsonObject{{"from_row", 4}}, &isError);
        const AiDbTools::Context::QueryPolicy policy = AiDbTools::claudeCodePolicy(50, true); // run_query와 진단 도구
        const bool shown = rowsOffShown();
        settings.sendRows = true;
        settings.save();
        QVERIFY2(off.contains("4 row(s)") && off.contains("does not send result values") && !off.contains("1003") && !off.contains("D3"), qPrintable(off));
        QVERIFY2(!more.contains("1003") && !more.contains("D3"), qPrintable(more));
        QVERIFY(!policy.sendRows && policy.maxRows == 50 && policy.maskPersonal);
        QVERIFY(shown);
        QVERIFY(AiDbTools::claudeCodePolicy(50, true).sendRows && !AiDbTools::claudeCodePolicy(50, false).sendRows);
        QVERIFY(tool(QStringLiteral("read_result"), {}, &isError).contains("max 1003"));
    }

    void askAiFromResult()
    {
        const auto app = makeApp();
        MainWindow *window = app->openConnection(QStringLiteral("dev-1"));
        auto *tab = window->findChild<QueryTab *>();
        fill(tab, QStringLiteral("SELECT dname, sal FROM v_sal"), 5);
        QVERIFY(tab->resultPanel()->askAiButton()->isVisibleTo(tab->resultPanel()));
        auto *dock = window->findChild<QDockWidget *>(QStringLiteral("aiDock"));
        QVERIFY(!dock->isVisibleTo(window));
        emit tab->resultPanel()->askAiRequested(QStringLiteral("ask"));
        QVERIFY(dock->isVisibleTo(window));
        auto *check = window->aiPanel()->findChild<QCheckBox *>(QStringLiteral("aiIncludeResult"));
        QVERIFY(check->isVisibleTo(window->aiPanel()) && check->isChecked());
        const AiResult result = window->aiResult(0);
        QCOMPARE(result.id, tab->resultPanel()->resultId());
        QCOMPARE(result.table.rows.size(), 5);
        QCOMPARE(result.types, (QStringList{"VARCHAR2", "NUMBER"}));
        QCOMPARE(window->aiResult(result.id + 1000).id, quint64(0));
    }
};

QTEST_MAIN(AiBridgeTest)
#include "AiBridgeTest.moc"
