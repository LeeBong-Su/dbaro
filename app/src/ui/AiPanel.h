#pragma once

#include "AiDbTools.h"
#include "AiResultTools.h"
#include "ai/AiChatStore.h"
#include "ai/AiNoteStore.h"

#include <QJsonObject>
#include <QSet>
#include <QWidget>

#include <QUuid>

#include <functional>
#include <optional>

class AiAgent;
class AiChatList;
class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTextBrowser;
class QTimer;
class QToolButton;

// AI 도우미 패널 (연결 창 오른쪽 도크). Claude와 대화하며 DB 도구(AiDbTools)로 구조를 읽고 읽기 전용 조회를 한다.
// 데이터를 바꾸는 SQL은 제안만 하고, 사용자가 쿼리 탭에서 열어 실행한다.
// 빠른 작업: 지금 에디터의 SQL 설명·성능 검토, 마지막 오류 고치기. 결과 창의 Ask AI: 요약, 이상한 값, 차트 (AiResultTools).
// - 대화는 차례가 끝날 때마다 이 PC에 저장하고(AiChatStore, 설정에서 끌 수 있다) Chats에서 다시 열어 이어 간다
// - 메모(AiNoteStore)는 첫 질문 앞에 붙여 보낸다. AI가 save_note로 제안한 메모는 사용자가 Save를 눌러야 저장된다
// - 지금 스키마·행 수 설정·메모는 시스템 프롬프트에 넣지 않고, 바뀐 것만 다음 질문 앞에 알린다 (앞부분이 그대로라 캐시가 맞는다)
class AiPanel : public QWidget
{
    Q_OBJECT

public:
    struct Hooks
    {
        std::function<QString()> editorSql;  // 지금 탭에서 고른 글, 없으면 전체 (없으면 빈 값)
        std::function<QString()> lastError;  // 지금 탭에서 마지막으로 실패한 문장과 오류
        std::function<QString()> serverInfo; // "Oracle Database 23ai ..." (모르면 빈 값)
        std::function<void(const QString &sql, const QString &title)> openSql; // 새 쿼리 탭에 연다
        std::function<AiResult(quint64 id)> result; // 그 번호의 결과, 0이면 지금 탭의 것 (없으면 id가 0인 결과)
        std::function<QString(quint64 id, const ResultChart::Spec &spec)> showChart; // 그 결과를 차트로. 못 하면 까닭
        std::function<ClaudeConfig()> config; // API 설정. 없으면 AI 도우미 설정을 쓰고 동의를 확인한다 (테스트용)
    };

    // AI에게 알려 줄 지금 상황. 대화 중에 바뀌면 바뀐 것만 다시 알린다
    struct Situation
    {
        QString language; // 영어가 아닌 화면 언어 (정해 둔 질문은 영어로 보내므로 답할 언어를 알린다)
        QString schema;
        QString database; // PostgreSQL만
        int maxRows = 0;
        bool sendRows = true;
        AiNoteStore::Notes notes;
    };

    AiPanel(const AiDbTools::Context &context, const Hooks &hooks, QWidget *parent = nullptr);
    ~AiPanel() override;

    // 입력란과 같은 경로 (빠른 작업, 테스트). title: 새 대화의 제목 (없으면 질문의 첫 줄)
    void ask(const QString &question, const QString &title = {});
    // 쿼리 탭의 결과에 대해: summarize, unusual, chart는 바로 묻고, ask는 입력란에 결과를 붙일 준비만
    void askAboutResult(const QString &kind, quint64 resultId);
    // 사용자가 물었거나 읽어도 된다고 한 결과 (운영 DB의 것도 다시 묻지 않는다)
    bool isResultShared(quint64 id) const { return m_sharedResults.contains(id); }
    void shareResult(quint64 id) { m_sharedResults.insert(id); }
    // API 키가 있고 무엇을 보내는지 동의했는지. 없으면 설정 창을 열고, 동의를 묻는다 (에디터 안 AI도 쓴다)
    bool ensureReady();
    void newChat();
    bool openChat(const QString &id); // 저장한 대화를 연다. 하던 대화는 저장돼 있다
    void showChats(bool on);          // 대화 목록 ↔ 대화
    void stop();                      // 답을 받던 중이면 멈춘다 (여기까지가 저장된다)
    QString chatId() const { return m_chat.id; } // 아직 저장하지 않았으면 빈 값
    AiChatList *chatList() const { return m_chatList; }
    AiAgent *agent() const { return m_agent; }
    AiDbTools *tools() const { return m_tools; }
    QTextBrowser *transcript() const { return m_transcript; }
    QString statusText() const; // 아래 상태 줄 (금액과 토큰, 기다리는 중)
    QString transcriptMarkdown() const;
    void onLink(const QUrl &url); // 대화 화면의 링크 (SQL 열기·복사, 메모 저장)
    void refreshBanner();

    static QJsonObject noteTool(); // save_note
    // 질문 앞에 붙일 글: told가 없으면 모두, 있으면 그 뒤에 바뀐 것만 (없으면 빈 값)
    static QString situationText(const Situation &now, const std::optional<Situation> &told);

signals:
    void settingsRequested();
    // 이 연결로 Claude Code를 새 터미널에서 연다. prompt가 있으면 그 질문을 첫 메시지로 (Ask: Claude Code)
    void claudeCodeRequested(const QString &prompt);

private:
    struct Entry
    {
        enum Kind { User, Assistant, Thinking, Tool, Proposal, Notice, Error, Note };
        Kind kind = Notice;
        QString text;
        QString title;   // Tool: 도구 이름, Proposal: 제목, Note: 이 메모로 바꿀 예전 메모
        QString detail;  // Tool: 결과 요약, Proposal: 설명, Note: 모든 연결이면 "all"
        QString id;      // Tool: tool_use id, Notice: 서버가 요약하는 중이면 "compaction"
        bool error = false;
        QString state;   // Note: 빈 값(정하지 않음), "saved", "dismissed"

        QJsonObject toJson() const;
        static std::optional<Entry> fromJson(const QJsonObject &json);
    };

    void send();
    void quickAction(const QString &kind);
    void askWithResult(const QString &question, const QString &title, quint64 resultId);
    void setAttachedResult(quint64 resultId);
    void readResult(const QJsonObject &input, AiAgent::ToolDone done);
    void showChart(const QJsonObject &input, AiAgent::ToolDone done);
    QString systemPrompt() const;
    Situation situation() const;
    void proposeNote(const QJsonObject &input, AiAgent::ToolDone done);
    void decideNote(int index, bool save);
    void editNotes();
    void saveChat();
    void clearChat(); // 새 대화로 (화면과 대화 상태를 비운다)
    void showSpent();            // 이 대화에 든 금액과 토큰을 상태 줄에
    void dropUnfinishedNotice(); // 끝내 요약하지 못했으면 "요약하는 중" 줄을 지운다
    void scheduleRender();
    void render();
    void setRunning(bool running);
    bool askClaudeCode() const; // 질문을 Claude Code로 보내는지
    void updateTarget();
    QString render(const Entry &entry, QStringList *snippets) const;

    AiDbTools::Context m_context;
    Hooks m_hooks;
    AiAgent *m_agent = nullptr;
    AiDbTools *m_tools = nullptr;
    QList<Entry> m_entries;
    QStringList m_snippets; // 그린 SQL 조각 (링크 번호)
    bool m_newConversation = true; // 다음 질문에서 시스템 프롬프트를 새로 만든다 (새 대화, 다시 연 대화)
    std::optional<Situation> m_told;       // 이 대화에서 AI에게 알린 상황
    std::optional<Situation> m_toldBefore; // 이번 질문 전의 것 (거절되면 이 질문이 대화에서 빠진다)
    // 메모 저장 링크에 붙이는 값: AI가 답에 같은 모양의 링크를 써도 눌러서 저장되지 않는다
    const QString m_linkKey = QUuid::createUuid().toString(QUuid::WithoutBraces);
    AiChat m_chat;                         // 저장하는 대화 (id·제목·연결·때. 내용은 저장할 때 채운다)

    QStackedWidget *m_pages = nullptr; // 대화, 대화 목록
    AiChatList *m_chatList = nullptr;
    QToolButton *m_chats = nullptr;
    QToolButton *m_notes = nullptr;
    QLabel *m_model = nullptr;
    QLabel *m_banner = nullptr;
    QTextBrowser *m_transcript = nullptr;
    QPlainTextEdit *m_input = nullptr;
    QCheckBox *m_includeSql = nullptr;
    QCheckBox *m_includeResult = nullptr; // 결과 창에서 Ask를 고르면 보인다
    quint64 m_attachedResult = 0; // 입력란의 질문에 붙일 결과
    quint64 m_askedResult = 0;    // 이번 질문에서 사용자가 물은 결과 (0이면 지금 탭의 것)
    quint64 m_readResult = 0;     // AI가 마지막으로 읽은 결과 (show_chart가 그린다)
    QSet<quint64> m_sharedResults; // 읽어도 된다고 한 결과 (다시 묻지 않는다)
    QComboBox *m_target = nullptr; // Ask: AI Assistant(API 키) / Claude Code(구독, 새 터미널)
    QPushButton *m_send = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_renderTimer = nullptr;
    QList<QPushButton *> m_quick;
};
