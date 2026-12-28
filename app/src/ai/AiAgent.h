#pragma once

#include "AiUsage.h"
#include "ClaudeClient.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include <functional>

// 도구를 쓰는 대화 하나 (Messages API 수동 루프).
// ask → 응답을 받아 대화에 그대로 붙이고(thinking 블록·signature·fallback 블록을 바꾸지 않는다),
// stop_reason이 tool_use면 도구를 차례로 실행해 결과를 한 user 메시지로 돌려보내고 다시 묻는다.
// - 대체 모델로 넘어간 응답(fallback 블록)은 마지막 fallback 앞의 thinking·tool_use 블록을 빼고 붙인다 (API 규칙)
// - refusal이면 그 질문 차례를 대화에서 지운다. max_tokens·멈춤·도구 횟수 초과로 답하지 못한 tool_use에는
//   다음 질문 앞에 오류 결과를 붙여 대화가 어긋나지 않게 한다
// - 도구 입력이 올바른 JSON이 아니면 도구를 실행하지 않고 INVALID_JSON 오류를 돌려준다
// - 대화가 길어지면 서버 압축(compaction, 공식 API)을 켠다: 서버가 앞부분을 요약해 compaction 블록으로 돌려주고, 다음부터는
//   그 앞을 읽지 않는다. 베타라서 짧은 대화에는 넣지 않고, 압축을 넣은 요청이 400이면 끄고 한 번 다시 보낸다
// - 쓴 토큰과 금액을 응답마다 더해 AiUsageStore에 남긴다. 질문 하나의 한도(ClaudeConfig::questionLimit)에 가까워지면 모델에게
//   마무리하라고 알리고, 넘으면 도구를 더 부르지 않고 멈춘다. 한 달 한도를 넘었으면 묻지 않는다
// - 시스템 프롬프트와 이미 보낸 메시지는 대화 동안 바꾸지 않는다 (캐시, thinking 서명). 바뀐 상황은 다음 질문 앞의 글로 보낸다
class AiAgent : public QObject
{
    Q_OBJECT

public:
    using ToolDone = std::function<void(const QString &result, bool isError)>;
    using ToolHandler = std::function<void(const QString &name, const QJsonObject &input, ToolDone done)>;

    explicit AiAgent(QObject *parent = nullptr);

    void setConfig(const ClaudeConfig &config) { m_config = config; }
    ClaudeConfig config() const { return m_config; }
    void setSystemPrompt(const QString &prompt) { m_system = prompt; }
    QString systemPrompt() const { return m_system; }
    void setTools(const QJsonArray &tools) { m_tools = tools; }
    void setToolHandler(ToolHandler handler) { m_handler = std::move(handler); }
    void setMaxToolRounds(int rounds) { m_maxRounds = rounds; }
    // 구조화 출력: 답의 글이 이 JSON 스키마를 따른다 (output_config.format). 빈 값이면 보통 글
    void setOutputFormat(const QJsonObject &schema) { m_outputSchema = schema; }

    // context: 질문 앞에 따로 붙이는 글 (지금 스키마, 메모처럼 사용자가 친 것이 아닌 글). 없으면 질문만
    // 한 달 한도를 넘었으면 보내지 않고 finished("not_sent", 까닭) (대화는 그대로다)
    void ask(const QString &text, const QString &context = {});
    void stop();
    void reset(); // 새 대화
    // 저장해 둔 대화를 이어 간다 (AiChatStore). 하던 일은 멈춘다
    void restore(const QJsonArray &messages, const QJsonArray &pendingResults);
    bool isRunning() const { return m_running; }
    QJsonArray messages() const { return m_messages; }
    QJsonArray pendingResults() const { return m_pendingResults; }
    QString lastText() const; // 마지막 assistant 메시지의 글 (text 블록들을 이은 것)
    QJsonObject lastRequest() const { return m_lastRequest; }
    AiCost::Spent questionSpent() const { return m_questionSpent; } // 마지막 질문에 쓴 것
    // 지금 대화로 보낼 요청 본문과 anthropic-beta 값 (stream은 ClaudeClient가 넣는다)
    QJsonObject buildRequest(QStringList *betas) const;
    // 이 모델에서 서버 압축을 시작하는 입력 토큰 수. 압축을 쓰지 않는 모델이면 0
    static int compactionTrigger(const QString &model);

signals:
    void blockStarted(const QString &type); // text, thinking, tool_use, fallback ...
    void textDelta(const QString &text);
    void thinkingDelta(const QString &text);
    void toolStarted(const QString &id, const QString &name, const QJsonObject &input);
    void toolFinished(const QString &id, const QString &name, const QString &result, bool isError);
    void finished(const QString &stopReason, const QString &note); // 이 질문 차례가 끝남
    void failed(const QString &message);
    void status(const QString &text);
    void spent(const AiCost::Spent &spent, const QString &model); // 응답 하나에 든 토큰과 금액 (멈춘 응답은 어림)
    void fallbackUsed(const QString &fromModel, const QString &toModel);
    void compacted(); // 서버가 앞의 대화를 요약했다 (요약이 있는 compaction 블록을 받았다)

private:
    void send();
    void onMessage(const QJsonObject &message);
    void onFailed(const QString &message, int httpStatus);
    void runNextTool();
    void addUsage(const QJsonObject &usage, const QString &model);
    QString monthLimitReached() const;    // 한 달 한도를 넘었으면 사용자에게 보일 글
    QString questionLimitReached() const; // 질문 하나의 한도
    void dropTurn(); // 마지막 질문 차례를 지운다 (refusal)
    void leaveUnanswered(const QList<QJsonObject> &toolUses, const QString &reason);
    void finish(const QString &stopReason, const QString &note = {});

    ClaudeClient *m_client = nullptr;
    ClaudeConfig m_config;
    QString m_system;
    QJsonArray m_tools;
    ToolHandler m_handler;
    int m_maxRounds = 30;
    QJsonObject m_outputSchema;

    QJsonArray m_messages;
    QJsonArray m_pendingResults; // 다음 질문 앞에 붙일 tool_result (답하지 못한 tool_use)
    QList<QJsonObject> m_toolQueue;
    QJsonArray m_toolResults;
    int m_rounds = 0;
    bool m_running = false;
    AiCost::Spent m_questionSpent;
    bool m_toldLimit = false; // 이 질문에서 한도에 가까워졌다고 모델에게 알렸다
    quint64 m_generation = 0; // stop·reset 뒤에 늦게 온 도구 결과를 버린다
    QJsonObject m_lastRequest;
    qint64 m_contextTokens = 0;   // 지금 대화의 크기 (마지막 응답의 입력+출력, 이어 간 대화는 어림)
    bool m_compactionOff = false; // 서버가 압축 요청을 거절했다 (이 대화에서는 쓰지 않는다)
};
