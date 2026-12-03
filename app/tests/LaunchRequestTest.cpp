// --connect: 다른 프로그램(DB 접근 제어 솔루션의 접속 단추 등)이 넘긴 접속 정보 읽기, 저장된 연결 찾기, 새 연결
#include "core/LaunchRequest.h"

#include <QTest>

class LaunchRequestTest : public QObject
{
    Q_OBJECT

private:
    static ConnectionProfile profile(const QString &id, DbType type, const QString &host, int port, const QString &db,
                                     const QString &user, const QString &name)
    {
        ConnectionProfile p = ConnectionProfile::create(type);
        p.id = id;
        p.host = host;
        p.port = port;
        p.database = db;
        p.user = user;
        p.name = name;
        return p;
    }

private slots:
    void parsesArguments()
    {
        QVERIFY(LaunchRequest::isConnect({QStringLiteral("--connect"), QStringLiteral("--host=x")}));
        QVERIFY(!LaunchRequest::isConnect({QStringLiteral("--connection"), QStringLiteral("abc")}));

        // 템플릿 글 그대로 남은 자리(<%mode%>)는 빈 값, 따옴표째 넘어온 인자는 벗긴다, 비밀번호의 = 와 공백은 그대로
        const LaunchRequest::Request r = LaunchRequest::parse(
            {QStringLiteral("--connect"), QStringLiteral("--type=ORACLE"), QStringLiteral("\"--host=10.0.0.5\""),
             QStringLiteral("--port=1521"), QStringLiteral("--db=orclpdb"), QStringLiteral("--user=scott"),
             QStringLiteral("--password=ti=ger 1"), QStringLiteral("--role=<%mode%>"), QStringLiteral("--name=")});
        QCOMPARE(r.type, std::optional<DbType>(DbType::Oracle));
        QCOMPARE(r.host, QStringLiteral("10.0.0.5"));
        QCOMPARE(r.port, 1521);
        QCOMPARE(r.database, QStringLiteral("orclpdb"));
        QCOMPARE(r.user, QStringLiteral("scott"));
        QCOMPARE(r.password, QStringLiteral("ti=ger 1"));
        QVERIFY(r.role.isEmpty());
        QVERIFY(r.name.isEmpty());
    }

    void typeNames()
    {
        using LaunchRequest::typeFromText;
        QCOMPARE(typeFromText(QStringLiteral("Oracle")), std::optional<DbType>(DbType::Oracle));
        QCOMPARE(typeFromText(QStringLiteral("oracle.jdbc.OracleDriver")), std::optional<DbType>(DbType::Oracle));
        QCOMPARE(typeFromText(QStringLiteral("Tibero 7")), std::optional<DbType>(DbType::Tibero));
        QCOMPARE(typeFromText(QStringLiteral("MariaDB")), std::optional<DbType>(DbType::MariaDB));
        QCOMPARE(typeFromText(QStringLiteral("MySQL")), std::optional<DbType>(DbType::MySQL));
        QCOMPARE(typeFromText(QStringLiteral("PostgreSQL")), std::optional<DbType>(DbType::PostgreSQL));
        QVERIFY(!typeFromText(QStringLiteral("MongoDB")));
        QVERIFY(!typeFromText(QString()));
        QCOMPARE(LaunchRequest::typeFromPort(5432), std::optional<DbType>(DbType::PostgreSQL));
        QVERIFY(!LaunchRequest::typeFromPort(27017));
    }

    void findsSavedConnection()
    {
        const QList<ConnectionProfile> profiles = {
            profile(QStringLiteral("a"), DbType::Oracle, QStringLiteral("10.0.0.5"), 1521, QStringLiteral("ORCLPDB"), QStringLiteral("SCOTT"), QStringLiteral("dev scott")),
            profile(QStringLiteral("b"), DbType::Oracle, QStringLiteral("10.0.0.5"), 1521, QStringLiteral("ORCLPDB"), QStringLiteral("HR"), QStringLiteral("dev hr")),
            profile(QStringLiteral("c"), DbType::Oracle, QStringLiteral("10.0.0.5"), 1521, QStringLiteral("OTHER"), QStringLiteral("scott"), QStringLiteral("other scott")),
            profile(QStringLiteral("d"), DbType::MariaDB, QStringLiteral("db.local"), 3306, QStringLiteral("shop"), QStringLiteral("app"), QStringLiteral("shop")),
            profile(QStringLiteral("e"), DbType::Oracle, QStringLiteral("10.0.0.5"), 1521, QStringLiteral("orclpdb"), QStringLiteral("scott"), QStringLiteral("dev scott 2")),
        };
        LaunchRequest::Request r;
        r.type = DbType::Oracle;
        r.host = QStringLiteral("10.0.0.5");
        r.port = 1521;
        r.database = QStringLiteral("orclpdb");
        r.user = QStringLiteral("scott"); // Oracle 계정·서비스 이름은 대소문자를 가리지 않는다
        QCOMPARE(LaunchRequest::findProfile(profiles, r, {}), QStringLiteral("a"));
        QCOMPARE(LaunchRequest::findProfile(profiles, r, {QStringLiteral("x"), QStringLiteral("e")}), QStringLiteral("e")); // 최근에 쓴 것
        r.user = QStringLiteral("system");
        QVERIFY(LaunchRequest::findProfile(profiles, r, {}).isEmpty());

        // MySQL로 넘어와도 MariaDB로 저장한 같은 DB를 찾는다, 종류를 모르면 호스트·포트·계정으로
        LaunchRequest::Request m;
        m.type = DbType::MySQL;
        m.host = QStringLiteral("DB.LOCAL");
        m.port = 3306;
        m.user = QStringLiteral("app");
        QCOMPARE(LaunchRequest::findProfile(profiles, m, {}), QStringLiteral("d"));
        m.type.reset();
        QCOMPARE(LaunchRequest::findProfile(profiles, m, {}), QStringLiteral("d"));
        m.user = QStringLiteral("APP"); // MySQL 계정은 대소문자를 가린다
        QVERIFY(LaunchRequest::findProfile(profiles, m, {}).isEmpty());
        m.type = DbType::MySQL;          // MySQL·MariaDB 어느 쪽에도 없으면 빈 값 (서로 다시 찾다가 끝나지 않던 것)
        QVERIFY(LaunchRequest::findProfile(profiles, m, {}).isEmpty());
        m.type = DbType::MariaDB;
        m.host = QStringLiteral("nowhere");
        QVERIFY(LaunchRequest::findProfile(profiles, m, {}).isEmpty());
    }

    void newConnection()
    {
        const QList<ConnectionProfile> profiles = {
            profile(QStringLiteral("a"), DbType::Oracle, QStringLiteral("h"), 1521, QStringLiteral("ORCL"), QStringLiteral("scott"), QStringLiteral("scott@10.0.0.5:1521/ORCL")),
        };
        LaunchRequest::Request r = LaunchRequest::parse(
            {QStringLiteral("--connect"), QStringLiteral("--type=Oracle"), QStringLiteral("--host=10.0.0.5"), QStringLiteral("--port=1521"),
             QStringLiteral("--db=ORCL"), QStringLiteral("--user=scott"), QStringLiteral("--password=secret")});
        const ConnectionProfile p = LaunchRequest::newProfile(r, profiles);
        QCOMPARE(p.type, DbType::Oracle);
        QCOMPARE(p.host, QStringLiteral("10.0.0.5"));
        QCOMPARE(p.database, QStringLiteral("ORCL"));
        QVERIFY(!p.savePassword);                                             // 비밀번호는 저장하지 않는다
        QCOMPARE(p.name, QStringLiteral("scott@10.0.0.5:1521/ORCL (2)"));     // 이름이 겹치면 번호
        QVERIFY(!p.id.isEmpty() && p.id != QStringLiteral("a"));
        QVERIFY(!LaunchRequest::needsDetails(r));

        r.database.clear();                                // Oracle은 서비스 이름이 꼭 있어야 한다
        QVERIFY(LaunchRequest::needsDetails(r));
        r.type.reset();
        r.port = 3306;                                     // 종류가 없으면 포트로 짐작
        QVERIFY(!LaunchRequest::needsDetails(r));
        QCOMPARE(LaunchRequest::newProfile(r, profiles).type, DbType::MySQL);
        r.port = 4000;                                     // 짐작할 수 없으면 사용자가 고른다
        QVERIFY(LaunchRequest::needsDetails(r));
        r.name = QStringLiteral("shop");
        QCOMPARE(LaunchRequest::newProfile(r, profiles).name, QStringLiteral("shop"));
    }
};

QTEST_MAIN(LaunchRequestTest)
#include "LaunchRequestTest.moc"
