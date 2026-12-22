#pragma once

#include "ai/AiAgent.h"
#include "core/ConnectionProfile.h"

#include <QFrame>
#include <QJsonArray>
#include <QJsonObject>
#include <QTextCursor>

#include <functional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QToolButton;
class SqlEditor;

// 에디터 안 AI (Ctrl+K). 고른 글을 지시대로 고쳐 쓰거나, 고른 글이 없으면 커서 자리에 새 SQL을 쓴다.
// - 에디터 위에 뜨는 작은 상자에 지시를 쓰고 Enter. AI는 구조를 읽는 도구(list_tables, describe_table 등)만 쓰고
//   조회는 실행하지 않는다. 답은 구조화 출력({sql, explanation})으로 받는다
// - 바뀌는 줄을 빨강·초록으로 미리 보인다. Accept(Ctrl+Enter)를 눌러야 에디터를 바꾸고, 실행 취소 한 번에 되돌아간다.
//   Reject(Esc)는 그대로 둔다. 미리 보기를 보며 다시 지시하면 같은 대화로 고친 답을 받는다
class AiEditBox : public QFrame
{
    Q_OBJECT

public:
    struct Setup
    {
        DbType type = DbType::PostgreSQL;
        QString server;  // DB 버전 글 (모르면 빈 값)
        QString schema;  // 쿼리 탭의 지금 스키마
        bool production = false;
        QString notes;   // 사용자가 적어 둔 AI 메모 (AiNoteStore::promptText). 첫 지시 앞에 붙인다
        std::function<ClaudeConfig()> config; // 없으면 AI 도우미 설정 (AiSettings)
        AiAgent::ToolHandler tools;           // 구조를 읽는 도구를 실행한다 (없으면 도구 없이 묻는다)
    };

    // 바꿀 자리: start == end면 커서 자리에 넣는다. 상자는 닫히면 스스로 지운다
    AiEditBox(SqlEditor *editor, const Setup &setup, int start, int end);

    // 에디터의 지금 선택(없으면 커서 자리)에 상자를 띄운다. 이미 떠 있으면 그 상자를 돌려준다
    static AiEditBox *open(SqlEditor *editor, const Setup &setup);
    static AiEditBox *find(SqlEditor *editor);

    void ask(const QString &instruction); // 지시를 보낸다 (입력란의 Enter와 같은 경로)
    void accept();                        // 제안을 에디터에 넣고 닫는다
    void reject();                        // 그대로 두고 닫는다 (기다리는 중이면 멈춘다)
    bool isRunning() const;
    bool hasProposal() const { return m_hasProposal; }
    bool isInsert() const { return m_insert; }
    QString original() const { return m_original; }
    QString proposal() const { return m_sql; }
    QString explanation() const { return m_explanation; }
    QString statusText() const;
    QLineEdit *promptEdit() const { return m_prompt; }
    QPlainTextEdit *preview() const { return m_preview; }
    AiAgent *agent() const { return m_agent; }

    // 요청을 만드는 글 (테스트에서도 쓴다)
    static QJsonArray toolDefinitions();
    static QJsonObject outputSchema();
    static QString systemPrompt(const Setup &setup);
    // 첫 지시: 에디터 글(text)에서 start..end를 고쳐 쓰거나(start == end면 그 자리에 넣는다) 앞뒤 글을 함께 보낸다
    static QString firstMessage(const QString &instruction, const QString &text, int start, int end);
    static QString followUpMessage(const QString &instruction, bool insert);
    // 답의 글(JSON)에서 sql·explanation을 꺼낸다. 꺼내지 못하면 이유를 돌려준다
    static QString parseAnswer(const QString &text, QString *sql, QString *explanation);

    static constexpr int kMaxSelection = 40000; // 고쳐 쓸 수 있는 글자 수

signals:
    void accepted(const QString &sql);
    void closed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void send();
    void onFinished(const QString &stopReason, const QString &note);
    void showProposal();
    QString currentText() const; // 바꿀 자리의 지금 글 (넣기면 빈 값)
    void setStatus(const QString &text, bool error = false);
    void setRunning(bool running);
    void place();
    void finish();

    SqlEditor *m_editor = nullptr;
    Setup m_setup;
    QTextCursor m_range; // 바꿀 자리 (에디터를 고치면 함께 움직인다)
    bool m_insert = false;
    QString m_original;
    AiAgent *m_agent = nullptr;
    bool m_hasProposal = false;
    bool m_closing = false;
    QString m_sql;
    QString m_explanation;

    QLineEdit *m_prompt = nullptr;
    QToolButton *m_close = nullptr;
    QLabel *m_status = nullptr;
    QPlainTextEdit *m_preview = nullptr;
    QLabel *m_summary = nullptr;
    QPushButton *m_accept = nullptr;
    QPushButton *m_reject = nullptr;
    QWidget *m_buttons = nullptr;
};
