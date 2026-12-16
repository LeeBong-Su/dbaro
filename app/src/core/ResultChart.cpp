#include "ResultChart.h"

#include "ResultExport.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>
#include <iterator>
#include <utility>
#include <cmath>
#include <limits>
#include <numeric>

namespace ResultChart {

namespace {

constexpr int kClassifyRows = 2000; // 컬럼 종류는 앞의 이만큼만 보고 정한다
constexpr int kMaxSeries = 8;       // 처음에 고르는 값 컬럼 수
constexpr int kPieSlices = 12;      // 이보다 많으면 큰 것 11개 + 그 밖
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

bool isNull(const QCborValue &value)
{
    return value.isNull() || value.isUndefined();
}

// dept_id, empNo, seq 처럼 값이 아니라 번호인 컬럼. 다른 숫자 컬럼이 있으면 처음 값으로 고르지 않는다
bool looksLikeId(const QString &name)
{
    static const QRegularExpression pattern(QStringLiteral("(^|_)(id|no|num|seq|code|cd)$|[a-z](Id|No|Seq)$"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression camel(QStringLiteral("[a-z](Id|No|Seq)$"));
    const QRegularExpressionMatch match = pattern.match(name);
    if (!match.hasMatch())
        return false;
    // 대소문자를 가리지 않으면 "valid", "piano" 같은 말도 걸리므로 끝말은 밑줄 뒤이거나 낙타 표기일 때만
    return !match.captured(2).isEmpty() || camel.match(name).hasMatch();
}

constexpr qint64 kSecond = 1000;
constexpr qint64 kMinute = 60 * kSecond;
constexpr qint64 kHour = 60 * kMinute;
constexpr qint64 kDay = 24 * kHour;

QDateTime utc(qint64 ms)
{
    return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC);
}

} // namespace

std::optional<double> number(const QCborValue &value)
{
    switch (value.type()) {
    case QCborValue::Integer:
        return double(value.toInteger());
    case QCborValue::Double: {
        const double d = value.toDouble();
        if (std::isfinite(d))
            return d;
        return std::nullopt;
    }
    case QCborValue::String: {
        const QString s = value.toString().trimmed();
        if (s.isEmpty() || s.size() > 64)
            return std::nullopt;
        bool ok = false;
        const double d = QLocale::c().toDouble(s, &ok);
        if (ok && std::isfinite(d))
            return d;
        return std::nullopt;
    }
    default:
        return std::nullopt;
    }
}

std::optional<qint64> dateMs(const QCborValue &value)
{
    if (!value.isString())
        return std::nullopt;
    static const QRegularExpression pattern(QStringLiteral(
        R"(^(\d{4})-(\d{2})-(\d{2})(?:[ T](\d{2}):(\d{2})(?::(\d{2})(?:\.(\d{1,9}))?)?)?(?:\s*(?:Z|[+-]\d{2}(?::?\d{2})?))?$)"));
    const QRegularExpressionMatch m = pattern.match(value.toString().trimmed());
    if (!m.hasMatch())
        return std::nullopt;
    const QDate date(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    if (!date.isValid())
        return std::nullopt;
    int msec = 0;
    if (!m.captured(7).isEmpty())
        msec = (m.captured(7) + QStringLiteral("00")).left(3).toInt();
    const QTime time(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).toInt(), msec);
    if (!time.isValid())
        return std::nullopt;
    return QDateTime(date, time, QTimeZone::UTC).toMSecsSinceEpoch();
}

QString text(const QCborValue &value)
{
    if (isNull(value))
        return QStringLiteral("<null>");
    QString s = ResultExport::valueText(value);
    s.replace(u'\n', u' ');
    return s;
}

QList<Kind> classify(const Table &table)
{
    QList<Kind> kinds;
    const int rows = int(std::min<qsizetype>(table.rows.size(), kClassifyRows));
    for (int c = 0; c < table.names.size(); ++c) {
        bool any = false, allNumbers = true, allDates = true;
        for (int r = 0; r < rows && (allNumbers || allDates); ++r) {
            const QCborValue value = table.rows[r].at(c);
            if (isNull(value))
                continue;
            any = true;
            if (allNumbers && !number(value))
                allNumbers = false;
            if (allDates && !dateMs(value))
                allDates = false;
        }
        if (!any)
            kinds.append(table.numeric.value(c) ? Kind::Number : Kind::Text);
        else if (allNumbers)
            kinds.append(Kind::Number);
        else if (allDates)
            kinds.append(Kind::Date);
        else
            kinds.append(Kind::Text);
    }
    return kinds;
}

Spec suggest(const Table &table, const QList<Kind> &kinds)
{
    QList<int> dates, texts, numbers;
    for (int c = 0; c < kinds.size(); ++c) {
        switch (kinds[c]) {
        case Kind::Date:
            dates.append(c);
            break;
        case Kind::Number:
            numbers.append(c);
            break;
        case Kind::Text:
            texts.append(c);
            break;
        }
    }
    Spec spec;
    const auto values = [&](int x) {
        QList<int> y, ids;
        for (int c : numbers) {
            if (c == x)
                continue;
            (looksLikeId(table.names.value(c)) ? ids : y).append(c);
        }
        if (y.isEmpty())
            y = ids;
        return y.mid(0, kMaxSeries);
    };
    if (!dates.isEmpty()) {
        spec.type = Type::Line;
        spec.x = dates.first();
    } else if (!texts.isEmpty()) {
        spec.type = Type::Bar;
        spec.x = texts.first();
    } else if (numbers.size() >= 2) {
        // 숫자만: 첫 컬럼을 X로 (번호 컬럼이면 항목별 막대, 아니면 그 값을 따라 선)
        spec.x = numbers.first();
        spec.type = looksLikeId(table.names.value(spec.x)) ? Type::Bar : Type::Line;
    } else {
        spec.type = Type::Bar;
        spec.x = -1;
    }
    spec.y = values(spec.x);
    return spec;
}

Spec fit(const Spec &spec, const Table &table, const QList<Kind> &kinds)
{
    Spec fitted = spec;
    if (fitted.x >= table.names.size())
        fitted.x = -1;
    fitted.y.clear();
    for (int c : spec.y) {
        if (c >= 0 && c < kinds.size() && kinds[c] == Kind::Number && c != fitted.x && !fitted.y.contains(c))
            fitted.y.append(c);
    }
    if (fitted.y.isEmpty() && !spec.y.isEmpty())
        fitted.y = suggest(table, kinds).y;
    fitted.y.removeAll(fitted.x);
    if (!canStack(fitted.type))
        fitted.stacked = false;
    return fitted;
}

int rowLimit(Type type)
{
    switch (type) {
    case Type::Bar:
    case Type::HorizontalBar:
        return 500;
    case Type::Pie:
        return 5000;
    case Type::Line:
    case Type::Area:
    case Type::Scatter:
        return 50000;
    }
    return 500;
}

bool canStack(Type type)
{
    return type == Type::Bar || type == Type::HorizontalBar || type == Type::Area;
}

QString typeName(Type type)
{
    switch (type) {
    case Type::Bar:
        return QCoreApplication::translate("ResultChart", "Bar");
    case Type::HorizontalBar:
        return QCoreApplication::translate("ResultChart", "Horizontal Bar");
    case Type::Line:
        return QCoreApplication::translate("ResultChart", "Line");
    case Type::Area:
        return QCoreApplication::translate("ResultChart", "Area");
    case Type::Pie:
        return QCoreApplication::translate("ResultChart", "Pie");
    case Type::Scatter:
        return QCoreApplication::translate("ResultChart", "Scatter");
    }
    return {};
}

QList<Type> types()
{
    return {Type::Bar, Type::HorizontalBar, Type::Line, Type::Area, Type::Pie, Type::Scatter};
}

Data build(const Table &table, const QList<Kind> &kinds, const Spec &spec)
{
    Data data;
    data.type = spec.type;
    data.totalRows = std::max(int(table.rows.size()), table.totalRows);
    data.xKind = spec.x < 0 ? Kind::Number : kinds.value(spec.x, Kind::Text);
    data.xName = spec.x < 0 ? QCoreApplication::translate("ResultChart", "Row") : table.names.value(spec.x);
    data.continuous = (spec.type == Type::Line || spec.type == Type::Area || spec.type == Type::Scatter)
                      && data.xKind != Kind::Text;

    QList<int> y = spec.y;
    if (spec.type == Type::Pie)
        y = y.mid(0, 1); // 원은 첫 값 컬럼만
    data.stacked = spec.stacked && canStack(spec.type) && y.size() >= 2;
    if (y.isEmpty()) {
        data.problem = kinds.contains(Kind::Number) ? QCoreApplication::translate("ResultChart", "Pick a value column to draw.")
                                                    : QCoreApplication::translate("ResultChart", "There is no column with numbers to draw.");
        return data;
    }
    if (table.rows.isEmpty()) {
        data.problem = QCoreApplication::translate("ResultChart", "There are no rows to draw.");
        return data;
    }
    for (int c : y)
        data.series.append({table.names.value(c), {}});

    const int limit = rowLimit(spec.type);
    int r = 0;
    for (; r < table.rows.size() && data.labels.size() < limit; ++r) {
        const QCborArray &row = table.rows[r];
        double x = data.labels.size();
        if (data.continuous) {
            if (spec.x < 0) {
                x = r + 1;
            } else if (data.xKind == Kind::Number) {
                const auto v = number(row.at(spec.x));
                if (!v) {
                    ++data.skippedRows;
                    continue;
                }
                x = *v;
            } else {
                const auto v = dateMs(row.at(spec.x));
                if (!v) {
                    ++data.skippedRows;
                    continue;
                }
                x = double(*v);
            }
        }
        data.labels.append(spec.x < 0 ? QString::number(r + 1) : text(row.at(spec.x)));
        data.xs.append(x);
        data.rows.append(r);
        for (int s = 0; s < y.size(); ++s) {
            const auto v = number(row.at(y[s]));
            data.series[s].values.append(v ? *v : kNaN);
        }
    }
    data.usedRows = r;

    // 선·영역은 X 순서로 잇는다 (결과가 X로 정렬되어 있지 않아도)
    if (data.continuous && spec.type != Type::Scatter) {
        QList<int> order(data.xs.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return data.xs[a] < data.xs[b]; });
        const auto reorder = [&order](auto &list) {
            auto copy = list;
            for (int i = 0; i < order.size(); ++i)
                list[i] = copy[order[i]];
        };
        reorder(data.labels);
        reorder(data.xs);
        reorder(data.rows);
        for (Series &series : data.series)
            reorder(series.values);
    }

    if (spec.type == Type::Pie) {
        // 0보다 큰 값만 조각으로. 많으면 큰 것만 원래 순서대로 남기고 나머지는 "그 밖"
        QList<int> keep;
        for (int i = 0; i < data.labels.size(); ++i) {
            const double v = data.series[0].values[i];
            if (!std::isnan(v) && v > 0)
                keep.append(i);
        }
        double others = 0;
        if (keep.size() > kPieSlices) {
            QList<int> bySize = keep;
            std::stable_sort(bySize.begin(), bySize.end(),
                             [&](int a, int b) { return data.series[0].values[a] > data.series[0].values[b]; });
            const QList<int> big = bySize.mid(0, kPieSlices - 1);
            for (int i : bySize.mid(kPieSlices - 1))
                others += data.series[0].values[i];
            data.otherSlices = int(keep.size()) - int(big.size());
            keep.clear();
            for (int i = 0; i < data.labels.size(); ++i) {
                if (big.contains(i))
                    keep.append(i);
            }
        }
        QStringList labels;
        QList<double> xs, values;
        QList<int> rows;
        for (int i : keep) {
            labels.append(data.labels[i]);
            xs.append(xs.size());
            values.append(data.series[0].values[i]);
            rows.append(data.rows[i]);
        }
        if (data.otherSlices > 0) {
            labels.append(QCoreApplication::translate("ResultChart", "Others (%n)", nullptr, data.otherSlices));
            xs.append(xs.size());
            values.append(others);
            rows.append(-1);
        }
        data.labels = labels;
        data.xs = xs;
        data.rows = rows;
        data.series[0].values = values;
        if (data.labels.isEmpty()) {
            data.problem = QCoreApplication::translate("ResultChart", "A pie needs values greater than zero.");
            return data;
        }
    }

    bool anyValue = false;
    for (const Series &series : std::as_const(data.series)) {
        for (double v : series.values)
            anyValue = anyValue || !std::isnan(v);
    }
    if (data.labels.isEmpty())
        data.problem = data.skippedRows > 0 ? QCoreApplication::translate("ResultChart", "No row has a value in the X column %1.").arg(data.xName)
                                            : QCoreApplication::translate("ResultChart", "There are no rows to draw.");
    else if (!anyValue)
        data.problem = QCoreApplication::translate("ResultChart", "The value columns have no numbers in these rows.");
    return data;
}

QList<double> niceTicks(double min, double max, int maxCount, double *step)
{
    if (!std::isfinite(min) || !std::isfinite(max) || maxCount < 1)
        return {};
    if (min > max)
        std::swap(min, max);
    if (min == max) {
        const double pad = min == 0 ? 1 : std::abs(min) * 0.1;
        min -= pad;
        max += pad;
    }
    const double raw = (max - min) / maxCount;
    const double magnitude = std::pow(10.0, std::floor(std::log10(raw)));
    const double residual = raw / magnitude;
    const double s = (residual <= 1 ? 1 : residual <= 2 ? 2 : residual <= 5 ? 5 : 10) * magnitude;
    const double first = std::floor(min / s + 1e-9) * s;
    const double last = std::ceil(max / s - 1e-9) * s;
    QList<double> ticks;
    const int count = int(std::llround((last - first) / s));
    for (int i = 0; i <= count && i < 1000; ++i) {
        double t = first + i * s;
        if (std::abs(t) < s * 1e-9)
            t = 0;
        ticks.append(t);
    }
    if (step)
        *step = s;
    return ticks;
}

QString formatNumber(double value, double step)
{
    const QLocale locale;
    if (std::isnan(value))
        return QStringLiteral("-");
    if (step <= 0) {
        // 툴팁: 정수는 자릿수 구분, 실수는 소수 6자리까지 (끝의 0은 지운다)
        if (value == std::floor(value) && std::abs(value) < 1e15)
            return locale.toString(qint64(value));
        QString s = locale.toString(value, 'f', 6);
        const QChar point = locale.decimalPoint().front();
        if (s.contains(point)) {
            while (s.endsWith(u'0'))
                s.chop(1);
            if (s.endsWith(point))
                s.chop(1);
        }
        return s;
    }
    // 눈금 간격을 그대로 나타낼 수 있는 소수 자리 (0.25 → 2), 끝의 0은 지운다
    const auto decimalsFor = [](double x) {
        for (int d = 0; d < 10; ++d) {
            const double scaled = x * std::pow(10.0, d);
            if (std::abs(scaled - std::round(scaled)) < 1e-6 * std::max(1.0, std::abs(scaled)))
                return d;
        }
        return 10;
    };
    const auto trimmed = [&locale](QString s) {
        const QChar point = locale.decimalPoint().front();
        if (s.contains(point)) {
            while (s.endsWith(u'0'))
                s.chop(1);
            if (s.endsWith(point))
                s.chop(1);
        }
        return s;
    };
    // 간격이 1000 이상이면 K·M·B·T로 줄인다 (간격이 그 단위의 1/10 이상인 가장 큰 단위)
    if (std::abs(step) >= 1000) {
        static const struct { double unit; const char *suffix; } units[] = {
            {1e12, "T"}, {1e9, "B"}, {1e6, "M"}, {1e3, "K"}};
        for (const auto &u : units) {
            if (step >= u.unit / 10) {
                const QString s = trimmed(locale.toString(value / u.unit, 'f', decimalsFor(step / u.unit)));
                return s == QStringLiteral("0") ? s : s + QLatin1String(u.suffix);
            }
        }
    }
    return trimmed(locale.toString(value, 'f', decimalsFor(step)));
}

QList<qint64> dateTicks(qint64 min, qint64 max, int maxCount, QString *labelFormat)
{
    if (min > max)
        std::swap(min, max);
    maxCount = std::max(1, maxCount);
    const QDateTime a = utc(min), b = utc(max);
    const bool sameDay = a.date() == b.date();
    const bool sameYear = a.date().year() == b.date().year();
    if (min == max) {
        if (labelFormat)
            *labelFormat = a.time() == QTime(0, 0) ? QStringLiteral("yyyy-MM-dd") : QStringLiteral("yyyy-MM-dd HH:mm:ss");
        return {min};
    }

    // 고정 간격 (초 ~ 주)
    static const qint64 fixed[] = {kSecond,      2 * kSecond,  5 * kSecond,  10 * kSecond, 15 * kSecond, 30 * kSecond,
                                   kMinute,      2 * kMinute,  5 * kMinute,  10 * kMinute, 15 * kMinute, 30 * kMinute,
                                   kHour,        2 * kHour,    3 * kHour,    6 * kHour,    12 * kHour,   kDay,
                                   2 * kDay,     7 * kDay};
    const qint64 range = max - min;
    const bool wholeDays = a.time() == QTime(0, 0) && b.time() == QTime(0, 0); // 날짜만 있는 값: 하루보다 잘게 나누지 않는다
    for (qint64 step : fixed) {
        if (range / step > maxCount || (wholeDays && step < kDay))
            continue;
        QList<qint64> ticks;
        const qint64 origin = step == 7 * kDay ? 4 * kDay : 0; // 주는 월요일부터 (1970-01-05가 월요일)
        qint64 first = ((min - origin) / step) * step + origin;
        if (first < min)
            first += step;
        for (qint64 t = first; t <= max; t += step)
            ticks.append(t);
        if (labelFormat) {
            if (step < kMinute)
                *labelFormat = sameDay ? QStringLiteral("HH:mm:ss") : QStringLiteral("MM-dd HH:mm:ss");
            else if (step < kDay)
                *labelFormat = sameDay ? QStringLiteral("HH:mm") : QStringLiteral("MM-dd HH:mm");
            else
                *labelFormat = sameYear ? QStringLiteral("MM-dd") : QStringLiteral("yyyy-MM-dd");
        }
        return ticks;
    }

    // 달·해 간격 (달력대로)
    static const int months[] = {1, 2, 3, 6, 12, 24, 60, 120, 240, 600, 1200};
    const int spanMonths = (b.date().year() - a.date().year()) * 12 + b.date().month() - a.date().month() + 1;
    for (int step : months) {
        if (spanMonths / step > maxCount && step != months[std::size(months) - 1])
            continue;
        QDate d(a.date().year(), a.date().month(), 1);
        if (step >= 12) {
            const int years = step / 12;
            d = QDate(a.date().year() - ((a.date().year() % years) + years) % years, 1, 1);
        } else {
            d = d.addMonths(-((d.month() - 1) % step));
        }
        QList<qint64> ticks;
        for (; ticks.size() < 1000; d = d.addMonths(step)) {
            const qint64 t = QDateTime(d, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch();
            if (t > max)
                break;
            if (t >= min)
                ticks.append(t);
        }
        if (labelFormat)
            *labelFormat = step >= 12 ? QStringLiteral("yyyy") : QStringLiteral("yyyy-MM");
        return ticks;
    }
    return {min, max};
}

QString formatDate(qint64 ms, const QString &format)
{
    return utc(ms).toString(format);
}

} // namespace ResultChart
