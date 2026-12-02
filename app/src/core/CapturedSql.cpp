#include "CapturedSql.h"

#include <QCborArray>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QStringList>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("CapturedSql", text);
}

QString quoted(const QString &text)
{
    return QStringLiteral("'") + QString(text).replace(QStringLiteral("'"), QStringLiteral("''")) + QStringLiteral("'");
}

} // namespace

namespace CapturedSql {

std::optional<SqlBinds::Value> oracleBindValue(const QCborMap &bind)
{
    using Type = SqlBinds::Value::Type;
    if (!bind.value(QStringLiteral("known")).toBool())
        return std::nullopt;
    const QCborValue value = bind.value(QStringLiteral("value"));
    if (value.isNull() || value.isUndefined())
        return SqlBinds::Value{Type::Null, {}};
    const QString type = bind.value(QStringLiteral("dataType")).toString().toUpper();
    const QString text = value.isString() ? value.toString() : value.toVariant().toString();
    if (type.startsWith(QStringLiteral("NUMBER")) || type.startsWith(QStringLiteral("BINARY_")) || type.startsWith(QStringLiteral("FLOAT")))
        return SqlBinds::Value{Type::Auto, text};
    if (type.startsWith(QStringLiteral("DATE")))
        return SqlBinds::Value{Type::Raw, QStringLiteral("TO_DATE(%1, 'YYYY-MM-DD HH24:MI:SS')").arg(quoted(text))};
    if (type.startsWith(QStringLiteral("TIMESTAMP")))
        return SqlBinds::Value{Type::Raw, QStringLiteral("TO_TIMESTAMP(%1, 'YYYY-MM-DD HH24:MI:SS.FF')").arg(quoted(text))};
    return SqlBinds::Value{Type::Text, text};
}

QString literalText(const SqlBinds::Value &value)
{
    switch (value.type) {
    case SqlBinds::Value::Type::Null: return QStringLiteral("NULL");
    case SqlBinds::Value::Type::Text: return quoted(value.text);
    default: return value.text;
    }
}

QString oracleTabText(const QString &sqlId, const QCborMap &result, QHash<QString, SqlBinds::Value> *binds)
{
    QStringList head;
    QStringList first = {QStringLiteral("SQL_ID ") + sqlId};
    if (result.value(QStringLiteral("child")).isInteger())
        first << tr("child %1").arg(result.value(QStringLiteral("child")).toInteger());
    if (!result.value(QStringLiteral("planHash")).toString().isEmpty())
        first << tr("plan hash value %1").arg(result.value(QStringLiteral("planHash")).toString());
    const QString schema = result.value(QStringLiteral("schema")).toString();
    if (!schema.isEmpty())
        first << tr("parsed by %1").arg(schema);
    head << first.join(QStringLiteral(" · "));

    QString capturedAt;
    const QCborArray list = result.value(QStringLiteral("binds")).toArray();
    if (!list.isEmpty())
        head << tr("Bind values (filled in the Bind Variables panel when you run the statement):");
    for (const QCborValue &item : list) {
        const QCborMap bind = item.toMap();
        QString name = bind.value(QStringLiteral("name")).toString().toUpper();
        if (!name.startsWith(u':'))
            name.prepend(u':');
        name.remove(u'"'); // :"SYS_B_0" → :SYS_B_0
        const std::optional<SqlBinds::Value> value = oracleBindValue(bind);
        QString line = QStringLiteral("  %1 = %2").arg(name, value ? literalText(*value) : tr("(not captured)"));
        const QString type = bind.value(QStringLiteral("dataType")).toString();
        if (!type.isEmpty())
            line += QStringLiteral("   ") + type;
        if (bind.value(QStringLiteral("source")).toString() == QStringLiteral("peeked"))
            line += tr("   (peeked when the plan was made)");
        head << line;
        if (value && binds)
            binds->insert(name, *value);
        if (capturedAt.isEmpty())
            capturedAt = bind.value(QStringLiteral("capturedAt")).toString();
    }
    if (!capturedAt.isEmpty())
        head << tr("Captured %1 (V$SQL_BIND_CAPTURE)").arg(capturedAt);
    for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
        head << note.toString();

    // cursor_sharing이 바꾼 :"SYS_B_0" 은 따옴표 없이 써도 같은 바인드 변수다 (바인드 변수 패널이 알아보게)
    static const QRegularExpression systemBind(QStringLiteral(R"re(:"(SYS_B_\d+)")re"));
    QString text = result.value(QStringLiteral("sql")).toString().trimmed();
    text.replace(systemBind, QStringLiteral(":\\1"));
    if (!text.endsWith(u';'))
        text += u';';
    QString body;
    for (const QString &line : std::as_const(head))
        body += QStringLiteral("-- ") + line + u'\n';
    return body + text + u'\n';
}

} // namespace CapturedSql
