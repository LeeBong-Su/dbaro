#pragma once

#include "core/SqlDialect.h"
#include "core/SqlSplitter.h"

#include <QList>
#include <QPlainTextEdit>
#include <QTextCursor>
#include <QTextEdit>

#include <functional>

class QMenu;
class QTimer;
class SqlCompleter;
class SqlHighlighter;
class SqlInspector;
struct SqlSnippet;

// SQL 에디터. QPlainTextEdit 위에 다음을 더한다.
// - 줄 번호와 현재 문장 표시(줄 번호 옆 막대), 현재 줄·괄호 짝 강조
// - 방언별 문법 하이라이트와 문장 분리 (실행 범위 계산)
// - 세로 커서(블록 선택): Alt+드래그, Alt+Shift+방향키, Ctrl+Alt+위/아래
//   여러 줄에 동시에 입력·삭제·붙여넣기. 한글처럼 조합해서 입력하는 글자도 모든 커서에 들어간다.
// - Tab/Shift+Tab 들여쓰기, Ctrl+/ 줄 주석, Enter 시 들여쓰기 유지
// - 고른 글자 대문자로(Ctrl+Shift+U)·소문자로(Ctrl+Shift+L): 오른쪽 클릭 메뉴에도 있다
// - 자동완성 (SqlCompleter): 입력 중 또는 Ctrl+Space
// - SQL 검사 (SqlInspector): 없는 테이블·컬럼 등에 물결 밑줄, 마우스를 올리면 설명, Alt+Enter로 빠른 수정
// - 스니펫 (SqlSnippets): 줄임말 뒤에서 Tab을 누르면 펼친다. 채울 자리는 Tab·Shift+Tab으로 옮겨 다니고,
//   같은 번호의 자리에는 친 글자가 함께 들어간다. Esc나 자리 밖으로 커서를 옮기면 끝난다. Ctrl+J는 스니펫 목록
class SqlEditor : public QPlainTextEdit
{
    Q_OBJECT

public:
    explicit SqlEditor(QWidget *parent = nullptr);

    void setDialect(SqlDialect dialect);
    SqlDialect dialect() const { return m_dialect; }

    // 실행할 문장. wholeScript면 전체, 아니면 선택 영역 안의 문장들, 선택이 없으면 커서가 있는 문장.
    QList<SqlStatement> statementsToExecute(bool wholeScript);
    QList<SqlStatement> statements();

    SqlCompleter *completer() const { return m_completer; }
    SqlInspector *inspector() const { return m_inspector; }

    // SQL 검사 결과 (SqlInspector가 넣는다): 빨간(오류)·노란(경고) 물결 밑줄과 마우스를 올리면 보이는 설명
    struct InspectionMark
    {
        QTextCursor cursor; // 표시할 글자 (글을 고치면 함께 움직인다)
        bool warning = false;
        QString message;
    };
    void setInspectionMarks(const QList<InspectionMark> &marks);
    const QList<InspectionMark> &inspectionMarks() const { return m_inspectionMarks; }
    // 컴파일 오류 (쿼리 탭이 넣는다, Oracle·Tibero PL/SQL): 같은 모양의 밑줄, 오류가 있는 줄 번호는 빨갛게.
    // SQL 검사와 따로 두어 다시 컴파일할 때까지 남는다
    void setCompileMarks(const QList<InspectionMark> &marks);
    const QList<InspectionMark> &compileMarks() const { return m_compileMarks; }

    // 선택한 글자 (한 줄). 선택이 없으면 커서가 있는 이름 (schema.name, 따옴표 포함)
    QString objectNameAtCursor() const;

    // 세로 커서 수 (일반 상태면 1)
    int cursorCount() const { return m_cursors.size() > 1 ? m_cursors.size() : 1; }
    bool hasExtraCursors() const { return m_cursors.size() > 1; }

    // 찾기 막대가 찾은 곳 (모두 옅게, current번째는 진하게 칠한다). 빈 목록이면 지운다.
    void setSearchMatches(const QList<QTextCursor> &matches, int current = -1);

    // 두 번 클릭한 단어와 같은 단어(대소문자 무시, 단어 단위)가 있는 곳. 선택이 바뀌거나 글을 고치면 지운다.
    const QList<QTextCursor> &wordMarks() const { return m_wordMarks; }
    QString markedWord() const { return m_markedWord; }
    void markWordAt(int position);
    void clearWordMarks();

    // 고른 글자(세로 선택이면 줄마다)를 대문자·소문자로. 바꾼 글자는 고른 채로 두고, 실행 취소 한 번에 되돌아간다
    void changeCase(bool upper);
    bool hasSelectedText() const;
    // 오른쪽 클릭 메뉴: 기본 편집 메뉴에 대문자로·소문자로를 더한다 (부른 쪽이 지운다)
    QMenu *createEditorContextMenu(const QPoint &position);
    // 오른쪽 클릭 메뉴의 AI Edit... (Ctrl+K). 정하지 않으면 메뉴에 없다
    void setAiEditHandler(std::function<void()> handler) { m_aiEditHandler = std::move(handler); }

    // 스니펫: from..to(문서 위치)의 글자를 펼친 글로 바꾸고 첫 자리를 고른다 (실행 취소 한 번에 되돌아간다)
    void insertSnippet(const SqlSnippet &snippet, int from, int to);
    bool expandSnippetAtCursor(); // 커서 앞 줄임말을 펼쳤으면 true
    void showSnippetList();       // 스니펫만 보이는 자동완성 목록
    bool isSnippetActive() const { return m_snippetIndex >= 0; }
    // 스니펫 본문을 쓰는 에디터처럼 줄임말을 펼치지 않을 때 false
    void setSnippetsEnabled(bool enabled) { m_snippetsEnabled = enabled; }
    bool snippetsEnabled() const { return m_snippetsEnabled; }
    int currentSnippetField() const { return m_snippetIndex; } // 채우는 자리 (0부터), 없으면 -1
    void endSnippet();

    int lineNumberAreaWidth() const;
    void paintLineNumberArea(QPaintEvent *event);

signals:
    // 두 번 클릭한 단어가 count곳에 있다 (word가 비어 있으면 표시를 지웠다)
    void wordMarksChanged(const QString &word, int count);

protected:
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override; // Ctrl + 휠: 글자 크기
    void contextMenuEvent(QContextMenuEvent *event) override;
    bool viewportEvent(QEvent *event) override; // 검사 표시 위 툴팁

private:
    void processKey(QKeyEvent *event);
    // 줄 번호 영역과 강조
    void updateLineNumberAreaWidth();
    void applyFontSize(qreal pointSize);
    void updateLineNumberArea(const QRect &rect, int dy);
    void updateExtraSelections();
    void appendBracketMatch(QList<QTextEdit::ExtraSelection> &selections) const;
    void onCursorPositionChanged();

    // 문장 분석
    void reparse();
    void updateCurrentStatement();

    // 세로 커서
    bool handleColumnSelectionKey(QKeyEvent *event);
    bool handleMultiCursorKey(QKeyEvent *event);
    void startColumnSelection(int line, qreal x);
    void updateColumnSelection(int headLine, qreal headX);
    void clearExtraCursors();
    void syncPrimaryCursor();
    void editAllCursors(const std::function<void(QTextCursor &)> &edit);
    void moveAllCursors(const std::function<void(QTextCursor &)> &move);
    void insertAtAllCursors(const QString &text);
    void copyFromCursors() const;
    void pasteToCursors();
    int positionAt(int line, qreal x) const;
    qreal xOf(const QTextCursor &cursor) const;

    // 스니펫 자리: 앞 커서는 그 자리에 글을 넣어도 움직이지 않아서 자리 맨 앞에 친 글자도 자리 안에 든다
    struct SnippetRange
    {
        QTextCursor start;
        QTextCursor end;
    };
    struct SnippetStop
    {
        SnippetRange main;
        QList<SnippetRange> mirrors; // 같은 번호의 다른 자리
    };
    SnippetRange snippetRange(int from, int to) const;
    QString snippetText(const SnippetRange &range) const;
    void selectSnippetField(int index);
    void syncSnippetMirrors();

    // 편집 도우미
    bool selectionSpansLines() const;
    void indentLines(bool outdent);
    void toggleLineComment();

    QWidget *m_lineNumberArea = nullptr;
    SqlHighlighter *m_highlighter = nullptr;
    SqlDialect m_dialect = SqlDialect::Generic;

    QTimer *m_parseTimer = nullptr;
    QList<SqlStatement> m_statements;
    SqlCompleter *m_completer = nullptr;
    SqlInspector *m_inspector = nullptr;
    QList<InspectionMark> m_inspectionMarks;
    QList<InspectionMark> m_compileMarks;
    bool m_statementsDirty = true;
    int m_currentStatement = -1;

    QList<QTextCursor> m_searchMatches;
    int m_currentSearchMatch = -1;
    QList<QTextCursor> m_wordMarks;
    QString m_markedWord;

    QList<SnippetStop> m_snippetStops;
    QTextCursor m_snippetExit; // $0: 다 채운 뒤 커서가 갈 곳
    int m_snippetIndex = -1;
    bool m_snippetsEnabled = true;
    std::function<void()> m_aiEditHandler;
    int m_snippetUndoSteps = 0; // 실행 취소 단계 수: 줄면 되돌린 것이라 스니펫을 끝낸다
    bool m_snippetMoving = false;
    bool m_snippetSyncing = false;

    QList<QTextCursor> m_cursors; // 세로 커서 (2개 이상일 때만 사용)
    int m_primaryIndex = 0;       // m_cursors 중 주 커서 (깜빡이는 커서, 한글 조합 위치)
    bool m_updatingCursors = false;
    bool m_columnDragging = false;
    bool m_columnRect = false; // 아직 편집하지 않은 사각형 선택 상태
    int m_columnAnchorLine = 0;
    qreal m_columnAnchorX = 0;
    int m_columnHeadLine = 0;
    qreal m_columnHeadX = 0;
};
