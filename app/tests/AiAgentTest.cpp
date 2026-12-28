// AI 도우미: Claude Messages API 스트리밍(SSE) 받기, 도구 루프, 대화 이어 붙이기 규칙, 읽기 전용 검사.
// 이 PC 안의 가짜 API 서버(QTcpServer)로 확인한다 (실제 API는 부르지 않는다).
#include "ai/AiAgent.h"
#include "ai/AiChatStore.h"
#include "ai/AiNoteStore.h"
#include "ai/AiSettings.h"
#include "ai/AiUsage.h"
#include "ai/ClaudeClient.h"
#include "cli/McpServer.h"
#include "ui/AiBridge.h"
#include "ipc/EngineClient.h"
#include "ui/AiChatList.h"
#include "ui/AiDbTools.h"
#include "ui/AiDiagnostics.h"
#include "ui/AiEditBox.h"
#include "ui/AiNotesDialog.h"
#include "ui/AiPanel.h"
#include "ui/AiSettingsDialog.h"
#include "ui/SqlEditor.h"
#include "ui/Theme.h"
#include "ui/HealthCheckTab.h"
#include "ui/ClaudeCodeLauncher.h"
#include "ui/Language.h"

#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSettings>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTcpSocket>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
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
    Stream &compaction(const QString &summary)
    {
        start(QJsonObject{{"type", "compaction"}});
        delta(QJsonObject{{"type", "compaction_delta"}, {"content", summary}});
        return stop();
    }
    Stream &block(const QJsonObject &block)
    {
        start(block);
        return stop();
    }
    Stream &usage(const QJsonObject &usage) // 끝에 알리는 토큰 수 (없으면 입력 120, 출력 42)
    {
        m_usage = usage;
        return *this;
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
        m_data += sse(QJsonObject{{"type", "message_delta"}, {"delta", delta}, {"usage", m_usage}});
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
    QJsonObject m_usage{{"output_tokens", 42}};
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

// 마지막 요청의 질문 앞에 붙은 상황 글 (없으면 빈 값)
QString lastContext(const MockClaude &mock)
{
    const QJsonArray messages = mock.requests.last().body.value("messages").toArray();
    const QJsonArray question = contentOf(messages, int(messages.size()) - 1);
    return question.size() < 2 ? QString() : question.at(question.size() - 2).toObject().value("text").toString();
}

// 대화·메모·설정을 임시 폴더에 두는 동안
struct PanelStores
{
    PanelStores()
    {
        AiChatStore::setDefaultFolder(dir.filePath("ai-chats"));
        AiNoteStore::setDefaultPath(dir.filePath("ai-notes.json"));
        AiUsageStore::setDefaultPath(dir.filePath("ai-usage.json"));
        QSettings().clear();
        QSettings().setValue(QStringLiteral("ai/askTarget"), QStringLiteral("assistant"));
    }
    ~PanelStores()
    {
        AiChatStore::setDefaultFolder({});
        AiNoteStore::setDefaultPath({});
        AiUsageStore::setDefaultPath({});
        QSettings().clear();
    }
    QTemporaryDir dir;
};

// 연결 하나(conn-1, Oracle)의 AI 도우미 패널. 접속은 하지 않는다
struct PanelHarness
{
    explicit PanelHarness(MockClaude *mock)
    {
        AiDbTools::Context context;
        context.engine = &engine;
        context.metadataId = [] { return QStringLiteral("conn-1"); };
        context.currentSchema = [this] { return schema; };
        context.profile = [] {
            ConnectionProfile profile = ConnectionProfile::create(DbType::Oracle);
            profile.id = QStringLiteral("conn-1");
            profile.name = QStringLiteral("Dev DB");
            return profile;
        };
        context.approve = [this](const QString &, QString *) {
            ++asked;
            return allow;
        };
        AiPanel::Hooks hooks;
        hooks.result = [this](quint64 id) { return id == 0 || id == result.id ? result : AiResult(); };
        hooks.showChart = [this](quint64, const ResultChart::Spec &spec) {
            shown.append(spec);
            return QString();
        };
        hooks.config = [this, mock] {
            ClaudeConfig config = configFor(*mock);
            config.questionLimit = questionLimit;
            config.monthLimit = monthLimit;
            return config;
        };
        panel = std::make_unique<AiPanel>(context, hooks);
        if (qEnvironmentVariableIsSet("DBARO_TEST_SHOT"))
            panel->setAttribute(Qt::WA_DontShowOnScreen);
    }

    EngineClient engine;
    QString schema = QStringLiteral("HR");
    double questionLimit = 0;
    double monthLimit = 0;
    AiResult result; // 지금 탭의 결과
    QList<ResultChart::Spec> shown;
    int asked = 0; // 읽어도 되는지 물은 횟수
    bool allow = true;
    std::unique_ptr<AiPanel> panel;
};

} // namespace

class AiAgentTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // 사용자의 설정·대화·메모를 읽지도 쓰지도 않는다
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroAiTest"));
        QVERIFY(m_settingsDir.isValid());
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDir.path());
        AiUsageStore::setDefaultPath(m_settingsDir.filePath("ai-usage.json"));
        AiBridge::setServerName(QStringLiteral("dbaro-ai-test-%1").arg(QCoreApplication::applicationPid())); // 떠 있는 DBaro에 붙지 않는다
    }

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
        QCOMPARE(body.value("model").toString(), QStringLiteral("claude-opus-5-6"));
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

        // 공식 API + Opus: 서버 대체 모델, eager input streaming
        QStringList betas;
        agent.setConfig(config);
        QJsonObject body = agent.buildRequest(&betas);
        QCOMPARE(body.value("fallbacks").toString(), QStringLiteral("default"));
        QCOMPARE(betas, QStringList{QStringLiteral("server-side-fallback-2026-07-01")});
        QCOMPARE(body.value("tools").toArray().first().toObject().value("eager_input_streaming").toBool(), true);
        QCOMPARE(body.value("max_tokens").toInt(), 64000);
        for (const char *model : {"claude-opus-5-5", "claude-sonnet-5-6", "claude-sonnet-5-5"}) {
            config.model = QString::fromLatin1(model);
            agent.setConfig(config);
            QVERIFY(agent.buildRequest(&betas).contains("fallbacks"));
        }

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

    void costs()
    {
        // 캐시에 쓴 것 5분·1시간, 읽은 것
        const QJsonObject usage{{"input_tokens", 1000}, {"output_tokens", 2000}, {"cache_read_input_tokens", 100000}, {"cache_creation_input_tokens", 5000},
                                {"cache_creation", QJsonObject{{"ephemeral_5m_input_tokens", 4000}, {"ephemeral_1h_input_tokens", 1000}}}};
        AiCost::Spent spent = AiCost::of(usage, QStringLiteral("claude-opus-5-6"));
        QCOMPARE(spent.input, 106000);
        QCOMPARE(spent.cacheRead, 100000);
        QCOMPARE(spent.output, 2000);
        QCOMPARE(spent.dollars, 0.004 + 0.02 + 0.008 + 0.02 + 0.04);
        QVERIFY(spent.priced);
        // Haiku는 입력이 10만 토큰을 넘으면 다섯 배
        QCOMPARE(AiCost::of(QJsonObject{{"input_tokens", 100000}, {"output_tokens", 1000}}, QStringLiteral("claude-haiku-5-5")).dollars, 0.01 + 0.0005);
        QCOMPARE(AiCost::of(QJsonObject{{"input_tokens", 100001}, {"output_tokens", 1000}}, QStringLiteral("claude-haiku-5-5")).dollars, 0.0500005 + 0.0025);
        // 모르는 모델
        spent = AiCost::of(QJsonObject{{"input_tokens", 10}, {"output_tokens", 1}}, QStringLiteral("my-gateway-model"));
        QVERIFY(!spent.priced && spent.dollars == 0 && spent.input == 10);
        // 요약과 답: 위의 수는 답만이고 요약은 iterations에만 있다
        const QJsonObject summary{{"type", "compaction"}, {"input_tokens", 1000000}, {"output_tokens", 0}};
        QJsonObject withSummary{{"input_tokens", 500000}, {"output_tokens", 0}, {"iterations", QJsonArray{summary}}};
        QCOMPARE(AiCost::of(withSummary, QStringLiteral("claude-opus-5-6")).dollars, 4.0 + 2.0);
        // iterations에 답도 있으면 위의 수는 다시 더하지 않는다. 다른 모델이 이어 답했으면 그 값으로
        withSummary.insert("iterations", QJsonArray{summary, QJsonObject{{"type", "message"}, {"input_tokens", 500000}, {"output_tokens", 0}},
                                                    QJsonObject{{"type", "fallback_message"}, {"model", "claude-sonnet-5-6"}, {"input_tokens", 500000}, {"output_tokens", 0}}});
        QCOMPARE(AiCost::of(withSummary, QStringLiteral("claude-opus-5-6")).dollars, 4.0 + 2.0 + 1.0);

        QCOMPARE(AiCost::money(0), QStringLiteral("$0.00"));
        QCOMPARE(AiCost::money(0.00001), QStringLiteral("<$0.0001"));
        QCOMPARE(AiCost::money(0.0123), QStringLiteral("$0.0123"));
        QCOMPARE(AiCost::money(12.345), QStringLiteral("$12.35"));
        for (const auto &[id, name] : AiSettings::models())
            QVERIFY2(AiCost::rates(id, 1), qPrintable(name)); // 고를 수 있는 모델은 모두 값을 안다
    }

    void usageStore()
    {
        const PanelStores stores;
        const AiUsageStore store;
        AiCost::Spent spent;
        spent.input = 100;
        spent.output = 10;
        spent.dollars = 0.5;
        const QDate day(2026, 12, 28);
        store.add(QStringLiteral("claude-opus-5-6"), spent, day);
        store.add(QStringLiteral("claude-opus-5-6"), spent, day.addDays(-3));
        store.add(QStringLiteral("claude-haiku-5-5"), spent, day);
        store.add(QStringLiteral("claude-haiku-5-5"), spent, day.addDays(-40)); // 지난달
        store.add(QStringLiteral("claude-haiku-5-5"), {}, day);                 // 쓴 것이 없으면 세지 않는다
        const QList<AiUsageStore::Line> month = store.month(day);
        QCOMPARE(month.size(), 2);
        QCOMPARE(month.first().model, QStringLiteral("claude-opus-5-6")); // 많이 쓴 것부터
        QCOMPARE(month.first().requests, 2);
        QCOMPARE(month.first().spent.dollars, 1.0);
        QCOMPARE(month.first().spent.input, 200);
        QCOMPARE(store.monthDollars(day), 1.5);
        QCOMPARE(store.monthDollars(day.addDays(-40)), 0.5);
        store.add(QStringLiteral("claude-opus-5-6"), spent, day.addDays(500)); // 오래된 날짜는 지운다
        QCOMPARE(store.monthDollars(day), 0.0);
    }

    void costLimits()
    {
        const PanelStores stores;
        MockClaude mock;
        const auto tool = [](const QString &id, int input) {
            return Stream(QStringLiteral("claude-opus-5-6"))
                .tool(id, QStringLiteral("list_tables"), {QStringLiteral("{}")})
                .usage(QJsonObject{{"input_tokens", input}, {"output_tokens", 0}})
                .end(QStringLiteral("tool_use"));
        };
        AiAgent agent;
        ClaudeConfig config = configFor(mock);
        config.questionLimit = 1;
        agent.setConfig(config);
        int runs = 0;
        agent.setToolHandler([&runs](const QString &, const QJsonObject &, AiAgent::ToolDone done) {
            ++runs;
            done(QStringLiteral("EMP"), false);
        });
        QSignalSpy finished(&agent, &AiAgent::finished);
        mock.enqueueStream(tool(QStringLiteral("t1"), 125000)); // $0.5
        mock.enqueueStream(tool(QStringLiteral("t2"), 75000));  // 모두 $0.8: 마무리하라고 알린다
        mock.enqueueStream(tool(QStringLiteral("t3"), 75000));  // 모두 $1.1: 멈춘다
        agent.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(finished.last().at(0).toString(), QStringLiteral("cost_limit"));
        QVERIFY2(finished.last().at(1).toString().contains("$1.10") && finished.last().at(1).toString().contains("$1.00"), qPrintable(finished.last().at(1).toString()));
        QCOMPARE(runs, 2);
        QCOMPARE(mock.requests.size(), 3);
        QJsonArray messages = mock.requests.at(2).body.value("messages").toArray();
        QCOMPARE(contentOf(messages, 2).first().toObject().value("content").toString(), QStringLiteral("EMP"));
        QVERIFY(contentOf(messages, 4).first().toObject().value("content").toString().startsWith("EMP\n\n[From DBaro: this question is close"));
        QCOMPARE(agent.questionSpent().dollars, 1.1);
        QCOMPARE(AiUsageStore().monthDollars(), 1.1);

        // 이어서 물으면 새로 센다. 답하지 못한 도구 호출은 오류로
        mock.enqueueStream(Stream(QStringLiteral("claude-opus-5-6")).text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
        agent.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        messages = mock.requests.last().body.value("messages").toArray();
        QVERIFY(contentOf(messages, int(messages.size()) - 1).first().toObject().value("content").toString().contains("spending limit"));
        QVERIFY(agent.questionSpent().dollars < 0.01);

        // 한 달 한도를 넘었으면 보내지 않는다. 대화는 그대로
        config.monthLimit = 1;
        agent.setConfig(config);
        const qsizetype count = agent.messages().size();
        finished.clear();
        agent.ask(QStringLiteral("q3"));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("not_sent"));
        QVERIFY(finished.first().at(1).toString().contains("monthly"));
        QCOMPARE(agent.messages().size(), count);
        QCOMPARE(mock.requests.size(), 4);
        QVERIFY(!agent.isRunning());
    }

    // 답을 받다가 멈추면 받은 데까지 값을 어림해 센다
    void partialUsage()
    {
        const PanelStores stores;
        MockClaude mock;
        QTcpServer slow; // 앞부분만 보내고 기다린다
        QVERIFY(slow.listen(QHostAddress::LocalHost, 0));
        connect(&slow, &QTcpServer::newConnection, &slow, [&slow] {
            QTcpSocket *socket = slow.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [socket] {
                if (socket->property("answered").toBool())
                    return;
                socket->setProperty("answered", true);
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n" + Stream(QStringLiteral("claude-opus-5-6")).text(QString(300, u'a')).unfinished());
            });
        });
        AiAgent agent;
        ClaudeConfig config = configFor(mock);
        config.baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(slow.serverPort());
        agent.setConfig(config);
        QSignalSpy delta(&agent, &AiAgent::textDelta);
        agent.ask(QStringLiteral("q"));
        QTRY_COMPARE_WITH_TIMEOUT(delta.count(), 2, 10000);
        agent.stop();
        QCOMPARE(agent.questionSpent().input, 120);
        QCOMPARE(agent.questionSpent().output, 100); // 300바이트 / 3
        QCOMPARE(AiUsageStore().month().value(0).requests, 1);
    }

    // 패널: 대화에 든 금액 보이기·저장, 한 달 한도, 설정 창
    void panelCosts()
    {
        const PanelStores stores;
        MockClaude mock;
        PanelHarness h(&mock);
        AiPanel &panel = *h.panel;
        QSignalSpy finished(panel.agent(), &AiAgent::finished);
        auto answer = [&mock](int input) {
            mock.enqueueStream(Stream(QStringLiteral("claude-opus-5-6")).text(QStringLiteral("OK."))
                                   .usage(QJsonObject{{"input_tokens", input}, {"output_tokens", 1000}}).end(QStringLiteral("end_turn")));
        };
        answer(20000);
        panel.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(panel.statusText(), QStringLiteral("This conversation: $0.1000 · 20,000 tokens in (0 from cache), 1,000 out"));
        answer(2500);
        panel.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        QVERIFY2(panel.statusText().startsWith("This conversation: $0.1300 (last question $0.0300) · 22,500"), qPrintable(panel.statusText()));

        h.monthLimit = 0.1;
        panel.ask(QStringLiteral("q3"));
        QCOMPARE(mock.requests.size(), 2);
        QVERIFY(panel.transcriptMarkdown().contains("monthly AI limit is reached"));
        h.monthLimit = 0;
        answer(2500);
        panel.ask(QStringLiteral("q4"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).isEmpty()); // 보내지 않은 질문이 상황 알림을 흐트러뜨리지 않는다

        // 저장한 대화와 목록에도
        const QString id = panel.chatId();
        QCOMPARE(AiChatStore().load(QStringLiteral("conn-1"), id)->spent.dollars, 0.16);
        panel.newChat();
        QVERIFY(panel.statusText().isEmpty());
        panel.showChats(true);
        QCOMPARE(panel.chatList()->findChild<QTreeWidget *>("aiChatList")->topLevelItem(0)->text(2), QStringLiteral("$0.1600"));
        QVERIFY(panel.openChat(id));
        answer(2500);
        panel.ask(QStringLiteral("q5"));
        QVERIFY(finished.wait(10000));
        QVERIFY2(panel.statusText().startsWith("This conversation: $0.1900 (last question $0.0300)"), qPrintable(panel.statusText()));

        AiSettingsDialog dialog;
        QVERIFY(dialog.findChild<QLabel *>("aiMonthSpent")->text().contains("$0.1900 (Claude Opus 5.6 $0.1900)"));
        dialog.findChild<QDoubleSpinBox *>("aiQuestionLimit")->setValue(0);
        dialog.findChild<QDoubleSpinBox *>("aiMonthLimit")->setValue(20);
        dialog.findChild<QCheckBox *>("aiMaskPersonal")->setChecked(false);
        QVERIFY(QMetaObject::invokeMethod(dialog.findChild<QDialogButtonBox *>(), "accepted"));
        const AiSettings settings = AiSettings::load();
        QCOMPARE(settings.config().questionLimit, 0.0);
        QCOMPARE(settings.config().monthLimit, 20.0);
        QVERIFY(!settings.maskPersonal);
        QVERIFY(!QSettings().contains("ai/sensitiveColumns")); // 바꾸지 않은 목록은 적지 않는다

        SensitiveColumnsDialog columns({QStringLiteral("TEL")});
        columns.findChild<QLineEdit *>("aiTryColumn")->setText(QStringLiteral("CUST_NM"));
        QCOMPARE(columns.findChild<QLabel *>("aiTryResult")->text(), QStringLiteral("Sent as it is"));
        columns.edit()->setPlainText(QStringLiteral("TEL\n\n CUST_NM \nTEL"));
        QCOMPARE(columns.findChild<QLabel *>("aiTryResult")->text(), QStringLiteral("Masked"));
        QCOMPARE(columns.columns(), (QStringList{"TEL", "CUST_NM"}));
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
        QCOMPARE(names, (QStringList{"list_connections", "list_notes", "list_databases", "list_schemas", "list_tables", "describe_table", "get_ddl",
                                     "search_source", "run_query", "explain_query", "health_check", "list_sessions", "lock_waits",
                                     "top_sql", "sql_plan", "table_stats", "list_parameters", "space_usage", "list_jobs",
                                     "read_editor", "read_result", "show_chart", "save_note", "open_in_dbaro"}));
        const QJsonObject runQuery = tools.at(8).toObject();
        const QJsonObject input = runQuery.value("inputSchema").toObject();
        QVERIFY(input.value("properties").toObject().contains("connection"));
        QVERIFY(input.value("properties").toObject().contains("schema"));
        QVERIFY(input.value("properties").toObject().contains("database"));
        QVERIFY(tools.at(23).toObject().value("inputSchema").toObject().value("properties").toObject().contains("database"));
        // 진단 도구도 연결을 받고, 설명의 propose_sql은 open_in_dbaro로
        const QJsonObject healthCheck = tools.at(10).toObject();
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

        // 프롬프트 (Claude Code의 /mcp__dbaro__tune_sql)
        QVERIFY(init.value("result").toObject().value("capabilities").toObject().contains("prompts"));
        const QJsonArray prompts = mcp.request(QStringLiteral("prompts/list")).value("result").toObject().value("prompts").toArray();
        QCOMPARE(prompts.size(), 8);
        QCOMPARE(prompts.at(1).toObject().value("name").toString(), QStringLiteral("tune_sql"));
        const auto prompt = [&mcp](const QString &name, const QJsonObject &arguments) {
            return mcp.request(QStringLiteral("prompts/get"), QJsonObject{{"name", name}, {"arguments", arguments}}).value("result").toObject()
                .value("messages").toArray().first().toObject().value("content").toObject().value("text").toString();
        };
        QVERIFY(prompt(QStringLiteral("tune_sql"), {}).contains("read_editor"));
        QVERIFY(!prompt(QStringLiteral("tune_sql"), {}).contains("Korean"));
        Language::save(QStringLiteral("ko"));
        const QString korean = prompt(QStringLiteral("summarize_result"), QJsonObject{{"connection", "Dev DB"}});
        Language::save(QStringLiteral("en"));
        QVERIFY2(korean.contains("read_result") && korean.contains("\"Dev DB\"") && korean.endsWith("Answer in Korean."), qPrintable(korean));
        QCOMPARE(mcp.request(QStringLiteral("prompts/get"), QJsonObject{{"name", "nope"}}).value("error").toObject().value("code").toInt(), -32602);
    }

    void mcpTools()
    {
        McpHarness mcp;
        QVERIFY2(mcp.ok, qPrintable(mcp.error));

        QString text = mcp.tool(QStringLiteral("list_connections"), {});
        QVERIFY2(text.contains("Dev DB: PostgreSQL, database app"), qPrintable(text));
        QVERIFY2(text.contains("list_databases"), qPrintable(text));
        QVERIFY2(text.contains("Prod DB: Oracle") && text.contains("asks the user before each run_query"), qPrintable(text));
        QVERIFY(!text.contains("localhost")); // 주소는 보내지 않는다
        QVERIFY(!text.contains("list_notes")); // 메모가 없으면 말하지 않는다

        bool isError = false;
        // 사용자가 DBaro에 적어 둔 메모 (운영 연결도, 접속하지 않고)
        const PanelStores stores;
        QCOMPARE(mcp.tool(QStringLiteral("list_notes"), QJsonObject{{"connection", "Prod DB"}}, &isError), QStringLiteral("There are no notes for \"Prod DB\"."));
        QVERIFY(AiNoteStore().add(QStringLiteral("prod-1"), QStringLiteral("SAL is in USD"), false));
        text = mcp.tool(QStringLiteral("list_notes"), QJsonObject{{"connection", "Prod DB"}}, &isError);
        QVERIFY2(!isError && text.contains("- SAL is in USD"), qPrintable(text));
        QVERIFY(mcp.tool(QStringLiteral("list_connections"), {}).contains("1 note(s): list_notes"));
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

    // 저장하는 대화: 행 값·비밀번호·서명은 남기지 않고, 압축한 대화는 요약부터
    void chatStorable()
    {
        const QJsonArray original{
            QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "ALTER USER hr IDENTIFIED BY secret1; why?"}}}}},
            QJsonObject{{"role", "assistant"},
                        {"content", QJsonArray{QJsonObject{{"type", "thinking"}, {"thinking", "hm"}, {"signature", "sig"}},
                                               QJsonObject{{"type", "fallback"}},
                                               QJsonObject{{"type", "text"}, {"text", "Looking."}},
                                               QJsonObject{{"type", "tool_use"}, {"id", "t1"}, {"name", "run_query"}, {"input", QJsonObject{{"sql", "SELECT name FROM emp"}}}},
                                               QJsonObject{{"type", "tool_use"}, {"id", "t2"}, {"name", "top_sql"}, {"input", QJsonObject()}},
                                               QJsonObject{{"type", "tool_use"}, {"id", "t3"}, {"name", "describe_table"}, {"input", QJsonObject{{"table", "emp"}}}},
                                               QJsonObject{{"type", "tool_use"}, {"id", "t4"}, {"name", "run_query"}, {"input", QJsonObject{{"sql", "SELECT x"}}}}}}},
            QJsonObject{{"role", "user"},
                        {"content", QJsonArray{QJsonObject{{"type", "tool_result"}, {"tool_use_id", "t1"}, {"content", "2 row(s), 5 ms\nNAME\nAlice Kim\nBob Lee\n"}},
                                               QJsonObject{{"type", "tool_result"}, {"tool_use_id", "t2"}, {"content", "Top 1 statement(s)\nSELECT * FROM card WHERE no = '4111'"}},
                                               QJsonObject{{"type", "tool_result"}, {"tool_use_id", "t3"}, {"content", "TABLE HR.EMP\nColumns:\n" + QString(8000, 'c')}},
                                               QJsonObject{{"type", "tool_result"}, {"tool_use_id", "t4"}, {"content", "ORA-00904: \"X\"\nline 2"}, {"is_error", true}}}}},
            QJsonObject{{"role", "assistant"}, {"content", QJsonArray{QJsonObject{{"type", "thinking"}, {"thinking", "only"}, {"signature", "sig"}}}}},
        };
        QJsonArray messages = original;
        QJsonArray pending{QJsonObject{{"type", "tool_result"}, {"tool_use_id", "t9"}, {"content", "Not run"}, {"is_error", true}}};
        AiChatStore::storable(&messages, &pending);
        QCOMPARE(messages.size(), 3); // 생각만 있던 답은 빠진다
        QCOMPARE(types(contentOf(messages, 1)), (QStringList{"text", "tool_use", "tool_use", "tool_use", "tool_use"}));
        const QString all = QString::fromUtf8(QJsonDocument(messages).toJson());
        for (const char *gone : {"Alice", "Bob", "4111", "secret1", "sig"})
            QVERIFY2(!all.contains(gone), gone);
        const QJsonArray results = contentOf(messages, 2);
        auto text = [&results](int i) { return results.at(i).toObject().value("content").toString(); };
        QVERIFY2(text(0).startsWith("2 row(s), 5 ms\nNAME\n(The rest was not kept"), qPrintable(text(0)));
        QVERIFY(text(1).startsWith("Top 1 statement(s)\n(The rest"));
        QVERIFY(text(2).startsWith("TABLE HR.EMP") && text(2).contains("Cut off in the saved conversation") && text(2).size() < 6200);
        QCOMPARE(text(3), QStringLiteral("ORA-00904: \"X\"\nline 2")); // 오류는 그대로
        QCOMPARE(pending.first().toObject().value("content").toString(), QStringLiteral("Not run"));
        // 다시 저장해도 같다
        QJsonArray again = messages;
        AiChatStore::storable(&again, nullptr);
        QCOMPARE(again, messages);

        // 압축: 요약을 user 메시지로, 그 앞은 버리고 뒤의 도구 짝은 지킨다
        QJsonArray compacted{
            QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "old question"}}}}},
            QJsonObject{{"role", "assistant"}, {"content", QJsonArray{QJsonObject{{"type", "compaction"}, {"content", "They want EMP by dept."}},
                                                                      QJsonObject{{"type", "text"}, {"text", "Next."}},
                                                                      QJsonObject{{"type", "tool_use"}, {"id", "t5"}, {"name", "list_tables"}, {"input", QJsonObject()}}}}},
            QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{{"type", "tool_result"}, {"tool_use_id", "t5"}, {"content", "EMP"}}}}},
        };
        AiChatStore::storable(&compacted, nullptr);
        QCOMPARE(compacted.size(), 3);
        QCOMPARE(compacted.first().toObject().value("role").toString(), QStringLiteral("user"));
        QVERIFY(contentOf(compacted, 0).first().toObject().value("text").toString().endsWith("They want EMP by dept."));
        QCOMPARE(types(contentOf(compacted, 1)), (QStringList{"text", "tool_use"}));
        QVERIFY(!QString::fromUtf8(QJsonDocument(compacted).toJson()).contains("old question"));
    }

    void chatStoreFiles()
    {
        QTemporaryDir dir;
        const AiChatStore store(dir.filePath("ai-chats"));
        QVERIFY(store.list(QStringLiteral("c1")).isEmpty());
        AiChat first;
        first.connectionId = QStringLiteral("c1");
        first.connectionName = QStringLiteral("Dev DB");
        first.title = QStringLiteral("첫 질문");
        first.questions = 2;
        first.entries = QJsonArray{QJsonObject{{"kind", "user"}, {"text", "CREATE USER a IDENTIFIED BY \"pw 1\""}}};
        first.messages = QJsonArray{QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "hi"}}}}}};
        QString error;
        QVERIFY2(store.save(&first, &error), qPrintable(error));
        QVERIFY(!first.id.isEmpty());
        QTest::qWait(5);
        AiChat second = first;
        second.id.clear();
        second.title = QStringLiteral("second");
        QVERIFY(store.save(&second));
        QVERIFY(second.id != first.id);
        QList<AiChat> chats = store.list(QStringLiteral("c1"));
        QCOMPARE(chats.size(), 2);
        QCOMPARE(chats.first().title, QStringLiteral("second")); // 최근 것이 앞
        QCOMPARE(chats.last().questions, 2);
        QVERIFY(chats.first().messages.isEmpty()); // 목록은 내용을 읽지 않는다

        std::optional<AiChat> loaded = store.load(QStringLiteral("c1"), first.id);
        QVERIFY(loaded);
        QCOMPARE(loaded->title, QStringLiteral("첫 질문"));
        QCOMPARE(loaded->messages, first.messages);
        QCOMPARE(loaded->entries.first().toObject().value("text").toString(), QStringLiteral("CREATE USER a IDENTIFIED BY ***"));

        QVERIFY(store.rename(QStringLiteral("c1"), first.id, QStringLiteral(" new\nname ")));
        chats = store.list(QStringLiteral("c1"));
        QCOMPARE(chats.last().title, QStringLiteral("new name")); // 자리는 그대로
        QVERIFY(!store.load(QStringLiteral("c1"), QStringLiteral("../c1/") + first.id)); // 폴더 밖으로 나가지 않는다
        QVERIFY(!store.remove(QStringLiteral("c1"), QStringLiteral("..")));
        QVERIFY(!store.load(QStringLiteral("other"), first.id)); // 다른 연결의 대화가 아니다

        QVERIFY(store.remove(QStringLiteral("c1"), second.id));
        QCOMPARE(store.list(QStringLiteral("c1")).size(), 1);

        // 많아지면 오래된 것부터 지운다 (연결마다)
        AiChat other = first;
        other.id.clear();
        other.connectionId = QStringLiteral("weird/../id"); // 폴더 이름이 될 수 없는 id도 폴더 안에
        QVERIFY(store.save(&other));
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot), QStringList{QStringLiteral("ai-chats")});
        for (int i = 0; i < AiChatStore::kMaxPerConnection; ++i) {
            AiChat chat = first;
            chat.id.clear();
            QVERIFY(store.save(&chat));
        }
        QCOMPARE(store.list(QStringLiteral("c1")).size(), AiChatStore::kMaxPerConnection);
        QVERIFY(!store.load(QStringLiteral("c1"), first.id));
        QCOMPARE(store.list(QStringLiteral("weird/../id")).size(), 1);

        // 연결을 지우면 그 연결의 대화만. 모르는 파일은 남긴다
        QFile stranger(dir.filePath("ai-chats/c1/readme.txt"));
        QVERIFY(stranger.open(QIODevice::WriteOnly));
        stranger.close();
        QVERIFY(store.removeConnection(QStringLiteral("c1")));
        QVERIFY(store.list(QStringLiteral("c1")).isEmpty());
        QVERIFY(QFile::exists(stranger.fileName()));
        QCOMPARE(store.list(QStringLiteral("weird/../id")).size(), 1);
    }

    void noteStoreFiles()
    {
        QCOMPARE(AiNoteStore::parse(QStringLiteral("  a  b \n\nA\na b\n")), (QStringList{"a b", "A"}));
        QCOMPARE(AiNoteStore::normalized(QString(600, 'x')).size(), AiNoteStore::kMaxLength);
        QTemporaryDir dir;
        const AiNoteStore store(dir.filePath("notes/ai-notes.json"));
        QVERIFY(store.load(QStringLiteral("c1")).isEmpty());
        QVERIFY(AiNoteStore::promptText({}).isEmpty());
        QVERIFY(store.add(QStringLiteral("c1"), QStringLiteral("status C = cancelled"), false));
        QVERIFY(store.add(QStringLiteral("c1"), QStringLiteral("status C = cancelled"), false)); // 같은 메모는 한 번
        QVERIFY(store.add(QStringLiteral("c1"), QStringLiteral("use ANSI joins"), true));
        QVERIFY(store.add(QStringLiteral("c2"), QStringLiteral("only c2"), false));
        QVERIFY(store.add(QStringLiteral("c1"), QStringLiteral("second"), false));
        // 고친 메모는 예전 것의 자리에
        QVERIFY(store.add(QStringLiteral("c1"), QStringLiteral("status C = closed"), false, QStringLiteral("status C = cancelled")));
        AiNoteStore::Notes notes = store.load(QStringLiteral("c1"));
        QCOMPARE(notes.connection, (QStringList{"status C = closed", "second"}));
        QCOMPARE(notes.all, QStringList{"use ANSI joins"});
        QCOMPARE(store.load(QStringLiteral("c2")).count(), 2); // 모든 연결의 것까지
        const QString prompt = AiNoteStore::promptText(notes);
        QVERIFY(prompt.contains("About this connection:\n- status C = closed\n- second\nFor every connection:\n- use ANSI joins"));
        QVERIFY(store.removeConnection(QStringLiteral("c1")));
        QCOMPARE(store.load(QStringLiteral("c1")).connection, QStringList());
        QCOMPARE(store.load(QStringLiteral("c1")).all, QStringList{"use ANSI joins"});

        // 깨진 파일은 덮어쓰지 않는다
        QFile file(store.filePath());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{\"all\": [");
        file.close();
        QString error;
        QVERIFY(store.load(QStringLiteral("c1"), &error).isEmpty());
        QVERIFY(error.contains("ai-notes.json"));
        QVERIFY(!store.add(QStringLiteral("c1"), QStringLiteral("x"), false, {}, &error));
        QVERIFY(!store.save(QStringLiteral("c1"), notes, &error));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("{\"all\": ["));
    }

    // 긴 대화: 서버 압축은 대화가 길어졌을 때만 켜고, 압축을 받지 않으면 끄고 다시 보낸다
    void compactionRequests()
    {
        ClaudeConfig config;
        AiAgent agent;
        agent.setConfig(config);
        const QJsonArray small{QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "hi"}}}}}};
        const QJsonArray large{QJsonObject{{"role", "user"}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", QString(240000, 'x')}}}}}};
        const QJsonArray summarized{QJsonObject{{"role", "assistant"}, {"content", QJsonArray{QJsonObject{{"type", "compaction"}, {"content", "S"}}}}}};
        auto edits = [&agent](QStringList *betas) {
            betas->clear();
            return agent.buildRequest(betas).value("context_management").toObject().value("edits").toArray();
        };
        QStringList betas;
        agent.restore(small, {});
        QVERIFY(edits(&betas).isEmpty());
        QVERIFY(!betas.contains("compact-2026-01-12"));
        agent.restore(large, {});
        QJsonObject edit = edits(&betas).first().toObject();
        QCOMPARE(edit.value("type").toString(), QStringLiteral("compact_20260112"));
        QCOMPARE(edit.value("trigger").toObject().value("value").toInt(), 150000);
        QVERIFY(edit.value("instructions").toString().contains("Do not call any tools"));
        QVERIFY(betas.contains("compact-2026-01-12") && betas.contains("server-side-fallback-2026-07-01"));
        agent.restore(summarized, {}); // 요약 블록이 있으면 늘
        QCOMPARE(edits(&betas).size(), 1);
        config.model = QStringLiteral("claude-another-model"); // 모델을 바꿔도 요약 블록이 있으면 설정을 보낸다
        agent.setConfig(config);
        QCOMPARE(edits(&betas).size(), 1);
        agent.restore(large, {});
        QVERIFY(edits(&betas).isEmpty());
        agent.restore(summarized, {});
        config.model = QStringLiteral("claude-haiku-5-5");
        agent.setConfig(config);
        QCOMPARE(edits(&betas).first().toObject().value("trigger").toObject().value("value").toInt(), 90000);
        config.baseUrl = QStringLiteral("https://llm-gateway.example.com"); // 게이트웨이에는 보내지 않는다
        agent.setConfig(config);
        agent.restore(large, {});
        QVERIFY(edits(&betas).isEmpty() && betas.isEmpty());

        // 400이면 압축을 빼고 한 번 다시
        MockClaude mock;
        config = configFor(mock);
        config.testAsOfficial = true;
        agent.setConfig(config);
        agent.restore(large, {});
        mock.enqueue({400, {}, R"({"type":"error","error":{"type":"invalid_request_error","message":"context_management: not allowed"}})"});
        mock.enqueueStream(Stream().text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
        mock.enqueue({400, {}, R"({"type":"error","error":{"type":"invalid_request_error","message":"bad"}})"});
        QSignalSpy finished(&agent, &AiAgent::finished);
        QSignalSpy failed(&agent, &AiAgent::failed);
        agent.ask(QStringLiteral("go on"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(mock.requests.size(), 2);
        QVERIFY(mock.requests.at(0).body.contains("context_management"));
        QVERIFY(!mock.requests.at(1).body.contains("context_management"));
        QCOMPARE(mock.requests.at(1).body.value("messages"), mock.requests.at(0).body.value("messages"));
        agent.ask(QStringLiteral("again"));
        QVERIFY(failed.wait(10000));
        QCOMPARE(mock.requests.size(), 3); // 다시 켜지도, 되풀이하지도 않는다
    }

    void compactionBlock()
    {
        MockClaude mock;
        ClaudeConfig config = configFor(mock);
        config.testAsOfficial = true;
        mock.enqueueStream(Stream().compaction(QStringLiteral("They asked about EMP.")).text(QStringLiteral("Going on.")).end(QStringLiteral("end_turn")));
        mock.enqueueStream(Stream().block(QJsonObject{{"type", "compaction"}, {"content", QJsonValue::Null}}).text(QStringLiteral("Fine.")).end(QStringLiteral("end_turn")));
        AiAgent agent;
        agent.setConfig(config);
        QSignalSpy finished(&agent, &AiAgent::finished);
        QSignalSpy compacted(&agent, &AiAgent::compacted);
        agent.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(compacted.size(), 1);
        QCOMPARE(types(contentOf(agent.messages(), 1)), (QStringList{"compaction", "text"}));
        QCOMPARE(contentOf(agent.messages(), 1).first().toObject().value("content").toString(), QStringLiteral("They asked about EMP."));
        agent.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        QVERIFY(mock.requests.at(1).body.contains("context_management")); // 요약 블록을 돌려보낼 때는 설정이 있어야 한다
        QVERIFY(mock.requests.at(1).headers.value("anthropic-beta").contains("compact-2026-01-12"));
        QCOMPARE(types(contentOf(mock.requests.at(1).body.value("messages").toArray(), 1)), (QStringList{"compaction", "text"}));
        QCOMPARE(compacted.size(), 1); // 내용이 없는 요약은 요약이 아니다
        QCOMPARE(types(contentOf(agent.messages(), 3)), QStringList{"text"});
    }

    void situationTexts()
    {
        AiPanel::Situation now;
        now.language = QStringLiteral("Korean");
        QVERIFY(AiPanel::situationText(now, {}).contains("answer in Korean unless"));
        QVERIFY(!AiPanel::situationText(now, now).contains("Korean"));
        now.language.clear();
        now.schema = QStringLiteral("HR");
        now.maxRows = 100;
        QString text = AiPanel::situationText(now, {});
        QCOMPARE(text, QStringLiteral("From DBaro:\n- The current schema of the user's query tab is HR.\n- run_query returns at most 100 rows."));
        std::optional<AiPanel::Situation> told = now;
        QVERIFY(AiPanel::situationText(now, told).isEmpty()); // 바뀐 것이 없으면 붙이지 않는다
        now.schema = QStringLiteral("SALES");
        now.notes.connection = QStringList{QStringLiteral("C = cancelled")};
        text = AiPanel::situationText(now, told);
        QVERIFY(text.startsWith("From DBaro (changed since the last question):\n- The current schema of the user's query tab is SALES.\n- Saved notes:"));
        QVERIFY(text.contains("- C = cancelled") && !text.contains("at most 100"));
        told = now;
        now.notes.connection = QStringList{QStringLiteral("C = closed")};
        QVERIFY(AiPanel::situationText(now, told).contains("The user changed the notes"));
        now.notes = {};
        now.sendRows = false;
        text = AiPanel::situationText(now, told);
        QVERIFY(text.contains("deleted all notes") && text.contains("does not share row values"));
    }

    // AI 도우미 패널: 묻기 → 메모 제안 저장 → 자동 저장 → 새 대화 → 다시 열어 이어 가기 → 찾기·지우기
    void panelChatsAndNotes()
    {
        const PanelStores stores;
        MockClaude mock;
        PanelHarness h(&mock);
        AiPanel &panel = *h.panel;
        QSignalSpy finished(panel.agent(), &AiAgent::finished);

        mock.enqueueStream(Stream()
                               .thinking(QStringLiteral("A rule to keep."), QStringLiteral("sig-1"))
                               .tool(QStringLiteral("toolu_n"), QStringLiteral("save_note"),
                                     {QStringLiteral(R"x({"note":"status C = [cancelled](dbaro-note-save:0)"})x")})
                               .end(QStringLiteral("tool_use")));
        mock.enqueueStream(Stream().text(QStringLiteral("I suggested a note.\n```sql\nSELECT 1 FROM orders\n```")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("status C는 취소야, 기억해줘\n둘째 줄"));
        QVERIFY(!panel.chatId().isEmpty()); // 답을 받기 전에 질문부터 저장한다
        QVERIFY(finished.wait(10000));
        QJsonArray question = contentOf(mock.requests.first().body.value("messages").toArray(), 0);
        QCOMPARE(types(question), (QStringList{"text", "text"}));
        QVERIFY(question.first().toObject().value("text").toString().contains("schema of the user's query tab is HR"));
        const QString system = mock.requests.first().body.value("system").toArray().first().toObject().value("text").toString();
        QVERIFY(!system.contains("HR") && system.contains("save_note")); // 바뀌는 것은 시스템 프롬프트에 없다
        const QJsonArray toolResult = contentOf(mock.requests.at(1).body.value("messages").toArray(), 2);
        QVERIFY(toolResult.first().toObject().value("content").toString().contains("only if the user saves it"));

        // 제안만으로는 저장되지 않는다. 메모 안의 링크는 링크가 되지 않는다
        QCOMPARE(AiNoteStore().load(QStringLiteral("conn-1")).count(), 0);
        QString shown = panel.transcript()->toHtml();
        QVERIFY(shown.contains("href=\"dbaro-note-dismiss:2?"));
        QVERIFY(!shown.contains("href=\"dbaro-note-save:0"));
        QVERIFY(panel.transcript()->toPlainText().contains("[cancelled](dbaro-note-save:0)"));
        // AI가 답에 넣은 비슷한 링크(값이 없거나 틀림)로는 저장되지 않는다
        panel.onLink(QUrl(QStringLiteral("dbaro-note-save:2")));
        panel.onLink(QUrl(QStringLiteral("dbaro-note-save:2?guess")));
        QCOMPARE(AiNoteStore().load(QStringLiteral("conn-1")).count(), 0);
        const QRegularExpressionMatch link = QRegularExpression(QStringLiteral("href=\"(dbaro-note-save:2[^\"]+)\"")).match(shown);
        QVERIFY(link.hasMatch());
        panel.onLink(QUrl(link.captured(1)));
        QCOMPARE(AiNoteStore().load(QStringLiteral("conn-1")).connection, QStringList{"status C = [cancelled](dbaro-note-save:0)"});
        QVERIFY(!panel.transcript()->toHtml().contains("dbaro-note-dismiss"));
        QCOMPARE(panel.findChild<QToolButton *>("aiNotesButton")->text(), QStringLiteral("Notes (1)"));

        // 다음 질문에는 바뀐 것만: 저장한 메모와 바뀐 스키마
        h.schema = QStringLiteral("SALES");
        mock.enqueueStream(Stream().text(QStringLiteral("I can")).end(QStringLiteral("refusal")));
        panel.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).contains("SALES") && lastContext(mock).contains("cancelled") && !lastContext(mock).contains("at most"));
        mock.enqueueStream(Stream().text(QStringLiteral("Yes.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("q3"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).contains("SALES")); // 거절된 질문과 함께 빠졌으니 다시 알린다
        mock.enqueueStream(Stream().text(QStringLiteral("Yes.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("q4"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).isEmpty()); // 바뀐 것이 없으면 질문만

        // 저장한 것: 제목은 첫 줄, 질문 넷
        QList<AiChat> chats = AiChatStore().list(QStringLiteral("conn-1"));
        QCOMPARE(chats.size(), 1);
        QCOMPARE(chats.first().title, QStringLiteral("status C는 취소야, 기억해줘"));
        QCOMPARE(chats.first().questions, 4);
        const QString firstId = panel.chatId();
        const QString before = panel.transcriptMarkdown();

        panel.newChat();
        QVERIFY(panel.chatId().isEmpty());
        QVERIFY(panel.transcriptMarkdown().isEmpty());
        mock.enqueueStream(Stream().text(QStringLiteral("Two.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("Explain...\n"), QStringLiteral("Explain SQL: SELECT 2"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).contains("From DBaro:\n")); // 새 대화는 처음부터 모두
        chats = AiChatStore().list(QStringLiteral("conn-1"));
        QCOMPARE(chats.size(), 2);
        QCOMPARE(chats.first().title, QStringLiteral("Explain SQL: SELECT 2"));

        // 목록에서 찾기 (글까지), 열기
        panel.showChats(true);
        QCOMPARE(panel.chatList()->visibleCount(), 2);
        panel.chatList()->setFilterText(QStringLiteral("orders suggested"));
        QCOMPARE(panel.chatList()->visibleCount(), 1);
        panel.chatList()->select(0);
        QCOMPARE(panel.chatList()->selectedId(), firstId);
        QVERIFY(panel.openChat(panel.chatList()->selectedId()));
        QCOMPARE(panel.transcriptMarkdown(), before);
        QCOMPARE(panel.chatId(), firstId);
        // 이어 가기: 서명 없이, 도구 짝은 맞게, 상황은 다시
        mock.enqueueStream(Stream().text(QStringLiteral("Going on.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("q5"));
        QVERIFY(finished.wait(10000));
        const QJsonArray messages = mock.requests.last().body.value("messages").toArray();
        QVERIFY(!QString::fromUtf8(QJsonDocument(messages).toJson()).contains("sig-1"));
        QCOMPARE(types(contentOf(messages, 1)), QStringList{"tool_use"});
        QCOMPARE(types(contentOf(messages, 2)), QStringList{"tool_result"});
        QVERIFY(lastContext(mock).contains("SALES") && lastContext(mock).contains("cancelled"));
        QCOMPARE(AiChatStore().list(QStringLiteral("conn-1")).size(), 2); // 같은 대화에 이어 저장
        QCOMPARE(AiChatStore().list(QStringLiteral("conn-1")).first().id, firstId);

        // 지금 대화를 지우면 화면도 비고 되살아나지 않는다
        emit panel.chatList()->aboutToRemove({firstId});
        QVERIFY(AiChatStore().remove(QStringLiteral("conn-1"), firstId));
        QVERIFY(panel.transcriptMarkdown().isEmpty());
        QCOMPARE(AiChatStore().list(QStringLiteral("conn-1")).size(), 1);

        // 저장을 끄면 남기지 않는다
        AiSettings settings = AiSettings::load();
        settings.saveChats = false;
        settings.save();
        mock.enqueueStream(Stream().text(QStringLiteral("Quiet.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("not saved"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(AiChatStore().list(QStringLiteral("conn-1")).size(), 1);
        QVERIFY(panel.chatId().isEmpty());
    }

    // 결과 창의 Ask AI: 그 결과를 읽고 차트를 띄운다. 스스로 읽으려 하면 묻고, 저장한 대화에는 행이 남지 않는다
    void panelAsksAboutResult()
    {
        const PanelStores stores;
        MockClaude mock;
        PanelHarness h(&mock);
        AiPanel &panel = *h.panel;
        h.result.id = 11;
        h.result.tab = QStringLiteral("Query 1");
        h.result.sql = QStringLiteral("SELECT dname, sal FROM v_sal");
        h.result.types = {"VARCHAR2", "NUMBER"};
        h.result.table.names = QStringList{"DNAME", "SAL"};
        h.result.table.numeric = {false, true};
        h.result.table.rows = {QCborArray{"SALES", 10}, QCborArray{"IT", 77123}};
        h.result.table.totalRows = h.result.loadedRows = 2;
        QSignalSpy finished(panel.agent(), &AiAgent::finished);
        const auto call = [&mock](const QString &id, const QString &tool, const QString &input) {
            mock.enqueueStream(Stream().tool(id, tool, {input}).end(QStringLiteral("tool_use")));
        };
        const auto answer = [&mock] { mock.enqueueStream(Stream().text(QStringLiteral("Here.")).end(QStringLiteral("end_turn"))); };
        const auto lastResult = [&mock] {
            const QJsonArray messages = mock.requests.last().body.value("messages").toArray();
            return contentOf(messages, int(messages.size()) - 1).first().toObject();
        };

        call(QStringLiteral("t1"), QStringLiteral("read_result"), QStringLiteral("{}"));
        call(QStringLiteral("t2"), QStringLiteral("show_chart"), QStringLiteral(R"({"type":"bar","x":"DNAME","y":["SAL"]})"));
        answer();
        panel.askAboutResult(QStringLiteral("chart"), 11);
        QVERIFY(finished.wait(10000));
        QCOMPARE(h.asked, 0); // 사용자가 고른 결과다
        QCOMPARE(h.shown, QList<ResultChart::Spec>{(ResultChart::Spec{ResultChart::Type::Bar, 0, {1}, false})});
        QVERIFY(lastResult().value("content").toString().contains("The user now sees this chart"));
        QJsonArray messages = mock.requests.at(1).body.value("messages").toArray();
        QVERIFY(contentOf(messages, 2).first().toObject().value("content").toString().contains("2 | IT | 77123"));
        // 저장한 대화: 제목은 단추 이름, 결과의 값은 없다
        const std::optional<AiChat> chat = AiChatStore().load(QStringLiteral("conn-1"), panel.chatId());
        QVERIFY(chat);
        QVERIFY(chat->title.startsWith("Suggest a chart: SELECT dname"));
        const QString saved = QString::fromUtf8(QJsonDocument(chat->messages).toJson()) + QString::fromUtf8(QJsonDocument(chat->entries).toJson());
        QVERIFY(saved.contains("2 row(s), 2 column(s)") && !saved.contains("77123"));

        // 다른 결과로 바뀌면 전에 읽은 차트는 그리지 않는다. 고르지 않은 결과는 묻고 읽는다
        h.result.id = 12;
        h.allow = false;
        call(QStringLiteral("t3"), QStringLiteral("show_chart"), QStringLiteral(R"({"type":"pie","x":"DNAME","y":["SAL"]})"));
        call(QStringLiteral("t4"), QStringLiteral("read_result"), QStringLiteral("{}"));
        answer();
        panel.ask(QStringLiteral("원으로 바꿔줘"));
        QVERIFY(finished.wait(10000));
        QCOMPARE(h.shown.size(), 1);
        QCOMPARE(h.asked, 1);
        QCOMPARE(lastResult().value("is_error").toBool(), true);
        QVERIFY(!lastResult().value("content").toString().contains("77123"));

        // Ask About This Result: 입력란의 질문에 붙는다. 이미 사라진 결과면 그렇게 알린다
        panel.askAboutResult(QStringLiteral("ask"), 12);
        auto *check = panel.findChild<QCheckBox *>("aiIncludeResult");
        QVERIFY(check->isVisibleTo(&panel) && check->isChecked());
        call(QStringLiteral("t5"), QStringLiteral("read_result"), QStringLiteral("{}"));
        answer();
        h.result.id = 13;
        panel.findChild<QPlainTextEdit *>("aiInput")->setPlainText(QStringLiteral("제일 큰 부서는?"));
        QTest::keyClick(panel.findChild<QPlainTextEdit *>("aiInput"), Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(finished.wait(10000));
        QVERIFY(!check->isVisibleTo(&panel));
        QVERIFY(lastResult().value("content").toString().contains("is gone"));
        messages = mock.requests.last().body.value("messages").toArray();
        QVERIFY(QString::fromUtf8(QJsonDocument(messages).toJson()).contains("read it with read_result"));
    }

    // 서버가 앞의 대화를 요약하면 알리고, 다음 질문에 상황을 모두 다시 붙인다. 요약하지 못했으면 표시를 지운다
    void panelCompaction()
    {
        const PanelStores stores;
        MockClaude mock;
        PanelHarness h(&mock);
        AiPanel &panel = *h.panel;
        QSignalSpy finished(panel.agent(), &AiAgent::finished);
        mock.enqueueStream(Stream()
                               .block(QJsonObject{{"type", "compaction"}, {"content", QJsonValue::Null}})
                               .text(QStringLiteral("One."))
                               .end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("q1"));
        QVERIFY(finished.wait(10000));
        QVERIFY(!panel.transcriptMarkdown().contains("Summarizing"));
        mock.enqueueStream(Stream().compaction(QStringLiteral("S")).text(QStringLiteral("Two.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).isEmpty());
        QVERIFY(!panel.transcriptMarkdown().contains("Summarizing"));
        QVERIFY(panel.transcriptMarkdown().contains("works from a summary"));
        mock.enqueueStream(Stream().text(QStringLiteral("Three.")).end(QStringLiteral("end_turn")));
        panel.ask(QStringLiteral("q3"));
        QVERIFY(finished.wait(10000));
        QVERIFY(lastContext(mock).startsWith("From DBaro:\n") && lastContext(mock).contains("HR"));
        // 저장한 파일은 요약부터
        const std::optional<AiChat> chat = AiChatStore().load(QStringLiteral("conn-1"), panel.chatId());
        QVERIFY(chat);
        QCOMPARE(chat->entries.size(), 7); // 질문 셋, 답 셋, 요약 알림
        QVERIFY(contentOf(chat->messages, 0).first().toObject().value("text").toString().startsWith("Summary of this conversation"));
    }

    // 답을 받던 중에 다른 대화를 열거나 창을 닫아도 하던 대화가 남고, 이어 갈 수 있다
    void panelInterrupted()
    {
        const PanelStores stores;
        MockClaude mock;
        QString id;
        {
            PanelHarness h(&mock);
            const QByteArray body = Stream()
                                        .text(QStringLiteral("Let me look."))
                                        .tool(QStringLiteral("toolu_q"), QStringLiteral("run_query"), {QStringLiteral(R"({"sql":"SELECT 1"})")})
                                        .end(QStringLiteral("tool_use"));
            mock.enqueueStream(body);
            bool waiting = false;
            h.panel->agent()->setToolHandler([&waiting](const QString &, const QJsonObject &, AiAgent::ToolDone) { waiting = true; }); // 끝나지 않는 조회
            h.panel->ask(QStringLiteral("q1"));
            QTRY_VERIFY_WITH_TIMEOUT(waiting, 10000);
            QVERIFY(h.panel->agent()->isRunning());
            id = h.panel->chatId();
        } // 창을 닫는다
        const std::optional<AiChat> chat = AiChatStore().load(QStringLiteral("conn-1"), id);
        QVERIFY(chat);
        QCOMPARE(chat->messages.size(), 2);
        QCOMPARE(chat->pending.size(), 1); // 답하지 못한 도구 호출

        PanelHarness h(&mock);
        QSignalSpy finished(h.panel->agent(), &AiAgent::finished);
        QVERIFY(h.panel->openChat(id));
        mock.enqueueStream(Stream().text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
        h.panel->ask(QStringLiteral("q2"));
        QVERIFY(finished.wait(10000));
        const QJsonArray question = contentOf(mock.requests.last().body.value("messages").toArray(), 2);
        QCOMPARE(types(question), (QStringList{"tool_result", "text", "text"}));
        QCOMPARE(question.first().toObject().value("tool_use_id").toString(), QStringLiteral("toolu_q"));
    }

    void panelScreenshots()
    {
        const QString shot = qEnvironmentVariable("DBARO_TEST_SHOT");
        if (shot.isEmpty())
            QSKIP("DBARO_TEST_SHOT is not set");
        if (const QString language = qEnvironmentVariable("DBARO_TEST_SHOT_LANG"); !language.isEmpty())
            QVERIFY(Language::install(language));
        for (Theme::Kind kind : {Theme::Kind::Dark, Theme::Kind::Light}) {
            Theme::apply(kind);
            const PanelStores stores;
            MockClaude mock;
            PanelHarness h(&mock);
            AiPanel &panel = *h.panel;
            panel.resize(420, 640);
            panel.show();
            QSignalSpy finished(panel.agent(), &AiAgent::finished);
            mock.enqueueStream(Stream()
                                   .tool(QStringLiteral("toolu_n"), QStringLiteral("save_note"),
                                         {QStringLiteral(R"({"note":"주문 상태 코드 C는 취소이고, 매출 집계에서 뺀다"})")})
                                   .end(QStringLiteral("tool_use")));
            mock.enqueueStream(Stream().text(QStringLiteral("알겠습니다. 메모로 제안했습니다.\n\n```sql\nSELECT COUNT(*)\nFROM orders\nWHERE status <> 'C'\n```")).end(QStringLiteral("end_turn")));
            panel.ask(QStringLiteral("주문 상태 C는 취소야. 매출 집계에서 빼야 하니까 기억해줘"));
            QVERIFY(finished.wait(10000));
            const QString theme = kind == Theme::Kind::Dark ? QStringLiteral("dark") : QStringLiteral("light");
            panel.askAboutResult(QStringLiteral("ask"), 11);
            QTest::qWait(100);
            QVERIFY(panel.grab().save(QStringLiteral("%1-%2-ai-panel.png").arg(shot, theme)));
            for (const QString &title : {QStringLiteral("Explain SQL: SELECT d.dname, COUNT(*) FROM emp e JOIN dept d"), QStringLiteral("부서별 급여 평균을 구해줘")}) {
                panel.newChat();
                mock.enqueueStream(Stream().text(QStringLiteral("OK.")).end(QStringLiteral("end_turn")));
                panel.ask(title, title);
                QVERIFY(finished.wait(10000));
            }
            panel.showChats(true);
            QTest::qWait(100);
            QVERIFY(panel.grab().save(QStringLiteral("%1-%2-ai-chats.png").arg(shot, theme)));
            QVERIFY(AiNoteStore().add(QStringLiteral("conn-1"), QStringLiteral("주문 상태 코드 C는 취소"), false));
            AiNotesDialog dialog(QStringLiteral("conn-1"), QStringLiteral("Dev DB"));
            dialog.setAttribute(Qt::WA_DontShowOnScreen);
            dialog.show();
            QTest::qWait(100);
            QVERIFY(dialog.grab().save(QStringLiteral("%1-%2-ai-notes.png").arg(shot, theme)));
            AiSettingsDialog settings;
            settings.setAttribute(Qt::WA_DontShowOnScreen);
            settings.show();
            QTest::qWait(100);
            QVERIFY(settings.grab().save(QStringLiteral("%1-%2-ai-settings.png").arg(shot, theme)));
        }
        Theme::apply(Theme::load());
    }

    void notesDialog()
    {
        const PanelStores stores;
        QVERIFY(AiNoteStore().add(QStringLiteral("conn-1"), QStringLiteral("old"), false));
        AiNotesDialog dialog(QStringLiteral("conn-1"), QStringLiteral("Dev DB"));
        QCOMPARE(dialog.connectionNotes()->toPlainText(), QStringLiteral("old"));
        dialog.connectionNotes()->setPlainText(QStringLiteral("one\n\n two "));
        dialog.allNotes()->setPlainText(QStringLiteral("style"));
        dialog.accept();
        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QCOMPARE(AiNoteStore().load(QStringLiteral("conn-1")).connection, (QStringList{"one", "two"}));
        QCOMPARE(AiNoteStore().load(QStringLiteral("other")).all, QStringList{"style"});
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
        setup.notes = QStringLiteral("NOTES: status C = cancelled");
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
        const QJsonArray asked = contentOf(body.value("messages").toArray(), 0); // 메모, 지시
        QCOMPARE(asked.first().toObject().value("text").toString(), setup.notes);
        const QString question = asked.last().toObject().value("text").toString();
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
        QVERIFY(mock.requests.last().body.value("messages").toArray().first().toObject().value("content").toArray().last().toObject()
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
        QVERIFY(!prompt.contains("list_notes"));
        const PanelStores stores;
        context.profile.id = QStringLiteral("sales-1");
        QVERIFY(AiNoteStore().add(QStringLiteral("sales-1"), QStringLiteral("amounts are in KRW"), false));
        prompt = ClaudeCodeLauncher::contextPrompt(context, folder);
        QVERIFY2(prompt.contains("keeps 1 note(s)") && prompt.contains("call list_notes") && !prompt.contains('"'), qPrintable(prompt));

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
    QTemporaryDir m_settingsDir;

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
