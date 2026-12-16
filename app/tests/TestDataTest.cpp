// 테스트 데이터 만들기: 대화 상자(방법 고르기, 미리보기, 설정 오류), 나눠 넣기, 스크립트.
// 실제 DB(DBARO_TEST_<DB>_USER·PASSWORD가 있으면)에서 수동 커밋으로 넣고 되돌린다

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlSplitter.h"
#include "ipc/EngineClient.h"
#include "ui/QuerySession.h"
#include "ui/TestDataDialog.h"

#include <QCborArray>
#include <QComboBox>
#include <QFileInfo>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTest>

class TestDataTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroTestDataTest"));
    }

    void labels()
    {
        for (const QString &g : {QStringLiteral("sequence"), QStringLiteral("number"), QStringLiteral("pattern"), QStringLiteral("date"),
                                 QStringLiteral("list"), QStringLiteral("foreign")}) {
            QVERIFY(!TestDataDialog::generatorLabel(g).isEmpty());
            QVERIFY2(!TestDataDialog::optionsHint(g).isEmpty(), qPrintable(g));
        }
        QVERIFY(TestDataDialog::optionsHint(QStringLiteral("email")).isEmpty());
        QCOMPARE(TestDataDialog::generatorLabel(QStringLiteral("someday")), QStringLiteral("someday"));
    }

    void realTables_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("env");
        QTest::addColumn<int>("port");
        QTest::addColumn<QString>("database");
        QTest::newRow("oracle") << int(DbType::Oracle) << QStringLiteral("ORACLE") << 1521 << QStringLiteral("FREEPDB1");
        QTest::newRow("postgres") << int(DbType::PostgreSQL) << QStringLiteral("PG") << 5432 << QStringLiteral("dbaro");
        QTest::newRow("mysql") << int(DbType::MySQL) << QStringLiteral("MYSQL") << 3307 << QStringLiteral("dbaro");
        QTest::newRow("mariadb") << int(DbType::MariaDB) << QStringLiteral("MARIADB") << 3306 << QStringLiteral("dbaro");
    }

    // 실제 DB: emp에 넣을 방법을 고르고, 설정을 고치고, 두 묶음으로 넣고, 스크립트를 만들고 되돌린다
    void realTables()
    {
        QFETCH(int, type);
        QFETCH(QString, env);
        QFETCH(int, port);
        QFETCH(QString, database);
        EngineClient engine;
        ConnectionProfile profile;
        ConnectSpec spec;
        if (!open(DbType(type), env, port, database, &engine, &profile, &spec))
            return;
        QuerySession query(&engine);
        bool done = false, connected = false;
        query.connectTo(spec, profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY(connected);
        query.setAutoCommit(false);
        QTRY_VERIFY(!query.isBusy());

        const bool oracle = DbType(type) == DbType::Oracle;
        auto n = [oracle](const QString &name) { return oracle ? name.toUpper() : name; };
        const QString schema = oracle ? profile.user.toUpper() : DbType(type) == DbType::PostgreSQL ? QStringLiteral("public") : database;

        TestDataDialog dialog(&query, schema, n(QStringLiteral("emp")));
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.setLocale(QStringLiteral("ko"));
        QSignalSpy loaded(&dialog, &TestDataDialog::loaded);
        QSignalSpy previewed(&dialog, &TestDataDialog::previewed);
        dialog.show();
        dialog.start();
        QTRY_VERIFY_WITH_TIMEOUT(dialog.isLoaded(), 60000);
        QCOMPARE(dialog.generatorOf(n(QStringLiteral("emp_id"))), QStringLiteral("sequence"));
        QCOMPARE(dialog.generatorOf(n(QStringLiteral("email"))), QStringLiteral("email"));
        QCOMPARE(dialog.generatorOf(n(QStringLiteral("emp_name"))), QStringLiteral("name"));
        QCOMPARE(dialog.generatorOf(n(QStringLiteral("dept_id"))), QStringLiteral("foreign"));
        QCOMPARE(dialog.generatorOf(n(QStringLiteral("job"))), QStringLiteral("list"));
        QTRY_VERIFY_WITH_TIMEOUT(previewed.count() > 0, 60000);
        QVERIFY2(!dialog.hasErrors(), qPrintable(dialog.statusText()));
        QCOMPARE(dialog.previewTable()->rowCount(), 20);
        QVERIFY(dialog.insertButton()->isEnabled());

        // 틀린 설정: 컬럼을 알리고 넣지 못한다
        int before = int(previewed.count());
        dialog.setOptions(n(QStringLiteral("salary")), QStringLiteral("1..99999999999"));
        QTRY_VERIFY_WITH_TIMEOUT(previewed.count() > before, 30000);
        QVERIFY2(!dialog.errorText(n(QStringLiteral("salary"))).isEmpty(), qPrintable(dialog.statusText()));
        QVERIFY(!dialog.insertButton()->isEnabled());
        // 고치고, 방법을 바꾸고, NULL 비율을 준다
        before = int(previewed.count());
        dialog.setOptions(n(QStringLiteral("salary")), QStringLiteral("3000..9000"));
        dialog.setGenerator(n(QStringLiteral("job")), QStringLiteral("pattern"), QStringLiteral("JOB-{n:4}"));
        dialog.setNullPercent(n(QStringLiteral("updated_on")), 50);
        dialog.setRowCount(700);
        QTRY_VERIFY_WITH_TIMEOUT(previewed.count() > before && dialog.insertButton()->isEnabled(), 30000);
        QVERIFY2(!dialog.hasErrors(), qPrintable(dialog.statusText()));
        const int jobColumn = [&] {
            for (int c = 0; c < dialog.previewTable()->columnCount(); ++c) {
                if (dialog.previewTable()->horizontalHeaderItem(c)->text() == n(QStringLiteral("job")))
                    return c;
            }
            return -1;
        }();
        QVERIFY(jobColumn >= 0);
        QCOMPARE(dialog.previewTable()->item(0, jobColumn)->text(), QStringLiteral("JOB-0001"));

        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            dialog.resize(1180, 760);
            QTest::qWait(150);
            const QFileInfo info(shot);
            QVERIFY(dialog.grab().save(info.path() + u'/' + info.completeBaseName() + u'-' + QString::fromLatin1(QTest::currentDataTag()) +
                                       u'.' + info.suffix()));
        }

        // 넣기: 500행 + 200행 (MainWindow처럼 offset을 옮겨 가며)
        qint64 inserted = 0;
        for (const auto &[offset, count] : {std::pair<qint64, int>{0, 500}, std::pair<qint64, int>{500, 200}}) {
            QCborMap params = dialog.params(QStringLiteral("insert"), offset, count);
            bool finished = false;
            QString failure;
            query.insertTestData(params, [&](const QCborMap &result, const EngineError &error) {
                failure = error.isError() ? error.message : result.value(QStringLiteral("error")).toString();
                inserted += result.value(QStringLiteral("inserted")).toInteger();
                finished = true;
            });
            QTRY_VERIFY_WITH_TIMEOUT(finished, 60000);
            QVERIFY2(failure.isEmpty(), qPrintable(failure));
        }
        QCOMPARE(inserted, 700);
        QVERIFY(query.hasPendingTransaction());

        // 스크립트 3문장
        bool finished = false;
        QStringList statements;
        query.call(QStringLiteral("testData"), dialog.params(QStringLiteral("script"), 700, 3), [&](const QCborMap &result, const EngineError &error) {
            QVERIFY2(!error.isError(), qPrintable(error.message));
            for (const QCborValue &s : result.value(QStringLiteral("statements")).toArray())
                statements << s.toString();
            finished = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(finished, 30000);
        QCOMPARE(statements.size(), 3);
        QVERIFY2(statements[0].startsWith(QStringLiteral("INSERT INTO ")), qPrintable(statements[0]));
        QVERIFY2(statements[0].contains(QStringLiteral("'JOB-0701'")), qPrintable(statements[0]));

        query.rollback();
        QTRY_VERIFY_WITH_TIMEOUT(!query.hasPendingTransaction() && !query.isBusy(), 30000);
    }

private:
    static bool open(DbType type, const QString &env, int port, const QString &database, EngineClient *engine,
                     ConnectionProfile *profile, ConnectSpec *spec)
    {
        const QString user = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_USER").arg(env)));
        if (user.isEmpty()) {
            QTest::qSkip("DBARO_TEST_<DB>_USER and DBARO_TEST_<DB>_PASSWORD are not set", __FILE__, __LINE__);
            return false;
        }
        *profile = ConnectionProfile::create(type);
        profile->id = QStringLiteral("real");
        profile->name = QStringLiteral("real");
        profile->host = QStringLiteral("localhost");
        profile->port = port;
        profile->database = database;
        profile->user = user;
        *spec = ConnectSpec::fromProfile(*profile, qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_PASSWORD").arg(env))), false);
        QString program, error;
        QStringList arguments;
        if (!EngineClient::locateDefault(&program, &arguments, &error)) {
            QTest::qSkip(qPrintable(error), __FILE__, __LINE__);
            return false;
        }
        engine->setCommand(program, arguments);
        return true;
    }
};

QTEST_MAIN(TestDataTest)
#include "TestDataTest.moc"
