#pragma once

#include <QString>
#include <QStringList>

// AI 메모: 사용자가 AI에게 늘 알려 두고 싶은 것 (업무 용어, 코드값의 뜻, 중요한 테이블, SQL 쓰는 습관).
// 한 줄이 메모 하나. 연결마다 따로 두는 것과 모든 연결에서 쓰는 것이 있다. 앱 데이터 폴더의 ai-notes.json.
// - 사용자가 AI Notes 창에서 직접 고치거나, AI가 save_note로 제안한 것을 사용자가 눌러 저장한다.
//   AI가 스스로 저장하지 못한다: DB의 코멘트나 값에 든 글이 메모가 되어 다음 대화까지 따라가지 않게
// - AI 도우미·에디터 안 AI는 질문 앞에 붙여 보내고, Claude Code는 MCP 도구 list_notes로 읽는다
// 다른 프로세스(dbaro-cli mcp)도 읽으므로 쓸 때마다 파일에서 다시 읽는다.
class AiNoteStore
{
public:
    static constexpr int kMaxNotes = 100;  // 한 묶음(연결, 모든 연결)에 두는 수
    static constexpr int kMaxLength = 500; // 메모 하나의 글자 수

    struct Notes
    {
        QStringList connection; // 이 연결
        QStringList all;        // 모든 연결
        int count() const { return int(connection.size() + all.size()); }
        bool isEmpty() const { return count() == 0; }
        bool operator==(const Notes &) const = default;
    };

    AiNoteStore();
    explicit AiNoteStore(const QString &filePath);
    static void setDefaultPath(const QString &path); // 테스트용 (빈 값이면 앱 데이터 폴더)

    QString filePath() const { return m_filePath; }
    // 읽지 못하면(깨진 파일) 빈 메모와 이유. 파일이 없으면 빈 메모
    Notes load(const QString &connectionId, QString *error = nullptr) const;
    // 파일이 깨져 있으면 덮어쓰지 않고 실패한다
    bool save(const QString &connectionId, const Notes &notes, QString *error = nullptr) const;
    // 메모 하나를 더한다. replaces와 같은 메모가 있으면 그 자리를 바꾼다. 이미 같은 메모가 있으면 그대로 두고 true
    bool add(const QString &connectionId, const QString &note, bool allConnections, const QString &replaces = {},
             QString *error = nullptr) const;
    bool removeConnection(const QString &connectionId) const; // 지운 연결

    // 메모 하나: 한 줄로 펴고 kMaxLength까지 자른다
    static QString normalized(const QString &text);
    // 창에 쓴 글 → 메모들 (줄마다 하나, 빈 줄과 같은 메모는 뺀다)
    static QStringList parse(const QString &text);
    // AI에게 보낼 글. 메모가 없으면 빈 값
    static QString promptText(const Notes &notes);

private:
    QString m_filePath;
};
