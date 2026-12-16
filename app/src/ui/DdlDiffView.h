#pragma once

#include "core/SqlDialect.h"
#include "core/TextDiff.h"

#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QToolButton;
class SqlHighlighter;

// DDL 두 개를 나란히: 왼쪽 원본, 오른쪽 대상. 같은 줄끼리 맞춰 놓고 (없는 쪽은 빈 줄)
// 바뀐 줄·한쪽에만 있는 줄에 바탕색을 칠한다. 두 편집기는 함께 스크롤된다.
// 위의 화살표로 바뀐 곳을 차례로 옮겨 다닌다.
class DdlDiffView : public QWidget
{
    Q_OBJECT

public:
    explicit DdlDiffView(QWidget *parent = nullptr);

    void setDialect(SqlDialect dialect);
    void setHighlighting(bool on); // SQL 색칠 (계획 글처럼 SQL이 아닌 글은 끈다)
    void setTitles(const QString &left, const QString &right);
    // 한쪽이 비면 (그쪽에 없는 객체) 다른 쪽만 보인다
    void setTexts(const QString &left, const QString &right, bool ignoreWhitespace = true);
    void showMessage(const QString &message); // 두 편집기를 비우고 가운데 안내만

    int hunkCount() const { return int(m_hunks.size()); }
    int currentHunk() const { return m_current; }
    int changedLines() const;
    void goToHunk(int index);
    void nextHunk();
    void previousHunk();
    QString infoText() const;

    QPlainTextEdit *leftEditor() const { return m_left; }
    QPlainTextEdit *rightEditor() const { return m_right; }
    const QList<TextDiff::Row> &rows() const { return m_rows; }

private:
    void paint();
    void updateInfo();

    QLabel *m_leftTitle = nullptr;
    QLabel *m_rightTitle = nullptr;
    QLabel *m_info = nullptr;
    QToolButton *m_previous = nullptr;
    QToolButton *m_next = nullptr;
    QPlainTextEdit *m_left = nullptr;
    QPlainTextEdit *m_right = nullptr;
    SqlHighlighter *m_leftHighlighter = nullptr;
    SqlHighlighter *m_rightHighlighter = nullptr;
    QList<TextDiff::Row> m_rows;
    QList<int> m_hunks;
    int m_current = -1;
    bool m_hasLeft = false;
    bool m_hasRight = false;
};
