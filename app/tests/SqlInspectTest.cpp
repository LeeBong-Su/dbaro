// SQL 검사: 없는 테이블·컬럼, 모호한 컬럼, WHERE 없는 UPDATE·DELETE, 그리고 틀린 경고를 내지 않는지.
// 리팩토링: SELECT * 펼치기, 테이블 별칭 붙이기, 컬럼 한정
#include "core/ConnectionProfile.h"
#include "core/SqlCompletion.h"
#include "core/SqlInspect.h"
#include "core/SqlLexer.h"
#include "core/SqlSafety.h"

#include <QTest>

#include <optional>

namespace {

// 가짜 DB: Oracle처럼 대문자로 저장 (PostgreSQL 검사에서는 소문자로)
SqlTableResolver resolver(bool lower = false)
{
    return [lower](const SqlObjectName &name) {
        QHash<QString, QStringList> tables{
            {QStringLiteral("EMP"),
             {QStringLiteral("EMP_ID"), QStringLiteral("EMP_NAME"), QStringLiteral("EMAIL"), QStringLiteral("DEPT_ID"),
              QStringLiteral("MGR_ID"), QStringLiteral("JOB"), QStringLiteral("SALARY"), QStringLiteral("HIRED_ON"),
              QStringLiteral("UPDATED_ON")}},
            {QStringLiteral("DEPT"), {QStringLiteral("DEPT_ID"), QStringLiteral("DEPT_NAME"), QStringLiteral("LOC_ID")}},
        };
        SqlTableLookup lookup;
        const QString table = name.parts.last();
        if (name.quoted.last() && table == QStringLiteral("Mixed")) {
            lookup.state = SqlTableLookup::State::Found;
            lookup.columns = {QStringLiteral("Id")};
            return lookup;
        }
        if (table.compare(QStringLiteral("slow"), Qt::CaseInsensitive) == 0) {
            lookup.state = SqlTableLookup::State::Pending;
            return lookup;
        }
        const auto it = tables.constFind(table.toUpper());
        if (it == tables.constEnd() || (name.quoted.last() && table != table.toUpper())) {
            lookup.state = SqlTableLookup::State::Missing;
            return lookup;
        }
        lookup.state = SqlTableLookup::State::Found;
        for (const QString &column : it.value())
            lookup.columns << (lower ? column.toLower() : column);
        return lookup;
    };
}

QString describe(const QString &sql, const QList<SqlIssue> &issues)
{
    QStringList parts;
    for (const SqlIssue &issue : issues) {
        const char *kind = "";
        switch (issue.kind) {
        case SqlIssue::Kind::UnknownTable: kind = "table"; break;
        case SqlIssue::Kind::UnknownColumn: kind = "column"; break;
        case SqlIssue::Kind::AmbiguousColumn: kind = "ambiguous"; break;
        case SqlIssue::Kind::UnfilteredUpdate: kind = "update"; break;
        case SqlIssue::Kind::UnfilteredDelete: kind = "delete"; break;
        }
        parts << QStringLiteral("%1:%2").arg(QLatin1String(kind), sql.mid(issue.start, issue.length));
    }
    return parts.join(QStringLiteral(" "));
}

QString check(const QString &sql, SqlDialect dialect = SqlDialect::Oracle)
{
    return describe(sql, SqlInspect::inspect(sql, dialect, resolver(dialect == SqlDialect::PostgreSql)));
}

QList<SqlFix> actions(const QString &sql, int cursor, SqlDialect dialect = SqlDialect::Oracle)
{
    return SqlInspect::refactorings(sql, cursor, dialect, resolver(dialect == SqlDialect::PostgreSql));
}

std::optional<SqlFix> find(const QList<SqlFix> &fixes, const QString &titleStart)
{
    for (const SqlFix &fix : fixes) {
        if (fix.title.startsWith(titleStart))
            return fix;
    }
    return std::nullopt;
}

} // namespace

class SqlInspectTest : public QObject
{
    Q_OBJECT

private slots:
    void findsProblems_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<QString>("expected");

        QTest::newRow("unknown table") << "SELECT * FROM emp e JOIN no_such n ON n.x = e.emp_id" << "table:no_such";
        QTest::newRow("qualified column") << "SELECT e.emp_nmae FROM emp e" << "column:emp_nmae";
        QTest::newRow("unqualified column") << "SELECT salry FROM emp" << "column:salry";
        QTest::newRow("ambiguous") << "SELECT dept_id FROM emp e JOIN dept d ON d.dept_id = e.dept_id" << "ambiguous:dept_id";
        QTest::newRow("in WHERE of a join") << "SELECT e.emp_name FROM emp e, dept d WHERE d.dept_id = e.dept_id AND bogus = 1"
                                            << "column:bogus";
        QTest::newRow("derived table") << "SELECT x.total, x.dept_id FROM (SELECT dept_id, SUM(salary) total FROM emp GROUP BY dept_id) x "
                                          "WHERE x.nope = 1"
                                       << "column:nope";
        QTest::newRow("cte") << "WITH t AS (SELECT emp_id id, emp_name FROM emp) SELECT id, emp_name, bogus FROM t" << "column:bogus";
        QTest::newRow("cte column list") << "WITH t (a, b) AS (SELECT emp_id, emp_name FROM emp) SELECT t.a, t.c FROM t" << "column:c";
        QTest::newRow("update set") << "UPDATE emp SET salry = 1 WHERE emp_id = 1" << "column:salry";
        QTest::newRow("update table") << "UPDATE no_such SET a = 1 WHERE b = 2" << "table:no_such";
        QTest::newRow("insert columns") << "INSERT INTO emp (emp_id, emp_nam) VALUES (1, 'x')" << "column:emp_nam";
        QTest::newRow("insert select") << "INSERT INTO emp (emp_id) SELECT dept_idd FROM dept" << "column:dept_idd";
        QTest::newRow("delete where") << "DELETE FROM emp WHERE dept = 1" << "column:dept";
        QTest::newRow("update without where") << "UPDATE emp SET salary = salary * 1.1" << "update:UPDATE";
        QTest::newRow("delete without where") << "delete from emp" << "delete:delete";
        QTest::newRow("merge table") << "MERGE INTO nope e USING dept d ON (1 = 1) WHEN MATCHED THEN UPDATE SET e.a = 1"
                                     << "table:nope";
        QTest::newRow("insert all") << "INSERT ALL INTO emp (emp_id) VALUES (1) INTO nope VALUES (2) SELECT * FROM dual"
                                    << "table:nope";
        QTest::newRow("quoted name") << "SELECT \"Id\", \"id\" FROM \"Mixed\"" << "column:\"id\"";
        QTest::newRow("subquery in where") << "SELECT emp_name FROM emp WHERE dept_id IN (SELECT dept_id FROM dept WHERE loc = 1)"
                                           << "column:loc";
        QTest::newRow("function source with columns") << "select m from generate_series(1, 3) as g(n)" << "column:m";

        // 틀린 경고를 내지 않아야 하는 것
        QTest::newRow("using") << "SELECT dept_id FROM emp JOIN dept USING (dept_id)" << "";
        QTest::newRow("natural") << "SELECT dept_id FROM emp NATURAL JOIN dept" << "";
        QTest::newRow("correlated") << "SELECT d.dept_name, (SELECT COUNT(*) FROM emp e WHERE e.dept_id = d.dept_id) cnt "
                                       "FROM dept d ORDER BY cnt"
                                    << "";
        QTest::newRow("correlated unqualified") << "SELECT emp_name FROM emp e WHERE EXISTS (SELECT 1 FROM dept d WHERE d.dept_id = e.dept_id "
                                                   "AND salary > 0)"
                                                << "";
        QTest::newRow("recursive cte") << "WITH r (n) AS (SELECT 1 FROM dual UNION ALL SELECT n + 1 FROM r WHERE n < 10) SELECT n FROM r"
                                       << "";
        QTest::newRow("pending table") << "SELECT whatever FROM slow" << "";
        QTest::newRow("pseudo columns") << "SELECT ROWNUM, LEVEL, SYSDATE, USER, e.ROWID FROM emp e "
                                           "CONNECT BY PRIOR emp_id = mgr_id START WITH mgr_id IS NULL"
                                        << "";
        QTest::newRow("binds and aliases") << "SELECT emp_name nm, salary * 12 AS yearly, CASE WHEN job = 'A' THEN 1 END flag FROM emp "
                                              "WHERE dept_id = :dept AND job = &job ORDER BY nm, yearly"
                                           << "";
        QTest::newRow("special functions") << "SELECT CAST(salary AS NUMBER(10, 2)), EXTRACT(YEAR FROM hired_on), "
                                              "TRIM(BOTH ' ' FROM emp_name), NVL(email, 'x') FROM emp"
                                           << "";
        QTest::newRow("q-quote") << "SELECT q'[it's ok]', N'abc' FROM dual" << "";
        QTest::newRow("filtered delete") << "DELETE FROM emp WHERE emp_id = 1" << "";
        QTest::newRow("union order by") << "SELECT emp_id, emp_name FROM emp UNION SELECT dept_id, dept_name FROM dept ORDER BY emp_name"
                                        << "";
        QTest::newRow("table function") << "SELECT x FROM TABLE(f()) t" << "";
        QTest::newRow("db link") << "SELECT x FROM emp@remote" << "";
        QTest::newRow("unknown qualifier") << "SELECT z.col, seq_a.NEXTVAL FROM emp e" << "";
        QTest::newRow("merge columns") << "MERGE INTO emp e USING dept d ON (e.dept_id = d.dept_id) WHEN MATCHED THEN UPDATE SET e.job = 'x'"
                                       << "";
        QTest::newRow("flashback") << "SELECT emp_name FROM emp AS OF TIMESTAMP SYSTIMESTAMP - INTERVAL '1' HOUR e WHERE e.bogus = 1"
                                   << "";
        QTest::newRow("pivot") << "SELECT * FROM (SELECT dept_id, job FROM emp) PIVOT (COUNT(*) FOR job IN ('A' a, 'B' b)) WHERE a > 1"
                               << "";
        QTest::newRow("select into") << "SELECT emp_name INTO v_name FROM emp WHERE emp_id = 1" << "";
        QTest::newRow("plsql") << "BEGIN NULL; END;" << "";
        QTest::newRow("ddl") << "CREATE TABLE x (a NUMBER)" << "";
        QTest::newRow("same table twice") << "SELECT a.emp_id FROM emp a WHERE a.emp_id IN (SELECT emp_id FROM emp WHERE dept_id = a.dept_id)"
                                          << "";
        QTest::newRow("join on columns") << "SELECT emp_id FROM emp e JOIN dept d ON d.dept_id = e.dept_id WHERE loc_id = 1" << "";
        QTest::newRow("unfinished") << "SELECT * FROM" << "";
        QTest::newRow("unfinished qualifier") << "SELECT e. FROM emp e" << "";
        QTest::newRow("keep within group") << "SELECT LISTAGG(emp_name, ',') WITHIN GROUP (ORDER BY emp_name) names, "
                                              "MAX(salary) KEEP (DENSE_RANK FIRST ORDER BY hired_on) first_pay FROM emp"
                                           << "";
        QTest::newRow("window") << "SELECT ROW_NUMBER() OVER (PARTITION BY dept_id ORDER BY salary DESC) rn FROM emp" << "";
        QTest::newRow("scalar subquery select list") << "SELECT (SELECT MAX(d.dept_name) FROM dept d) top_dept FROM dual" << "";
        QTest::newRow("dual") << "SELECT 1 FROM dual WHERE dummy = 'X'" << "";
    }

    void findsProblems()
    {
        QFETCH(QString, sql);
        QFETCH(QString, expected);
        QCOMPARE(check(sql), expected);
    }

    void otherDialects()
    {
        // PostgreSQL: IS DISTINCT FROM의 FROM, :: 형 변환, $$, interval
        QCOMPARE(check(QStringLiteral("select emp_id::text, now() - interval '1 day' from emp where email is distinct from 'x'"),
                       SqlDialect::PostgreSql),
                 QString());
        QCOMPARE(check(QStringLiteral("select sum(salary) over w from emp window w as (partition by dept_id)"), SqlDialect::PostgreSql),
                 QString());
        QCOMPARE(check(QStringLiteral("select g from generate_series(1, 3) g"), SqlDialect::PostgreSql), QString());
        QCOMPARE(check(QStringLiteral("select emp_nam from emp"), SqlDialect::PostgreSql), QStringLiteral("column:emp_nam"));
        QCOMPARE(check(QStringLiteral("update emp set salary = 1 from dept d where d.dept_id = emp.dept_id and d.nope = 1"),
                       SqlDialect::PostgreSql),
                 QStringLiteral("column:nope"));
        // MySQL: "..."는 문자열, 문자열 안 \', 변수
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp WHERE emp_name = \"John\" AND email = 'it\\'s' AND @x := 1"),
                       SqlDialect::MySql),
                 QString());
        QCOMPARE(check(QStringLiteral("SELECT `emp_name` FROM emp WHERE created > NOW() - INTERVAL 1 DAY"), SqlDialect::MySql),
                 QStringLiteral("column:created"));
        QCOMPARE(check(QStringLiteral("SELECT CONVERT(emp_name USING utf8mb4) FROM emp"), SqlDialect::MySql), QString());
        // 연결을 고르지 않은 탭은 검사하지 않는다
        QCOMPARE(check(QStringLiteral("SELECT salry FROM emp"), SqlDialect::Generic), QString());
    }

    // SELECT ... FOR UPDATE: 'WHERE 없는 UPDATE'로 보지 않고, 잠금 옵션 낱말을 컬럼으로 보지 않는다
    void forUpdate()
    {
        const SqlDialect oracle = SqlDialect::Oracle;
        const SqlDialect pg = SqlDialect::PostgreSql;
        const SqlDialect mysql = SqlDialect::MySql;
        // Oracle: OF 뒤는 컬럼
        QCOMPARE(check(QStringLiteral("SELECT emp_name FROM emp FOR UPDATE"), oracle), QString());
        QCOMPARE(check(QStringLiteral("SELECT emp_name FROM emp WHERE emp_id = 1 FOR UPDATE NOWAIT"), oracle), QString());
        QCOMPARE(check(QStringLiteral("SELECT e.emp_name FROM emp e WHERE e.emp_id = 1 FOR UPDATE OF e.salary WAIT 5"), oracle), QString());
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp FOR UPDATE OF salary, job SKIP LOCKED"), oracle), QString());
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp FOR UPDATE OF salry"), oracle), QStringLiteral("column:salry"));
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp e FOR UPDATE OF e.salry"), oracle), QStringLiteral("column:salry"));
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp WHERE bogus = 1 FOR UPDATE"), oracle), QStringLiteral("column:bogus"));
        // PostgreSQL·MySQL: OF 뒤는 테이블(별칭)
        QCOMPARE(check(QStringLiteral("select e.emp_id from emp e join dept d on d.dept_id = e.dept_id for update of e nowait"), pg),
                 QString());
        QCOMPARE(check(QStringLiteral("select emp_id from emp for no key update skip locked"), pg), QString());
        QCOMPARE(check(QStringLiteral("select emp_id from emp for share of emp"), pg), QString());
        QCOMPARE(check(QStringLiteral("select emp_id from emp for key share"), pg), QString());
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp e FOR UPDATE OF e SKIP LOCKED"), mysql), QString());
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp LOCK IN SHARE MODE"), mysql), QString());
        QCOMPARE(check(QStringLiteral("SELECT emp_id FROM emp FOR SHARE NOWAIT"), mysql), QString());
        // 서브쿼리·UNION 뒤
        QCOMPARE(check(QStringLiteral("SELECT * FROM (SELECT emp_id FROM emp) x FOR UPDATE"), oracle), QString());
    }

    // 행을 잠그는 SELECT (수동 커밋에서 "커밋 안 된 변경"으로 표시할 문장)
    void locksRows()
    {
        QVERIFY(SqlSafety::locksRows(QStringLiteral("SELECT * FROM emp WHERE emp_id = 1 FOR UPDATE")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("select * from emp for update of salary nowait")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("SELECT * FROM emp FOR UPDATE SKIP LOCKED")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("select * from emp for share")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("select * from emp for no key update")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("select * from emp for key share")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("SELECT * FROM emp LOCK IN SHARE MODE")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("WITH t AS (SELECT 1 a FROM dual) SELECT * FROM t, emp FOR UPDATE")));
        QVERIFY(SqlSafety::locksRows(QStringLiteral("(SELECT * FROM emp) FOR UPDATE")));
        // 잠그지 않는 것
        QVERIFY(!SqlSafety::locksRows(QStringLiteral("SELECT * FROM emp")));
        QVERIFY(!SqlSafety::locksRows(QStringLiteral("SELECT 'for update' FROM dual -- for update")));
        QVERIFY(!SqlSafety::locksRows(QStringLiteral("SELECT * FROM (SELECT job FROM emp) PIVOT (COUNT(*) FOR job IN ('A'))")));
        QVERIFY(!SqlSafety::locksRows(QStringLiteral("UPDATE emp SET salary = 1 WHERE emp_id = 1")));
        QVERIFY(!SqlSafety::locksRows(QStringLiteral("LOCK TABLE emp IN EXCLUSIVE MODE")));
    }

    void transactionEffect_data()
    {
        QTest::addColumn<int>("dialect");
        QTest::addColumn<QString>("sql");
        QTest::addColumn<bool>("succeeded");
        QTest::addColumn<int>("effect");
        using E = SqlSafety::TransactionEffect;
        const int my = int(SqlDialect::MySql);
        const int pg = int(SqlDialect::PostgreSql);
        const int ora = int(SqlDialect::Oracle);
        // MySQL·MariaDB: 테이블을 읽거나 쓰면 열린다 (메타데이터 잠금)
        QTest::newRow("my select") << my << QStringLiteral("SELECT * FROM emp") << true << int(E::Opens);
        QTest::newRow("my with") << my << QStringLiteral("WITH t AS (SELECT 1 a) SELECT * FROM t, emp") << true << int(E::Opens);
        QTest::newRow("my insert") << my << QStringLiteral("INSERT INTO emp VALUES (1)") << true << int(E::Opens);
        QTest::newRow("my select 1") << my << QStringLiteral("SELECT 1") << true << int(E::None);
        QTest::newRow("my now") << my << QStringLiteral("select now(), database()") << true << int(E::None);
        QTest::newRow("my dual") << my << QStringLiteral("SELECT 1 FROM DUAL") << true << int(E::None);
        QTest::newRow("my set") << my << QStringLiteral("SET @a = 1, sql_mode = ''") << true << int(E::None);
        QTest::newRow("my set from") << my << QStringLiteral("SET @a = (SELECT COUNT(*) FROM emp)") << true << int(E::Opens);
        QTest::newRow("my use") << my << QStringLiteral("USE dbaro") << true << int(E::None);
        QTest::newRow("my show") << my << QStringLiteral("SHOW TABLES") << true << int(E::None);
        QTest::newRow("my commit") << my << QStringLiteral("commit") << true << int(E::Ends);
        QTest::newRow("my rollback") << my << QStringLiteral("ROLLBACK WORK") << true << int(E::Ends);
        QTest::newRow("my rollback to") << my << QStringLiteral("ROLLBACK TO SAVEPOINT s1") << true << int(E::Opens);
        QTest::newRow("my rollback work to") << my << QStringLiteral("ROLLBACK WORK TO s1") << true << int(E::Opens);
        QTest::newRow("my truncate") << my << QStringLiteral("TRUNCATE TABLE emp") << true << int(E::Ends);
        QTest::newRow("my create") << my << QStringLiteral("CREATE TABLE t (id INT)") << true << int(E::Ends);
        QTest::newRow("my create temp") << my << QStringLiteral("CREATE TEMPORARY TABLE t (id INT)") << true << int(E::None);
        QTest::newRow("my drop temp") << my << QStringLiteral("DROP TEMPORARY TABLE t") << true << int(E::None);
        QTest::newRow("my failed") << my << QStringLiteral("SELECT * FROM no_such") << false << int(E::None);
        QTest::newRow("my comment") << my << QStringLiteral("/* commit */ SELECT * FROM emp -- commit") << true << int(E::Opens);
        QTest::newRow("my empty") << my << QStringLiteral("-- nothing") << true << int(E::None);
        // PostgreSQL: 드라이버가 모든 문장 앞에 BEGIN을 보내고, 실패한 트랜잭션도 ROLLBACK할 때까지 열려 있다
        QTest::newRow("pg select 1") << pg << QStringLiteral("select 1") << true << int(E::Opens);
        QTest::newRow("pg ddl") << pg << QStringLiteral("create table t (id int)") << true << int(E::Opens);
        QTest::newRow("pg failed") << pg << QStringLiteral("select * from no_such") << false << int(E::Opens);
        QTest::newRow("pg failed commit") << pg << QStringLiteral("commit") << false << int(E::Opens);
        QTest::newRow("pg end") << pg << QStringLiteral("END") << true << int(E::Ends);
        QTest::newRow("pg abort") << pg << QStringLiteral("abort") << true << int(E::Ends);
        QTest::newRow("pg rollback") << pg << QStringLiteral("rollback") << true << int(E::Ends);
        QTest::newRow("pg rollback to") << pg << QStringLiteral("rollback to savepoint s1") << true << int(E::Opens);
        // Oracle은 엔진이 DB에 물어본 값(inTransaction)으로 본다
        QTest::newRow("oracle") << ora << QStringLiteral("SELECT * FROM emp") << true << int(E::None);
        QTest::newRow("oracle commit") << ora << QStringLiteral("COMMIT") << true << int(E::None);
    }

    void transactionEffect()
    {
        QFETCH(int, dialect);
        QFETCH(QString, sql);
        QFETCH(bool, succeeded);
        QFETCH(int, effect);
        QCOMPARE(int(SqlSafety::transactionEffect(sql, SqlDialect(dialect), succeeded)), effect);
    }

    void autoCommitByDefault()
    {
        // Oracle만 수동 커밋으로 시작한다
        QVERIFY(!Db::autoCommitByDefault(DbType::Oracle));
        QVERIFY(Db::autoCommitByDefault(DbType::Tibero));
        QVERIFY(Db::autoCommitByDefault(DbType::PostgreSQL));
        QVERIFY(Db::autoCommitByDefault(DbType::MySQL));
        QVERIFY(Db::autoCommitByDefault(DbType::MariaDB));
    }

    void suggestsFixes()
    {
        const QString sql = QStringLiteral("SELECT e.emp_nmae FROM emp e");
        const QList<SqlIssue> issues = SqlInspect::inspect(sql, SqlDialect::Oracle, resolver());
        QCOMPARE(issues.size(), 1);
        QVERIFY(!issues.first().fixes.isEmpty());
        QCOMPARE(issues.first().fixes.first().title, QStringLiteral("Change to emp_name"));
        QCOMPARE(SqlInspect::apply(sql, issues.first().fixes.first().edits), QStringLiteral("SELECT e.emp_name FROM emp e"));
        QVERIFY(issues.first().message.contains(QStringLiteral("emp_nmae")));

        const QString ambiguous = QStringLiteral("SELECT dept_id FROM emp e JOIN dept d ON d.dept_id = e.dept_id");
        const QList<SqlIssue> found = SqlInspect::inspect(ambiguous, SqlDialect::Oracle, resolver());
        QCOMPARE(found.size(), 1);
        QCOMPARE(found.first().fixes.size(), 2);
        QCOMPARE(found.first().fixes[0].title, QStringLiteral("Qualify as e.dept_id"));
        QCOMPARE(SqlInspect::apply(ambiguous, found.first().fixes[1].edits),
                 QStringLiteral("SELECT d.dept_id FROM emp e JOIN dept d ON d.dept_id = e.dept_id"));
    }

    void expandsStar()
    {
        const QString one = QStringLiteral("SELECT * FROM emp");
        std::optional<SqlFix> fix = find(actions(one, 7), QStringLiteral("Expand"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(one, fix->edits),
                 QStringLiteral("SELECT emp_id, emp_name, email, dept_id, mgr_id, job, salary, hired_on, updated_on FROM emp"));

        const QString two = QStringLiteral("SELECT * FROM emp e JOIN dept d ON d.dept_id = e.dept_id");
        fix = find(actions(two, 8), QStringLiteral("Expand"));
        QVERIFY(fix);
        const QString expanded = SqlInspect::apply(two, fix->edits);
        QVERIFY2(expanded.startsWith(QStringLiteral("SELECT e.emp_id, e.emp_name,")), qPrintable(expanded));
        QVERIFY2(expanded.contains(QStringLiteral("\n       ")), qPrintable(expanded)); // 줄을 바꾸면 * 자리에 맞춘다
        QVERIFY2(expanded.contains(QStringLiteral("d.dept_id, d.dept_name, d.loc_id FROM")), qPrintable(expanded));

        const QString qualified = QStringLiteral("SELECT d.* FROM dept d");
        fix = find(actions(qualified, 9), QStringLiteral("Expand d.*"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(qualified, fix->edits), QStringLiteral("SELECT d.dept_id, d.dept_name, d.loc_id FROM dept d"));

        // 모르는 테이블이 있으면 펼치지 않는다
        QVERIFY(!find(actions(QStringLiteral("SELECT * FROM slow"), 7), QStringLiteral("Expand")));

        // 서브쿼리·CTE의 컬럼: 따옴표 없이 쓴 이름은 그 DB의 대소문자로 저장되니 따옴표를 붙이지 않는다
        const QString derived = QStringLiteral("select * from (select 1 a, 2 \"B\" from dual) x");
        fix = find(actions(derived, 7), QStringLiteral("Expand"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(derived, fix->edits), QStringLiteral("select a, b from (select 1 a, 2 \"B\" from dual) x")); // "B" = b
        const QString upper = QStringLiteral("SELECT * FROM (SELECT 1 a FROM dual) x");
        fix = find(actions(upper, 7), QStringLiteral("Expand"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(upper, fix->edits), QStringLiteral("SELECT A FROM (SELECT 1 a FROM dual) x"));
        const QString cte = QStringLiteral("with t (Id, \"Name\") as (select 1, 'x' from dual) select * from t");
        fix = find(actions(cte, int(cte.lastIndexOf(u'*'))), QStringLiteral("Expand"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(cte, fix->edits), QStringLiteral("with t (Id, \"Name\") as (select 1, 'x' from dual) select id, \"Name\" from t"));
        const QString pg = QStringLiteral("SELECT * FROM (SELECT 1 AS Total, 2 AS \"Mixed\") s");
        fix = find(actions(pg, 7, SqlDialect::PostgreSql), QStringLiteral("Expand"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(pg, fix->edits), QStringLiteral("SELECT total, \"Mixed\" FROM (SELECT 1 AS Total, 2 AS \"Mixed\") s"));
    }

    void addsAlias()
    {
        const QString sql = QStringLiteral("SELECT emp.emp_name FROM emp WHERE emp.dept_id = 1");
        std::optional<SqlFix> fix = find(actions(sql, int(sql.indexOf(QStringLiteral("FROM emp"))) + 6), QStringLiteral("Add alias"));
        QVERIFY(fix);
        QCOMPARE(fix->title, QStringLiteral("Add alias e to emp"));
        QCOMPARE(SqlInspect::apply(sql, fix->edits), QStringLiteral("SELECT e.emp_name FROM emp e WHERE e.dept_id = 1"));

        QCOMPARE(SqlInspect::aliasFor(QStringLiteral("order_items"), {}), QStringLiteral("oi"));
        QCOMPARE(SqlInspect::aliasFor(QStringLiteral("EMP"), {QStringLiteral("E")}), QStringLiteral("e2"));
        QCOMPARE(SqlInspect::aliasFor(QStringLiteral("dept_office"), {}), QStringLiteral("do2")); // DO는 키워드
    }

    void qualifiesColumns()
    {
        const QString sql = QStringLiteral("SELECT emp_name, dept_name FROM emp e JOIN dept d ON d.dept_id = e.dept_id WHERE salary > 0");
        std::optional<SqlFix> fix = find(actions(sql, 0), QStringLiteral("Qualify columns"));
        QVERIFY(fix);
        QCOMPARE(SqlInspect::apply(sql, fix->edits),
                 QStringLiteral("SELECT e.emp_name, d.dept_name FROM emp e JOIN dept d ON d.dept_id = e.dept_id WHERE e.salary > 0"));
        // 테이블이 하나면 내놓지 않는다
        QVERIFY(!find(actions(QStringLiteral("SELECT emp_name FROM emp"), 0), QStringLiteral("Qualify columns")));
    }

    // 자동완성과 함께 쓰는 토큰 나누기
    void lexerAndCompletion()
    {
        auto kinds = [](const QString &sql, SqlDialect dialect) {
            QString out;
            for (const SqlToken &token : SqlLexer::tokenize(sql, dialect))
                out += QString::number(int(token.type));
            return out;
        };
        // Word=0 Quoted=1 String=2 Number=3 Punct=4 Comment=5
        QCOMPARE(kinds(QStringLiteral("q'[it's]' x"), SqlDialect::Oracle), QStringLiteral("20"));
        QCOMPARE(kinds(QStringLiteral("\"a\" `b` 'c\\'d'"), SqlDialect::MySql), QStringLiteral("212"));
        QCOMPARE(kinds(QStringLiteral("E'a\\'b' $$ x ' $$ $1"), SqlDialect::PostgreSql), QStringLiteral("22" "43"));
        QCOMPARE(kinds(QStringLiteral("\"a\" -- c"), SqlDialect::Oracle), QStringLiteral("15"));

        using Kind = SqlCompletionContext::Kind;
        QCOMPARE(SqlCompletion::analyze(QStringLiteral("SELECT * FROM "), 14, SqlDialect::Oracle).kind, Kind::Table);
        const SqlCompletionContext column = SqlCompletion::analyze(QStringLiteral("SELECT e. FROM emp e"), 9, SqlDialect::Oracle);
        QCOMPARE(column.kind, Kind::Column);
        QCOMPARE(column.qualifier, QStringLiteral("e"));
        QCOMPARE(column.tables.size(), 1);
        QCOMPARE(SqlCompletion::analyze(QStringLiteral("SELECT 'ab"), 10, SqlDialect::Oracle).kind, Kind::None);
        QCOMPARE(SqlCompletion::analyze(QStringLiteral("SELECT \"ab"), 10, SqlDialect::MySql).kind, Kind::None); // MySQL "..."은 문자열
        QCOMPARE(SqlCompletion::analyze(QStringLiteral("SELECT \"ab"), 10, SqlDialect::Oracle).quoted, true);
    }
};

QTEST_GUILESS_MAIN(SqlInspectTest)
#include "SqlInspectTest.moc"
