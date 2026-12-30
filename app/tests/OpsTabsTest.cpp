// 운영 도구 탭: 파라미터 보기·비교, 통계 정보, 작업(Job).
// - DB 없이: 파라미터 견주기, 바꾸는 문장, 통계 모으는 문장, 작업 문장, 걸린 시간 글
// - 파라미터 탭: DB마다 읽기·거르기·바꾼 것만, 같은 DB끼리 견주면 차이 없음, MySQL ↔ MariaDB 차이와 맞추는 문장
// - 통계 탭: DB마다 통계를 모은 테이블과 모은 적 없는 테이블, 인덱스·컬럼 통계, 모으는 문장
// - 작업 탭: Oracle 스케줄러 작업의 실행 기록, MySQL·MariaDB 이벤트의 다음 실행·정의 열기, pg_cron이 없을 때
// - DB 점검: 찾은 것의 글, 고치는 문장, 리포트(HTML·Markdown). DB마다 점검 탭을 돌려 기본 키 없는 테이블·겹치는 인덱스를 찾고 저장
// - 창: 탭은 창마다 하나씩
// 실제 DB(개발용 docker): DBARO_TEST_{ORACLE,PG,MYSQL,MARIADB}_USER·_PASSWORD가 없는 DB는 건너뛴다.

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/ConnectionStore.h"
#include "core/SensitiveData.h"
#include "ipc/EngineClient.h"
#include "ui/AiDbTools.h"
#include "ui/AppController.h"
#include "ui/HealthCheckTab.h"
#include "ui/JobsTab.h"
#include "ui/MainWindow.h"
#include "ui/MetadataService.h"
#include "ui/ParametersTab.h"
#include "ui/QuerySession.h"
#include "ui/StatisticsTab.h"

#include <QApplication>
#include <QCborArray>
#include <QCborMap>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QTimer>

namespace {

struct TestDb
{
    ConnectionProfile profile;
    ConnectSpec spec;
    QString password;
    QString owner; // Oracle은 사용자, PostgreSQL public, MySQL·MariaDB 데이터베이스
};

QCborMap param(const QString &name, const QString &value, const QString &kind = {}, const QString &changeable = {}, bool isDefault = false)
{
    QCborMap map{{QStringLiteral("name"), name}, {QStringLiteral("value"), value}, {QStringLiteral("isDefault"), isDefault}};
    if (!kind.isEmpty())
        map.insert(QStringLiteral("kind"), kind);
    if (!changeable.isEmpty())
        map.insert(QStringLiteral("changeable"), changeable);
    return map;
}

QCborMap job(const QString &kind, const QString &id, const QString &owner, const QString &name, const QString &action = {})
{
    return {{QStringLiteral("kind"), kind},   {QStringLiteral("id"), id},         {QStringLiteral("owner"), owner},
            {QStringLiteral("name"), name},   {QStringLiteral("action"), action}, {QStringLiteral("database"), QStringLiteral("dbaro")}};
}

} // namespace

class OpsTabsTest : public QObject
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

    QList<ConnectionProfile> profiles() const
    {
        QList<ConnectionProfile> list;
        for (const TestDb &d : m_dbs)
            list << d.profile;
        return list;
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
        for (const QString &statement : statements) {
            done = false;
            session.executeBatch({statement}, false, [&](const QCborMap &result, const EngineError &error) {
                if (error.isError())
                    errors << error.message;
                for (const QCborValue &e : result.value(QStringLiteral("errors")).toArray())
                    errors << e.toMap().value(QStringLiteral("message")).toString();
                done = true;
            });
            if (!QTest::qWaitFor([&] { return done; }, 60000))
                errors << QStringLiteral("timed out");
        }
        session.disconnectFromServer();
        return errors;
    }

    static QString n(DbType type, const QString &name) { return type == DbType::Oracle ? name.toUpper() : name; }

    QStringList drops(const TestDb &d) const
    {
        switch (d.profile.type) {
        case DbType::Oracle:
            return {QStringLiteral("DROP TABLE dbaro_ops_t PURGE"), QStringLiteral("DROP TABLE dbaro_ops_new PURGE"),
                    QStringLiteral("BEGIN DBMS_SCHEDULER.DROP_JOB('DBARO_OPS_JOB', force => TRUE); END;")};
        case DbType::PostgreSQL:
            return {QStringLiteral("DROP TABLE IF EXISTS dbaro_ops_t"), QStringLiteral("DROP TABLE IF EXISTS dbaro_ops_new")};
        default:
            return {QStringLiteral("DROP TABLE IF EXISTS dbaro_ops_t"), QStringLiteral("DROP TABLE IF EXISTS dbaro_ops_new"),
                    QStringLiteral("DROP EVENT IF EXISTS dbaro_ops_ev")};
        }
    }

    ParametersTab::SpecProvider provider() const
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

    static int rowOf(QTableWidget *table, int column, const QString &text)
    {
        for (int r = 0; r < table->rowCount(); ++r) {
            if (table->item(r, column) && table->item(r, column)->text().compare(text, Qt::CaseInsensitive) == 0)
                return r;
        }
        return -1;
    }

    static int headerColumn(QTableWidget *table, const QString &header)
    {
        for (int c = 0; c < table->columnCount(); ++c) {
            if (table->horizontalHeaderItem(c)->text() == header)
                return c;
        }
        return -1;
    }

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroOpsTabsTest"));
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

    // 이름은 대소문자를 가리지 않고, boolean·enum 값도 대소문자를 가리지 않는다
    void compareParameters()
    {
        const QCborArray here{param(QStringLiteral("A"), QStringLiteral("ON"), QStringLiteral("boolean")),
                              param(QStringLiteral("b"), QStringLiteral("1")), param(QStringLiteral("d"), QStringLiteral("x "))};
        const QCborArray there{param(QStringLiteral("a"), QStringLiteral("on"), QStringLiteral("boolean")),
                               param(QStringLiteral("C"), QStringLiteral("x")), param(QStringLiteral("D"), QStringLiteral("X"))};
        const QList<ParametersTab::Row> rows = ParametersTab::compare(here, there);
        QCOMPARE(rows.size(), 4);
        QCOMPARE(rows.at(0).name, QStringLiteral("A"));
        QCOMPARE(rows.at(0).state, ParametersTab::State::Same);
        QCOMPARE(rows.at(1).name, QStringLiteral("b"));
        QCOMPARE(rows.at(1).state, ParametersTab::State::OnlyHere);
        QCOMPARE(rows.at(2).name, QStringLiteral("C"));
        QCOMPARE(rows.at(2).state, ParametersTab::State::OnlyThere);
        QCOMPARE(rows.at(3).state, ParametersTab::State::Different); // 문자열은 대소문자를 가린다
        QVERIFY(ParametersTab::sameValue(param(QStringLiteral("x"), QStringLiteral(" 5 ")), param(QStringLiteral("x"), QStringLiteral("5"))));
    }

    void changeScripts()
    {
        using Change = ParametersTab::Change;
        const QString oracle = ParametersTab::changeScript(
            DbType::Oracle,
            {Change{param(QStringLiteral("open_cursors"), {}, QStringLiteral("integer"), QStringLiteral("immediate")), QStringLiteral("500")},
             Change{param(QStringLiteral("sort_area_size"), {}, QStringLiteral("integer"), QStringLiteral("deferred")), QStringLiteral("65536")},
             Change{param(QStringLiteral("processes"), {}, QStringLiteral("integer"), QStringLiteral("restart")), QStringLiteral("300")},
             Change{param(QStringLiteral("nls_date_format"), {}, QStringLiteral("string"), QStringLiteral("restart")),
                    QStringLiteral("YYYY-MM-DD")},
             Change{param(QStringLiteral("control_files"), {}, QStringLiteral("list"), QStringLiteral("restart")), QStringLiteral("/a.ctl, /b.ctl")},
             Change{param(QStringLiteral("_hidden"), {}, QStringLiteral("boolean"), QStringLiteral("immediate")), QStringLiteral("TRUE")},
             Change{param(QStringLiteral("db_cache_advice"), {}, QStringLiteral("string"), QStringLiteral("immediate")), {}, true}});
        QVERIFY2(oracle.contains(QStringLiteral("ALTER SYSTEM SET open_cursors = 500 SCOPE = BOTH;")), qPrintable(oracle));
        QVERIFY(oracle.contains(QStringLiteral("ALTER SYSTEM SET sort_area_size = 65536 DEFERRED SCOPE = BOTH;")));
        QVERIFY(oracle.contains(QStringLiteral("ALTER SYSTEM SET processes = 300 SCOPE = SPFILE;")));
        QVERIFY(oracle.contains(QStringLiteral("ALTER SYSTEM SET nls_date_format = 'YYYY-MM-DD' SCOPE = SPFILE;")));
        QVERIFY(oracle.contains(QStringLiteral("ALTER SYSTEM SET control_files = '/a.ctl', '/b.ctl' SCOPE = SPFILE;")));
        QVERIFY(oracle.contains(QStringLiteral("ALTER SYSTEM SET \"_hidden\" = TRUE SCOPE = BOTH;")));
        QVERIFY(oracle.contains(QStringLiteral("ALTER SYSTEM RESET db_cache_advice SCOPE = SPFILE;")));

        const QString postgres = ParametersTab::changeScript(
            DbType::PostgreSQL,
            {Change{param(QStringLiteral("work_mem"), {}, QStringLiteral("integer"), QStringLiteral("session")), QStringLiteral("8MB")},
             Change{param(QStringLiteral("shared_buffers"), {}, QStringLiteral("integer"), QStringLiteral("restart")), QStringLiteral("1GB")},
             Change{param(QStringLiteral("search_path"), {}, QStringLiteral("list"), QStringLiteral("session")), QStringLiteral("app, public")},
             Change{param(QStringLiteral("log_line_prefix"), {}, QStringLiteral("string"), QStringLiteral("reload")), QStringLiteral("%m '")},
             Change{param(QStringLiteral("random_page_cost"), {}, QStringLiteral("real"), QStringLiteral("session")), {}, true},
             Change{param(QStringLiteral("block_size"), {}, QStringLiteral("integer"), QStringLiteral("readonly")), QStringLiteral("8192")}});
        QVERIFY2(postgres.contains(QStringLiteral("ALTER SYSTEM SET work_mem = '8MB';")), qPrintable(postgres));
        QVERIFY(postgres.contains(QStringLiteral("ALTER SYSTEM SET shared_buffers = '1GB';")));
        QVERIFY(postgres.contains(QStringLiteral("ALTER SYSTEM SET search_path = app, public;")));
        QVERIFY(postgres.contains(QStringLiteral("ALTER SYSTEM SET log_line_prefix = '%m ''';")));
        QVERIFY(postgres.contains(QStringLiteral("ALTER SYSTEM RESET random_page_cost;")));
        QVERIFY(postgres.contains(QStringLiteral("-- block_size")));
        QVERIFY(!postgres.contains(QStringLiteral("SET block_size")));
        QVERIFY(postgres.trimmed().endsWith(QStringLiteral("SELECT pg_reload_conf();")));

        const QString mysql = ParametersTab::changeScript(
            DbType::MySQL,
            {Change{param(QStringLiteral("max_connections"), {}, QStringLiteral("integer"), QStringLiteral("immediate")), QStringLiteral("300")},
             Change{param(QStringLiteral("innodb_log_file_size"), {}, QStringLiteral("integer"), QStringLiteral("restart")), QStringLiteral("1024")},
             Change{param(QStringLiteral("sql_mode"), {}, QStringLiteral("list"), QStringLiteral("session")), QStringLiteral("STRICT_TRANS_TABLES")},
             Change{param(QStringLiteral("wait_timeout"), {}, QStringLiteral("integer"), QStringLiteral("session")), {}, true}});
        QVERIFY2(mysql.contains(QStringLiteral("SET PERSIST max_connections = 300;")), qPrintable(mysql));
        QVERIFY(mysql.contains(QStringLiteral("SET PERSIST_ONLY innodb_log_file_size = 1024;")));
        QVERIFY(mysql.contains(QStringLiteral("SET PERSIST sql_mode = 'STRICT_TRANS_TABLES';")));
        QVERIFY(mysql.contains(QStringLiteral("SET PERSIST wait_timeout = DEFAULT;")));

        const QString mariadb = ParametersTab::changeScript(
            DbType::MariaDB,
            {Change{param(QStringLiteral("max_connections"), {}, QStringLiteral("integer"), QStringLiteral("immediate")), QStringLiteral("300")},
             Change{param(QStringLiteral("innodb_page_size"), {}, QStringLiteral("integer"), QStringLiteral("restart")), QStringLiteral("16384")}});
        QVERIFY2(mariadb.contains(QStringLiteral("SET GLOBAL max_connections = 300;")), qPrintable(mariadb));
        QVERIFY(mariadb.contains(QStringLiteral("-- innodb_page_size = 16384")));
        QVERIFY(!mariadb.contains(QStringLiteral("SET GLOBAL innodb_page_size")));
    }

    void gatherScripts()
    {
        const QCborMap plain{{QStringLiteral("name"), QStringLiteral("EMP_STAT")}};
        const QCborMap locked{{QStringLiteral("name"), QStringLiteral("Mixed")}, {QStringLiteral("locked"), true}};
        const QString oracle = StatisticsTab::gatherScript(DbType::Oracle, QStringLiteral("APP"), {plain, locked}, false);
        QVERIFY2(oracle.contains(QStringLiteral("DBMS_STATS.GATHER_TABLE_STATS(ownname => 'APP', tabname => 'EMP_STAT', cascade => TRUE);")),
                 qPrintable(oracle));
        QVERIFY(oracle.contains(QStringLiteral("tabname => '\"Mixed\"', cascade => TRUE, force => TRUE);")));
        QCOMPARE(oracle.count(QStringLiteral("\n/")), 2);
        const QString schema = StatisticsTab::gatherScript(DbType::Oracle, QStringLiteral("APP"), {}, true);
        QVERIFY(schema.contains(QStringLiteral("DBMS_STATS.GATHER_SCHEMA_STATS(ownname => 'APP');")));

        const QString postgres = StatisticsTab::gatherScript(DbType::PostgreSQL, QStringLiteral("public"),
                                                             {QCborMap{{QStringLiteral("name"), QStringLiteral("emp_stat")}}, locked}, false);
        QVERIFY2(postgres.contains(QStringLiteral("ANALYZE public.emp_stat;")), qPrintable(postgres));
        QVERIFY(postgres.contains(QStringLiteral("ANALYZE public.\"Mixed\";")));

        QList<QCborMap> many;
        for (int i = 0; i < 25; ++i)
            many << QCborMap{{QStringLiteral("name"), QStringLiteral("t%1").arg(i)}};
        const QString mysql = StatisticsTab::gatherScript(DbType::MySQL, QStringLiteral("app"), many, false);
        QCOMPARE(mysql.count(QStringLiteral("ANALYZE TABLE")), 2); // 20개씩
        QVERIFY2(mysql.contains(QStringLiteral("ANALYZE TABLE app.t0, app.t1,")), qPrintable(mysql));
    }

    void jobScripts()
    {
        const QCborMap scheduler = job(QStringLiteral("scheduler"), QStringLiteral("APP.NIGHTLY"), QStringLiteral("APP"), QStringLiteral("NIGHTLY"));
        QVERIFY(JobsTab::jobScript(DbType::Oracle, scheduler, JobsTab::Action::RunNow)
                    .contains(QStringLiteral("DBMS_SCHEDULER.RUN_JOB(job_name => 'APP.NIGHTLY', use_current_session => FALSE);")));
        QVERIFY(JobsTab::jobScript(DbType::Oracle, scheduler, JobsTab::Action::Disable).contains(QStringLiteral("DBMS_SCHEDULER.DISABLE('APP.NIGHTLY');")));
        QVERIFY(JobsTab::jobScript(DbType::Oracle, scheduler, JobsTab::Action::Drop).contains(QStringLiteral("DBMS_SCHEDULER.DROP_JOB('APP.NIGHTLY');")));

        const QCborMap old = job(QStringLiteral("dbms_job"), QStringLiteral("42"), QStringLiteral("APP"), QStringLiteral("42"));
        const QString broken = JobsTab::jobScript(DbType::Oracle, old, JobsTab::Action::Disable);
        QVERIFY(broken.contains(QStringLiteral("DBMS_JOB.BROKEN(42, TRUE);")));
        QVERIFY(broken.contains(QStringLiteral("COMMIT;")));

        const QCborMap cron = job(QStringLiteral("pg_cron"), QStringLiteral("7"), QStringLiteral("postgres"), QStringLiteral("vacuum"),
                                  QStringLiteral("VACUUM emp_stat"));
        QVERIFY(JobsTab::jobScript(DbType::PostgreSQL, cron, JobsTab::Action::Enable).contains(QStringLiteral("SELECT cron.alter_job(7, active := true);")));
        QVERIFY(JobsTab::jobScript(DbType::PostgreSQL, cron, JobsTab::Action::Drop).contains(QStringLiteral("SELECT cron.unschedule(7);")));
        QVERIFY(JobsTab::jobScript(DbType::PostgreSQL, cron, JobsTab::Action::RunNow).contains(QStringLiteral("VACUUM emp_stat")));

        const QCborMap agent = job(QStringLiteral("pgagent"), QStringLiteral("3"), QStringLiteral("postgres"), QStringLiteral("backup"));
        QVERIFY(JobsTab::jobScript(DbType::PostgreSQL, agent, JobsTab::Action::RunNow).contains(QStringLiteral("SET jobnextrun = now() WHERE jobid = 3;")));

        const QCborMap event = job(QStringLiteral("event"), QStringLiteral("app.purge"), QStringLiteral("app"), QStringLiteral("purge"),
                                   QStringLiteral("DELETE FROM emp_stat"));
        QVERIFY(JobsTab::jobScript(DbType::MySQL, event, JobsTab::Action::Disable).contains(QStringLiteral("ALTER EVENT app.purge DISABLE;")));
        QVERIFY(JobsTab::jobScript(DbType::MariaDB, event, JobsTab::Action::Drop).contains(QStringLiteral("DROP EVENT app.purge;")));
        QVERIFY(JobsTab::jobScript(DbType::MySQL, event, JobsTab::Action::RunNow).contains(QStringLiteral("DELETE FROM emp_stat")));

        QCOMPARE(JobsTab::formatDuration(2.5), QStringLiteral("2.5 s"));
        QCOMPARE(JobsTab::formatDuration(125), QStringLiteral("2 min 5 s"));
        QCOMPARE(JobsTab::formatDuration(7260), QStringLiteral("2 h 1 min"));
    }

    void parametersTab_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("probe"); // 꼭 있는 파라미터
        QTest::newRow("oracle") << int(DbType::Oracle) << QStringLiteral("open_cursors");
        QTest::newRow("postgres") << int(DbType::PostgreSQL) << QStringLiteral("work_mem");
        QTest::newRow("mysql") << int(DbType::MySQL) << QStringLiteral("max_connections");
        QTest::newRow("mariadb") << int(DbType::MariaDB) << QStringLiteral("max_connections");
    }

    void parametersTab()
    {
        QFETCH(int, type);
        QFETCH(QString, probe);
        const TestDb *d = db(DbType(type));
        if (!d)
            QSKIP("this database is not set up");
        ParametersTab tab(&m_engine, d->profile, profiles(), provider());
        tab.start(d->spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);
        QVERIFY2(tab.parameters().size() > 100, qPrintable(tab.statusText()));
        QCOMPARE(tab.table()->rowCount(), tab.parameters().size());
        const int total = tab.visibleRows();
        QCOMPARE(total, tab.table()->rowCount());

        tab.setFilter(probe);
        QVERIFY(tab.visibleRows() >= 1 && tab.visibleRows() < total);
        tab.selectParameter(probe);
        QVERIFY2(tab.detailText()->toPlainText().startsWith(probe), qPrintable(tab.detailText()->toPlainText()));
        QVERIFY(tab.detailText()->toPlainText().contains(QStringLiteral("Value: ")));
        tab.setFilter({});
        tab.setChangedOnly(true);
        QVERIFY2(tab.visibleRows() > 0 && tab.visibleRows() < total, qPrintable(QString::number(tab.visibleRows())));
        tab.setChangedOnly(false);

        // 한 DB: 고른 파라미터를 지금 값으로 두는 문장 (이 연결의 창에)
        QString sql, target;
        connect(&tab, &ParametersTab::openSqlRequested, &tab, [&](const QString &text, const QString &, const QString &id, const QString &) {
            sql = text;
            target = id;
        });
        tab.selectParameter(probe);
        tab.openChangeScript();
        QCOMPARE(target, d->profile.id);
        QVERIFY2(sql.contains(probe), qPrintable(sql));
    }

    // 같은 DB를 다른 연결로 견주면 차이가 없다
    void compareSameDatabase()
    {
        const TestDb *pg = db(DbType::PostgreSQL);
        if (!pg)
            QSKIP("DBARO_TEST_PG_USER is not set");
        ConnectionProfile copy = pg->profile;
        copy.id = QStringLiteral("pg-copy");
        copy.name = QStringLiteral("test-pg-copy");
        QList<ConnectionProfile> list = profiles();
        list << copy;
        ParametersTab tab(&m_engine, pg->profile, list, provider());
        // 같은 계열만 고를 수 있다
        QCOMPARE(tab.compareBox()->count(), 2);
        QCOMPARE(tab.compareBox()->itemData(1).toString(), copy.id);
        tab.start(pg->spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);
        QVERIFY(tab.compareWith(copy.id));
        QTRY_VERIFY_WITH_TIMEOUT(tab.isCompareLoaded(), 60000);
        QStringList different;
        for (const ParametersTab::Row &row : tab.rows()) {
            if (row.state != ParametersTab::State::Same)
                different << row.name + u'=' + row.here.value(QStringLiteral("value")).toString() + u'/'
                                 + row.there.value(QStringLiteral("value")).toString();
        }
        QVERIFY2(different.isEmpty(), qPrintable(different.join(u' ')));
        QVERIFY(!tab.table()->isColumnHidden(2));
        QCOMPARE(tab.table()->horizontalHeaderItem(2)->text(), copy.name);
        QCOMPARE(tab.changedOnlyBox()->text(), QStringLiteral("Differences only"));
        tab.setChangedOnly(true);
        QCOMPARE(tab.visibleRows(), 0);
        QVERIFY2(tab.statusText().startsWith(QStringLiteral("No differences")), qPrintable(tab.statusText()));

        // 다른 것이 없으면 문장도 없다
        int opened = 0;
        connect(&tab, &ParametersTab::openSqlRequested, &tab, [&] { ++opened; });
        tab.openChangeScript(true);
        QCOMPARE(opened, 0);

        QVERIFY(tab.compareWith({}));
        QVERIFY(tab.table()->isColumnHidden(2));
        QCOMPARE(tab.changedOnlyBox()->text(), QStringLiteral("Changed only"));
    }

    // MySQL ↔ MariaDB: 이름이 한쪽에만 있는 것과 값이 다른 것, 맞추는 문장은 바꿀 쪽 연결에
    void compareMySqlWithMariaDb()
    {
        const TestDb *mysql = db(DbType::MySQL);
        const TestDb *mariadb = db(DbType::MariaDB);
        if (!mysql || !mariadb)
            QSKIP("MySQL and MariaDB are not both set up");
        ParametersTab tab(&m_engine, mysql->profile, profiles(), provider());
        tab.start(mysql->spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);
        QVERIFY(tab.compareWith(mariadb->profile.id));
        QTRY_VERIFY_WITH_TIMEOUT(tab.isCompareLoaded(), 60000);
        int different = 0, here = 0, there = 0;
        for (const ParametersTab::Row &row : tab.rows()) {
            different += row.state == ParametersTab::State::Different;
            here += row.state == ParametersTab::State::OnlyHere;
            there += row.state == ParametersTab::State::OnlyThere;
        }
        QVERIFY(different > 0 && here > 0 && there > 0);
        tab.setChangedOnly(true);
        QCOMPARE(tab.visibleRows(), different + here + there);

        QString sql, target;
        connect(&tab, &ParametersTab::openSqlRequested, &tab, [&](const QString &text, const QString &, const QString &id, const QString &) {
            sql = text;
            target = id;
        });
        tab.openChangeScript(true); // 고른 것이 없으면 다른 것 모두
        QCOMPARE(target, mariadb->profile.id);
        QVERIFY2(sql.contains(QStringLiteral("SET GLOBAL ")), qPrintable(sql.left(2000)));
        QVERIFY(sql.contains(QStringLiteral("-- Not on both databases:")));
        tab.openChangeScript(false);
        QCOMPARE(target, mysql->profile.id);
        QVERIFY(sql.contains(QStringLiteral("SET PERSIST")));
    }

    void statisticsTab_data()
    {
        QTest::addColumn<int>("type");
        QTest::newRow("oracle") << int(DbType::Oracle);
        QTest::newRow("postgres") << int(DbType::PostgreSQL);
        QTest::newRow("mysql") << int(DbType::MySQL);
        QTest::newRow("mariadb") << int(DbType::MariaDB);
    }

    void statisticsTab()
    {
        QFETCH(int, type);
        const DbType dbType = DbType(type);
        const TestDb *d = db(dbType);
        if (!d)
            QSKIP("this database is not set up");
        const bool oracle = dbType == DbType::Oracle;
        const QString number = oracle ? QStringLiteral("NUMBER") : QStringLiteral("INT");
        const QString rows = oracle ? QStringLiteral("SELECT LEVEL, MOD(LEVEL, 10) FROM dual CONNECT BY LEVEL <= 100")
                             : dbType == DbType::PostgreSQL
                                 ? QStringLiteral("SELECT g, g % 10 FROM generate_series(1, 100) g")
                                 : QStringLiteral("WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM s WHERE i < 100) SELECT i, i % 10 FROM s");
        const QString gather = oracle ? QStringLiteral("BEGIN DBMS_STATS.GATHER_TABLE_STATS(ownname => USER, tabname => 'DBARO_OPS_T', cascade => TRUE); END;")
                               : dbType == DbType::PostgreSQL ? QStringLiteral("ANALYZE dbaro_ops_t")
                                                              : QStringLiteral("ANALYZE TABLE dbaro_ops_t");
        QCOMPARE(exec(*d, {QStringLiteral("CREATE TABLE dbaro_ops_t (id %1 NOT NULL PRIMARY KEY, grp %1)").arg(number),
                           QStringLiteral("CREATE INDEX dbaro_ops_grp ON dbaro_ops_t (grp)"),
                           QStringLiteral("CREATE TABLE dbaro_ops_new (id %1)").arg(number),
                           QStringLiteral("INSERT INTO dbaro_ops_t (id, grp) %1").arg(rows),
                           QStringLiteral("INSERT INTO dbaro_ops_new (id) VALUES (1)")}),
                 QStringList());
        // PostgreSQL: 넣은 세션의 바뀐 행 수는 그 세션이 끝날 때(또는 1초쯤 뒤) 모인다. 같은 세션에서 바로 ANALYZE하면
        // 그 뒤에 더해져 n_mod_since_analyze가 남는다: 넣는 세션과 모으는 세션을 나눈다
        QTest::qWait(1500);
        QCOMPARE(exec(*d, {gather}), QStringList());

        StatisticsTab tab(&m_engine, d->profile, d->owner);
        QString sql;
        connect(&tab, &StatisticsTab::openSqlRequested, &tab, [&](const QString &text, const QString &) { sql = text; });
        tab.start(d->spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);
        QTRY_VERIFY_WITH_TIMEOUT(tab.schemaBox()->count() > 1, 30000); // 스키마 목록
        QCOMPARE(tab.schemaBox()->currentData().toString(), d->owner);
        QTableWidget *tables = tab.tablesTable();
        const int t = rowOf(tables, 0, n(dbType, QStringLiteral("dbaro_ops_t")));
        const int fresh = rowOf(tables, 0, n(dbType, QStringLiteral("dbaro_ops_new")));
        QVERIFY2(t >= 0 && fresh >= 0, qPrintable(tab.statusText()));
        const int staleColumn = headerColumn(tables, QStringLiteral("Stale"));
        QVERIFY(tables->item(t, staleColumn)->text().isEmpty());
        if (dbType == DbType::Oracle || dbType == DbType::PostgreSQL) {
            QCOMPARE(tables->item(t, 1)->text(), QLocale().toString(100));
            QCOMPARE(tables->item(fresh, staleColumn)->text(), QStringLiteral("Never gathered"));
            tab.setStaleOnly(true);
            QVERIFY(!tables->isRowHidden(fresh));
            QVERIFY(tables->isRowHidden(t));
            QVERIFY(tab.visibleRows() < tables->rowCount());
            tab.openGatherScript(StatisticsTab::Scope::Stale);
            QVERIFY2(sql.contains(n(dbType, QStringLiteral("dbaro_ops_new"))), qPrintable(sql));
            QVERIFY(!sql.contains(n(dbType, QStringLiteral("dbaro_ops_t")) + (oracle ? u'\'' : u';')));
            tab.setStaleOnly(false);
        }

        QString loaded;
        connect(&tab, &StatisticsTab::detailLoaded, &tab, [&](const QString &name) { loaded = name; });
        QVERIFY(tab.selectTable(QStringLiteral("dbaro_ops_t")));
        QTRY_COMPARE_WITH_TIMEOUT(loaded, n(dbType, QStringLiteral("dbaro_ops_t")), 60000);
        QVERIFY2(tab.indexesTable()->rowCount() >= 2, qPrintable(QString::number(tab.indexesTable()->rowCount())));
        QVERIFY(rowOf(tab.indexesTable(), 0, n(dbType, QStringLiteral("dbaro_ops_grp"))) >= 0);
        QCOMPARE(tab.columnsTable()->rowCount(), 2);
        QCOMPARE(tab.columnsTable()->item(0, 0)->text(), n(dbType, QStringLiteral("id")));
        QCOMPARE(tab.detailTabs()->tabText(1), QStringLiteral("Columns (2)"));

        tab.openGatherScript(StatisticsTab::Scope::Selected);
        const QString expected = oracle ? QStringLiteral("tabname => 'DBARO_OPS_T'")
                                 : dbType == DbType::PostgreSQL ? QStringLiteral("ANALYZE public.dbaro_ops_t;")
                                                                : QStringLiteral("ANALYZE TABLE dbaro.dbaro_ops_t;");
        QVERIFY2(sql.contains(expected), qPrintable(sql));

        // 다시 읽어도 고른 테이블이 그대로
        bool reloaded = false;
        connect(&tab, &StatisticsTab::loaded, &tab, [&] { reloaded = true; });
        tab.refresh();
        QTRY_VERIFY_WITH_TIMEOUT(reloaded, 60000);
        QCOMPARE(tables->currentRow() >= 0 ? tables->item(tables->currentRow(), 0)->text() : QString(), n(dbType, QStringLiteral("dbaro_ops_t")));
        exec(*d, drops(*d));
    }

    void jobsTab_data()
    {
        QTest::addColumn<int>("type");
        QTest::newRow("oracle") << int(DbType::Oracle);
        QTest::newRow("postgres") << int(DbType::PostgreSQL);
        QTest::newRow("mysql") << int(DbType::MySQL);
        QTest::newRow("mariadb") << int(DbType::MariaDB);
    }

    void jobsTab()
    {
        QFETCH(int, type);
        const DbType dbType = DbType(type);
        const TestDb *d = db(dbType);
        if (!d)
            QSKIP("this database is not set up");
        QStringList setup;
        if (dbType == DbType::Oracle) {
            setup << QStringLiteral("BEGIN DBMS_SCHEDULER.CREATE_JOB(job_name => 'DBARO_OPS_JOB', job_type => 'PLSQL_BLOCK', "
                                    "job_action => 'BEGIN NULL; END;', repeat_interval => 'FREQ=DAILY;BYHOUR=4;BYMINUTE=0;BYSECOND=0', "
                                    "enabled => TRUE, comments => 'dbaro ops'); END;")
                  << QStringLiteral("BEGIN DBMS_SCHEDULER.RUN_JOB('DBARO_OPS_JOB', use_current_session => TRUE); END;");
        } else if (dbType != DbType::PostgreSQL) {
            setup << QStringLiteral("CREATE EVENT dbaro_ops_ev ON SCHEDULE EVERY 1 DAY STARTS '2030-01-01 04:00:00' ENABLE "
                                    "COMMENT 'dbaro ops' DO DELETE FROM dbaro_ops_t");
        }
        if (!setup.isEmpty())
            QCOMPARE(exec(*d, setup), QStringList());

        JobsTab tab(&m_engine, d->profile);
        QString sql;
        connect(&tab, &JobsTab::openSqlRequested, &tab, [&](const QString &text, const QString &) { sql = text; });
        QStringList edit;
        connect(&tab, &JobsTab::editSourceRequested, &tab,
                [&](const QString &schema, const QString &name, const QString &kind) { edit = {schema, name, kind}; });
        QCOMPARE(tab.systemBox()->isVisibleTo(&tab), dbType == DbType::Oracle);
        tab.start(d->spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);

        if (dbType == DbType::PostgreSQL) {
            // 개발용 PostgreSQL에는 pg_cron·pgAgent가 없다: 없다고 알려 준다
            if (tab.jobs().isEmpty()) {
                QVERIFY(!tab.notes().isEmpty());
                QVERIFY2(tab.statusText().startsWith(QStringLiteral("No jobs.")), qPrintable(tab.statusText()));
            }
            return;
        }

        const QString owner = d->owner;
        const QString name = dbType == DbType::Oracle ? QStringLiteral("DBARO_OPS_JOB") : QStringLiteral("dbaro_ops_ev");
        QVERIFY2(tab.selectJob(owner, name), qPrintable(tab.statusText()));
        QTableWidget *jobs = tab.jobsTable();
        const int row = jobs->currentRow();
        QCOMPARE(jobs->item(row, headerColumn(jobs, QStringLiteral("Comments")))->text(), QStringLiteral("dbaro ops"));
        const QString next = jobs->item(row, headerColumn(jobs, QStringLiteral("Next Run")))->text();
        QVERIFY2(next.endsWith(QStringLiteral("04:00:00")), qPrintable(next));
        QTRY_VERIFY_WITH_TIMEOUT(tab.isRunsLoaded(), 60000);

        if (dbType == DbType::Oracle) {
            QCOMPARE(jobs->item(row, headerColumn(jobs, QStringLiteral("Result")))->text(), QStringLiteral("Succeeded"));
            QVERIFY(tab.runs().size() >= 1);
            QCOMPARE(tab.runsTable()->item(0, 3)->text(), QStringLiteral("Succeeded"));
            QVERIFY(tab.actionText()->toPlainText().contains(QStringLiteral("BEGIN NULL; END;")));
            QVERIFY(!tab.editButton()->isVisibleTo(&tab));
            tab.openScript(JobsTab::Action::Disable);
            QVERIFY2(sql.contains(QStringLiteral("DBMS_SCHEDULER.DISABLE('%1.DBARO_OPS_JOB');").arg(d->owner)), qPrintable(sql));
        } else {
            QCOMPARE(jobs->item(row, headerColumn(jobs, QStringLiteral("State")))->text().toUpper(), QStringLiteral("ENABLED"));
            QVERIFY(tab.actionText()->toPlainText().contains(QStringLiteral("DELETE FROM dbaro_ops_t")));
            QVERIFY(tab.runs().isEmpty()); // 이벤트는 실행 기록을 남기지 않는다
            QVERIFY(!tab.runNotes().isEmpty());
            QVERIFY(tab.editButton()->isEnabled());
            tab.editSelected();
            QCOMPARE(edit, (QStringList{d->owner, name, QStringLiteral("EVENT")}));
            tab.openScript(JobsTab::Action::Enable);
            QVERIFY2(sql.contains(QStringLiteral("ALTER EVENT dbaro.dbaro_ops_ev ENABLE;")), qPrintable(sql));
        }

        // 실패한 것만: 이 작업은 실패하지 않았다
        tab.setFailedOnly(true);
        QVERIFY(jobs->isRowHidden(row));
        tab.setFailedOnly(false);
        tab.setFilter(name);
        QCOMPARE(tab.visibleRows(), 1);
        exec(*d, drops(*d));
    }

    // DB 점검: 찾은 것의 글, 고치는 문장(점검마다 머리 주석, 고칠 문장이 없는 것은 빠짐), 리포트
    void healthCheckTexts()
    {
        QCOMPARE(HealthCheckTab::checksFor(DbType::PostgreSQL).contains(QStringLiteral("dead_rows")), true);
        QCOMPARE(HealthCheckTab::checksFor(DbType::PostgreSQL).contains(QStringLiteral("invalid_objects")), false);
        QCOMPARE(HealthCheckTab::checksFor(DbType::MySQL).contains(QStringLiteral("fk_without_index")), false);
        QCOMPARE(HealthCheckTab::checksFor(DbType::MariaDB).contains(QStringLiteral("disabled")), false);
        QCOMPARE(HealthCheckTab::checksFor(DbType::Oracle).first(), QStringLiteral("invalid_objects"));
        QVERIFY(HealthCheckTab::checksFor(DbType::PostgreSQL).contains(QStringLiteral("xid_wraparound")));
        QVERIFY(!HealthCheckTab::checksFor(DbType::Oracle).contains(QStringLiteral("xid_wraparound")));
        QVERIFY(HealthCheckTab::checksFor(DbType::MariaDB).contains(QStringLiteral("replication")));

        // 백업·복제
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("backups"), QCborMap{{QStringLiteral("reason"), QStringLiteral("never")}}),
                 QStringLiteral("No RMAN database backup is recorded"));
        const QCborMap slot{{QStringLiteral("object"), QStringLiteral("old_replica")}, {QStringLiteral("value"), 16777216},
                            {QStringLiteral("info"), QStringLiteral("-1")}, {QStringLiteral("reason"), QStringLiteral("slot_inactive")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("archive_space"), slot),
                 QStringLiteral("Unused slot holds %1 of WAL, with no limit (max_slot_wal_keep_size = -1)").arg(HealthCheckTab::formatBytes(16777216)));
        const QCborMap lag{{QStringLiteral("object"), QStringLiteral("standby1")}, {QStringLiteral("value"), 600},
                           {QStringLiteral("limit"), 1048576}, {QStringLiteral("reason"), QStringLiteral("lag")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("replication"), lag),
                 QStringLiteral("10 min 0 s behind, %1 of WAL to replay").arg(HealthCheckTab::formatBytes(1048576)));
        const QCborMap stopped{{QStringLiteral("object"), QStringLiteral("db1")}, {QStringLiteral("type"), QStringLiteral("IO Yes / SQL No")},
                               {QStringLiteral("info"), QStringLiteral("Error 'Duplicate entry' on query\nmore")},
                               {QStringLiteral("reason"), QStringLiteral("stopped")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("replication"), stopped),
                 QStringLiteral("Replication is stopped (IO Yes / SQL No): Error 'Duplicate entry' on query"));
        const QCborMap xid{{QStringLiteral("object"), QStringLiteral("app")}, {QStringLiteral("type"), QStringLiteral("DATABASE")},
                           {QStringLiteral("value"), qint64(1100000000)}, {QStringLiteral("limit"), qint64(2147483648LL)},
                           {QStringLiteral("percent"), 51.2}, {QStringLiteral("reason"), QStringLiteral("xid")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("xid_wraparound"), xid),
                 QStringLiteral("%1% of the transaction ID range used (%2 of %3): freeze its oldest tables (vacuumdb --freeze)")
                     .arg(QLocale().toString(51.2, 'f', 1), QLocale().toString(qint64(1100000000)), QLocale().toString(qint64(2147483648LL))));

        const QCborMap fk{{QStringLiteral("severity"), QStringLiteral("warning")}, {QStringLiteral("schema"), QStringLiteral("app")},
                          {QStringLiteral("object"), QStringLiteral("orders")}, {QStringLiteral("name"), QStringLiteral("orders_cust_fk")},
                          {QStringLiteral("columns"), QStringLiteral("customer_id")}, {QStringLiteral("related"), QStringLiteral("customers")},
                          {QStringLiteral("reason"), QStringLiteral("no_index")},
                          {QStringLiteral("fix"), QStringLiteral("CREATE INDEX ON app.orders (customer_id);")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("fk_without_index"), fk), QStringLiteral("No index on (customer_id), references customers"));
        const QCborMap seq{{QStringLiteral("severity"), QStringLiteral("error")}, {QStringLiteral("object"), QStringLiteral("ORDER_SEQ")},
                           {QStringLiteral("value"), 97}, {QStringLiteral("limit"), 100}, {QStringLiteral("percent"), 96.9},
                           {QStringLiteral("reason"), QStringLiteral("sequence")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("sequence_limit"), seq), QStringLiteral("96.9% used: 97 of 100"));
        const QCborMap job{{QStringLiteral("severity"), QStringLiteral("error")}, {QStringLiteral("object"), QStringLiteral("NIGHTLY")},
                           {QStringLiteral("reason"), QStringLiteral("failed")}, {QStringLiteral("related"), QStringLiteral("2026-12-01 03:00:00")},
                           {QStringLiteral("info"), QStringLiteral("ORA-01652: unable to extend temp segment\nORA-06512: at line 3")}};
        QString tip;
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("failed_jobs"), job, &tip),
                 QStringLiteral("Last run failed (2026-12-01 03:00:00): ORA-01652: unable to extend temp segment"));
        QVERIFY(tip.contains(QStringLiteral("ORA-06512")));
        const QCborMap pk{{QStringLiteral("severity"), QStringLiteral("info")}, {QStringLiteral("object"), QStringLiteral("logs")},
                          {QStringLiteral("value"), 1200}, {QStringLiteral("related"), QStringLiteral("logs_uk")},
                          {QStringLiteral("reason"), QStringLiteral("unique_index")}};
        QCOMPARE(HealthCheckTab::detailText(QStringLiteral("no_primary_key"), pk),
                 QStringLiteral("No primary key, but unique index logs_uk, about %1 rows").arg(QLocale().toString(1200)));
        const QCborMap setting{{QStringLiteral("severity"), QStringLiteral("warning")}, {QStringLiteral("object"), QStringLiteral("autovacuum")},
                               {QStringLiteral("info"), QStringLiteral("off")}, {QStringLiteral("related"), QStringLiteral("on")},
                               {QStringLiteral("reason"), QStringLiteral("autovacuum_off")},
                               {QStringLiteral("fix"), QStringLiteral("ALTER SYSTEM SET autovacuum = on;\nSELECT pg_reload_conf();")}};

        const QString script = HealthCheckTab::fixScript(DbType::PostgreSQL, {{QStringLiteral("fk_without_index"), fk},
                                                                             {QStringLiteral("no_primary_key"), pk},
                                                                             {QStringLiteral("risky_settings"), setting}});
        QVERIFY2(script.contains(QStringLiteral("-- == Foreign keys without an index ==")), qPrintable(script));
        QVERIFY(script.contains(QStringLiteral("-- orders (orders_cust_fk): No index on (customer_id), references customers\nCREATE INDEX ON app.orders (customer_id);")));
        QVERIFY(script.contains(QStringLiteral("SELECT pg_reload_conf();")));
        QVERIFY(!script.contains(QStringLiteral("Tables without a primary key"))); // 고칠 문장이 없다
        QCOMPARE(HealthCheckTab::fixScript(DbType::PostgreSQL, {{QStringLiteral("no_primary_key"), pk}}), QString());

        HealthCheckTab::ReportInfo info{QStringLiteral("dev <test>"), QStringLiteral("PostgreSQL"), QStringLiteral("app"),
                                        QDateTime(QDate(2026, 12, 21), QTime(9, 30))};
        const QCborArray results{
            QCborMap{{QStringLiteral("id"), QStringLiteral("fk_without_index")}, {QStringLiteral("applicable"), true},
                     {QStringLiteral("items"), QCborArray{fk}}, {QStringLiteral("notes"), QCborArray{}}},
            QCborMap{{QStringLiteral("id"), QStringLiteral("no_primary_key")}, {QStringLiteral("applicable"), true},
                     {QStringLiteral("items"), QCborArray{}}, {QStringLiteral("notes"), QCborArray{}}},
            QCborMap{{QStringLiteral("id"), QStringLiteral("invalid_objects")}, {QStringLiteral("applicable"), false},
                     {QStringLiteral("notes"), QCborArray{QStringLiteral("Only Oracle and Tibero keep invalid objects.")}}},
            QCborMap{{QStringLiteral("id"), QStringLiteral("stale_statistics")}, {QStringLiteral("applicable"), true},
                     {QStringLiteral("error"), QStringLiteral("permission denied")}}};
        const QString html = HealthCheckTab::reportHtml(info, results);
        QVERIFY(html.startsWith(QStringLiteral("<!DOCTYPE html>")));
        QVERIFY(html.contains(QStringLiteral("dev &lt;test&gt;")));
        QVERIFY(html.contains(QStringLiteral("<h2 id=\"fk_without_index\">Foreign keys without an index</h2>")));
        QVERIFY(html.contains(QStringLiteral("1 warning")));
        QVERIFY(html.contains(QStringLiteral("Not applicable")));
        QVERIFY(html.contains(QStringLiteral("Failed: permission denied")));
        QVERIFY(html.contains(QStringLiteral("Nothing found.")));
        QVERIFY(html.contains(QStringLiteral("CREATE INDEX ON app.orders (customer_id);")));
        QVERIFY(!html.contains(QStringLiteral("<h2 id=\"invalid_objects\">")));
        const QString md = HealthCheckTab::reportMarkdown(info, results);
        QVERIFY(md.startsWith(QStringLiteral("# DB Health Check")));
        QVERIFY(md.contains(QStringLiteral("| Foreign keys without an index | 1 warning(s) |")));
        QVERIFY(md.contains(QStringLiteral("| Warning | app | orders | orders_cust_fk | No index on (customer_id), references customers |")));
        QVERIFY(md.contains(QStringLiteral("```sql\n-- Fixes from the DB health check.")));
    }

    void healthCheckTab_data()
    {
        QTest::addColumn<int>("type");
        QTest::newRow("oracle") << int(DbType::Oracle);
        QTest::newRow("postgres") << int(DbType::PostgreSQL);
        QTest::newRow("mysql") << int(DbType::MySQL);
        QTest::newRow("mariadb") << int(DbType::MariaDB);
    }

    // 점검 탭: 모든 점검이 오류 없이 돌고, 기본 키 없는 테이블과 겹치는 인덱스를 찾아 고치는 문장·리포트에 담는다
    void healthCheckTab()
    {
        QFETCH(int, type);
        const DbType dbType = DbType(type);
        const TestDb *d = db(dbType);
        if (!d)
            QSKIP("this database is not set up");
        const QString number = dbType == DbType::Oracle ? QStringLiteral("NUMBER") : QStringLiteral("INT");
        exec(*d, drops(*d));
        QCOMPARE(exec(*d, {QStringLiteral("CREATE TABLE dbaro_ops_t (id %1 NOT NULL PRIMARY KEY, grp %1)").arg(number),
                           QStringLiteral("CREATE INDEX dbaro_ops_grp ON dbaro_ops_t (grp)"),
                           QStringLiteral("CREATE INDEX dbaro_ops_grp2 ON dbaro_ops_t (grp, id)"),
                           QStringLiteral("CREATE TABLE dbaro_ops_new (id %1)").arg(number)}),
                 QStringList());

        HealthCheckTab tab(&m_engine, d->profile, d->owner);
        QString sql;
        connect(&tab, &HealthCheckTab::openSqlRequested, &tab, [&](const QString &text, const QString &) { sql = text; });
        QSignalSpy opened(&tab, &HealthCheckTab::openRequested);
        tab.start(d->spec);
        QVERIFY(tab.isRunning());
        QTRY_VERIFY_WITH_TIMEOUT(tab.isFinished(), 180000);
        QVERIFY(!tab.isRunning());
        const QStringList order = HealthCheckTab::checksFor(dbType);
        QCOMPARE(tab.results().size(), order.size());
        for (const QCborValue &value : tab.results()) {
            const QCborMap result = value.toMap();
            QVERIFY2(result.value(QStringLiteral("error")).toString().isEmpty(),
                     qPrintable(result.value(QStringLiteral("id")).toString() + u": " + result.value(QStringLiteral("error")).toString()));
        }
        QVERIFY2(tab.statusText().startsWith(QStringLiteral("Checked ")), qPrintable(tab.statusText()));
        QTRY_VERIFY_WITH_TIMEOUT(tab.schemaBox()->count() > 1, 30000);
        QCOMPARE(tab.schemaBox()->currentData().toString(), d->owner);
        // 이 DB에서 할 수 없는 점검은 목록에서 감춘다
        for (int r = 0; r < order.size(); ++r) {
            const bool applicable = tab.result(order.at(r)).value(QStringLiteral("applicable")).toBool(true);
            QCOMPARE(tab.checksTable()->isRowHidden(r), !applicable);
        }

        QVERIFY(tab.selectCheck(QStringLiteral("no_primary_key")));
        QTableWidget *items = tab.itemsTable();
        const int noKey = rowOf(items, 2, n(dbType, QStringLiteral("dbaro_ops_new")));
        QVERIFY2(noKey >= 0, qPrintable(QString::number(items->rowCount())));
        QCOMPARE(rowOf(items, 2, n(dbType, QStringLiteral("dbaro_ops_t"))), -1);
        tab.activateItem(noKey);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first().at(0).toString(), QStringLiteral("no_primary_key"));
        QCOMPARE(opened.first().at(1).value<QCborMap>().value(QStringLiteral("object")).toString(), n(dbType, QStringLiteral("dbaro_ops_new")));

        QVERIFY(tab.selectCheck(QStringLiteral("duplicate_index")));
        const int dup = rowOf(items, 3, n(dbType, QStringLiteral("dbaro_ops_grp")));
        QVERIFY2(dup >= 0, qPrintable(QString::number(items->rowCount())));
        QVERIFY(items->item(dup, 4)->text().contains(n(dbType, QStringLiteral("dbaro_ops_grp2"))));
        items->selectRow(dup);
        tab.openFixScript(true);
        const QString drop = dbType == DbType::Oracle       ? QStringLiteral("DROP INDEX DBARO_OPS_GRP;")
                             : dbType == DbType::PostgreSQL ? QStringLiteral("DROP INDEX public.dbaro_ops_grp;")
                                                            : QStringLiteral("ALTER TABLE `dbaro`.`dbaro_ops_t` DROP INDEX `dbaro_ops_grp`;");
        QVERIFY2(sql.contains(drop) || sql.contains(QStringLiteral("DROP INDEX %1.DBARO_OPS_GRP;").arg(d->owner)), qPrintable(sql));
        sql.clear();
        tab.openAllFixes();
        QVERIFY2(sql.contains(QStringLiteral("-- == Redundant indexes ==")), qPrintable(sql));

        QTemporaryDir dir;
        QVERIFY(tab.saveReport(dir.filePath(QStringLiteral("report.html"))));
        QVERIFY(tab.saveReport(dir.filePath(QStringLiteral("report.md"))));
        QFile html(dir.filePath(QStringLiteral("report.html")));
        QVERIFY(html.open(QIODevice::ReadOnly));
        const QString page = QString::fromUtf8(html.readAll());
        QVERIFY(page.contains(QStringLiteral("Tables without a primary key")));
        QVERIFY(page.contains(n(dbType, QStringLiteral("dbaro_ops_new"))));
        QVERIFY(page.contains(d->profile.name));
        QFile markdown(dir.filePath(QStringLiteral("report.md")));
        QVERIFY(markdown.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(markdown.readAll()).startsWith(QStringLiteral("# DB Health Check")));

        // Ask AI: 결과와 고치는 문장을 줄여 넣은 질문
        auto *askAi = tab.findChild<QPushButton *>(QStringLiteral("healthCheckAskAi"));
        QVERIFY(askAi && askAi->isEnabled());
        QSignalSpy asked(&tab, &HealthCheckTab::askAiRequested);
        askAi->click();
        QCOMPARE(asked.size(), 1);
        const QString question = asked.first().at(0).toString();
        QVERIFY2(question.contains(d->owner) && question.contains(QStringLiteral("no_primary_key"))
                     && question.contains(n(dbType, QStringLiteral("dbaro_ops_new"))) && question.contains(QStringLiteral("propose_sql")),
                 qPrintable(question.left(2000)));

        // 고치고 다시 점검하면 사라진다
        exec(*d, {dbType == DbType::MySQL || dbType == DbType::MariaDB ? QStringLiteral("ALTER TABLE dbaro_ops_t DROP INDEX dbaro_ops_grp")
                                                                         : QStringLiteral("DROP INDEX dbaro_ops_grp")});
        bool again = false;
        connect(&tab, &HealthCheckTab::finished, &tab, [&] { again = true; });
        tab.run();
        QTRY_VERIFY_WITH_TIMEOUT(again, 180000);
        QCOMPARE(tab.currentCheck(), QStringLiteral("duplicate_index"));
        QCOMPARE(rowOf(items, 3, n(dbType, QStringLiteral("dbaro_ops_grp"))), -1);
        exec(*d, drops(*d));
    }

    void aiDiagnostics_data() { healthCheckTab_data(); }

    // AI 도우미의 진단 도구: 실제 DB에서 엔진 메서드를 불러 글로 돌려준다 (모두 읽기만)
    void aiDiagnostics()
    {
        QFETCH(int, type);
        const DbType dbType = DbType(type);
        const TestDb *d = db(dbType);
        if (!d)
            QSKIP("this database is not set up");
        const bool oracle = dbType == DbType::Oracle;
        exec(*d, drops(*d));
        QCOMPARE(exec(*d, {QStringLiteral("CREATE TABLE dbaro_ops_new (id %1, name VARCHAR(30))").arg(oracle ? "NUMBER" : "INT"),
                           QStringLiteral("INSERT INTO dbaro_ops_new VALUES (1, 'a')")}),
                 QStringList());

        MetadataService metadata(&m_engine);
        metadata.setProfiles({d->profile});
        metadata.setSpecProvider([d](const ConnectionProfile &, ConnectSpec *spec, bool) {
            *spec = d->spec;
            return true;
        });
        AiDbTools::Context context;
        context.engine = &m_engine;
        context.metadata = &metadata;
        context.metadataId = [d] { return d->profile.id; };
        context.currentSchema = [d] { return d->owner; };
        context.connectSpec = [d](ConnectSpec *spec) {
            *spec = d->spec;
            return true;
        };
        context.profile = [d] { return d->profile; };
        AiDbTools::Context::QueryPolicy policy{20, true, true, SensitiveData::defaultPatterns()};
        context.policy = [&policy] { return policy; };
        context.approve = [](const QString &, QString *) { return true; };
        AiDbTools tools(context);
        auto run = [&tools](const QString &name, const QJsonObject &input = {}) {
            bool finished = false, isError = false;
            QString text;
            tools.run(name, input, [&](const QString &result, bool error) {
                text = result;
                isError = error;
                finished = true;
            });
            if (!QTest::qWaitFor([&] { return finished; }, 180000))
                return QStringLiteral("TIMEOUT %1").arg(name);
            if (qEnvironmentVariableIsSet("DBARO_TEST_SHOW_AI")) // 모델이 받는 글을 눈으로 볼 때
                qInfo().noquote() << "=====" << name << QJsonDocument(input).toJson(QJsonDocument::Compact) << "\n" << text;
            return isError ? QStringLiteral("ERROR %1: %2").arg(name, text) : text;
        };
        auto ok = [](const QString &text) { return !text.startsWith(QLatin1String("ERROR")) && !text.startsWith(QLatin1String("TIMEOUT")); };

        QString text = run(QStringLiteral("health_check"), QJsonObject{{"checks", QJsonArray{"no_primary_key"}}});
        QVERIFY2(ok(text) && text.contains(n(dbType, QStringLiteral("dbaro_ops_new"))), qPrintable(text));
        QVERIFY2(text.startsWith(QStringLiteral("Health check of %1:").arg(d->owner)), qPrintable(text));

        text = run(QStringLiteral("list_sessions"), QJsonObject{{"active_only", false}});
        QVERIFY2(ok(text) && text.contains(QStringLiteral("user session(s)")), qPrintable(text));
        text = run(QStringLiteral("lock_waits"));
        QVERIFY2(ok(text) && (text.contains(QStringLiteral("lock wait(s)")) || text.contains(QStringLiteral("Lock waits are not known"))), qPrintable(text));

        text = run(QStringLiteral("top_sql"), QJsonObject{{"limit", 5}});
        if (oracle || dbType == DbType::PostgreSQL)
            QVERIFY2(ok(text) && (text.contains(QStringLiteral("ordered by")) || text.contains(QStringLiteral("not available"))), qPrintable(text));
        else // 테스트 계정은 performance_schema를 읽을 수 없다: 필요한 권한을 알려 준다
            QVERIFY2(ok(text) || text.contains(QStringLiteral("SELECT on performance_schema.*")), qPrintable(text));
        if (oracle) {
            const QRegularExpressionMatch id = QRegularExpression(QStringLiteral("sql_id (\\w+)")).match(text);
            QVERIFY2(id.hasMatch(), qPrintable(text));
            text = run(QStringLiteral("sql_plan"), QJsonObject{{"sql_id", id.captured(1)}});
            QVERIFY2(ok(text) && text.contains(QStringLiteral("Plan hash value")), qPrintable(text));
        } else {
            text = run(QStringLiteral("sql_plan"),
                       QJsonObject{{"sql", dbType == DbType::PostgreSQL ? "SELECT * FROM dbaro_ops_new WHERE id = $1" : "SELECT * FROM dbaro_ops_new WHERE id = 1"}});
            QVERIFY2(ok(text) && text.contains(QStringLiteral("dbaro_ops_new")), qPrintable(text));
        }

        text = run(QStringLiteral("table_stats"));
        QVERIFY2(ok(text) && text.contains(QStringLiteral("Statistics of")), qPrintable(text));
        text = run(QStringLiteral("table_stats"), QJsonObject{{"table", "dbaro_ops_new"}});
        QVERIFY2(ok(text) && text.contains(QStringLiteral("Columns (2)")), qPrintable(text));

        const QString parameter = oracle ? QStringLiteral("optimizer_mode")
                                  : dbType == DbType::PostgreSQL ? QStringLiteral("work_mem")
                                                                 : QStringLiteral("innodb_buffer_pool_size");
        text = run(QStringLiteral("list_parameters"), QJsonObject{{"filter", parameter}});
        QVERIFY2(ok(text) && text.contains(QStringLiteral("- %1 = ").arg(parameter), Qt::CaseInsensitive), qPrintable(text));
        text = run(QStringLiteral("space_usage"));
        QVERIFY2(ok(text), qPrintable(text));
        text = run(QStringLiteral("list_jobs"));
        QVERIFY2(ok(text) && text.contains(QStringLiteral("job(s)")), qPrintable(text));

        // 개인 정보: 이름을 바꾼 컬럼과 글 속의 전화번호를 가린다. 같은 값은 같은 번호, NULL은 그대로
        const QString from = dbType == DbType::PostgreSQL ? QString() : QStringLiteral(" FROM dual");
        const QString people = QStringLiteral("SELECT id, tel_no AS contact, memo FROM (SELECT 1 id, '777' tel_no, 'call 010-1234-5678' memo%1 UNION ALL "
                                              "SELECT 2, '888', 'none'%1 UNION ALL SELECT 3, '777', 'x'%1 UNION ALL SELECT 4, NULL, 'y'%1) t ORDER BY id").arg(from);
        text = run(QStringLiteral("run_query"), QJsonObject{{"sql", people}});
        QVERIFY2(ok(text) && !text.contains(QStringLiteral("777")) && !text.contains(QStringLiteral("5678")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("1 | [masked 1] | call [masked]\n2 | [masked 2] | none\n3 | [masked 1] | x\n4 | NULL | y")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("4 personal value(s) masked")) && text.contains(QStringLiteral("masked columns: contact"), Qt::CaseInsensitive), qPrintable(text));
        policy.maskPersonal = false;
        text = run(QStringLiteral("run_query"), QJsonObject{{"sql", people}});
        QVERIFY2(ok(text) && text.contains(QStringLiteral("1 | 777 | call 010-1234-5678")) && !text.contains(QStringLiteral("masked")), qPrintable(text));
        {
            // AI 설정에서 값 보내기를 껐으면 --no-rows 없이 등록한 Claude Code도 컬럼 이름과 행 수만
            const QString key = QStringLiteral("ai/sendRows");
            QSettings().setValue(key, false);
            const auto restore = qScopeGuard([&] { QSettings().remove(key); });
            const AiDbTools::Context::QueryPolicy masked = policy;
            policy = AiDbTools::claudeCodePolicy(100, true);
            text = run(QStringLiteral("run_query"), QJsonObject{{"sql", people}});
            policy = masked;
            QVERIFY2(ok(text) && text.contains(QStringLiteral("4 row(s)")) && text.contains(QStringLiteral("contact"), Qt::CaseInsensitive)
                         && text.contains(QStringLiteral("Row values are not shared")),
                     qPrintable(text));
            QVERIFY2(!text.contains(QStringLiteral("777")) && !text.contains(QStringLiteral("masked")) && !text.contains(QStringLiteral("none")), qPrintable(text));
        }
        policy.maskPersonal = true;
        policy.sensitiveColumns = {QStringLiteral("NAME")};
        text = run(QStringLiteral("describe_table"), QJsonObject{{"table", "dbaro_ops_new"}});
        QVERIFY2(ok(text) && text.count(QStringLiteral("[values masked]")) == 1, qPrintable(text));
        tools.disconnectSession();
        exec(*d, drops(*d));
    }

    // 창: 파라미터·통계·작업·점검 탭은 창마다 하나씩
    void mainWindowOpensOneOfEach()
    {
        const TestDb *pg = db(DbType::PostgreSQL);
        if (!pg)
            QSKIP("DBARO_TEST_PG_USER is not set");
        ConnectionStore seed;
        seed.setProfiles({pg->profile});
        QVERIFY(seed.save());
        QTimer answer;
        answer.setInterval(50);
        connect(&answer, &QTimer::timeout, this, [&] {
            QWidget *modal = QApplication::activeModalWidget();
            if (auto *input = qobject_cast<QInputDialog *>(modal)) {
                input->setTextValue(pg->password);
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
            MainWindow *window = app.openConnection(pg->profile.id);
            QVERIFY(window);
            ParametersTab *parameters = window->openParameters();
            QVERIFY(parameters);
            QTRY_VERIFY_WITH_TIMEOUT(parameters->isLoaded(), 60000);
            QCOMPARE(window->openParameters(), parameters);
            StatisticsTab *statistics = window->openStatistics();
            QVERIFY(statistics);
            QCOMPARE(statistics->schema(), QStringLiteral("public"));
            QTRY_VERIFY_WITH_TIMEOUT(statistics->isLoaded(), 60000);
            QCOMPARE(window->openStatistics(QStringLiteral("public"), QStringLiteral("dbaro_nothing")), statistics);
            JobsTab *jobs = window->openJobs();
            QVERIFY(jobs);
            QTRY_VERIFY_WITH_TIMEOUT(jobs->isLoaded(), 60000);
            QCOMPARE(window->openJobs(), jobs);
            HealthCheckTab *check = window->openHealthCheck();
            QVERIFY(check);
            QCOMPARE(check->schema(), QStringLiteral("public"));
            QTRY_VERIFY_WITH_TIMEOUT(check->isFinished(), 180000);
            QCOMPARE(window->openHealthCheck(), check);
        }
        answer.stop();
        QFile::remove(seed.filePath());
    }
};

QTEST_MAIN(OpsTabsTest)
#include "OpsTabsTest.moc"
