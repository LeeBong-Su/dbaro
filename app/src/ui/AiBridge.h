#pragma once

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

class AppController;
class MainWindow;
class QLocalServer;
class QLocalSocket;
class QTimer;
class QWidget;

// dbaro-cli mcp(Claude Code)와 실행 중인 DBaro 사이의 길. Claude Code가 사용자가 보고 있는 것을 읽고,
// 사용자가 정해야 하는 것(운영 DB 조회, 메모 저장)은 DBaro 창에서 물어본다.
// - 같은 PC의 같은 사용자만 붙는 로컬 소켓 (QLocalServer::UserAccessOption). 연결 하나에 요청 한 줄, 답 한 줄 (JSON 객체)
// - 요청 op: read_editor, read_result, show_chart (읽기·보이기), save_note, approve_query (창에서 묻는다)
//   connections: 볼 수 있는 연결 id (dbaro-cli mcp -c). 그 가운데 사용자가 마지막에 쓴 창을 본다
// - 부른 쪽이 끊으면(취소, 시간 초과) 묻던 창도 닫는다
// - 단일 실행의 소켓(SingleInstance)과 이름이 다르다: 이 기능이 없는 예전 DBaro는 요청을 받지 않는다
namespace AiBridge {

QString serverName();
void setServerName(const QString &name); // 테스트용: 사용자의 DBaro와 섞이지 않게

// 요청 하나 (dbaro-cli mcp 쪽). 답을 받거나 못 받으면 done을 한 번 부르고 스스로 지워진다
class Call : public QObject
{
    Q_OBJECT

public:
    // reached: DBaro에 닿았다. 닿지 않았으면(실행 중이 아니거나 예전 판) reply는 비어 있다.
    // 닿았는데 답이 없으면 reply에 text와 isError를 채워 돌려준다
    using Done = std::function<void(bool reached, const QJsonObject &reply)>;

    Call(const QJsonObject &request, int timeoutMs, QObject *parent, Done done);
    void cancel();

private:
    void finish(bool reached, const QJsonObject &reply);

    QLocalSocket *m_socket = nullptr;
    QTimer *m_timer = nullptr;
    Done m_done;
    bool m_connected = false;
};

// DBaro 쪽
class Host : public QObject
{
    Q_OBJECT

public:
    explicit Host(AppController *app, QObject *parent = nullptr);
    bool listen();

private:
    using Answer = std::function<void(const QString &text, bool isError, const QJsonObject &more)>;

    void onReadyRead(QLocalSocket *socket);
    void handle(const QJsonObject &request, QLocalSocket *caller, const Answer &answer);
    void readResult(const QJsonObject &request, MainWindow *window, QLocalSocket *caller, const Answer &answer);
    void saveNote(const QJsonObject &request, QLocalSocket *caller, const Answer &answer);
    void approveQuery(const QJsonObject &request, QLocalSocket *caller, const Answer &answer);
    // 사용자가 마지막에 쓴 창 (볼 수 있는 연결 가운데). 없으면 nullptr와 모델에 돌려줄 까닭
    MainWindow *window(const QJsonObject &request, QString *problem) const;
    QList<MainWindow *> windows(const QJsonObject &request) const; // 볼 수 있는 창, 마지막에 쓴 것부터
    // DBaro 창 앞에 묻는 창을 띄운다 (기다리지 않는다). caller가 끊으면 거절로 닫는다
    void ask(MainWindow *window, const QString &question, const QString &detail, const QString &accept, QLocalSocket *caller,
             std::function<void(bool accepted)> decided);

    AppController *m_app;
    QLocalServer *m_server = nullptr;
};

} // namespace AiBridge
