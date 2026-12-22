// AI 도우미: Claude Messages API 스트리밍(SSE) 받기, 도구 루프, 대화 이어 붙이기 규칙, 읽기 전용 검사.
// 이 PC 안의 가짜 API 서버(QTcpServer)로 확인한다 (실제 API는 부르지 않는다).
#include "ai/AiAgent.h"
#include "ai/ClaudeClient.h"
#include "cli/McpServer.h"
#include "ui/AiDbTools.h"
#include "ui/AiDiagnostics.h"
#include "ui/AiEditBox.h"
#include "ui/SqlEditor.h"
#include "ui/Theme.h"
#include "ui/HealthCheckTab.h"
#include "ui/ClaudeCodeLauncher.h"

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTextBlock>
#include <QTcpSocket>
#include <QTimer>
#include <QtTest>

namespace {

// 가짜 /v1/messages. 받은 요청을 남기고, 넣어 둔 응답을 차례로 돌려준다.
class MockClaude : public QObject
{
public:
    struct Request
    {
        QByteArray path;
        QHash<QByteArray, QByteArray> headers; // 이름은 소문자
        QJsonObject body;
    };
    struct Response
    {
        int status = 200;
        QByteArray headers; // "name: value\r\n"...
        QByteArray body;
        int splitAt = -1; // 이 바이트에서 나눠 조금 뒤에 나머지를 보낸다 (SSE 조각 받기)
    };

    MockClaude()
    {
        m_server.listen(QHostAddress::LocalHost, 0);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { read(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    QString url() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }
    void enqueue(const Response &response) { m_responses.append(response); }
    void enqueueStream(const QByteArray &sse, int splitAt = -1) { m_responses.append({200, {}, sse, splitAt}); }

    QList<Request> requests;

private:
    void read(QTcpSocket *socket)
    {
        QByteArray &data = m_pending[socket];
        data += socket->readAll();
        const qsizetype headerEnd = data.indexOf("\r\n\r\n");
        if (headerEnd < 0)
            return;
        Request request;
        const QList<QByteArray> lines = data.left(headerEnd).split('\n');
        request.path = lines.value(0).split(' ').value(1);
        qsizetype length = 0;
        for (qsizetype i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const qsizetype colon = line.indexOf(':');
            if (colon <= 0)
                continue;
            const QByteArray name = line.left(colon).trimmed().toLower();
            request.headers.insert(name, line.mid(colon + 1).trimmed());
            if (name == "content-length")
                length = line.mid(colon + 1).trimmed().toLongLong();
        }
        if (data.size() < headerEnd + 4 + length)
            return;
        request.body = QJsonDocument::fromJson(data.mid(headerEnd + 4, length)).object();
        m_pending.remove(socket);
        requests.append(request);

        const Response response = m_responses.isEmpty()
                                      ? Response{500, {}, R"({"type":"error","error":{"type":"api_error","message":"no scripted response"}})"}
                                      : m_responses.takeFirst();
        QByteArray head = "HTTP/1.1 " + QByteArray::number(response.status) + " Scripted\r\n";
        if (response.status == 200) {
            head += "Content-Type: text/event-stream\r\n";
        } else {
            head += "Content-Type: application/json\r\n";
            head += "Content-Length: " + QByteArray::number(response.body.size()) + "\r\n";
        }
        head += response.headers + "Connection: close\r\n\r\n";
        socket->write(head);
        if (response.splitAt > 0 && response.splitAt < response.body.size()) {
            socket->write(response.body.left(response.splitAt));
            socket->flush();
            const QByteArray rest = response.body.mid(response.splitAt);
            QTimer::singleShot(40, socket, [socket, rest] {
                socket->write(rest);
                socket->disconnectFromHost();
            });
        } else {
            socket->write(response.body);
            socket->disconnectFromHost();
        }
    }

    QTcpServer m_server;
    QList<Response> m_responses;
    QHash<QTcpSocket *, QByteArray> m_pending;
};

QByteArray sse(const QJsonObject &event)
{
    return "event: " + event.value(QStringLiteral("type")).toString().toUtf8() + "\ndata: "
           + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
}

// 스트리밍 응답 한 개를 이벤트 순서대로 만든다
class Stream
{
public:
    explicit Stream(const QString &model = QStringLiteral("claude-opus-5-5"))
    {
        m_data += sse(QJsonObject{
            {"type", "message_start"},
            {"message", QJsonObject{{"id", "msg_test"}, {"type", "message"}, {"role", "assistant"}, {"model", model},
                                    {"content", QJsonArray()}, {"stop_reason", QJsonValue::Null},
                                    {"usage", QJsonObject{{"input_tokens", 120}, {"output_tokens", 1}}}}},
        });
        m_data += sse(QJsonObject{{"type", "ping"}});
    }

    Stream &thinking(const QString &text, const QString &signature)
    {
        start(QJsonObject{{"type", "thinking"}, {"thinking", ""}});
        delta(QJsonObject{{"type", "thinking_delta"}, {"thinking", text}});
        delta(QJsonObject{{"type", "signature_delta"}, {"signature", signature}});
        return stop();
    }
    Stream &text(const QString &text)
    {
        start(QJsonObject{{"type", "text"}, {"text", ""}});
        const qsizetype half = text.size() / 2;
        delta(QJsonObject{{"type", "text_delta"}, {"text", text.left(half)}});
        delta(QJsonObject{{"type", "text_delta"}, {"text", text.mid(half)}});
        return stop();
    }
    Stream &tool(const QString &id, const QString &name, const QStringList &jsonParts)
    {
        start(QJsonObject{{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", QJsonObject()}});
        for (const QString &part : jsonParts)
            delta(QJsonObject{{"type", "input_json_delta"}, {"partial_json", part}});
        return stop();
    }
    Stream &block(const QJsonObject &block)
    {
        start(block);
        return stop();
    }
    Stream &error(const QString &type)
    {
        m_data += sse(QJsonObject{{"type", "error"}, {"error", QJsonObject{{"type", type}, {"message", "Overloaded"}}}});
        return *this;
    }
    QByteArray end(const QString &stopReason, const QJsonObject &stopDetails = {})
    {
        QJsonObject delta{{"stop_reason", stopReason}};
        if (!stopDetails.isEmpty())
            delta.insert("stop_details", stopDetails);
        m_data += sse(QJsonObject{{"type", "message_delta"}, {"delta", delta}, {"usage", QJsonObject{{"output_tokens", 42}}}});
        m_data += sse(QJsonObject{{"type", "message_stop"}});
        return m_data;
    }
    QByteArray unfinished() const { return m_data; }

private:
    void start(const QJsonObject &block)
    {
        m_data += sse(QJsonObject{{"type", "content_block_start"}, {"index", m_index}, {"content_block", block}});
    }
    void delta(const QJsonObject &delta)
    {
        m_data += sse(QJsonObject{{"type", "content_block_delta"}, {"index", m_index}, {"delta", delta}});
    }
    Stream &stop()
    {
        m_data += sse(QJsonObject{{"type", "content_block_stop"}, {"index", m_index}});
        ++m_index;
        return *this;
    }

    QByteArray m_data;
    int m_index = 0;
};

ClaudeConfig configFor(const MockClaude &mock)
{
    ClaudeConfig config;
    config.apiKey = QStringLiteral("test-key");
    config.baseUrl = mock.url();
    return config;
}

QStringList types(const QJsonArray &content)
{
    QStringList list;
    for (const QJsonValue &block : content)
        list << block.toObject().value("type").toString();
    return list;
}

QJsonArray contentOf(const QJsonArray &messages, int index)
{
    return messages.at(index).toObject().value("content").toArray();
}

} // namespace

class AiAgentTest : public QObject
{
    Q_OBJECT

private slots:
    void runsToolsAndSendsResultsTogether()
    {
        MockClaude mock;
        Stream first;
        first.thinking(QStringLiteral("Need the tables."), QStringLiteral("sig-1"))
            .text(QStringLiteral("Checking the schema."))
            .tool(QStringLiteral("toolu_1"), QStringLiteral("list_tables"), {QStringLiteral("{\"schema\":"), QStringLiteral(" \"HR\"}")})
            .tool(QStringLiteral("toolu_2"), QStringLiteral("describe_table"), {QStringLiteral("{\"table\":\"EMP\"}")});
        const QByteArray firstBody = first.end(QStringLiteral("tool_use"));
        mock.enqueueStream(firstBody, int(firstBody.size() / 2)); // 이벤트 중간에서 끊어 보낸다
        mock.enqueueStream(Stream().text(QStringLiteral("HR has 2 tables.")).end(QStringLiteral("end_turn")));

        AiAgent agent;
        agent.setConfig(configFor(mock));
        agent.setSystemPrompt(QStringLiteral("You are a DB assistant."));
        agent.setTools(AiDbTools::definitions());
        QList<QPair<QString, QJsonObject>> calls;
        agent.setToolHandler([&calls](const QString &name, const QJsonObject &input, AiAgent::ToolDone done) {
            calls.append({name, input});
            if (name == u"list_tables") // 늦게 끝나는 도구도 순서를 지킨다
                QTimer::singleShot(20, [done] { done(QStringLiteral("EMP\nDEPT"), false); });
            else
                done(QStringLiteral("EMPNO NUMBER"), false);
        });
        QString streamed;
        connect(&agent, &AiAgent::textDelta, this, [&streamed](const QString &text) { streamed += text; });
        QSignalSpy finished(&agent, &AiAgent::finished);
        QSignalSpy failed(&agent, &AiAgent::failed);

        agent.ask(QStringLiteral("What tables are in HR?"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(failed.count(), 0);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("end_turn"));
        QCOMPARE(streamed, QStringLiteral("Checking the schema.HR has 2 tables."));

        QCOMPARE(calls.size(), 2);
        QCOMPARE(calls.at(0).first, QStringLiteral("list_tables"));
        QCOMPARE(calls.at(0).second.value("schema").toString(), QStringLiteral("HR"));
        QCOMPARE(calls.at(1).first, QStringLiteral("describe_table"));
        QCOMPARE(calls.at(1).second.value("table").toString(), QStringLiteral("EMP"));

        // 요청 헤더와 본문
        QCOMPARE(mock.requests.size(), 2);
        const MockClaude::Request &request = mock.requests.first();
        QCOMPARE(request.path, QByteArray("/v1/messages"));
        QCOMPARE(request.headers.value("x-api-key"), QByteArray("test-key"));
        QCOMPARE(request.headers.value("anthropic-version"), QByteArray("2026-10-21"));
        QVERIFY(!request.headers.contains("anthropic-beta")); // 공식 API가 아니면 베타 기능을 보내지 않는다
        const QJsonObject body = request.body;
        QCOMPARE(body.value("stream").toBool(), true);
        QCOMPARE(body.value("model").toString(), QStringLiteral("claude-opus-5-5"));
        QCOMPARE(body.value("thinking").toObject().value("type").toString(), QStringLiteral("adaptive"));
        QCOMPARE(body.value("output_config").toObject().value("effort").toString(), QStringLiteral("medium"));
        QCOMPARE(body.value("cache_control").toObject().value("type").toString(), QStringLiteral("ephemeral"));
        QVERIFY(!body.contains("fallbacks"));
        QVERIFY(!body.contains("tool_choice"));
        QCOMPARE(body.value("tools").toArray().size(), AiDbTools::definitions().size());
        QVERIFY(!body.value("tools").toArray().first().toObject().contains("eager_input_streaming"));
        QCOMPARE(body.value("system").toArray().first().toObject().value("text").toString(), QStringLiteral("You are a DB assistant."));

        // 두 번째 요청: 응답을 그대로 붙이고(thinking·signature 포함) 도구 결과 둘을 한 user 메시지로
        const QJsonArray messages = mock.requests.at(1).body.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(messages.at(1).toObject().value("role").toString(), QStringLiteral("assistant"));
        const QJsonArray assistant = contentOf(messages, 1);
        QCOMPARE(types(assistant), (QStringList{"thinking", "text", "tool_use", "tool_use"}));
        QCOMPARE(assistant.at(0).toObject().value("thinking").toString(), QStringLiteral("Need the tables."));
        QCOMPARE(assistant.at(0).toObject().value("signature").toString(), QStringLiteral("sig-1"));
        QCOMPARE(assistant.at(2).toObject().value("input").toObject().value("schema").toString(), QStringLiteral("HR"));
        QVERIFY(!assistant.at(2).toObject().contains("_invalidInput"));
        const QJsonArray results = contentOf(messages, 2);
        QCOMPARE(messages.at(2).toObject().value("role").toString(), QStringLiteral("user"));
        QCOMPARE(types(results), (QStringList{"tool_result", "tool_result"}));
        QCOMPARE(results.at(0).toObject().value("tool_use_id").toString(), QStringLiteral("toolu_1"));
        QCOMPARE(results.at(0).toObject().value("content").toString(), QStringLiteral("EMP\nDEPT"));
        QCOMPARE(results.at(1).toObject().value("tool_use_id").toString(), QStringLiteral("toolu_2"));
        QVERIFY(!results.at(0).toObject().contains("is_error"));

        QCOMPARE(agent.messages().size(), 4);
        QCOMPARE(contentOf(agent.messages(), 3).first().toObject().value("text").toString(), QStringLiteral("HR has 2 tables."));
    }

    void invalidToolInputIsNotRun()
    {
        MockClaude mock;
        mock.enqueueStream(Stream()
                               .tool(QStringLiteral("toolu_9"), QStringLiteral("run_query"), {QStringLiteral("{\"sql\": \"SELECT")})
                               .end(QStringLiteral("tool_use")));
        mock.enqueueStream(Stream().text(QStringLiteral("Retrying.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(configFor(mock));
        int called = 0;
        agent.setToolHandler([&called](const QString &, const QJsonObject &, AiAgent::ToolDone done) {
            ++called;
            done(QString(), false);
        });
        QSignalSpy finished(&agent, &AiAgent::finished);
        agent.ask(QStringLiteral("Count rows"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(called, 0);
        QCOMPARE(mock.requests.size(), 2);
        const QJsonArray messages = mock.requests.at(1).body.value("messages").toArray();
        QVERIFY(!contentOf(messages, 1).first().toObject().contains("_invalidInput"));
        const QJsonObject result = contentOf(messages, 2).first().toObject();
        QCOMPARE(result.value("tool_use_id").toString(), QStringLiteral("toolu_9"));
        QCOMPARE(result.value("is_error").toBool(), true);
        QVERIFY(result.value("content").toString().contains("INVALID_JSON"));
    }

    void refusalDropsTheTurn()
    {
        MockClaude mock;
        mock.enqueueStream(Stream().text(QStringLiteral("Hello.")).end(QStringLiteral("end_turn")));
        mock.enqueueStream(Stream().text(QStringLiteral("I can")).end(QStringLiteral("refusal"), QJsonObject{{"category", "cyber"}}));
        mock.enqueueStream(Stream().text(QStringLiteral("Sure.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(configFor(mock));
        QSignalSpy finished(&agent, &AiAgent::finished);

        agent.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        agent.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.at(1).at(0).toString(), QStringLiteral("refusal"));
        QVERIFY(finished.at(1).at(1).toString().contains("cyber"));
        QCOMPARE(agent.messages().size(), 2); // q2와 거절된 답은 남지 않는다

        agent.ask(QStringLiteral("q3"));
        QVERIFY(finished.wait(10000));
        const QJsonArray messages = mock.requests.at(2).body.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        QCOMPARE(contentOf(messages, 2).first().toObject().value("text").toString(), QStringLiteral("q3"));
    }

    void unansweredToolUseGetsResultBeforeNextQuestion()
    {
        MockClaude mock;
        mock.enqueueStream(Stream()
                               .text(QStringLiteral("Let me look."))
                               .tool(QStringLiteral("toolu_a"), QStringLiteral("list_schemas"), {QStringLiteral("{}")})
                               .end(QStringLiteral("max_tokens")));
        mock.enqueueStream(Stream().text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(configFor(mock));
        int called = 0;
        agent.setToolHandler([&called](const QString &, const QJsonObject &, AiAgent::ToolDone done) {
            ++called;
            done(QString(), false);
        });
        QSignalSpy finished(&agent, &AiAgent::finished);
        agent.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("max_tokens"));
        QCOMPARE(called, 0);

        agent.ask(QStringLiteral("next"));
        QVERIFY(finished.wait(10000));
        const QJsonArray messages = mock.requests.at(1).body.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        const QJsonArray question = contentOf(messages, 2);
        QCOMPARE(types(question), (QStringList{"tool_result", "text"}));
        QCOMPARE(question.first().toObject().value("tool_use_id").toString(), QStringLiteral("toolu_a"));
        QCOMPARE(question.first().toObject().value("is_error").toBool(), true);
    }

    void stopWhileToolRuns()
    {
        MockClaude mock;
        mock.enqueueStream(Stream()
                               .tool(QStringLiteral("toolu_s"), QStringLiteral("run_query"), {QStringLiteral("{\"sql\":\"SELECT 1\"}")})
                               .end(QStringLiteral("tool_use")));
        mock.enqueueStream(Stream().text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(configFor(mock));
        AiAgent::ToolDone pending;
        agent.setToolHandler([&pending](const QString &, const QJsonObject &, AiAgent::ToolDone done) { pending = done; });
        QSignalSpy started(&agent, &AiAgent::toolStarted);
        QSignalSpy finished(&agent, &AiAgent::finished);
        agent.ask(QStringLiteral("q1"));
        QVERIFY(started.wait(10000));
        agent.stop();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("stopped"));
        pending(QStringLiteral("late result"), false); // 멈춘 뒤 늦게 온 결과는 버린다
        QCOMPARE(mock.requests.size(), 1);

        agent.ask(QStringLiteral("again"));
        QVERIFY(finished.wait(10000));
        const QJsonArray messages = mock.requests.at(1).body.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        const QJsonArray question = contentOf(messages, 2);
        QCOMPARE(types(question), (QStringList{"tool_result", "text"}));
        QCOMPARE(question.first().toObject().value("is_error").toBool(), true);
        QVERIFY(!question.first().toObject().value("content").toString().contains("late result"));
    }

    void fallbackEchoRule()
    {
        MockClaude mock;
        mock.enqueueStream(Stream()
                               .thinking(QStringLiteral("t1"), QStringLiteral("sig-a"))
                               .block(QJsonObject{{"type", "fallback"},
                                                  {"from", QJsonObject{{"model", "claude-opus-5-5"}}},
                                                  {"to", QJsonObject{{"model", "claude-sonnet-5-5"}}}})
                               .thinking(QStringLiteral("t2"), QStringLiteral("sig-b"))
                               .text(QStringLiteral("Answer."))
                               .end(QStringLiteral("end_turn")));
        mock.enqueueStream(Stream().text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(configFor(mock));
        QSignalSpy fallback(&agent, &AiAgent::fallbackUsed);
        QSignalSpy finished(&agent, &AiAgent::finished);
        agent.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(fallback.count(), 1);
        QCOMPARE(fallback.first().at(0).toString(), QStringLiteral("claude-opus-5-5"));
        QCOMPARE(fallback.first().at(1).toString(), QStringLiteral("claude-sonnet-5-5"));

        agent.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        const QJsonArray assistant = contentOf(mock.requests.at(1).body.value("messages").toArray(), 1);
        // 마지막 fallback 앞의 thinking은 빼고, fallback 블록은 그 자리에 둔다
        QCOMPARE(types(assistant), (QStringList{"fallback", "thinking", "text"}));
        QCOMPARE(assistant.at(1).toObject().value("signature").toString(), QStringLiteral("sig-b"));
    }

    void retriesOverloadAndRetryAfter()
    {
        MockClaude mock;
        mock.enqueueStream(Stream().error(QStringLiteral("overloaded_error")).unfinished()); // 답을 시작하기 전 과부하
        mock.enqueue({529, "retry-after: 0.05\r\n", R"({"type":"error","error":{"type":"overloaded_error","message":"Overloaded"}})"});
        mock.enqueueStream(Stream().text(QStringLiteral("Done.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(configFor(mock));
        QSignalSpy finished(&agent, &AiAgent::finished);
        QSignalSpy failed(&agent, &AiAgent::failed);
        agent.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(15000));
        QCOMPARE(failed.count(), 0);
        QCOMPARE(mock.requests.size(), 3);
        QCOMPARE(mock.requests.at(2).body, mock.requests.at(0).body);
        QCOMPARE(agent.messages().size(), 2);
    }

    void authErrorIsNotRetried()
    {
        MockClaude mock;
        mock.enqueue({401, {}, R"({"type":"error","error":{"type":"authentication_error","message":"invalid x-api-key"}})"});
        AiAgent agent;
        agent.setConfig(configFor(mock));
        QSignalSpy failed(&agent, &AiAgent::failed);
        agent.ask(QStringLiteral("q1"));
        QVERIFY(failed.wait(10000));
        QVERIFY(failed.first().at(0).toString().contains("401"));
        QCOMPARE(mock.requests.size(), 1);
        QVERIFY(!agent.isRunning());
    }

    void betaHeader()
    {
        MockClaude mock;
        mock.enqueueStream(Stream().text(QStringLiteral("Hi.")).end(QStringLiteral("end_turn")));
        ClaudeClient client;
        QSignalSpy finished(&client, &ClaudeClient::finished);
        client.send(configFor(mock), QJsonObject{{"model", "claude-opus-5-5"}, {"max_tokens", 16}},
                    {QStringLiteral("beta-one"), QStringLiteral("beta-two")});
        QVERIFY(finished.wait(10000));
        QCOMPARE(mock.requests.first().headers.value("anthropic-beta"), QByteArray("beta-one,beta-two"));
        const QJsonObject message = finished.first().at(0).toJsonObject();
        QCOMPARE(message.value("stop_reason").toString(), QStringLiteral("end_turn"));
        QCOMPARE(message.value("usage").toObject().value("input_tokens").toInt(), 120);
        QCOMPARE(message.value("usage").toObject().value("output_tokens").toInt(), 42);
    }

    void requestForEndpoints()
    {
        AiAgent agent;
        agent.setTools(AiDbTools::definitions());
        ClaudeConfig config;

        // 공식 API + Opus 5.5: 서버 대체 모델, eager input streaming
        QStringList betas;
        agent.setConfig(config);
        QJsonObject body = agent.buildRequest(&betas);
        QCOMPARE(body.value("fallbacks").toString(), QStringLiteral("default"));
        QCOMPARE(betas, QStringList{QStringLiteral("server-side-fallback-2026-07-01")});
        QCOMPARE(body.value("tools").toArray().first().toObject().value("eager_input_streaming").toBool(), true);
        QCOMPARE(body.value("max_tokens").toInt(), 64000);

        // Haiku: 대체 모델 없음
        config.model = QStringLiteral("claude-haiku-5-5");
        agent.setConfig(config);
        betas.clear();
        body = agent.buildRequest(&betas);
        QVERIFY(!body.contains("fallbacks"));
        QVERIFY(betas.isEmpty());

        // 회사 게이트웨이: 베타 기능 없이
        config.model = QStringLiteral("claude-sonnet-5-5");
        config.baseUrl = QStringLiteral("https://llm-gateway.example.com/anthropic");
        agent.setConfig(config);
        betas.clear();
        body = agent.buildRequest(&betas);
        QVERIFY(!body.contains("fallbacks"));
        QVERIFY(betas.isEmpty());
        QVERIFY(!body.value("tools").toArray().first().toObject().contains("eager_input_streaming"));
    }

    void readOnlyGuard_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<int>("dialect");
        QTest::addColumn<bool>("allowed");
        const int oracle = int(SqlDialect::Oracle), pg = int(SqlDialect::PostgreSql), mysql = int(SqlDialect::MySql);
        QTest::newRow("select") << "SELECT * FROM emp" << oracle << true;
        QTest::newRow("with select") << "with x as (select 1 from dual) select * from x" << oracle << true;
        QTest::newRow("comment first") << "-- note\nselect 1 from dual" << oracle << true;
        QTest::newRow("words in string") << "select 'delete from x; drop table y' from dual" << oracle << true;
        QTest::newRow("column like keyword") << "SELECT update_date, created_by FROM t" << pg << true;
        QTest::newRow("show create") << "SHOW CREATE TABLE emp" << mysql << true;
        QTest::newRow("explain") << "EXPLAIN SELECT 1" << mysql << true;
        QTest::newRow("trailing semicolon") << "select 1;" << pg << true;
        QTest::newRow("delete") << "DELETE FROM emp" << oracle << false;
        QTest::newRow("cte delete") << "WITH d AS (DELETE FROM emp RETURNING *) SELECT * FROM d" << pg << false;
        QTest::newRow("select into table") << "SELECT * INTO emp_copy FROM emp" << pg << false;
        QTest::newRow("into outfile") << "SELECT * FROM emp INTO OUTFILE '/tmp/emp.csv'" << mysql << false;
        QTest::newRow("for update") << "SELECT * FROM emp FOR UPDATE" << oracle << false;
        QTest::newRow("lock in share mode") << "SELECT * FROM emp LOCK IN SHARE MODE" << mysql << false;
        QTest::newRow("two statements") << "SELECT 1; DROP TABLE emp" << pg << false;
        QTest::newRow("explain analyze") << "EXPLAIN ANALYZE SELECT * FROM emp" << pg << false;
        QTest::newRow("plsql block") << "BEGIN DELETE FROM emp; END;" << oracle << false;
        QTest::newRow("call") << "CALL refresh_stats()" << mysql << false;
        QTest::newRow("empty") << "  " << pg << false;
    }

    void readOnlyGuard()
    {
        QFETCH(QString, sql);
        QFETCH(int, dialect);
        QFETCH(bool, allowed);
        const QString problem = AiDbTools::readOnlyProblem(sql, SqlDialect(dialect));
        QVERIFY2(problem.isEmpty() == allowed, qPrintable(problem.isEmpty() ? QStringLiteral("allowed") : problem));
    }

    void explainGuard()
    {
        QVERIFY(AiDbTools::explainProblem(QStringLiteral("SELECT * FROM emp"), SqlDialect::PostgreSql).isEmpty());
        QVERIFY(AiDbTools::explainProblem(QStringLiteral("DELETE FROM emp WHERE id = 1"), SqlDialect::Oracle).isEmpty());
        QVERIFY(!AiDbTools::explainProblem(QStringLiteral("SELECT 1; DROP TABLE emp"), SqlDialect::PostgreSql).isEmpty());
        QVERIFY(!AiDbTools::explainProblem(QStringLiteral("DROP TABLE emp"), SqlDialect::MySql).isEmpty());
    }

    // ---- dbaro-cli mcp (MCP 서버). DB·엔진 없이 프로토콜과 막는 규칙만 본다

    // 진단 도구: 입력 검사, 엔진 결과를 글로 줄이기, 값 가리기 (DB 없이 엔진 결과 모양으로)
    void diagnostics()
    {
        using namespace AiDiagnostics;
        QSet<QString> names;
        for (const QJsonValue &tool : AiDbTools::definitions()) {
            const QString name = tool.toObject().value("name").toString();
            QVERIFY2(!names.contains(name), qPrintable(name));
            names.insert(name);
        }
        for (const QJsonValue &tool : definitions())
            QVERIFY(handles(tool.toObject().value("name").toString()) && names.contains(tool.toObject().value("name").toString()));
        QVERIFY(!handles(QStringLiteral("run_query")));

        // 값 가리기: '' 는 따옴표 하나, 닫히지 않은 값도
        QCOMPARE(maskLiterals("SELECT * FROM emp WHERE name = 'O''Brien' AND id = 7"), QStringLiteral("SELECT * FROM emp WHERE name = '?' AND id = 7"));
        QCOMPARE(maskLiterals("WHERE a = '' OR b = 'x"), QStringLiteral("WHERE a = '?' OR b = '?'"));
        QCOMPARE(storedName("emp", DbType::Oracle), QStringLiteral("EMP"));
        QCOMPARE(storedName("EMP", DbType::PostgreSQL), QStringLiteral("emp"));
        QCOMPARE(storedName("MyTable", DbType::PostgreSQL), QStringLiteral("MyTable"));
        QCOMPARE(storedName("\"lower\"", DbType::Oracle), QStringLiteral("lower"));
        QCOMPARE(storedName("emp", DbType::MySQL), QStringLiteral("emp"));

        // 요청: 스키마는 DB 규칙대로, 점검 이름·정렬 기준 검사, 문장 하나만 EXPLAIN
        Request req;
        QVERIFY(AiDiagnostics::request(QStringLiteral("health_check"), QJsonObject{{"schema", "hr"}}, DbType::Oracle, "DBARO", &req).isEmpty());
        QCOMPARE(req.method, QStringLiteral("healthCheck"));
        QCOMPARE(req.params.value(QStringLiteral("schema")).toString(), QStringLiteral("HR"));
        QStringList checks;
        for (const QCborValue &v : req.params.value(QStringLiteral("checks")).toArray())
            checks << v.toString();
        QCOMPARE(checks, HealthCheckTab::checksFor(DbType::Oracle));
        QVERIFY(AiDiagnostics::request(QStringLiteral("health_check"), QJsonObject{{"checks", QJsonArray{"nope"}}}, DbType::Oracle, "DBARO", &req).contains("Unknown check"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("health_check"), {}, DbType::Oracle, QString(), &req).contains("Which schema"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("top_sql"), QJsonObject{{"order_by", "fast"}}, DbType::Oracle, "X", &req).contains("order_by"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("top_sql"), QJsonObject{{"limit", 500}, {"contains", "emp"}}, DbType::PostgreSQL, "public", &req).isEmpty());
        QCOMPARE(req.params.value(QStringLiteral("limit")).toInteger(), 50);
        QCOMPARE(req.params.value(QStringLiteral("orderBy")).toString(), QStringLiteral("elapsed"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("top_sql"), QJsonObject{{"sql_id", "abc"}}, DbType::MySQL, "db", &req).contains("Oracle"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("sql_plan"), {}, DbType::Oracle, "X", &req).contains("sql_id"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("sql_plan"), QJsonObject{{"sql", "SELECT 1; DROP TABLE emp"}}, DbType::PostgreSQL, "public", &req).contains("one statement"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("sql_plan"), QJsonObject{{"sql", "SELECT * FROM t WHERE id = ?"}}, DbType::MySQL, "shop", &req).contains("placeholders"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("sql_plan"), QJsonObject{{"sql", "SELECT * FROM t WHERE id = $1"}}, DbType::PostgreSQL, "public", &req).isEmpty());
        QVERIFY(AiDiagnostics::request(QStringLiteral("sql_plan"), QJsonObject{{"sql", "SELECT '?' FROM t /* ? */ WHERE id = 7 -- ?"}}, DbType::MySQL, "shop", &req).isEmpty());
        QVERIFY(AiDiagnostics::request(QStringLiteral("sql_plan"), QJsonObject{{"sql", "SELECT * FROM t WHERE id = 7;"}}, DbType::MySQL, "shop", &req).isEmpty());
        QCOMPARE(req.params.value(QStringLiteral("sql")).toString(), QStringLiteral("SELECT * FROM t WHERE id = 7"));
        QCOMPARE(req.params.value(QStringLiteral("schema")).toString(), QStringLiteral("shop"));
        QVERIFY(AiDiagnostics::request(QStringLiteral("table_stats"), QJsonObject{{"table", "emp"}}, DbType::Oracle, "HR", &req).isEmpty());
        QCOMPARE(req.method, QStringLiteral("statsDetails"));
        QCOMPARE(req.params.value(QStringLiteral("table")).toString(), QStringLiteral("EMP"));

        // 세션: 막힌 것·실행 중인 것 먼저, 쉬는 세션은 빼고, 값은 가린다
        auto session = [](const QString &id, bool active, int seconds, const QString &sql, const QCborArray &blockedBy = {}) {
            QCborMap s;
            s.insert(QStringLiteral("id"), id);
            s.insert(QStringLiteral("user"), QStringLiteral("APP"));
            s.insert(QStringLiteral("active"), active);
            s.insert(QStringLiteral("seconds"), seconds);
            s.insert(QStringLiteral("sql"), sql);
            if (!blockedBy.isEmpty())
                s.insert(QStringLiteral("blockedBy"), blockedBy);
            return s;
        };
        QCborMap me = session("1", true, 0, "SELECT me");
        me.insert(QStringLiteral("self"), true);
        QCborMap sessions;
        sessions.insert(QStringLiteral("sessions"),
                        QCborArray{session("10", false, 900, "SELECT idle"), session("11", true, 5, "UPDATE emp SET name = 'Kim'"),
                                   session("12", true, 120, "SELECT slow"), session("13", true, 30, "UPDATE emp SET sal = 1", QCborArray{"11"}), me});
        QString text = format(QStringLiteral("list_sessions"), {}, sessions, DbType::Oracle, true);
        QVERIFY2(text.startsWith("4 user session(s): 3 active, 1 blocked."), qPrintable(text));
        QVERIFY(!text.contains("SELECT idle") && !text.contains("SELECT me"));
        QVERIFY2(text.indexOf("id 13") < text.indexOf("id 12") && text.indexOf("id 12") < text.indexOf("id 11"), qPrintable(text));
        QVERIFY(text.contains("BLOCKED BY 11"));
        QVERIFY2(text.contains("SET name = '?'") && !text.contains("Kim"), qPrintable(text));
        QVERIFY(format(QStringLiteral("list_sessions"), {}, sessions, DbType::Oracle, false).contains("'Kim'"));
        QVERIFY(format(QStringLiteral("list_sessions"), QJsonObject{{"active_only", false}}, sessions, DbType::Oracle, false).contains("SELECT idle"));
        QVERIFY(!format(QStringLiteral("list_sessions"), QJsonObject{{"filter", "slow"}}, sessions, DbType::Oracle, false).contains("UPDATE"));

        // Top SQL: 몫·시간·읽기, 통계가 꺼져 있으면 켜는 법
        QCborMap statement;
        statement.insert(QStringLiteral("sqlId"), QStringLiteral("8f3k2"));
        statement.insert(QStringLiteral("share"), 0.42);
        statement.insert(QStringLiteral("executions"), 12345);
        statement.insert(QStringLiteral("elapsedMs"), 98765.0);
        statement.insert(QStringLiteral("avgElapsedMs"), 8.0);
        statement.insert(QStringLiteral("logicalReads"), 2500000);
        statement.insert(QStringLiteral("sql"), QStringLiteral("SELECT * FROM orders WHERE status = 'NEW'"));
        QCborMap top;
        top.insert(QStringLiteral("statements"), QCborArray{statement});
        top.insert(QStringLiteral("orderBy"), QStringLiteral("elapsed"));
        text = format(QStringLiteral("top_sql"), {}, top, DbType::Oracle, false);
        QVERIFY2(text.contains("1. sql_id 8f3k2 | 42.0% of total | execs 12.3K | total 1.6 min | avg 8.00 ms"), qPrintable(text));
        QVERIFY(text.contains("logical reads 2.5M") && text.contains("status = 'NEW'"));
        QVERIFY(format(QStringLiteral("top_sql"), {}, top, DbType::PostgreSQL, false).contains("1. id 8f3k2 |"));
        QCborMap off;
        off.insert(QStringLiteral("available"), false);
        off.insert(QStringLiteral("setupSql"), QStringLiteral("CREATE EXTENSION pg_stat_statements;"));
        text = format(QStringLiteral("top_sql"), {}, off, DbType::Oracle, false);
        QVERIFY(text.contains("not available") && text.contains("CREATE EXTENSION") && text.contains("propose_sql"));

        // 계획: 값을 보내지 않으면 Peeked Binds 값과 조건의 문자열을 가린다
        QCborMap plan;
        plan.insert(QStringLiteral("found"), true);
        plan.insert(QStringLiteral("text"), QStringLiteral("| 1 | TABLE ACCESS FULL| ORDERS |\n\nPeeked Binds (identified by position):\n"
                                                         "--------------------------------------\n\n   1 - :B1 (NUMBER): 4711\n"
                                                         "   2 - :B2 (VARCHAR2(30), CSID=873): 'secret'\n\nPredicate Information:\n"
                                                         "   1 - filter(\"NAME\"='Lee')"));
        text = format(QStringLiteral("sql_plan"), QJsonObject{{"sql_id", "8f3k2"}}, plan, DbType::Oracle, true);
        QVERIFY2(!text.contains("4711") && !text.contains("secret") && !text.contains("Lee"), qPrintable(text));
        QVERIFY2(text.contains(":B1 (NUMBER): ?") && text.contains("filter(\"NAME\"='?')"), qPrintable(text));
        QVERIFY(format(QStringLiteral("sql_plan"), QJsonObject{{"sql_id", "8f3k2"}}, plan, DbType::Oracle, false).contains("4711"));
        // 표의 채움 공백과 긴 구분선은 줄인다 (단계 들여쓰기는 그대로)
        plan.insert(QStringLiteral("text"), QStringLiteral("----------------------------------------\n"
                                                         "|   1 |  SORT ORDER BY        |        |     1 |\n"));
        QCOMPARE(format(QStringLiteral("sql_plan"), {}, plan, DbType::Oracle, false), QStringLiteral("----\n|   1 |  SORT ORDER BY | |     1 |"));
        QCborMap missing;
        missing.insert(QStringLiteral("found"), false);
        QVERIFY(format(QStringLiteral("sql_plan"), QJsonObject{{"sql_id", "zz"}}, missing, DbType::Oracle, false).contains("no longer in the shared pool"));

        // 점검: 점검마다 찾은 수, 맞지 않는 점검, 찾은 것과 고치는 문장
        QCborMap item;
        item.insert(QStringLiteral("severity"), QStringLiteral("warning"));
        item.insert(QStringLiteral("schema"), QStringLiteral("HR"));
        item.insert(QStringLiteral("object"), QStringLiteral("EMP"));
        item.insert(QStringLiteral("name"), QStringLiteral("EMP_DEPT_FK"));
        item.insert(QStringLiteral("columns"), QCborArray{"DEPTNO"});
        item.insert(QStringLiteral("fix"), QStringLiteral("CREATE INDEX emp_deptno_ix ON HR.EMP (DEPTNO);"));
        QCborMap fk;
        fk.insert(QStringLiteral("id"), QStringLiteral("fk_without_index"));
        fk.insert(QStringLiteral("applicable"), true);
        fk.insert(QStringLiteral("items"), QCborArray{item});
        QCborMap none;
        none.insert(QStringLiteral("id"), QStringLiteral("dead_rows"));
        none.insert(QStringLiteral("applicable"), false);
        none.insert(QStringLiteral("notes"), QCborArray{"PostgreSQL only"});
        QCborMap failed;
        failed.insert(QStringLiteral("id"), QStringLiteral("backups"));
        failed.insert(QStringLiteral("applicable"), true);
        failed.insert(QStringLiteral("error"), QStringLiteral("ORA-00942: table or view does not exist"));
        text = formatHealthCheck(QCborArray{fk, none, failed}, 10, 100000);
        QVERIFY2(text.startsWith("1 finding(s) in 3 check(s):"), qPrintable(text));
        QVERIFY(text.contains("fk_without_index") && text.contains("1 found (1 warning)"));
        QVERIFY(text.contains("dead_rows") && text.contains("not applicable (PostgreSQL only)"));
        QVERIFY(text.contains("backups") && text.contains("FAILED: ORA-00942"));
        QVERIFY(text.contains("[warning] HR.EMP EMP_DEPT_FK") && text.contains("fix: CREATE INDEX emp_deptno_ix ON HR.EMP (DEPTNO);"));
        QVERIFY(formatHealthCheck(QCborArray{fk, none, failed}, 10, 50).endsWith("(cut off)"));

        // 파라미터: 거르기, 기본값이 아닌 것만
        auto parameter = [](const QString &name, const QString &value, bool isDefault) {
            QCborMap p;
            p.insert(QStringLiteral("name"), name);
            p.insert(QStringLiteral("value"), value);
            p.insert(QStringLiteral("isDefault"), isDefault);
            p.insert(QStringLiteral("defaultValue"), QStringLiteral("128MB"));
            p.insert(QStringLiteral("changeable"), QStringLiteral("restart"));
            return p;
        };
        QCborMap parameters;
        parameters.insert(QStringLiteral("parameters"), QCborArray{parameter("shared_buffers", "4GB", false), parameter("work_mem", "4MB", true)});
        text = format(QStringLiteral("list_parameters"), QJsonObject{{"non_default_only", true}}, parameters, DbType::Oracle, false);
        QVERIFY2(text.contains("- shared_buffers = 4GB (default 128MB, change: restart)") && !text.contains("work_mem"), qPrintable(text));
        QVERIFY(format(QStringLiteral("list_parameters"), QJsonObject{{"filter", "work"}}, parameters, DbType::Oracle, false).contains("work_mem = 4MB (default"));

        // 못 읽은 잠금 대기는 0건이라 하지 않는다. DB 공간은 읽기 쉬운 이름으로
        QCborMap locks, lockErrors;
        lockErrors.insert(QStringLiteral("waits"), QStringLiteral("SELECT command denied"));
        locks.insert(QStringLiteral("errors"), lockErrors);
        text = format(QStringLiteral("lock_waits"), {}, locks, DbType::MySQL, false);
        QVERIFY2(text.contains("not known") && !text.contains("0 lock wait") && text.contains("Could not read: waits: SELECT command denied"), qPrintable(text));
        QCborMap space, shop, other;
        shop.insert(QStringLiteral("name"), QStringLiteral("shop"));
        shop.insert(QStringLiteral("bytes"), 1048576);
        shop.insert(QStringLiteral("usedBytes"), 524288);
        shop.insert(QStringLiteral("current"), true);
        other.insert(QStringLiteral("name"), QStringLiteral("other"));
        other.insert(QStringLiteral("bytes"), 2048);
        other.insert(QStringLiteral("current"), false);
        space.insert(QStringLiteral("databases"), QCborArray{shop, other});
        text = format(QStringLiteral("space_usage"), {}, space, DbType::MySQL, false);
        QVERIFY2(text.contains("- shop | 1.0 MB | used 512.0 KB | current\n- other | 2.0 KB"), qPrintable(text));
        QVERIFY2(!text.contains("false") && !text.contains("Bytes"), qPrintable(text));

        // 권한이 모자라면 필요한 권한을 덧붙인다
        QVERIFY(errorText(DbType::PostgreSQL, "permission denied for view pg_stat_statements").contains("pg_monitor"));
        QVERIFY(errorText(DbType::Oracle, "ORA-00942: table or view does not exist").contains("SELECT_CATALOG_ROLE"));
        QCOMPARE(errorText(DbType::MySQL, "Unknown column 'x'"), QStringLiteral("Unknown column 'x'"));
    }

    void mcpProtocol()
    {
        McpHarness mcp;
        QVERIFY2(mcp.ok, qPrintable(mcp.error));

        QJsonObject init = mcp.request(QStringLiteral("initialize"),
                                       QJsonObject{{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject()},
                                                   {"clientInfo", QJsonObject{{"name", "test"}, {"version", "1"}}}});
        QCOMPARE(init.value("id").toInt(), mcp.lastId);
        QCOMPARE(init.value("result").toObject().value("protocolVersion").toString(), QStringLiteral("2025-06-18"));
        QVERIFY(init.value("result").toObject().value("capabilities").toObject().contains("tools"));
        QVERIFY(init.value("result").toObject().value("instructions").toString().contains("open_in_dbaro"));
        // 모르는 버전이면 아는 최신 버전
        init = mcp.request(QStringLiteral("initialize"), QJsonObject{{"protocolVersion", "1999-01-01"}});
        QCOMPARE(init.value("result").toObject().value("protocolVersion").toString(), QStringLiteral("2025-11-25"));

        // 알림에는 답하지 않는다
        mcp.lines.clear();
        mcp.server.handleLine(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
        QVERIFY(mcp.lines.isEmpty());

        QCOMPARE(mcp.request(QStringLiteral("ping")).value("result").toObject(), QJsonObject());
        QCOMPARE(mcp.request(QStringLiteral("resources/list")).value("error").toObject().value("code").toInt(), -32601);
        mcp.lines.clear();
        mcp.server.handleLine("{not json");
        QCOMPARE(mcp.lines.size(), 1);
        QCOMPARE(QJsonDocument::fromJson(mcp.lines.first()).object().value("error").toObject().value("code").toInt(), -32700);

        const QJsonArray tools = mcp.request(QStringLiteral("tools/list")).value("result").toObject().value("tools").toArray();
        QStringList names;
        for (const QJsonValue &tool : tools)
            names << tool.toObject().value("name").toString();
        // PostgreSQL 연결이 있어서 list_databases와 database 인자가 있다
        QCOMPARE(names, (QStringList{"list_connections", "list_databases", "list_schemas", "list_tables", "describe_table", "get_ddl",
                                     "search_source", "run_query", "explain_query", "health_check", "list_sessions", "lock_waits",
                                     "top_sql", "sql_plan", "table_stats", "list_parameters", "space_usage", "list_jobs",
                                     "open_in_dbaro"}));
        const QJsonObject runQuery = tools.at(7).toObject();
        const QJsonObject input = runQuery.value("inputSchema").toObject();
        QVERIFY(input.value("properties").toObject().contains("connection"));
        QVERIFY(input.value("properties").toObject().contains("schema"));
        QVERIFY(input.value("properties").toObject().contains("database"));
        QVERIFY(tools.at(18).toObject().value("inputSchema").toObject().value("properties").toObject().contains("database"));
        // 진단 도구도 연결을 받고, 설명의 propose_sql은 open_in_dbaro로
        const QJsonObject healthCheck = tools.at(9).toObject();
        QVERIFY(healthCheck.value("inputSchema").toObject().value("properties").toObject().contains("connection"));
        QVERIFY(healthCheck.value("description").toString().contains("open_in_dbaro"));
        QVERIFY(!healthCheck.value("description").toString().contains("propose_sql"));
        QVERIFY2(init.value("result").toObject().value("instructions").toString().contains("top_sql"), qPrintable(init.value("result").toObject().value("instructions").toString()));
        QVERIFY(init.value("result").toObject().value("instructions").toString().contains("list_databases"));
        QVERIFY(input.value("required").toArray().contains(QJsonValue("connection"))); // 연결이 둘이라 꼭 정한다
        QCOMPARE(runQuery.value("annotations").toObject().value("readOnlyHint").toBool(), true);
        QVERIFY(!runQuery.value("description").toString().contains("propose_sql"));

        QCOMPARE(mcp.request(QStringLiteral("tools/call"), QJsonObject{{"name", "drop_everything"}, {"arguments", QJsonObject()}})
                     .value("error").toObject().value("code").toInt(),
                 -32602);
    }

    void mcpTools()
    {
        McpHarness mcp;
        QVERIFY2(mcp.ok, qPrintable(mcp.error));

        QString text = mcp.tool(QStringLiteral("list_connections"), {});
        QVERIFY2(text.contains("Dev DB: PostgreSQL, database app"), qPrintable(text));
        QVERIFY2(text.contains("list_databases"), qPrintable(text));
        QVERIFY2(text.contains("Prod DB: Oracle") && text.contains("run_query off"), qPrintable(text));
        QVERIFY(!text.contains("localhost")); // 주소는 보내지 않는다

        bool isError = false;
        text = mcp.tool(QStringLiteral("run_query"), QJsonObject{{"sql", "SELECT 1"}}, &isError);
        QVERIFY(isError && text.contains("Which connection"));
        text = mcp.tool(QStringLiteral("run_query"), QJsonObject{{"connection", "nope"}, {"sql", "SELECT 1"}}, &isError);
        QVERIFY(isError && text.contains("Dev DB, Prod DB"));
        // 읽기 전용 검사는 접속하기 전에
        text = mcp.tool(QStringLiteral("run_query"), QJsonObject{{"connection", "dev db"}, {"sql", "DELETE FROM emp"}}, &isError);
        QVERIFY2(isError && text.contains("open_in_dbaro") && !text.contains("propose_sql"), qPrintable(text));
        text = mcp.tool(QStringLiteral("run_query"),
                        QJsonObject{{"connection", "Dev DB"}, {"sql", "WITH d AS (DELETE FROM emp RETURNING *) SELECT * FROM d"}}, &isError);
        QVERIFY(isError);
        text = mcp.tool(QStringLiteral("explain_query"), QJsonObject{{"connection", "Dev DB"}, {"sql", "SELECT 1; DROP TABLE emp"}}, &isError);
        QVERIFY(isError);
        // 운영 연결은 조회하지 않는다
        text = mcp.tool(QStringLiteral("run_query"), QJsonObject{{"connection", "Prod DB"}, {"sql", "SELECT 1 FROM dual"}}, &isError);
        QVERIFY2(isError && text.contains("production"), qPrintable(text));
        // database는 PostgreSQL만
        text = mcp.tool(QStringLiteral("list_tables"), QJsonObject{{"connection", "Prod DB"}, {"database", "OTHER"}}, &isError);
        QVERIFY2(isError && text.contains("PostgreSQL"), qPrintable(text));
        text = mcp.tool(QStringLiteral("list_databases"), QJsonObject{{"connection", "Prod DB"}}, &isError);
        QVERIFY2(!isError && text.contains("list_schemas"), qPrintable(text));

        // open_in_dbaro: SQL을 임시 파일로 넘겨 DBaro를 연다 (여기서는 실행하지 않고 인자만 본다)
        QStringList launched;
        mcp.server.setLauncher([&launched](const QStringList &arguments, QString *) {
            launched = arguments;
            return true;
        });
        text = mcp.tool(QStringLiteral("open_in_dbaro"),
                        QJsonObject{{"connection", "Prod DB"}, {"sql", "UPDATE emp SET sal = sal * 1.1;"}, {"title", "Raise"}}, &isError);
        QVERIFY2(!isError && text.contains("has not been run"), qPrintable(text));
        QCOMPARE(launched.value(0), QStringLiteral("--connection"));
        QCOMPARE(launched.value(1), QStringLiteral("prod-1"));
        QCOMPARE(launched.value(2), QStringLiteral("--open-sql"));
        QCOMPARE(launched.mid(4), (QStringList{"--title", "Raise"}));
        QFile sqlFile(launched.value(3));
        QVERIFY(QFileInfo(sqlFile).fileName().startsWith("dbaro-sql-"));
        QVERIFY(sqlFile.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(sqlFile.readAll()).trimmed(), QStringLiteral("UPDATE emp SET sal = sal * 1.1;"));
        sqlFile.close();
        sqlFile.remove();

        // PostgreSQL: SQL을 쓴 DB로 탭을 연다 (주지 않으면 접속 설정의 DB)
        text = mcp.tool(QStringLiteral("open_in_dbaro"),
                        QJsonObject{{"connection", "Dev DB"}, {"database", "archive"}, {"sql", "SELECT 1"}}, &isError);
        QVERIFY2(!isError && text.contains("database \"archive\""), qPrintable(text));
        QCOMPARE(launched.mid(6), (QStringList{"--database", "archive"}));
        QFile::remove(launched.value(3));
        text = mcp.tool(QStringLiteral("open_in_dbaro"), QJsonObject{{"connection", "Dev DB"}, {"sql", "SELECT 1"}}, &isError);
        QCOMPARE(launched.mid(6), (QStringList{"--database", "app"}));
        QFile::remove(launched.value(3));
    }

    // Open Claude Code: 새 터미널의 claude에 넘기는 맥락과 인자 (실제로 띄우지는 않는다)
    // 에디터 안 AI (Ctrl+K): 요청 글과 답 읽기
    void aiEditPrompts()
    {
        QStringList names;
        for (const QJsonValue &tool : AiEditBox::toolDefinitions())
            names << tool.toObject().value("name").toString();
        QCOMPARE(names, (QStringList{"list_schemas", "list_tables", "describe_table", "get_ddl", "search_source"})); // 구조 읽기만
        const QJsonObject schema = AiEditBox::outputSchema();
        QCOMPARE(schema.value("additionalProperties").toBool(true), false);
        QCOMPARE(schema.value("required").toArray().size(), 2);

        AiEditBox::Setup setup;
        setup.type = DbType::Oracle;
        setup.schema = QStringLiteral("HR");
        setup.server = QStringLiteral("Oracle Database 23ai Free\nVersion 23.5");
        setup.production = true;
        QString system = AiEditBox::systemPrompt(setup);
        QVERIFY2(system.contains("The database is Oracle (Oracle Database 23ai Free)."), qPrintable(system));
        QVERIFY(system.contains("current schema of the query tab is HR"));
        QVERIFY(system.contains("a line with only /"));
        QVERIFY(system.contains("PRODUCTION"));
        setup.type = DbType::PostgreSQL;
        setup.production = false;
        setup.server.clear();
        system = AiEditBox::systemPrompt(setup);
        QVERIFY(!system.contains("PRODUCTION") && !system.contains("line with only /") && system.contains("PostgreSQL"));

        // 고쳐 쓰기: 고른 글을 표시로 감싸 앞뒤 글과 함께
        const QString text = QStringLiteral("SELECT 1 FROM dual;\nSELECT * FROM emp;\nSELECT 2 FROM dual;");
        const int start = int(text.indexOf("SELECT * FROM emp"));
        QString message = AiEditBox::firstMessage(QStringLiteral(" only clerks "), text, start, start + 17);
        QVERIFY(message.startsWith("Instruction: only clerks\n"));
        QVERIFY2(message.contains("<editor>\nSELECT 1 FROM dual;\n<<<SELECTION\nSELECT * FROM emp\nSELECTION>>>;\nSELECT 2 FROM dual;\n</editor>"),
                 qPrintable(message));
        // 넣기: 커서 표시
        message = AiEditBox::firstMessage(QStringLiteral("count rows"), text, int(text.size()), int(text.size()));
        QVERIFY(message.contains("SELECT 2 FROM dual;<<<CURSOR>>>\n</editor>"));
        QVERIFY(message.contains("Write the text to insert at <<<CURSOR>>>"));
        // 긴 글은 앞뒤를 줄 단위로 자른다
        QString longText;
        for (int i = 0; i < 2000; ++i)
            longText += QStringLiteral("SELECT %1 FROM dual;\n").arg(i, 6, 10, QChar(u'0'));
        const int middle = int(longText.indexOf("SELECT 001000"));
        message = AiEditBox::firstMessage(QStringLiteral("x"), longText, middle, middle);
        QVERIFY(message.contains("<editor part=\"around the edit\">\nSELECT "));
        QVERIFY(message.contains("<<<CURSOR>>>SELECT 001000 FROM dual;"));
        QVERIFY(message.size() < 14000);
        QVERIFY(!message.contains("SELECT 000000"));
        QVERIFY(AiEditBox::followUpMessage(QStringLiteral("use a join"), false).contains("replaces the same selection"));
        QVERIFY(AiEditBox::followUpMessage(QStringLiteral("use a join"), true).contains("goes in at the cursor"));

        // 답 읽기: JSON, 앞뒤에 글이 붙은 JSON, 코드 블록, 실수로 붙인 표시
        QString sql, explanation;
        QVERIFY(AiEditBox::parseAnswer(R"({"sql":"SELECT 1","explanation":" Simple. "})", &sql, &explanation).isEmpty());
        QCOMPARE(sql, QStringLiteral("SELECT 1"));
        QCOMPARE(explanation, QStringLiteral("Simple."));
        QVERIFY(AiEditBox::parseAnswer(R"(Here: {"sql":"SELECT 2","explanation":""} done)", &sql, &explanation).isEmpty());
        QCOMPARE(sql, QStringLiteral("SELECT 2"));
        QVERIFY(AiEditBox::parseAnswer(QStringLiteral("Use this:\n```sql\nSELECT 3\nFROM t\n```\nIt counts."), &sql, &explanation).isEmpty());
        QCOMPARE(sql, QStringLiteral("SELECT 3\nFROM t"));
        QCOMPARE(explanation, QStringLiteral("Use this:\n\nIt counts."));
        QVERIFY(AiEditBox::parseAnswer(R"({"sql":"```sql\nSELECT 4<<<CURSOR>>>\n```","explanation":"x"})", &sql, &explanation).isEmpty());
        QCOMPARE(sql, QStringLiteral("SELECT 4"));
        QVERIFY(!AiEditBox::parseAnswer(QStringLiteral("  "), &sql, &explanation).isEmpty());
        QVERIFY(AiEditBox::parseAnswer(QStringLiteral("I cannot do that."), &sql, &explanation).contains("did not return SQL"));
    }

    // 에디터 안 AI: 지시 → 도구 → 미리 보기 → 다시 지시 → Ctrl+Enter로 받아들이기, 넣기, Esc, 잘못된 답
    void aiEditFlow()
    {
        MockClaude mock;
        mock.enqueueStream(Stream().tool(QStringLiteral("toolu_1"), QStringLiteral("describe_table"), {QStringLiteral("{\"table\":\"EMP\"}")})
                               .end(QStringLiteral("tool_use")));
        mock.enqueueStream(Stream()
                               .text(QStringLiteral(R"({"sql":"SELECT empno, ename\nFROM emp\nWHERE job = 'CLERK'","explanation":"Only clerks."})"))
                               .end(QStringLiteral("end_turn")));
        mock.enqueueStream(
            Stream()
                .text(QStringLiteral(R"({"sql":"SELECT empno, ename\nFROM emp\nWHERE job = 'CLERK'\nORDER BY ename","explanation":"Sorted."})"))
                .end(QStringLiteral("end_turn")));

        QWidget window;
        window.resize(900, 600);
        auto *editor = new SqlEditor(&window);
        editor->setGeometry(0, 0, 900, 600);
        auto *run = new QAction(&window); // 창의 실행 단축키 (Ctrl+Enter)
        run->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        window.addAction(run);
        QSignalSpy ran(run, &QAction::triggered);
        const QString before = QStringLiteral("SELECT 1 FROM dual;\nSELECT empno, ename\nFROM emp;\n");
        editor->setPlainText(before);
        const int start = int(before.indexOf("SELECT empno"));
        QTextCursor cursor(editor->document());
        cursor.setPosition(start);
        cursor.setPosition(int(before.indexOf(u';', start)), QTextCursor::KeepAnchor);
        editor->setTextCursor(cursor);
        window.show();
        window.activateWindow();
        const bool active = QTest::qWaitForWindowActive(&window);

        AiEditBox::Setup setup;
        setup.type = DbType::Oracle;
        setup.schema = QStringLiteral("HR");
        setup.config = [&mock] { return configFor(mock); };
        QStringList calls;
        setup.tools = [&calls](const QString &name, const QJsonObject &input, AiAgent::ToolDone done) {
            calls << name + u':' + input.value("table").toString();
            done(QStringLiteral("EMPNO NUMBER\nENAME VARCHAR2(10)\nJOB VARCHAR2(9)"), false);
        };
        QPointer<AiEditBox> box = AiEditBox::open(editor, setup);
        QVERIFY(box);
        QCOMPARE(AiEditBox::open(editor, setup), box.data()); // 이미 떠 있으면 그 상자
        QVERIFY(box->isVisible() && !box->isInsert());
        QCOMPARE(box->original(), QStringLiteral("SELECT empno, ename\nFROM emp"));

        QTest::keyClicks(box->promptEdit(), QStringLiteral("only clerks"));
        QTest::keyClick(box->promptEdit(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(box->hasProposal(), 10000);
        QCOMPARE(calls, QStringList{QStringLiteral("describe_table:EMP")});
        QCOMPARE(box->explanation(), QStringLiteral("Only clerks."));
        QCOMPARE(editor->toPlainText(), before); // 받아들이기 전에는 그대로

        // 요청: 구조화 출력, 구조 읽기 도구만, 고른 글을 표시로
        const QJsonObject body = mock.requests.first().body;
        QCOMPARE(body.value("output_config").toObject().value("format").toObject().value("type").toString(), QStringLiteral("json_schema"));
        QCOMPARE(body.value("output_config").toObject().value("format").toObject().value("schema").toObject(), AiEditBox::outputSchema());
        QCOMPARE(body.value("tools").toArray().size(), 5);
        QVERIFY(body.value("system").toArray().first().toObject().value("text").toString().contains("The database is Oracle."));
        const QString question = contentOf(body.value("messages").toArray(), 0).first().toObject().value("text").toString();
        QVERIFY2(question.contains("Instruction: only clerks") && question.contains("<<<SELECTION\nSELECT empno, ename\nFROM emp\nSELECTION>>>;"),
                 qPrintable(question));

        // 미리 보기: 같은 두 줄과 넣은 한 줄(초록)
        QCOMPARE(box->preview()->toPlainText(), QStringLiteral("SELECT empno, ename\nFROM emp\nWHERE job = 'CLERK'"));
        QCOMPARE(box->preview()->extraSelections().size(), 1);
        QCOMPARE(box->preview()->extraSelections().first().cursor.block().blockNumber(), 2);
        QCOMPARE(box->preview()->extraSelections().first().format.background().color(), Theme::insertedRowColor());

        // 다시 지시: 같은 대화로
        QTest::keyClicks(box->promptEdit(), QStringLiteral("sort by name"));
        QTest::keyClick(box->promptEdit(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(box->explanation(), QStringLiteral("Sorted."), 10000);
        QCOMPARE(mock.requests.size(), 3);
        const QJsonArray messages = mock.requests.at(2).body.value("messages").toArray();
        QCOMPARE(messages.size(), 5); // 질문, 도구 호출, 도구 결과, 답, 다시 지시
        QVERIFY(contentOf(messages, 4).first().toObject().value("text").toString().startsWith("Change your suggestion: sort by name"));

        // Ctrl+Enter: 창의 실행이 아니라 받아들이기. 넣은 글을 고르고, 실행 취소 한 번에 되돌아간다
        QTest::keyClick(box->promptEdit(), Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(!box);
        if (active)
            QCOMPARE(ran.count(), 0);
        else
            qInfo("The window was not active: the Ctrl+Enter shortcut clash was not checked.");
        const QString accepted = QStringLiteral("SELECT empno, ename\nFROM emp\nWHERE job = 'CLERK'\nORDER BY ename");
        QCOMPARE(editor->toPlainText(), QStringLiteral("SELECT 1 FROM dual;\n") + accepted + QStringLiteral(";\n"));
        QCOMPARE(editor->textCursor().selectedText().replace(QChar::ParagraphSeparator, u'\n'), accepted);
        editor->undo();
        QCOMPARE(editor->toPlainText(), before);

        // 넣기: 고른 글이 없으면 커서 자리. Esc는 그대로 두고 닫는다
        mock.enqueueStream(Stream().text(QStringLiteral(R"({"sql":"SELECT COUNT(*) FROM emp;","explanation":"Counts rows."})")).end(QStringLiteral("end_turn")));
        mock.enqueueStream(Stream().text(QStringLiteral(R"({"sql":"SELECT COUNT(*) FROM emp;","explanation":"Counts rows."})")).end(QStringLiteral("end_turn")));
        QTextCursor end(editor->document());
        end.movePosition(QTextCursor::End);
        editor->setTextCursor(end);
        box = AiEditBox::open(editor, setup);
        QVERIFY(box->isInsert());
        box->ask(QStringLiteral("count employees"));
        QTRY_VERIFY_WITH_TIMEOUT(box->hasProposal(), 10000);
        QCOMPARE(box->preview()->extraSelections().size(), 1);
        QVERIFY(mock.requests.last().body.value("messages").toArray().first().toObject().value("content").toArray().first().toObject()
                    .value("text").toString().contains("FROM emp;\n<<<CURSOR>>>\n</editor>"));
        QTest::keyClick(box->promptEdit(), Qt::Key_Escape);
        QTRY_VERIFY(!box);
        QCOMPARE(editor->toPlainText(), before);
        box = AiEditBox::open(editor, setup);
        box->ask(QStringLiteral("count employees"));
        QTRY_VERIFY_WITH_TIMEOUT(box->hasProposal(), 10000);
        box->accept();
        QTRY_VERIFY(!box);
        QCOMPARE(editor->toPlainText(), before + QStringLiteral("SELECT COUNT(*) FROM emp;"));

        // SQL이 아닌 답: 알리고 받아들일 것이 없다
        mock.enqueueStream(Stream().text(QStringLiteral("Sorry, I can't.")).end(QStringLiteral("end_turn")));
        box = AiEditBox::open(editor, setup);
        box->ask(QStringLiteral("make coffee"));
        QTRY_VERIFY_WITH_TIMEOUT(!box->isRunning() && !box->statusText().isEmpty() && !box->statusText().startsWith("Asking"), 10000);
        QVERIFY2(box->statusText().contains("did not return SQL"), qPrintable(box->statusText()));
        QVERIFY(!box->hasProposal());
        box->accept(); // 받아들일 것이 없으면 아무것도 하지 않는다
        QVERIFY(box);
        box->reject();
        QTRY_VERIFY(!box);

        // 첫 질문이 거절되면 그 차례가 대화에서 지워진다: 다시 물을 때 고른 글을 다시 보낸다
        mock.enqueueStream(Stream().text(QStringLiteral("I can")).end(QStringLiteral("refusal"), QJsonObject{{"category", "cyber"}}));
        mock.enqueueStream(Stream().text(QStringLiteral(R"({"sql":"SELECT 2 FROM dual","explanation":"Two."})")).end(QStringLiteral("end_turn")));
        editor->setPlainText(QStringLiteral("SELECT 1 FROM dual"));
        editor->selectAll();
        box = AiEditBox::open(editor, setup);
        box->ask(QStringLiteral("first"));
        QTRY_VERIFY_WITH_TIMEOUT(!box->isRunning(), 10000);
        QVERIFY(!box->hasProposal());
        box->ask(QStringLiteral("two"));
        // 기다리는 동안 고른 글을 고치면 고친 글과 비교해 보인다
        QTextCursor typing(editor->document());
        typing.setPosition(7);
        typing.insertText(QStringLiteral("9"));
        QTRY_VERIFY_WITH_TIMEOUT(box->hasProposal(), 10000);
        const QString again = contentOf(mock.requests.last().body.value("messages").toArray(), 0).last().toObject().value("text").toString();
        QVERIFY2(again.contains("Instruction: two") && again.contains("<<<SELECTION\nSELECT 1 FROM dual\nSELECTION>>>"), qPrintable(again));
        QCOMPARE(box->original(), QStringLiteral("SELECT 91 FROM dual"));
        QCOMPARE(box->preview()->toPlainText(), QStringLiteral("SELECT 91 FROM dual\nSELECT 2 FROM dual"));
        // 미리 보기 뒤에 고쳤으면 바로 덮지 않고 다시 보인다
        typing.insertText(QStringLiteral("8"));
        box->accept();
        QCOMPARE(editor->toPlainText(), QStringLiteral("SELECT 981 FROM dual"));
        QVERIFY(box && box->statusText().contains("changed"));
        QCOMPARE(box->preview()->toPlainText(), QStringLiteral("SELECT 981 FROM dual\nSELECT 2 FROM dual"));
        box->accept();
        QTRY_VERIFY(!box);
        QCOMPARE(editor->toPlainText(), QStringLiteral("SELECT 2 FROM dual"));

        // 주지 않은 도구(조회)는 실행하지 않는다
        calls.clear();
        mock.enqueueStream(Stream().tool(QStringLiteral("toolu_9"), QStringLiteral("run_query"), {QStringLiteral("{\"sql\":\"SELECT 1\"}")})
                               .end(QStringLiteral("tool_use")));
        mock.enqueueStream(Stream().text(QStringLiteral(R"({"sql":"SELECT 3 FROM dual","explanation":""})")).end(QStringLiteral("end_turn")));
        editor->selectAll();
        box = AiEditBox::open(editor, setup);
        box->ask(QStringLiteral("three"));
        QTRY_VERIFY_WITH_TIMEOUT(box->hasProposal(), 10000);
        QVERIFY(calls.isEmpty());
        box->reject();
        QTRY_VERIFY(!box);

        // 너무 긴 선택은 보내지 않는다
        editor->setPlainText(QString(AiEditBox::kMaxSelection + 10, u'x'));
        editor->selectAll();
        box = AiEditBox::open(editor, setup);
        QVERIFY(!box->promptEdit()->isEnabled());
        QVERIFY(box->statusText().contains("too long"));
        box->reject();
        QTRY_VERIFY(!box);
    }

    // DBARO_TEST_SHOT이 있으면 에디터 안 AI의 미리 보기를 다크·라이트 화면으로 남긴다
    void aiEditScreenshots()
    {
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (shot.isEmpty())
            QSKIP("DBARO_TEST_SHOT is not set");
        const QString before = QStringLiteral("-- 부서별 급여\nSELECT d.dname, e.ename, e.sal\nFROM emp e, dept d\nWHERE e.deptno = d.deptno\n"
                                              "ORDER BY d.dname;\n\nSELECT COUNT(*) FROM emp;\n");
        for (Theme::Kind kind : {Theme::Kind::Dark, Theme::Kind::Light}) {
            Theme::apply(kind);
            MockClaude mock;
            mock.enqueueStream(Stream()
                                   .text(QStringLiteral(R"({"sql":"SELECT d.dname, e.ename, e.sal\nFROM emp e\nJOIN dept d ON d.deptno = e.deptno\nWHERE e.sal > 2000\nORDER BY d.dname","explanation":"ANSI JOIN으로 바꾸고 급여 2000 초과만 남겼습니다."})"))
                                   .end(QStringLiteral("end_turn")));
            QWidget window;
            window.setAttribute(Qt::WA_DontShowOnScreen);
            window.resize(860, 420);
            auto *editor = new SqlEditor(&window);
            editor->setDialect(SqlDialect::Oracle);
            editor->setGeometry(0, 0, 860, 420);
            editor->setPlainText(before);
            QTextCursor cursor(editor->document());
            cursor.setPosition(int(before.indexOf("SELECT d.")));
            cursor.setPosition(int(before.indexOf(u';')), QTextCursor::KeepAnchor);
            editor->setTextCursor(cursor);
            window.show();
            AiEditBox::Setup setup;
            setup.type = DbType::Oracle;
            setup.config = [&mock] { return configFor(mock); };
            QPointer<AiEditBox> box = AiEditBox::open(editor, setup);
            box->ask(QStringLiteral("ANSI JOIN으로, 급여 2000 넘는 사람만"));
            QTRY_VERIFY_WITH_TIMEOUT(box->hasProposal(), 10000);
            box->promptEdit()->setText(QString());
            QTest::qWait(100);
            const QString theme = kind == Theme::Kind::Dark ? QStringLiteral("dark") : QStringLiteral("light");
            QVERIFY(window.grab().save(QStringLiteral("%1-%2-ai-edit.png").arg(shot, theme)));
        }
        Theme::apply(Theme::load());
    }

    void claudeCodeLaunchArguments()
    {
        ClaudeCodeLauncher::Context context;
        context.profile.name = QStringLiteral("Sales DB");
        context.profile.type = DbType::PostgreSQL;
        context.profile.database = QStringLiteral("sales");
        context.serverInfo = QStringLiteral("PostgreSQL 17.2\nsecond line");
        context.schema = QStringLiteral("public");
        const QString folder = QDir::tempPath();

        QString prompt = ClaudeCodeLauncher::contextPrompt(context, folder);
        QVERIFY(prompt.contains("connection 'Sales DB' (PostgreSQL, PostgreSQL 17.2)"));
        QVERIFY(!prompt.contains("second line"));
        QVERIFY(prompt.contains("schema of the user's DBaro query tab is public"));
        QVERIFY(prompt.contains("open_in_dbaro"));
        QVERIFY(prompt.contains("DBaro's default folder")); // 스크립트 폴더가 아니면 그렇게 말한다
        QVERIFY(!prompt.contains("PRODUCTION"));
        QVERIFY(!prompt.contains('"')); // 명령줄로 넘기므로 큰따옴표를 쓰지 않는다

        context.profile.environment = Environment::Production;
        context.database = QStringLiteral("archive");
        prompt = ClaudeCodeLauncher::contextPrompt(context, folder);
        QVERIFY(prompt.contains("PRODUCTION"));
        QVERIFY(prompt.contains("uses the database archive") && prompt.contains("default database (sales)"));

        QStringList arguments = ClaudeCodeLauncher::arguments(context, folder, {});
        QCOMPARE(arguments.size(), 2);
        QCOMPARE(arguments.first(), QStringLiteral("--append-system-prompt"));
        arguments = ClaudeCodeLauncher::arguments(context, folder, QStringLiteral("C:/x/claude-mcp.json"));
        QCOMPARE(arguments.mid(2), (QStringList{"--mcp-config", "C:/x/claude-mcp.json"}));

        // 첫 질문은 맨 끝 인자 (claude "질문"). -로 시작하면 옵션으로 읽히지 않게 앞에 글을 붙인다
        const QString question = QStringLiteral("Explain this SQL.\n\n```sql\nSELECT \"Name\" FROM t WHERE a = 'x'\n```");
        arguments = ClaudeCodeLauncher::arguments(context, folder, {}, QStringLiteral("  ") + question + QStringLiteral("\n"));
        QCOMPARE(arguments.size(), 3);
        QCOMPARE(arguments.last(), question);
        arguments = ClaudeCodeLauncher::arguments(context, folder, {}, QStringLiteral("-- why does this fail?"));
        QCOMPARE(arguments.last(), QStringLiteral("Question: -- why does this fail?"));
    }

private:
    // 연결 둘(개발 PostgreSQL, 운영 Oracle)로 띄운 MCP 서버. 답은 lines에 모인다
    struct McpHarness
    {
        McpServer server;
        QTemporaryDir dir;
        QList<QByteArray> lines;
        int lastId = 0;
        bool ok = false;
        QString error;

        McpHarness()
        {
            const QJsonObject dev{{"id", "dev-1"}, {"name", "Dev DB"}, {"type", "postgres"}, {"host", "localhost"}, {"port", 1},
                                  {"database", "app"}, {"user", "u"}, {"savePassword", false}, {"environment", "development"}};
            const QJsonObject prod{{"id", "prod-1"}, {"name", "Prod DB"}, {"type", "oracle"}, {"host", "localhost"}, {"port", 1},
                                   {"database", "ORCL"}, {"user", "u"}, {"savePassword", false}, {"environment", "production"}};
            const QString path = dir.filePath("connections.json");
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) {
                error = file.errorString();
                return;
            }
            file.write(QJsonDocument(QJsonObject{{"version", 1}, {"connections", QJsonArray{dev, prod}}}).toJson());
            file.close();
            qputenv("DBARO_PASSWORD", "unused"); // 비밀번호가 있어야 도구가 진행한다 (접속은 하지 않는다)
            McpServer::Options options;
            options.connectionsFile = path;
            server.setWriter([this](const QByteArray &line) { lines.append(line); });
            ok = server.setUp(options, &error);
        }

        QJsonObject request(const QString &method, const QJsonObject &params = {})
        {
            lines.clear();
            QJsonObject message{{"jsonrpc", "2.0"}, {"id", ++lastId}, {"method", method}};
            if (!params.isEmpty())
                message.insert("params", params);
            server.handleLine(QJsonDocument(message).toJson(QJsonDocument::Compact));
            if (!QTest::qWaitFor([this] { return !lines.isEmpty(); }, 5000))
                return {};
            return QJsonDocument::fromJson(lines.first()).object();
        }

        QString tool(const QString &name, const QJsonObject &arguments, bool *isError = nullptr)
        {
            const QJsonObject result =
                request(QStringLiteral("tools/call"), QJsonObject{{"name", name}, {"arguments", arguments}}).value("result").toObject();
            if (isError)
                *isError = result.value("isError").toBool();
            return result.value("content").toArray().first().toObject().value("text").toString();
        }
    };
};

QTEST_MAIN(AiAgentTest)
#include "AiAgentTest.moc"
