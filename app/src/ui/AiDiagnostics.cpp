#include "AiDiagnostics.h"

#include "AiDbTools.h"
#include "HealthCheckTab.h"
#include "core/SqlDialect.h"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <utility>
#include <cmath>

namespace AiDiagnostics {

namespace {

constexpr int kMaxChars = 40000;

const QStringList &allChecks()
{
    static const QStringList checks{QStringLiteral("invalid_objects"),  QStringLiteral("unusable_indexes"), QStringLiteral("failed_jobs"),
                                    QStringLiteral("backups"),          QStringLiteral("archive_space"),    QStringLiteral("replication"),
                                    QStringLiteral("tablespace_full"),  QStringLiteral("sequence_limit"),   QStringLiteral("xid_wraparound"),
                                    QStringLiteral("fk_without_index"), QStringLiteral("no_primary_key"),   QStringLiteral("stale_statistics"),
                                    QStringLiteral("disabled"),         QStringLiteral("risky_settings"),   QStringLiteral("duplicate_index"),
                                    QStringLiteral("unused_index"),     QStringLiteral("dead_rows")};
    return checks;
}

const QStringList &topSqlOrders()
{
    static const QStringList orders{QStringLiteral("elapsed"), QStringLiteral("cpu"),  QStringLiteral("reads"),     QStringLiteral("diskReads"),
                                    QStringLiteral("executions"), QStringLiteral("rows"), QStringLiteral("avgElapsed")};
    return orders;
}

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties = {}, const QStringList &required = {})
{
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("description"), description},
        {QStringLiteral("input_schema"),
         QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                     {QStringLiteral("properties"), properties},
                     {QStringLiteral("required"), QJsonArray::fromStringList(required)}}},
    };
}

QJsonObject property(const QString &type, const QString &description)
{
    return QJsonObject{{QStringLiteral("type"), type}, {QStringLiteral("description"), description}};
}

QJsonObject enumProperty(const QStringList &values, const QString &description)
{
    QJsonObject p = property(QStringLiteral("string"), description);
    p.insert(QStringLiteral("enum"), QJsonArray::fromStringList(values));
    return p;
}

// ---- 값 글 ----

bool present(const QCborValue &v)
{
    return !(v.isNull() || v.isUndefined() || (v.isString() && v.toString().isEmpty()) || (v.isArray() && v.toArray().isEmpty()));
}

QString text(const QCborValue &v)
{
    if (v.isNull() || v.isUndefined())
        return {};
    if (v.isString())
        return v.toString();
    if (v.isInteger())
        return QString::number(v.toInteger());
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (std::isfinite(d) && d == std::floor(d) && std::abs(d) < 1e15)
            return QString::number(qint64(d));
        return QString::number(d, 'g', 6);
    }
    if (v.isBool())
        return v.toBool() ? QStringLiteral("yes") : QStringLiteral("no");
    if (v.isArray()) {
        QStringList list;
        for (const QCborValue &item : v.toArray())
            list << text(item);
        return list.join(QStringLiteral(", "));
    }
    if (v.isMap())
        return QString::fromUtf8(QJsonDocument::fromVariant(v.toVariant()).toJson(QJsonDocument::Compact));
    return {};
}

QString text(const QCborMap &m, const char *key)
{
    return text(m.value(QLatin1String(key)));
}

bool present(const QCborMap &m, const char *key)
{
    return present(m.value(QLatin1String(key)));
}

bool flag(const QCborMap &m, const char *key)
{
    const QCborValue v = m.value(QLatin1String(key));
    return v.isBool() ? v.toBool() : v.isInteger() ? v.toInteger() != 0 : false;
}

double number(const QCborMap &m, const char *key)
{
    const QCborValue v = m.value(QLatin1String(key));
    if (v.isInteger())
        return double(v.toInteger());
    if (v.isDouble())
        return v.toDouble();
    if (v.isString())
        return v.toString().toDouble();
    return 0;
}

QString oneLine(QString s, int max)
{
    s = s.simplified();
    if (s.size() > max)
        s = s.left(max) + QStringLiteral("…");
    return s;
}

QString bytesText(double b)
{
    static const char *units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    int unit = 0;
    while (std::abs(b) >= 1024 && unit < 5) {
        b /= 1024;
        ++unit;
    }
    return unit == 0 ? QStringLiteral("%1 B").arg(qint64(b)) : QStringLiteral("%1 %2").arg(b, 0, 'f', 1).arg(QLatin1String(units[unit]));
}

QString durationText(double ms)
{
    if (ms < 10)
        return QStringLiteral("%1 ms").arg(ms, 0, 'f', 2);
    if (ms < 1000)
        return QStringLiteral("%1 ms").arg(qint64(std::round(ms)));
    if (ms < 60000)
        return QStringLiteral("%1 s").arg(ms / 1000, 0, 'f', 1);
    if (ms < 3600000)
        return QStringLiteral("%1 min").arg(ms / 60000, 0, 'f', 1);
    return QStringLiteral("%1 h").arg(ms / 3600000, 0, 'f', 1);
}

QString countText(double n)
{
    if (std::abs(n) >= 1e9)
        return QStringLiteral("%1G").arg(n / 1e9, 0, 'f', 1);
    if (std::abs(n) >= 1e6)
        return QStringLiteral("%1M").arg(n / 1e6, 0, 'f', 1);
    if (std::abs(n) >= 1e4)
        return QStringLiteral("%1K").arg(n / 1e3, 0, 'f', 1);
    return QString::number(qint64(n));
}

QString limited(QString s)
{
    if (s.size() > kMaxChars)
        s = s.left(kMaxChars) + QStringLiteral("\n... (cut off at %1 characters)").arg(kMaxChars);
    return s;
}

QStringList notes(const QCborValue &value)
{
    QStringList list;
    if (value.isArray()) {
        for (const QCborValue &n : value.toArray())
            if (!n.toString().trimmed().isEmpty())
                list << n.toString().trimmed();
    } else if (value.isString() && !value.toString().trimmed().isEmpty()) {
        list << value.toString().trimmed();
    } else if (value.isMap()) {
        const QCborMap map = value.toMap();
        for (auto it = map.cbegin(); it != map.cend(); ++it)
            list << QStringLiteral("%1: %2").arg(it.key().toString(), it.value().toString());
    }
    return list;
}

void appendNotes(QStringList &lines, const QCborValue &value, const QString &label = QStringLiteral("Note"))
{
    for (const QString &n : notes(value))
        lines << QStringLiteral("%1: %2").arg(label, n);
}

// 'key value' 조각: 값이 있을 때만
void add(QStringList &parts, const QString &label, const QString &value)
{
    if (!value.isEmpty())
        parts << (label.isEmpty() ? value : label + u' ' + value);
}

QString sqlText(const QString &sql, bool mask, int max)
{
    return oneLine(mask ? maskLiterals(sql) : sql, max);
}

bool contains(const QCborMap &m, const QStringList &keys, const QString &needle)
{
    for (const QString &key : keys)
        if (m.value(key).toString().contains(needle, Qt::CaseInsensitive))
            return true;
    return false;
}

// Oracle DISPLAY_CURSOR의 Peeked Binds 값은 가린다 (조회 결과 값처럼 업무 데이터다)
QString maskPlanValues(const QString &plan)
{
    QStringList lines = maskLiterals(plan).split(u'\n');
    enum { None, Header, Binds } state = None;
    static const QRegularExpression bindLine(QStringLiteral("^(\\s*\\d+\\s*-\\s*.*\\)):\\s*\\S.*$"));
    for (QString &line : lines) {
        if (line.contains(QLatin1String("Peeked Binds"), Qt::CaseInsensitive)) {
            state = Header;
            continue;
        }
        if (state == Header) {
            if (line.trimmed().isEmpty() || line.trimmed().startsWith(QLatin1String("---")))
                continue;
            state = Binds;
        }
        if (state == Binds) {
            const QRegularExpressionMatch match = bindLine.match(line);
            if (match.hasMatch())
                line = match.captured(1) + QStringLiteral(": ?");
            else
                state = None; // 빈 줄이나 다음 구역
        }
    }
    return lines.join(u'\n');
}

// DBMS_XPLAN 표: | 앞의 채움 공백과 긴 ---- 줄을 줄인다 (단계의 들여쓰기는 그대로)
QString compactPlan(const QString &plan)
{
    static const QRegularExpression padding(QStringLiteral(" {2,}\\|"));
    static const QRegularExpression rule(QStringLiteral("^-{20,}$"));
    QStringList lines = plan.split(u'\n');
    for (QString &line : lines) {
        if (line.startsWith(u'|'))
            line.replace(padding, QStringLiteral(" |"));
        else if (rule.match(line).hasMatch())
            line = QStringLiteral("----");
    }
    return lines.join(u'\n');
}

// 따옴표·주석 밖의 ? (MySQL 다이제스트의 값 자리)
bool hasPlaceholder(const QString &sql)
{
    QChar quote;
    for (qsizetype i = 0; i < sql.size(); ++i) {
        const QChar c = sql.at(i);
        if (!quote.isNull()) {
            if (c == u'\\' && quote != u'`')
                ++i;
            else if (c == quote)
                quote = QChar();
            continue;
        }
        if (c == u'\'' || c == u'"' || c == u'`')
            quote = c;
        else if (c == u'-' && sql.mid(i, 2) == QLatin1String("--"))
            i = sql.indexOf(u'\n', i) < 0 ? sql.size() : sql.indexOf(u'\n', i);
        else if (c == u'/' && sql.mid(i, 2) == QLatin1String("/*"))
            i = sql.indexOf(QLatin1String("*/"), i) < 0 ? sql.size() : sql.indexOf(QLatin1String("*/"), i) + 1;
        else if (c == u'?')
            return true;
    }
    return false;
}

// ---- 도구별 글 ----

using Label = std::pair<const char *, const char *>; // 결과 키, 글에 쓸 이름
const Label kTimes[] = {{"cpuMs", "cpu"},
                        {"ioWaitMs", "io wait"},
                        {"lockWaitMs", "lock wait"},
                        {"concurrencyWaitMs", "concurrency wait"},
                        {"clusterWaitMs", "cluster wait"},
                        {"planMs", "planning"}};
const Label kCounts[] = {{"logicalReads", "logical reads"}, {"physicalReads", "disk reads"}, {"rowsExamined", "rows examined"},
                         {"rows", "rows"},                  {"sorts", "sorts"},             {"tempWrites", "temp writes"},
                         {"tmpDiskTables", "tmp disk tables"}, {"noIndexUsed", "no index used"}, {"parseCalls", "parses"}};
const Label kIndexStats[] = {{"rows", "rows"},     {"distinctKeys", "distinct keys"}, {"leafBlocks", "leaf blocks"},
                             {"levels", "levels"}, {"clusteringFactor", "clustering factor"}, {"sampleSize", "sample"},
                             {"pages", "pages"},   {"scans", "scans"},                {"tuplesRead", "tuples read"},
                             {"tuplesFetched", "tuples fetched"}};

QString formatSessions(const QJsonObject &input, const QCborMap &result, bool mask)
{
    const bool activeOnly = input.value(QStringLiteral("active_only")).toBool(true);
    const QString filter = input.value(QStringLiteral("filter")).toString().trimmed();
    QList<QCborMap> sessions;
    int total = 0, active = 0, blocked = 0;
    for (const QCborValue &value : result.value(QStringLiteral("sessions")).toArray()) {
        const QCborMap s = value.toMap();
        if (flag(s, "background") || flag(s, "self"))
            continue;
        ++total;
        if (flag(s, "active"))
            ++active;
        if (present(s, "blockedBy"))
            ++blocked;
        if (activeOnly && !flag(s, "active") && !present(s, "blockedBy") && number(s, "transactionSeconds") <= 0)
            continue;
        if (!filter.isEmpty()
            && !contains(s, {QStringLiteral("user"), QStringLiteral("program"), QStringLiteral("module"), QStringLiteral("client"),
                             QStringLiteral("osUser"), QStringLiteral("database"), QStringLiteral("sql"), QStringLiteral("sqlId")},
                         filter))
            continue;
        sessions << s;
    }
    // 막혀 있는 것, 실행 중인 것, 오래된 것 먼저
    std::stable_sort(sessions.begin(), sessions.end(), [](const QCborMap &a, const QCborMap &b) {
        const bool ba = present(a, "blockedBy"), bb = present(b, "blockedBy");
        if (ba != bb)
            return ba;
        if (flag(a, "active") != flag(b, "active"))
            return flag(a, "active");
        return number(a, "seconds") > number(b, "seconds");
    });
    QStringList lines;
    lines << QStringLiteral("%1 user session(s): %2 active, %3 blocked. Showing %4%5%6.")
                 .arg(total)
                 .arg(active)
                 .arg(blocked)
                 .arg(qMin<qsizetype>(sessions.size(), 60))
                 .arg(activeOnly ? QStringLiteral(" active or blocked or in a transaction") : QString())
                 .arg(filter.isEmpty() ? QString() : QStringLiteral(" matching \"%1\"").arg(filter));
    appendNotes(lines, result.value(QStringLiteral("notes")));
    int shown = 0;
    for (const QCborMap &s : std::as_const(sessions)) {
        if (++shown > 60) {
            lines << QStringLiteral("... %1 more (use filter)").arg(sessions.size() - 60);
            break;
        }
        QStringList parts;
        parts << QStringLiteral("id %1").arg(text(s, "id"));
        add(parts, QStringLiteral("user"), text(s, "user"));
        add(parts, QString(), text(s, "status"));
        if (present(s, "seconds"))
            parts << QStringLiteral("for %1").arg(durationText(number(s, "seconds") * 1000));
        add(parts, QStringLiteral("wait:"), text(s, "wait"));
        if (!flag(s, "active"))
            add(parts, QStringLiteral("idle wait:"), text(s, "idleWait"));
        if (present(s, "blockedBy"))
            parts << QStringLiteral("BLOCKED BY %1").arg(text(s, "blockedBy"));
        if (number(s, "transactionSeconds") > 0)
            parts << QStringLiteral("open transaction %1").arg(durationText(number(s, "transactionSeconds") * 1000));
        add(parts, QStringLiteral("db"), text(s, "database"));
        add(parts, QStringLiteral("program"), text(s, "program"));
        add(parts, QStringLiteral("module"), text(s, "module"));
        add(parts, QStringLiteral("client"), text(s, "client"));
        add(parts, QStringLiteral("os user"), text(s, "osUser"));
        add(parts, QStringLiteral("logon"), text(s, "logonTime"));
        add(parts, QStringLiteral("sql_id"), text(s, "sqlId"));
        QString line = QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        if (present(s, "sql"))
            line += QStringLiteral("\n  %1: %2").arg(flag(s, "sqlIsPrevious") ? QStringLiteral("last SQL") : QStringLiteral("SQL"),
                                                     sqlText(text(s, "sql"), mask, 400));
        lines << line;
    }
    return lines.join(u'\n');
}

QString formatLocks(const QCborMap &result, bool mask)
{
    QStringList lines;
    const QCborArray waits = result.value(QStringLiteral("waits")).toArray();
    // 못 읽은 것을 '0건'으로 말하지 않는다
    if (waits.isEmpty() && result.value(QStringLiteral("errors")).toMap().contains(QStringLiteral("waits")))
        lines << QStringLiteral("Lock waits are not known: they could not be read (see below).");
    else
        lines << QStringLiteral("%1 lock wait(s).").arg(waits.size());
    int shown = 0;
    for (const QCborValue &value : waits) {
        if (++shown > 50) {
            lines << QStringLiteral("... %1 more").arg(waits.size() - 50);
            break;
        }
        const QCborMap w = value.toMap();
        QStringList waiter{QStringLiteral("session %1").arg(text(w, "waiterId"))};
        add(waiter, QStringLiteral("user"), text(w, "waiterUser"));
        if (present(w, "waiterSeconds"))
            waiter << QStringLiteral("waiting %1").arg(durationText(number(w, "waiterSeconds") * 1000));
        add(waiter, QStringLiteral("on"), text(w, "waitEvent"));
        add(waiter, QStringLiteral("lock"), text(w, "lock"));
        add(waiter, QStringLiteral("object"), text(w, "object"));
        QStringList blocker{QStringLiteral("session %1").arg(text(w, "blockerId"))};
        add(blocker, QStringLiteral("user"), text(w, "blockerUser"));
        add(blocker, QString(), text(w, "blockerStatus"));
        if (present(w, "blockerSeconds"))
            blocker << QStringLiteral("for %1").arg(durationText(number(w, "blockerSeconds") * 1000));
        QString line = QStringLiteral("- WAITER %1\n  BLOCKER %2").arg(waiter.join(QStringLiteral(" | ")), blocker.join(QStringLiteral(" | ")));
        if (present(w, "waiterSql"))
            line += QStringLiteral("\n  waiter SQL: ") + sqlText(text(w, "waiterSql"), mask, 300);
        if (present(w, "blockerSql"))
            line += QStringLiteral("\n  blocker SQL: ") + sqlText(text(w, "blockerSql"), mask, 300);
        lines << line;
    }
    const QCborArray held = result.value(QStringLiteral("held")).toArray();
    if (!held.isEmpty()) {
        lines << QStringLiteral("Locks held on tables (%1):").arg(held.size());
        shown = 0;
        for (const QCborValue &value : held) {
            if (++shown > 50) {
                lines << QStringLiteral("... %1 more").arg(held.size() - 50);
                break;
            }
            const QCborMap h = value.toMap();
            QStringList parts{QStringLiteral("session %1").arg(text(h, "id"))};
            add(parts, QStringLiteral("user"), text(h, "user"));
            add(parts, QStringLiteral("object"), text(h, "object"));
            add(parts, QStringLiteral("mode"), text(h, "mode"));
            add(parts, QString(), text(h, "status"));
            if (present(h, "seconds"))
                parts << QStringLiteral("for %1").arg(durationText(number(h, "seconds") * 1000));
            add(parts, QString(), oneLine(text(h, "detail"), 200));
            lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        }
    }
    appendNotes(lines, result.value(QStringLiteral("errors")), QStringLiteral("Could not read"));
    return lines.join(u'\n');
}

QString formatTopSql(const QCborMap &result, DbType type, bool mask)
{
    QStringList lines;
    if (result.contains(QStringLiteral("available")) && !flag(result, "available")) {
        lines << QStringLiteral("SQL statistics are not available on this database.");
        add(lines, QString(), text(result, "setup"));
        if (present(result, "setupSql"))
            lines << QStringLiteral("To turn them on (the user must run this; give it with propose_sql):\n%1").arg(text(result, "setupSql"));
        appendNotes(lines, result.value(QStringLiteral("notes")));
        return lines.join(u'\n');
    }
    const QCborArray statements = result.value(QStringLiteral("statements")).toArray();
    lines << QStringLiteral("%1 statement(s) ordered by %2. The numbers are totals %3.")
                 .arg(statements.size())
                 .arg(text(result, "orderBy"), present(result, "since") ? QStringLiteral("(%1)").arg(text(result, "since"))
                                                                        : QStringLiteral("since the statistics were last reset"));
    appendNotes(lines, result.value(QStringLiteral("notes")));
    int rank = 0;
    for (const QCborValue &value : statements) {
        const QCborMap s = value.toMap();
        QStringList parts;
        // Oracle·Tibero는 sql_plan에 넘길 SQL_ID, 그 밖은 통계의 문장 id(PostgreSQL queryid, MySQL 다이제스트)
        if ((type == DbType::Oracle || type == DbType::Tibero) && present(s, "sqlId"))
            parts << QStringLiteral("sql_id %1%2").arg(text(s, "sqlId"), present(s, "child") ? QStringLiteral(" child %1").arg(text(s, "child")) : QString());
        else
            add(parts, QStringLiteral("id"), present(s, "id") ? text(s, "id") : text(s, "sqlId"));
        if (present(s, "share"))
            parts << QStringLiteral("%1% of total").arg(number(s, "share") * 100, 0, 'f', 1);
        if (present(s, "executions"))
            parts << QStringLiteral("execs %1").arg(countText(number(s, "executions")));
        if (present(s, "elapsedMs"))
            parts << QStringLiteral("total %1").arg(durationText(number(s, "elapsedMs")));
        if (present(s, "avgElapsedMs"))
            parts << QStringLiteral("avg %1").arg(durationText(number(s, "avgElapsedMs")));
        if (present(s, "maxElapsedMs"))
            parts << QStringLiteral("max %1").arg(durationText(number(s, "maxElapsedMs")));
        for (const auto &[key, label] : kTimes) {
            if (number(s, key) > 0)
                parts << QStringLiteral("%1 %2").arg(QLatin1String(label), durationText(number(s, key)));
        }
        for (const auto &[key, label] : kCounts) {
            if (number(s, key) > 0)
                parts << QStringLiteral("%1 %2").arg(QLatin1String(label), countText(number(s, key)));
        }
        if (number(s, "plans") > 1)
            parts << QStringLiteral("%1 plans").arg(text(s, "plans"));
        if (number(s, "versions") > 1)
            parts << QStringLiteral("%1 child cursors").arg(text(s, "versions"));
        add(parts, QStringLiteral("plan hash"), text(s, "planHash"));
        add(parts, QStringLiteral("schema"), text(s, "schema"));
        add(parts, QStringLiteral("user"), text(s, "user"));
        add(parts, QStringLiteral("db"), text(s, "database"));
        add(parts, QStringLiteral("module"), text(s, "module"));
        add(parts, QStringLiteral("last active"), text(s, "lastActive"));
        QString line = QStringLiteral("%1. %2").arg(++rank).arg(parts.join(QStringLiteral(" | ")));
        line += QStringLiteral("\n   SQL: ") + sqlText(text(s, "sql"), mask, 700);
        if (present(s, "sample") && text(s, "sample") != text(s, "sql"))
            line += QStringLiteral("\n   example: ") + sqlText(text(s, "sample"), mask, 500);
        lines << line;
    }
    return lines.join(u'\n');
}

QString formatPlan(const QJsonObject &input, const QCborMap &result, bool mask)
{
    QStringList lines;
    const QString sqlId = input.value(QStringLiteral("sql_id")).toString().trimmed();
    if (result.contains(QStringLiteral("found")) && !flag(result, "found"))
        return sqlId.isEmpty() ? QStringLiteral("No plan found for this statement.")
                               : QStringLiteral("No plan found for sql_id %1: it is no longer in the shared pool (look it up again with "
                                                "top_sql, or use explain_query on its text).")
                                     .arg(sqlId);
    const QCborArray plans = result.value(QStringLiteral("plans")).toArray();
    if (plans.size() > 1) {
        lines << QStringLiteral("%1 different plans are in use for this statement:").arg(plans.size());
        for (const QCborValue &value : plans) {
            const QCborMap p = value.toMap();
            QStringList parts{QStringLiteral("plan hash %1").arg(text(p, "planHash"))};
            add(parts, QStringLiteral("child"), text(p, "child"));
            if (present(p, "executions"))
                parts << QStringLiteral("execs %1").arg(countText(number(p, "executions")));
            if (present(p, "avgElapsedMs"))
                parts << QStringLiteral("avg %1").arg(durationText(number(p, "avgElapsedMs")));
            if (present(p, "elapsedMs"))
                parts << QStringLiteral("total %1").arg(durationText(number(p, "elapsedMs")));
            add(parts, QStringLiteral("last active"), text(p, "lastActive"));
            lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        }
        for (const QCborValue &value : plans) {
            const QCborMap p = value.toMap();
            if (present(p, "text"))
                lines << QString() << QStringLiteral("== plan hash %1 ==").arg(text(p, "planHash")) << text(p, "text").trimmed();
        }
    } else {
        QString plan = text(result, "text").trimmed();
        if (plan.isEmpty() && plans.size() == 1)
            plan = text(plans.first().toMap(), "text").trimmed();
        lines << (plan.isEmpty() ? QStringLiteral("(The database returned an empty plan.)") : plan);
    }
    appendNotes(lines, result.value(QStringLiteral("notes")));
    const QString out = compactPlan(lines.join(u'\n'));
    return mask ? maskPlanValues(out) : out;
}

QString formatStatsTables(const QJsonObject &input, const QCborMap &result, const QString &schema)
{
    const bool staleOnly = input.value(QStringLiteral("stale_only")).toBool();
    const QString filter = input.value(QStringLiteral("filter")).toString().trimmed();
    const QCborArray tables = result.value(QStringLiteral("tables")).toArray();
    QStringList lines;
    int stale = 0, matched = 0;
    QStringList rows;
    for (const QCborValue &value : tables) {
        const QCborMap t = value.toMap();
        if (flag(t, "stale"))
            ++stale;
        if (staleOnly && !flag(t, "stale"))
            continue;
        if (!filter.isEmpty() && !text(t, "name").contains(filter, Qt::CaseInsensitive))
            continue;
        if (++matched > 200)
            continue;
        QStringList parts{text(t, "name")};
        if (present(t, "rows"))
            parts << QStringLiteral("rows %1").arg(countText(number(t, "rows")));
        if (present(t, "liveRows"))
            parts << QStringLiteral("live %1").arg(countText(number(t, "liveRows")));
        if (number(t, "deadRows") > 0)
            parts << QStringLiteral("dead %1").arg(countText(number(t, "deadRows")));
        if (present(t, "bytes"))
            parts << bytesText(number(t, "bytes"));
        if (present(t, "blocks"))
            parts << QStringLiteral("blocks %1").arg(countText(number(t, "blocks")));
        if (present(t, "sampleSize"))
            parts << QStringLiteral("sample %1").arg(countText(number(t, "sampleSize")));
        parts << QStringLiteral("analyzed %1").arg(present(t, "lastAnalyzed") ? text(t, "lastAnalyzed") : QStringLiteral("never"));
        add(parts, QStringLiteral("last manual"), text(t, "lastManual"));
        add(parts, QStringLiteral("last auto"), text(t, "lastAuto"));
        if (number(t, "modifications") > 0)
            parts << QStringLiteral("changed rows %1").arg(countText(number(t, "modifications")));
        if (present(t, "changedPercent"))
            parts << QStringLiteral("changed %1%").arg(number(t, "changedPercent"), 0, 'f', 1);
        if (flag(t, "stale"))
            parts << QStringLiteral("STALE%1").arg(present(t, "staleReason") ? QStringLiteral(" (%1)").arg(text(t, "staleReason")) : QString());
        if (flag(t, "locked"))
            parts << QStringLiteral("stats locked");
        if (flag(t, "partitioned"))
            parts << QStringLiteral("partitioned%1%2").arg(present(t, "partitions") ? QStringLiteral(" (%1)").arg(text(t, "partitions")) : QString(),
                                                           number(t, "stalePartitions") > 0 ? QStringLiteral(", %1 stale").arg(text(t, "stalePartitions")) : QString());
        if (flag(t, "temporary"))
            parts << QStringLiteral("temporary");
        add(parts, QStringLiteral("engine"), text(t, "engine"));
        rows << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
    }
    lines << QStringLiteral("Statistics of %1 table(s) in %2, %3 stale%4.")
                 .arg(tables.size())
                 .arg(schema)
                 .arg(stale)
                 .arg(staleOnly || !filter.isEmpty() ? QStringLiteral("; %1 shown").arg(qMin(matched, 200)) : QString());
    add(lines, QStringLiteral("Dictionary:"), text(result, "dictionary"));
    appendNotes(lines, result.value(QStringLiteral("notes")));
    lines << rows;
    if (matched > 200)
        lines << QStringLiteral("... %1 more (use filter)").arg(matched - 200);
    return lines.join(u'\n');
}

QString formatStatsDetails(const QJsonObject &input, const QCborMap &result)
{
    QStringList lines;
    lines << QStringLiteral("Statistics of %1:").arg(input.value(QStringLiteral("table")).toString());
    appendNotes(lines, result.value(QStringLiteral("notes")));
    const QCborArray indexes = result.value(QStringLiteral("indexes")).toArray();
    lines << QStringLiteral("Indexes (%1):").arg(indexes.size());
    for (const QCborValue &value : indexes) {
        const QCborMap i = value.toMap();
        QStringList parts{text(i, "name")};
        if (flag(i, "primary"))
            parts << QStringLiteral("PRIMARY");
        else if (flag(i, "unique"))
            parts << QStringLiteral("UNIQUE");
        add(parts, QString(), text(i, "indexType"));
        for (const auto &[key, label] : kIndexStats) {
            if (present(i, key))
                parts << QStringLiteral("%1 %2").arg(QLatin1String(label), countText(number(i, key)));
        }
        add(parts, QStringLiteral("analyzed"), text(i, "lastAnalyzed"));
        if (flag(i, "stale"))
            parts << QStringLiteral("STALE");
        if (flag(i, "locked"))
            parts << QStringLiteral("stats locked");
        lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
    }
    const QCborArray columns = result.value(QStringLiteral("columns")).toArray();
    lines << QStringLiteral("Columns (%1):").arg(columns.size());
    for (const QCborValue &value : columns) {
        const QCborMap c = value.toMap();
        QStringList parts{text(c, "name")};
        add(parts, QString(), text(c, "dataType"));
        if (present(c, "distinct"))
            parts << QStringLiteral("distinct %1").arg(number(c, "distinct") < 0 ? QStringLiteral("%1 of rows").arg(-number(c, "distinct"))
                                                                                  : countText(number(c, "distinct")));
        if (present(c, "nulls"))
            parts << QStringLiteral("nulls %1").arg(countText(number(c, "nulls")));
        if (present(c, "nullFraction"))
            parts << QStringLiteral("null fraction %1").arg(number(c, "nullFraction"), 0, 'g', 3);
        if (present(c, "density"))
            parts << QStringLiteral("density %1").arg(number(c, "density"), 0, 'g', 3);
        add(parts, QStringLiteral("histogram"), text(c, "histogram"));
        if (present(c, "buckets"))
            parts << QStringLiteral("buckets %1").arg(text(c, "buckets"));
        if (present(c, "avgLength"))
            parts << QStringLiteral("avg length %1").arg(text(c, "avgLength"));
        if (present(c, "correlation"))
            parts << QStringLiteral("correlation %1").arg(number(c, "correlation"), 0, 'f', 3);
        add(parts, QStringLiteral("analyzed"), text(c, "lastAnalyzed"));
        lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
    }
    const QCborArray partitions = result.value(QStringLiteral("partitions")).toArray();
    if (!partitions.isEmpty()) {
        lines << QStringLiteral("Partitions (%1):").arg(partitions.size());
        int shown = 0;
        for (const QCborValue &value : partitions) {
            if (++shown > 50) {
                lines << QStringLiteral("... %1 more").arg(partitions.size() - 50);
                break;
            }
            const QCborMap p = value.toMap();
            QStringList parts{present(p, "partition") ? text(p, "partition") : text(p, "name")};
            if (present(p, "rows"))
                parts << QStringLiteral("rows %1").arg(countText(number(p, "rows")));
            add(parts, QStringLiteral("analyzed"), present(p, "lastAnalyzed") ? text(p, "lastAnalyzed") : QStringLiteral("never"));
            if (flag(p, "stale"))
                parts << QStringLiteral("STALE");
            lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        }
    }
    return lines.join(u'\n');
}

QString formatParameters(const QJsonObject &input, const QCborMap &result)
{
    const QString filter = input.value(QStringLiteral("filter")).toString().trimmed();
    const bool nonDefault = input.value(QStringLiteral("non_default_only")).toBool();
    const QCborArray parameters = result.value(QStringLiteral("parameters")).toArray();
    QStringList rows;
    int matched = 0;
    for (const QCborValue &value : parameters) {
        const QCborMap p = value.toMap();
        if (nonDefault && flag(p, "isDefault"))
            continue;
        if (!filter.isEmpty() && !text(p, "name").contains(filter, Qt::CaseInsensitive)
            && !text(p, "description").contains(filter, Qt::CaseInsensitive) && !text(p, "category").contains(filter, Qt::CaseInsensitive))
            continue;
        if (++matched > 250)
            continue;
        QString line = QStringLiteral("- %1 = %2").arg(text(p, "name"), oneLine(text(p, "value"), 300));
        QStringList extra;
        if (!flag(p, "isDefault") && present(p, "defaultValue"))
            extra << QStringLiteral("default %1").arg(oneLine(text(p, "defaultValue"), 120));
        else if (flag(p, "isDefault"))
            extra << QStringLiteral("default");
        add(extra, QStringLiteral("spfile"), text(p, "spfileValue") == text(p, "value") ? QString() : text(p, "spfileValue"));
        add(extra, QStringLiteral("unit"), text(p, "unit"));
        add(extra, QStringLiteral("change:"), text(p, "changeable"));
        if (present(p, "min") || present(p, "max"))
            extra << QStringLiteral("range %1..%2").arg(text(p, "min"), text(p, "max"));
        if (flag(p, "pendingRestart"))
            extra << QStringLiteral("CHANGED, NEEDS RESTART");
        add(extra, QStringLiteral("source"), text(p, "source"));
        if (!extra.isEmpty())
            line += QStringLiteral(" (%1)").arg(extra.join(QStringLiteral(", ")));
        if (present(p, "description"))
            line += QStringLiteral(" -- ") + oneLine(text(p, "description"), 160);
        rows << line;
    }
    QStringList lines;
    lines << QStringLiteral("%1 of %2 parameter(s)%3%4 (from %5).")
                 .arg(matched)
                 .arg(parameters.size())
                 .arg(nonDefault ? QStringLiteral(", not at their default") : QString(),
                      filter.isEmpty() ? QString() : QStringLiteral(", matching \"%1\"").arg(filter),
                      present(result, "source") ? text(result, "source") : QStringLiteral("the database"));
    appendNotes(lines, result.value(QStringLiteral("notes")));
    lines << rows;
    if (matched > 250)
        lines << QStringLiteral("... %1 more (use filter)").arg(matched - 250);
    return lines.join(u'\n');
}

QString formatSpace(const QCborMap &result)
{
    QStringList lines;
    const QCborArray tablespaces = result.value(QStringLiteral("tablespaces")).toArray();
    if (!tablespaces.isEmpty()) {
        lines << QStringLiteral("Tablespaces (%1):").arg(tablespaces.size());
        for (const QCborValue &value : tablespaces) {
            const QCborMap t = value.toMap();
            QStringList parts{text(t, "name")};
            add(parts, QString(), text(t, "type"));
            add(parts, QString(), text(t, "status"));
            const double allocated = number(t, "allocatedBytes"), used = number(t, "usedBytes"), max = number(t, "maxBytes");
            if (present(t, "usedBytes"))
                parts << QStringLiteral("used %1").arg(bytesText(used));
            const bool allocation = present(t, "freeBytes"); // PostgreSQL 테이블스페이스는 쓴 만큼만 (할당·남은 공간 없음)
            if (allocation && present(t, "allocatedBytes"))
                parts << QStringLiteral("allocated %1%2").arg(bytesText(allocated),
                                                              allocated > 0 ? QStringLiteral(" (%1% used)").arg(used * 100 / allocated, 0, 'f', 1) : QString());
            if (allocation)
                parts << QStringLiteral("free %1").arg(bytesText(number(t, "freeBytes")));
            if (max > 0)
                parts << QStringLiteral("max %1 (%2% of max used)").arg(bytesText(max)).arg(used * 100 / max, 0, 'f', 1);
            if (allocation && t.contains(QStringLiteral("autoextend")))
                parts << (flag(t, "autoextend") ? QStringLiteral("autoextend") : QStringLiteral("no autoextend"));
            add(parts, QStringLiteral("files"), text(t, "files"));
            add(parts, QStringLiteral("location"), text(t, "location"));
            lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        }
    }
    const QCborArray databases = result.value(QStringLiteral("databases")).toArray();
    if (!databases.isEmpty()) {
        lines << QStringLiteral("Databases (%1):").arg(databases.size());
        for (const QCborValue &value : databases) {
            const QCborMap d = value.toMap();
            QStringList parts{text(d, "name"), bytesText(number(d, "bytes"))};
            for (auto it = d.cbegin(); it != d.cend(); ++it) {
                const QString key = it.key().toString();
                if (key == u"name" || key == u"bytes" || !present(it.value()))
                    continue;
                if (it.value().isBool()) { // current: 참일 때만
                    if (it.value().toBool())
                        parts << key;
                } else if (key.endsWith(QLatin1String("Bytes"))) { // usedBytes → used 1.0 MB
                    parts << QStringLiteral("%1 %2").arg(key.chopped(5), bytesText(it.value().toDouble()));
                } else {
                    parts << QStringLiteral("%1 %2").arg(key, text(it.value()));
                }
            }
            lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        }
    }
    const QCborArray objects = result.value(QStringLiteral("objects")).toArray();
    if (!objects.isEmpty()) {
        lines << QStringLiteral("Largest objects (%1):").arg(objects.size());
        for (const QCborValue &value : objects) {
            const QCborMap o = value.toMap();
            QStringList parts{QStringLiteral("%1%2").arg(present(o, "schema") ? text(o, "schema") + u'.' : QString(), text(o, "name"))};
            add(parts, QString(), text(o, "type"));
            parts << bytesText(number(o, "bytes"));
            if (present(o, "dataBytes"))
                parts << QStringLiteral("data %1").arg(bytesText(number(o, "dataBytes")));
            if (present(o, "indexBytes"))
                parts << QStringLiteral("indexes %1").arg(bytesText(number(o, "indexBytes")));
            if (present(o, "rows"))
                parts << QStringLiteral("rows %1").arg(countText(number(o, "rows")));
            add(parts, QStringLiteral("tablespace"), text(o, "tablespace"));
            if (number(o, "parts") > 1)
                parts << QStringLiteral("%1 parts").arg(text(o, "parts"));
            lines << QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        }
    }
    if (lines.isEmpty())
        lines << QStringLiteral("No storage information returned.");
    appendNotes(lines, result.value(QStringLiteral("errors")), QStringLiteral("Could not read"));
    return lines.join(u'\n');
}

QString formatJobs(const QJsonObject &input, const QCborMap &result)
{
    const bool failedOnly = input.value(QStringLiteral("failed_only")).toBool();
    const QCborArray jobs = result.value(QStringLiteral("jobs")).toArray();
    QStringList rows;
    int failed = 0, matched = 0;
    for (const QCborValue &value : jobs) {
        const QCborMap j = value.toMap();
        const bool isFailed = text(j, "lastStatus").contains(QLatin1String("fail"), Qt::CaseInsensitive) || present(j, "lastError");
        if (isFailed)
            ++failed;
        if (failedOnly && !isFailed && number(j, "failures") <= 0)
            continue;
        if (++matched > 200)
            continue;
        QStringList parts{QStringLiteral("%1 %2%3").arg(text(j, "kind"), present(j, "owner") ? text(j, "owner") + u'.' : QString(),
                                                        present(j, "name") ? text(j, "name") : text(j, "id"))};
        if (j.contains(QStringLiteral("enabled")))
            parts << (flag(j, "enabled") ? QStringLiteral("enabled") : QStringLiteral("DISABLED"));
        add(parts, QStringLiteral("state"), text(j, "state"));
        add(parts, QStringLiteral("schedule"), oneLine(text(j, "schedule"), 120));
        add(parts, QStringLiteral("last start"), text(j, "lastStart"));
        add(parts, QStringLiteral("took"), text(j, "lastDuration"));
        add(parts, QStringLiteral("last status"), text(j, "lastStatus"));
        add(parts, QStringLiteral("next"), text(j, "nextRun"));
        if (present(j, "runs"))
            parts << QStringLiteral("runs %1").arg(text(j, "runs"));
        if (number(j, "failures") > 0)
            parts << QStringLiteral("failures %1").arg(text(j, "failures"));
        QString line = QStringLiteral("- ") + parts.join(QStringLiteral(" | "));
        if (present(j, "lastError"))
            line += QStringLiteral("\n  error: ") + oneLine(text(j, "lastError"), 400);
        if (present(j, "action"))
            line += QStringLiteral("\n  action: ") + oneLine(text(j, "action"), 200);
        rows << line;
    }
    QStringList lines;
    lines << QStringLiteral("%1 job(s), %2 failed last time%3.")
                 .arg(jobs.size())
                 .arg(failed)
                 .arg(failedOnly ? QStringLiteral("; showing failed ones") : QString());
    appendNotes(lines, result.value(QStringLiteral("notes")));
    lines << rows;
    if (matched > 200)
        lines << QStringLiteral("... %1 more").arg(matched - 200);
    return lines.join(u'\n');
}

} // namespace

QString maskLiterals(const QString &sql)
{
    QString out;
    out.reserve(sql.size());
    for (qsizetype i = 0; i < sql.size(); ++i) {
        const QChar c = sql.at(i);
        if (c != u'\'') {
            out += c;
            continue;
        }
        // '...' ('' 는 따옴표 하나)
        qsizetype j = i + 1;
        while (j < sql.size()) {
            if (sql.at(j) == u'\'') {
                if (j + 1 < sql.size() && sql.at(j + 1) == u'\'') {
                    j += 2;
                    continue;
                }
                break;
            }
            ++j;
        }
        out += QStringLiteral("'?'");
        i = j; // 닫는 따옴표 (없으면 끝)
    }
    return out;
}

QString storedName(const QString &name, DbType type)
{
    static const QRegularExpression plain(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$#]*$"));
    QString n = name.trimmed();
    if (n.size() >= 2 && n.startsWith(u'"') && n.endsWith(u'"'))
        return n.mid(1, n.size() - 2);
    if (!plain.match(n).hasMatch())
        return n;
    const bool mixed = n != n.toUpper() && n != n.toLower();
    if (mixed)
        return n; // 대소문자를 섞어 쓴 이름은 그대로 찾는다
    if (type == DbType::Oracle || type == DbType::Tibero)
        return n.toUpper();
    if (type == DbType::PostgreSQL)
        return n.toLower();
    return n;
}

QJsonArray definitions()
{
    const QJsonObject schema = property(QStringLiteral("string"), QStringLiteral("Schema name (database on MySQL/MariaDB). Omit for the current schema."));
    QJsonObject checks = property(QStringLiteral("array"), QStringLiteral("Run only these checks (omit for every check that applies to this DBMS)"));
    checks.insert(QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("enum"), QJsonArray::fromStringList(allChecks())}});
    return QJsonArray{
        tool(QStringLiteral("health_check"),
             QStringLiteral("Run DBaro's health check on a schema and the database: invalid objects, unusable indexes, failed jobs, "
                            "backups, archive space, replication lag, full tablespaces, sequences near their limit, transaction ID "
                            "wraparound, foreign keys without an index, tables without a primary key, stale statistics, disabled "
                            "constraints and triggers, risky settings, duplicate and unused indexes, dead rows. Returns what it found, "
                            "with the fix SQL for each item (not run: give fixes to the user with propose_sql). Call this when the "
                            "user asks what is wrong with a database or what to fix. It can take a minute on a big schema; pass "
                            "checks to run only some."),
             QJsonObject{{QStringLiteral("schema"), schema}, {QStringLiteral("checks"), checks}}),
        tool(QStringLiteral("list_sessions"),
             QStringLiteral("Sessions connected to the database now: user, state, how long, what they wait on, which session blocks "
                            "them, open transactions, program and client, and the SQL they run. Call this first when the user says "
                            "the database is slow or hanging, or asks who is connected or what is running."),
             QJsonObject{{QStringLiteral("active_only"),
                          property(QStringLiteral("boolean"), QStringLiteral("Only sessions running a statement, blocked or in an open "
                                                                              "transaction (default true). false lists idle sessions too."))},
                         {QStringLiteral("filter"), property(QStringLiteral("string"), QStringLiteral("Text the user, program, module, "
                                                                                                      "client, database or SQL must contain"))}}),
        tool(QStringLiteral("lock_waits"),
             QStringLiteral("Lock waits now: each waiting session paired with the session that blocks it (user, state, time, SQL), "
                            "and the locks held on tables. Call this when sessions hang, list_sessions shows blocked sessions, or "
                            "the user asks about locks."),
             {}),
        tool(QStringLiteral("top_sql"),
             QStringLiteral("The heaviest SQL statements by the totals the database has collected since its statistics were reset "
                            "(Oracle/Tibero shared pool, PostgreSQL pg_stat_statements, MySQL/MariaDB performance_schema): "
                            "executions, total/average/max time, CPU, waits, reads, rows and each statement's share of the total. "
                            "Call this to find what loads the database, then sql_plan for a statement's plan."),
             QJsonObject{{QStringLiteral("order_by"), enumProperty(topSqlOrders(), QStringLiteral("What to rank by (default elapsed: total time)"))},
                         {QStringLiteral("limit"), property(QStringLiteral("integer"), QStringLiteral("How many statements (default 15, at most 50)"))},
                         {QStringLiteral("contains"), property(QStringLiteral("string"), QStringLiteral("Only statements whose text contains this, e.g. a table name"))},
                         {QStringLiteral("sql_id"), property(QStringLiteral("string"), QStringLiteral("Oracle/Tibero: one statement, with each child cursor"))}}),
        tool(QStringLiteral("sql_plan"),
             QStringLiteral("The execution plan the database uses for a statement from top_sql or list_sessions. Oracle/Tibero: pass "
                            "sql_id, and you get the plans in the shared pool (with run time per plan and peeked binds). PostgreSQL: "
                            "pass the statement text from top_sql ($1 placeholders are fine). MySQL/MariaDB: pass the example "
                            "statement from top_sql, or the statement with typical values in place of each ?. It is EXPLAINed, not "
                            "run. For a query of your own, use explain_query."),
             QJsonObject{{QStringLiteral("sql_id"), property(QStringLiteral("string"), QStringLiteral("Oracle/Tibero SQL_ID"))},
                         {QStringLiteral("child"), property(QStringLiteral("integer"), QStringLiteral("Oracle/Tibero child cursor number (omit for all plans)"))},
                         {QStringLiteral("sql"), property(QStringLiteral("string"), QStringLiteral("PostgreSQL/MySQL/MariaDB: the statement text "
                                                                                                   "(MySQL/MariaDB: with values, not ?)"))},
                         {QStringLiteral("schema"), property(QStringLiteral("string"), QStringLiteral("MySQL/MariaDB: database to explain it in "
                                                                                                      "(the statement's schema from top_sql)"))}}),
        tool(QStringLiteral("table_stats"),
             QStringLiteral("Optimizer statistics. Without table: the tables of a schema with row counts, size, when they were last "
                            "analyzed and whether the statistics are stale (rows changed since). With table: that table's index "
                            "statistics (distinct keys, clustering factor, levels) and column statistics (distinct values, nulls, "
                            "histograms). Call this when a plan's row estimates look wrong or the user asks about statistics."),
             QJsonObject{{QStringLiteral("schema"), schema},
                         {QStringLiteral("table"), property(QStringLiteral("string"), QStringLiteral("Table name for index and column statistics"))},
                         {QStringLiteral("stale_only"), property(QStringLiteral("boolean"), QStringLiteral("Without table: only tables with stale or missing statistics"))},
                         {QStringLiteral("filter"), property(QStringLiteral("string"), QStringLiteral("Without table: text the table name must contain"))}}),
        tool(QStringLiteral("list_parameters"),
             QStringLiteral("Database parameters (Oracle/Tibero init parameters, PostgreSQL settings, MySQL/MariaDB system variables): "
                            "value, default, unit, how it can be changed (session, immediate, reload, restart ...) and description. "
                            "Call this to check settings before you suggest changing one. There are hundreds: pass filter or "
                            "non_default_only."),
             QJsonObject{{QStringLiteral("filter"), property(QStringLiteral("string"), QStringLiteral("Text the name, description or category must contain"))},
                         {QStringLiteral("non_default_only"), property(QStringLiteral("boolean"), QStringLiteral("Only parameters changed from their default"))}}),
        tool(QStringLiteral("space_usage"),
             QStringLiteral("Storage: tablespaces (allocated, used, free, max size, autoextend), database or schema sizes, and the 50 "
                            "largest tables and indexes. Call this when the user asks about disk space or a tablespace filling up."),
             {}),
        tool(QStringLiteral("list_jobs"),
             QStringLiteral("Scheduled jobs (Oracle scheduler and DBMS_JOB, PostgreSQL pg_cron and pgAgent, MySQL/MariaDB events): "
                            "schedule, last run, how long it took, status, error and next run. Call this when the user asks about "
                            "batch jobs or why one failed."),
             QJsonObject{{QStringLiteral("failed_only"), property(QStringLiteral("boolean"), QStringLiteral("Only jobs whose last run failed or that have failures"))}}),
    };
}

bool handles(const QString &name)
{
    static const QSet<QString> names{QStringLiteral("health_check"), QStringLiteral("list_sessions"), QStringLiteral("lock_waits"),
                                     QStringLiteral("top_sql"),      QStringLiteral("sql_plan"),      QStringLiteral("table_stats"),
                                     QStringLiteral("list_parameters"), QStringLiteral("space_usage"), QStringLiteral("list_jobs")};
    return names.contains(name);
}

QString request(const QString &name, const QJsonObject &input, DbType type, const QString &currentSchema, Request *out)
{
    QString schema = input.value(QStringLiteral("schema")).toString().trimmed();
    schema = schema.isEmpty() ? currentSchema : storedName(schema, type);
    out->params = QCborMap();
    if (name == u"health_check") {
        if (schema.isEmpty())
            return QStringLiteral("Which schema? Pass schema (see list_schemas).");
        QStringList checks;
        for (const QJsonValue &value : input.value(QStringLiteral("checks")).toArray()) {
            const QString id = value.toString().trimmed();
            if (!allChecks().contains(id))
                return QStringLiteral("Unknown check \"%1\". Checks: %2").arg(id, allChecks().join(QStringLiteral(", ")));
            checks << id;
        }
        if (checks.isEmpty())
            checks = HealthCheckTab::checksFor(type);
        out->method = QStringLiteral("healthCheck");
        out->params.insert(QStringLiteral("schema"), schema);
        QCborArray list;
        for (const QString &id : std::as_const(checks))
            list.append(id);
        out->params.insert(QStringLiteral("checks"), list);
    } else if (name == u"list_sessions") {
        out->method = QStringLiteral("monitorSessions");
    } else if (name == u"lock_waits") {
        out->method = QStringLiteral("monitorLocks");
    } else if (name == u"top_sql") {
        out->method = QStringLiteral("monitorTopSql");
        const QString order = input.value(QStringLiteral("order_by")).toString().trimmed();
        if (!order.isEmpty() && !topSqlOrders().contains(order))
            return QStringLiteral("order_by must be one of: %1").arg(topSqlOrders().join(QStringLiteral(", ")));
        out->params.insert(QStringLiteral("orderBy"), order.isEmpty() ? QStringLiteral("elapsed") : order);
        out->params.insert(QStringLiteral("limit"), qBound(1, input.value(QStringLiteral("limit")).toInt(15), 50));
        out->params.insert(QStringLiteral("excludeSystem"), true);
        if (const QString text = input.value(QStringLiteral("contains")).toString().trimmed(); !text.isEmpty())
            out->params.insert(QStringLiteral("contains"), text);
        if (const QString sqlId = input.value(QStringLiteral("sql_id")).toString().trimmed(); !sqlId.isEmpty()) {
            if (type != DbType::Oracle && type != DbType::Tibero)
                return QStringLiteral("sql_id is for Oracle/Tibero; use contains to find a statement here.");
            out->params.insert(QStringLiteral("sqlId"), sqlId);
        }
    } else if (name == u"sql_plan") {
        out->method = QStringLiteral("monitorSqlPlan");
        if (type == DbType::Oracle || type == DbType::Tibero) {
            const QString sqlId = input.value(QStringLiteral("sql_id")).toString().trimmed();
            if (sqlId.isEmpty())
                return QStringLiteral("Pass sql_id (from top_sql or list_sessions). For a query of your own, use explain_query.");
            out->params.insert(QStringLiteral("sqlId"), sqlId);
            if (input.contains(QStringLiteral("child")))
                out->params.insert(QStringLiteral("child"), input.value(QStringLiteral("child")).toInt());
        } else {
            QString sql = input.value(QStringLiteral("sql")).toString().trimmed();
            while (sql.endsWith(u';'))
                sql.chop(1);
            if (sql.isEmpty())
                return QStringLiteral("Pass sql: the statement text from top_sql.");
            if (const QString problem = AiDbTools::explainProblem(sql, sqlDialectFor(type)); !problem.isEmpty())
                return problem;
            if ((type == DbType::MySQL || type == DbType::MariaDB) && hasPlaceholder(sql))
                return QStringLiteral("MySQL/MariaDB cannot EXPLAIN a statement with ? placeholders. Pass the example statement from "
                                      "top_sql, or put typical values in place of each ? (check the column types with describe_table).");
            out->params.insert(QStringLiteral("sql"), sql);
            if ((type == DbType::MySQL || type == DbType::MariaDB) && !schema.isEmpty())
                out->params.insert(QStringLiteral("schema"), schema);
        }
    } else if (name == u"table_stats") {
        if (schema.isEmpty())
            return QStringLiteral("Which schema? Pass schema (see list_schemas).");
        out->params.insert(QStringLiteral("schema"), schema);
        const QString table = input.value(QStringLiteral("table")).toString().trimmed();
        if (table.isEmpty()) {
            out->method = QStringLiteral("statsTables");
        } else {
            out->method = QStringLiteral("statsDetails");
            out->params.insert(QStringLiteral("table"), storedName(table, type));
        }
    } else if (name == u"list_parameters") {
        out->method = QStringLiteral("parameters");
    } else if (name == u"space_usage") {
        out->method = QStringLiteral("monitorSpace");
    } else if (name == u"list_jobs") {
        out->method = QStringLiteral("jobs");
        out->params.insert(QStringLiteral("includeSystem"), false);
    } else {
        return QStringLiteral("Unknown tool: %1").arg(name);
    }
    return {};
}

QString format(const QString &name, const QJsonObject &input, const QCborMap &result, DbType type, bool maskValues)
{
    QString text;
    if (name == u"health_check") {
        text = QStringLiteral("Health check of %1:\n").arg(input.value(QStringLiteral("schema")).toString().trimmed().isEmpty()
                                                              ? QStringLiteral("the current schema")
                                                              : input.value(QStringLiteral("schema")).toString().trimmed())
               + formatHealthCheck(result.value(QStringLiteral("checks")).toArray(), 25, kMaxChars - 200);
    } else if (name == u"list_sessions") {
        text = formatSessions(input, result, maskValues);
    } else if (name == u"lock_waits") {
        text = formatLocks(result, maskValues);
    } else if (name == u"top_sql") {
        text = formatTopSql(result, type, maskValues);
    } else if (name == u"sql_plan") {
        text = formatPlan(input, result, maskValues);
    } else if (name == u"table_stats") {
        text = input.value(QStringLiteral("table")).toString().trimmed().isEmpty()
                   ? formatStatsTables(input, result, input.value(QStringLiteral("schema")).toString().trimmed().isEmpty()
                                                          ? QStringLiteral("the current schema")
                                                          : input.value(QStringLiteral("schema")).toString().trimmed())
                   : formatStatsDetails(input, result);
    } else if (name == u"list_parameters") {
        text = formatParameters(input, result);
    } else if (name == u"space_usage") {
        text = formatSpace(result);
    } else if (name == u"list_jobs") {
        text = formatJobs(input, result);
    }
    return limited(text);
}

QString errorText(DbType type, const QString &message)
{
    static const QRegularExpression denied(QStringLiteral("denied|permission|privilege|ORA-00942|ORA-01031|TBR-17004"),
                                           QRegularExpression::CaseInsensitiveOption);
    if (!denied.match(message).hasMatch())
        return message;
    QString need;
    switch (type) {
    case DbType::Oracle:
    case DbType::Tibero:
        need = QStringLiteral("SELECT_CATALOG_ROLE or SELECT ANY DICTIONARY (to read the V$ and DBA_ views)");
        break;
    case DbType::PostgreSQL:
        need = QStringLiteral("the pg_monitor role (pg_read_all_stats, pg_read_all_settings)");
        break;
    default:
        need = QStringLiteral("SELECT on performance_schema.* (SQL statistics, lock waits) and the PROCESS privilege (other "
                              "users' sessions, InnoDB statistics, tablespaces)");
        break;
    }
    return QStringLiteral("%1\nThe connection's user cannot read this. It needs %2. Tell the user; a DBA can grant it "
                          "(give the GRANT with propose_sql if they ask).")
        .arg(message, need);
}

QString formatHealthCheck(const QCborArray &checks, int maxItems, int maxChars)
{
    QStringList summary;
    QStringList body;
    int found = 0;
    for (const QCborValue &value : checks) {
        const QCborMap check = value.toMap();
        const QString id = text(check, "id");
        const QString title = HealthCheckTab::checkTitle(id);
        const QString label = title.isEmpty() || title == id ? id : QStringLiteral("%1 (%2)").arg(id, title);
        if (check.contains(QStringLiteral("applicable")) && !flag(check, "applicable")) {
            const QStringList why = notes(check.value(QStringLiteral("notes")));
            summary << QStringLiteral("- %1: not applicable%2").arg(label, why.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(why.join(QStringLiteral("; "))));
            continue;
        }
        if (present(check, "error")) {
            summary << QStringLiteral("- %1: FAILED: %2").arg(label, oneLine(text(check, "error"), 300));
            continue;
        }
        const QCborArray items = check.value(QStringLiteral("items")).toArray();
        QMap<QString, int> bySeverity;
        for (const QCborValue &item : items)
            ++bySeverity[text(item.toMap(), "severity")];
        QStringList counts;
        for (const char *severity : {"error", "warning", "info"})
            if (bySeverity.value(QLatin1String(severity)) > 0)
                counts << QStringLiteral("%1 %2").arg(bySeverity.value(QLatin1String(severity))).arg(QLatin1String(severity));
        summary << QStringLiteral("- %1: %2").arg(label, items.isEmpty() ? QStringLiteral("nothing found")
                                                                      : QStringLiteral("%1 found (%2)%3").arg(items.size()).arg(counts.join(QStringLiteral(", ")),
                                                                                                                                 flag(check, "truncated") ? QStringLiteral(", list cut off") : QString()));
        found += int(items.size());
        if (items.isEmpty())
            continue;
        body << QString() << QStringLiteral("== %1 ==").arg(label);
        for (const QString &n : notes(check.value(QStringLiteral("notes"))))
            body << QStringLiteral("Note: %1").arg(n);
        int shown = 0;
        for (const QCborValue &itemValue : items) {
            if (++shown > maxItems) {
                body << QStringLiteral("... %1 more").arg(items.size() - maxItems);
                break;
            }
            const QCborMap item = itemValue.toMap();
            QString object = text(item, "object");
            if (present(item, "schema") && !object.isEmpty())
                object = text(item, "schema") + u'.' + object;
            QStringList parts;
            parts << QStringLiteral("[%1]").arg(text(item, "severity"));
            add(parts, QString(), object);
            add(parts, QString(), text(item, "name") == text(item, "object") ? QString() : text(item, "name"));
            add(parts, QString(), text(item, "type"));
            QString line = QStringLiteral("- %1: %2").arg(parts.join(u' '), oneLine(HealthCheckTab::detailText(id, item), 400));
            if (present(item, "parameter"))
                line += QStringLiteral(" (parameter %1)").arg(text(item, "parameter"));
            if (present(item, "fix"))
                line += QStringLiteral("\n  fix: ") + oneLine(text(item, "fix"), 400);
            body << line;
        }
    }
    QString out = QStringLiteral("%1 finding(s) in %2 check(s):\n").arg(found).arg(checks.size()) + summary.join(u'\n');
    if (!body.isEmpty())
        out += u'\n' + body.join(u'\n');
    if (out.size() > maxChars)
        out = out.left(maxChars) + QStringLiteral("\n... (cut off)");
    return out;
}

} // namespace AiDiagnostics
