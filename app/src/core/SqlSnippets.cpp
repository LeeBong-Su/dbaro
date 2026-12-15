#include "SqlSnippets.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <optional>

namespace {

struct Builtin
{
    const char *trigger;
    const char *description;
    const char *dialect;
    const char *body;
};

// 설명은 화면 언어로 옮긴다 (QT_TRANSLATE_NOOP). 진단 쿼리 본문은 Oracle 23·PostgreSQL 17·MySQL 8.4·MariaDB 11.4에서 실행해 확인했다.
const Builtin kBuiltins[] = {
    {"sel", QT_TRANSLATE_NOOP("SqlSnippets", "SELECT ... FROM"), "", "SELECT ${2:*}\nFROM ${1:table}$0"},
    {"selw", QT_TRANSLATE_NOOP("SqlSnippets", "SELECT ... WHERE"), "", "SELECT ${3:*}\nFROM ${1:table}\nWHERE ${2:condition}$0"},
    {"cnt", QT_TRANSLATE_NOOP("SqlSnippets", "Count the rows of a table"), "", "SELECT COUNT(*)\nFROM ${1:table}$0"},
    {"grp", QT_TRANSLATE_NOOP("SqlSnippets", "Count rows by value"), "",
     "SELECT ${2:column}, COUNT(*)\nFROM ${1:table}\nGROUP BY ${2:column}\nORDER BY 2 DESC$0"},
    {"dup", QT_TRANSLATE_NOOP("SqlSnippets", "Find duplicate values"), "",
     "SELECT ${2:column}, COUNT(*)\nFROM ${1:table}\nGROUP BY ${2:column}\nHAVING COUNT(*) > 1$0"},
    {"ins", QT_TRANSLATE_NOOP("SqlSnippets", "INSERT INTO ... VALUES"), "", "INSERT INTO ${1:table} (${2:columns})\nVALUES (${3:values})$0"},
    {"upd", QT_TRANSLATE_NOOP("SqlSnippets", "UPDATE ... SET ... WHERE"), "",
     "UPDATE ${1:table}\nSET ${2:column} = ${3:value}\nWHERE ${4:condition}$0"},
    {"del", QT_TRANSLATE_NOOP("SqlSnippets", "DELETE FROM ... WHERE"), "", "DELETE FROM ${1:table}\nWHERE ${2:condition}$0"},
    {"lim", QT_TRANSLATE_NOOP("SqlSnippets", "Only the first rows"), "", "LIMIT ${1:100}$0"},
    {"lim", QT_TRANSLATE_NOOP("SqlSnippets", "Only the first rows"), "oracle", "FETCH FIRST ${1:100} ROWS ONLY$0"},

    {"sess", QT_TRANSLATE_NOOP("SqlSnippets", "Active sessions"), "oracle",
     "SELECT s.sid, s.serial#, s.username, s.status, s.sql_id, s.event,\n"
     "       s.seconds_in_wait, s.machine, s.program\n"
     "FROM v$session s\n"
     "WHERE s.type = 'USER'\n"
     "  AND s.status = 'ACTIVE'\n"
     "ORDER BY s.seconds_in_wait DESC"},
    {"lock", QT_TRANSLATE_NOOP("SqlSnippets", "Sessions waiting for a lock and who blocks them"), "oracle",
     "SELECT s.sid, s.serial#, s.username, s.blocking_session, s.event,\n"
     "       s.seconds_in_wait, s.sql_id\n"
     "FROM v$session s\n"
     "WHERE s.blocking_session IS NOT NULL\n"
     "ORDER BY s.seconds_in_wait DESC"},
    {"size", QT_TRANSLATE_NOOP("SqlSnippets", "Largest tables and indexes of the schema"), "oracle",
     "SELECT segment_name, segment_type, ROUND(SUM(bytes) / 1024 / 1024, 1) AS mb\n"
     "FROM user_segments\n"
     "GROUP BY segment_name, segment_type\n"
     "ORDER BY mb DESC"},
    {"ts", QT_TRANSLATE_NOOP("SqlSnippets", "Tablespace size and free space"), "oracle",
     "SELECT d.tablespace_name,\n"
     "       ROUND(SUM(d.bytes) / 1024 / 1024) AS total_mb,\n"
     "       ROUND(NVL(MAX(f.free_bytes), 0) / 1024 / 1024) AS free_mb\n"
     "FROM dba_data_files d\n"
     "LEFT JOIN (SELECT tablespace_name, SUM(bytes) AS free_bytes\n"
     "           FROM dba_free_space\n"
     "           GROUP BY tablespace_name) f ON f.tablespace_name = d.tablespace_name\n"
     "GROUP BY d.tablespace_name\n"
     "ORDER BY d.tablespace_name"},
    {"plan", QT_TRANSLATE_NOOP("SqlSnippets", "Plan and statistics of a statement by SQL_ID"), "oracle",
     "SELECT *\nFROM TABLE(DBMS_XPLAN.DISPLAY_CURSOR('${1:sql_id}', NULL, 'ALLSTATS LAST'))$0"},

    {"sess", QT_TRANSLATE_NOOP("SqlSnippets", "Active sessions"), "postgresql",
     "SELECT pid, usename, datname, state, wait_event_type, wait_event,\n"
     "       now() - query_start AS running, left(query, 200) AS query\n"
     "FROM pg_stat_activity\n"
     "WHERE state <> 'idle'\n"
     "  AND pid <> pg_backend_pid()\n"
     "ORDER BY query_start"},
    {"lock", QT_TRANSLATE_NOOP("SqlSnippets", "Sessions waiting for a lock and who blocks them"), "postgresql",
     "SELECT pid, pg_blocking_pids(pid) AS blocked_by, usename, wait_event_type, wait_event,\n"
     "       now() - query_start AS waiting, left(query, 200) AS query\n"
     "FROM pg_stat_activity\n"
     "WHERE cardinality(pg_blocking_pids(pid)) > 0"},
    {"size", QT_TRANSLATE_NOOP("SqlSnippets", "Largest tables of the schema"), "postgresql",
     "SELECT c.relname, c.relkind, pg_size_pretty(pg_total_relation_size(c.oid)) AS total\n"
     "FROM pg_class c\n"
     "JOIN pg_namespace n ON n.oid = c.relnamespace\n"
     "WHERE n.nspname = current_schema()\n"
     "  AND c.relkind IN ('r', 'm', 'p')\n"
     "ORDER BY pg_total_relation_size(c.oid) DESC"},

    {"sess", QT_TRANSLATE_NOOP("SqlSnippets", "Active sessions"), "mysql",
     "SELECT id, user, host, db, command, time, state, LEFT(info, 200) AS info\n"
     "FROM information_schema.processlist\n"
     "WHERE command <> 'Sleep'\n"
     "ORDER BY time DESC"},
    {"size", QT_TRANSLATE_NOOP("SqlSnippets", "Largest tables of the database"), "mysql",
     "SELECT table_name, table_rows, ROUND((data_length + index_length) / 1024 / 1024, 1) AS mb\n"
     "FROM information_schema.tables\n"
     "WHERE table_schema = DATABASE()\n"
     "ORDER BY data_length + index_length DESC"},
};

bool sameDialect(const SqlSnippet &a, const SqlSnippet &b)
{
    return a.dialect == b.dialect && a.trigger.compare(b.trigger, Qt::CaseInsensitive) == 0;
}

// 본문을 조각으로: 글자 또는 자리 표시
struct Piece
{
    QString text;
    int number = -1; // 자리 표시면 번호
    bool hasDefault = false;
};

QList<Piece> parse(const QString &body)
{
    QList<Piece> pieces;
    QString text;
    auto flush = [&] {
        if (!text.isEmpty()) {
            pieces.append({text, -1, false});
            text.clear();
        }
    };
    const qsizetype n = body.size();
    for (qsizetype i = 0; i < n; ++i) {
        const QChar c = body.at(i);
        if (c == u'\\' && i + 1 < n && body.at(i + 1) == u'$') {
            text += u'$';
            ++i;
            continue;
        }
        if (c != u'$' || i + 1 >= n) {
            text += c;
            continue;
        }
        const QChar next = body.at(i + 1);
        if (next.isDigit()) { // $1
            qsizetype j = i + 1;
            while (j < n && body.at(j).isDigit())
                ++j;
            flush();
            pieces.append({QString(), body.mid(i + 1, j - i - 1).toInt(), false});
            i = j - 1;
            continue;
        }
        if (next == u'{' && i + 2 < n && body.at(i + 2).isDigit()) { // ${1} 또는 ${1:기본}
            qsizetype j = i + 2;
            while (j < n && body.at(j).isDigit())
                ++j;
            const int number = body.mid(i + 2, j - i - 2).toInt();
            QString value;
            bool closed = false;
            bool hasDefault = false;
            if (j < n && body.at(j) == u'}') {
                closed = true;
            } else if (j < n && body.at(j) == u':') {
                hasDefault = true;
                for (++j; j < n; ++j) {
                    if (body.at(j) == u'\\' && j + 1 < n && (body.at(j + 1) == u'}' || body.at(j + 1) == u'$')) {
                        value += body.at(++j);
                    } else if (body.at(j) == u'}') {
                        closed = true;
                        break;
                    } else {
                        value += body.at(j);
                    }
                }
            }
            if (closed) {
                flush();
                pieces.append({value, number, hasDefault});
                i = j;
                continue;
            }
        }
        text += c; // 자리 표시가 아닌 $: 그대로
    }
    flush();
    return pieces;
}

std::optional<QList<SqlSnippet>> read(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    QList<SqlSnippet> snippets;
    for (const QJsonValue &value : document.object().value(QStringLiteral("snippets")).toArray()) {
        const QJsonObject object = value.toObject();
        SqlSnippet snippet;
        snippet.trigger = object.value(QStringLiteral("trigger")).toString();
        snippet.description = object.value(QStringLiteral("description")).toString();
        snippet.body = object.value(QStringLiteral("body")).toString();
        snippet.dialect = object.value(QStringLiteral("dialect")).toString();
        if (!snippet.trigger.isEmpty() && !snippet.body.isEmpty())
            snippets.append(snippet);
    }
    return snippets;
}

QString g_libraryPath;
std::optional<QList<SqlSnippet>> g_library;

} // namespace

bool SqlSnippet::appliesTo(SqlDialect dialect) const
{
    return this->dialect.isEmpty() || dialect == SqlDialect::Generic || this->dialect == SqlSnippets::dialectKey(dialect);
}

namespace SqlSnippets {

Expansion expand(const QString &body, const QString &indent)
{
    QString normalized = body;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QList<Piece> pieces = parse(normalized);

    // 같은 번호는 모두 첫 기본 글자(없으면 처음으로 적은 기본 글자)를 쓴다
    QHash<int, QString> defaults;
    for (const Piece &piece : pieces) {
        if (piece.number >= 0 && piece.hasDefault && !defaults.contains(piece.number))
            defaults.insert(piece.number, piece.text);
    }
    auto withIndent = [&indent](const QString &text) {
        if (indent.isEmpty())
            return text;
        QString out = text;
        out.replace(u'\n', u'\n' + indent);
        return out;
    };

    Expansion expansion;
    for (const Piece &piece : pieces) {
        if (piece.number < 0) {
            expansion.text += withIndent(piece.text);
            continue;
        }
        const QString value = piece.number == 0 ? QString() : withIndent(defaults.value(piece.number));
        expansion.fields.append({piece.number, int(expansion.text.size()), int(value.size())});
        expansion.text += value;
    }
    return expansion;
}

bool isValidTrigger(const QString &trigger)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    return pattern.match(trigger).hasMatch();
}

QString dialectKey(SqlDialect dialect)
{
    switch (dialect) {
    case SqlDialect::Oracle:
        return QStringLiteral("oracle");
    case SqlDialect::PostgreSql:
        return QStringLiteral("postgresql");
    case SqlDialect::MySql:
        return QStringLiteral("mysql");
    case SqlDialect::Generic:
        break;
    }
    return {};
}

QList<SqlSnippet> available(const QList<SqlSnippet> &snippets, SqlDialect dialect)
{
    QList<SqlSnippet> result;
    QHash<QString, qsizetype> byTrigger;
    for (const SqlSnippet &snippet : snippets) {
        if (!snippet.appliesTo(dialect))
            continue;
        const QString key = snippet.trigger.toLower();
        const auto it = byTrigger.constFind(key);
        if (it == byTrigger.cend()) {
            byTrigger.insert(key, result.size());
            result.append(snippet);
        } else if (result.at(it.value()).dialect.isEmpty() && !snippet.dialect.isEmpty()) {
            result[it.value()] = snippet; // 그 DB용이 모든 DB용보다 먼저
        }
    }
    std::stable_sort(result.begin(), result.end(), [](const SqlSnippet &a, const SqlSnippet &b) {
        return a.trigger.compare(b.trigger, Qt::CaseInsensitive) < 0;
    });
    return result;
}

const SqlSnippet *find(const QList<SqlSnippet> &snippets, const QString &trigger, SqlDialect dialect)
{
    const SqlSnippet *found = nullptr;
    for (const SqlSnippet &snippet : snippets) {
        if (!snippet.appliesTo(dialect) || snippet.trigger.compare(trigger, Qt::CaseInsensitive) != 0)
            continue;
        if (!found || (found->dialect.isEmpty() && !snippet.dialect.isEmpty()))
            found = &snippet;
    }
    return found;
}

QString problem(const QList<SqlSnippet> &snippets)
{
    for (qsizetype i = 0; i < snippets.size(); ++i) {
        const SqlSnippet &snippet = snippets.at(i);
        if (snippet.trigger.isEmpty())
            return QCoreApplication::translate("SqlSnippets", "Give every snippet an abbreviation.");
        if (!isValidTrigger(snippet.trigger))
            return QCoreApplication::translate("SqlSnippets", "Abbreviation \"%1\": use letters, digits and _ only, not starting with a digit.")
                .arg(snippet.trigger);
        if (snippet.body.trimmed().isEmpty())
            return QCoreApplication::translate("SqlSnippets", "Snippet \"%1\" has no SQL.").arg(snippet.trigger);
        for (qsizetype j = 0; j < i; ++j) {
            if (sameDialect(snippets.at(j), snippet))
                return QCoreApplication::translate("SqlSnippets", "Abbreviation \"%1\" is used twice for the same database.").arg(snippet.trigger);
        }
    }
    return {};
}

QList<SqlSnippet> defaults()
{
    QList<SqlSnippet> snippets;
    for (const Builtin &builtin : kBuiltins) {
        snippets.append({QString::fromLatin1(builtin.trigger), QCoreApplication::translate("SqlSnippets", builtin.description),
                         QString::fromUtf8(builtin.body), QString::fromLatin1(builtin.dialect)});
    }
    return snippets;
}

QList<SqlSnippet> restoreDefaults(const QList<SqlSnippet> &snippets)
{
    QList<SqlSnippet> result = snippets;
    for (const SqlSnippet &builtin : defaults()) {
        const auto it = std::find_if(result.begin(), result.end(), [&](const SqlSnippet &s) { return sameDialect(s, builtin); });
        if (it == result.end())
            result.append(builtin);
        else
            *it = builtin;
    }
    return result;
}

QList<SqlSnippet> load(const QString &path)
{
    if (std::optional<QList<SqlSnippet>> snippets = read(path))
        return *snippets;
    return defaults();
}

bool save(const QString &path, const QList<SqlSnippet> &snippets, QString *error)
{
    QJsonArray list;
    for (const SqlSnippet &snippet : snippets) {
        QJsonObject object;
        object.insert(QStringLiteral("trigger"), snippet.trigger);
        object.insert(QStringLiteral("description"), snippet.description);
        object.insert(QStringLiteral("dialect"), snippet.dialect);
        object.insert(QStringLiteral("body"), snippet.body);
        list.append(object);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("snippets"), list);

    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path); // 쓰는 중에 꺼져도 예전 파일이 남는다
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

QString defaultPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/snippets.json");
}

void setLibraryPath(const QString &path)
{
    g_libraryPath = path;
    g_library.reset();
}

const QList<SqlSnippet> &library()
{
    if (!g_library)
        g_library = load(g_libraryPath.isEmpty() ? defaultPath() : g_libraryPath);
    return *g_library;
}

bool setLibrary(const QList<SqlSnippet> &snippets, QString *error)
{
    if (!save(g_libraryPath.isEmpty() ? defaultPath() : g_libraryPath, snippets, error))
        return false;
    g_library = snippets;
    return true;
}

} // namespace SqlSnippets
