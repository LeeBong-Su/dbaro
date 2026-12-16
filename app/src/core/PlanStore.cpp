#include "PlanStore.h"

#include <QCoreApplication>

#include <algorithm>

QString PlanEntry::kindText() const
{
    if (!source.isEmpty())
        return QCoreApplication::translate("PlanStore", "Shared pool plan");
    return actual() ? QCoreApplication::translate("PlanStore", "Actual plan") : QCoreApplication::translate("PlanStore", "Estimated plan");
}

QString PlanEntry::label() const
{
    QString what = source;
    if (what.isEmpty()) {
        what = sql.simplified();
        if (what.size() > 80)
            what = what.left(79) + QChar(0x2026);
    }
    QStringList parts{time.toString(QStringLiteral("HH:mm:ss")), kindText()};
    parts << (schema.isEmpty() ? connection : connection + QStringLiteral(" · ") + schema);
    if (!what.isEmpty())
        parts << what;
    return parts.join(QStringLiteral("  ·  "));
}

QString PlanEntry::details() const
{
    QStringList lines{kindText(), schema.isEmpty() ? connection : connection + QStringLiteral(" · ") + schema,
                      time.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))};
    if (!source.isEmpty())
        lines << source;
    QString text = sql.trimmed();
    if (text.size() > 2000)
        text = text.left(2000) + QChar(0x2026);
    if (!text.isEmpty())
        lines << QString() << text;
    return lines.join(u'\n');
}

int PlanStore::add(PlanEntry entry)
{
    entry.id = m_nextId++;
    if (!entry.time.isValid())
        entry.time = QDateTime::currentDateTime();
    m_entries << entry;
    while (m_entries.size() > kMaxEntries)
        m_entries.removeFirst();
    emit changed();
    return entry.id;
}

QPair<int, int> PlanStore::addCursorPlans(const QString &connection, const QCborMap &statement, const QCborArray &plans)
{
    const QString sqlId = statement.value(QStringLiteral("sqlId")).toString();
    QList<QPair<QString, int>> added; // 마지막으로 쓴 때(yyyy-MM-dd HH:mm:ss), id
    const QDateTime now = QDateTime::currentDateTime();
    for (const QCborValue &value : plans) {
        const QCborMap plan = value.toMap();
        if (plan.value(QStringLiteral("nodes")).toArray().isEmpty())
            continue;
        PlanEntry entry;
        entry.time = now;
        entry.connection = connection;
        entry.schema = statement.value(QStringLiteral("schema")).toString();
        entry.sql = statement.value(QStringLiteral("sql")).toString();
        entry.source = QCoreApplication::translate("PlanStore", "SQL_ID %1 · plan hash %2 · child %3")
                           .arg(sqlId, plan.value(QStringLiteral("planHash")).toString())
                           .arg(plan.value(QStringLiteral("child")).toInteger());
        entry.plan = plan;
        added.append({plan.value(QStringLiteral("lastActive")).toString(), add(entry)});
    }
    if (added.size() < 2)
        return {0, 0};
    std::stable_sort(added.begin(), added.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    return {added.first().second, added.last().second};
}

const PlanEntry *PlanStore::find(int id) const
{
    for (const PlanEntry &entry : m_entries) {
        if (entry.id == id)
            return &entry;
    }
    return nullptr;
}

int PlanStore::latest(const QString &origin) const
{
    for (auto it = m_entries.crbegin(); it != m_entries.crend(); ++it) {
        if (origin.isEmpty() || it->origin == origin)
            return it->id;
    }
    return 0;
}

int PlanStore::previous(int id) const
{
    const PlanEntry *current = find(id);
    if (!current)
        return 0;
    int any = 0;
    for (auto it = m_entries.crbegin(); it != m_entries.crend(); ++it) {
        if (it->id >= id)
            continue;
        if (!current->origin.isEmpty() && it->origin == current->origin)
            return it->id;
        if (!any)
            any = it->id;
    }
    return any;
}

void PlanStore::clear()
{
    if (m_entries.isEmpty())
        return;
    m_entries.clear();
    emit changed();
}
