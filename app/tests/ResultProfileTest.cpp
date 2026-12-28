#include "core/ResultProfile.h"
#include "core/SensitiveData.h"
#include "ui/AiResultTools.h"

#include <QCborArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QtTest>

using ResultChart::Kind;
using ResultChart::Type;

// 결과 분석: 컬럼 통계(ResultProfile)와 AI가 읽는 글·차트 설정(AiResultTools)
class ResultProfileTest : public QObject
{
    Q_OBJECT

private:
    // 120일의 매출: 3월 2일이 빠지고, 한 행의 금액이 크게 벗어나고, 지점 이름이 섞여 있다
    static AiResult sales()
    {
        AiResult result;
        result.id = 7;
        result.tab = QStringLiteral("Query 1");
        result.sql = QStringLiteral("SELECT d, shop, amt, tel_no AS contact FROM sales");
        result.dialect = SqlDialect::Oracle;
        result.types = {"DATE", "VARCHAR2", "NUMBER", "VARCHAR2"};
        result.table.names = QStringList{"D", "SHOP", "AMT", "CONTACT"};
        result.table.numeric = {false, false, true, false};
        QDate day(2026, 1, 1);
        for (int i = 0; i < 120; ++i, day = day.addDays(1)) {
            if (day == QDate(2026, 3, 2))
                day = day.addDays(1);
            QCborValue shop = i % 3 == 0 ? QStringLiteral("SEOUL") : QStringLiteral("BUSAN");
            if (i == 5)
                shop = QStringLiteral("Seoul ");
            if (i == 9)
                shop = QStringLiteral("  ");
            QCborValue amount = i == 40 ? QCborValue(999999) : QCborValue(100 + i % 10);
            if (i == 50)
                amount = QCborValue::Null;
            result.table.rows.append(QCborArray{day.toString(Qt::ISODate), shop, amount, i % 2 ? QStringLiteral("555-1") : QStringLiteral("555-2")});
        }
        result.table.rows.append(result.table.rows.first()); // 똑같은 행
        result.table.totalRows = int(result.table.rows.size());
        result.loadedRows = result.table.totalRows;
        return result;
    }

    static AiDbTools::Context::QueryPolicy policy() { return {100, true, true, SensitiveData::defaultPatterns()}; }

private slots:
    void statistics()
    {
        const ResultProfile::Profile p = ResultProfile::of(sales().table);
        QCOMPARE(p.rows, 121);
        QCOMPARE(p.duplicates, 1);
        const ResultProfile::Column &date = p.columns.at(0);
        QCOMPARE(date.kind, Kind::Date);
        QCOMPARE(date.distinct, 120);
        QCOMPARE(date.minRow, 0);
        QCOMPARE(date.maxRow, 119);
        QCOMPARE(date.missingDays, 1);
        QCOMPARE(date.missing, QList<QDate>{QDate(2026, 3, 2)});
        const ResultProfile::Column &shop = p.columns.at(1);
        QCOMPARE(shop.kind, Kind::Text);
        QCOMPARE(shop.distinct, 4);
        QCOMPARE(shop.blanks, 1);
        QCOMPARE(shop.padded, 1);
        QCOMPARE(shop.variants, 1); // SEOUL / "Seoul "
        QCOMPARE(shop.top.first().second, 79);
        const ResultProfile::Column &amount = p.columns.at(2);
        QCOMPARE(amount.nulls, 1);
        QCOMPARE(amount.values, 120);
        QCOMPARE(amount.outliers, 1);
        QCOMPARE(amount.outlierRows, QList<int>{40});
        QCOMPARE(amount.maxRow, 40);
        QVERIFY(amount.mean > 8000 && amount.sum > 1000000);
    }

    void quietCases()
    {
        ResultChart::Table table;
        table.names = QStringList{"ID", "CODE", "WHEN"};
        table.numeric = {true, false, false};
        QVERIFY(ResultProfile::of(table).columns.at(0).minRow < 0); // 행이 없다
        for (int i = 0; i < 40; ++i) {
            // ID: 번호 컬럼은 벗어난 값을 말하지 않는다. CODE: 숫자로 읽히는 글 속의 한 글자. WHEN: 달마다 하루라 빠진 날이 아니다
            table.rows.append(QCborArray{i == 39 ? 9000000 : i, i == 20 ? QStringLiteral("X1") : QString::number(1000 + i),
                                         QDate(2020, 1, 1).addMonths(i).toString(Qt::ISODate)});
        }
        const ResultProfile::Profile p = ResultProfile::of(table);
        QCOMPARE(p.duplicates, 0);
        QCOMPARE(p.columns.at(0).outliers, 0);
        QCOMPARE(p.columns.at(1).mostly, Kind::Number);
        QCOMPARE(p.columns.at(1).misfitRows, QList<int>{20});
        QVERIFY(p.columns.at(1).top.isEmpty()); // 모두 다르다
        QCOMPARE(p.columns.at(2).missingDays, 0);
    }

    void largeResultIsFast()
    {
        ResultChart::Table table;
        for (int c = 0; c < 20; ++c) {
            table.names << QStringLiteral("C%1").arg(c);
            table.numeric << (c % 2 == 0);
        }
        for (int r = 0; r < AiResultTools::kMaxRows / 2; ++r) {
            QCborArray row;
            for (int c = 0; c < 20; ++c)
                row.append(c % 2 == 0 ? QCborValue(r * c % 1000) : QCborValue(QStringLiteral("value %1").arg(r % (c * 50))));
            table.rows.append(row);
        }
        QElapsedTimer clock;
        clock.start();
        QCOMPARE(ResultProfile::of(table).rows, AiResultTools::kMaxRows / 2);
        qInfo() << "50,000 rows x 20 columns:" << clock.elapsed() << "ms";
        QVERIFY(clock.elapsed() < 8000);
    }

    void readsResult()
    {
        const AiResult result = sales();
        bool isError = true;
        QString text = AiResultTools::read(result, policy(), {}, &isError);
        QVERIFY(!isError);
        if (qEnvironmentVariableIsSet("DBARO_TEST_SHOW_AI"))
            qInfo().noquote() << text;
        QVERIFY(text.startsWith("Result in the user's query tab \"Query 1\": 121 row(s), 4 column(s).\nSQL:\nSELECT d, shop"));
        QVERIFY(text.contains("1. D DATE: 121 value(s), 0 NULL, 120 distinct; 2026-01-01 .. 2026-05-01; 1 day(s) in between have no row: 2026-03-02"));
        QVERIFY(text.contains("1 far from the rest: 999999 (row 41)"));
        QVERIFY(text.contains("most common: BUSAN (79), SEOUL (40)") && text.contains("written in more than one way"));
        QVERIFY(text.contains("1 row(s) are exact duplicates"));
        QVERIFY(text.contains("Rows 1-30 of 121, in the user's order:\nrow | D | SHOP | AMT | CONTACT\n1 | 2026-01-01 | SEOUL | 100 | [masked"));
        QVERIFY(!text.contains("555-") && text.contains("4. CONTACT VARCHAR2: 121 value(s), 0 NULL, 2 distinct; values masked; most common: [masked 1] (61), [masked 2] (60)"));
        QVERIFY(text.contains("masked columns: CONTACT"));

        // 가리키는 행만 다시
        text = AiResultTools::read(result, policy(), QJsonObject{{"from_row", 41}, {"rows", 2}}, &isError);
        QVERIFY(!isError && !text.contains("SQL:") && !text.contains("distinct"));
        QVERIFY(text.contains("Rows 41-42 of 121") && text.contains("\n41 | 2026-02-10 | BUSAN | 999999 | ") && !text.contains("\n43 | "));
        text = AiResultTools::read(result, policy(), QJsonObject{{"from_row", 500}}, &isError);
        QVERIFY(isError && text.contains("no row 500"));

        // 거른 결과, 남은 행
        AiResult part = result;
        part.loadedRows = 5000;
        part.table.more = true;
        text = AiResultTools::read(part, policy(), {}, &isError);
        QVERIFY(text.contains("121 row(s) shown by the user's filter, of 5,000 loaded") && text.contains("more rows that are not loaded"));

        // 값을 보내지 않는 설정
        AiDbTools::Context::QueryPolicy noRows = policy();
        noRows.sendRows = false;
        text = AiResultTools::read(result, noRows, {}, &isError);
        QVERIFY(!isError && text.contains("121 row(s)") && text.contains("Columns: D DATE, SHOP VARCHAR2"));
        QVERIFY(!text.contains("999999") && !text.contains("BUSAN") && !text.contains("distinct"));

        text = AiResultTools::read({}, policy(), {}, &isError);
        QVERIFY(isError);
    }

    // 숫자로만 적은 전화번호 컬럼: 이름으로는 모르지만 통계로도 새지 않는다
    void digitsThatArePersonal()
    {
        AiResult result;
        result.id = 1;
        result.sql = QStringLiteral("select v from t");
        result.types = {"VARCHAR2"};
        result.table.names = QStringList{"V"};
        result.table.numeric = {false};
        for (int i = 0; i < 30; ++i)
            result.table.rows.append(QCborArray{QStringLiteral("010%1").arg(11112222 + i)});
        result.table.totalRows = result.loadedRows = 30;
        bool isError = false;
        const QString text = AiResultTools::read(result, policy(), {}, &isError);
        QVERIFY2(!text.contains("1111") && text.contains("values masked") && !text.contains("mean"), qPrintable(text));
    }

    void chartSpecs()
    {
        const AiResult result = sales();
        QString problem;
        ResultChart::Spec spec = AiResultTools::chart(result, QJsonObject{{"type", "line"}, {"x", "d"}, {"y", QJsonArray{"amt"}}, {"stacked", true}}, &problem);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(spec, (ResultChart::Spec{Type::Line, 0, {2}, false})); // 선은 쌓지 않는다
        QCOMPARE(AiResultTools::chartShown(result, spec), QStringLiteral("The user now sees this chart in the result pane: line, X D, values AMT."));
        AiResultTools::chart(result, QJsonObject{{"type", "bar"}, {"x", "nope"}, {"y", QJsonArray{"AMT"}}}, &problem);
        QVERIFY(problem.contains("no column \"nope\"") && problem.contains("AMT (number)") && problem.contains("D (date)"));
        problem.clear();
        AiResultTools::chart(result, QJsonObject{{"type", "bar"}, {"x", "D"}, {"y", QJsonArray{"SHOP"}}}, &problem);
        QVERIFY(problem.contains("not a number column"));
        problem.clear();
        AiResultTools::chart(result, QJsonObject{{"type", "bar"}, {"x", "AMT"}, {"y", QJsonArray{"AMT"}}}, &problem);
        QVERIFY(problem.contains("at least one"));
        problem.clear();
        AiResultTools::chart(result, QJsonObject{{"type", "radar"}, {"y", QJsonArray{"AMT"}}}, &problem);
        QVERIFY(problem.contains("radar"));
    }
};

QTEST_GUILESS_MAIN(ResultProfileTest)
#include "ResultProfileTest.moc"
