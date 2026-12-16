// 모니터 추이: 세션 목록에서 표본 만들기, 끊긴 자리·보관 기간, 차트 데이터, 추이 화면.
// 실제 DB(개발용 docker): DBARO_TEST_PG_USER·_PASSWORD, DBARO_TEST_ORACLE_USER·_PASSWORD(FREEPDB1),
// DBARO_TEST_MYSQL_USER·_PASSWORD(3307)가 없으면 그 DB는 건너뛴다.
#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"
#include "core/MonitorTrend.h"
#include "ipc/EngineClient.h"
#include "ui/ChartView.h"
#include "ui/MonitorTab.h"
#include "ui/MonitorTrendPanel.h"
#include "ui/QuerySession.h"
#include "ui/Theme.h"

#include <QCborArray>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QSettings>
#include <QTableWidget>
#include <QtTest>

#include <cmath>
#include <optional>

using namespace MonitorTrend;

namespace {

QCborMap session(const QString &id, bool active, const QString &wait, const QStringList &blockedBy = {},
                 bool background = false, bool self = false)
{
    QCborMap s;
    s.insert(QStringLiteral("id"), id);
    s.insert(QStringLiteral("active"), active);
    if (!wait.isNull())
        s.insert(QStringLiteral("wait"), wait);
    QCborArray blockers;
    for (const QString &b : blockedBy)
        blockers.append(b);
    s.insert(QStringLiteral("blockedBy"), blockers);
    s.insert(QStringLiteral("background"), background);
    s.insert(QStringLiteral("self"), self);
    return s;
}

QCborMap result(const QList<QCborMap> &sessions)
{
    QCborArray list;
    for (const QCborMap &s : sessions)
        list.append(s);
    QCborMap map;
    map.insert(QStringLiteral("sessions"), list);
    return map;
}

Sample make(qint64 seconds, int total, int active, int waiting, const QMap<QString, int> &waits = {})
{
    Sample s;
    s.at = seconds * 1000;
    s.total = total;
    s.active = active;
    s.waiting = waiting;
    s.waits = waits;
    return s;
}

} // namespace

class MonitorTrendTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroTrendTest"));
        QCoreApplication::setApplicationName(QStringLiteral("DBaroTrendTest"));
        QSettings().clear();
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    }

    void cleanupTestCase()
    {
        QSettings().clear();
    }

    void samplesSessions()
    {
        // Oracle: 대기가 없으면 ON CPU, 모니터 자신과 백그라운드는 빼고 센다
        const Sample s = sample(result({session("1,1", true, "ON CPU", {}, false, true),
                                        session("2,1", true, "db file parallel write", {}, true),
                                        session("10,3", true, "ON CPU"),
                                        session("11,7", true, "enq: TX - row lock contention", {"12,9"}),
                                        session("12,9", false, "SQL*Net message from client"),
                                        session("13,2", true, "db file sequential read"),
                                        session("14,4", true, "ON CPU")}),
                                1000);
        QCOMPARE(s.at, 1000);
        QCOMPARE(s.total, 5);
        QCOMPARE(s.active, 4);
        QCOMPARE(s.waiting, 1);
        QCOMPARE(s.waits.value(cpuLabel()), 2);
        QCOMPARE(s.waits.value(QStringLiteral("enq: TX - row lock contention")), 1);
        QCOMPARE(s.waits.value(QStringLiteral("db file sequential read")), 1);
        QVERIFY(!s.waits.contains(QStringLiteral("SQL*Net message from client"))); // 쉬는 세션의 대기는 세지 않는다
        QVERIFY(!s.isGap());

        // PostgreSQL: 대기가 없으면(null) CPU
        const Sample pg = sample(result({session("100", true, QString()), session("101", true, "Lock: transactionid", {"100"}),
                                         session("102", false, "Client: ClientRead")}),
                                 2000);
        QCOMPARE(pg.total, 3);
        QCOMPARE(pg.active, 2);
        QCOMPARE(pg.waiting, 1);
        QCOMPARE(pg.waits.value(cpuLabel()), 1);
        QCOMPARE(pg.waits.value(QStringLiteral("Lock: transactionid")), 1);

        QCOMPARE(sample(QCborMap(), 3000).total, 0);
    }

    void historyGapsAndKeep()
    {
        History history;
        history.add(make(0, 3, 1, 0), 15000);
        history.add(make(5, 4, 2, 0), 15000);
        history.add(make(5, 9, 9, 9), 15000); // 같은 시각은 버린다
        history.add(make(10, 4, 1, 1), 15000);
        QCOMPARE(history.samples().size(), 3);
        // 30초 비었다: 끊긴 자리 하나를 넣는다
        history.add(make(40, 5, 2, 0), 15000);
        QCOMPARE(history.samples().size(), 5);
        QVERIFY(history.samples()[3].isGap());
        QCOMPARE(history.samples()[3].at, 10001);
        QCOMPARE(history.count(), 4);
        QCOMPARE(history.firstAt(), 0);
        // 끊지 않으면(0) 그대로 잇는다
        history.add(make(400, 5, 2, 0), 0);
        QCOMPARE(history.samples().size(), 6);

        // 보관 기간보다 오래된 것은 버리고, 맨 앞의 끊긴 자리도 버린다
        history.setKeepMs(60000);
        history.add(make(430, 1, 0, 0), 15000);
        QCOMPARE(history.count(), 2);
        QCOMPARE(history.firstAt(), 400000);
        history.add(make(10000, 1, 0, 0), 15000);
        QCOMPARE(history.samples().size(), 1);
        QVERIFY(!history.samples().first().isGap());
        history.clear();
        QCOMPARE(history.count(), 0);
    }

    void chartsSessions()
    {
        History history;
        QVERIFY(!history.chart(Mode::Sessions, 60000).problem.isEmpty());
        history.add(make(0, 3, 1, 0), 15000);
        history.add(make(5, 4, 2, 1), 15000);
        history.add(make(60, 6, 3, 0), 15000); // 끊긴 자리
        ResultChart::Data d = history.chart(Mode::Sessions, 10LL * 60 * 1000);
        QVERIFY(d.problem.isEmpty());
        QCOMPARE(int(d.type), int(ResultChart::Type::Line));
        QVERIFY(d.continuous);
        QCOMPARE(int(d.xKind), int(ResultChart::Kind::Date));
        QCOMPARE(d.labels, (QStringList{"00:00:00", "00:00:05", QString(), "00:01:00"}));
        QCOMPARE(d.series.size(), 3);
        QCOMPARE(d.series[0].values[0], 3.0);
        QCOMPARE(d.series[1].values[1], 2.0);
        QCOMPARE(d.series[2].values[1], 1.0);
        QVERIFY(std::isnan(d.series[0].values[2]));
        QCOMPARE(d.rows, (QList<int>{-1, -1, -1, -1}));
        // 기간: 마지막 표본에서 30초 안만 (앞의 끊긴 자리는 뺀다)
        d = history.chart(Mode::Sessions, 30000);
        QCOMPARE(d.labels, (QStringList{"00:01:00"}));
    }

    void chartsWaits()
    {
        History history;
        const QString cpu = cpuLabel();
        history.add(make(0, 10, 4, 0, {{cpu, 2}, {"a", 1}, {"b", 1}}), 15000);
        history.add(make(5, 10, 6, 0, {{cpu, 1}, {"c", 3}, {"d", 1}, {"e", 1}}), 15000);
        ResultChart::Data d = history.chart(Mode::Waits, 60000, 2);
        QCOMPARE(int(d.type), int(ResultChart::Type::Area));
        QVERIFY(d.stacked);
        // 가장 많았던 둘(c 3, CPU 3 → 이름 순 아님, 먼저 센 순서)과 그 밖
        QCOMPARE(d.series.size(), 3);
        QStringList names;
        for (const auto &s : d.series)
            names << s.name;
        QVERIFY(names.contains(cpu));
        QVERIFY(names.contains(QStringLiteral("c")));
        QCOMPARE(names.last(), QStringLiteral("Other waits"));
        QCOMPARE(d.series.last().values, (QList<double>{2, 2})); // a·b / d·e
        // 대기가 몇 개뿐이면 그 밖 없이 모두
        d = history.chart(Mode::Waits, 60000, 6);
        QCOMPARE(d.series.size(), 6);
        // 실행 중인 세션이 없으면 0인 한 줄
        History idle;
        idle.add(make(0, 3, 0, 0), 15000);
        d = idle.chart(Mode::Waits, 60000);
        QCOMPARE(d.series.size(), 1);
        QCOMPARE(d.series[0].values, (QList<double>{0}));
        QVERIFY(!d.stacked);
    }

    void panel()
    {
        MonitorTrendPanel panel;
        panel.setAttribute(Qt::WA_DontShowOnScreen);
        panel.resize(800, 220);
        panel.show();
        QVERIFY(panel.summaryLabel()->text().isEmpty());
        QVERIFY(!panel.view()->data().problem.isEmpty());
        QCOMPARE(MonitorTrendPanel::gapFor(5), 15000);
        QCOMPARE(MonitorTrendPanel::gapFor(10), 30000);
        QCOMPARE(MonitorTrendPanel::gapFor(0), 300000);

        panel.addSample(make(3600, 3, 1, 0, {{cpuLabel(), 1}}), 15000);
        panel.addSample(make(3605, 4, 2, 1, {{cpuLabel(), 1}, {"enq: TX - row lock contention", 1}}), 15000);
        QVERIFY2(panel.summaryLabel()->text().startsWith(QStringLiteral("2 sample")) && panel.summaryLabel()->text().endsWith(QStringLiteral("since 01:00:00")), qPrintable(panel.summaryLabel()->text()));
        QCOMPARE(panel.view()->data().labels.size(), 2);
        QCOMPARE(int(panel.view()->data().type), int(ResultChart::Type::Line));
        const QString tip = panel.view()->toolTipAt(panel.view()->pointPosition(1, 0));
        QVERIFY2(tip.contains(QStringLiteral("Time: 01:00:05")) && tip.contains(QStringLiteral("Waiting for a lock: 1")), qPrintable(tip));

        panel.modeBox()->setCurrentIndex(1);
        emit panel.modeBox()->activated(1);
        QCOMPARE(panel.mode(), Mode::Waits);
        QCOMPARE(int(panel.view()->data().type), int(ResultChart::Type::Area));
        QCOMPARE(QSettings().value(QStringLiteral("monitor/trendMode")).toInt(), int(Mode::Waits));
        panel.setWindowMinutes(5);
        QCOMPARE(panel.windowMinutes(), 5);

        // 결과 그대로 더하기 (지금 시각: 한 시간보다 오래된 앞의 가짜 표본은 버린다)
        panel.addSessions(result({session("1", true, "ON CPU")}), 5);
        QCOMPARE(panel.history().count(), 1);
        QCOMPARE(panel.history().samples().last().active, 1);
        panel.clear();
        QCOMPARE(panel.history().count(), 0);
        QVERIFY(panel.summaryLabel()->text().isEmpty());

        // 새 패널은 고른 보기를 기억한다
        MonitorTrendPanel again;
        QCOMPARE(again.mode(), Mode::Waits);
        QSettings().remove(QStringLiteral("monitor/trendMode"));
    }

    void realMonitorTab_data()
    {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("env");
        QTest::addColumn<int>("port");
        QTest::addColumn<QString>("database");
        QTest::newRow("oracle") << int(DbType::Oracle) << QStringLiteral("ORACLE") << 1521 << QStringLiteral("FREEPDB1");
        QTest::newRow("postgres") << int(DbType::PostgreSQL) << QStringLiteral("PG") << 5432 << QStringLiteral("dbaro");
        QTest::newRow("mysql") << int(DbType::MySQL) << QStringLiteral("MYSQL") << 3307 << QStringLiteral("dbaro");
    }

    // 실제 DB: 모니터 탭이 세션 목록을 읽을 때마다 추이 표본이 하나씩 쌓인다. 다른 접속 하나는 세션 수에 든다
    void realMonitorTab()
    {
        QFETCH(int, type);
        QFETCH(QString, env);
        QFETCH(int, port);
        QFETCH(QString, database);
        const QString user = qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_USER").arg(env)));
        if (user.isEmpty())
            QSKIP("DBARO_TEST_<DB>_USER and DBARO_TEST_<DB>_PASSWORD are not set");
        ConnectionProfile profile = ConnectionProfile::create(DbType(type));
        profile.id = QStringLiteral("real");
        profile.name = QStringLiteral("real");
        profile.host = QStringLiteral("localhost");
        profile.port = port;
        profile.database = database;
        profile.user = user;
        const ConnectSpec spec = ConnectSpec::fromProfile(
            profile, qEnvironmentVariable(qPrintable(QStringLiteral("DBARO_TEST_%1_PASSWORD").arg(env))), false);

        EngineClient engine;
        QString program, error;
        QStringList arguments;
        if (!EngineClient::locateDefault(&program, &arguments, &error))
            QSKIP(qPrintable(error));
        engine.setCommand(program, arguments);

        QuerySession other(&engine); // 모니터 말고 다른 접속
        bool done = false, connected = false;
        other.connectTo(spec, profile.id, [&](bool ok) {
            connected = ok;
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done, 60000);
        QVERIFY(connected);

        QSettings().setValue(QStringLiteral("monitor/autoRefreshSeconds"), 0); // 테스트가 직접 Refresh
        MonitorTab tab(&engine, profile);
        tab.setAttribute(Qt::WA_DontShowOnScreen);
        tab.resize(1100, 700);
        tab.show();
        QVERIFY(tab.trendToggle()->isChecked());
        tab.trendPanel()->setMode(Mode::Sessions); // 앞 테스트가 남긴 설정과 상관없이
        tab.start(spec);
        QTRY_VERIFY_WITH_TIMEOUT(tab.trendPanel()->history().count() == 1 || tab.statusText().startsWith(QStringLiteral("Could not")), 60000);
        if (tab.trendPanel()->history().count() == 0)
            QFAIL(qPrintable(tab.statusText()));
        const Sample first = tab.trendPanel()->history().samples().last();
        QVERIFY2(first.total >= 1, qPrintable(QString::number(first.total)));
        QTest::qWait(1100); // 표본 시각이 달라지게
        tab.refresh();
        QTRY_COMPARE_WITH_TIMEOUT(tab.trendPanel()->history().count(), 2, 60000);
        const ResultChart::Data d = tab.trendPanel()->view()->data();
        QVERIFY(d.problem.isEmpty());
        QCOMPARE(d.labels.size(), 2);
        QString seen;
        for (int r = 0; r < tab.sessionsTable()->rowCount(); ++r)
            seen += tab.sessionsTable()->item(r, 0)->text() + u' ' + tab.sessionsTable()->item(r, 1)->text() + u' '
                    + tab.sessionsTable()->item(r, 2)->text() + u'\n';
        QVERIFY2(d.series[0].values.last() >= 1,
                 qPrintable(QStringLiteral("totals %1, %2; %3\n%4").arg(d.series[0].values.first()).arg(d.series[0].values.last())
                                .arg(tab.statusText(), seen)));

        tab.trendToggle()->setChecked(false);
        QVERIFY(!tab.trendPanel()->isVisible());
        QCOMPARE(QSettings().value(QStringLiteral("monitor/showTrend")).toBool(), false);
        QSettings().remove(QStringLiteral("monitor/showTrend"));

        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (!shot.isEmpty()) {
            tab.trendToggle()->setChecked(true);
            QTest::qWait(100);
            QVERIFY(tab.grab().save(QStringLiteral("%1-%2.png").arg(shot, QString::fromLatin1(QTest::currentDataTag()))));
        }
        QSettings().remove(QStringLiteral("monitor/autoRefreshSeconds"));
    }

    // DBARO_TEST_SHOT이 있으면 한 시간치 가짜 표본으로 두 보기를 다크·라이트 화면으로 남긴다
    void screenshots()
    {
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (shot.isEmpty())
            QSKIP("DBARO_TEST_SHOT is not set");
        const QString cpu = cpuLabel();
        for (Theme::Kind kind : {Theme::Kind::Dark, Theme::Kind::Light}) {
            Theme::apply(kind);
            MonitorTrendPanel panel;
            panel.setAttribute(Qt::WA_DontShowOnScreen);
            panel.resize(1000, 240);
            panel.show();
            for (int i = 0; i < 180; ++i) {
                if (i >= 90 && i < 96)
                    continue; // 잠깐 읽지 않은 동안 (끊긴 자리)
                const int io = 2 + int(3 * std::sin(i / 9.0) + 3);
                const int lock = (i > 120 && i < 140) ? 3 : 0;
                const int cpuN = 3 + (i % 7 == 0 ? 2 : 0);
                panel.addSample(make(9 * 3600 + i * 10, 40 + i / 20, cpuN + io + lock + 1, lock,
                                     {{cpu, cpuN}, {"db file sequential read", io}, {"enq: TX - row lock contention", lock}, {"log file sync", 1}}),
                                30000);
            }
            const QString theme = kind == Theme::Kind::Dark ? QStringLiteral("dark") : QStringLiteral("light");
            panel.setWindowMinutes(30);
            panel.setMode(Mode::Sessions);
            QVERIFY(panel.grab().save(QStringLiteral("%1-%2-sessions.png").arg(shot, theme)));
            panel.setMode(Mode::Waits);
            QVERIFY(panel.grab().save(QStringLiteral("%1-%2-waits.png").arg(shot, theme)));
        }
        QSettings().remove(QStringLiteral("monitor/trendMode"));
        QSettings().remove(QStringLiteral("monitor/trendMinutes"));
    }
};

QTEST_MAIN(MonitorTrendTest)
#include "MonitorTrendTest.moc"
