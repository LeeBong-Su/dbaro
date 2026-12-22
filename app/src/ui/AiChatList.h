#pragma once

#include "ai/AiChatStore.h"

#include <QHash>
#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

// AI 도우미의 저장한 대화 목록 (Chats 단추). 이 연결의 대화만, 최근 것이 위.
// 찾기는 제목과 주고받은 글에서 모든 단어가 들어 있는 대화를 남긴다 (글은 처음 찾을 때 읽는다).
class AiChatList : public QWidget
{
    Q_OBJECT

public:
    explicit AiChatList(QWidget *parent = nullptr);

    void reload(const QString &connectionId, const QString &connectionName, const QString &currentId);
    void setFilterText(const QString &text);
    int visibleCount() const;
    QString selectedId() const;
    void select(int visibleIndex);

signals:
    void openRequested(const QString &id);
    void closeRequested(); // 대화로 돌아간다
    void renamed(const QString &id, const QString &title);
    void aboutToRemove(const QStringList &ids); // 지우기 바로 전 (지금 대화면 패널이 먼저 비운다)

private:
    void applyFilter();
    void updateButtons();
    void openSelected();
    void renameSelected();
    void removeSelected();
    void removeAll();
    QString searchText(const QString &id);

    QString m_connectionId;
    QString m_connectionName;
    QString m_currentId;
    QHash<QString, QString> m_searchTexts; // 대화 id → 찾을 글
    QLineEdit *m_filter = nullptr;
    QTreeWidget *m_list = nullptr;
    QLabel *m_empty = nullptr;
    QPushButton *m_open = nullptr;
    QPushButton *m_rename = nullptr;
    QPushButton *m_remove = nullptr;
    QPushButton *m_removeAll = nullptr;
};
