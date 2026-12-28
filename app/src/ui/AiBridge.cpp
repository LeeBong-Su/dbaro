#include "AiBridge.h"

#include "AiDbTools.h"
#include "AiPanel.h"
#include "AiResultTools.h"
#include "AppController.h"
#include "MainWindow.h"
#include "SingleInstance.h"
#include "ai/AiNoteStore.h"
#include "ai/AiSettings.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>

namespace AiBridge {

namespace {

constexpr qint64 kMaxRequestBytes = 1024 * 1024;
QString g_serverName;

QJsonObject errorReply(const QString &text)
{
    return {{QStringLiteral("text"), text}, {QStringLiteral("isError"), true}};
}

} // namespace

QString serverName()
{
    return g_serverName.isEmpty() ? SingleInstance::nameFor(QStringLiteral("DBaro-ai")) : g_serverName;
}

void setServerName(const QString &name)
{
    g_serverName = name;
}

Call::Call(const QJsonObject &request, int timeoutMs, QObject *parent, Done done)
    : QObject(parent), m_socket(new QLocalSocket(this)), m_timer(new QTimer(this)), m_done(std::move(done))
{
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, [this] {
        finish(m_connected, m_connected ? errorReply(QStringLiteral("DBaro did not answer in time.")) : QJsonObject());
    });
    connect(m_socket, &QLocalSocket::connected, this, [this, request, timeoutMs] {
        m_connected = true;
        m_timer->start(timeoutMs);
        m_socket->write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    });
    connect(m_socket, &QLocalSocket::readyRead, this, [this] {
        if (m_socket->canReadLine())
            finish(true, QJsonDocument::fromJson(m_socket->readLine()).object());
    });
    const auto gone = [this] {
        // 답을 쓰고 바로 끊었으면 남은 글이 답이다
        if (m_connected && m_socket->canReadLine())
            return finish(true, QJsonDocument::fromJson(m_socket->readLine()).object());
        finish(m_connected, m_connected ? errorReply(QStringLiteral("DBaro was closed before it answered.")) : QJsonObject());
    };
    connect(m_socket, &QLocalSocket::errorOccurred, this, gone);
    connect(m_socket, &QLocalSocket::disconnected, this, gone);
    m_timer->start(3000); // 붙기까지. 붙으면 답을 기다리는 시간으로
    // 붙지 못한 것도 만든 쪽이 돌아간 뒤에 알린다
    QTimer::singleShot(0, this, [this] { m_socket->connectToServer(serverName()); });
}

void Call::cancel()
{
    finish(true, errorReply(QStringLiteral("Cancelled.")));
}

void Call::finish(bool reached, const QJsonObject &reply)
{
    if (!m_done)
        return;
    const Done done = std::move(m_done);
    m_done = nullptr;
    m_timer->stop();
    m_socket->disconnect(this);
    m_socket->abort();
    deleteLater();
    done(reached, reply);
}

Host::Host(AppController *app, QObject *parent)
    : QObject(parent), m_app(app)
{
}

bool Host::listen()
{
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(serverName())) {
        QLocalServer::removeServer(serverName()); // 비정상 종료로 남은 소켓 파일 (Unix)
        if (!m_server->listen(serverName()))
            return false;
    }
    connect(m_server, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket *socket = m_server->nextPendingConnection()) {
            connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
            onReadyRead(socket); // 붙자마자 쓴 것
        }
    });
    return true;
}

void Host::onReadyRead(QLocalSocket *socket)
{
    if (!socket->canReadLine()) {
        if (socket->bytesAvailable() > kMaxRequestBytes)
            socket->abort();
        return;
    }
    const QJsonObject request = QJsonDocument::fromJson(socket->readLine()).object();
    disconnect(socket, &QLocalSocket::readyRead, this, nullptr); // 연결 하나에 요청 하나
    QPointer<QLocalSocket> caller(socket);
    handle(request, socket, [caller](const QString &text, bool isError, const QJsonObject &more) {
        if (!caller || caller->state() != QLocalSocket::ConnectedState)
            return;
        QJsonObject reply = more;
        reply.insert(QStringLiteral("text"), text);
        reply.insert(QStringLiteral("isError"), isError);
        caller->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
        caller->flush();
    });
}

QList<MainWindow *> Host::windows(const QJsonObject &request) const
{
    const QJsonArray allowed = request.value(QStringLiteral("connections")).toArray();
    QList<MainWindow *> list = m_app->windowsByUse();
    list.removeIf([&allowed](const MainWindow *window) { return !allowed.contains(window->connectionId()); });
    return list;
}

MainWindow *Host::window(const QJsonObject &request, QString *problem) const
{
    if (const QList<MainWindow *> list = windows(request); !list.isEmpty())
        return list.first();
    // 볼 수 없는 연결의 이름은 말하지 않는다. 한 연결만 물었으면 그 창이 닫혀 있는 것이다
    *problem = request.value(QStringLiteral("connections")).toArray().size() == 1 ? QStringLiteral("DBaro has no window open for this connection. Ask the user to open it in DBaro, or leave out "
                                                    "`connection` to use the window they are working in.")
                                   : QStringLiteral("DBaro is running, but none of your connections is open in it. Ask the user to open one.");
    return nullptr;
}

void Host::handle(const QJsonObject &request, QLocalSocket *caller, const Answer &answer)
{
    const QString op = request.value(QStringLiteral("op")).toString();
    if (op == u"save_note")
        return saveNote(request, caller, answer);
    if (op == u"approve_query")
        return approveQuery(request, caller, answer);
    QString problem;
    MainWindow *target = window(request, &problem);
    if (!target)
        return answer(problem, true, {});
    const QJsonObject input = request.value(QStringLiteral("input")).toObject();
    if (op == u"read_editor")
        return answer(target->aiEditorText(input.value(QStringLiteral("all")).toBool()), false, {});
    if (op == u"read_result")
        return readResult(request, target, caller, answer);
    if (op == u"show_chart") {
        const quint64 id = quint64(request.value(QStringLiteral("result")).toDouble());
        for (MainWindow *candidate : windows(request)) {
            const AiResult result = id == 0 ? AiResult() : candidate->aiResult(id);
            if (result.id == 0)
                continue;
            const ResultChart::Spec spec = AiResultTools::chart(result, input, &problem);
            if (problem.isEmpty())
                problem = candidate->showAiChart(id, spec);
            if (!problem.isEmpty())
                return answer(problem, true, {});
            // 사용자는 터미널에 있다: 앞으로 가져오지 않고 작업 표시줄로 알린다
            QApplication::alert(candidate);
            return answer(AiResultTools::chartShown(result, spec), false, {});
        }
        return answer(QStringLiteral("The result you read is gone: its tab was closed or another query was run there. Call read_result again."), true, {});
    }
    answer(QStringLiteral("This DBaro does not know \"%1\": it is older than dbaro-cli. Ask the user to restart DBaro.").arg(op), true, {});
}

void Host::readResult(const QJsonObject &request, MainWindow *window, QLocalSocket *caller, const Answer &answer)
{
    // result: 전에 읽은 결과의 다른 행을 볼 때. 그 사이에 탭이나 창을 바꿨어도 그 결과를 본다
    const quint64 id = quint64(request.value(QStringLiteral("result")).toDouble());
    AiResult result;
    if (id != 0) {
        for (MainWindow *candidate : windows(request)) {
            result = candidate->aiResult(id);
            if (result.id != 0) {
                window = candidate;
                break;
            }
        }
        if (result.id == 0)
            return answer(QStringLiteral("The result you read is gone: its tab was closed or another query was run there. Call read_result "
                                         "without from_row to read the current one."), true, {});
    } else {
        result = window->aiResult(0);
    }
    AiDbTools::Context::QueryPolicy policy;
    policy.maxRows = qBound(1, request.value(QStringLiteral("maxRows")).toInt(100), 1000);
    policy.sendRows = request.value(QStringLiteral("sendRows")).toBool(true);
    const AiSettings settings = AiSettings::load();
    policy.maskPersonal = settings.maskPersonal;
    policy.sensitiveColumns = settings.sensitiveColumns;
    const QJsonObject input = request.value(QStringLiteral("input")).toObject();
    const auto read = [result, policy, input, answer] {
        bool isError = false;
        const QString text = AiResultTools::read(result, policy, input, &isError);
        answer(text, isError, {{QStringLiteral("result"), double(result.id)}});
    };
    const ConnectionProfile *profile = window->profile();
    if (result.id == 0 || !profile || profile->environment != Environment::Production || request.value(QStringLiteral("allowProduction")).toBool()
        || window->aiPanel()->isResultShared(result.id))
        return read();
    QPointer<MainWindow> self(window);
    ask(window, tr("Claude wants to read the result of this query on %1 (PRODUCTION):").arg(profile->name), result.sql, tr("Allow"), caller,
        [self, read, answer, id = result.id](bool accepted) {
            if (!accepted)
                return answer(QStringLiteral("The user did not allow reading this result."), true, {});
            if (self)
                self->aiPanel()->shareResult(id);
            read();
        });
}

void Host::saveNote(const QJsonObject &request, QLocalSocket *caller, const Answer &answer)
{
    const QJsonObject input = request.value(QStringLiteral("input")).toObject();
    const QString id = request.value(QStringLiteral("connections")).toArray().first().toString();
    const ConnectionProfile *profile = m_app->profile(id);
    if (!profile)
        return answer(QStringLiteral("DBaro does not have this connection."), true, {});
    const QString note = AiNoteStore::normalized(input.value(QStringLiteral("note")).toString());
    if (note.isEmpty())
        return answer(QStringLiteral("note is required."), true, {});
    const AiNoteStore::Notes notes = AiNoteStore().load(id);
    if (notes.connection.contains(note) || notes.all.contains(note))
        return answer(QStringLiteral("This note is already saved."), false, {});
    const bool all = input.value(QStringLiteral("all_connections")).toBool();
    QString replaces = AiNoteStore::normalized(input.value(QStringLiteral("replaces")).toString());
    if (!notes.connection.contains(replaces) && !notes.all.contains(replaces))
        replaces.clear();
    ask(m_app->windowFor(id),
        all ? tr("Claude suggests a note for every connection. The AI reads it in later conversations:")
            : tr("Claude suggests a note for %1. The AI reads it in later conversations:").arg(profile->name),
        replaces.isEmpty() ? note : note + QStringLiteral("\n\n") + tr("Replaces: %1").arg(replaces), tr("Save"), caller,
        [this, id, note, all, replaces, answer](bool accepted) {
            if (!accepted)
                return answer(QStringLiteral("The user did not save the note."), false, {});
            QString error;
            if (!AiNoteStore().add(id, note, all, replaces, &error))
                return answer(QStringLiteral("DBaro could not save the note: %1").arg(error), true, {});
            for (MainWindow *window : m_app->windowsByUse())
                window->aiPanel()->refreshBanner();
            answer(QStringLiteral("The user saved the note."), false, {});
        });
}

void Host::approveQuery(const QJsonObject &request, QLocalSocket *caller, const Answer &answer)
{
    const QString id = request.value(QStringLiteral("connections")).toArray().first().toString();
    const ConnectionProfile *profile = m_app->profile(id);
    if (!profile)
        return answer(QStringLiteral("DBaro does not have this connection."), true, {});
    const QString database = request.value(QStringLiteral("database")).toString();
    ask(m_app->windowFor(id),
        tr("Claude wants to run this read-only query on %1 (PRODUCTION):").arg(database.isEmpty() ? profile->name : profile->name + QStringLiteral(" / ") + database),
        request.value(QStringLiteral("sql")).toString(), tr("Run"), caller, [answer](bool accepted) {
            answer(accepted ? QStringLiteral("Allowed.") : QStringLiteral("The user declined to run this query."), !accepted,
                   {{QStringLiteral("approved"), accepted}});
        });
}

void Host::ask(MainWindow *window, const QString &question, const QString &detail, const QString &accept, QLocalSocket *caller,
               std::function<void(bool accepted)> decided)
{
    QMessageBox *box = AiDbTools::approvalBox(window, question, detail, accept);
    box->setObjectName(QStringLiteral("aiBridgeQuestion"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowModality(Qt::WindowModal);
    connect(box, &QMessageBox::finished, this, [decided = std::move(decided)](int result) { decided(result == QMessageBox::Yes); });
    connect(caller, &QLocalSocket::disconnected, box, &QDialog::reject); // 더 기다리지 않는다
    // 사용자는 터미널에서 답을 기다린다: 앞으로 가져온다. 기본은 거절이라 치던 Enter가 허락이 되지 않는다
    if (window)
        m_app->bringForward(window);
    m_app->bringForward(box);
    QApplication::alert(box);
}

} // namespace AiBridge
