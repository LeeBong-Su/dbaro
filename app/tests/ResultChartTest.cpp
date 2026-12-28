// 결과 차트: 값 읽기, 컬럼 종류, 축·값 컬럼 고르기, 차트 데이터와 눈금, 결과 창의 차트 화면
#include "core/ResultChart.h"
#include "ui/ChartPanel.h"
#include "ui/ChartView.h"
#include "ui/ResultModel.h"
#include "ui/Language.h"
#include "ui/ResultPanel.h"
#include "ui/Theme.h"

#include <QAction>
#include <QCborMap>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QLabel>
#include <QMenu>
#include <QSettings>
#include <QTableView>
#include <QTableWidget>
#include <QTimeZone>
#include <QToolButton>
#include <QtTest>

#include <cmath>

using namespace ResultChart;

namespace {

QCborValue v(const char *text)
{
    return QCborValue(QString::fromUtf8(text));
}

Table table(const QStringList &names, const QList<bool> &numeric, const QList<QCborArray> &rows)
{
    Table t;
    t.names = names;
    t.numeric = numeric;
    t.rows = rows;
    return t;
}

QCborArray columns(const QList<QPair<QString, bool>> &list)
{
    QCborArray array;
    for (const auto &[name, numeric] : list) {
        QCborMap column;
        column.insert(QStringLiteral("name"), name);
        column.insert(QStringLiteral("typeName"), numeric ? QStringLiteral("NUMBER") : QStringLiteral("VARCHAR"));
        column.insert(QStringLiteral("numeric"), numeric);
        array.append(column);
    }
    return array;
}

QCborArray rowsOf(const QList<QCborArray> &rows)
{
    QCborArray array;
    for (const QCborArray &row : rows)
        array.append(row);
    return array;
}

qint64 utcMs(int y, int m, int d, int h = 0, int min = 0, int s = 0, int ms = 0)
{
    return QDateTime(QDate(y, m, d), QTime(h, min, s, ms), QTimeZone::UTC).toMSecsSinceEpoch();
}

} // namespace

class ResultChartTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroChartTest"));
        QCoreApplication::setApplicationName(QStringLiteral("DBaroChartTest"));
        QSettings().clear();
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    }

    void cleanupTestCase()
    {
        QSettings().clear();
    }

    void readsValues()
    {
        QCOMPARE(number(QCborValue(42)).value(), 42.0);
        QCOMPARE(number(QCborValue(1.5)).value(), 1.5);
        QCOMPARE(number(v("123.45")).value(), 123.45);   // NUMERIC은 글로 온다
        QCOMPARE(number(v(" -2 ")).value(), -2.0);
        QVERIFY(!number(v("abc")));
        QVERIFY(!number(v("2026-01-02")));
        QVERIFY(!number(QCborValue(QCborValue::Null)));
        QVERIFY(!number(QCborValue(true)));

        QCOMPARE(dateMs(v("2026-03-04")).value(), utcMs(2026, 3, 4));
        QCOMPARE(dateMs(v("2026-03-04 05:06:07.5")).value(), utcMs(2026, 3, 4, 5, 6, 7, 500));
        QCOMPARE(dateMs(v("2026-03-04T05:06")).value(), utcMs(2026, 3, 4, 5, 6));
        QCOMPARE(dateMs(v("2026-03-04 05:06:07+09:00")).value(), utcMs(2026, 3, 4, 5, 6, 7)); // 시간대는 보지 않는다
        QVERIFY(!dateMs(v("2026-02-30")));
        QVERIFY(!dateMs(v("20260304")));
        QVERIFY(!dateMs(QCborValue(20260304)));

        QCOMPARE(text(QCborValue(QCborValue::Null)), QStringLiteral("<null>"));
        QCOMPARE(text(v("a\nb")), QStringLiteral("a b"));
    }

    void classifiesColumns()
    {
        const Table t = table({"NAME", "HIRED", "SAL", "CNT", "MIXED", "EMPTY", "NUMNULL"},
                              {false, false, true, true, false, false, true},
                              {{v("KING"), v("2026-01-05 00:00:00"), v("5000.00"), 3, v("1"), QCborValue(QCborValue::Null),
                                QCborValue(QCborValue::Null)},
                               {v("SCOTT"), QCborValue(QCborValue::Null), v("3000"), 1, v("a"), QCborValue(QCborValue::Null),
                                QCborValue(QCborValue::Null)}});
        const QList<Kind> kinds = classify(t);
        QCOMPARE(kinds, (QList<Kind>{Kind::Text, Kind::Date, Kind::Number, Kind::Number, Kind::Text, Kind::Text, Kind::Number}));
    }

    void suggestsAxes()
    {
        // 글자 + 숫자 → 항목별 막대, 번호 컬럼(DEPT_ID)은 다른 숫자가 있으면 값으로 고르지 않는다
        Table t = table({"DEPT_ID", "DNAME", "CNT", "SAL"}, {true, false, true, true},
                        {{10, v("ACCOUNTING"), 3, v("8750")}, {20, v("RESEARCH"), 5, v("10875")}});
        Spec spec = suggest(t, classify(t));
        QCOMPARE(int(spec.type), int(Type::Bar));
        QCOMPARE(spec.x, 1);
        QCOMPARE(spec.y, (QList<int>{2, 3}));

        // 날짜 → 날짜별 선
        t = table({"DAY", "LOGINS", "ERRORS"}, {false, true, true}, {{v("2026-01-01"), 10, 1}, {v("2026-01-02"), 12, 0}});
        spec = suggest(t, classify(t));
        QCOMPARE(int(spec.type), int(Type::Line));
        QCOMPARE(spec.x, 0);
        QCOMPARE(spec.y, (QList<int>{1, 2}));

        // 숫자만: 첫 컬럼이 X, 번호 컬럼이면 막대
        t = table({"YEAR", "TOTAL"}, {true, true}, {{2024, 10}, {2025, 12}});
        spec = suggest(t, classify(t));
        QCOMPARE(int(spec.type), int(Type::Line));
        QCOMPARE(spec.x, 0);
        QCOMPARE(spec.y, (QList<int>{1}));
        t = table({"EMP_NO", "SAL"}, {true, true}, {{7839, 5000}, {7788, 3000}});
        spec = suggest(t, classify(t));
        QCOMPARE(int(spec.type), int(Type::Bar));
        QCOMPARE(spec.x, 0);

        // 숫자 하나 → 행 번호별 막대, 번호 컬럼뿐이면 그것이라도 값으로
        t = table({"N"}, {true}, {{1}, {4}});
        spec = suggest(t, classify(t));
        QCOMPARE(spec.x, -1);
        QCOMPARE(spec.y, (QList<int>{0}));
        t = table({"NAME", "ID"}, {false, true}, {{v("a"), 1}});
        QCOMPARE(suggest(t, classify(t)).y, (QList<int>{1}));

        // 숫자가 없으면 그릴 수 없다고 알린다
        t = table({"NAME", "JOB"}, {false, false}, {{v("KING"), v("PRESIDENT")}});
        const QList<Kind> kinds = classify(t);
        spec = suggest(t, kinds);
        QVERIFY(spec.y.isEmpty());
        QVERIFY(!build(t, kinds, spec).problem.isEmpty());

        // fit: 없는 컬럼·숫자가 아닌 값 컬럼은 뺀다, 쌓기는 막대·영역만
        t = table({"DNAME", "CNT"}, {false, true}, {{v("A"), 1}});
        const Spec fitted = fit({Type::Pie, 7, {0, 1, 5}, true}, t, classify(t));
        QCOMPARE(fitted.x, -1);
        QCOMPARE(fitted.y, (QList<int>{1}));
        QVERIFY(!fitted.stacked);
    }

    void buildsBarsAndLines()
    {
        const Table t = table({"DNAME", "CNT", "SAL"}, {false, true, true},
                              {{v("ACCOUNTING"), 3, v("8750.5")},
                               {v("RESEARCH"), 5, QCborValue(QCborValue::Null)},
                               {QCborValue(QCborValue::Null), 6, v("9400")}});
        const QList<Kind> kinds = classify(t);
        Data d = build(t, kinds, {Type::Bar, 0, {1, 2}, false});
        QVERIFY(d.problem.isEmpty());
        QVERIFY(!d.continuous);
        QCOMPARE(d.labels, (QStringList{"ACCOUNTING", "RESEARCH", "<null>"}));
        QCOMPARE(d.series.size(), 2);
        QCOMPARE(d.series[0].name, QStringLiteral("CNT"));
        QCOMPARE(d.series[0].values, (QList<double>{3, 5, 6}));
        QCOMPARE(d.series[1].values[0], 8750.5);
        QVERIFY(std::isnan(d.series[1].values[1]));
        QCOMPARE(d.rows, (QList<int>{0, 1, 2}));
        QCOMPARE(d.usedRows, 3);
        QCOMPARE(d.totalRows, 3);
        QVERIFY(!d.stacked);
        QVERIFY(build(t, kinds, {Type::Bar, 0, {1, 2}, true}).stacked);
        QVERIFY(!build(t, kinds, {Type::Bar, 0, {1}, true}).stacked);   // 값이 하나면 쌓을 것이 없다
        QVERIFY(!build(t, kinds, {Type::Line, 0, {1, 2}, true}).stacked); // 선은 쌓지 않는다

        // 날짜 X의 선: X 순서로 잇는다 (결과가 정렬되어 있지 않아도), X가 빈 행은 뺀다
        const Table days = table({"DAY", "N"}, {false, true},
                                 {{v("2026-01-03"), 3}, {v("2026-01-01"), 1}, {QCborValue(QCborValue::Null), 9}, {v("2026-01-02"), 2}});
        d = build(days, classify(days), {Type::Line, 0, {1}, false});
        QVERIFY(d.continuous);
        QCOMPARE(int(d.xKind), int(Kind::Date));
        QCOMPARE(d.labels, (QStringList{"2026-01-01", "2026-01-02", "2026-01-03"}));
        QCOMPARE(d.xs.first(), double(utcMs(2026, 1, 1)));
        QCOMPARE(d.series[0].values, (QList<double>{1, 2, 3}));
        QCOMPARE(d.rows, (QList<int>{1, 3, 0}));
        QCOMPARE(d.skippedRows, 1);
        // 점은 순서를 그대로
        d = build(days, classify(days), {Type::Scatter, 0, {1}, false});
        QCOMPARE(d.rows, (QList<int>{0, 1, 3}));
        // 막대는 날짜도 항목으로 (행 순서대로, NULL도 항목)
        d = build(days, classify(days), {Type::Bar, 0, {1}, false});
        QVERIFY(!d.continuous);
        QCOMPARE(d.labels.size(), 4);
        // 행 번호 X
        d = build(days, classify(days), {Type::Line, -1, {1}, false});
        QVERIFY(d.continuous);
        QCOMPARE(d.xs, (QList<double>{1, 2, 3, 4}));
        QCOMPARE(d.xName, QStringLiteral("Row"));

        // 한도: 막대는 500개까지, 거르기 뒤 전체 행 수는 totalRows로
        Table many;
        many.names = {"K", "V"};
        many.numeric = {false, true};
        for (int i = 0; i < 600; ++i)
            many.rows.append(QCborArray{QString::number(i), i});
        many.totalRows = 1200;
        d = build(many, classify(many), {Type::Bar, 0, {1}, false});
        QCOMPARE(d.labels.size(), 500);
        QCOMPARE(d.usedRows, 500);
        QCOMPARE(d.totalRows, 1200);
        d = build(many, classify(many), {Type::Line, 0, {1}, false});
        QCOMPARE(d.labels.size(), 600);

        // 값이 모두 비면 그릴 것이 없다
        const Table empty = table({"K", "V"}, {false, true}, {{v("a"), QCborValue(QCborValue::Null)}});
        QVERIFY(!build(empty, classify(empty), {Type::Bar, 0, {1}, false}).problem.isEmpty());
        QVERIFY(!build(table({"K", "V"}, {false, true}, {}), {Kind::Text, Kind::Number}, {Type::Bar, 0, {1}, false}).problem.isEmpty());
    }

    void pieFoldsSmallSlices()
    {
        Table t;
        t.names = {"NAME", "N"};
        t.numeric = {false, true};
        for (int i = 1; i <= 15; ++i)
            t.rows.append(QCborArray{QStringLiteral("s%1").arg(i), i});
        t.rows.append(QCborArray{QStringLiteral("neg"), -4});
        t.rows.append(QCborArray{QStringLiteral("null"), QCborValue(QCborValue::Null)});
        const Data d = build(t, classify(t), {Type::Pie, 0, {1}, false});
        QVERIFY(d.problem.isEmpty());
        QCOMPARE(d.series.size(), 1);
        QCOMPARE(d.labels.size(), 12);
        // 큰 것 11개(s5~s15)를 원래 순서대로, 나머지 s1~s4는 그 밖
        QCOMPARE(d.labels.first(), QStringLiteral("s5"));
        QCOMPARE(d.labels[10], QStringLiteral("s15"));
        QCOMPARE(d.labels.last(), QStringLiteral("Others (4)"));
        QCOMPARE(d.series[0].values.last(), 1.0 + 2 + 3 + 4);
        QCOMPARE(d.rows.last(), -1);
        QCOMPARE(d.otherSlices, 4);

        // 값 컬럼이 여럿이어도 원은 첫 것만
        const Table two = table({"K", "A", "B"}, {false, true, true}, {{v("x"), 1, 2}, {v("y"), 3, 4}});
        QCOMPARE(build(two, classify(two), {Type::Pie, 0, {1, 2}, false}).series.size(), 1);
        // 0보다 큰 값이 없으면 그릴 수 없다
        const Table zero = table({"K", "A"}, {false, true}, {{v("x"), 0}, {v("y"), -1}});
        QVERIFY(!build(zero, classify(zero), {Type::Pie, 0, {1}, false}).problem.isEmpty());
    }

    void ticksAndLabels()
    {
        double step = 0;
        QCOMPARE(niceTicks(0, 97, 5, &step), (QList<double>{0, 20, 40, 60, 80, 100}));
        QCOMPARE(step, 20.0);
        QCOMPARE(niceTicks(-3.2, 7.9, 5, &step), (QList<double>{-5, 0, 5, 10}));
        QCOMPARE(niceTicks(5, 5, 4, &step), (QList<double>{4.5, 5, 5.5}));
        QCOMPARE(niceTicks(0, 0, 4, &step), (QList<double>{-1, -0.5, 0, 0.5, 1}));
        const QList<double> small = niceTicks(0.01, 0.07, 6, &step);
        QCOMPARE(step, 0.01);
        QCOMPARE(small.size(), 7);

        QCOMPARE(formatNumber(2000, 1000), QStringLiteral("2K"));
        QCOMPARE(formatNumber(2500000, 500000), QStringLiteral("2.5M"));
        QCOMPARE(formatNumber(3e9, 1e9), QStringLiteral("3B"));
        QCOMPARE(formatNumber(0.25, 0.05), QStringLiteral("0.25"));
        QCOMPARE(formatNumber(600, 200), QStringLiteral("600"));
        QCOMPARE(formatNumber(1234567, 0), QStringLiteral("1,234,567"));
        QCOMPARE(formatNumber(1.5, 0), QStringLiteral("1.5"));
        QCOMPARE(formatNumber(1.0 / 3, 0), QStringLiteral("0.333333"));

        QString format;
        QList<qint64> ticks = dateTicks(utcMs(2026, 1, 1), utcMs(2026, 1, 4), 10, &format);
        QCOMPARE(ticks, (QList<qint64>{utcMs(2026, 1, 1), utcMs(2026, 1, 2), utcMs(2026, 1, 3), utcMs(2026, 1, 4)}));
        QCOMPARE(format, QStringLiteral("MM-dd"));
        ticks = dateTicks(utcMs(2026, 1, 1, 0, 10), utcMs(2026, 1, 1, 5, 50), 6, &format);
        QCOMPARE(ticks.first(), utcMs(2026, 1, 1, 1));
        QCOMPARE(ticks.size(), 5);
        QCOMPARE(format, QStringLiteral("HH:mm"));
        ticks = dateTicks(utcMs(2024, 2, 10), utcMs(2026, 2, 1), 6, &format);
        QCOMPARE(format, QStringLiteral("yyyy-MM"));
        QCOMPARE(ticks.first(), utcMs(2024, 7, 1));
        QCOMPARE(ticks.last(), utcMs(2026, 1, 1));
        ticks = dateTicks(utcMs(1990, 1, 1), utcMs(2026, 1, 1), 8, &format);
        QCOMPARE(format, QStringLiteral("yyyy"));
        QCOMPARE(ticks.first(), utcMs(1990, 1, 1));
        QCOMPARE(formatDate(utcMs(2026, 1, 2, 3, 4), QStringLiteral("yyyy-MM-dd HH:mm")), QStringLiteral("2026-01-02 03:04"));
    }

    void viewHitsAndExports()
    {
        const Table t = table({"DNAME", "CNT", "SAL"}, {false, true, true},
                              {{v("ACCOUNTING"), 3, 8750}, {v("RESEARCH"), 5, 10875}, {v("SALES"), 6, 9400}});
        ChartView view;
        view.setAttribute(Qt::WA_DontShowOnScreen);
        view.resize(640, 360);
        view.show();
        for (Type type : types()) {
            view.setData(build(t, classify(t), {type, 0, {1, 2}, false}));
            const int series = type == Type::Pie ? 0 : 1;
            const QPointF at = view.pointPosition(1, series);
            QVERIFY2(!std::isnan(at.x()), qPrintable(typeName(type)));
            const ChartView::Hit hit = view.hitAt(at);
            QCOMPARE(hit.point, 1);
            const QString tip = view.toolTipAt(at);
            QVERIFY2(tip.contains(QStringLiteral("RESEARCH")), qPrintable(tip));
            QVERIFY2(tip.contains(type == Type::Pie ? QStringLiteral("CNT: 5") : QStringLiteral("SAL: 10,875")), qPrintable(tip));
        }
        // 쌓은 막대의 툴팁에는 합계
        view.setData(build(t, classify(t), {Type::Bar, 0, {1, 2}, true}));
        QVERIFY(view.toolTipAt(view.pointPosition(0, 1)).contains(QStringLiteral("Total: 8,753")));
        // 바깥은 아무것도 아니다
        QCOMPARE(view.hitAt(QPointF(2, 2)).point, -1);

        // 두 번 누르면 그 행
        QSignalSpy activated(&view, &ChartView::rowActivated);
        view.setData(build(t, classify(t), {Type::Bar, 0, {1}, false}));
        QTest::mouseDClick(&view, Qt::LeftButton, {}, view.pointPosition(2, 0).toPoint());
        QCOMPARE(activated.size(), 1);
        QCOMPARE(activated.first().first().toInt(), 2);

        const QImage image = view.image(2.0);
        QCOMPARE(image.size(), QSize(1280, 720));

        // 그릴 수 없으면 그 이유를 보인다
        view.setData(build(t, classify(t), {Type::Bar, 0, {}, false}));
        QCOMPARE(view.hitAt(QPointF(320, 180)).point, -1);
        QVERIFY(!view.grab().isNull());
    }

    // 세로 보기(Record): 지금 셀의 컬럼 행만 골라 두고, 고른 칸·값·컬럼 이름을 원래 값으로 복사한다
    void resultPanelRecord()
    {
        ResultPanel panel;
        panel.setAttribute(Qt::WA_DontShowOnScreen);
        panel.resize(900, 420);
        panel.show();
        panel.startResult(columns({{"DNAME", false}, {"CNT", true}, {"NOTE", false}, {"LOC", false}}));
        panel.appendRows(rowsOf({{v("ACCOUNTING"), 3, v("line1\nline2\tend"), v("NEW YORK")}, {v("RESEARCH"), 5, v("x"), v("DALLAS")}}),
                         false);
        panel.setRecordViewVisible(true);
        QTableView *grid = panel.grid();
        QTableWidget *record = panel.recordView();
        auto selectedRows = [record] {
            QSet<int> rows;
            for (const QModelIndex &index : record->selectionModel()->selectedIndexes())
                rows.insert(index.row());
            return rows;
        };
        // 지금 셀을 컬럼마다 옮겨도 그 컬럼의 행 하나만 골라져 있다 (전에는 지나온 행이 쌓였다)
        for (int column = 0; column < 4; ++column)
            grid->setCurrentIndex(grid->model()->index(0, column));
        QCOMPARE(record->rowCount(), 4);
        QCOMPARE(selectedRows(), QSet<int>{3});
        grid->setCurrentIndex(grid->model()->index(0, 2));
        QCOMPARE(selectedRows(), QSet<int>{2});
        QCOMPARE(record->selectionModel()->selectedIndexes().size(), 2); // 이름·값 칸
        // Record 표에는 줄인 글(⏎)이 보이지만 복사는 원래 값
        QVERIFY(record->item(2, 1)->text().contains(QStringLiteral("⏎")));

        // Ctrl+C·Ctrl+Shift+C와 메뉴
        QStringList shortcuts;
        for (QAction *action : record->actions())
            shortcuts << action->shortcut().toString();
        QVERIFY(shortcuts.contains(QKeySequence(QKeySequence::Copy).toString()));
        QCOMPARE(record->contextMenuPolicy(), Qt::ActionsContextMenu);

        // 값 칸 하나: 줄바꿈·탭까지 그대로
        record->setCurrentCell(2, 1, QItemSelectionModel::ClearAndSelect);
        QCOMPARE(panel.recordSelectionText(), QStringLiteral("line1\nline2\tend"));
        // 클립보드에도 (Windows는 다른 프로그램이 잠시 잡고 있으면 넣지 못하므로 몇 번 해 본다)
        QClipboard *clipboard = QGuiApplication::clipboard();
        bool copied = false;
        for (int attempt = 0; attempt < 20 && !copied; ++attempt) {
            panel.copyRecordSelection();
            copied = clipboard->text() == QStringLiteral("line1\nline2\tend");
            if (!copied)
                QTest::qWait(100);
        }
        QVERIFY2(copied, qPrintable(clipboard->text()));
        // 이름 칸 하나
        record->setCurrentCell(0, 0, QItemSelectionModel::ClearAndSelect);
        QCOMPARE(panel.recordSelectionText(), QStringLiteral("DNAME"));
        // 블록(두 행 × 이름·값): 고른 것만, 탭으로
        record->clearSelection();
        record->setRangeSelected(QTableWidgetSelectionRange(1, 0, 2, 1), true);
        QCOMPARE(panel.recordSelectionText(), QStringLiteral("CNT\t3\nNOTE\tline1 line2 end"));
        // 값 칸만 세 행
        record->clearSelection();
        record->setRangeSelected(QTableWidgetSelectionRange(0, 1, 2, 1), true);
        QCOMPARE(panel.recordSelectionText(), QStringLiteral("ACCOUNTING\n3\nline1 line2 end"));
        // 고른 행의 값만, 컬럼 이름만 (이름 칸만 골라도 그 행의 값)
        record->clearSelection();
        record->setRangeSelected(QTableWidgetSelectionRange(0, 0, 0, 0), true);
        record->setRangeSelected(QTableWidgetSelectionRange(3, 0, 3, 0), true);
        QCOMPARE(panel.recordValuesText(), QStringLiteral("ACCOUNTING\nNEW YORK"));
        QCOMPARE(panel.recordNamesText(), QStringLiteral("DNAME, LOC"));

        // 다른 행으로 옮기면 그 행의 값
        grid->setCurrentIndex(grid->model()->index(1, 3));
        QCOMPARE(selectedRows(), QSet<int>{3});
        QCOMPARE(panel.recordValuesText(), QStringLiteral("DALLAS"));
    }

    void resultPanelChart()
    {
        ResultPanel panel;
        panel.setAttribute(Qt::WA_DontShowOnScreen);
        panel.resize(900, 420);
        panel.show();
        QVERIFY(!panel.chartAction()->isEnabled());

        const QCborArray cols = columns({{"DNAME", false}, {"CNT", true}, {"SAL", true}});
        const QCborArray rows = rowsOf({{v("ACCOUNTING"), 3, v("8750")},
                                        {v("RESEARCH"), 5, v("10875")},
                                        {v("SALES"), 6, v("9400")},
                                        {v("OPERATIONS"), 0, QCborValue(QCborValue::Null)}});
        panel.startResult(cols);
        panel.appendRows(rows, false);
        QVERIFY(panel.chartAction()->isEnabled());
        QVERIFY(!panel.isChartVisible());

        panel.chartAction()->trigger();
        QVERIFY(panel.isChartVisible());
        ChartPanel *chart = panel.chartPanel();
        QCOMPARE(int(chart->spec().type), int(Type::Bar));
        QCOMPARE(chart->spec().x, 0);
        QCOMPARE(chart->spec().y, (QList<int>{1, 2}));
        QCOMPARE(chart->view()->data().labels.size(), 4);
        QCOMPARE(chart->xBox()->currentText(), QStringLiteral("DNAME"));
        QVERIFY(chart->valuesButton()->text().contains(QStringLiteral("CNT, SAL")));
        QVERIFY(chart->stackedBox()->isEnabled());
        QVERIFY(chart->noteLabel()->text().isEmpty());

        // 거르기·정렬을 따른다
        panel.setQuickFilter(QStringLiteral("RES"));
        QTRY_COMPARE(chart->view()->data().labels, (QStringList{"RESEARCH"}));
        panel.clearFilters();
        panel.sortByColumn(1, Qt::DescendingOrder);
        QTRY_COMPARE(chart->view()->data().labels, (QStringList{"SALES", "RESEARCH", "ACCOUNTING", "OPERATIONS"}));

        // 종류·값 컬럼 바꾸기
        chart->typeBox()->setCurrentIndex(chart->typeBox()->findData(int(Type::Pie)));
        QCOMPARE(int(chart->view()->data().type), int(Type::Pie));
        QVERIFY(chart->noteLabel()->text().contains(QStringLiteral("first value column")));
        QVERIFY(!chart->stackedBox()->isEnabled());
        QList<QAction *> valueActions = chart->valuesMenu()->actions();
        QCOMPARE(valueActions.size(), 2);
        valueActions[0]->trigger(); // CNT 끄기
        QCOMPARE(chart->spec().y, (QList<int>{2}));
        QCOMPARE(chart->view()->data().series.first().name, QStringLiteral("SAL"));

        // 같은 컬럼으로 다시 실행하면 고른 것을 그대로, 다른 컬럼이면 새로 고른다
        panel.startResult(cols);
        panel.appendRows(rows, true);
        QTRY_COMPARE(chart->view()->data().labels.size(), 3); // 원: SAL이 NULL인 OPERATIONS는 빠진다
        QCOMPARE(int(chart->spec().type), int(Type::Pie));
        QCOMPARE(chart->spec().y, (QList<int>{2}));
        QVERIFY(chart->noteLabel()->text().contains(QStringLiteral("Fetch All")));
        panel.startResult(columns({{"DAY", false}, {"LOGINS", true}}));
        panel.appendRows(rowsOf({{v("2026-01-01"), 4}, {v("2026-01-02"), 7}}), false);
        QTRY_COMPARE(int(chart->spec().type), int(Type::Line));
        QVERIFY(chart->view()->data().continuous);

        // 차트에서 두 번 누르면 표의 그 행으로
        chart->typeBox()->setCurrentIndex(chart->typeBox()->findData(int(Type::Bar)));
        QTest::qWait(20);
        QTest::mouseDClick(chart->view(), Qt::LeftButton, {}, chart->view()->pointPosition(1, 0).toPoint());
        QVERIFY(!panel.isChartVisible());
        QVERIFY(!panel.chartAction()->isChecked());
        QCOMPARE(panel.grid()->currentIndex().row(), 1);

        // 편집 중에는 차트를 닫고 고를 수 없다
        panel.setChartVisible(true);
        QVERIFY(panel.isChartVisible());
        panel.beginEditing(QStringLiteral("LOGINS"), {true, true}, {0});
        QVERIFY(!panel.isChartVisible());
        QVERIFY(!panel.chartAction()->isEnabled());
        panel.setChartVisible(true);
        QVERIFY(!panel.isChartVisible());
        panel.discardEdits();
        QVERIFY(panel.chartAction()->isEnabled());

        // 그림
        panel.setChartVisible(true);
        QVERIFY(!chart->image().isNull());
    }

    // DBARO_TEST_SHOT이 있으면 차트 종류마다 다크·라이트 화면을 PNG로 남긴다
    void screenshots()
    {
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (shot.isEmpty())
            QSKIP("DBARO_TEST_SHOT is not set");
        if (const QString language = qEnvironmentVariable("DBARO_TEST_SHOT_LANG"); !language.isEmpty())
            QVERIFY(Language::install(language));
        for (Theme::Kind kind : {Theme::Kind::Dark, Theme::Kind::Light}) {
            Theme::apply(kind);
            const QString theme = kind == Theme::Kind::Dark ? QStringLiteral("dark") : QStringLiteral("light");
            ResultPanel panel;
            panel.setAskAiAvailable(true);
            panel.setAttribute(Qt::WA_DontShowOnScreen);
            panel.resize(1000, 460);
            panel.show();
            panel.startResult(columns({{"DNAME", false}, {"EMPLOYEES", true}, {"SALARY_SUM", true}, {"BONUS", true}}));
            panel.appendRows(rowsOf({{v("ACCOUNTING"), 3, v("8750"), 1200},
                                     {v("RESEARCH"), 5, v("10875"), 800},
                                     {v("SALES"), 6, v("9400"), 2400},
                                     {v("OPERATIONS"), 2, v("4100"), 300},
                                     {v("SUPPORT"), 4, v("6300"), -200}}),
                             false);
            panel.setChartVisible(true);
            ChartPanel *chart = panel.chartPanel();
            for (Type type : types()) {
                chart->setSpec({type, 0, {1, 2, 3}, type == Type::Area});
                QTest::qWait(30);
                QVERIFY(panel.grab().save(QStringLiteral("%1-%2-%3.png").arg(shot, theme, QString::number(int(type)))));
            }
            QMenu *ask = panel.askAiButton()->menu();
            ask->setAttribute(Qt::WA_DontShowOnScreen);
            ask->popup(QPoint(0, 0));
            QVERIFY(ask->grab().save(QStringLiteral("%1-%2-ask-ai.png").arg(shot, theme)));
            ask->close();
            // 날짜 축의 선 (한 달)
            panel.startResult(columns({{"DAY", false}, {"LOGINS", true}, {"ERRORS", true}}));
            QCborArray days;
            for (int i = 0; i < 31; ++i) {
                const QString day = QDate(2026, 11, 1).addDays(i).toString(QStringLiteral("yyyy-MM-dd"));
                days.append(QCborArray{day, 200 + int(80 * std::sin(i / 3.0)) + i * 4, (i * 7) % 23});
            }
            panel.appendRows(days, false);
            QTest::qWait(150);
            QVERIFY(panel.grab().save(QStringLiteral("%1-%2-dates.png").arg(shot, theme)));
        }
    }
};

QTEST_MAIN(ResultChartTest)
#include "ResultChartTest.moc"
