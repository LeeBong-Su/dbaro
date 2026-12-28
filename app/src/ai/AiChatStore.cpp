#include "AiChatStore.h"

#include "core/QueryHistory.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace {

constexpr int kFormatVersion = 1;

QString &defaultFolder()
{
    static QString folder;
    return folder;
}

QString type(const QJsonObject &block)
{
    return block.value(QStringLiteral("type")).toString();
}

QJsonObject headerOf(const AiChat &chat)
{
    return QJsonObject{
        {QStringLiteral("version"), kFormatVersion},
        {QStringLiteral("connection"), chat.connectionName},
        {QStringLiteral("title"), chat.title},
        {QStringLiteral("created"), chat.created.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("updated"), chat.updated.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("questions"), chat.questions},
        {QStringLiteral("spent"), chat.spent.toJson()},
    };
}

bool readHeader(const QByteArray &line, AiChat *chat)
{
    const QJsonDocument document = QJsonDocument::fromJson(line);
    const QJsonObject header = document.object();
    // 더 새 버전이 쓴 파일은 목록에 넣지 않는다 (잘못 읽고 덮어쓰지 않게)
    const int version = header.value(QStringLiteral("version")).toInt();
    if (version < 1 || version > kFormatVersion)
        return false;
    chat->connectionName = header.value(QStringLiteral("connection")).toString();
    chat->title = header.value(QStringLiteral("title")).toString();
    chat->created = QDateTime::fromString(header.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs).toLocalTime();
    chat->updated = QDateTime::fromString(header.value(QStringLiteral("updated")).toString(), Qt::ISODateWithMs).toLocalTime();
    chat->questions = header.value(QStringLiteral("questions")).toInt();
    chat->spent = AiCost::Spent::fromJson(header.value(QStringLiteral("spent")).toObject());
    return true;
}

// 저장할 도구 결과. 값이 들어 있을 수 있는 것은 첫 줄만 둔다
QString storableResult(const QString &tool, const QString &text, bool isError)
{
    static const QSet<QString> withValues{QStringLiteral("run_query"), QStringLiteral("read_result"), QStringLiteral("list_sessions"), QStringLiteral("lock_waits"),
                                          QStringLiteral("top_sql"), QStringLiteral("sql_plan")};
    QString kept = QueryHistory::redact(text);
    if (!isError && withValues.contains(tool)) {
        // run_query는 둘째 줄이 컬럼 이름이다
        const int lines = tool == u"run_query" ? 2 : 1;
        const QString head = kept.section(u'\n', 0, lines - 1);
        if (head.size() < kept.trimmed().size())
            return head.left(AiChatStore::kMaxToolResult) + QStringLiteral("\n(The rest was not kept in the saved conversation. Call the tool again if you need it.)");
        return head;
    }
    if (kept.size() > AiChatStore::kMaxToolResult)
        kept = kept.left(AiChatStore::kMaxToolResult) + QStringLiteral("\n(Cut off in the saved conversation. Call the tool again if you need the rest.)");
    return kept;
}

QJsonValue redacted(const QJsonValue &value)
{
    if (value.isString())
        return QueryHistory::redact(value.toString());
    if (value.isObject()) {
        QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            it.value() = redacted(it.value());
        return object;
    }
    if (value.isArray()) {
        QJsonArray array;
        for (const QJsonValue &item : value.toArray())
            array.append(redacted(item));
        return array;
    }
    return value;
}

QJsonObject storableToolResult(QJsonObject block, const QHash<QString, QString> &toolNames)
{
    block.insert(QStringLiteral("content"),
                 storableResult(toolNames.value(block.value(QStringLiteral("tool_use_id")).toString()),
                                block.value(QStringLiteral("content")).toString(), block.value(QStringLiteral("is_error")).toBool()));
    return block;
}

} // namespace

AiChatStore::AiChatStore()
    : AiChatStore(defaultFolder().isEmpty()
                      ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/ai-chats")
                      : defaultFolder())
{
}

AiChatStore::AiChatStore(const QString &folder)
    : m_folder(folder)
{
}

void AiChatStore::setDefaultFolder(const QString &folder)
{
    defaultFolder() = folder;
}

void AiChatStore::storable(QJsonArray *messages, QJsonArray *pending)
{
    // 서버가 압축한 자리: 마지막 요약(내용이 있는 compaction 블록)부터 남긴다
    qsizetype first = 0;
    qsizetype firstBlock = 0;
    QString summary;
    for (qsizetype i = messages->size() - 1; i >= 0 && summary.isEmpty(); --i) {
        const QJsonArray content = messages->at(i).toObject().value(QStringLiteral("content")).toArray();
        for (qsizetype j = content.size() - 1; j >= 0; --j) {
            const QJsonObject block = content.at(j).toObject();
            if (type(block) == u"compaction" && !block.value(QStringLiteral("content")).toString().isEmpty()) {
                summary = block.value(QStringLiteral("content")).toString();
                first = i;
                firstBlock = j + 1;
                break;
            }
        }
    }

    QJsonArray kept;
    if (!summary.isEmpty()) {
        const QString text = QStringLiteral("Summary of this conversation so far (the messages before it were left out):\n\n") + QueryHistory::redact(summary);
        kept.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                {QStringLiteral("content"),
                                 QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}}}}});
    }
    static const QSet<QString> dropped{QStringLiteral("thinking"), QStringLiteral("redacted_thinking"), QStringLiteral("fallback"),
                                       QStringLiteral("compaction")};
    QHash<QString, QString> toolNames; // tool_use id → 도구 이름
    for (qsizetype i = first; i < messages->size(); ++i) {
        QJsonObject message = messages->at(i).toObject();
        const QJsonArray content = message.value(QStringLiteral("content")).toArray();
        QJsonArray blocks;
        for (qsizetype j = i == first ? firstBlock : 0; j < content.size(); ++j) {
            QJsonObject block = content.at(j).toObject();
            const QString kind = type(block);
            if (dropped.contains(kind))
                continue;
            if (kind == u"tool_use") {
                toolNames.insert(block.value(QStringLiteral("id")).toString(), block.value(QStringLiteral("name")).toString());
                block.insert(QStringLiteral("input"), redacted(block.value(QStringLiteral("input"))));
            } else if (kind == u"tool_result") {
                block = storableToolResult(block, toolNames);
            } else if (kind == u"text") {
                block.insert(QStringLiteral("text"), QueryHistory::redact(block.value(QStringLiteral("text")).toString()));
            }
            blocks.append(block);
        }
        if (blocks.isEmpty())
            continue; // thinking만 있던 답: 빈 메시지는 보낼 수 없다
        message.insert(QStringLiteral("content"), blocks);
        kept.append(message);
    }
    *messages = kept;
    if (pending) {
        QJsonArray results;
        for (const QJsonValue &value : std::as_const(*pending))
            results.append(storableToolResult(value.toObject(), toolNames));
        *pending = results;
    }
}

QString AiChatStore::connectionFolder(const QString &connectionId) const
{
    // 연결 id는 UUID지만, 폴더 이름으로 쓸 수 없는 글자가 있으면 해시로
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_-]{1,80}$"));
    const QString name = safe.match(connectionId).hasMatch()
                             ? connectionId
                             : QStringLiteral("c-") + QString::fromLatin1(QCryptographicHash::hash(connectionId.toUtf8(), QCryptographicHash::Sha1).toHex());
    return m_folder + u'/' + name;
}

QString AiChatStore::filePath(const QString &connectionId, const QString &id) const
{
    static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9-]{1,80}$"));
    return safe.match(id).hasMatch() ? connectionFolder(connectionId) + u'/' + id + QStringLiteral(".jsonl") : QString();
}

QList<AiChat> AiChatStore::list(const QString &connectionId) const
{
    QList<AiChat> chats;
    const QFileInfoList files = QDir(connectionFolder(connectionId)).entryInfoList({QStringLiteral("*.jsonl")}, QDir::Files);
    for (const QFileInfo &info : files) {
        QFile file(info.absoluteFilePath());
        AiChat chat;
        if (!file.open(QIODevice::ReadOnly) || !readHeader(file.readLine(), &chat))
            continue;
        chat.id = info.completeBaseName();
        chat.connectionId = connectionId;
        chats.append(chat);
    }
    std::stable_sort(chats.begin(), chats.end(), [](const AiChat &a, const AiChat &b) { return a.updated > b.updated; });
    return chats;
}

std::optional<AiChat> AiChatStore::load(const QString &connectionId, const QString &id) const
{
    QFile file(filePath(connectionId, id));
    AiChat chat;
    if (file.fileName().isEmpty() || !file.open(QIODevice::ReadOnly) || !readHeader(file.readLine(), &chat))
        return {};
    const QJsonDocument body = QJsonDocument::fromJson(file.readLine());
    if (!body.isObject())
        return {};
    chat.id = id;
    chat.connectionId = connectionId;
    chat.entries = body.object().value(QStringLiteral("entries")).toArray();
    chat.messages = body.object().value(QStringLiteral("messages")).toArray();
    chat.pending = body.object().value(QStringLiteral("pending")).toArray();
    return chat;
}

bool AiChatStore::write(const AiChat &chat, QString *error) const
{
    const QString path = filePath(chat.connectionId, chat.id);
    if (path.isEmpty() || !QDir().mkpath(connectionFolder(chat.connectionId))) {
        if (error)
            *error = QDir::toNativeSeparators(connectionFolder(chat.connectionId));
        return false;
    }
    const QJsonObject body{{QStringLiteral("entries"), chat.entries}, {QStringLiteral("messages"), chat.messages}, {QStringLiteral("pending"), chat.pending}};
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(headerOf(chat)).toJson(QJsonDocument::Compact) + '\n') < 0
        || file.write(QJsonDocument(body).toJson(QJsonDocument::Compact) + '\n') < 0 || !file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

bool AiChatStore::save(AiChat *chat, QString *error) const
{
    const bool isNew = chat->id.isEmpty();
    if (isNew)
        chat->id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    chat->updated = QDateTime::currentDateTime();
    if (!chat->created.isValid())
        chat->created = chat->updated;
    AiChat stored = *chat;
    stored.title = QueryHistory::redact(stored.title);
    stored.entries = redacted(stored.entries).toArray();
    storable(&stored.messages, &stored.pending);
    if (!write(stored, error)) {
        if (isNew)
            chat->id.clear();
        return false;
    }
    if (isNew) {
        const QList<AiChat> chats = list(chat->connectionId);
        for (qsizetype i = kMaxPerConnection; i < chats.size(); ++i)
            remove(chat->connectionId, chats.at(i).id);
    }
    return true;
}

bool AiChatStore::rename(const QString &connectionId, const QString &id, const QString &title) const
{
    std::optional<AiChat> chat = load(connectionId, id);
    if (!chat || title.trimmed().isEmpty())
        return false;
    chat->title = title.simplified().left(200);
    return write(*chat, nullptr); // 때는 그대로 (목록의 자리가 바뀌지 않게)
}

bool AiChatStore::remove(const QString &connectionId, const QString &id) const
{
    const QString path = filePath(connectionId, id);
    return !path.isEmpty() && (!QFile::exists(path) || QFile::remove(path));
}

bool AiChatStore::removeConnection(const QString &connectionId) const
{
    QDir dir(connectionFolder(connectionId));
    if (!dir.exists())
        return true;
    // 이 저장소가 만든 파일만 지운다 (폴더는 비었을 때만)
    bool ok = true;
    for (const QString &name : dir.entryList({QStringLiteral("*.jsonl")}, QDir::Files))
        ok = dir.remove(name) && ok;
    QDir(m_folder).rmdir(dir.dirName());
    return ok;
}
