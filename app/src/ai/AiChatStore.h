#pragma once

#include "AiUsage.h"

#include <QDateTime>
#include <QJsonArray>
#include <QList>
#include <QString>

#include <optional>

// 저장한 AI 도우미 대화 하나.
struct AiChat
{
    QString id;            // 저장소가 매긴다 (파일 이름)
    QString connectionId;
    QString connectionName;
    QString title;         // 첫 질문의 첫 줄, 또는 사용자가 바꾼 이름
    QDateTime created;
    QDateTime updated;
    int questions = 0;     // 사용자가 물은 횟수
    AiCost::Spent spent;   // 이 대화에 든 토큰과 금액
    QJsonArray entries;    // 화면에 보인 것 (AiPanel이 정한 모양)
    QJsonArray messages;   // API에 보낼 대화
    QJsonArray pending;    // 다음 질문 앞에 붙일 tool_result (답하지 못한 tool_use)
};

// AI 도우미 대화 기록. 앱 데이터 폴더의 ai-chats/<연결 id>/<대화 id>.jsonl, 첫 줄은 목록에 쓰는 정보, 둘째 줄은 내용.
// 연결마다 최근 kMaxPerConnection개만 남긴다.
//
// 저장하는 대화는 API로 주고받은 것 그대로가 아니다 (storable):
// - 조회 결과의 행 값, 다른 세션의 SQL(세션·락·Top SQL·계획)은 남기지 않고 첫 줄(행 수 등)만 둔다. 긴 도구 결과는 자른다
// - IDENTIFIED BY 같은 비밀번호는 ***로 가린다
// - thinking·fallback 블록을 뺀다. 그 서명은 만든 모델·계정·앞의 대화에 묶여 있어, 위처럼 고친 대화를 나중에 다른 설정으로
//   이어 가면 요청이 거절될 수 있다. 하나도 남기지 않으면 검사할 것이 없다
// - 서버가 압축한 대화는 요약과 그 뒤만 남긴다
class AiChatStore
{
public:
    static constexpr int kMaxPerConnection = 200;
    static constexpr int kMaxToolResult = 6000; // 저장하는 도구 결과의 글자 수

    AiChatStore();
    explicit AiChatStore(const QString &folder);
    static void setDefaultFolder(const QString &folder); // 테스트용 (빈 값이면 앱 데이터 폴더)

    QString folder() const { return m_folder; }
    // 이 연결의 대화, 최근 것이 앞. 내용(entries·messages)은 읽지 않는다
    QList<AiChat> list(const QString &connectionId) const;
    std::optional<AiChat> load(const QString &connectionId, const QString &id) const;
    // id가 없으면 새로 매긴다. updated를 지금으로 바꾸고, messages·pending은 storable로 바꿔 쓴다 (chat의 것은 그대로)
    bool save(AiChat *chat, QString *error = nullptr) const;
    bool rename(const QString &connectionId, const QString &id, const QString &title) const;
    bool remove(const QString &connectionId, const QString &id) const;
    bool removeConnection(const QString &connectionId) const; // 지운 연결, 이 연결의 대화 모두 지우기

    static void storable(QJsonArray *messages, QJsonArray *pending);

private:
    QString connectionFolder(const QString &connectionId) const;
    QString filePath(const QString &connectionId, const QString &id) const; // 이상한 id면 빈 값
    bool write(const AiChat &chat, QString *error) const;

    QString m_folder;
};
