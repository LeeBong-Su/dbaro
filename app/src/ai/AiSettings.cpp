#include "AiSettings.h"

#include "core/SecretStore.h"
#include "core/SensitiveData.h"

#include <QSettings>

namespace {
// 자격 증명 관리자 항목: "DBaro/connection/ai-anthropic" (연결 비밀번호와 같은 저장소 API를 쓴다)
const auto kSecretId = QStringLiteral("ai-anthropic");
// 전송 안내(AiPanel::ensureReady)에 보내는 것이 늘면 올린다: 예전 안내에 동의한 사용자에게 다시 묻는다.
// 2: DB 상태(진단 도구), 에디터 안 AI가 보내는 앞뒤 글. 3: 메모, 이어 가는 저장한 대화. 4: 결과 창의 결과 (AI로 분석)
constexpr int kConsentVersion = 4;
} // namespace

AiSettings AiSettings::load()
{
    QSettings s;
    AiSettings a;
    a.model = s.value(QStringLiteral("ai/model"), a.model).toString();
    a.effort = s.value(QStringLiteral("ai/effort"), a.effort).toString();
    a.baseUrl = s.value(QStringLiteral("ai/baseUrl"), a.baseUrl).toString();
    a.sendRows = s.value(QStringLiteral("ai/sendRows"), a.sendRows).toBool();
    a.maxRows = qBound(1, s.value(QStringLiteral("ai/maxRows"), a.maxRows).toInt(), 1000);
    a.askBeforeQuery = s.value(QStringLiteral("ai/askBeforeQuery"), a.askBeforeQuery).toBool();
    a.maskPersonal = s.value(QStringLiteral("ai/maskPersonal"), a.maskPersonal).toBool();
    a.sensitiveColumns = s.contains(QStringLiteral("ai/sensitiveColumns")) ? s.value(QStringLiteral("ai/sensitiveColumns")).toStringList()
                                                                           : SensitiveData::defaultPatterns();
    a.questionLimit = qMax(0.0, s.value(QStringLiteral("ai/questionLimit"), a.questionLimit).toDouble());
    a.monthLimit = qMax(0.0, s.value(QStringLiteral("ai/monthLimit"), a.monthLimit).toDouble());
    a.saveChats = s.value(QStringLiteral("ai/saveChats"), a.saveChats).toBool();
    a.consented = s.value(QStringLiteral("ai/consentVersion"), 0).toInt() >= kConsentVersion;
    return a;
}

void AiSettings::save() const
{
    QSettings s;
    s.setValue(QStringLiteral("ai/model"), model);
    s.setValue(QStringLiteral("ai/effort"), effort);
    s.setValue(QStringLiteral("ai/baseUrl"), baseUrl);
    s.setValue(QStringLiteral("ai/sendRows"), sendRows);
    s.setValue(QStringLiteral("ai/maxRows"), maxRows);
    s.setValue(QStringLiteral("ai/askBeforeQuery"), askBeforeQuery);
    s.setValue(QStringLiteral("ai/maskPersonal"), maskPersonal);
    // 기본 목록 그대로면 적지 않는다: 새 버전이 목록을 늘리면 그것을 쓴다
    if (sensitiveColumns.isEmpty() || sensitiveColumns == SensitiveData::defaultPatterns())
        s.remove(QStringLiteral("ai/sensitiveColumns"));
    else
        s.setValue(QStringLiteral("ai/sensitiveColumns"), sensitiveColumns);
    s.setValue(QStringLiteral("ai/questionLimit"), questionLimit);
    s.setValue(QStringLiteral("ai/monthLimit"), monthLimit);
    s.setValue(QStringLiteral("ai/saveChats"), saveChats);
    s.setValue(QStringLiteral("ai/consentVersion"), consented ? kConsentVersion : 0);
}

QString AiSettings::apiKey()
{
    if (SecretStore::isSupported()) {
        if (const std::optional<QString> stored = SecretStore::loadPassword(kSecretId); stored && !stored->isEmpty())
            return *stored;
    }
    return qEnvironmentVariable("ANTHROPIC_API_KEY");
}

bool AiSettings::hasStoredApiKey()
{
    return SecretStore::isSupported() && SecretStore::hasPassword(kSecretId);
}

bool AiSettings::saveApiKey(const QString &key, QString *error)
{
    if (!SecretStore::isSupported()) {
        if (error)
            *error = QStringLiteral("No secure storage on this system. Set ANTHROPIC_API_KEY instead.");
        return false;
    }
    return SecretStore::savePassword(kSecretId, QStringLiteral("anthropic-api-key"), key.trimmed(), error);
}

void AiSettings::removeApiKey()
{
    if (SecretStore::isSupported())
        SecretStore::removePassword(kSecretId);
}

QList<QPair<QString, QString>> AiSettings::models()
{
    return {
        {QStringLiteral("claude-opus-5-6"), QStringLiteral("Claude Opus 5.6 (recommended)")},
        {QStringLiteral("claude-sonnet-5-6"), QStringLiteral("Claude Sonnet 5.6 (faster, half the price)")},
        {QStringLiteral("claude-haiku-5-5"), QStringLiteral("Claude Haiku 5.5 (fastest, cheapest)")},
        // Opus 5.6은 API가 데이터를 30일 보관해야 쓸 수 있다: 보관하지 않게 계약한 조직은 5.5를 쓴다
        {QStringLiteral("claude-opus-5-5"), QStringLiteral("Claude Opus 5.5 (previous)")},
        {QStringLiteral("claude-sonnet-5-5"), QStringLiteral("Claude Sonnet 5.5 (previous)")},
    };
}

QString AiSettings::modelName(const QString &id)
{
    // "Claude Opus 5.5 (recommended)" → "Claude Opus 5.5". 모르는 id(게이트웨이 모델 등)는 그대로
    for (const auto &[model, name] : models()) {
        if (model == id)
            return name.section(QStringLiteral(" ("), 0, 0);
    }
    return id;
}

QStringList AiSettings::efforts()
{
    return {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"), QStringLiteral("xhigh"), QStringLiteral("max")};
}

ClaudeConfig AiSettings::config() const
{
    ClaudeConfig c;
    c.apiKey = apiKey();
    c.baseUrl = baseUrl.trimmed().isEmpty() ? QStringLiteral("https://api.anthropic.com") : baseUrl.trimmed();
    c.model = model;
    c.effort = effort;
    c.questionLimit = questionLimit;
    c.monthLimit = monthLimit;
    return c;
}
