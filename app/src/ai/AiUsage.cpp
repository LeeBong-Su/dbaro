#include "AiUsage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace AiCost {

Spent &Spent::operator+=(const Spent &other)
{
    input += other.input;
    cacheRead += other.cacheRead;
    output += other.output;
    dollars += other.dollars;
    priced = priced && other.priced;
    return *this;
}

QJsonObject Spent::toJson() const
{
    QJsonObject json{{QStringLiteral("input"), input},
                     {QStringLiteral("cacheRead"), cacheRead},
                     {QStringLiteral("output"), output},
                     {QStringLiteral("dollars"), dollars}};
    if (!priced)
        json.insert(QStringLiteral("priced"), false);
    return json;
}

Spent Spent::fromJson(const QJsonObject &json)
{
    Spent spent;
    spent.input = json.value(QStringLiteral("input")).toInteger();
    spent.cacheRead = json.value(QStringLiteral("cacheRead")).toInteger();
    spent.output = json.value(QStringLiteral("output")).toInteger();
    spent.dollars = json.value(QStringLiteral("dollars")).toDouble();
    spent.priced = json.value(QStringLiteral("priced")).toBool(true);
    return spent;
}

std::optional<Rates> rates(const QString &model, qint64 promptTokens)
{
    // https://platform.claude.com/docs/en/about-claude/pricing (2026-12). 대체 모델로 답할 수 있는 이전 모델도 둔다
    static const QHash<QString, Rates> table{
        {QStringLiteral("claude-opus-5-6"), {4, 5, 8, 0.20, 20}},
        {QStringLiteral("claude-opus-5-5"), {4, 5, 8, 0.20, 20}},
        {QStringLiteral("claude-opus-5"), {5, 6.25, 10, 0.50, 25}},
        {QStringLiteral("claude-opus-4-8"), {5, 6.25, 10, 0.50, 25}},
        {QStringLiteral("claude-sonnet-5-6"), {2, 2.50, 4, 0.10, 10}},
        {QStringLiteral("claude-sonnet-5-5"), {2, 2.50, 4, 0.10, 10}},
        {QStringLiteral("claude-sonnet-5"), {2, 2.50, 4, 0.20, 10}},
        {QStringLiteral("claude-haiku-5-5"), {0.10, 0.125, 0.20, 0.01, 0.50}},
    };
    const auto it = table.constFind(model);
    if (it == table.constEnd())
        return {};
    Rates found = *it;
    if (model == u"claude-haiku-5-5" && promptTokens > 100000)
        found = {0.50, 0.625, 1, 0.05, 2.50};
    return found;
}

namespace {

Spent one(const QJsonObject &usage, const QString &model)
{
    const qint64 fresh = usage.value(QStringLiteral("input_tokens")).toInteger();
    const qint64 written = usage.value(QStringLiteral("cache_creation_input_tokens")).toInteger();
    const qint64 read = usage.value(QStringLiteral("cache_read_input_tokens")).toInteger();
    const qint64 longWritten = qMin(written, usage.value(QStringLiteral("cache_creation")).toObject()
                                                 .value(QStringLiteral("ephemeral_1h_input_tokens")).toInteger());
    Spent spent;
    spent.input = fresh + written + read;
    spent.cacheRead = read;
    spent.output = usage.value(QStringLiteral("output_tokens")).toInteger();
    if (const std::optional<Rates> r = rates(model, spent.input)) {
        spent.dollars = (fresh * r->input + (written - longWritten) * r->cacheWrite + longWritten * r->cacheWriteLong + read * r->cacheRead
                         + spent.output * r->output)
                        / 1e6;
    } else if (!spent.isEmpty()) {
        spent.priced = false;
    }
    return spent;
}

} // namespace

Spent of(const QJsonObject &usage, const QString &model)
{
    Spent total;
    bool answered = false; // iterations에 답 자체도 들어 있다
    for (const QJsonValue &value : usage.value(QStringLiteral("iterations")).toArray()) {
        const QJsonObject iteration = value.toObject();
        answered = answered || iteration.value(QStringLiteral("type")).toString() != u"compaction";
        total += one(iteration, iteration.value(QStringLiteral("model")).toString(model));
    }
    if (!answered)
        total += one(usage, model);
    return total;
}

QString money(double dollars)
{
    if (dollars > 0 && dollars < 0.0001)
        return QStringLiteral("<$0.0001");
    // 1달러가 안 되면 자세히 (질문 하나가 1센트에 못 미칠 때가 많다)
    return u'$' + QString::number(dollars, 'f', dollars > 0 && dollars < 1 ? 4 : 2);
}

} // namespace AiCost

namespace {

constexpr int kKeepDays = 400;

QString &defaultPath()
{
    static QString path;
    return path;
}

} // namespace

AiUsageStore::AiUsageStore()
    : AiUsageStore(defaultPath().isEmpty()
                       ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/ai-usage.json")
                       : defaultPath())
{
}

AiUsageStore::AiUsageStore(const QString &path)
    : m_path(path)
{
}

void AiUsageStore::setDefaultPath(const QString &path)
{
    defaultPath() = path;
}

QJsonObject AiUsageStore::read() const
{
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("days")).toObject();
}

void AiUsageStore::add(const QString &model, const AiCost::Spent &spent, const QDate &day) const
{
    if (spent.isEmpty())
        return;
    QJsonObject days = read();
    const QString key = day.toString(Qt::ISODate);
    QJsonObject models = days.value(key).toObject();
    const QJsonObject before = models.value(model).toObject();
    AiCost::Spent sum = AiCost::Spent::fromJson(before);
    sum += spent;
    QJsonObject line = sum.toJson();
    line.insert(QStringLiteral("requests"), before.value(QStringLiteral("requests")).toInt() + 1);
    models.insert(model, line);
    days.insert(key, models);
    const QString oldest = day.addDays(-kKeepDays).toString(Qt::ISODate); // ISO 날짜는 글자 순서가 날짜 순서다
    for (auto it = days.begin(); it != days.end();)
        it = it.key() < oldest ? days.erase(it) : it + 1;

    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly))
        return; // 기록하지 못해도 AI는 쓸 수 있어야 한다
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("days"), days}}).toJson(QJsonDocument::Compact));
    file.commit();
}

QList<AiUsageStore::Line> AiUsageStore::month(const QDate &day) const
{
    const QString prefix = day.toString(QStringLiteral("yyyy-MM-"));
    QMap<QString, Line> lines;
    const QJsonObject days = read();
    for (auto it = days.begin(); it != days.end(); ++it) {
        if (!it.key().startsWith(prefix))
            continue;
        const QJsonObject models = it.value().toObject();
        for (auto m = models.begin(); m != models.end(); ++m) {
            Line &line = lines[m.key()];
            line.model = m.key();
            line.requests += m.value().toObject().value(QStringLiteral("requests")).toInt();
            line.spent += AiCost::Spent::fromJson(m.value().toObject());
        }
    }
    QList<Line> list = lines.values();
    std::stable_sort(list.begin(), list.end(), [](const Line &a, const Line &b) { return a.spent.dollars > b.spent.dollars; });
    return list;
}

double AiUsageStore::monthDollars(const QDate &day) const
{
    double sum = 0;
    for (const Line &line : month(day))
        sum += line.spent.dollars;
    return sum;
}
