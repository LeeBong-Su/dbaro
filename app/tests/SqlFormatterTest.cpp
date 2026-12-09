// SQL 정렬(Ctrl+Shift+F)의 CREATE TABLE·VIEW, CLI 글자 표의 여러 줄 값 (SHOW CREATE TABLE)
#include "core/SqlFormatter.h"
#include "core/TextTable.h"

#include <QTest>

class SqlFormatterTest : public QObject
{
    Q_OBJECT

private slots:
    void createTable_data()
    {
        QTest::addColumn<int>("dialect");
        QTest::addColumn<QString>("sql");
        QTest::addColumn<QString>("expected");

        const QString mysqlTable = QStringLiteral("CREATE TABLE `emp_stat` (\n"
                                                  "    `svc`        char(2) NOT NULL\n"
                                                  "  , `search_key` varchar(20) NOT NULL\n"
                                                  "  , `regdate`    date NOT NULL\n"
                                                  "  , KEY `ix_regdate` (`regdate`,`svc`)\n"
                                                  ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci");
        // SHOW CREATE TABLE이 돌려준 그대로
        QTest::newRow("mysql show create") << int(SqlDialect::MySql)
                                           << QStringLiteral("CREATE TABLE `emp_stat` (\n"
                                                             "  `svc` char(2) NOT NULL,\n"
                                                             "  `search_key` varchar(20) NOT NULL,\n"
                                                             "  `regdate` date NOT NULL,\n"
                                                             "  KEY `ix_regdate` (`regdate`,`svc`)\n"
                                                             ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci")
                                           << mysqlTable;
        // 줄바꿈이 공백으로 바뀌어 한 줄이 된 것
        QTest::newRow("mysql one line") << int(SqlDialect::MySql)
                                        << QStringLiteral("CREATE TABLE `emp_stat` (   `svc` char(2) NOT NULL,   `search_key` varchar(20) "
                                                          "NOT NULL,   `regdate` date NOT NULL,   KEY `ix_regdate` (`regdate`,`svc`) ) "
                                                          "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_general_ci")
                                        << mysqlTable;
        // 한 번 더 정렬해도 같다
        QTest::newRow("mysql again") << int(SqlDialect::MySql) << mysqlTable << mysqlTable;

        QTest::newRow("postgres") << int(SqlDialect::PostgreSql)
                                  << QStringLiteral("create table if not exists public.orders (id bigint generated always as identity, "
                                                    "customer_id integer not null references customers (id), amount numeric(12,2) "
                                                    "default 0, constraint orders_pk primary key (id))")
                                  << QStringLiteral("create table if not exists public.orders (\n"
                                                    "    id          bigint generated always as identity\n"
                                                    "  , customer_id integer not null references customers (id)\n"
                                                    "  , amount      numeric(12,2) default 0\n"
                                                    "  , constraint orders_pk primary key (id)\n"
                                                    ")");
        QTest::newRow("oracle") << int(SqlDialect::Oracle)
                                << QStringLiteral("CREATE TABLE \"HR\".\"DEPT\" (\"DEPT_ID\" NUMBER(4,0), \"NAME\" VARCHAR2(40) NOT NULL ENABLE, "
                                                  "CONSTRAINT \"PK_DEPT\" PRIMARY KEY (\"DEPT_ID\") ENABLE) TABLESPACE \"USERS\"")
                                << QStringLiteral("CREATE TABLE \"HR\".\"DEPT\" (\n"
                                                  "    \"DEPT_ID\" NUMBER(4,0)\n"
                                                  "  , \"NAME\"    VARCHAR2(40) NOT NULL ENABLE\n"
                                                  "  , CONSTRAINT \"PK_DEPT\" PRIMARY KEY (\"DEPT_ID\") ENABLE\n"
                                                  ") TABLESPACE \"USERS\"");

        // 쉼표와 같은 줄의 주석은 앞 컬럼의 설명, 따로 줄에 있는 주석은 다음 컬럼 위에
        const QString commented = QStringLiteral("CREATE TABLE t (\n"
                                                 "    a int -- first\n"
                                                 "    -- about b\n"
                                                 "  , b int /* bb */ NOT NULL\n"
                                                 ")");
        QTest::newRow("comments") << int(SqlDialect::MySql)
                                  << QStringLiteral("CREATE TABLE t (\n  a int, -- first\n  -- about b\n  b int /* bb */ NOT NULL\n)")
                                  << commented;
        QTest::newRow("comments again") << int(SqlDialect::MySql) << commented << commented;
        QTest::newRow("empty list") << int(SqlDialect::PostgreSql) << QStringLiteral("create table t ()")
                                    << QStringLiteral("create table t ()");
    }

    void createTable()
    {
        QFETCH(int, dialect);
        QFETCH(QString, sql);
        QFETCH(QString, expected);
        QVERIFY(SqlFormatter::canFormat(sql, SqlDialect(dialect)));
        QCOMPARE(SqlFormatter::formatStatement(sql, SqlDialect(dialect)), expected);
    }

    // 문장이 들여 쓴 자리에서 시작하면 다음 줄들도 그만큼
    void createTableIndented()
    {
        QCOMPARE(SqlFormatter::formatStatement(QStringLiteral("CREATE TABLE t (a int, b int)"), SqlDialect::MySql, 4),
                 QStringLiteral("CREATE TABLE t (\n"
                                "        a int\n"
                                "      , b int\n"
                                "    )"));
    }

    // CREATE VIEW와 CREATE TABLE ... AS: 머리는 한 줄, AS 뒤의 SELECT는 DML처럼
    void createWithSelect_data()
    {
        QTest::addColumn<int>("dialect");
        QTest::addColumn<QString>("sql");
        QTest::addColumn<QString>("expected");
        QTest::newRow("mysql view") << int(SqlDialect::MySql)
                                    << QStringLiteral("CREATE ALGORITHM=UNDEFINED DEFINER=`app`@`%` SQL SECURITY DEFINER VIEW `v_emp` AS "
                                                      "select `e`.`id` AS `id`,`e`.`name` AS `name` from `emp` `e` where (`e`.`dept_id` = 10)")
                                    << QStringLiteral("CREATE ALGORITHM=UNDEFINED DEFINER=`app`@`%` SQL SECURITY DEFINER VIEW `v_emp` AS\n"
                                                      "SELECT `e`.`id` AS `id`\n"
                                                      "     , `e`.`name` AS `name`\n"
                                                      "  FROM `emp` `e`\n"
                                                      " WHERE (`e`.`dept_id` = 10)");
        QTest::newRow("view columns") << int(SqlDialect::PostgreSql)
                                      << QStringLiteral("create or replace view v (a, b) as select x, y from t")
                                      << QStringLiteral("create or replace view v (a, b) as\n"
                                                        "SELECT x\n"
                                                        "     , y\n"
                                                        "  FROM t");
        QTest::newRow("ctas") << int(SqlDialect::Oracle)
                              << QStringLiteral("create table emp_copy as select id, name from emp where dept_id = 10")
                              << QStringLiteral("create table emp_copy as\n"
                                                "SELECT id\n"
                                                "     , name\n"
                                                "  FROM emp\n"
                                                " WHERE dept_id = 10");
    }

    void createWithSelect()
    {
        QFETCH(int, dialect);
        QFETCH(QString, sql);
        QFETCH(QString, expected);
        QCOMPARE(SqlFormatter::formatStatement(sql, SqlDialect(dialect)), expected);
        QCOMPARE(SqlFormatter::formatStatement(expected, SqlDialect(dialect)), expected);
    }

    // 모르는 DDL과 PL/SQL은 그대로
    void leavesOtherStatements_data()
    {
        QTest::addColumn<int>("dialect");
        QTest::addColumn<QString>("sql");
        QTest::newRow("index") << int(SqlDialect::MySql) << QStringLiteral("CREATE INDEX ix_name ON emp (name, dept_id)");
        QTest::newRow("like") << int(SqlDialect::MySql) << QStringLiteral("CREATE TABLE t2 LIKE t1");
        QTest::newRow("partition of") << int(SqlDialect::PostgreSql)
                                      << QStringLiteral("create table p1 partition of parent for values from (1) to (10)");
        QTest::newRow("procedure") << int(SqlDialect::MySql)
                                   << QStringLiteral("CREATE PROCEDURE p() BEGIN CREATE TABLE t (a int); END");
        QTest::newRow("trigger") << int(SqlDialect::Oracle)
                                 << QStringLiteral("CREATE TRIGGER trg BEFORE INSERT ON emp FOR EACH ROW BEGIN NULL; END;");
        QTest::newRow("alter") << int(SqlDialect::MySql) << QStringLiteral("ALTER TABLE emp ADD COLUMN age int");
    }

    void leavesOtherStatements()
    {
        QFETCH(int, dialect);
        QFETCH(QString, sql);
        QVERIFY(!SqlFormatter::canFormat(sql, SqlDialect(dialect)));
        QCOMPARE(SqlFormatter::formatStatement(sql, SqlDialect(dialect)), sql);
    }

    void dmlStillFormats()
    {
        QCOMPARE(SqlFormatter::formatStatement(QStringLiteral("select a, b from t where x = 1 and y = 2"), SqlDialect::Oracle),
                 QStringLiteral("SELECT a\n"
                                "     , b\n"
                                "  FROM t\n"
                                " WHERE x = 1\n"
                                "   AND y = 2"));
    }

    // CLI 표: 여러 줄 값은 줄마다 표의 한 줄, 이어지는 줄이 있으면 칸 끝에 +
    void multiLineCells()
    {
        const QString table = TextTable::render({QStringLiteral("Table"), QStringLiteral("Create Table")},
                                                {{QStringLiteral("t"), QStringLiteral("CREATE TABLE `t` (\n  `a` int\n) ENGINE=InnoDB")}},
                                                {}, 0);
        QCOMPARE(table, QStringLiteral("+-------+--------------------+\n"
                                       "| Table | Create Table       |\n"
                                       "+-------+--------------------+\n"
                                       "| t     | CREATE TABLE `t` (+|\n"
                                       "|       |   `a` int         +|\n"
                                       "|       | ) ENGINE=InnoDB    |\n"
                                       "+-------+--------------------+\n"));
        // 한 줄 값은 전과 같다
        QCOMPARE(TextTable::render({QStringLiteral("A")}, {{QStringLiteral("x")}}, {}, 0),
                 QStringLiteral("+---+\n| A |\n+---+\n| x |\n+---+\n"));
    }

    void cellLines()
    {
        // CRLF, 탭은 4칸 자리까지, 끝의 줄바꿈은 뺀다
        QCOMPARE(TextTable::cellLines(QStringLiteral("a\r\n\tb\nab\tc\n"), 0),
                 (QStringList{QStringLiteral("a"), QStringLiteral("    b"), QStringLiteral("ab  c")}));
        // 줄마다 자른다
        QCOMPARE(TextTable::cellLines(QStringLiteral("abcdefgh\nxy"), 5), (QStringList{QStringLiteral("abcd…"), QStringLiteral("xy")}));
        QCOMPARE(TextTable::cellLines(QString(), 0), QStringList{QString()});
    }
};

QTEST_MAIN(SqlFormatterTest)
#include "SqlFormatterTest.moc"
