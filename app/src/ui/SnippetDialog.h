#pragma once

#include "core/SqlDialect.h"
#include "core/SqlSnippets.h"

#include <QDialog>
#include <QList>

class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class SqlEditor;

// 스니펫 관리 창 (Edit → Manage Snippets, 에디터 오른쪽 클릭 → Save as Snippet).
// 왼쪽은 스니펫 목록(거르기·새로 만들기·지우기·기본 스니펫 되돌리기), 오른쪽은 고른 스니펫의 줄임말·설명·DB·본문.
// OK를 누르면 앱 전체 목록(SqlSnippets::library)을 바꾸고 snippets.json에 저장한다. Cancel은 고친 것을 버린다.
// newBody를 주면 그 SQL로 새 스니펫을 하나 만든 채로 열고 줄임말 칸에서 시작한다.
class SnippetDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SnippetDialog(SqlDialect dialect, const QString &newBody = {}, QWidget *parent = nullptr);

    QList<SqlSnippet> snippets() const { return m_snippets; }
    QString problem() const; // 저장하기 전에 고칠 것 (없으면 빈 값)

    void addSnippet(const QString &body = {});
    void removeCurrent();
    void restoreDefaults();
    void selectSnippet(int index);
    int currentIndex() const { return m_current; }

    QListWidget *list() const { return m_list; }
    QLineEdit *triggerEdit() const { return m_trigger; }
    QLineEdit *descriptionEdit() const { return m_description; }
    QComboBox *dialectBox() const { return m_dialect; }
    SqlEditor *bodyEdit() const { return m_body; }
    QPushButton *okButton() const;

    void accept() override;

private:
    void rebuildList();
    void applyFilter();
    void showCurrent();
    void storeCurrent(); // 오른쪽 칸 → m_snippets[m_current]
    void updateItem(int index);
    void validate();

    QList<SqlSnippet> m_snippets;
    int m_current = -1;
    bool m_loading = false;
    SqlDialect m_editorDialect = SqlDialect::Generic;

    QLineEdit *m_filter = nullptr;
    QListWidget *m_list = nullptr;
    QPushButton *m_remove = nullptr;
    QLineEdit *m_trigger = nullptr;
    QLineEdit *m_description = nullptr;
    QComboBox *m_dialect = nullptr;
    SqlEditor *m_body = nullptr;
    QLabel *m_problem = nullptr;
    QDialogButtonBox *m_buttons = nullptr;
};
