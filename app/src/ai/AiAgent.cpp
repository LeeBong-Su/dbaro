#include "AiAgent.h"

#include <QJsonDocument>
#include <QPointer>
#include <QSet>

namespace {

// 질문 한도의 이만큼을 쓰면 모델에게 마무리하라고 알린다
constexpr double kNearLimit = 0.7;

// 거절하면 서버가 다른 모델로 이어 답할 수 있는 모델 (fallbacks)
bool hasServerFallback(const QString &model)
{
    static const QSet<QString> models{QStringLiteral("claude-opus-5-6"), QStringLiteral("claude-sonnet-5-6"), QStringLiteral("claude-opus-5-5"),
                                      QStringLiteral("claude-sonnet-5-5")};
    return models.contains(model);
}

QJsonObject toolResult(const QString &id, const QString &text, bool isError)
{
    QJsonObject result{{QStringLiteral("type"), QStringLiteral("tool_result")},
                       {QStringLiteral("tool_use_id"), id},
                       {QStringLiteral("content"), text.isEmpty() ? QStringLiteral("(empty)") : text}};
    if (isError)
        result.insert(QStringLiteral("is_error"), true);
    return result;
}

bool hasQuestion(const QJsonObject &message)
{
    if (message.value(QStringLiteral("role")).toString() != u"user")
        return false;
    for (const QJsonValue &block : message.value(QStringLiteral("content")).toArray()) {
        if (block.toObject().value(QStringLiteral("type")).toString() == u"text")
            return true;
    }
    return false;
}

bool hasCompaction(const QJsonArray &messages)
{
    for (const QJsonValue &message : messages) {
        for (const QJsonValue &block : message.toObject().value(QStringLiteral("content")).toArray()) {
            if (block.toObject().value(QStringLiteral("type")).toString() == u"compaction")
                return true;
        }
    }
    return false;
}

} // namespace

AiAgent::AiAgent(QObject *parent)
    : QObject(parent)
{
    m_client = new ClaudeClient(this);
    connect(m_client, &ClaudeClient::blockStarted, this, [this](int, const QString &type, const QJsonObject &block) {
        emit blockStarted(type);
        if (type == u"fallback") {
            emit fallbackUsed(block.value(QStringLiteral("from")).toObject().value(QStringLiteral("model")).toString(),
                              block.value(QStringLiteral("to")).toObject().value(QStringLiteral("model")).toString());
        } else if (type == u"tool_use") {
            emit status(tr("Preparing %1...").arg(block.value(QStringLiteral("name")).toString()));
        } else if (type == u"thinking") {
            emit status(tr("Thinking..."));
        } else if (type == u"text") {
            emit status(tr("Writing..."));
        } else if (type == u"compaction") {
            emit status(tr("Summarizing the earlier conversation..."));
        }
    });
    connect(m_client, &ClaudeClient::textDelta, this, [this](int, const QString &text) { emit textDelta(text); });
    connect(m_client, &ClaudeClient::thinkingDelta, this, [this](int, const QString &text) { emit thinkingDelta(text); });
    connect(m_client, &ClaudeClient::finished, this, &AiAgent::onMessage);
    connect(m_client, &ClaudeClient::failed, this, &AiAgent::onFailed);
    connect(m_client, &ClaudeClient::retrying, this, [this](int attempt, int delayMs, const QString &reason) {
        emit status(tr("Retrying in %1 s (%2): %3").arg(qMax(1, delayMs / 1000)).arg(attempt).arg(reason.left(120)));
    });
}

void AiAgent::ask(const QString &text, const QString &context)
{
    if (m_running || text.trimmed().isEmpty())
        return;
    m_questionSpent = {};
    m_toldLimit = false;
    if (const QString reason = monthLimitReached(); !reason.isEmpty()) {
        emit finished(QStringLiteral("not_sent"), reason);
        return;
    }
    QJsonArray content = m_pendingResults; // 답하지 못한 도구 호출의 결과가 먼저 와야 한다
    m_pendingResults = QJsonArray();
    if (!context.trimmed().isEmpty())
        content.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), context}});
    content.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), text}});
    m_messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), content}});
    m_rounds = 0;
    m_running = true;
    send();
}

void AiAgent::stop()
{
    if (!m_running)
        return;
    ++m_generation;
    if (m_client->isBusy())
        addUsage(m_client->partialUsage(), m_client->partialModel()); // 여기까지 받은 것도 값을 낸다
    m_client->abort();
    // 실행하던 도구의 결과는 버리고, 답하지 못한 호출은 다음 질문 앞에 오류로 둔다
    QList<QJsonObject> unanswered;
    QSet<QString> answered;
    for (const QJsonValue &result : std::as_const(m_toolResults))
        answered.insert(result.toObject().value(QStringLiteral("tool_use_id")).toString());
    const QJsonObject last = m_messages.isEmpty() ? QJsonObject() : m_messages.last().toObject();
    if (last.value(QStringLiteral("role")).toString() == u"assistant") {
        // 결과를 아직 붙이지 않은 tool_use 전부
        unanswered.clear();
        for (const QJsonValue &block : last.value(QStringLiteral("content")).toArray()) {
            const QJsonObject b = block.toObject();
            if (b.value(QStringLiteral("type")).toString() == u"tool_use")
                unanswered.append(b);
        }
        QJsonArray kept;
        for (const QJsonValue &result : std::as_const(m_toolResults))
            kept.append(result);
        m_pendingResults = kept;
        for (const QJsonObject &block : std::as_const(unanswered)) {
            const QString id = block.value(QStringLiteral("id")).toString();
            if (!answered.contains(id))
                m_pendingResults.append(toolResult(id, tr("Not run: the user stopped the response."), true));
        }
    }
    m_toolQueue.clear();
    m_toolResults = QJsonArray();
    finish(QStringLiteral("stopped"));
}

void AiAgent::reset()
{
    stop();
    m_questionSpent = {};
    m_messages = QJsonArray();
    m_pendingResults = QJsonArray();
    m_contextTokens = 0;
    m_compactionOff = false;
}

void AiAgent::restore(const QJsonArray &messages, const QJsonArray &pendingResults)
{
    reset();
    m_messages = messages;
    m_pendingResults = pendingResults;
    // 크기는 다음 응답이 알려 준다. 그 전에는 UTF-8 3바이트를 한 토큰으로 어림한다
    m_contextTokens = QJsonDocument(messages).toJson(QJsonDocument::Compact).size() / 3;
}

int AiAgent::compactionTrigger(const QString &model)
{
    // 서버의 기본값은 15만 토큰이다. Haiku 5.5는 입력이 10만 토큰을 넘으면 값이 다섯 배라 그 앞에서 줄인다
    if (hasServerFallback(model)) // Opus·Sonnet 5.5, 5.6
        return 150000;
    if (model == u"claude-haiku-5-5")
        return 90000;
    return 0;
}

QJsonObject AiAgent::buildRequest(QStringList *betas) const
{
    const bool official = m_config.isOfficialEndpoint();
    QJsonArray tools;
    for (const QJsonValue &value : m_tools) {
        QJsonObject tool = value.toObject();
        // 스트리밍 + 직접 만든 도구: 입력을 버퍼링 없이 받는다 (게이트웨이는 이 필드를 거부할 수 있어 공식 API에서만)
        if (official)
            tool.insert(QStringLiteral("eager_input_streaming"), true);
        tools.append(tool);
    }
    QJsonObject outputConfig{{QStringLiteral("effort"), m_config.effort}};
    if (!m_outputSchema.isEmpty())
        outputConfig.insert(QStringLiteral("format"),
                            QJsonObject{{QStringLiteral("type"), QStringLiteral("json_schema")}, {QStringLiteral("schema"), m_outputSchema}});
    QJsonObject body{
        {QStringLiteral("model"), m_config.model},
        {QStringLiteral("max_tokens"), m_config.maxTokens},
        {QStringLiteral("system"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("text"), m_system}}}},
        {QStringLiteral("messages"), m_messages},
        {QStringLiteral("thinking"), QJsonObject{{QStringLiteral("type"), QStringLiteral("adaptive")}, {QStringLiteral("display"), QStringLiteral("summarized")}}},
        {QStringLiteral("output_config"), outputConfig},
        // 도구 루프는 같은 앞부분을 계속 보내므로 자동 캐시 (마지막 캐시 가능 블록에 붙는다)
        {QStringLiteral("cache_control"), QJsonObject{{QStringLiteral("type"), QStringLiteral("ephemeral")}}},
    };
    if (!tools.isEmpty())
        body.insert(QStringLiteral("tools"), tools);
    // 안전 분류기가 거절하면 서버가 알맞은 다른 모델로 이어서 답한다 (Opus·Sonnet, 공식 API)
    if (official && hasServerFallback(m_config.model)) {
        body.insert(QStringLiteral("fallbacks"), QStringLiteral("default"));
        betas->append(QStringLiteral("server-side-fallback-2026-07-01"));
    }
    // 긴 대화는 서버가 앞부분을 요약하게 한다. compaction 블록이 든 대화는 이 설정 없이 보낼 수 없다 (도중에 모델이나 주소를 바꿨어도)
    const bool summarized = hasCompaction(m_messages);
    const int known = official ? compactionTrigger(m_config.model) : 0;
    const int trigger = known == 0 && summarized ? 150000 : known;
    if (summarized || (trigger > 0 && !m_compactionOff && m_contextTokens > trigger / 2)) {
        const QJsonObject edit{
            {QStringLiteral("type"), QStringLiteral("compact_20260112")},
            {QStringLiteral("trigger"), QJsonObject{{QStringLiteral("type"), QStringLiteral("input_tokens")}, {QStringLiteral("value"), trigger}}},
            // 도구가 있으면 요약하다 도구를 부르고 요약을 남기지 못할 수 있어, 부르지 말라고 지시한다 (API 문서)
            {QStringLiteral("instructions"),
             QStringLiteral("Summarize this conversation between a user and a database assistant so that the assistant can go on without the "
                            "earlier messages. Do not call any tools; write only the summary, in the language the user writes in. Keep: what "
                            "the user asked for and decided, the notes and preferences they gave, exact names of the schemas, tables, columns, "
                            "keys and indexes that matter and what they mean, the current version of every SQL statement still being worked "
                            "on (in full), findings with their numbers, and what is still open. Leave out rows of query results.")}};
        body.insert(QStringLiteral("context_management"), QJsonObject{{QStringLiteral("edits"), QJsonArray{edit}}});
        betas->append(QStringLiteral("compact-2026-01-12"));
    }
    return body;
}

QString AiAgent::lastText() const
{
    for (qsizetype i = m_messages.size() - 1; i >= 0; --i) {
        const QJsonObject message = m_messages.at(i).toObject();
        if (message.value(QStringLiteral("role")).toString() != u"assistant")
            continue;
        QString text;
        for (const QJsonValue &block : message.value(QStringLiteral("content")).toArray()) {
            if (block.toObject().value(QStringLiteral("type")).toString() == u"text")
                text += block.toObject().value(QStringLiteral("text")).toString();
        }
        return text;
    }
    return {};
}

void AiAgent::send()
{
    QStringList betas;
    m_lastRequest = buildRequest(&betas);
    emit status(tr("Waiting for %1...").arg(m_config.model));
    m_client->send(m_config, m_lastRequest, betas);
}

void AiAgent::onFailed(const QString &message, int httpStatus)
{
    if (!m_running)
        return;
    if (httpStatus == 400 && m_lastRequest.contains(QStringLiteral("context_management")) && !hasCompaction(m_messages)) {
        // 압축을 받지 않는 요청이었을 수 있다: 빼고 한 번 다시 보낸다. 다른 이유였으면 같은 오류가 다시 온다
        m_compactionOff = true;
        send();
        return;
    }
    addUsage(m_client->partialUsage(), m_client->partialModel()); // 받다가 끊겼으면 거기까지
    m_running = false;
    emit failed(message);
}

void AiAgent::addUsage(const QJsonObject &usage, const QString &model)
{
    if (usage.isEmpty())
        return;
    const QString used = model.isEmpty() ? m_config.model : model;
    const AiCost::Spent cost = AiCost::of(usage, used);
    m_questionSpent += cost;
    AiUsageStore().add(used, cost);
    emit spent(cost, used);
}

QString AiAgent::monthLimitReached() const
{
    if (m_config.monthLimit <= 0)
        return {};
    const double used = AiUsageStore().monthDollars();
    return used < m_config.monthLimit ? QString()
                                      : tr("The monthly AI limit is reached: %1 of %2 used this month. You can raise it in Settings.")
                                            .arg(AiCost::money(used), AiCost::money(m_config.monthLimit));
}

QString AiAgent::questionLimitReached() const
{
    if (m_config.questionLimit <= 0 || m_questionSpent.dollars < m_config.questionLimit)
        return {};
    return tr("Stopped: this question has used %1, your limit for one question is %2 (Settings). Ask again to continue.")
        .arg(AiCost::money(m_questionSpent.dollars), AiCost::money(m_config.questionLimit));
}

void AiAgent::onMessage(const QJsonObject &message)
{
    if (!m_running)
        return;
    const QJsonObject used = message.value(QStringLiteral("usage")).toObject();
    m_contextTokens = used.value(QStringLiteral("input_tokens")).toInteger() + used.value(QStringLiteral("cache_read_input_tokens")).toInteger()
                      + used.value(QStringLiteral("cache_creation_input_tokens")).toInteger() + used.value(QStringLiteral("output_tokens")).toInteger();
    addUsage(used, message.value(QStringLiteral("model")).toString());
    const QString stopReason = message.value(QStringLiteral("stop_reason")).toString();
    const QJsonArray content = message.value(QStringLiteral("content")).toArray();

    if (stopReason == u"refusal") {
        const QJsonObject details = message.value(QStringLiteral("stop_details")).toObject();
        const QString category = details.value(QStringLiteral("category")).toString();
        dropTurn();
        finish(stopReason, category.isEmpty() ? tr("The model declined to answer.")
                                              : tr("The model declined to answer (%1).").arg(category));
        return;
    }

    // 대체 모델로 넘어갔으면 마지막 fallback 블록 앞의 thinking·tool_use는 돌려보내지 않는다 (블록 자체는 그 자리에)
    int lastFallback = -1;
    for (int i = 0; i < content.size(); ++i) {
        if (content.at(i).toObject().value(QStringLiteral("type")).toString() == u"fallback")
            lastFallback = i;
    }
    QJsonArray echo;
    QList<QJsonObject> toolUses;
    for (int i = 0; i < content.size(); ++i) {
        QJsonObject block = content.at(i).toObject();
        const QString type = block.value(QStringLiteral("type")).toString();
        if (i < lastFallback && (type == u"thinking" || type == u"redacted_thinking" || type == u"tool_use"))
            continue;
        if (type == u"text" && block.value(QStringLiteral("text")).toString().isEmpty())
            continue; // 빈 text 블록은 요청에 넣을 수 없다
        if (type == u"compaction") {
            // 요약하지 못했으면(내용이 null) 앞의 대화를 그대로 쓴다: 블록은 남길 것이 없다
            if (block.value(QStringLiteral("content")).toString().isEmpty())
                continue;
            emit compacted();
        }
        if (type == u"tool_use") {
            toolUses.append(block); // _invalidInput은 도구 실행 때 본다
            block.remove(QStringLiteral("_invalidInput"));
        }
        echo.append(block);
    }
    if (!echo.isEmpty())
        m_messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), echo}});

    if (stopReason == u"tool_use" && !toolUses.isEmpty()) {
        if (m_rounds >= m_maxRounds) {
            leaveUnanswered(toolUses, tr("Not run: the assistant used too many tools in one answer."));
            finish(QStringLiteral("max_rounds"), tr("Stopped after %n tool round(s). Ask again to continue.", nullptr, m_maxRounds));
            return;
        }
        QString limit = questionLimitReached();
        if (limit.isEmpty())
            limit = monthLimitReached();
        if (!limit.isEmpty()) {
            leaveUnanswered(toolUses, QStringLiteral("Not run: the user's spending limit was reached."));
            finish(QStringLiteral("cost_limit"), limit);
            return;
        }
        ++m_rounds;
        m_toolQueue = toolUses;
        m_toolResults = QJsonArray();
        runNextTool();
        return;
    }
    if (!toolUses.isEmpty())
        leaveUnanswered(toolUses, tr("Not run: the response ended (%1).").arg(stopReason));
    if (stopReason == u"max_tokens")
        finish(stopReason, tr("The answer reached the length limit and was cut off."));
    else
        finish(stopReason);
}

void AiAgent::runNextTool()
{
    if (m_toolQueue.isEmpty()) {
        if (!m_toldLimit && m_config.questionLimit > 0 && m_questionSpent.dollars >= m_config.questionLimit * kNearLimit && !m_toolResults.isEmpty()) {
            // 갑자기 끊기지 않게: 마지막 도구 결과 끝에 붙여 알린다 (이미 보낸 앞부분은 그대로라 캐시가 맞는다)
            m_toldLimit = true;
            QJsonObject last = m_toolResults.last().toObject();
            last.insert(QStringLiteral("content"),
                        last.value(QStringLiteral("content")).toString()
                            + QStringLiteral("\n\n[From DBaro: this question is close to the user's spending limit. Do not start new work: answer "
                                             "now with what you have, and say what you did not check.]"));
            m_toolResults[m_toolResults.size() - 1] = last;
        }
        m_messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), m_toolResults}});
        m_toolResults = QJsonArray();
        send();
        return;
    }
    const QJsonObject block = m_toolQueue.takeFirst();
    const QString id = block.value(QStringLiteral("id")).toString();
    const QString name = block.value(QStringLiteral("name")).toString();
    const QJsonObject input = block.value(QStringLiteral("input")).toObject();
    emit toolStarted(id, name, input);
    if (block.contains(QStringLiteral("_invalidInput"))) {
        // 입력을 끝까지 받지 못했거나 JSON이 아니다: 실행하지 않고 그대로 알려 다시 쓰게 한다
        const QString text = QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("INVALID_JSON"), block.value(QStringLiteral("_invalidInput")).toString()}})
                                                   .toJson(QJsonDocument::Compact));
        m_toolResults.append(toolResult(id, text, true));
        emit toolFinished(id, name, text, true);
        QMetaObject::invokeMethod(this, &AiAgent::runNextTool, Qt::QueuedConnection);
        return;
    }
    emit status(tr("Running %1...").arg(name));
    const quint64 generation = m_generation;
    QPointer<AiAgent> self(this);
    auto done = [self, generation, id, name](const QString &result, bool isError) {
        if (!self || generation != self->m_generation || !self->m_running)
            return;
        self->m_toolResults.append(toolResult(id, result, isError));
        emit self->toolFinished(id, name, result, isError);
        QMetaObject::invokeMethod(self, &AiAgent::runNextTool, Qt::QueuedConnection);
    };
    if (m_handler)
        m_handler(name, input, done);
    else
        done(tr("No tools are available."), true);
}

void AiAgent::dropTurn()
{
    // 마지막 질문(글이 있는 user 메시지)부터 끝까지 지운다: 거절된 차례를 남기지 않는다
    for (qsizetype i = m_messages.size() - 1; i >= 0; --i) {
        const QJsonObject question = m_messages.at(i).toObject();
        if (hasQuestion(question)) {
            // 그 질문 앞에 붙였던 이전 도구 결과는 다음 질문에 다시 붙인다 (앞 차례의 tool_use에 답해야 한다)
            QJsonArray carried;
            for (const QJsonValue &block : question.value(QStringLiteral("content")).toArray()) {
                if (block.toObject().value(QStringLiteral("type")).toString() == u"tool_result")
                    carried.append(block);
            }
            for (const QJsonValue &block : std::as_const(m_pendingResults))
                carried.append(block);
            m_pendingResults = carried;
            while (m_messages.size() > i)
                m_messages.removeLast();
            return;
        }
    }
}

void AiAgent::leaveUnanswered(const QList<QJsonObject> &toolUses, const QString &reason)
{
    for (const QJsonObject &block : toolUses)
        m_pendingResults.append(toolResult(block.value(QStringLiteral("id")).toString(), reason, true));
}

void AiAgent::finish(const QString &stopReason, const QString &note)
{
    m_running = false;
    emit status(QString());
    emit finished(stopReason, note);
}
