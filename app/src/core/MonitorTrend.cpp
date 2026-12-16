#include "MonitorTrend.h"

#include <QCborArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QTimeZone>

#include <algorithm>
#include <limits>

namespace MonitorTrend {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

} // namespace

qint64 localNow()
{
    const QDateTime now = QDateTime::currentDateTime();
    return now.toMSecsSinceEpoch() + qint64(now.offsetFromUtc()) * 1000;
}

QString cpuLabel()
{
    return QCoreApplication::translate("MonitorTrend", "CPU (no wait)");
}

Sample sample(const QCborMap &result, qint64 at)
{
    Sample s;
    s.at = at;
    s.total = 0;
    for (const QCborValue &value : result.value(QStringLiteral("sessions")).toArray()) {
        const QCborMap session = value.toMap();
        if (session.value(QStringLiteral("background")).toBool() || session.value(QStringLiteral("self")).toBool())
            continue;
        ++s.total;
        if (!session.value(QStringLiteral("blockedBy")).toArray().isEmpty())
            ++s.waiting;
        if (session.value(QStringLiteral("active")).toBool()) {
            ++s.active;
            QString wait = session.value(QStringLiteral("wait")).toString().trimmed();
            if (wait.isEmpty() || wait == QStringLiteral("ON CPU"))
                wait = cpuLabel();
            ++s.waits[wait];
        }
    }
    return s;
}

void History::add(const Sample &sample, qint64 gapMs)
{
    if (!m_samples.isEmpty()) {
        const Sample &last = m_samples.last();
        if (sample.at <= last.at)
            return; // 시계가 거꾸로 가면 (같은 시각에 두 번 읽음) 버린다
        if (gapMs > 0 && !last.isGap() && sample.at - last.at > gapMs) {
            Sample gap;
            gap.at = last.at + 1;
            m_samples.append(gap);
        }
    }
    m_samples.append(sample);
    const qint64 oldest = sample.at - m_keepMs;
    while (!m_samples.isEmpty() && (m_samples.first().at < oldest || m_samples.first().isGap()))
        m_samples.removeFirst();
}

int History::count() const
{
    return int(std::count_if(m_samples.cbegin(), m_samples.cend(), [](const Sample &s) { return !s.isGap(); }));
}

qint64 History::firstAt() const
{
    return m_samples.isEmpty() ? 0 : m_samples.first().at;
}

ResultChart::Data History::chart(Mode mode, qint64 windowMs, int topWaits) const
{
    using namespace ResultChart;
    Data d;
    d.type = mode == Mode::Sessions ? Type::Line : Type::Area;
    d.continuous = true;
    d.xKind = Kind::Date;
    d.xName = QCoreApplication::translate("MonitorTrend", "Time");
    if (count() == 0) {
        d.problem = QCoreApplication::translate("MonitorTrend", "No samples yet. The chart fills in each time the session list is read (Auto refresh).");
        return d;
    }
    const qint64 from = m_samples.last().at - windowMs;
    QList<const Sample *> window;
    for (const Sample &s : m_samples) {
        if (s.at >= from)
            window.append(&s);
    }
    while (!window.isEmpty() && window.first()->isGap())
        window.removeFirst();

    for (const Sample *s : std::as_const(window)) {
        d.labels.append(s->isGap() ? QString() : QDateTime::fromMSecsSinceEpoch(s->at, QTimeZone::UTC).toString(QStringLiteral("HH:mm:ss")));
        d.xs.append(double(s->at));
        d.rows.append(-1);
    }
    const auto value = [](const Sample *s, int v) { return s->isGap() ? kNaN : double(v); };

    if (mode == Mode::Sessions) {
        d.series = {{QCoreApplication::translate("MonitorTrend", "Sessions"), {}}, {QCoreApplication::translate("MonitorTrend", "Active"), {}}, {QCoreApplication::translate("MonitorTrend", "Waiting for a lock"), {}}};
        for (const Sample *s : std::as_const(window)) {
            d.series[0].values.append(value(s, s->total));
            d.series[1].values.append(value(s, s->active));
            d.series[2].values.append(value(s, s->waiting));
        }
    } else {
        // 이 동안 가장 많았던 대기부터
        QMap<QString, qint64> totals;
        for (const Sample *s : std::as_const(window)) {
            for (auto it = s->waits.cbegin(); it != s->waits.cend(); ++it)
                totals[it.key()] += it.value();
        }
        QStringList keys = totals.keys();
        std::stable_sort(keys.begin(), keys.end(), [&totals](const QString &a, const QString &b) { return totals[a] > totals[b]; });
        QStringList top = keys;
        bool others = false;
        if (keys.size() > topWaits + 1) {
            top = keys.mid(0, topWaits);
            others = true;
        }
        d.stacked = true;
        if (top.isEmpty())
            d.series.append({QCoreApplication::translate("MonitorTrend", "Active"), {}});
        for (const QString &key : std::as_const(top))
            d.series.append({key, {}});
        if (others)
            d.series.append({QCoreApplication::translate("MonitorTrend", "Other waits"), {}});
        for (const Sample *s : std::as_const(window)) {
            if (top.isEmpty()) {
                d.series[0].values.append(value(s, s->active));
                continue;
            }
            int rest = s->active;
            for (int i = 0; i < top.size(); ++i) {
                const int n = s->waits.value(top[i]);
                rest -= n;
                d.series[i].values.append(value(s, n));
            }
            if (others)
                d.series.last().values.append(value(s, std::max(0, rest)));
        }
        if (d.series.size() < 2)
            d.stacked = false;
    }
    d.totalRows = d.usedRows = int(window.size());
    return d;
}

} // namespace MonitorTrend
