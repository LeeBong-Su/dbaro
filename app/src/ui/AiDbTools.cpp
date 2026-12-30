#include "AiDbTools.h"

#include "AiDiagnostics.h"
#include "MetadataService.h"
#include "QuerySession.h"
#include "ai/AiSettings.h"
#include "core/SensitiveData.h"
#include "core/SqlSafety.h"
#include "core/SqlSplitter.h"

#include <QAbstractButton>
#include <QCborArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QRegularExpression>
#include <QWidget>

#include <memory>

namespace {

constexpr int kMaxResultChars = 40000;
constexpr int kMaxCellChars = 300;

QJsonObject tool(const QString &name, const QString &description, const QJsonObject &properties, const QStringList &required)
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

QJsonObject stringProperty(const QString &description)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("description"), description}};
}

QString limited(QString text)
{
    if (text.size() > kMaxResultChars)
        text = text.left(kMaxResultChars) + QStringLiteral("\n... (cut off at %1 characters)").arg(kMaxResultChars);
    return text;
}

QStringList strings(const QCborValue &value)
{
    QStringList list;
    for (const QCborValue &item : value.toArray())
        list << item.toString();
    return list;
}

// 대소문자가 섞였거나 특수 문자가 있는 이름은 그대로(따옴표로 감싼 것처럼) 찾는다
bool needsExactCase(const QString &name)
{
    static const QRegularExpression plain(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$#]*$"));
    return !plain.match(name).hasMatch() || (name != name.toUpper() && name != name.toLower());
}

// 스키마를 따로 주지 않고 이름에 붙여 준 경우 (hr.emp): 따옴표 없는 보통 이름 둘이면 나눈다
void splitQualified(QString *schema, QString *name)
{
    static const QRegularExpression qualified(QStringLiteral("^([A-Za-z_][A-Za-z0-9_$#]*)\\.([A-Za-z_][A-Za-z0-9_$#]*)$"));
    if (!schema->isEmpty())
        return;
    const QRegularExpressionMatch match = qualified.match(*name);
    if (match.hasMatch()) {
        *schema = match.captured(1);
        *name = match.captured(2);
    }
}

} // namespace

AiDbTools::AiDbTools(const Context &context, QObject *parent)
    : QObject(parent)
    , m_context(context)
{
    m_session = new QuerySession(context.engine, this);
}

AiDbTools::~AiDbTools() = default;

QString AiDbTools::cellText(const QCborValue &value, int column, ResultMasker *masker)
{
    if (value.isNull() || value.isUndefined())
        return QStringLiteral("NULL");
    if (value.isByteArray())
        return QStringLiteral("<binary %1 bytes>").arg(value.toByteArray().size());
    QString text;
    if (value.isString())
        text = value.toString();
    else if (value.isInteger())
        text = QString::number(value.toInteger());
    else if (value.isDouble())
        text = QString::number(value.toDouble(), 'g', 15);
    else if (value.isBool())
        text = value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    else
        text = QString::fromUtf8(QJsonDocument::fromVariant(value.toVariant()).toJson(QJsonDocument::Compact));
    text = masker->cell(column, text); // 자르기 전에: 잘린 번호는 모양을 알아볼 수 없다
    text.replace(u'\n', QStringLiteral("\\n")).replace(u'\t', u' ');
    if (text.size() > kMaxCellChars)
        text = text.left(kMaxCellChars) + QStringLiteral("…");
    return text;
}

QJsonArray AiDbTools::definitions()
{
    const QJsonObject schema = stringProperty(QStringLiteral("Schema name (database on MySQL/MariaDB). Omit for the current schema."));
    QJsonArray tools{
        tool(QStringLiteral("list_schemas"),
             QStringLiteral("List the schemas (databases on MySQL/MariaDB) of this connection and which one is current. "
                            "Call this when you don't know which schema holds the tables the user means."),
             {}, {}),
        tool(QStringLiteral("list_tables"),
             QStringLiteral("List the tables, views and routines of a schema with their comments. Call this before writing SQL "
                            "against tables you have not seen yet, or to find a table by name or comment."),
             QJsonObject{{QStringLiteral("schema"), schema},
                         {QStringLiteral("filter"), stringProperty(QStringLiteral("Case-insensitive text the name or comment must contain"))}},
             {}),
        tool(QStringLiteral("describe_table"),
             QStringLiteral("Columns (type, nullability, default, comment), primary key, foreign keys, referencing tables and "
                            "indexes of a table or view. Call this before writing SQL that uses a table, to get the exact column "
                            "names and join keys."),
             QJsonObject{{QStringLiteral("schema"), schema}, {QStringLiteral("table"), stringProperty(QStringLiteral("Table or view name"))}},
             {QStringLiteral("table")}),
        tool(QStringLiteral("get_ddl"),
             QStringLiteral("DDL of a table, view, procedure, function, package, trigger or sequence. Call this when you need "
                            "the full definition, such as a view's query or a routine's body."),
             QJsonObject{{QStringLiteral("schema"), schema}, {QStringLiteral("name"), stringProperty(QStringLiteral("Object name"))}},
             {QStringLiteral("name")}),
        tool(QStringLiteral("search_source"),
             QStringLiteral("Find text in the stored source of procedures, functions, packages, triggers, types and views, "
                            "like grep: one line per match with the object and line number. Call this to find where a table, "
                            "column or routine is used in database code before changing it."),
             QJsonObject{{QStringLiteral("text"), stringProperty(QStringLiteral("Text to find (case-insensitive)"))},
                         {QStringLiteral("schema"),
                          stringProperty(QStringLiteral("Schema to search (database on MySQL/MariaDB). Omit for the current schema, "
                                                        "\"*\" for every schema."))},
                         {QStringLiteral("whole_word"),
                          QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                                      {QStringLiteral("description"), QStringLiteral("Match whole words only (emp_id, not temp_id)")}}}},
             {QStringLiteral("text")}),
        tool(QStringLiteral("run_query"),
             QStringLiteral("Run ONE read-only statement (SELECT, WITH ... SELECT, SHOW, DESCRIBE) and return up to max_rows rows. "
                            "It rejects anything that could change data or structure. Use it to look at data, counts or "
                            "distributions, or to check a query before you suggest it. Keep it cheap: filter or aggregate "
                            "instead of reading whole large tables. The user may be asked to approve it."),
             QJsonObject{{QStringLiteral("sql"), stringProperty(QStringLiteral("One read-only SQL statement, without a trailing semicolon"))},
                         {QStringLiteral("max_rows"),
                          QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                                      {QStringLiteral("description"), QStringLiteral("Rows to return (default and upper limit set by the user)")}}}},
             {QStringLiteral("sql")}),
        tool(QStringLiteral("explain_query"),
             QStringLiteral("Estimated execution plan of one statement; the statement is not executed. Call this when the user "
                            "asks why a query is slow or how to tune it, and to check an index is used."),
             QJsonObject{{QStringLiteral("sql"), stringProperty(QStringLiteral("One SQL statement"))}}, {QStringLiteral("sql")}),
    };
    // 진단 도구 (점검·세션·락·Top SQL·계획·통계·파라미터·공간·작업)
    for (const QJsonValue &definition : AiDiagnostics::definitions())
        tools.append(definition);
    tools.append(
        tool(QStringLiteral("propose_sql"),
             QStringLiteral("Show SQL to the user with an 'Open in query tab' button, without running it. Use this for every "
                            "statement that changes data or structure (INSERT, UPDATE, DELETE, MERGE, CREATE, ALTER, DROP ...) "
                            "and for a finished query the user should run and keep."),
             QJsonObject{{QStringLiteral("sql"), stringProperty(QStringLiteral("The SQL script"))},
                         {QStringLiteral("title"), stringProperty(QStringLiteral("A short title for the query tab"))},
                         {QStringLiteral("explanation"), stringProperty(QStringLiteral("What it does and what to check before running it"))}},
             {QStringLiteral("sql"), QStringLiteral("title")}));
    return tools;
}

QString AiDbTools::explainProblem(const QString &sql, SqlDialect dialect)
{
    // 계획만 본다 (실행하지 않는다). 문장 하나: PostgreSQL은 ;로 이은 다음 문장을 실행할 수 있다
    const QList<SqlStatement> statements = SqlSplitter::split(sql, dialect);
    if (statements.size() != 1)
        return tr("Only one statement can be explained at a time.");
    static const QSet<QString> explainable = {QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
                                              QStringLiteral("DELETE"), QStringLiteral("MERGE"),  QStringLiteral("VALUES"),
                                              QStringLiteral("TABLE")};
    const QString keyword = SqlSafety::leadingKeyword(statements.first().text);
    if (!explainable.contains(keyword))
        return tr("Only SELECT, INSERT, UPDATE, DELETE and MERGE can be explained (got %1).")
            .arg(keyword.isEmpty() ? tr("an unknown statement") : keyword);
    return {};
}

QString AiDbTools::readOnlyProblem(const QString &sql, SqlDialect dialect)
{
    const QList<SqlStatement> statements = SqlSplitter::split(sql, dialect);
    if (statements.isEmpty())
        return tr("The SQL is empty.");
    if (statements.size() > 1)
        return tr("Only one statement can be run at a time.");
    const QString text = statements.first().text;
    static const QSet<QString> allowed = {QStringLiteral("SELECT"), QStringLiteral("SHOW"), QStringLiteral("DESC"),
                                          QStringLiteral("DESCRIBE"), QStringLiteral("EXPLAIN"), QStringLiteral("VALUES"),
                                          QStringLiteral("TABLE")};
    const QString keyword = SqlSafety::leadingKeyword(text);
    if (!allowed.contains(keyword) || SqlSafety::mayModify(text))
        return tr("Only read-only statements can be run (got %1). Use propose_sql for statements that change data or structure.")
            .arg(keyword.isEmpty() ? tr("an unknown statement") : keyword);
    static const QRegularExpression locking(QStringLiteral("\\bFOR\\s+(UPDATE|SHARE|NO\\s+KEY\\s+UPDATE|KEY\\s+SHARE)\\b|\\bLOCK\\s+IN\\s+SHARE\\s+MODE\\b"),
                                            QRegularExpression::CaseInsensitiveOption);
    if (locking.match(text).hasMatch())
        return tr("Locking reads (FOR UPDATE / FOR SHARE) are not run.");
    // WITH 안의 DELETE, SELECT ... INTO (PostgreSQL은 테이블을 만들고 MySQL은 서버에 파일을 쓴다).
    // SHOW CREATE TABLE은 읽기다
    if (keyword != u"SHOW" && SqlSafety::hasWriteKeyword(text))
        return tr("Only read-only statements can be run (this one writes data, e.g. WITH ... DELETE or SELECT ... INTO). "
                  "Use propose_sql instead.");
    static const QRegularExpression analyze(QStringLiteral("^\\s*EXPLAIN\\b[^;]*\\bANALY[SZ]E\\b"), QRegularExpression::CaseInsensitiveOption);
    if (analyze.match(text).hasMatch())
        return tr("EXPLAIN ANALYZE runs the statement; use explain_query for the estimated plan.");
    return {};
}

QString AiDbTools::schemaOr(const QJsonObject &input) const
{
    const QString schema = input.value(QStringLiteral("schema")).toString().trimmed();
    if (!schema.isEmpty())
        return schema;
    return m_context.currentSchema ? m_context.currentSchema() : QString();
}

void AiDbTools::metadataCall(const QString &method, const QCborMap &params, bool refresh,
                             std::function<void(const QCborMap &, const QString &)> done)
{
    if (!m_context.metadata) {
        done({}, tr("Not connected."));
        return;
    }
    m_context.metadata->request(m_context.metadataId(), method, params, std::move(done), true, refresh);
}

void AiDbTools::run(const QString &name, const QJsonObject &input, AiAgent::ToolDone done)
{
    if (name == u"list_schemas") {
        metadataCall(QStringLiteral("metaSchemas"), {}, false, [done](const QCborMap &result, const QString &error) {
            if (!error.isEmpty())
                return done(error, true);
            done(QStringLiteral("Schemas: %1\nCurrent: %2")
                     .arg(strings(result.value(QStringLiteral("names"))).join(QStringLiteral(", ")),
                          result.value(QStringLiteral("current")).toString()),
                 false);
        });
    } else if (name == u"list_tables") {
        const QString schema = schemaOr(input);
        const QString filter = input.value(QStringLiteral("filter")).toString().trimmed();
        QCborMap params;
        params.insert(QStringLiteral("schema"), schema);
        metadataCall(QStringLiteral("metaObjects"), params, false, [done, schema, filter](const QCborMap &result, const QString &error) {
            if (!error.isEmpty())
                return done(error, true);
            QStringList lines;
            int total = 0;
            for (const QCborValue &value : result.value(QStringLiteral("objects")).toArray()) {
                const QCborMap o = value.toMap();
                const QString objectName = o.value(QStringLiteral("name")).toString();
                const QString remarks = o.value(QStringLiteral("remarks")).toString();
                if (!filter.isEmpty() && !objectName.contains(filter, Qt::CaseInsensitive) && !remarks.contains(filter, Qt::CaseInsensitive))
                    continue;
                ++total;
                if (lines.size() < 400)
                    lines << QStringLiteral("%1 %2%3").arg(o.value(QStringLiteral("type")).toString(), objectName,
                                                            remarks.isEmpty() ? QString() : QStringLiteral(" -- ") + remarks.simplified());
            }
            QString text = QStringLiteral("Schema %1: %2 object(s)%3\n").arg(schema).arg(total)
                               .arg(filter.isEmpty() ? QString() : QStringLiteral(" matching \"%1\"").arg(filter));
            text += lines.join(u'\n');
            if (total > lines.size())
                text += QStringLiteral("\n... %1 more (use filter)").arg(total - lines.size());
            done(limited(text), false);
        });
    } else if (name == u"describe_table") {
        QString table = input.value(QStringLiteral("table")).toString().trimmed();
        if (table.isEmpty())
            return done(tr("table is required."), true);
        QString given = input.value(QStringLiteral("schema")).toString().trimmed();
        splitQualified(&given, &table);
        QCborMap params;
        if (!given.isEmpty())
            params.insert(QStringLiteral("schema"), given);
        params.insert(QStringLiteral("name"), table);
        params.insert(QStringLiteral("schemaQuoted"), needsExactCase(given));
        params.insert(QStringLiteral("nameQuoted"), needsExactCase(table));
        if (given.isEmpty() && !schemaOr({}).isEmpty())
            params.insert(QStringLiteral("currentSchema"), schemaOr({}));
        const Context::QueryPolicy policy = queryPolicy();
        const bool mask = policy.maskPersonal && policy.sendRows;
        metadataCall(QStringLiteral("tableInfo"), params, false,
                     [done, mask, rules = SensitiveData(policy.sensitiveColumns)](const QCborMap &t, const QString &error) {
            if (!error.isEmpty())
                return done(error, true);
            QStringList lines;
            lines << QStringLiteral("%1 %2.%3%4").arg(t.value(QStringLiteral("type")).toString(), t.value(QStringLiteral("schema")).toString(),
                                                      t.value(QStringLiteral("name")).toString(),
                                                      t.value(QStringLiteral("remarks")).toString().isEmpty()
                                                          ? QString()
                                                          : QStringLiteral(" -- ") + t.value(QStringLiteral("remarks")).toString());
            lines << QStringLiteral("Columns:");
            for (const QCborValue &value : t.value(QStringLiteral("columns")).toArray()) {
                const QCborMap c = value.toMap();
                QString line = QStringLiteral("  %1 %2").arg(c.value(QStringLiteral("name")).toString(), c.value(QStringLiteral("type")).toString());
                if (!c.value(QStringLiteral("nullable")).toBool())
                    line += QStringLiteral(" NOT NULL");
                if (c.value(QStringLiteral("primaryKey")).toBool())
                    line += QStringLiteral(" PK");
                if (!c.value(QStringLiteral("default")).toString().isEmpty())
                    line += QStringLiteral(" DEFAULT ") + c.value(QStringLiteral("default")).toString();
                if (mask && rules.matchesColumn(c.value(QStringLiteral("name")).toString()))
                    line += QStringLiteral(" [values masked]");
                if (!c.value(QStringLiteral("remarks")).toString().isEmpty())
                    line += QStringLiteral(" -- ") + c.value(QStringLiteral("remarks")).toString();
                lines << line;
            }
            const QStringList pk = strings(t.value(QStringLiteral("primaryKey")));
            if (!pk.isEmpty())
                lines << QStringLiteral("Primary key: (%1)").arg(pk.join(QStringLiteral(", ")));
            for (const QCborValue &value : t.value(QStringLiteral("foreignKeys")).toArray()) {
                const QCborMap fk = value.toMap();
                lines << QStringLiteral("Foreign key %1: (%2) -> %3.%4 (%5)")
                             .arg(fk.value(QStringLiteral("name")).toString(), strings(fk.value(QStringLiteral("columns"))).join(QStringLiteral(", ")),
                                  fk.value(QStringLiteral("refSchema")).toString(), fk.value(QStringLiteral("refTable")).toString(),
                                  strings(fk.value(QStringLiteral("refColumns"))).join(QStringLiteral(", ")));
            }
            for (const QCborValue &value : t.value(QStringLiteral("referencedBy")).toArray()) {
                const QCborMap fk = value.toMap();
                lines << QStringLiteral("Referenced by %1.%2 (%3) -> (%4)")
                             .arg(fk.value(QStringLiteral("schema")).toString(), fk.value(QStringLiteral("table")).toString(),
                                  strings(fk.value(QStringLiteral("columns"))).join(QStringLiteral(", ")),
                                  strings(fk.value(QStringLiteral("refColumns"))).join(QStringLiteral(", ")));
            }
            for (const QCborValue &value : t.value(QStringLiteral("indexes")).toArray()) {
                const QCborMap index = value.toMap();
                lines << QStringLiteral("Index %1%2: (%3)").arg(index.value(QStringLiteral("name")).toString(),
                                                              index.value(QStringLiteral("unique")).toBool() ? QStringLiteral(" UNIQUE") : QString(),
                                                              strings(index.value(QStringLiteral("columns"))).join(QStringLiteral(", ")));
            }
            done(limited(lines.join(u'\n')), false);
        });
    } else if (name == u"get_ddl") {
        QString objectName = input.value(QStringLiteral("name")).toString().trimmed();
        if (objectName.isEmpty())
            return done(tr("name is required."), true);
        QString given = input.value(QStringLiteral("schema")).toString().trimmed();
        splitQualified(&given, &objectName);
        QCborMap params;
        if (!given.isEmpty())
            params.insert(QStringLiteral("schema"), given);
        params.insert(QStringLiteral("name"), objectName);
        params.insert(QStringLiteral("schemaQuoted"), needsExactCase(given));
        params.insert(QStringLiteral("nameQuoted"), needsExactCase(objectName));
        if (given.isEmpty() && !schemaOr({}).isEmpty())
            params.insert(QStringLiteral("currentSchema"), schemaOr({}));
        metadataCall(QStringLiteral("ddl"), params, true, [done](const QCborMap &result, const QString &error) {
            if (!error.isEmpty())
                return done(error, true);
            done(limited(result.value(QStringLiteral("script")).toString()), false);
        });
    } else if (name == u"search_source") {
        const QString text = input.value(QStringLiteral("text")).toString();
        if (text.trimmed().isEmpty())
            return done(tr("text is required."), true);
        QString schema = input.value(QStringLiteral("schema")).toString().trimmed();
        QCborMap params;
        params.insert(QStringLiteral("text"), text);
        if (schema != u"*") {
            if (schema.isEmpty())
                schema = schemaOr({});
            // Oracle·Tibero는 따옴표 없는 이름을 대문자로 저장한다
            const DbType type = m_context.profile ? m_context.profile().type : DbType::PostgreSQL;
            if ((type == DbType::Oracle || type == DbType::Tibero) && !needsExactCase(schema))
                schema = schema.toUpper();
            if (!schema.isEmpty())
                params.insert(QStringLiteral("schema"), schema);
        }
        params.insert(QStringLiteral("wholeWord"), input.value(QStringLiteral("whole_word")).toBool());
        params.insert(QStringLiteral("maxMatches"), 300);
        metadataCall(QStringLiteral("searchSource"), params, false, [done, text](const QCborMap &result, const QString &error) {
            if (!error.isEmpty())
                return done(error, true);
            const QCborArray matches = result.value(QStringLiteral("matches")).toArray();
            QStringList lines;
            lines << QStringLiteral("%1 line(s) in %2 object(s) contain \"%3\"%4")
                         .arg(matches.size())
                         .arg(result.value(QStringLiteral("objects")).toInteger())
                         .arg(text, result.value(QStringLiteral("truncated")).toBool() ? QStringLiteral(" (first 300 lines only)") : QString());
            for (const QCborValue &value : matches) {
                const QCborMap m = value.toMap();
                lines << QStringLiteral("%1 %2.%3 line %4: %5")
                             .arg(m.value(QStringLiteral("type")).toString(), m.value(QStringLiteral("schema")).toString(),
                                  m.value(QStringLiteral("name")).toString())
                             .arg(m.value(QStringLiteral("line")).toInteger())
                             .arg(m.value(QStringLiteral("text")).toString().trimmed());
            }
            done(limited(lines.join(u'\n')), false);
        });
    } else if (name == u"run_query") {
        runQuery(input, std::move(done));
    } else if (name == u"explain_query") {
        explain(input, std::move(done));
    } else if (AiDiagnostics::handles(name)) {
        diagnose(name, input, std::move(done));
    } else if (name == u"propose_sql") {
        const QString sql = input.value(QStringLiteral("sql")).toString().trimmed();
        if (sql.isEmpty())
            return done(tr("sql is required."), true);
        emit sqlProposed(sql, input.value(QStringLiteral("title")).toString().trimmed(), input.value(QStringLiteral("explanation")).toString());
        done(QStringLiteral("Shown to the user with an 'Open in query tab' button. It has not been run; do not assume it was."), false);
    } else {
        done(tr("Unknown tool: %1").arg(name), true);
    }
}

void AiDbTools::withSession(std::function<void()> work, std::function<void(const QString &)> fail)
{
    const QString key = m_context.metadataId ? m_context.metadataId() : QString();
    if (m_session->isConnected() && key == m_sessionKey) {
        work();
        return;
    }
    if (m_session->isConnecting()) {
        m_session->whenConnected([work, fail](bool ok) {
            if (ok)
                work();
            else
                fail(tr("Could not connect."));
        });
        return;
    }
    ConnectSpec spec;
    if (!m_context.connectSpec || !m_context.connectSpec(&spec)) {
        fail(tr("Not connected (no password)."));
        return;
    }
    spec.readOnly = true;   // AI의 조회는 읽기 전용 연결에서
    spec.autoCommit = true;
    m_sessionKey = key;
    QPointer<AiDbTools> self(this);
    m_session->connectTo(spec, m_context.profile ? m_context.profile().id : QString(), [self, work, fail](bool ok) {
        if (!self)
            return;
        if (ok)
            work();
        else
            fail(tr("Could not connect to the database."));
    });
}

void AiDbTools::withSchemaSession(std::function<void()> work, std::function<void(const QString &)> fail)
{
    // 지금 쿼리 탭과 같은 스키마에서 이름을 찾게 한다
    const QString schema = m_context.currentSchema ? m_context.currentSchema() : QString();
    QPointer<AiDbTools> self(this);
    withSession([self, schema, work] {
        if (!self)
            return;
        if (!schema.isEmpty() && self->m_session->currentSchema().compare(schema, Qt::CaseInsensitive) != 0) {
            self->m_session->setSchema(schema, [work](bool) { work(); });
            return;
        }
        work();
    }, std::move(fail));
}

bool AiDbTools::approved(const QString &question, const QString &sql, const QString &accept, QString *reason) const
{
    if (m_context.approve)
        return m_context.approve(sql, reason);
    const bool production = m_context.profile && m_context.profile().environment == Environment::Production;
    if (!production && (m_context.policy || !AiSettings::load().askBeforeQuery))
        return true;
    const std::unique_ptr<QMessageBox> box(approvalBox(m_context.dialogParent, question, sql, accept));
    return box->exec() == QMessageBox::Yes;
}

QMessageBox *AiDbTools::approvalBox(QWidget *parent, const QString &question, const QString &detail, const QString &accept)
{
    constexpr int kShown = 2000;
    auto *box = new QMessageBox(QMessageBox::Question, tr("AI Assistant"), question, QMessageBox::Yes | QMessageBox::No, parent);
    box->setTextFormat(Qt::PlainText);
    if (detail.size() > kShown) {
        box->setInformativeText(detail.left(kShown) + QStringLiteral("\n") + tr("... (%n more character(s): Show Details)", nullptr, int(detail.size()) - kShown));
        box->setDetailedText(detail);
    } else {
        box->setInformativeText(detail);
    }
    box->button(QMessageBox::Yes)->setText(accept);
    box->setDefaultButton(QMessageBox::No);
    return box;
}

void AiDbTools::runQuery(const QJsonObject &input, AiAgent::ToolDone done)
{
    const ConnectionProfile profile = m_context.profile ? m_context.profile() : ConnectionProfile();
    const SqlDialect dialect = sqlDialectFor(profile.type);
    QString sql = input.value(QStringLiteral("sql")).toString().trimmed();
    while (sql.endsWith(u';'))
        sql.chop(1);
    if (const QString problem = readOnlyProblem(sql, dialect); !problem.isEmpty())
        return done(problem, true);
    const Context::QueryPolicy policy = queryPolicy();
    const int maxRows = qBound(1, input.value(QStringLiteral("max_rows")).toInt(policy.maxRows), policy.maxRows);

    QString reason;
    if (!approved(tr("The AI assistant wants to run this read-only query on %1%2:")
                      .arg(profile.name, profile.environment == Environment::Production ? tr(" (PRODUCTION)") : QString()),
                  sql, tr("Run"), &reason))
        return done(reason.isEmpty() ? tr("The user declined to run this query.") : reason, true);

    QPointer<AiDbTools> self(this);
    auto execute = [self, sql, maxRows, done, policy, dialect] {
        if (!self)
            return;
        QCborMap params;
        params.insert(QStringLiteral("sql"), sql);
        params.insert(QStringLiteral("pageSize"), maxRows);
        params.insert(QStringLiteral("queryTimeoutSec"), 60);
        self->m_session->call(QStringLiteral("execute"), params, [self, sql, done, maxRows, policy, dialect](const QCborMap &result, const EngineError &error) {
            if (!self)
                return;
            if (error.isError())
                return done(error.message, true);
            if (const QString cursor = result.value(QStringLiteral("cursorId")).toString(); !cursor.isEmpty()) {
                QCborMap close;
                close.insert(QStringLiteral("cursorId"), cursor);
                self->m_session->call(QStringLiteral("closeCursor"), close, {});
            }
            if (result.value(QStringLiteral("kind")).toString() != u"resultSet")
                return done(QStringLiteral("Done (no result set)."), false);
            QStringList header;
            for (const QCborValue &column : result.value(QStringLiteral("columns")).toArray())
                header << column.toMap().value(QStringLiteral("name")).toString();
            const QCborArray rows = result.value(QStringLiteral("rows")).toArray();
            const bool more = result.value(QStringLiteral("hasMore")).toBool();
            QString text = QStringLiteral("%1 row(s)%2, %3 ms\n").arg(rows.size()).arg(more ? QStringLiteral(" (first %1; more rows exist)").arg(maxRows) : QString())
                               .arg(result.value(QStringLiteral("elapsedMs")).toInteger());
            text += header.join(QStringLiteral(" | ")) + u'\n';
            if (!policy.sendRows) {
                text += QStringLiteral("(Row values are not shared: the user turned off sending query results to the AI.)");
                return done(text, false);
            }
            ResultMasker masker(policy.maskPersonal, policy.sensitiveColumns, sql, header, dialect);
            for (const QCborValue &row : rows) {
                QStringList cells;
                int column = 0;
                for (const QCborValue &cell : row.toArray())
                    cells << cellText(cell, column++, &masker);
                text += cells.join(QStringLiteral(" | ")) + u'\n';
                if (text.size() > kMaxResultChars)
                    break;
            }
            text = limited(text);
            if (masker.hiddenValues() > 0)
                text += QStringLiteral("(%1 personal value(s) masked by the user's settings%2. Equal numbers are equal values within this answer.)")
                            .arg(masker.hiddenValues())
                            .arg(masker.maskedColumns().isEmpty() ? QString() : QStringLiteral("; masked columns: ") + masker.maskedColumns().join(QStringLiteral(", ")));
            done(text, false);
        });
    };
    withSchemaSession(execute, [done](const QString &error) { done(error, true); });
}

static AiDbTools::Context::QueryPolicy settingsPolicy(const AiSettings &settings)
{
    AiDbTools::Context::QueryPolicy policy;
    policy.maxRows = settings.maxRows;
    policy.sendRows = settings.sendRows;
    policy.maskPersonal = settings.maskPersonal;
    policy.sensitiveColumns = settings.sensitiveColumns;
    return policy;
}

AiDbTools::Context::QueryPolicy AiDbTools::queryPolicy() const
{
    if (m_context.policy)
        return m_context.policy();
    return settingsPolicy(AiSettings::load());
}

AiDbTools::Context::QueryPolicy AiDbTools::claudeCodePolicy(int maxRows, bool sendRows)
{
    Context::QueryPolicy policy = settingsPolicy(AiSettings::load());
    policy.maxRows = maxRows;
    policy.sendRows = policy.sendRows && sendRows;
    return policy;
}

void AiDbTools::diagnose(const QString &name, const QJsonObject &input, AiAgent::ToolDone done)
{
    // 시스템 뷰를 읽는 엔진 메서드라 run_query처럼 묻지 않는다 (탐색기·모니터와 같은 읽기)
    const DbType type = m_context.profile ? m_context.profile().type : DbType::PostgreSQL;
    const QString current = m_context.currentSchema ? m_context.currentSchema() : QString();
    AiDiagnostics::Request request;
    if (const QString problem = AiDiagnostics::request(name, input, type, current, &request); !problem.isEmpty())
        return done(problem, true);
    QJsonObject resolved = input; // 글에 쓸 스키마
    if (resolved.value(QStringLiteral("schema")).toString().trimmed().isEmpty() && request.params.contains(QStringLiteral("schema")))
        resolved.insert(QStringLiteral("schema"), request.params.value(QStringLiteral("schema")).toString());
    const Context::QueryPolicy policy = queryPolicy();
    const bool mask = !policy.sendRows;
    QPointer<AiDbTools> self(this);
    withSchemaSession([self, name, resolved, request, mask, done, type, personal = policy.maskPersonal] {
        if (!self)
            return;
        self->m_session->call(request.method, request.params, [name, resolved, mask, done, type, personal](const QCborMap &result, const EngineError &error) {
            if (error.isError())
                return done(AiDiagnostics::errorText(type, error.message), true);
            // 다른 세션의 SQL과 계획에 든 전화번호·이메일 같은 값
            const QString text = AiDiagnostics::format(name, resolved, result, type, mask);
            done(personal ? SensitiveData::maskText(text) : text, false);
        });
    }, [done](const QString &error) { done(error, true); });
}

void AiDbTools::explain(const QJsonObject &input, AiAgent::ToolDone done)
{
    QString sql = input.value(QStringLiteral("sql")).toString().trimmed();
    while (sql.endsWith(u';'))
        sql.chop(1);
    if (sql.isEmpty())
        return done(tr("sql is required."), true);
    if (const QString problem = explainProblem(sql, sqlDialectFor(m_context.profile().type)); !problem.isEmpty())
        return done(problem, true);
    QPointer<AiDbTools> self(this);
    withSchemaSession([self, sql, done] {
        if (!self)
            return;
        QCborMap params;
        params.insert(QStringLiteral("sql"), sql);
        params.insert(QStringLiteral("actual"), false);
        self->m_session->call(QStringLiteral("explain"), params, [done](const QCborMap &result, const EngineError &error) {
            if (error.isError())
                return done(error.message, true);
            QString text = result.value(QStringLiteral("text")).toString();
            if (text.isEmpty())
                text = QString::fromUtf8(QJsonDocument::fromVariant(result.toVariantMap()).toJson(QJsonDocument::Indented));
            done(limited(text), false);
        });
    }, [done](const QString &error) { done(error, true); });
}

void AiDbTools::disconnectSession()
{
    m_session->disconnectFromServer();
    m_sessionKey.clear();
}
