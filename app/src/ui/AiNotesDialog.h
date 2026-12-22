#pragma once

#include <QDialog>

class QLabel;
class QPlainTextEdit;
class QPushButton;

// AI 메모 창: 이 연결의 메모와 모든 연결의 메모를 한 줄에 하나씩 적는다 (AiNoteStore).
class AiNotesDialog : public QDialog
{
    Q_OBJECT

public:
    AiNotesDialog(const QString &connectionId, const QString &connectionName, QWidget *parent = nullptr);

    QPlainTextEdit *connectionNotes() const { return m_connection; }
    QPlainTextEdit *allNotes() const { return m_all; }

    void accept() override; // 저장하고 닫는다. 저장하지 못하면 열어 둔다

private:
    QString m_connectionId;
    QPlainTextEdit *m_connection = nullptr;
    QPlainTextEdit *m_all = nullptr;
};
