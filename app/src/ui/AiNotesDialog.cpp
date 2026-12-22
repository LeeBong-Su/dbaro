#include "AiNotesDialog.h"

#include "ai/AiNoteStore.h"

#include <QDialogButtonBox>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

AiNotesDialog::AiNotesDialog(const QString &connectionId, const QString &connectionName, QWidget *parent)
    : QDialog(parent)
    , m_connectionId(connectionId)
{
    setWindowTitle(tr("AI Notes"));
    auto *intro = new QLabel(tr("What the AI should always know: what your words and codes mean, which tables matter, how you like SQL. "
                                "One note per line. The notes are sent with your questions to the AI assistant and AI Edit, and Claude Code "
                                "can read them. Do not write passwords or personal data here."),
                             this);
    intro->setWordWrap(true);
    intro->setForegroundRole(QPalette::PlaceholderText);

    m_connection = new QPlainTextEdit(this);
    m_connection->setObjectName(QStringLiteral("aiConnectionNotes"));
    m_connection->setPlaceholderText(tr("orders.status: 10 = received, 20 = shipped, 90 = cancelled\n"
                                        "Monthly sales always come from the view v_sales_month"));
    m_all = new QPlainTextEdit(this);
    m_all->setObjectName(QStringLiteral("aiAllNotes"));
    m_all->setPlaceholderText(tr("Write JOINs in ANSI style\nKeywords in upper case, one column per line"));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &AiNotesDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addWidget(new QLabel(tr("Only for %1").arg(connectionName), this));
    layout->addWidget(m_connection, 3);
    layout->addWidget(new QLabel(tr("For every connection"), this));
    layout->addWidget(m_all, 2);
    layout->addWidget(buttons);
    resize(600, 520);

    QString error;
    const AiNoteStore::Notes notes = AiNoteStore().load(connectionId, &error);
    m_connection->setPlainText(notes.connection.join(u'\n'));
    m_all->setPlainText(notes.all.join(u'\n'));
    if (!error.isEmpty()) {
        // 깨진 파일을 덮어쓰지 않는다
        auto *problem = new QLabel(error, this);
        problem->setObjectName(QStringLiteral("aiNotesError"));
        problem->setWordWrap(true);
        layout->insertWidget(1, problem);
        buttons->button(QDialogButtonBox::Save)->setEnabled(false);
    }
}

void AiNotesDialog::accept()
{
    AiNoteStore::Notes notes;
    notes.connection = AiNoteStore::parse(m_connection->toPlainText());
    notes.all = AiNoteStore::parse(m_all->toPlainText());
    // 길거나 많은 메모는 잘린다: 말없이 자르지 않는다
    for (const auto &[edit, kept] : {std::pair{m_connection, notes.connection}, std::pair{m_all, notes.all}}) {
        int lines = 0;
        bool tooLong = false;
        for (const QString &line : edit->toPlainText().split(u'\n')) {
            lines += !line.trimmed().isEmpty();
            tooLong = tooLong || line.simplified().size() > AiNoteStore::kMaxLength;
        }
        if (tooLong || lines > AiNoteStore::kMaxNotes) {
            QMessageBox::warning(this, windowTitle(), tr("A note can have up to %1 characters, and each list up to %2 notes.")
                                                          .arg(AiNoteStore::kMaxLength).arg(AiNoteStore::kMaxNotes));
            edit->setFocus();
            return;
        }
    }
    QString error;
    if (!AiNoteStore().save(m_connectionId, notes, &error)) {
        QMessageBox::warning(this, windowTitle(), tr("Could not save the notes: %1").arg(error));
        return;
    }
    QDialog::accept();
}
