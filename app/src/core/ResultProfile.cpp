#include "ResultProfile.h"

#include "ResultExport.h"

#include <QHash>
#include <QSet>
#include <QTimeZone>

#include <algorithm>
#include <cmath>

namespace ResultProfile {

using ResultChart::Kind;

namespace {

constexpr int kFewValues = 20;       // 이보다 적으면 벗어난 값·맞지 않는 값을 말하지 않는다
constexpr double kMostly = 0.95;     // 이만큼이 숫자(날짜)면 나머지를 맞지 않는 값으로 본다
constexpr double kFence = 3.0;       // 사분위 범위의 몇 배
constexpr qint64 kDayMs = 24LL * 60 * 60 * 1000;

bool isNull(const QCborValue &value)
{
    return value.isNull() || value.isUndefined();
}

void profileNumbers(const QString &name, QList<QPair<double, int>> numbers, Column *column)
{
    if (numbers.isEmpty())
        return;
    std::stable_sort(numbers.begin(), numbers.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    const auto at = [&](double p) { return numbers.at(qsizetype(p * double(numbers.size() - 1) + 0.5)); };
    column->minRow = numbers.first().second;
    column->maxRow = numbers.last().second;
    column->p25Row = at(0.25).second;
    column->medianRow = at(0.5).second;
    column->p75Row = at(0.75).second;
    for (const auto &[value, row] : std::as_const(numbers))
        column->sum += value;
    column->mean = column->sum / double(numbers.size());

    const double low = at(0.25).first, high = at(0.75).first, range = high - low;
    if (numbers.size() < kFewValues || range <= 0 || ResultChart::looksLikeId(name))
        return;
    QList<QPair<double, int>> far; // (벗어난 정도, 행)
    for (const auto &[value, row] : std::as_const(numbers)) {
        const double distance = std::max(low - value, value - high);
        if (distance > kFence * range)
            far.append({distance, row});
    }
    std::stable_sort(far.begin(), far.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    column->outliers = int(far.size());
    for (const auto &[distance, row] : far.mid(0, kMaxRowsListed))
        column->outlierRows.append(row);
}

void profileDates(const QList<QPair<qint64, int>> &dates, Column *column)
{
    if (dates.isEmpty())
        return;
    const auto byDate = [](const auto &a, const auto &b) { return a.first < b.first; };
    column->minRow = std::min_element(dates.cbegin(), dates.cend(), byDate)->second;
    column->maxRow = std::max_element(dates.cbegin(), dates.cend(), byDate)->second;
    // 거의 날마다 있는 날짜인데 빠진 날 (9999-12-31 같은 값이 섞여 범위가 넓으면 말하지 않는다)
    QSet<qint64> days;
    for (const auto &[ms, row] : dates)
        days.insert(ms >= 0 ? ms / kDayMs : (ms - kDayMs + 1) / kDayMs);
    const auto [first, last] = std::minmax_element(days.cbegin(), days.cend());
    const qint64 span = *last - *first + 1;
    if (days.size() < 7 || span == days.size() || double(days.size()) < 0.7 * double(span))
        return;
    column->missingDays = int(span - days.size());
    for (qint64 day = *first; day <= *last && column->missing.size() < kMaxRowsListed; ++day) {
        if (!days.contains(day))
            column->missing.append(QDateTime::fromMSecsSinceEpoch(day * kDayMs, QTimeZone::UTC).date());
    }
}

Column profileColumn(const ResultChart::Table &table, int c, Kind kind)
{
    Column column;
    column.kind = kind;
    struct Seen
    {
        int row;
        int count;
    };
    QHash<QString, Seen> seen;
    QList<QPair<double, int>> numbers;
    QList<QPair<qint64, int>> dates;
    for (int r = 0; r < table.rows.size(); ++r) {
        const QCborValue value = table.rows.at(r).at(c);
        if (isNull(value)) {
            ++column.nulls;
            continue;
        }
        ++column.values;
        const QString text = value.isByteArray() ? QString::fromLatin1(value.toByteArray().toHex()) : ResultExport::valueText(value);
        auto it = seen.find(text);
        if (it == seen.end())
            seen.insert(text, {r, 1});
        else
            ++it->count;
        if (const std::optional<double> number = ResultChart::number(value))
            numbers.append({*number, r});
        else if (const std::optional<qint64> ms = ResultChart::dateMs(value))
            dates.append({*ms, r});
        if (value.isString()) {
            const QString trimmed = text.trimmed();
            column.blanks += trimmed.isEmpty();
            column.padded += !trimmed.isEmpty() && trimmed.size() != text.size();
        }
    }
    column.distinct = int(seen.size());

    if (column.distinct < column.values) {
        QList<Seen> counts;
        counts.reserve(seen.size());
        for (const Seen &s : std::as_const(seen))
            counts.append(s);
        // 횟수가 같으면 먼저 나온 것부터 (부를 때마다 같은 차례로)
        const auto more = [](const Seen &a, const Seen &b) { return a.count != b.count ? a.count > b.count : a.row < b.row; };
        const qsizetype keep = std::min<qsizetype>(counts.size(), kTopValues);
        std::partial_sort(counts.begin(), counts.begin() + keep, counts.end(), more);
        for (const Seen &s : counts.mid(0, keep))
            column.top.append({s.row, s.count});
    }

    if (kind == Kind::Number) {
        profileNumbers(table.names.value(c), numbers, &column);
    } else if (kind == Kind::Date) {
        profileDates(dates, &column);
    } else {
        QHash<QString, int> loose;
        for (auto it = seen.cbegin(); it != seen.cend(); ++it) {
            const QString plain = it.key().simplified().toCaseFolded();
            if (!plain.isEmpty() && ++loose[plain] == 2)
                ++column.variants;
        }
        // 대부분 숫자나 날짜로 읽히는 글
        const bool number = numbers.size() >= dates.size();
        const QSet<int> fits = [&] {
            QSet<int> rows;
            if (number) {
                for (const auto &[value, row] : std::as_const(numbers))
                    rows.insert(row);
            } else {
                for (const auto &[value, row] : std::as_const(dates))
                    rows.insert(row);
            }
            return rows;
        }();
        if (column.values >= kFewValues && fits.size() < column.values && double(fits.size()) >= kMostly * column.values) {
            column.mostly = number ? Kind::Number : Kind::Date;
            column.misfits = column.values - int(fits.size());
            for (int r = 0; r < table.rows.size() && column.misfitRows.size() < kMaxRowsListed; ++r) {
                if (!isNull(table.rows.at(r).at(c)) && !fits.contains(r))
                    column.misfitRows.append(r);
            }
        }
    }
    return column;
}

} // namespace

Profile of(const ResultChart::Table &table)
{
    Profile profile;
    profile.rows = int(table.rows.size());
    QSet<QByteArray> rows;
    for (const QCborArray &row : table.rows) {
        const QByteArray key = QCborValue(row).toCbor();
        if (rows.contains(key))
            ++profile.duplicates;
        else
            rows.insert(key);
    }
    const QList<Kind> kinds = ResultChart::classify(table);
    for (int c = 0; c < table.names.size(); ++c)
        profile.columns.append(profileColumn(table, c, kinds.value(c)));
    return profile;
}

} // namespace ResultProfile
