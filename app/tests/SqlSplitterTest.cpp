// SqlSplitter: 닫히지 않은 /* 주석 알아보기.
// CLI는 스크립트를 한 줄씩 받는다. 파일 맨 위의 여러 줄 주석(/* ... */)이 닫히기 전에 주석 안의 줄을
// 명령이나 문장으로 보면, 그 뒤의 ACCEPT·VARIABLE까지 한 문장으로 묶여 실행되지 않았다.
#include "core/SqlSplitter.h"

#include <QtTest>

class SqlSplitterTest : public QObject
{
    Q_OBJECT

private slots:
    void openComment_data();
    void openComment();
};

void SqlSplitterTest::openComment_data()
{
    QTest::addColumn<QString>("script");
    QTest::addColumn<bool>("open");
    QTest::addColumn<int>("statements");

    QTest::newRow("comment starts") << QStringLiteral("/*\n") << true << 0;
    QTest::newRow("comment body") << QStringLiteral("/*\n\tdaily.sql\n\t2022.01.19, header\n") << true << 0;
    QTest::newRow("comment closed") << QStringLiteral("/*\n\tdaily.sql\n*/\n") << false << 0;
    QTest::newRow("one line comment") << QStringLiteral("/* note */\n") << false << 0;
    QTest::newRow("in line comment") << QStringLiteral("-- see /* here\n") << false << 0;
    QTest::newRow("in string") << QStringLiteral("select '/*' from dual;\n") << false << 1;
    QTest::newRow("in q quote") << QStringLiteral("select q'[/*]' from dual;\n") << false << 1;
    QTest::newRow("in quoted name") << QStringLiteral("select 1 \"/*\" from dual;\n") << false << 1;
    QTest::newRow("after statement") << QStringLiteral("select 1 from dual; /* trailing\n") << true << 1;
    QTest::newRow("inside statement") << QStringLiteral("select 1 /* why\n") << true << 1;
    QTest::newRow("closed then code") << QStringLiteral("/* a */ select 1 from dual;\n") << false << 1;
}

void SqlSplitterTest::openComment()
{
    QFETCH(QString, script);
    QFETCH(bool, open);
    QFETCH(int, statements);

    for (const SqlDialect dialect : {SqlDialect::Oracle, SqlDialect::PostgreSql, SqlDialect::MySql}) {
        if (dialect != SqlDialect::Oracle && script.contains(QStringLiteral("q'[")))
            continue; // q'[...]'는 Oracle 문자열
        bool openComment = !open; // 반대 값으로 두어 함수가 꼭 정하는지 본다
        const QList<SqlStatement> result = SqlSplitter::split(script, dialect, &openComment);
        QCOMPARE(openComment, open);
        QCOMPARE(result.size(), statements);
    }
    // 알 필요가 없으면 넘기지 않아도 된다
    QCOMPARE(SqlSplitter::split(script, SqlDialect::Oracle).size(), statements);
}

QTEST_GUILESS_MAIN(SqlSplitterTest)
#include "SqlSplitterTest.moc"
