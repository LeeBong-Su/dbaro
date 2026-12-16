// 사용자·권한: GRANT 문장 만들기(DBMS별), 권한 주기 창, 사용자·권한 탭과 테이블 상세의 권한 페이지.
// 실제 DB(DBARO_TEST_<DB>_USER·PASSWORD가 있으면)에서 앱 사용자로 읽는다 (권한이 모자라면 자기만).

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/SqlDialect.h"
#include "ipc/EngineClient.h"
#include "ui/MetadataService.h"
#include "ui/QuerySession.h"
#include "ui/TableDetailTab.h"
#include "ui/UsersTab.h"

#include <QCheckBox>
#include <QFileInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>

class UsersTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroUsersTest"));
    }

    void buildGrants()
    {
        GrantDialog::Request r;
        r.objects = {QStringLiteral("HR.EMP"), QStringLiteral(" HR.DEPT; "), QStringLiteral("HR.*"), QString()};
        r.privileges = {QStringLiteral("SELECT"), QStringLiteral("UPDATE")};
        r.grantOption = true;
        r.roles = {QStringLiteral("APP_READ")};
        r.adminOption = true;
        r.system = {QStringLiteral("CREATE SESSION"), QStringLiteral("CREATE VIEW")};
        // Oracle: 객체마다, 스키마 전체(*)는 없다. 시스템 권한은 하나씩
        QCOMPARE(GrantDialog::build(DbType::Oracle, QStringLiteral("SCOTT"), r),
                 (QStringList{QStringLiteral("GRANT SELECT, UPDATE ON HR.EMP TO SCOTT WITH GRANT OPTION"),
                              QStringLiteral("GRANT SELECT, UPDATE ON HR.DEPT TO SCOTT WITH GRANT OPTION"),
                              QStringLiteral("GRANT APP_READ TO SCOTT WITH ADMIN OPTION"),
                              QStringLiteral("GRANT CREATE SESSION TO SCOTT WITH ADMIN OPTION"),
                              QStringLiteral("GRANT CREATE VIEW TO SCOTT WITH ADMIN OPTION")}));

        // PostgreSQL: schema.* 는 ALL TABLES IN SCHEMA, 스키마 이름만 쓰면 USAGE·CREATE, 롤 속성은 ALTER ROLE
        GrantDialog::Request p;
        p.objects = {QStringLiteral("public.emp"), QStringLiteral("sales.*"), QStringLiteral("audit")};
        p.privileges = {QStringLiteral("SELECT"), QStringLiteral("USAGE")};
        p.roles = {QStringLiteral("readers")};
        p.system = {QStringLiteral("LOGIN"), QStringLiteral("CREATEDB")};
        QCOMPARE(GrantDialog::build(DbType::PostgreSQL, QStringLiteral("app"), p),
                 (QStringList{QStringLiteral("GRANT USAGE ON SCHEMA public TO app"), QStringLiteral("GRANT SELECT ON TABLE public.emp TO app"),
                              QStringLiteral("GRANT USAGE ON SCHEMA sales TO app"),
                              QStringLiteral("GRANT SELECT ON ALL TABLES IN SCHEMA sales TO app"),
                              QStringLiteral("GRANT USAGE ON SCHEMA audit TO app"), QStringLiteral("GRANT readers TO app"),
                              QStringLiteral("ALTER ROLE app WITH LOGIN CREATEDB")}));

        // MySQL: db.* 그대로, 전역 권한은 ON *.*
        GrantDialog::Request m;
        m.objects = {QStringLiteral("shop.*"), QStringLiteral("shop.orders")};
        m.privileges = {QStringLiteral("SELECT"), QStringLiteral("SHOW VIEW")};
        m.roles = {QStringLiteral("'reader'@'%'")};
        m.system = {QStringLiteral("PROCESS")};
        QCOMPARE(GrantDialog::build(DbType::MySQL, QStringLiteral("'app'@'%'"), m),
                 (QStringList{QStringLiteral("GRANT SELECT, SHOW VIEW ON shop.* TO 'app'@'%'"),
                              QStringLiteral("GRANT SELECT, SHOW VIEW ON shop.orders TO 'app'@'%'"),
                              QStringLiteral("GRANT 'reader'@'%' TO 'app'@'%'"), QStringLiteral("GRANT PROCESS ON *.* TO 'app'@'%'")}));
        // 권한을 고르지 않으면 객체만으로는 아무것도
        GrantDialog::Request none;
        none.objects = {QStringLiteral("t")};
        QVERIFY(GrantDialog::build(DbType::MariaDB, QStringLiteral("'a'@'%'"), none).isEmpty());
    }

    void grantDialog()
    {
        GrantDialog dialog(DbType::Oracle, QStringLiteral("SCOTT"), QStringLiteral("SCOTT"),
                           {QStringLiteral("APP_READ"), QStringLiteral("CONNECT")});
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        auto *ok = dialog.findChild<QPushButton *>(QStringLiteral("grantOpen"));
        QVERIFY(ok);
        QVERIFY(!ok->isEnabled());
        QCOMPARE(dialog.roleList()->count(), 2);
        QVERIFY(dialog.systemList()->count() >= 10);
        dialog.objectsEdit()->setPlainText(QStringLiteral("HR.EMP"));
        dialog.check(dialog.privilegeList(), QStringLiteral("select"));
        dialog.check(dialog.roleList(), QStringLiteral("APP_READ"));
        dialog.check(dialog.systemList(), QStringLiteral("CREATE SESSION"));
        QVERIFY(ok->isEnabled());
        QCOMPARE(dialog.statements(), (QStringList{QStringLiteral("GRANT SELECT ON HR.EMP TO SCOTT"), QStringLiteral("GRANT APP_READ TO SCOTT"),
                                                   QStringLiteral("GRANT CREATE SESSION TO SCOTT")}));
        auto *preview = dialog.findChild<QPlainTextEdit *>(QStringLiteral("grantPreview"));
        QVERIFY(preview->toPlainText().endsWith(QStringLiteral("GRANT CREATE SESSION TO SCOTT;")));
    }

    void realUsers_data()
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

    // 앱 사용자로 사용자·권한 탭을 연다: 목록, 자기 권한, 스크립트, REVOKE·GRANT 문장, 잠그기·지우기 틀
    void realUsers()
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
        const bool oracle = DbType(type) == DbType::Oracle;
        const bool pg = DbType(type) == DbType::PostgreSQL;
        const bool mysql = !oracle && !pg;

        UsersTab tab(&engine, profile);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1280, 720);
        tab.show();
        QSignalSpy loaded(&tab, &UsersTab::loaded);
        QSignalSpy details(&tab, &UsersTab::detailsLoaded);
        QStringList opened;
        connect(&tab, &UsersTab::openSqlRequested, &tab, [&opened](const QString &sql, const QString &) { opened << sql; });
        tab.start(spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.isLoaded(), 60000);
        QVERIFY2(!tab.statusText().startsWith(QStringLiteral("Could not")), qPrintable(tab.statusText()));
        // MySQL·MariaDB 앱 사용자는 mysql.user를 못 읽는다: 자기만, 까닭을 알린다
        QCOMPARE(tab.isFull(), !mysql);
        if (mysql)
            QVERIFY2(tab.statusText().contains(QStringLiteral("mysql.user")), qPrintable(tab.statusText()));
        QVERIFY(tab.principalsTable()->rowCount() >= 1);

        // 처음에는 접속한 사용자를 고르고 권한을 읽는다
        const QString me = oracle ? profile.user.toUpper() : profile.user;
        QVERIFY2(tab.selectedName().startsWith(me, Qt::CaseInsensitive), qPrintable(tab.selectedName()));
        QTRY_VERIFY_WITH_TIMEOUT(details.count() > 0, 60000);
        const QCborMap info = tab.details();
        QVERIFY2(!info.isEmpty(), qPrintable(tab.detailTitle()));
        QVERIFY(tab.grantButton()->isEnabled());
        const QString script = tab.scriptView()->toPlainText();
        QVERIFY2(script.contains(pg ? QStringLiteral("CREATE ROLE") : QStringLiteral("CREATE USER")), qPrintable(script));
        QVERIFY(script.contains(QStringLiteral("change_me")));
        if (oracle) {
            // init.sh: SELECT_CATALOG_ROLE, CREATE VIEW
            QVERIFY2(script.contains(QStringLiteral("GRANT SELECT_CATALOG_ROLE TO")), qPrintable(script));
            QVERIFY2(script.contains(QStringLiteral("GRANT CREATE VIEW TO")), qPrintable(script));
        }
        if (mysql) {
            // 자기 DB에 받은 권한 (SHOW GRANTS)
            QVERIFY2(script.contains(QStringLiteral("ON `dbaro`.*")) || script.contains(QStringLiteral("ON `dbaro_hr`.*")), qPrintable(script));
            QVERIFY(tab.table(UsersTab::Page::Objects)->rowCount() > 0);
        }

        // 시스템 권한·받은 롤·객체 권한 중 행이 있는 페이지에서 골라 REVOKE를 연다
        UsersTab::Page withRows = UsersTab::Page::Script;
        for (UsersTab::Page page : {UsersTab::Page::System, UsersTab::Page::Roles, UsersTab::Page::Objects}) {
            if (tab.table(page)->rowCount() > 0) {
                withRows = page;
                break;
            }
        }
        QVERIFY2(withRows != UsersTab::Page::Script, "the app user should have some privilege");
        tab.showPage(withRows);
        QVERIFY(!tab.revokeButton()->isEnabled());
        tab.table(withRows)->selectRow(0);
        QVERIFY(tab.revokeButton()->isEnabled());
        const QStringList revokes = tab.revokeStatements();
        QCOMPARE(revokes.size(), 1);
        QVERIFY2(revokes.first().startsWith(pg && withRows == UsersTab::Page::System ? QStringLiteral("ALTER ROLE") : QStringLiteral("REVOKE")),
                 qPrintable(revokes.first()));
        tab.revokeSelected();
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.last(), revokes.first() + u';');

        tab.openScript();
        QCOMPARE(opened.last(), script);

        // 권한 주기: 창을 채워 바로 받는다
        tab.setGrantDialogHook([&](GrantDialog *dialog) {
            dialog->objectsEdit()->setPlainText(pg ? QStringLiteral("public.emp") : oracle ? me + QStringLiteral(".EMP") : QStringLiteral("dbaro.emp"));
            dialog->check(dialog->privilegeList(), QStringLiteral("SELECT"));
            dialog->accept();
        });
        tab.grant();
        QVERIFY2(opened.last().startsWith(QStringLiteral("GRANT SELECT ON ")), qPrintable(opened.last()));
        QVERIFY(opened.last().endsWith(u';'));

        QVERIFY(tab.lockScript(true).contains(pg ? QStringLiteral("NOLOGIN") : QStringLiteral("ACCOUNT LOCK")));
        QVERIFY(tab.dropScript().contains(pg ? QStringLiteral("DROP ROLE") : QStringLiteral("DROP USER")));
        QVERIFY(tab.newUserScript().contains(pg ? QStringLiteral("CREATE ROLE new_user") : QStringLiteral("CREATE USER")));

        // 거르기
        tab.filterEdit()->setText(QStringLiteral("no-such-user-here"));
        QCOMPARE(tab.principalsTable()->rowCount(), 0);
        tab.filterEdit()->clear();
        QVERIFY(tab.principalsTable()->rowCount() >= 1);
        if (!mysql) {
            // 롤 하나를 골라 멤버 페이지
            const QString role = oracle ? QStringLiteral("SELECT_CATALOG_ROLE") : QStringLiteral("pg_read_all_data");
            if (tab.selectPrincipal(role)) {
                const int before = int(details.count());
                QTRY_VERIFY_WITH_TIMEOUT(details.count() > before || tab.details().value(QStringLiteral("name")).toString() == role, 60000);
                QTRY_COMPARE_WITH_TIMEOUT(tab.details().value(QStringLiteral("name")).toString(), role, 60000);
                QVERIFY(tab.detailPages()->isTabEnabled(int(UsersTab::Page::Members)));
                if (oracle)
                    QVERIFY(tab.table(UsersTab::Page::Members)->rowCount() > 0);
            }
            QVERIFY(tab.selectPrincipal(me));
            QTRY_COMPARE_WITH_TIMEOUT(tab.details().value(QStringLiteral("name")).toString().toLower(), me.toLower(), 60000);
        }

        QVERIFY(tab.grantButton()->isEnabled());
        {
            QSet<int> rows;
            for (QTableWidgetItem *item : tab.principalsTable()->selectedItems())
                rows << item->row();
            QVERIFY2(rows.size() == 1, qPrintable(QStringLiteral("selected rows %1, current %2").arg(rows.size()).arg(tab.principalsTable()->currentRow())));
            QCOMPARE(tab.principalsTable()->currentRow(), *rows.begin());
        }
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            tab.showPage(withRows);
            QTest::qWait(200);
            const QFileInfo out(shot);
            QVERIFY(tab.grab().save(out.path() + u'/' + out.completeBaseName() + u"-users-" + QString::fromLatin1(QTest::currentDataTag()) + u'.'
                                    + out.suffix()));
        }

        // 테이블 상세의 권한 페이지
        MetadataService metadata(&engine);
        metadata.setSpecProvider([&spec](const ConnectionProfile &, ConnectSpec *out, bool) {
            *out = spec;
            return true;
        });
        metadata.setProfiles({profile});
        const QString schema = oracle ? me : pg ? QStringLiteral("public") : database;
        TableDetailTab detail(&metadata, profile.id, schema, oracle ? QStringLiteral("EMP") : QStringLiteral("emp"), true, true,
                              sqlDialectFor(DbType(type)));
        detail.setAttribute(Qt::WA_DontShowOnScreen);
        detail.show();
        QSignalSpy grants(&detail, &TableDetailTab::grantsShown);
        QTRY_VERIFY_WITH_TIMEOUT(detail.isLoaded(), 60000);
        detail.showGrants();
        QTRY_VERIFY_WITH_TIMEOUT(grants.count() > 0, 60000);
        QVERIFY2(!detail.grantsNotes().startsWith(QStringLiteral("Could not")), qPrintable(detail.grantsNotes()));
        if (mysql) // 앱 사용자가 받은 DB 전체 권한이 이 테이블에도 미친다
            QVERIFY2(detail.grantsTable()->rowCount() > 0, qPrintable(detail.grantsNotes()));
        if (pg)
            QVERIFY2(detail.grantsNotes().contains(QStringLiteral("owner")), qPrintable(detail.grantsNotes()));
        if (detail.grantsTable()->rowCount() > 0) {
            QStringList fromDetail;
            connect(&detail, &TableDetailTab::openSqlRequested, &detail, [&](const QString &sql, const QString &) { fromDetail << sql; });
            detail.grantsTable()->selectRow(0);
            QCOMPARE(detail.revokeStatements().size(), 1);
            detail.revokeSelectedGrants();
            QVERIFY2(fromDetail.value(0).startsWith(QStringLiteral("REVOKE ")), qPrintable(fromDetail.value(0)));
            detail.openGrants();
            QVERIFY2(fromDetail.value(1).startsWith(QStringLiteral("GRANT ")), qPrintable(fromDetail.value(1)));
        }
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

QTEST_MAIN(UsersTest)
#include "UsersTest.moc"
