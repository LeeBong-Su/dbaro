#include "ErdLayoutStore.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace {
// { "version": 1, "layouts": { key: { "connection": id, "saved": ISO 시각, "tables": { 이름: [x, y] } } } }
constexpr int kFormatVersion = 1;

QJsonObject readLayouts(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("layouts")).toObject();
}

bool writeLayouts(const QString &path, const QJsonObject &layouts)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), kFormatVersion);
    root.insert(QStringLiteral("layouts"), layouts);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    return file.commit();
}
} // namespace

ErdLayoutStore::ErdLayoutStore()
    : ErdLayoutStore(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/erd-layouts.json"))
{
}

ErdLayoutStore::ErdLayoutStore(const QString &filePath)
    : m_filePath(filePath)
{
}

QString ErdLayoutStore::key(const QString &connectionId, const QString &schema, int detail, const QStringList &onlyTables)
{
    QString key = connectionId + u'|' + schema + u'|' + QString::number(detail);
    if (!onlyTables.isEmpty()) {
        QStringList sorted = onlyTables;
        sorted.sort();
        const QByteArray hash = QCryptographicHash::hash(sorted.join(u'\n').toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
        key += QStringLiteral("|only:") + QString::fromLatin1(hash);
    }
    return key;
}

QHash<QString, QPointF> ErdLayoutStore::load(const QString &key) const
{
    QHash<QString, QPointF> positions;
    const QJsonObject tables = readLayouts(m_filePath).value(key).toObject().value(QStringLiteral("tables")).toObject();
    for (auto it = tables.constBegin(); it != tables.constEnd(); ++it) {
        const QJsonArray xy = it.value().toArray();
        if (xy.size() == 2)
            positions.insert(it.key(), QPointF(xy.at(0).toDouble(), xy.at(1).toDouble()));
    }
    return positions;
}

bool ErdLayoutStore::save(const QString &key, const QHash<QString, QPointF> &positions) const
{
    QJsonObject layouts = readLayouts(m_filePath);
    QJsonObject tables;
    for (auto it = positions.constBegin(); it != positions.constEnd(); ++it)
        tables.insert(it.key(), QJsonArray{qRound(it.value().x() * 10) / 10.0, qRound(it.value().y() * 10) / 10.0});
    QJsonObject layout;
    layout.insert(QStringLiteral("connection"), key.section(u'|', 0, 0));
    layout.insert(QStringLiteral("saved"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    layout.insert(QStringLiteral("tables"), tables);
    layouts.insert(key, layout);

    if (layouts.size() > kMaxLayouts) {
        QList<QPair<QString, QString>> bySaved; // (저장 시각, 키)
        for (auto it = layouts.constBegin(); it != layouts.constEnd(); ++it)
            bySaved.append({it.value().toObject().value(QStringLiteral("saved")).toString(), it.key()});
        std::sort(bySaved.begin(), bySaved.end());
        for (int i = 0; i < bySaved.size() - kMaxLayouts; ++i)
            layouts.remove(bySaved.at(i).second);
    }
    return writeLayouts(m_filePath, layouts);
}

bool ErdLayoutStore::remove(const QString &key) const
{
    QJsonObject layouts = readLayouts(m_filePath);
    if (!layouts.contains(key))
        return true;
    layouts.remove(key);
    return writeLayouts(m_filePath, layouts);
}

bool ErdLayoutStore::removeConnection(const QString &connectionId) const
{
    QJsonObject layouts = readLayouts(m_filePath);
    bool changed = false;
    for (const QString &key : layouts.keys()) {
        if (layouts.value(key).toObject().value(QStringLiteral("connection")).toString() == connectionId) {
            layouts.remove(key);
            changed = true;
        }
    }
    return !changed || writeLayouts(m_filePath, layouts);
}
