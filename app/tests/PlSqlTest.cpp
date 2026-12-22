// PL/SQL 편집·컴파일 (Oracle): 쿼리 탭에서 CREATE를 실행하면 오류 자리에 밑줄과 컴파일 오류 탭,
// 고치면 지워진다. INVALID 객체 탭(목록, 오류, 전부 컴파일, 읽기 전용·운영 연결), 탐색기의 패키지 폴더와 INVALID 표시,
// CLI의 컴파일 경고와 SHOW ERRORS. 실제 DB(DBARO_TEST_ORACLE_USER·PASSWORD가 있으면)에서 앱 사용자로 만든다.

#include "cli/CliApp.h"
#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlDialect.h"
#include "ipc/EngineClient.h"
#include "core/ConnectionStore.h"
#include "ui/AppController.h"
#include "ui/InvalidObjectsTab.h"
#include "ui/MainWindow.h"
#include "ui/MetadataService.h"
#include "ui/ObjectExplorer.h"
#include "ui/QuerySession.h"
#include "ui/QueryTab.h"
#include "ui/ResultPanel.h"
#include "ui/SqlEditor.h"
#include "ui/Theme.h"

#include <QCborArray>
#include <QAbstractProxyModel>
#include <QApplication>
#include <QFile>
#include <QInputDialog>
#include <QMessageBox>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QCborMap>
#include <QComboBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QTextBlock>
#include <QTest>
#include <QToolButton>
#include <QTreeView>

class PlSqlTest : public QObject
{
    Q_OBJECT

    EngineClient m_engine;
    ConnectionProfile m_profile;
    ConnectSpec m_spec;
    bool m_ready = false;
    QString m_schema;

    // 이 테스트가 만드는 객체 (앞뒤로 지운다)
    const QStringList m_drops{
        QStringLiteral("DROP PROCEDURE dbaro_app_plsql_p"),     QStringLiteral("DROP PROCEDURE dbaro_app_plsql_bad"),
        QStringLiteral("DROP PROCEDURE dbaro_app_plsql_dep"),   QStringLiteral("DROP PROCEDURE dbaro_app_plsql_base"),
        QStringLiteral("DROP PACKAGE dbaro_app_plsql_pkg"),     QStringLiteral("DROP PROCEDURE dbaro_app_plsql_cli"),
    };

    bool ready()
    {
        if (!m_ready)
            QTest::qSkip("DBARO_TEST_ORACLE_USER and DBARO_TEST_ORACLE_PASSWORD are not set", __FILE__, __LINE__);
        return m_ready;
    }

    // 문장들을 차례로 실행한다 (실패해도 이어서). 실패한 문장의 오류를 돌려준다
    QStringList exec(const QStringList &statements)
    {
        QuerySession session(&m_engine);
        bool connected = false;
        bool done = false;
        session.connectTo(m_spec, m_profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        if (!QTest::qWaitFor([&] { return done; }, 60000) || !connected)
            return {QStringLiteral("could not connect")};
        QStringList errors;
        done = false;
        session.executeBatch(statements, false, [&](const QCborMap &result, const EngineError &error) {
            if (error.isError())
                errors << error.message;
            for (const QCborValue &e : result.value(QStringLiteral("errors")).toArray())
                errors << e.toMap().value(QStringLiteral("message")).toString();
            done = true;
        });
        if (!QTest::qWaitFor([&] { return done; }, 60000))
            errors << QStringLiteral("timed out");
        session.disconnectFromServer();
        return errors;
    }

    static bool connectTab(QueryTab &tab, const ConnectSpec &spec, const QString &profileId)
    {
        bool connected = false;
        bool done = false;
        tab.session()->connectTo(spec, profileId, [&](bool ok) {
            connected = ok;
            done = true;
        });
        return QTest::qWaitFor([&] { return done; }, 60000) && connected;
    }

    // 에디터 글 전체를 실행하고 끝날 때까지 기다린다
    static bool runAll(QueryTab &tab, const QString &sql)
    {
        tab.editor()->setPlainText(sql);
        int finished = 0;
        const QMetaObject::Connection counting =
            QObject::connect(tab.session(), &QuerySession::statementFinished, &tab, [&finished] { ++finished; });
        const QList<SqlStatement> statements = tab.editor()->statementsToExecute(true);
        tab.session()->run(statements);
        const bool ok = QTest::qWaitFor([&] { return finished >= statements.size() && !tab.session()->isBusy(); }, 60000);
        QObject::disconnect(counting);
        return ok;
    }

    static QString submit(CliApp &cli, const QString &line)
    {
        bool done = false;
        cli.submitLine(line, [&done] { done = true; });
        if (!QTest::qWaitFor([&done] { return done; }, 30000))
            return QStringLiteral("timed out: ") + line;
        return {};
    }

    static QStandardItem *findItem(QStandardItem *parent, const QString &text)
    {
        for (int i = 0; i < parent->rowCount(); ++i) {
            if (parent->child(i)->text() == text)
                return parent->child(i);
        }
        return nullptr;
    }

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroPlSqlTest"));
        const QString user = qEnvironmentVariable("DBARO_TEST_ORACLE_USER");
        if (user.isEmpty())
            return;
        QString program, error;
        QStringList arguments;
        if (!EngineClient::locateDefault(&program, &arguments, &error))
            QSKIP(qPrintable(error));
        m_engine.setCommand(program, arguments);
        m_profile = ConnectionProfile::create(DbType::Oracle);
        m_profile.id = QStringLiteral("real");
        m_profile.name = QStringLiteral("real");
        m_profile.host = QStringLiteral("localhost");
        m_profile.port = 1521;
        m_profile.database = QStringLiteral("FREEPDB1");
        m_profile.user = user;
        m_spec = ConnectSpec::fromProfile(m_profile, qEnvironmentVariable("DBARO_TEST_ORACLE_PASSWORD"), true);
        m_schema = user.toUpper();
        m_ready = true;
        exec(m_drops);
    }

    void cleanupTestCase()
    {
        if (m_ready)
            exec(m_drops);
    }

    // 쿼리 탭: 오류 자리에 밑줄, 줄 번호 빨강, 컴파일 오류 탭, 오류를 고르면 그 자리로. 고치면 모두 지워진다
    void queryTabCompileErrors()
    {
        if (!ready())
            return;
        QueryTab tab(&m_engine);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1200, 800);
        tab.setDialect(SqlDialect::Oracle);
        tab.show();
        QVERIFY(connectTab(tab, m_spec, m_profile.id));
        QSignalSpy compiled(&tab, &QueryTab::objectCompiled);

        const QString broken = QStringLiteral("SELECT 1 FROM dual;\n"
                                              "\n"
                                              "CREATE OR REPLACE PROCEDURE dbaro_app_plsql_p AS\n"
                                              "BEGIN\n"
                                              "  dbaro_app_plsql_nope;\n"
                                              "END;\n"
                                              "/\n");
        QVERIFY(runAll(tab, broken));
        QTRY_COMPARE_WITH_TIMEOUT(compiled.count(), 1, 10000);
        QCOMPARE(compiled.at(0).at(0).toString(), m_schema);
        QCOMPARE(compiled.at(0).at(1).toString(), QStringLiteral("DBARO_APP_PLSQL_P"));
        QCOMPARE(compiled.at(0).at(2).toString(), QStringLiteral("PROCEDURE"));
        QCOMPARE(compiled.at(0).at(3).toBool(), false);

        // 밑줄은 저장된 소스의 줄이 아니라 에디터의 그 자리 (앞에 SELECT 두 줄이 있다)
        const QList<SqlEditor::InspectionMark> marks = tab.editor()->compileMarks();
        QVERIFY2(!marks.isEmpty(), "compile marks");
        bool onIdentifier = false;
        for (const SqlEditor::InspectionMark &mark : marks) {
            if (mark.cursor.selectedText().compare(QStringLiteral("dbaro_app_plsql_nope"), Qt::CaseInsensitive) == 0) {
                onIdentifier = true;
                QCOMPARE(mark.cursor.block().blockNumber(), 4);
            }
        }
        QVERIFY2(onIdentifier, qPrintable(marks.first().cursor.selectedText()));

        ResultPanel *panel = tab.resultPanel();
        QVERIFY(panel->hasCompileErrors());
        QTableWidget *view = panel->compileErrorsView();
        QVERIFY(view->rowCount() >= 1);
        int pls = -1;
        for (int row = 0; row < view->rowCount(); ++row) {
            if (view->item(row, 3)->text().contains(QStringLiteral("PLS-00201")))
                pls = row;
        }
        QVERIFY2(pls >= 0, "PLS-00201 row");
        QCOMPARE(view->item(pls, 1)->text(), QStringLiteral("3")); // 저장된 소스의 줄 (SQL*Plus와 같게)
        QVERIFY(view->item(pls, 0)->text().contains(QStringLiteral("DBARO_APP_PLSQL_P")));

        // 오류를 고르면 그 자리로
        tab.editor()->moveCursor(QTextCursor::Start);
        emit view->cellActivated(pls, 3);
        QCOMPARE(tab.editor()->textCursor().selectedText().toLower(), QStringLiteral("dbaro_app_plsql_nope"));

        // 고쳐서 다시 실행: 밑줄과 탭이 사라진다
        QString fixed = broken;
        fixed.replace(QStringLiteral("dbaro_app_plsql_nope;"), QStringLiteral("NULL;"));
        QVERIFY(runAll(tab, fixed));
        QTRY_COMPARE_WITH_TIMEOUT(compiled.count(), 2, 10000);
        QCOMPARE(compiled.at(1).at(3).toBool(), true);
        QVERIFY(tab.editor()->compileMarks().isEmpty());
        QVERIFY(!panel->hasCompileErrors());
        tab.session()->disconnectFromServer();
    }

    // 실패한 줄 끝의 Fix with AI: AI를 쓸 수 있을 때만, 누르면 실패한 문장을 고르고 오류를 넘긴다. 글을 고치면 사라진다
    void queryTabFixWithAi()
    {
        if (!ready())
            return;
        QueryTab tab(&m_engine);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1200, 800);
        tab.setDialect(SqlDialect::Oracle);
        tab.show();
        QVERIFY(connectTab(tab, m_spec, m_profile.id));
        const QString sql = QStringLiteral("SELECT 1 FROM dual;\nSELECT dbaro_no_such_col FROM dual;\n");
        QVERIFY(runAll(tab, sql));
        QVERIFY(!tab.lastError().isEmpty());
        QVERIFY(!tab.aiFixButton()->isVisible()); // AI를 쓸 수 없다

        tab.setAiFixAvailable([] { return true; });
        QSignalSpy fix(&tab, &QueryTab::aiFixRequested);
        QVERIFY(runAll(tab, sql));
        QTRY_VERIFY(tab.aiFixButton()->isVisible());
        // 오류가 난 둘째 줄 끝
        QTextCursor line(tab.editor()->document()->findBlockByNumber(1));
        line.movePosition(QTextCursor::EndOfBlock);
        const QRect rect = tab.editor()->cursorRect(line);
        QVERIFY(qAbs(tab.aiFixButton()->geometry().center().y() - rect.center().y()) <= 2);
        QVERIFY(tab.aiFixButton()->x() > rect.right());
        tab.aiFixButton()->click();
        QCOMPARE(fix.count(), 1);
        QVERIFY2(fix.first().first().toString().contains(QStringLiteral("ORA-00904")), qPrintable(fix.first().first().toString()));
        QCOMPARE(tab.editor()->textCursor().selectedText(), QStringLiteral("SELECT dbaro_no_such_col FROM dual"));
        QVERIFY(!tab.aiFixButton()->isVisible());

        QVERIFY(runAll(tab, sql));
        QTRY_VERIFY(tab.aiFixButton()->isVisible());
        tab.editor()->insertPlainText(QStringLiteral(" "));
        QVERIFY(!tab.aiFixButton()->isVisible());
        tab.session()->disconnectFromServer();
    }

    // INVALID 객체 탭: 목록과 오류, 소스 고치기, 전부 컴파일(기댄 객체가 바뀐 것은 VALID로), 읽기 전용·운영 연결
    void invalidObjectsTab()
    {
        if (!ready())
            return;
        QCOMPARE(exec({QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_bad AS BEGIN dbaro_app_plsql_nope; END;"),
                       QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_base AS BEGIN NULL; END;"),
                       QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_dep AS BEGIN dbaro_app_plsql_base; END;"),
                       // 인자가 바뀌면 기대는 프로시저가 INVALID가 된다 (오류는 없다)
                       QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_base(p NUMBER DEFAULT 0) AS BEGIN NULL; END;")}),
                 QStringList());

        InvalidObjectsTab tab(&m_engine, m_profile, m_schema);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1200, 800);
        tab.show();
        QSignalSpy loaded(&tab, &InvalidObjectsTab::loaded);
        QSignalSpy errorsLoaded(&tab, &InvalidObjectsTab::errorsLoaded);
        QSignalSpy finished(&tab, &InvalidObjectsTab::compileFinished);
        QSignalSpy objectCompiled(&tab, &InvalidObjectsTab::objectCompiled);
        QSignalSpy edit(&tab, &InvalidObjectsTab::editSourceRequested);
        tab.start(m_spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);
        QVERIFY2(!tab.statusText().startsWith(QStringLiteral("Could not")), qPrintable(tab.statusText()));
        QTRY_VERIFY_WITH_TIMEOUT(tab.schemaBox()->count() > 2, 30000); // 스키마 목록
        QCOMPARE(tab.schemaBox()->currentData().toString(), m_schema);

        auto errorsOf = [&tab](const QString &name) {
            for (const QCborValue &value : tab.objects()) {
                const QCborMap object = value.toMap();
                if (object.value(QStringLiteral("name")).toString() == name)
                    return int(object.value(QStringLiteral("errors")).toInteger());
            }
            return -1;
        };
        QVERIFY(errorsOf(QStringLiteral("DBARO_APP_PLSQL_BAD")) > 0);
        QCOMPARE(errorsOf(QStringLiteral("DBARO_APP_PLSQL_DEP")), 0);
        QCOMPARE(errorsOf(QStringLiteral("DBARO_APP_PLSQL_BASE")), -1);

        // 고른 객체의 오류
        QVERIFY(tab.selectObject(m_schema, QStringLiteral("DBARO_APP_PLSQL_BAD")));
        QTRY_VERIFY_WITH_TIMEOUT(!errorsLoaded.isEmpty() && errorsLoaded.last().at(1).toString() == u"DBARO_APP_PLSQL_BAD", 30000);
        QVERIFY(tab.errorsTable()->rowCount() >= 1);
        bool pls = false;
        for (int row = 0; row < tab.errorsTable()->rowCount(); ++row)
            pls = pls || tab.errorsTable()->item(row, 2)->text().contains(QStringLiteral("PLS-00201"));
        QVERIFY(pls);
        QVERIFY(tab.editButton()->isEnabled());
        QVERIFY(tab.compileButton()->isEnabled());
        tab.editSelected();
        QCOMPARE(edit.count(), 1);
        QCOMPARE(edit.at(0).at(1).toString(), QStringLiteral("DBARO_APP_PLSQL_BAD"));
        QCOMPARE(edit.at(0).at(2).toString(), QStringLiteral("PROCEDURE"));

        // 전부 컴파일: DEP는 VALID, BAD는 그대로
        tab.compileAll();
        QVERIFY(tab.isCompiling());
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 60000);
        QVERIFY(!tab.isCompiling());
        QVERIFY(finished.at(0).at(0).toInt() >= 1); // valid
        QCOMPARE(errorsOf(QStringLiteral("DBARO_APP_PLSQL_DEP")), -1);
        QVERIFY(errorsOf(QStringLiteral("DBARO_APP_PLSQL_BAD")) > 0);
        bool depValid = false;
        for (const QList<QVariant> &args : std::as_const(objectCompiled))
            depValid = depValid || (args.at(1).toString() == u"DBARO_APP_PLSQL_DEP" && args.at(3).toBool());
        QVERIFY(depValid);
        QVERIFY2(tab.statusText().startsWith(QStringLiteral("Compiled:")), qPrintable(tab.statusText()));
        tab.session()->disconnectFromServer();

        // 읽기 전용 연결: 목록만
        ConnectionProfile readOnly = m_profile;
        readOnly.readOnly = true;
        InvalidObjectsTab viewer(&m_engine, readOnly, m_schema);
        viewer.start(m_spec);
        QTRY_VERIFY_WITH_TIMEOUT(viewer.isLoaded(), 60000);
        QVERIFY(viewer.objectsTable()->rowCount() >= 1);
        QVERIFY(!viewer.compileAllButton()->isEnabled());
        QVERIFY(!viewer.compileButton()->isEnabled());
        viewer.compileAll();
        QVERIFY(!viewer.isCompiling());
        viewer.session()->disconnectFromServer();

        // 운영 연결: 먼저 묻고, 아니라고 하면 하지 않는다
        ConnectionProfile production = m_profile;
        production.environment = Environment::Production;
        InvalidObjectsTab prod(&m_engine, production, m_schema);
        QStringList asked;
        prod.setConfirmHook([&asked](const QString &question) {
            asked << question;
            return false;
        });
        prod.start(m_spec);
        QTRY_VERIFY_WITH_TIMEOUT(prod.isLoaded(), 60000);
        prod.compileAll();
        QCOMPARE(asked.size(), 1);
        QVERIFY(asked.first().contains(QStringLiteral("production")));
        QVERIFY(!prod.isCompiling());
        prod.session()->disconnectFromServer();
    }

    // 탐색기: Oracle 패키지 폴더, INVALID 객체는 빨갛게, 컴파일한 뒤 markInvalid로 바뀐다
    void explorerShowsPackagesAndInvalid()
    {
        if (!ready())
            return;
        QCOMPARE(exec({QStringLiteral("CREATE OR REPLACE PACKAGE dbaro_app_plsql_pkg AS PROCEDURE run; END;"),
                       QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_bad AS BEGIN dbaro_app_plsql_nope; END;")}),
                 QStringList());
        MetadataService metadata(&m_engine);
        const ConnectSpec spec = m_spec;
        metadata.setSpecProvider([spec](const ConnectionProfile &, ConnectSpec *out, bool) {
            *out = spec;
            return true;
        });
        metadata.setProfiles({m_profile});
        ObjectExplorer explorer(&metadata);
        explorer.setAttribute(Qt::WA_DontShowOnScreen);
        explorer.resize(400, 800);
        explorer.show();
        explorer.setConnections({m_profile});
        explorer.expandConnection(m_profile.id);

        QStandardItem *connection = explorer.model()->item(0);
        QVERIFY(connection);
        QStandardItem *schema = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((schema = findItem(connection, m_schema)) != nullptr, 60000);
        QStandardItem *packages = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((packages = findItem(schema, QStringLiteral("Packages"))) != nullptr, 60000);
        QVERIFY(findItem(packages, QStringLiteral("DBARO_APP_PLSQL_PKG")));
        QStandardItem *procedures = findItem(schema, QStringLiteral("Procedures"));
        QVERIFY(procedures);
        QStandardItem *bad = findItem(procedures, QStringLiteral("DBARO_APP_PLSQL_BAD"));
        QVERIFY(bad);
        QCOMPARE(bad->foreground().color(), Theme::errorUnderlineColor());
        QVERIFY(bad->toolTip().contains(QStringLiteral("invalid")));
        QStandardItem *good = findItem(procedures, QStringLiteral("DBARO_APP_PLSQL_P"));
        QVERIFY(good);
        QVERIFY(!good->toolTip().contains(QStringLiteral("invalid")));

        // 두 번 클릭하면 소스 고치기
        QSignalSpy edit(&explorer, &ObjectExplorer::editSourceRequested);
        auto *proxy = qobject_cast<QAbstractProxyModel *>(explorer.tree()->model());
        QVERIFY(proxy);
        emit explorer.tree()->doubleClicked(proxy->mapFromSource(bad->index()));
        QCOMPARE(edit.count(), 1);
        QCOMPARE(edit.at(0).at(2).toString(), QStringLiteral("DBARO_APP_PLSQL_BAD"));
        QCOMPARE(edit.at(0).at(3).toString(), QStringLiteral("PROCEDURE"));

        explorer.markInvalid(m_profile.id, m_schema, QStringLiteral("DBARO_APP_PLSQL_BAD"), QStringLiteral("PROCEDURE"), false);
        QVERIFY(!bad->toolTip().contains(QStringLiteral("invalid")));
        QVERIFY(bad->foreground().color() != Theme::errorUnderlineColor());
        explorer.markInvalid(m_profile.id, m_schema, QStringLiteral("DBARO_APP_PLSQL_BAD"), QStringLiteral("PROCEDURE"), true);
        QCOMPARE(bad->foreground().color(), Theme::errorUnderlineColor());
    }

    // 창: 소스 고치기(같은 객체는 같은 탭), 탐색기의 컴파일(INVALID면 오류 상자의 Edit Source), INVALID 객체 탭
    void mainWindowEditSourceAndCompile()
    {
        if (!ready())
            return;
        QCOMPARE(exec({QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_p AS\nBEGIN\n  NULL;\nEND;"),
                       QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_bad AS BEGIN dbaro_app_plsql_nope; END;")}),
                 QStringList());
        // 이 테스트만의 연결 목록 (조직 이름이 테스트용이라 앱의 연결 파일과 따로)
        ConnectionStore seed;
        seed.setProfiles({m_profile});
        QVERIFY(seed.save());

        // 비밀번호 묻기와 오류 상자에 대신 답한다
        const QString password = qEnvironmentVariable("DBARO_TEST_ORACLE_PASSWORD");
        QStringList boxes;
        QTimer answer;
        answer.setInterval(50);
        connect(&answer, &QTimer::timeout, this, [&] {
            QWidget *modal = QApplication::activeModalWidget();
            if (auto *input = qobject_cast<QInputDialog *>(modal)) {
                input->setTextValue(password);
                input->accept();
            } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                boxes << box->text() + u'\n' + box->informativeText();
                QAbstractButton *edit = nullptr;
                for (QAbstractButton *button : box->buttons()) {
                    if (button->text() == u"Edit Source")
                        edit = button;
                }
                if (edit)
                    edit->click();
                else
                    box->close();
            }
        });
        answer.start();

        {
            AppController app;
            app.setAutoConnect(false);
            app.setBeforeShow([](QWidget *window) { window->setAttribute(Qt::WA_DontShowOnScreen); });
            MainWindow *window = app.openConnection(m_profile.id);
            QVERIFY(window);
            auto *tabs = window->findChild<QTabWidget *>();
            QVERIFY(tabs);
            auto sourceTab = [window](const QString &name) -> QueryTab * {
                for (QueryTab *tab : window->findChildren<QueryTab *>()) {
                    if (tab->property("dbaroSourceKey").toString().endsWith(u'.' + name))
                        return tab;
                }
                return nullptr;
            };

            window->editSource(m_profile.id, m_schema, QStringLiteral("DBARO_APP_PLSQL_P"), QStringLiteral("PROCEDURE"));
            QTRY_VERIFY_WITH_TIMEOUT(sourceTab(QStringLiteral("DBARO_APP_PLSQL_P")), 60000);
            QueryTab *source = sourceTab(QStringLiteral("DBARO_APP_PLSQL_P"));
            const QString script = source->editor()->toPlainText();
            QVERIFY2(script.startsWith(QStringLiteral("CREATE OR REPLACE PROCEDURE %1.DBARO_APP_PLSQL_P").arg(m_schema), Qt::CaseInsensitive),
                     qPrintable(script));
            QVERIFY(script.contains(QStringLiteral("NULL;")));
            QCOMPARE(tabs->tabText(tabs->indexOf(source)), QStringLiteral("DBARO_APP_PLSQL_P"));
            // 같은 객체: 새 탭을 열지 않는다
            const int count = tabs->count();
            window->editSource(m_profile.id, m_schema, QStringLiteral("DBARO_APP_PLSQL_P"), QStringLiteral("PROCEDURE"));
            QTest::qWait(300);
            QCOMPARE(tabs->count(), count);
            QCOMPARE(tabs->currentWidget(), source);

            // 컴파일: VALID면 상태 표시줄, INVALID면 오류 상자 → Edit Source
            window->compileObject(m_profile.id, m_schema, QStringLiteral("DBARO_APP_PLSQL_P"), QStringLiteral("PROCEDURE"));
            QTRY_VERIFY_WITH_TIMEOUT(window->statusBar()->currentMessage().contains(QStringLiteral("valid")), 60000);
            window->compileObject(m_profile.id, m_schema, QStringLiteral("DBARO_APP_PLSQL_BAD"), QStringLiteral("PROCEDURE"));
            QTRY_VERIFY_WITH_TIMEOUT(sourceTab(QStringLiteral("DBARO_APP_PLSQL_BAD")), 60000);
            QCOMPARE(boxes.size(), 1);
            QVERIFY2(boxes.first().contains(QStringLiteral("PLS-00201")), qPrintable(boxes.first()));

            // INVALID 객체 탭: 창마다 하나
            InvalidObjectsTab *invalid = window->openInvalidObjects(m_schema);
            QVERIFY(invalid);
            QTRY_VERIFY_WITH_TIMEOUT(invalid->isLoaded(), 60000);
            QVERIFY(invalid->selectObject(m_schema, QStringLiteral("DBARO_APP_PLSQL_BAD")));
            QCOMPARE(window->openInvalidObjects(), invalid);
        }
        answer.stop();
        QFile::remove(seed.filePath());
    }

    // CLI: SQL*Plus처럼 "Warning: Procedure created with compilation errors."와 SHOW ERRORS
    void cliShowErrors()
    {
        if (!ready())
            return;
        CliApp cli;
        QString output;
        QString errors;
        cli.setOutput([&output](const QString &text) { output += text; }, [&errors](const QString &text) { errors += text; });
        bool connected = false;
        bool done = false;
        cli.startEmbedded(&m_engine, m_profile, m_spec, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY2(connected, qPrintable(errors));

        // 아직 컴파일한 것이 없다
        output.clear();
        QCOMPARE(submit(cli, QStringLiteral("SHOW ERRORS")), QString());
        QVERIFY2(output.contains(QStringLiteral("No errors.")), qPrintable(output));

        errors.clear();
        for (const QString &line : {QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_cli AS"), QStringLiteral("BEGIN"),
                                    QStringLiteral("  dbaro_app_plsql_nope;"), QStringLiteral("END;"), QStringLiteral("/")})
            QCOMPARE(submit(cli, line), QString());
        QVERIFY2(errors.contains(QStringLiteral("Warning: Procedure created with compilation errors.")), qPrintable(errors));
        QVERIFY2(!errors.contains(QStringLiteral("ORA-17110")), qPrintable(errors));

        output.clear();
        QCOMPARE(submit(cli, QStringLiteral("show errors;")), QString());
        QVERIFY2(output.contains(QStringLiteral("Errors for PROCEDURE %1.DBARO_APP_PLSQL_CLI:").arg(m_schema)), qPrintable(output));
        QVERIFY(output.contains(QStringLiteral("LINE/COL ERROR")));
        QVERIFY2(output.contains(QRegularExpression(QStringLiteral("\\n3/3 +PLS-00201"))), qPrintable(output));

        // 종류와 이름을 주면 그 객체
        output.clear();
        QCOMPARE(submit(cli, QStringLiteral("SHO ERR PROCEDURE %1.dbaro_app_plsql_cli").arg(m_schema.toLower())), QString());
        QVERIFY2(output.contains(QStringLiteral("PLS-00201")), qPrintable(output));
        output.clear();
        QCOMPARE(submit(cli, QStringLiteral("SHOW ERRORS PROCEDURE dbaro_app_plsql_base")), QString());
        QVERIFY2(output.contains(QStringLiteral("No errors.")), qPrintable(output));

        // ALTER ... COMPILE 도 경고
        errors.clear();
        QCOMPARE(submit(cli, QStringLiteral("ALTER PROCEDURE dbaro_app_plsql_cli COMPILE;")), QString());
        QVERIFY2(errors.contains(QStringLiteral("Warning: Procedure altered with compilation errors.")), qPrintable(errors));

        // 고치면 오류가 없다
        errors.clear();
        QCOMPARE(submit(cli, QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_plsql_cli AS BEGIN NULL; END;")), QString());
        QCOMPARE(submit(cli, QStringLiteral("/")), QString());
        QVERIFY2(!errors.contains(QStringLiteral("Warning")), qPrintable(errors));
        output.clear();
        QCOMPARE(submit(cli, QStringLiteral("SHOW ERRORS")), QString());
        QVERIFY2(output.contains(QStringLiteral("No errors.")), qPrintable(output));
        cli.disconnectSession();
    }
};

QTEST_MAIN(PlSqlTest)
#include "PlSqlTest.moc"
