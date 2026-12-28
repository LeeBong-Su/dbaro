#include "AiResultTools.h"

#include "core/ResultProfile.h"
#include "core/SensitiveData.h"

#include <QLocale>

#include <algorithm>

namespace {

using ResultChart::Kind;
using ResultChart::Type;

constexpr int kMaxChars = 40000;
constexpr int kMaxSqlChars = 6000;

const QList<QPair<QString, Type>> &chartTypes()
{
    static const QList<QPair<QString, Type>> types{
        {QStringLiteral("bar"), Type::Bar},   {QStringLiteral("horizontal_bar"), Type::HorizontalBar}, {QStringLiteral("line"), Type::Line},
        {QStringLiteral("area"), Type::Area}, {QStringLiteral("pie"), Type::Pie},                      {QStringLiteral("scatter"), Type::Scatter},
    };
    return types;
}

QString chartName(Type type)
{
    for (const auto &[name, value] : chartTypes()) {
        if (value == type)
            return name;
    }
    return {};
}

QString kindName(Kind kind)
{
    return kind == Kind::Number ? QStringLiteral("number") : kind == Kind::Date ? QStringLiteral("date") : QStringLiteral("text");
}

QString count(qint64 n)
{
    return QLocale(QLocale::English, QLocale::UnitedStates).toString(n);
}

QString rowList(const QList<int> &rows, int total)
{
    QStringList list;
    for (int row : rows)
        list << QString::number(row + 1);
    return QStringLiteral("row(s) %1%2").arg(list.join(QStringLiteral(", ")), total > rows.size() ? QStringLiteral(" ...") : QString());
}

QString numberText(double value)
{
    return QString::number(value, 'g', 10);
}

// 컬럼 하나의 통계. 값은 모두 masker를 거친다
QString columnText(const ResultProfile::Column &p, const ResultChart::Table &table, int c, ResultMasker *masker)
{
    const auto cell = [&](int row) {
        QString text = AiDbTools::cellText(table.rows.at(row).at(c), c, masker);
        return text.size() > 60 ? text.left(60) + QStringLiteral("…") : text;
    };
    QStringList parts{QStringLiteral("%1 value(s), %2 NULL, %3 distinct").arg(count(p.values), count(p.nulls), count(p.distinct))};
    if (masker->isMasked(c)) {
        parts << QStringLiteral("values masked");
    } else if (p.kind != Kind::Text && p.minRow >= 0) {
        // 가려야 할 모양의 값(숫자로만 적은 전화번호)이면 평균과 합도 내지 않는다
        QList<int> rows{p.minRow, p.maxRow};
        if (p.kind == Kind::Number)
            rows << p.p25Row << p.medianRow << p.p75Row;
        const int hidden = masker->hiddenValues();
        QStringList at;
        for (int row : std::as_const(rows))
            at << cell(row);
        if (masker->hiddenValues() > hidden) {
            parts << QStringLiteral("values masked");
        } else if (p.kind == Kind::Number) {
            parts << QStringLiteral("min %1, 25% %2, median %3, 75% %4, max %5, mean %6, sum %7")
                         .arg(at.at(0), at.at(2), at.at(3), at.at(4), at.at(1), numberText(p.mean), numberText(p.sum));
            if (p.outliers > 0) {
                QStringList values;
                for (int row : p.outlierRows)
                    values << QStringLiteral("%1 (row %2)").arg(cell(row)).arg(row + 1);
                parts << QStringLiteral("%1 far from the rest: %2%3").arg(p.outliers).arg(values.join(QStringLiteral(", ")),
                                                                                       p.outliers > p.outlierRows.size() ? QStringLiteral(" ...") : QString());
            }
        } else {
            parts << QStringLiteral("%1 .. %2").arg(at.at(0), at.at(1));
            if (p.missingDays > 0) {
                QStringList days;
                for (const QDate &day : p.missing)
                    days << day.toString(Qt::ISODate);
                parts << QStringLiteral("%1 day(s) in between have no row: %2%3").arg(p.missingDays).arg(days.join(QStringLiteral(", ")),
                                                                                                     p.missingDays > p.missing.size() ? QStringLiteral(" ...") : QString());
            }
        }
    }
    if (!p.top.isEmpty() && (p.kind == Kind::Text || p.distinct <= 50)) {
        QStringList values;
        for (const auto &[row, times] : p.top)
            values << QStringLiteral("%1 (%2)").arg(cell(row), count(times));
        parts << QStringLiteral("most common: %1").arg(values.join(QStringLiteral(", ")));
    }
    if (p.blanks > 0)
        parts << QStringLiteral("%1 blank").arg(count(p.blanks));
    if (p.padded > 0)
        parts << QStringLiteral("%1 with spaces at the start or end").arg(count(p.padded));
    if (p.variants > 0)
        parts << QStringLiteral("%1 value(s) written in more than one way (only case or spaces differ)").arg(count(p.variants));
    if (p.misfits > 0)
        parts << QStringLiteral("almost all are %1s, %2 are not: %3").arg(kindName(p.mostly), count(p.misfits), rowList(p.misfitRows, p.misfits));
    return parts.join(QStringLiteral("; "));
}

} // namespace

QJsonArray AiResultTools::definitions()
{
    const auto property = [](const char *type, const char *description) {
        return QJsonObject{{QStringLiteral("type"), QLatin1String(type)}, {QStringLiteral("description"), QString::fromLatin1(description)}};
    };
    QJsonArray types;
    for (const auto &[name, type] : chartTypes())
        types.append(name);
    const QJsonObject columnNames{{QStringLiteral("type"), QStringLiteral("array")},
                                  {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                                  {QStringLiteral("description"), QStringLiteral("Number columns to draw, by name")}};
    return {
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("read_result")},
            {QStringLiteral("description"),
             QStringLiteral("Read the query result the user has open in a query tab: the SQL, statistics of every column computed over all "
                            "loaded rows (NULLs, distinct and most common values, min, quartiles, max, mean, values far from the rest, missing "
                            "days, duplicates) and the first rows as the user sees them (their filter and sort). Call this when the user asks "
                            "about \"this result\" or wants it summarized, checked or charted. Call it again with from_row to look at other rows, "
                            "for example the rows the statistics point to.")},
            {QStringLiteral("input_schema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                         {QStringLiteral("properties"),
                          QJsonObject{{QStringLiteral("from_row"), property("integer", "First row to return (1 is the first). Omit for the statistics and the first rows.")},
                                      {QStringLiteral("rows"), property("integer", "How many rows to return")}}}}}},
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("show_chart")},
            {QStringLiteral("description"),
             QStringLiteral("Show the result you read with read_result as a chart in the user's result pane. Use line or area for values over "
                            "time, bar to compare groups (horizontal_bar when names are long or many), pie only for a few parts of a whole, "
                            "scatter for how two numbers relate. The chart draws the rows as they are: when they need grouping first, propose "
                            "a query that groups them instead.")},
            {QStringLiteral("input_schema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                         {QStringLiteral("properties"),
                          QJsonObject{{QStringLiteral("type"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("enum"), types}}},
                                      {QStringLiteral("x"), property("string", "Column for the X axis (dates, group names). Omit to use the row number.")},
                                      {QStringLiteral("y"), columnNames},
                                      {QStringLiteral("stacked"), property("boolean", "Stack the values of several columns (bar, horizontal_bar, area)")}}},
                         {QStringLiteral("required"), QJsonArray{QStringLiteral("type"), QStringLiteral("y")}}}}},
    };
}

QString AiResultTools::question(const QString &kind)
{
    if (kind == u"summarize")
        return QStringLiteral("Summarize the query result in my query tab (read it with read_result). Start with what it shows in one or two "
                              "sentences, then the numbers that matter: totals, the largest and smallest groups, the trend. Add only what "
                              "I would want to know. If rows are missing from the result and that changes the answer, say so.");
    if (kind == u"unusual")
        return QStringLiteral("Look for unusual values in the query result in my query tab (read it with read_result): values far from the rest, "
                              "NULL or blank where a value is expected, duplicates, missing days, the same value written in different ways, values "
                              "that do not fit their column. For each one say which rows, why it looks wrong and how to check or fix it. Do not "
                              "list what is normal. If nothing is unusual, say so.");
    return QStringLiteral("Draw the query result in my query tab as the chart that shows the most: read it with read_result, pick the chart type and "
                          "columns, call show_chart, then tell me in one or two sentences what the chart shows. If this result does not "
                          "suit a chart, say why and propose a query that would.");
}

QString AiResultTools::read(const AiResult &result, const AiDbTools::Context::QueryPolicy &policy, const QJsonObject &input, bool *isError)
{
    *isError = result.id == 0;
    if (*isError)
        return QStringLiteral("There is no query result open in the user's query tab. Ask the user to run the query first, or use run_query.");
    const ResultChart::Table &table = result.table;
    const int rows = int(table.rows.size());
    const int shown = qMax(rows, table.totalRows);
    const bool filtered = shown != result.loadedRows;
    const bool first = !input.contains(QStringLiteral("from_row"));
    // 첫 줄에는 값을 쓰지 않는다: 저장하는 대화에는 이 줄만 남는다 (AiChatStore)
    QString text = QStringLiteral("Result in the user's query tab \"%1\": %2 row(s)%3, %4 column(s).\n")
                       .arg(result.tab, count(shown), filtered ? QStringLiteral(" shown by the user's filter, of %1 loaded").arg(count(result.loadedRows)) : QString())
                       .arg(table.names.size());
    if (first) {
        QString sql = result.sql.trimmed();
        if (sql.size() > kMaxSqlChars)
            sql = sql.left(kMaxSqlChars) + QStringLiteral("\n... (cut off)");
        if (!sql.isEmpty())
            text += QStringLiteral("SQL:\n%1\n\n").arg(policy.maskPersonal ? SensitiveData::maskText(sql) : sql);
        if (table.more)
            text += QStringLiteral("NOTE: the database has more rows that are not loaded. Everything below is about the loaded rows only; for totals "
                                   "over all rows, aggregate with run_query.\n");
    }
    const auto column = [&](int c) { return (table.names.at(c) + u' ' + result.types.value(c)).trimmed(); };
    if (!policy.sendRows) {
        QStringList columns;
        for (int c = 0; c < table.names.size(); ++c)
            columns << column(c);
        return text + QStringLiteral("Columns: %1\n(The user does not send result values to the AI: no statistics or rows. Say what to look for in this result, "
                                     "or propose queries that check it.)").arg(columns.join(QStringLiteral(", ")));
    }

    ResultMasker masker(policy.maskPersonal, policy.sensitiveColumns, result.sql, table.names, result.dialect);
    if (first) {
        const ResultProfile::Profile profile = ResultProfile::of(table);
        if (rows < shown)
            text += QStringLiteral("NOTE: the statistics cover the first %1 rows.\n").arg(count(rows));
        text += QStringLiteral("Columns:\n");
        for (int c = 0; c < table.names.size(); ++c)
            text += QStringLiteral("%1. %2: %3\n").arg(c + 1).arg(column(c), columnText(profile.columns.at(c), table, c, &masker));
        if (profile.duplicates > 0)
            text += QStringLiteral("%1 row(s) are exact duplicates of an earlier row.\n").arg(count(profile.duplicates));
        text += u'\n';
    }

    const int from = first ? 1 : qMax(1, input.value(QStringLiteral("from_row")).toInt(1));
    const int limit = qMax(1, policy.maxRows);
    const int wanted = qBound(1, input.value(QStringLiteral("rows")).toInt(first ? qMin(kSampleRows, limit) : limit), limit);
    if (from > rows) {
        text += rows == 0 ? QStringLiteral("(no rows)") : QStringLiteral("There is no row %1: the last one is %2.").arg(from).arg(rows);
        *isError = rows > 0;
        return text;
    }
    QString body;
    int last = from - 1;
    for (int r = from - 1; r < qMin(rows, from - 1 + wanted) && text.size() + body.size() < kMaxChars; ++r) {
        QStringList cells{QString::number(r + 1)};
        for (int c = 0; c < table.names.size(); ++c)
            cells << AiDbTools::cellText(table.rows.at(r).at(c), c, &masker);
        body += cells.join(QStringLiteral(" | ")) + u'\n';
        last = r + 1;
    }
    text += QStringLiteral("Rows %1-%2 of %3, in the user's order:\nrow | %4\n%5").arg(from).arg(last).arg(count(shown)).arg(table.names.join(QStringLiteral(" | ")), body);
    if (masker.hiddenValues() > 0)
        text += QStringLiteral("(Personal data is masked by the user's settings%1. Equal numbers are equal values within this answer.)\n")
                    .arg(masker.maskedColumns().isEmpty() ? QString() : QStringLiteral("; masked columns: ") + masker.maskedColumns().join(QStringLiteral(", ")));
    return text;
}

ResultChart::Spec AiResultTools::chart(const AiResult &result, const QJsonObject &input, QString *problem)
{
    ResultChart::Spec spec;
    const ResultChart::Table &table = result.table;
    const QList<Kind> kinds = ResultChart::classify(table);
    const auto columns = [&] {
        QStringList list;
        for (int c = 0; c < table.names.size(); ++c)
            list << QStringLiteral("%1 (%2)").arg(table.names.at(c), kindName(kinds.value(c)));
        return list.join(QStringLiteral(", "));
    };
    const auto find = [&](const QString &name) {
        const qsizetype exact = table.names.indexOf(name);
        return int(exact >= 0 ? exact : table.names.indexOf(name, 0, Qt::CaseInsensitive));
    };
    if (table.rows.isEmpty()) {
        *problem = QStringLiteral("The result has no rows to draw.");
        return spec;
    }
    const QString type = input.value(QStringLiteral("type")).toString();
    const auto known = std::find_if(chartTypes().cbegin(), chartTypes().cend(), [&](const auto &t) { return t.first == type; });
    if (known == chartTypes().cend()) {
        *problem = QStringLiteral("Unknown chart type \"%1\".").arg(type);
        return spec;
    }
    spec.type = known->second;
    if (const QString x = input.value(QStringLiteral("x")).toString(); !x.isEmpty()) {
        spec.x = find(x);
        if (spec.x < 0) {
            *problem = QStringLiteral("There is no column \"%1\". Columns: %2").arg(x, columns());
            return spec;
        }
    }
    for (const QJsonValue &value : input.value(QStringLiteral("y")).toArray()) {
        const int c = find(value.toString());
        if (c < 0 || kinds.value(c) != Kind::Number) {
            *problem = QStringLiteral("\"%1\" is not a number column of this result. Columns: %2").arg(value.toString(), columns());
            return spec;
        }
        if (c != spec.x && !spec.y.contains(c))
            spec.y.append(c);
    }
    if (spec.y.isEmpty()) {
        *problem = QStringLiteral("Give at least one number column in y (other than x). Columns: %1").arg(columns());
        return spec;
    }
    spec.stacked = input.value(QStringLiteral("stacked")).toBool() && ResultChart::canStack(spec.type);
    return spec;
}

QString AiResultTools::chartShown(const AiResult &result, const ResultChart::Spec &spec)
{
    QStringList y;
    for (int c : spec.y)
        y << result.table.names.value(c);
    const int limit = ResultChart::rowLimit(spec.type);
    return QStringLiteral("The user now sees this chart in the result pane: %1, X %2, values %3.%4")
        .arg(chartName(spec.type), spec.x < 0 ? QStringLiteral("row number") : result.table.names.value(spec.x), y.join(QStringLiteral(", ")),
             result.table.rows.size() > limit ? QStringLiteral(" It draws the first %1 rows.").arg(limit) : QString());
}
