// DB 안 소스 검색과 여러 DB에 같은 SQL 실행.
// - 찾은 줄 찾아가기 (DB 없이): 패키지 본문, 머리가 붙은 소스, 소스가 바뀐 경우
// - 소스 검색 탭: DB마다 프로시저 소스에서 찾기, 낱말 단위·대소문자·종류 거르기, 찾은 줄 열기
// - 창: 소스 검색 탭에서 패키지 본문의 줄을 열면 그 줄에 커서
// - 여러 DB 실행 탭: 결과를 연결 이름과 함께 한 표로 (컬럼은 이름으로), 실패한 DB, 묻기·읽기 전용·비밀번호 취소,
//   자동 커밋을 끄면 모두 롤백
// 실제 DB(개발용 docker): DBARO_TEST_{ORACLE,PG,MYSQL,MARIADB}_USER·_PASSWORD가 없는 DB는 건너뛴다.

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/ConnectionStore.h"
#include "ipc/EngineClient.h"
#include "ui/AppController.h"
#include "ui/MainWindow.h"
#include "ui/MultiRunTab.h"
#include "ui/QuerySession.h"
#include "ui/QueryTab.h"
#include "ui/ResultModel.h"
#include "ui/ResultPanel.h"
#include "ui/SourceSearchTab.h"
#include "ui/SqlEditor.h"

#include <QAbstractItemModel>
#include <QApplication>
#include <QCborArray>
#include <QCborMap>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QInputDialog>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QTextBlock>
#include <QTimer>

namespace {

const QString kMarker = QStringLiteral("dbaro_app_srch_mark");

struct TestDb
{
    ConnectionProfile profile;
    ConnectSpec spec;
    QString password;
    QString owner; // 찾을 스키마 (Oracle은 사용자, PostgreSQL public, MySQL·MariaDB 데이터베이스)
};

} // namespace

class MultiDbTest : public QObject
{
    Q_OBJECT

    EngineClient m_engine;
    QList<TestDb> m_dbs;
    bool m_engineReady = false;

    const TestDb *db(DbType type) const
    {
        for (const TestDb &d : m_dbs) {
            if (d.profile.type == type)
                return &d;
        }
        return nullptr;
    }

    void add(DbType type, const QString &key, int port, const QString &database)
    {
        const QString user = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_USER").arg(key)));
        if (user.isEmpty())
            return;
        TestDb d;
        d.profile = ConnectionProfile::create(type);
        d.profile.id = key.toLower();
        d.profile.name = QStringLiteral("test-") + key.toLower();
        d.profile.host = QStringLiteral("localhost");
        d.profile.port = port;
        d.profile.database = database;
        d.profile.user = user;
        d.password = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_PASSWORD").arg(key)));
        d.spec = ConnectSpec::fromProfile(d.profile, d.password, true);
        d.owner = type == DbType::Oracle ? user.toUpper() : type == DbType::PostgreSQL ? QStringLiteral("public") : database;
        m_dbs.append(d);
    }

    // 문장들을 차례로 실행한다 (실패해도 이어서). 실패한 문장의 오류를 돌려준다
    QStringList exec(const TestDb &d, const QStringList &statements)
    {
        QuerySession session(&m_engine);
        bool connected = false;
        bool done = false;
        session.connectTo(d.spec, d.profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        if (!QTest::qWaitFor([&] { return done; }, 60000) || !connected)
            return {QStringLiteral("could not connect to %1").arg(d.profile.name)};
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

    QStringList drops(const TestDb &d) const
    {
        if (d.profile.type == DbType::Oracle)
            return {QStringLiteral("DROP PROCEDURE dbaro_app_srch_p"), QStringLiteral("DROP PACKAGE dbaro_app_srch_pkg"),
                    QStringLiteral("DROP TABLE dbaro_app_multi_t PURGE")};
        QStringList list{QStringLiteral("DROP PROCEDURE IF EXISTS dbaro_app_srch_p"), QStringLiteral("DROP TABLE IF EXISTS dbaro_app_multi_t")};
        if (d.profile.type == DbType::PostgreSQL)
            list << QStringLiteral("DROP TABLE IF EXISTS dbaro_app_multi_only");
        return list;
    }

    // 3번 줄(MySQL·MariaDB는 BEGIN부터라 2번 줄)에 표시 낱말, 4번 줄(3번 줄)에 대소문자가 다르고 더 긴 낱말
    QString procedureSql(DbType type) const
    {
        switch (type) {
        case DbType::Oracle:
            return QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_srch_p IS\nBEGIN\n  NULL; -- %1 here\n  NULL; -- Dbaro_App_Srch_Mark_2\nEND;")
                .arg(kMarker);
        case DbType::PostgreSQL:
            return QStringLiteral("CREATE OR REPLACE PROCEDURE dbaro_app_srch_p() LANGUAGE plpgsql AS $$\nBEGIN\n  NULL; -- %1 here\n"
                                  "  NULL; -- Dbaro_App_Srch_Mark_2\nEND;\n$$")
                .arg(kMarker);
        default:
            return QStringLiteral("CREATE PROCEDURE dbaro_app_srch_p()\nBEGIN\n  DO 1; -- %1 here\n  DO 2; -- Dbaro_App_Srch_Mark_2\nEND")
                .arg(kMarker);
        }
    }

    static int markerLine(DbType type) { return type == DbType::MySQL || type == DbType::MariaDB ? 2 : 3; }

    bool waitSearch(SourceSearchTab &tab)
    {
        int finished = -2;
        const auto connection = connect(&tab, &SourceSearchTab::searchFinished, &tab, [&finished](int matches) { finished = matches; });
        tab.search();
        const bool ok = QTest::qWaitFor([&] { return finished != -2; }, 60000);
        disconnect(connection);
        return ok && finished >= 0;
    }

    static QList<int> linesOf(const SourceSearchTab &tab, const QString &name)
    {
        QList<int> lines;
        for (const SourceSearchTab::Hit &hit : tab.hits()) {
            if (hit.name.compare(name, Qt::CaseInsensitive) == 0)
                lines << hit.line;
        }
        return lines;
    }

    static bool waitRun(MultiRunTab &tab)
    {
        bool finished = false;
        const auto connection = connect(&tab, &MultiRunTab::runFinished, &tab, [&finished] { finished = true; });
        tab.run();
        const bool ok = QTest::qWaitFor([&] { return finished; }, 120000);
        disconnect(connection);
        return ok;
    }

    MultiRunTab::SpecProvider provider() const
    {
        return [this](const ConnectionProfile &profile, bool autoCommit, ConnectSpec *spec) {
            for (const TestDb &d : m_dbs) {
                if (d.profile.id == profile.id.section(u'-', 0, 0)) {
                    *spec = ConnectSpec::fromProfile(profile, d.password, autoCommit);
                    return true;
                }
            }
            return false;
        };
    }

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroMultiDbTest"));
        add(DbType::Oracle, QStringLiteral("ORACLE"), 1521, QStringLiteral("FREEPDB1"));
        add(DbType::PostgreSQL, QStringLiteral("PG"), 5432, QStringLiteral("dbaro"));
        add(DbType::MySQL, QStringLiteral("MYSQL"), 3307, QStringLiteral("dbaro"));
        add(DbType::MariaDB, QStringLiteral("MARIADB"), 3306, QStringLiteral("dbaro"));
        if (m_dbs.isEmpty())
            return;
        QString program, error;
        QStringList arguments;
        if (!EngineClient::locateDefault(&program, &arguments, &error))
            QSKIP(qPrintable(error));
        m_engine.setCommand(program, arguments);
        m_engineReady = true;
        for (const TestDb &d : std::as_const(m_dbs))
            exec(d, drops(d));
    }

    void cleanupTestCase()
    {
        if (!m_engineReady)
            return;
        for (const TestDb &d : std::as_const(m_dbs))
            exec(d, drops(d));
    }

    // 찾은 줄 찾아가기: 패키지 본문은 본문부터 센 줄, 머리가 붙은 소스는 그 줄 뒤에서, 바뀐 소스는 찾은 글로
    void goToLocation()
    {
        QPlainTextEdit editor;
        editor.setPlainText(QStringLiteral("CREATE OR REPLACE PACKAGE S.P IS\n"   // 0
                                           "  PROCEDURE a; -- marker\n"           // 1
                                           "END;\n"                               // 2
                                           "/\n"                                  // 3
                                           "\n"                                   // 4
                                           "CREATE OR REPLACE PACKAGE BODY S.P IS\n" // 5
                                           "  PROCEDURE a IS\n"                   // 6
                                           "  BEGIN\n"                            // 7
                                           "    NULL; -- Marker\n"                // 8
                                           "  END;\n"                             // 9
                                           "END;\n"
                                           "/"));
        SourceLocation at;
        at.line = 4;
        at.column = 15;
        at.text = QStringLiteral("    NULL; -- Marker");
        at.term = QStringLiteral("marker");
        QVERIFY(SourceSearchTab::goToLocation(&editor, QStringLiteral("PACKAGE BODY"), at));
        QCOMPARE(editor.textCursor().blockNumber(), 8);
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("Marker"));

        // 명세의 2번 줄
        at.line = 2;
        at.column = 20;
        at.text = QStringLiteral("  PROCEDURE a; -- marker");
        QVERIFY(SourceSearchTab::goToLocation(&editor, QStringLiteral("PACKAGE"), at));
        QCOMPARE(editor.textCursor().blockNumber(), 1);

        // 머리(DDL 주석, CREATE 줄)가 앞에 붙어 저장된 줄보다 뒤: 같은 글의 줄이 앞에도 있으면 뒤의 것
        editor.setPlainText(QStringLiteral("-- x\nSELECT a -- hit\nCREATE VIEW v AS\nSELECT b\nSELECT a -- hit\n"));
        SourceLocation view;
        view.line = 3;
        view.text = QStringLiteral("SELECT a -- hit");
        view.term = QStringLiteral("hit");
        QVERIFY(SourceSearchTab::goToLocation(&editor, QStringLiteral("VIEW"), view));
        QCOMPARE(editor.textCursor().blockNumber(), 4);

        // 긴 줄의 일부 (… 로 줄인 글)
        editor.setPlainText(QStringLiteral("CREATE VIEW v AS SELECT ") + QString(500, u'x') + QStringLiteral(" AS hit FROM t"));
        SourceLocation excerpt;
        excerpt.line = 1;
        excerpt.text = QStringLiteral("…xxxx AS hit FROM t");
        excerpt.term = QStringLiteral("hit");
        QVERIFY(SourceSearchTab::goToLocation(&editor, QStringLiteral("VIEW"), excerpt));
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("hit"));

        // 소스가 바뀌어 그 줄이 없다: 찾은 글이 처음 나오는 줄
        editor.setPlainText(QStringLiteral("a\nb\nc -- hit later\n"));
        SourceLocation changed;
        changed.line = 1;
        changed.text = QStringLiteral("gone -- hit");
        changed.term = QStringLiteral("hit");
        QVERIFY(SourceSearchTab::goToLocation(&editor, QStringLiteral("PROCEDURE"), changed));
        QCOMPARE(editor.textCursor().blockNumber(), 2);
        changed.term = QStringLiteral("nowhere");
        QVERIFY(!SourceSearchTab::goToLocation(&editor, QStringLiteral("PROCEDURE"), changed));
    }

    // 소스 검색 탭: DB마다 프로시저에서 찾고, 낱말 단위·대소문자·종류로 거르고, 찾은 줄을 연다
    void sourceSearchTab()
    {
        if (m_dbs.isEmpty())
            QSKIP("No test database (DBARO_TEST_*_USER)");
        for (const TestDb &d : std::as_const(m_dbs)) {
            const QString name = d.profile.name;
            QCOMPARE(exec(d, {procedureSql(d.profile.type)}), QStringList());

            SourceSearchTab tab(&m_engine, d.profile, d.owner);
            tab.setAttribute(Qt::WA_DontShowOnScreen);
            tab.resize(1100, 700);
            tab.show();
            tab.setSearchText(kMarker);
            tab.start(d.spec);
            QVERIFY2(QTest::qWaitFor([&] { return !tab.isSearching() && !tab.hits().isEmpty(); }, 60000), qPrintable(name + tab.statusText()));
            const int line = markerLine(d.profile.type);
            QCOMPARE(linesOf(tab, QStringLiteral("dbaro_app_srch_p")), (QList<int>{line, line + 1}));
            QVERIFY2(tab.statusText().contains(QStringLiteral("2 line")), qPrintable(tab.statusText()));
            QCOMPARE(tab.resultsTable()->rowCount(), int(tab.hits().size()));

            tab.wholeWordBox()->setChecked(true);
            QVERIFY(waitSearch(tab));
            QCOMPARE(linesOf(tab, QStringLiteral("dbaro_app_srch_p")), QList<int>{line});
            tab.wholeWordBox()->setChecked(false);

            tab.matchCaseBox()->setChecked(true);
            tab.setSearchText(QStringLiteral("Dbaro_App_Srch_Mark"));
            QVERIFY(waitSearch(tab));
            QCOMPARE(linesOf(tab, QStringLiteral("dbaro_app_srch_p")), QList<int>{line + 1});
            tab.matchCaseBox()->setChecked(false);
            tab.setSearchText(kMarker);

            // 프로시저를 빼면 찾지 않는다. 아무 종류도 고르지 않으면 찾지 않는다
            tab.setTypeGroupChecked(QStringLiteral("routines"), false);
            QVERIFY(waitSearch(tab));
            QVERIFY(linesOf(tab, QStringLiteral("dbaro_app_srch_p")).isEmpty());
            for (const QString &group : tab.typeGroups())
                tab.setTypeGroupChecked(group, false);
            QVERIFY(!tab.searchButton()->isEnabled());
            for (const QString &group : tab.typeGroups())
                tab.setTypeGroupChecked(group, true);
            QVERIFY(waitSearch(tab));

            // 찾은 줄을 연다
            int opened = 0;
            SourceLocation location;
            QString openedName;
            QString openedType;
            connect(&tab, &SourceSearchTab::openRequested, &tab,
                    [&](const QString &, const QString &objectName, const QString &type, const SourceLocation &at) {
                        ++opened;
                        openedName = objectName;
                        openedType = type;
                        location = at;
                    });
            int row = -1;
            for (int r = 0; r < tab.resultsTable()->rowCount(); ++r) {
                if (tab.resultsTable()->item(r, 1)->text().compare(QStringLiteral("dbaro_app_srch_p"), Qt::CaseInsensitive) == 0
                    && tab.resultsTable()->item(r, 3)->data(Qt::DisplayRole).toInt() == line)
                    row = r;
            }
            QVERIFY(row >= 0);
            tab.openRow(row);
            QCOMPARE(opened, 1);
            QCOMPARE(openedName.toLower(), QStringLiteral("dbaro_app_srch_p"));
            QCOMPARE(openedType, QStringLiteral("PROCEDURE"));
            QCOMPARE(location.line, line);
            QCOMPARE(location.term, kMarker);
            QVERIFY(location.text.contains(kMarker));
            tab.session()->disconnectFromServer();
        }
    }

    // 창: 소스 검색 탭에서 패키지 본문의 줄을 열면 소스 탭이 열리고 그 줄에 커서. 여러 DB 실행 탭은 창마다 하나
    void mainWindowOpensTheLine()
    {
        const TestDb *oracle = db(DbType::Oracle);
        if (!oracle)
            QSKIP("DBARO_TEST_ORACLE_USER is not set");
        QCOMPARE(exec(*oracle, {QStringLiteral("CREATE OR REPLACE PACKAGE dbaro_app_srch_pkg IS\n  PROCEDURE a;\nEND;"),
                                QStringLiteral("CREATE OR REPLACE PACKAGE BODY dbaro_app_srch_pkg IS\n  PROCEDURE a IS\n  BEGIN\n"
                                               "    NULL; -- %1 body\n  END;\nEND;")
                                    .arg(kMarker)}),
                 QStringList());
        ConnectionStore seed;
        seed.setProfiles({oracle->profile});
        QVERIFY(seed.save());
        QTimer answer;
        answer.setInterval(50);
        connect(&answer, &QTimer::timeout, this, [&] {
            QWidget *modal = QApplication::activeModalWidget();
            if (auto *input = qobject_cast<QInputDialog *>(modal)) {
                input->setTextValue(oracle->password);
                input->accept();
            } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
                box->close();
            }
        });
        answer.start();
        {
            AppController app;
            app.setAutoConnect(false);
            app.setBeforeShow([](QWidget *window) { window->setAttribute(Qt::WA_DontShowOnScreen); });
            MainWindow *window = app.openConnection(oracle->profile.id);
            QVERIFY(window);
            SourceSearchTab *search = window->openSourceSearch(oracle->owner, kMarker);
            QVERIFY(search);
            QTRY_VERIFY_WITH_TIMEOUT(!search->isSearching() && !linesOf(*search, QStringLiteral("DBARO_APP_SRCH_PKG")).isEmpty(), 60000);
            QCOMPARE(linesOf(*search, QStringLiteral("DBARO_APP_SRCH_PKG")), QList<int>{4});
            QCOMPARE(window->openSourceSearch(), search);

            int row = -1;
            for (int r = 0; r < search->resultsTable()->rowCount(); ++r) {
                if (search->resultsTable()->item(r, 1)->text() == u"DBARO_APP_SRCH_PKG")
                    row = r;
            }
            QVERIFY(row >= 0);
            QCOMPARE(search->resultsTable()->item(row, 2)->text(), QStringLiteral("PACKAGE BODY"));
            search->openRow(row);
            QueryTab *source = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT((source = [&]() -> QueryTab * {
                                         for (QueryTab *tab : window->findChildren<QueryTab *>()) {
                                             if (tab->property("dbaroSourceKey").toString().endsWith(u".DBARO_APP_SRCH_PKG"))
                                                 return tab;
                                         }
                                         return nullptr;
                                     }()) != nullptr,
                                     60000);
            const QTextCursor cursor = source->editor()->textCursor();
            QCOMPARE(cursor.selectedText(), kMarker);
            QVERIFY2(cursor.block().text().contains(QStringLiteral("body")), qPrintable(cursor.block().text()));
            const QString before = source->editor()->toPlainText().left(cursor.position());
            QVERIFY(before.contains(QStringLiteral("PACKAGE BODY")));

            // 여러 DB 실행 탭: 지금 탭의 SQL을 가져가고, 창마다 하나
            MultiRunTab *multi = window->openMultiRun(QStringLiteral("SELECT 1 FROM dual"));
            QVERIFY(multi);
            QCOMPARE(multi->sql(), QStringLiteral("SELECT 1 FROM dual"));
            QCOMPARE(multi->checkedConnections(), QStringList{oracle->profile.id});
            QCOMPARE(window->openMultiRun(), multi);
        }
        answer.stop();
        QFile::remove(seed.filePath());
    }

    // 여러 DB 실행: 결과를 한 표로, 실패한 DB, 묻기, 읽기 전용, 비밀번호 취소, 수동 커밋의 모두 롤백
    void multiRun()
    {
        if (m_dbs.size() < 2)
            QSKIP("Needs two test databases");
        QList<ConnectionProfile> profiles;
        int expectedRows = 0;
        for (const TestDb &d : std::as_const(m_dbs)) {
            const bool oracle = d.profile.type == DbType::Oracle;
            QStringList setup{oracle ? QStringLiteral("CREATE TABLE dbaro_app_multi_t (id NUMBER, name VARCHAR2(20))")
                                     : QStringLiteral("CREATE TABLE dbaro_app_multi_t (id INT, name VARCHAR(20))")};
            const int rows = int(profiles.size()) + 1; // DB마다 행 수가 다르다
            for (int i = 1; i <= rows; ++i)
                setup << QStringLiteral("INSERT INTO dbaro_app_multi_t VALUES (%1, '%2-%1')").arg(i).arg(d.profile.id);
            if (d.profile.type == DbType::PostgreSQL)
                setup << QStringLiteral("CREATE TABLE dbaro_app_multi_only (x INT)");
            QCOMPARE(exec(d, setup), QStringList());
            expectedRows += rows;
            profiles << d.profile;
        }
        ConnectionProfile readOnly = m_dbs.first().profile;
        readOnly.id = m_dbs.first().profile.id + QStringLiteral("-ro");
        readOnly.name = m_dbs.first().profile.name + QStringLiteral("-ro");
        readOnly.readOnly = true;
        profiles << readOnly;

        MultiRunTab tab(&m_engine, profiles, profiles.first().id, provider());
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1200, 800);
        tab.show();
        QStringList questions;
        bool answerYes = true;
        tab.setConfirmHook([&](const QString &question) {
            questions << question;
            return answerYes;
        });
        for (const TestDb &d : std::as_const(m_dbs))
            tab.setChecked(d.profile.id, true);
        QCOMPARE(tab.checkedConnections().size(), m_dbs.size());

        // 같은 테이블: 연결 이름 + 컬럼 (대소문자가 달라도 같은 컬럼)
        tab.setSql(QStringLiteral("SELECT id, name FROM dbaro_app_multi_t ORDER BY id"));
        QVERIFY(waitRun(tab));
        QVERIFY(questions.isEmpty()); // 읽기만 하면 묻지 않는다
        for (const TestDb &d : std::as_const(m_dbs))
            QVERIFY2(tab.stateOf(d.profile.id) == MultiRunTab::State::Done, qPrintable(d.profile.name + tab.messageOf(d.profile.id)));
        ResultModel *model = tab.resultPanel()->model();
        QCOMPARE(model->columnCount(), 3);
        QCOMPARE(model->columnName(0), QStringLiteral("Connection"));
        QCOMPARE(model->rowCount(), expectedRows);
        QCOMPARE(model->copyText(0, 0), m_dbs.first().profile.name);
        QCOMPARE(model->copyText(expectedRows - 1, 0), m_dbs.last().profile.name);
        QVERIFY(tab.summaryText().contains(QStringLiteral("%1 succeeded").arg(m_dbs.size())));
        QCOMPARE(tab.statusTable()->rowCount(), int(m_dbs.size()));

        // 한 DB에만 있는 테이블: 다른 DB는 실패, 결과는 그 DB만. 문장 두 개면 결과를 고른다
        if (const TestDb *pg = db(DbType::PostgreSQL)) {
            tab.setSql(QStringLiteral("SELECT COUNT(*) AS n FROM dbaro_app_multi_t;\nSELECT x FROM dbaro_app_multi_only;"));
            QVERIFY(waitRun(tab));
            QVERIFY(tab.stateOf(pg->profile.id) == MultiRunTab::State::Done);
            for (const TestDb &d : std::as_const(m_dbs)) {
                if (&d != pg)
                    QVERIFY2(tab.stateOf(d.profile.id) == MultiRunTab::State::Failed, qPrintable(d.profile.name));
            }
            QCOMPARE(tab.resultCount(), 2);
            QCOMPARE(tab.resultBox()->count(), 2);
            tab.showResultOf(0);
            QCOMPARE(model->rowCount(), int(m_dbs.size())); // COUNT(*)는 모든 DB에서
            tab.showResultOf(1);
            QCOMPARE(model->rowCount(), 0);
            QVERIFY(tab.summaryText().contains(QStringLiteral("failed")));
        }

        // 바꾸는 스크립트: 묻고, 아니면 실행하지 않는다
        tab.setSql(QStringLiteral("UPDATE dbaro_app_multi_t SET name = 'changed' WHERE id = 1"));
        answerYes = false;
        tab.run();
        QCOMPARE(questions.size(), 1);
        QVERIFY(questions.first().contains(m_dbs.first().profile.name));
        QVERIFY(!tab.isRunning());

        // 자동 커밋을 끄면 실행 뒤 모두 롤백. 읽기 전용 연결은 실행하지 않는다
        answerYes = true;
        tab.setChecked(readOnly.id, true);
        tab.autoCommitBox()->setChecked(false);
        QVERIFY(waitRun(tab));
        QCOMPARE(questions.size(), 2);
        QVERIFY(questions.last().contains(readOnly.name));
        QVERIFY(tab.stateOf(readOnly.id) == MultiRunTab::State::Skipped);
        QVERIFY(tab.messageOf(readOnly.id).contains(QStringLiteral("Read-only")));
        for (const TestDb &d : std::as_const(m_dbs))
            QVERIFY2(tab.stateOf(d.profile.id) == MultiRunTab::State::Done, qPrintable(d.profile.name + tab.messageOf(d.profile.id)));
        QVERIFY(tab.hasPendingTransactions());
        QVERIFY(tab.rollbackButton()->isEnabled());
        tab.setSql(QStringLiteral("SELECT 1 FROM dbaro_app_multi_t"));
        tab.run(); // 커밋·롤백하기 전에는 다시 실행하지 않는다
        QVERIFY(!tab.isRunning());
        QVERIFY(tab.summaryText().contains(QStringLiteral("not committed")));
        tab.rollbackAll();
        QTRY_VERIFY_WITH_TIMEOUT(!tab.hasPendingTransactions(), 30000);
        tab.setChecked(readOnly.id, false);
        tab.autoCommitBox()->setChecked(true);
        tab.setSql(QStringLiteral("SELECT name FROM dbaro_app_multi_t WHERE id = 1"));
        QVERIFY(waitRun(tab));
        for (int row = 0; row < model->rowCount(); ++row)
            QVERIFY2(model->copyText(row, 1) != u"changed", qPrintable(model->copyText(row, 0)));

        // 비밀번호를 받지 못한 연결은 건너뛴다
        ConnectionProfile noPassword = m_dbs.first().profile;
        noPassword.id = QStringLiteral("nopassword");
        noPassword.name = QStringLiteral("no-password");
        profiles << noPassword;
        tab.setProfiles(profiles);
        tab.setChecked(noPassword.id, true);
        QVERIFY(waitRun(tab));
        QVERIFY(tab.stateOf(noPassword.id) == MultiRunTab::State::Skipped);
        QVERIFY(tab.messageOf(noPassword.id).contains(QStringLiteral("password")));
    }
};

QTEST_MAIN(MultiDbTest)
#include "MultiDbTest.moc"
