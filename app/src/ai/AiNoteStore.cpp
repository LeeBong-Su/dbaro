#include "AiNoteStore.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

// { "version": 1, "all": [메모...], "connections": { 연결 id: [메모...] } }
constexpr int kFormatVersion = 1;
constexpr int kMaxPromptChars = 16000; // AI에게 보내는 메모 전체

QString &defaultPath()
{
    static QString path;
    return path;
}

QStringList toStrings(const QJsonValue &value)
{
    QStringList list;
    for (const QJsonValue &item : value.toArray()) {
        if (const QString note = AiNoteStore::normalized(item.toString()); !note.isEmpty())
            list << note;
    }
    return list;
}

// 파일이 없으면 빈 것. 있는데 읽지 못하면 false (덮어쓰면 메모를 잃는다)
bool readRoot(const QString &path, QJsonObject *root, QString *error)
{
    *root = QJsonObject();
    QFile file(path);
    if (!file.exists())
        return true;
    QString problem;
    if (!file.open(QIODevice::ReadOnly)) {
        problem = file.errorString();
    } else {
        const QByteArray data = file.readAll();
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
        if (document.isObject()) {
            *root = document.object();
            return true;
        }
        if (data.trimmed().isEmpty())
            return true;
        problem = parseError.error == QJsonParseError::NoError ? QStringLiteral("not a JSON object") : parseError.errorString();
    }
    if (error)
        *error = QCoreApplication::translate("AiNoteStore", "The notes file %1 cannot be read: %2").arg(QDir::toNativeSeparators(path), problem);
    return false;
}

bool writeRoot(const QString &path, QJsonObject root, QString *error)
{
    root.insert(QStringLiteral("version"), kFormatVersion);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0 || !file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

} // namespace

AiNoteStore::AiNoteStore()
    : AiNoteStore(defaultPath().isEmpty()
                      ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/ai-notes.json")
                      : defaultPath())
{
}

AiNoteStore::AiNoteStore(const QString &filePath)
    : m_filePath(filePath)
{
}

void AiNoteStore::setDefaultPath(const QString &path)
{
    defaultPath() = path;
}

QString AiNoteStore::normalized(const QString &text)
{
    const QString line = text.simplified();
    return line.size() > kMaxLength ? line.left(kMaxLength - 1) + QChar(0x2026) : line;
}

QStringList AiNoteStore::parse(const QString &text)
{
    QStringList notes;
    for (const QString &line : text.split(u'\n')) {
        const QString note = normalized(line);
        if (!note.isEmpty() && !notes.contains(note) && notes.size() < kMaxNotes)
            notes << note;
    }
    return notes;
}

AiNoteStore::Notes AiNoteStore::load(const QString &connectionId, QString *error) const
{
    QJsonObject root;
    if (!readRoot(m_filePath, &root, error))
        return {};
    Notes notes;
    notes.all = toStrings(root.value(QStringLiteral("all")));
    notes.connection = toStrings(root.value(QStringLiteral("connections")).toObject().value(connectionId));
    return notes;
}

bool AiNoteStore::save(const QString &connectionId, const Notes &notes, QString *error) const
{
    QJsonObject root;
    if (!readRoot(m_filePath, &root, error))
        return false;
    root.insert(QStringLiteral("all"), QJsonArray::fromStringList(notes.all));
    QJsonObject connections = root.value(QStringLiteral("connections")).toObject();
    if (notes.connection.isEmpty())
        connections.remove(connectionId);
    else
        connections.insert(connectionId, QJsonArray::fromStringList(notes.connection));
    root.insert(QStringLiteral("connections"), connections);
    return writeRoot(m_filePath, root, error);
}

bool AiNoteStore::add(const QString &connectionId, const QString &note, bool allConnections, const QString &replaces, QString *error) const
{
    const QString text = normalized(note);
    if (text.isEmpty())
        return false;
    QString readError;
    Notes notes = load(connectionId, &readError);
    if (!readError.isEmpty()) {
        if (error)
            *error = readError;
        return false;
    }
    // 바꿀 메모는 어느 묶음에 있든 뺀다 (이 연결 → 모든 연결로 옮기는 것도 된다)
    qsizetype at = -1;
    if (const QString old = normalized(replaces); !old.isEmpty()) {
        QStringList &target = allConnections ? notes.all : notes.connection;
        at = target.indexOf(old);
        notes.connection.removeAll(old);
        notes.all.removeAll(old);
    }
    QStringList &target = allConnections ? notes.all : notes.connection;
    if (!target.contains(text)) {
        if (target.size() >= kMaxNotes) {
            if (error)
                *error = QCoreApplication::translate("AiNoteStore", "There are already %1 notes. Delete some in AI Notes first.").arg(kMaxNotes);
            return false;
        }
        target.insert(at < 0 ? target.size() : qMin(at, target.size()), text);
    }
    return save(connectionId, notes, error);
}

bool AiNoteStore::removeConnection(const QString &connectionId) const
{
    QJsonObject root;
    if (!readRoot(m_filePath, &root, nullptr))
        return false;
    QJsonObject connections = root.value(QStringLiteral("connections")).toObject();
    if (!connections.contains(connectionId))
        return true;
    connections.remove(connectionId);
    root.insert(QStringLiteral("connections"), connections);
    return writeRoot(m_filePath, root, nullptr);
}

QString AiNoteStore::promptText(const Notes &notes)
{
    if (notes.isEmpty())
        return {};
    QStringList lines{QStringLiteral("Notes the user keeps in DBaro. Use them as background: what words and codes mean here, which tables "
                                     "matter, how the user likes SQL. If one does not match what the tools show, trust the tools and say so.")};
    if (!notes.connection.isEmpty()) {
        lines << QStringLiteral("About this connection:");
        for (const QString &note : notes.connection)
            lines << QStringLiteral("- ") + note;
    }
    if (!notes.all.isEmpty()) {
        lines << QStringLiteral("For every connection:");
        for (const QString &note : notes.all)
            lines << QStringLiteral("- ") + note;
    }
    QString text = lines.join(u'\n');
    if (text.size() > kMaxPromptChars)
        text = text.left(kMaxPromptChars) + QStringLiteral("\n... (the rest of the notes was left out: too long)");
    return text;
}
