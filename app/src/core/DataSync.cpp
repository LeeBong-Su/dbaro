#include "DataSync.h"

#include <QCborArray>
#include <QCoreApplication>
#include <QList>

#include <algorithm>

namespace DataSync {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("DataSync", text);
}

QString str(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toString();
}

QString oneLine(QString text)
{
    text.replace(u'\r', u' ').replace(u'\n', u' ');
    return text.simplified();
}

// 행이 있는 테이블을 외래 키 순서(가리켜지는 테이블 먼저)로
QList<QCborMap> orderedTables(const QCborMap &result)
{
    QList<QCborMap> tables;
    for (const QCborValue &value : result.value(QStringLiteral("tables")).toArray()) {
        const QCborMap table = value.toMap();
        if (!table.value(QStringLiteral("rows")).toArray().isEmpty())
            tables << table;
    }
    std::stable_sort(tables.begin(), tables.end(), [](const QCborMap &a, const QCborMap &b) {
        return a.value(QStringLiteral("order")).toInteger() < b.value(QStringLiteral("order")).toInteger();
    });
    return tables;
}

QStringList selectedSql(const QCborMap &table, const QString &change, const QSet<qint64> &selected)
{
    QStringList list;
    for (const QCborValue &value : table.value(QStringLiteral("rows")).toArray()) {
        const QCborMap row = value.toMap();
        if (str(row, "change") == change && selected.contains(row.value(QStringLiteral("id")).toInteger()))
            list << str(row, "sql").trimmed();
    }
    return list;
}

struct Section
{
    QString title;
    QStringList sql;
};

QList<Section> sections(const QCborMap &result, const QSet<qint64> &selected)
{
    const QList<QCborMap> tables = orderedTables(result);
    QList<Section> list;
    auto add = [&](const QCborMap &table, const QString &change, const QString &title) {
        const QStringList sql = selectedSql(table, change, selected);
        if (!sql.isEmpty())
            list.append({title.arg(str(table, "targetName"), QString::number(sql.size())), sql});
    };
    for (const QCborMap &table : tables)
        add(table, QStringLiteral("insert"), tr("%1: insert %2 row(s)"));
    for (const QCborMap &table : tables)
        add(table, QStringLiteral("update"), tr("%1: update %2 row(s)"));
    for (auto it = tables.crbegin(); it != tables.crend(); ++it)
        add(*it, QStringLiteral("delete"), tr("%1: delete %2 row(s)"));
    for (const QCborMap &table : tables) {
        if (selectedSql(table, QStringLiteral("insert"), selected).isEmpty())
            continue;
        QStringList after;
        for (const QCborValue &line : table.value(QStringLiteral("after")).toArray())
            after << line.toString();
        if (!after.isEmpty())
            list.append({tr("%1: move the identity sequence past the inserted values").arg(str(table, "targetName")), after});
    }
    return list;
}

} // namespace

QSet<qint64> defaultSelection(const QCborMap &result)
{
    QSet<qint64> selected;
    for (const QCborValue &table : result.value(QStringLiteral("tables")).toArray()) {
        for (const QCborValue &value : table.toMap().value(QStringLiteral("rows")).toArray()) {
            const QCborMap row = value.toMap();
            if (str(row, "change") != QLatin1String("delete"))
                selected.insert(row.value(QStringLiteral("id")).toInteger());
        }
    }
    return selected;
}

QStringList statements(const QCborMap &result, const QSet<qint64> &selected)
{
    QStringList list;
    for (const Section &section : sections(result, selected))
        list << section.sql;
    if (list.isEmpty())
        return list;
    QStringList all;
    for (const QCborValue &line : result.value(QStringLiteral("prologue")).toArray())
        all << line.toString();
    all << list;
    for (const QCborValue &line : result.value(QStringLiteral("epilogue")).toArray())
        all << line.toString();
    return all;
}

QString script(const QCborMap &result, const QSet<qint64> &selected, const Header &header)
{
    // 고른 행이 있는 테이블의 알릴 것, 고르지 않은 행 수
    QStringList warnings;
    int chosen = 0;
    int left = 0;
    for (const QCborValue &value : result.value(QStringLiteral("tables")).toArray()) {
        const QCborMap table = value.toMap();
        bool any = false;
        for (const QCborValue &row : table.value(QStringLiteral("rows")).toArray()) {
            if (selected.contains(row.toMap().value(QStringLiteral("id")).toInteger())) {
                any = true;
                ++chosen;
            } else {
                ++left;
            }
        }
        if (!any)
            continue;
        for (const QCborValue &warning : table.value(QStringLiteral("warnings")).toArray())
            warnings << str(table, "targetName") + QStringLiteral(": ") + oneLine(warning.toString());
    }

    QString out;
    out += QStringLiteral("-- ") + tr("Data sync: make the rows of %1 match %2").arg(header.target, header.source) + u'\n';
    if (!header.generatedAt.isEmpty())
        out += QStringLiteral("-- ") + tr("Generated by DBaro at %1.").arg(header.generatedAt) + u'\n';
    out += QStringLiteral("-- ") + tr("Nothing has been run. Review the statements, run the script on the target, then commit.") + u'\n';
    out += QStringLiteral("-- ") + tr("%1 row(s) selected.").arg(chosen) + u'\n';
    if (left > 0)
        out += QStringLiteral("-- ") + tr("%1 other row(s) were not selected.").arg(left) + u'\n';
    for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
        out += QStringLiteral("-- ") + tr("Note: %1").arg(oneLine(note.toString())) + u'\n';
    for (const QString &warning : std::as_const(warnings))
        out += QStringLiteral("-- WARNING: ") + warning + u'\n';

    const QList<Section> list = sections(result, selected);
    if (list.isEmpty())
        return out;

    const QCborArray prologue = result.value(QStringLiteral("prologue")).toArray();
    if (!prologue.isEmpty()) {
        out += u'\n';
        for (const QCborValue &line : prologue)
            out += line.toString() + u'\n';
    }
    for (const Section &section : list) {
        out += u'\n';
        out += QStringLiteral("-- ") + section.title + u'\n';
        for (const QString &sql : section.sql)
            out += sql + u'\n';
    }
    const QCborArray epilogue = result.value(QStringLiteral("epilogue")).toArray();
    if (!epilogue.isEmpty()) {
        out += u'\n';
        for (const QCborValue &line : epilogue)
            out += line.toString() + u'\n';
    }
    return out;
}

} // namespace DataSync
