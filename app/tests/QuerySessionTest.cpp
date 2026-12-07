// 수동 커밋의 "커밋 안 된 변경" 표시 (SELECT ... FOR UPDATE로 잠근 행 포함): 쿼리 탭 세션과 CLI.
// 실제 엔진과 개발용 docker DB. DBARO_TEST_PG_USER·_PASSWORD, DBARO_TEST_ORACLE_USER·_PASSWORD(FREEPDB1),
// DBARO_TEST_MYSQL_USER·_PASSWORD(3307)가 없으면 그 DB는 건너뛴다.
#include "cli/CliApp.h"
#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlSplitter.h"
#include "ipc/EngineClient.h"
#include "ui/QuerySession.h"

#include <QTest>

#include <optional>

class QuerySessionTest : public QObject
{
    Q_OBJECT

private:
    // 데이터 행의 연결. 환경 변수가 없으면 nullopt
    static std::optional<ConnectSpec> realSpec(ConnectionProfile *profile)
    {
        QFETCH(int, type);
        QFETCH(QString, env);
        QFETCH(int, port);
        QFETCH(QString, database);
        const QString user = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_USER").arg(env)));
        if (user.isEmpty())
            return std::nullopt;
        *profile = ConnectionProfile::create(DbType(type));
        profile->id = QStringLiteral("real");
        profile->name = QStringLiteral("real");
        profile->host = QStringLiteral("localhost");
        profile->port = port;
        profile->database = database;
        profile->user = user;
        return ConnectSpec::fromProfile(*profile, qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_PASSWORD").arg(env))),
                                        false);
    }

    static bool startEngine(EngineClient *engine, QString *error)
    {
        QString program;
        QStringList arguments;
        if (!EngineClient::locateDefault(&program, &arguments, error))
            return false;
        engine->setCommand(program, arguments);
        return true;
    }

    // 문장을 실행하고 끝날 때까지 기다린다. 오류가 나면 그 글
    static QString run(QuerySession &session, const QString &sql, SqlDialect dialect)
    {
        QString error;
        QMetaObject::Connection failed = QObject::connect(&session, &QuerySession::statementFailed, &session,
                                                          [&error](const SqlStatement &, const EngineError &e) { error = e.message; });
        session.run(SqlSplitter::split(sql, dialect));
        const bool finished = QTest::qWaitFor([&session] { return !session.isBusy(); }, 30000);
        QObject::disconnect(failed);
        return finished ? error : QStringLiteral("timed out: ") + sql;
    }

    static bool rollback(QuerySession &session)
    {
        session.rollback();
        return QTest::qWaitFor([&session] { return !session.hasPendingTransaction(); }, 30000);
    }

    // CLI에 한 줄을 넣고 끝날 때까지 기다린다. 오류 출력
    static QString submit(CliApp &cli, const QString &line, const QString &errors)
    {
        const qsizetype before = errors.size();
        bool done = false;
        cli.submitLine(line, [&done] { done = true; });
        if (!QTest::qWaitFor([&done] { return done; }, 30000))
            return QStringLiteral("timed out: ") + line;
        return errors.mid(before);
    }

private slots:
    void lockedRowsAreUncommitted_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("env");
        QTest::addColumn<int>("port");
        QTest::addColumn<QString>("database");
        QTest::addColumn<QStringList>("locking"); // 행을 잠그는 SELECT
        QTest::newRow("oracle") << int(DbType::Oracle) << QStringLiteral("ORACLE") << 1521 << QStringLiteral("FREEPDB1")
                                << QStringList{QStringLiteral("SELECT dept_name FROM dept WHERE dept_id = 10 FOR UPDATE"),
                                               QStringLiteral("SELECT e.emp_name FROM emp e WHERE e.dept_id = 10 FOR UPDATE OF e.salary NOWAIT")};
        QTest::newRow("postgres") << int(DbType::PostgreSQL) << QStringLiteral("PG") << 5432 << QStringLiteral("dbaro")
                                  << QStringList{QStringLiteral("select dept_name from dept where dept_id = 10 for update"),
                                                 QStringLiteral("select e.emp_name from emp e where e.dept_id = 10 for no key update of e skip locked"),
                                                 QStringLiteral("select dept_name from dept for share")};
        QTest::newRow("mysql") << int(DbType::MySQL) << QStringLiteral("MYSQL") << 3307 << QStringLiteral("dbaro")
                               << QStringList{QStringLiteral("SELECT dept_name FROM dept WHERE dept_id = 10 FOR UPDATE"),
                                              QStringLiteral("SELECT dept_name FROM dept LOCK IN SHARE MODE")};
    }

    void lockedRowsAreUncommitted()
    {
        QFETCH(QStringList, locking);
        ConnectionProfile profile;
        const std::optional<ConnectSpec> spec = realSpec(&profile);
        if (!spec)
            QSKIP("DBARO_TEST_<DB>_USER and DBARO_TEST_<DB>_PASSWORD are not set");
        EngineClient engine;
        QString error;
        if (!startEngine(&engine, &error))
            QSKIP(qPrintable(error));
        const SqlDialect dialect = sqlDialectFor(profile.type);

        QuerySession session(&engine);
        bool connected = false;
        bool done = false;
        session.connectTo(*spec, profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY(connected);
        QVERIFY(!session.autoCommit());

        // 그냥 SELECT는 표시하지 않는다
        QCOMPARE(run(session, QStringLiteral("SELECT dept_name FROM dept WHERE dept_id = 10"), dialect), QString());
        QVERIFY(!session.hasPendingTransaction());
        // 행을 잠그는 SELECT는 커밋·롤백할 때까지 표시한다
        for (const QString &sql : locking) {
            QCOMPARE(run(session, sql, dialect), QString());
            QVERIFY2(session.hasPendingTransaction(), qPrintable(sql));
            QVERIFY(rollback(session));
        }
        // 잠근 뒤의 그냥 SELECT는 표시를 지우지 않는다
        QCOMPARE(run(session, locking.first(), dialect), QString());
        QCOMPARE(run(session, QStringLiteral("SELECT dept_name FROM dept"), dialect), QString());
        QVERIFY(session.hasPendingTransaction());
        QVERIFY(rollback(session));
        session.disconnectFromServer();
    }

    void cliLockedRowsAreUncommitted_data() { lockedRowsAreUncommitted_data(); }

    // CLI 탭 (같은 CliApp): 잠근 SELECT 뒤에 표시하고, ROLLBACK 문장으로 지운다
    void cliLockedRowsAreUncommitted()
    {
        QFETCH(QStringList, locking);
        ConnectionProfile profile;
        const std::optional<ConnectSpec> spec = realSpec(&profile);
        if (!spec)
            QSKIP("DBARO_TEST_<DB>_USER and DBARO_TEST_<DB>_PASSWORD are not set");
        EngineClient engine;
        QString error;
        if (!startEngine(&engine, &error))
            QSKIP(qPrintable(error));

        CliApp cli;
        QString errors;
        cli.setOutput([](const QString &) {}, [&errors](const QString &text) { errors += text; });
        bool connected = false;
        bool done = false;
        cli.startEmbedded(&engine, profile, *spec, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY2(connected, qPrintable(errors));
        QVERIFY(!cli.autoCommit());

        QCOMPARE(submit(cli, QStringLiteral("SELECT dept_name FROM dept WHERE dept_id = 10;"), errors), QString());
        QVERIFY(!cli.hasPendingTransaction());
        for (const QString &sql : locking) {
            QCOMPARE(submit(cli, sql + u';', errors), QString());
            QVERIFY2(cli.hasPendingTransaction(), qPrintable(sql));
            QCOMPARE(submit(cli, QStringLiteral("ROLLBACK;"), errors), QString());
            QVERIFY(!cli.hasPendingTransaction());
        }
        cli.disconnectSession();
    }
};

QTEST_MAIN(QuerySessionTest)
#include "QuerySessionTest.moc"
