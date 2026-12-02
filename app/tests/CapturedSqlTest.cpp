// Top SQL에서 Oracle SQL_ID를 쿼리 탭으로 열 때의 글과 바인드 값 (엔진 monitorSqlBinds 결과에서)
#include "core/CapturedSql.h"
#include "core/SqlBinds.h"

#include <QCborArray>
#include <QTest>

class CapturedSqlTest : public QObject
{
    Q_OBJECT

private:
    static QCborMap bind(const QString &name, const QString &type, const QCborValue &value, bool known = true,
                         const QString &source = QStringLiteral("captured"))
    {
        QCborMap b;
        b.insert(QStringLiteral("name"), name);
        b.insert(QStringLiteral("dataType"), type);
        b.insert(QStringLiteral("value"), value);
        b.insert(QStringLiteral("known"), known);
        b.insert(QStringLiteral("source"), known ? QCborValue(source) : QCborValue(QCborSimpleType::Null));
        b.insert(QStringLiteral("capturedAt"), known && source == QStringLiteral("captured") ? QCborValue(QStringLiteral("2026-12-02 10:15:03"))
                                                                                            : QCborValue(QCborSimpleType::Null));
        return b;
    }

private slots:
    void bindValues()
    {
        using Type = SqlBinds::Value::Type;
        auto value = [](const QCborMap &b) { return CapturedSql::oracleBindValue(b); };
        QCOMPARE(value(bind(QStringLiteral(":1"), QStringLiteral("VARCHAR2(32)"), QStringLiteral("NEW")))->type, Type::Text);
        QCOMPARE(value(bind(QStringLiteral(":2"), QStringLiteral("NUMBER"), QStringLiteral("10")))->type, Type::Auto);
        const auto date = value(bind(QStringLiteral(":3"), QStringLiteral("DATE"), QStringLiteral("2026-12-02 10:15:03")));
        QCOMPARE(date->type, Type::Raw);
        QCOMPARE(date->text, QStringLiteral("TO_DATE('2026-12-02 10:15:03', 'YYYY-MM-DD HH24:MI:SS')"));
        QCOMPARE(value(bind(QStringLiteral(":4"), QStringLiteral("TIMESTAMP"), QStringLiteral("2026-12-02 10:15:03.5")))->text,
                 QStringLiteral("TO_TIMESTAMP('2026-12-02 10:15:03.5', 'YYYY-MM-DD HH24:MI:SS.FF')"));
        QCOMPARE(value(bind(QStringLiteral(":5"), QStringLiteral("VARCHAR2(32)"), QCborValue(QCborSimpleType::Null)))->type, Type::Null);
        QVERIFY(!value(bind(QStringLiteral(":6"), QStringLiteral("VARCHAR2(32)"), QCborValue(QCborSimpleType::Null), false)));
        QCOMPARE(CapturedSql::literalText({Type::Text, QStringLiteral("it's")}), QStringLiteral("'it''s'"));
    }

    void tabTextFillsEveryBindTheDialogAsks()
    {
        QCborMap result;
        result.insert(QStringLiteral("found"), true);
        result.insert(QStringLiteral("child"), 0);
        result.insert(QStringLiteral("planHash"), QStringLiteral("1234567890"));
        result.insert(QStringLiteral("schema"), QStringLiteral("SALES"));
        result.insert(QStringLiteral("sql"), QStringLiteral("SELECT order_id FROM orders_v WHERE status IN (:1, :2) "
                                                            "AND region = :\"SYS_B_0\" AND order_dt > :b3 "));
        result.insert(QStringLiteral("binds"),
                      QCborArray{bind(QStringLiteral(":1"), QStringLiteral("VARCHAR2(32)"), QStringLiteral("NEW")),
                                 bind(QStringLiteral(":2"), QStringLiteral("VARCHAR2(32)"), QStringLiteral("HOLD"), true, QStringLiteral("peeked")),
                                 bind(QStringLiteral(":SYS_B_0"), QStringLiteral("CHAR(2)"), QStringLiteral("KR")),
                                 bind(QStringLiteral(":B3"), QStringLiteral("DATE"), QCborValue(QCborSimpleType::Null), false)});
        QHash<QString, SqlBinds::Value> binds;
        const QString text = CapturedSql::oracleTabText(QStringLiteral("9babjv8yq8ru3"), result, &binds);

        QVERIFY2(text.startsWith(QStringLiteral("-- SQL_ID 9babjv8yq8ru3 · child 0 · plan hash value 1234567890 · parsed by SALES\n")), qPrintable(text));
        QVERIFY(text.contains(QStringLiteral("--   :1 = 'NEW'   VARCHAR2(32)\n")));
        QVERIFY(text.contains(QStringLiteral("--   :2 = 'HOLD'   VARCHAR2(32)   (peeked when the plan was made)\n")));
        QVERIFY(text.contains(QStringLiteral("--   :B3 = (not captured)   DATE\n")));
        QVERIFY(text.contains(QStringLiteral("-- Captured 2026-12-02 10:15:03 (V$SQL_BIND_CAPTURE)\n")));
        // :"SYS_B_0" 은 따옴표를 떼고, 끝에 ; 를 붙인다
        QVERIFY2(text.endsWith(QStringLiteral("region = :SYS_B_0 AND order_dt > :b3;\n")), qPrintable(text));

        // 쿼리 탭이 실행할 때 찾는 바인드 변수 가운데 잡은 값이 있는 것은 모두 미리 채워진다
        QList<BindVariable> variables;
        int positional = 0;
        SqlBinds::scan(text, SqlDialect::Oracle, &variables, &positional);
        QStringList keys;
        for (const BindVariable &variable : std::as_const(variables))
            keys << variable.key();
        QCOMPARE(keys, (QStringList{QStringLiteral(":1"), QStringLiteral(":2"), QStringLiteral(":SYS_B_0"), QStringLiteral(":B3")}));
        QCOMPARE(binds.size(), 3);
        QCOMPARE(binds.value(QStringLiteral(":1")).text, QStringLiteral("NEW"));
        QCOMPARE(binds.value(QStringLiteral(":SYS_B_0")).text, QStringLiteral("KR"));
        QVERIFY(!binds.contains(QStringLiteral(":B3"))); // 잡지 못한 값은 사용자가 넣는다
    }
};

QTEST_MAIN(CapturedSqlTest)
#include "CapturedSqlTest.moc"
