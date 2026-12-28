#include "core/SensitiveData.h"

#include <QtTest>

// AI에 보내기 전에 가리는 규칙: 컬럼 이름, SQL의 별칭, 값의 모양
class SensitiveDataTest : public QObject
{
    Q_OBJECT

private:
    static QString hidden(const QString &sql, const QStringList &columns, SqlDialect dialect = SqlDialect::Oracle)
    {
        const QList<bool> flags = SensitiveData().columns(sql, columns, dialect);
        QStringList names;
        for (int i = 0; i < columns.size(); ++i) {
            if (flags.value(i))
                names << columns.at(i);
        }
        return names.join(u',');
    }

private slots:
    void columnNames_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("masked");
        for (const char *name : {"JUMIN_NO", "jumin", "CUST_TEL", "TEL_NO", "telNo", "TELNO", "TEL1", "HOME_PHONE_NUMBER", "hp", "HP_NO", "EMAIL", "e_mail", "userEmail",
                                 "EMAIL_ADDR", "ADDR", "ADDR2", "HOME_ADDRESS", "PASSWORD", "LOGIN_PWD", "ACCESS_TOKEN", "API_KEY", "CARD_NO", "CARDNO",
                                 "ACCT_NO", "BIRTH_DT", "BIRTH_DATE", "SSN", "고객전화번호", "이메일주소"})
            QTest::newRow(name) << QString::fromUtf8(name) << true;
        for (const char *name : {"ID", "HOTEL", "HOTEL_NM", "TELLER_ID", "EMAIL_YN", "PHONE_CNT", "PWD_CHG_DT", "ADDR_TYPE", "IP_ADDR", "MAC_ADDR", "CLIENT_IP_ADDRESS",
                                 "CARD_CD", "ACCT_ID", "ORDER_NO", "SHP_NO", "CUST_NM", "AMOUNT", "TOKENS_USED_CNT", "주문번호", "STATUS"})
            QTest::newRow(name) << QString::fromUtf8(name) << false;
    }
    void columnNames()
    {
        QFETCH(QString, name);
        QFETCH(bool, masked);
        QCOMPARE(SensitiveData().matchesColumn(name), masked);
    }

    void customPatterns()
    {
        const SensitiveData rules({QStringLiteral("cust_nm"), QStringLiteral("  *_ENC "), QString(), QStringLiteral("TEL"), QStringLiteral("!SHOP_TEL"),
                                   QStringLiteral("고객명")});
        QVERIFY(rules.matchesColumn("CUST_NM"));
        QVERIFY(rules.matchesColumn("custNm"));
        QVERIFY(rules.matchesColumn("card_enc"));
        QVERIFY(!rules.matchesColumn("card_encoding"));
        QVERIFY(rules.matchesColumn("HOME_TEL"));
        QVERIFY(!rules.matchesColumn("SHOP_TEL"));
        QVERIFY(rules.matchesColumn(QStringLiteral("주문고객명")));
        QVERIFY(!rules.matchesColumn("EMAIL")); // 기본 목록을 바꾸면 그 목록만
    }

    void aliases()
    {
        QCOMPARE(hidden("select id, tel_no from cust", {"ID", "TEL_NO"}), QStringLiteral("TEL_NO"));
        QCOMPARE(hidden("select id, tel_no as x from cust", {"ID", "X"}), QStringLiteral("X"));
        QCOMPARE(hidden("select c.id a, substr(c.jumin_no, 1, 6) b from cust c", {"A", "B"}), QStringLiteral("B"));
        QCOMPARE(hidden("select substr(jumin, 1, 6) || '-' || id \"key\" from cust", {"key"}), QStringLiteral("key"));
        QCOMPARE(hidden("select id as tel from cust", {"TEL"}), QStringLiteral("TEL")); // 별칭으로만 봐도 가린다
        // 하위 조회, WITH, *
        QCOMPARE(hidden("select a, b from (select id a, email b from cust)", {"A", "B"}), QStringLiteral("B"));
        QCOMPARE(hidden("select * from (select id a, email b from cust)", {"A", "B"}), QStringLiteral("B"));
        QCOMPARE(hidden("with t as (select id a, upper(email) b from cust), u as (select a, b as c from t) select * from u", {"A", "C"}), QStringLiteral("C"));
        QCOMPARE(hidden("with t (a, b) as (select id, email from cust) select a, b from t", {"A", "B"}), QStringLiteral("B"));
        QCOMPARE(hidden("select t.a, t.b from (select id, email from cust) as t (a, b)", {"a", "b"}, SqlDialect::PostgreSql), QStringLiteral("b"));
        QCOMPARE(hidden("select id, (select tel from cust c where c.id = o.id) x from ord o", {"ID", "X"}), QStringLiteral("X"));
        // UNION: 이름은 첫 조회의 것
        QCOMPARE(hidden("select 'x' v, id from ord union all select email, id from cust", {"V", "ID"}), QStringLiteral("V"));
        QCOMPARE(hidden("select v from (select 'x' v, id from ord union all select email, id from cust)", {"V"}), QStringLiteral("V"));
    }

    void harmlessUses()
    {
        QCOMPARE(hidden("select count(distinct email) n, length(tel_no) l, id from cust", {"N", "L", "ID"}), QString());
        QCOMPARE(hidden("select case when email is null then 'N' else 'Y' end has_mail from cust", {"HAS_MAIL"}), QString());
        QCOMPARE(hidden("select case when id = 1 then email else 'Y' end v from cust", {"V"}), QStringLiteral("V"));
        QCOMPARE(hidden("select id from cust where email like '%x%' order by tel_no", {"ID"}), QString());
        QCOMPARE(hidden("select (select count(*) from cust c where c.email = o.email) n from ord o", {"N"}), QString());
        QCOMPARE(hidden("select addr.city, addr.id from addr", {"CITY", "ID"}), QString()); // 테이블 이름은 보지 않는다
        QCOMPARE(hidden("select 'email' kind, id /* tel */ from cust", {"KIND", "ID"}), QString());
        // 별칭이 없는 식: 이름이 식 그대로다
        QCOMPARE(hidden("select count(email), max(email) from cust", {"COUNT(EMAIL)", "MAX(EMAIL)"}), QStringLiteral("MAX(EMAIL)"));
        QCOMPARE(hidden("select * from (select count(email), max(email) from cust)", {"COUNT(EMAIL)", "MAX(EMAIL)"}), QStringLiteral("MAX(EMAIL)"));
        QCOMPARE(hidden("select substr(email, 1, 3) from cust", {"substr"}, SqlDialect::PostgreSql), QStringLiteral("substr"));
        QCOMPARE(hidden("show tables", {"Tables_in_x"}, SqlDialect::MySql), QString());
        QCOMPARE(hidden("", {"A", "TEL"}), QStringLiteral("TEL"));
    }

    void valueShapes()
    {
        // 검증 번호가 맞는 만든 번호
        auto resident = [](const QString &twelve) {
            for (int d = 0; d < 10; ++d) {
                if (SensitiveData::isResidentNumber(twelve + QString::number(d)))
                    return twelve + QString::number(d);
            }
            return QString();
        };
        const QString rrn = resident(QStringLiteral("900101100000"));
        QCOMPARE(rrn.size(), 13);
        QVERIFY(!SensitiveData::isResidentNumber(QStringLiteral("991301100000") + rrn.back())); // 13월
        QVERIFY(SensitiveData::isCardNumber("4111111111111111"));
        QVERIFY(!SensitiveData::isCardNumber("4111111111111112"));

        const QString m = QStringLiteral("[masked]");
        QCOMPARE(SensitiveData::maskText(QStringLiteral("a 900101-1234567 b")), QStringLiteral("a %1 b").arg(m)); // 줄표가 있으면 모양만으로
        QCOMPARE(SensitiveData::maskText(rrn), m);
        QCOMPARE(SensitiveData::maskText(QStringLiteral("010-1234-5678, 01012345678, +82 10-1234-5678, 02-123-4567")), QStringLiteral("%1, %1, %1, %1").arg(m));
        QCOMPARE(SensitiveData::maskText(QStringLiteral("where email = 'kim.lee+1@example.co.kr'")), QStringLiteral("where email = '%1'").arg(m));
        QCOMPARE(SensitiveData::maskText(QStringLiteral("4111-1111-1111-1111 / 4111111111111111")), QStringLiteral("%1 / %1").arg(m));
        // 닮았지만 아닌 것
        for (const QString &text : {QStringLiteral("2026-12-28 10:11:12"), QStringLiteral("20261228101112"), QStringLiteral("1234567890123"), QStringLiteral("12345678"),
                                    QStringLiteral("4111111111111112"), QStringLiteral("a@b"), QStringLiteral("dba_users@dblink"), QStringLiteral("0.0102345678"),
                                    QStringLiteral("9010112345678901"), QStringLiteral("10.20.30.40"), QStringLiteral("550e8400-e29b-41d4-a716-446655440000")})
            QCOMPARE(SensitiveData::maskText(text), text);
    }

    void resultMasker()
    {
        ResultMasker masker(true, SensitiveData::defaultPatterns(), "select id, tel_no t, memo, doc from cust", {"ID", "T", "MEMO", "DOC"}, SqlDialect::Oracle);
        QCOMPARE(masker.maskedColumns(), QStringList{"T"});
        QCOMPARE(masker.cell(0, "7"), QStringLiteral("7"));
        QCOMPARE(masker.cell(1, "777-1"), QStringLiteral("[masked 1]"));
        QCOMPARE(masker.cell(1, "777-2"), QStringLiteral("[masked 2]"));
        QCOMPARE(masker.cell(1, "777-1"), QStringLiteral("[masked 1]")); // 같은 값은 같은 번호
        QCOMPARE(masker.cell(1, QString()), QString());
        QCOMPARE(masker.hiddenValues(), 3);
        QCOMPARE(masker.cell(2, "call 010-1234-5678"), QStringLiteral("call [masked]"));
        QCOMPARE(masker.cell(3, R"({"id":1,"phone":"777","sub":[{"email":null,"pwd":"x"}]})"),
                 QStringLiteral(R"({"id":1,"phone":"[masked]","sub":[{"email":null,"pwd":"[masked]"}]})"));
        QCOMPARE(masker.cell(3, R"({"id":1})"), QStringLiteral(R"({"id":1})"));
        QCOMPARE(masker.hiddenValues(), 5);

        ResultMasker off(false, SensitiveData::defaultPatterns(), "select tel_no from cust", {"TEL_NO"}, SqlDialect::Oracle);
        QCOMPARE(off.cell(0, "010-1234-5678"), QStringLiteral("010-1234-5678"));
        QVERIFY(off.maskedColumns().isEmpty());
        QCOMPARE(off.hiddenValues(), 0);
    }
};

QTEST_GUILESS_MAIN(SensitiveDataTest)
#include "SensitiveDataTest.moc"
