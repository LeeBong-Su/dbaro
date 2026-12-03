#include "BindPanel.h"

#include "Icons.h"

#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

BindPanel::BindPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("bindPanel"));
    setAttribute(Qt::WA_StyledBackground);
    setMinimumWidth(200);

    auto *title = new QLabel(tr("Bind Variables"), this);
    title->setObjectName(QStringLiteral("bindPanelTitle"));
    auto *close = new QToolButton(this);
    close->setObjectName(QStringLiteral("bindPanelClose"));
    close->setIcon(Icons::get(QStringLiteral("close")));
    close->setIconSize(QSize(12, 12));
    close->setAutoRaise(true);
    close->setFocusPolicy(Qt::NoFocus);
    close->setToolTip(tr("Close (a run that is waiting for values is cancelled)"));
    connect(close, &QToolButton::clicked, this, &BindPanel::closePanel);
    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->addWidget(title);
    header->addStretch();
    header->addWidget(close);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("bindStatus"));
    m_status->setWordWrap(true);

    // 값 칸 바로 아래에 Execute·Cancel (변수가 많으면 함께 스크롤된다)
    m_rows = new QWidget;
    m_rows->setObjectName(QStringLiteral("bindRows"));
    m_grid = new QGridLayout;
    m_grid->setContentsMargins(0, 0, 0, 0);
    m_grid->setHorizontalSpacing(6);
    m_grid->setVerticalSpacing(6);
    m_grid->setColumnStretch(1, 1);
    m_buttons = new QWidget(m_rows);
    auto *buttons = new QHBoxLayout(m_buttons);
    buttons->setContentsMargins(0, 0, 0, 0);
    m_execute = new QPushButton(tr("Execute"), m_buttons);
    m_execute->setObjectName(QStringLiteral("bindExecute"));
    m_execute->installEventFilter(this);
    auto *cancel = new QPushButton(tr("Cancel"), m_buttons);
    cancel->setObjectName(QStringLiteral("bindCancel"));
    connect(m_execute, &QPushButton::clicked, this, &BindPanel::execute);
    connect(cancel, &QPushButton::clicked, this, [this] { this->cancel(); });
    buttons->addStretch();
    buttons->addWidget(m_execute);
    buttons->addWidget(cancel);
    m_buttons->hide();
    auto *rows = new QVBoxLayout(m_rows);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(10);
    rows->addLayout(m_grid);
    rows->addWidget(m_buttons);
    rows->addStretch();

    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("bindScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(m_rows);
    scroll->viewport()->setAutoFillBackground(false);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 6, 6, 10);
    layout->setSpacing(8);
    layout->addLayout(header);
    layout->addWidget(m_status);
    layout->addWidget(scroll, 1);
}

void BindPanel::ask(const Request &request)
{
    stopWaiting();
    build(request.variables, request.known);
    m_request = request;
    m_execute->setText(request.actionText.isEmpty() ? tr("Execute") : request.actionText);
    m_waitingText = request.document ? request.document->toPlainText() : QString();
    if (request.document) {
        m_documentWatch = connect(request.document, &QTextDocument::contentsChanged, this, [this] {
            // 글자를 고쳤을 때만 (서식만 바뀌면 글이 그대로다)
            if (m_waiting && m_request.document && m_request.document->toPlainText() != m_waitingText)
                cancel(tr("The SQL changed, so it was not run. Run it again to use these values."));
        });
    }
    setWaiting(true, tr("Enter the values, then press %1 (Enter). Esc cancels.").arg(m_execute->text()));
    for (QLineEdit *field : std::as_const(m_fields)) {
        if (field->isEnabled()) {
            field->setFocus();
            field->selectAll();
            break;
        }
    }
}

void BindPanel::askOrRun(const Request &request)
{
    QWidget *focus = QApplication::focusWidget();
    const bool typing = m_waiting && focus && isAncestorOf(focus);
    const auto keys = [](const QList<BindVariable> &variables) {
        QStringList result;
        for (const BindVariable &variable : variables)
            result.append(variable.key());
        return result;
    };
    const bool same = keys(m_variables) == keys(request.variables);
    ask(request); // 넣던 값이 다시 채워진다
    if (typing && same)
        execute();
}

void BindPanel::present(const QList<BindVariable> &variables, const QHash<QString, SqlBinds::Value> &known,
                        const QString &note)
{
    stopWaiting();
    build(variables, known);
    setWaiting(false, note);
}

void BindPanel::execute()
{
    if (!m_waiting)
        return;
    if (m_request.document && m_request.document->toPlainText() != m_waitingText) {
        cancel(tr("The SQL changed, so it was not run. Run it again to use these values."));
        return;
    }
    const QList<SqlBinds::Value> entered = values();
    const auto onExecute = m_request.onExecute;
    rememberDrafts();
    m_request = {};
    setWaiting(false, tr("Values from the last run. They are filled in again the next time."));
    emit finished();
    if (onExecute)
        onExecute(entered);
}

void BindPanel::cancel(const QString &note)
{
    if (!m_waiting)
        return;
    const auto onCancel = m_request.onCancel;
    rememberDrafts();
    m_request = {};
    setWaiting(false, note.isEmpty() ? tr("Not run.") : note);
    emit finished();
    if (onCancel)
        onCancel();
}

void BindPanel::stopWaiting()
{
    if (!m_waiting)
        return;
    rememberDrafts();
    m_request = {};
    setWaiting(false, tr("Not run."));
}

QList<SqlBinds::Value> BindPanel::values() const
{
    QList<SqlBinds::Value> values;
    for (int i = 0; i < m_fields.size(); ++i) {
        SqlBinds::Value value;
        value.text = m_fields[i]->text();
        value.type = SqlBinds::Value::Type(m_types[i]->currentData().toInt());
        values.append(value);
    }
    return values;
}

void BindPanel::setValue(int index, const QString &text, SqlBinds::Value::Type type)
{
    if (index < 0 || index >= m_fields.size())
        return;
    m_fields[index]->setText(text);
    m_types[index]->setCurrentIndex(m_types[index]->findData(int(type)));
}

QString BindPanel::statusText() const
{
    return m_status->text();
}

bool BindPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (!m_waiting || (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress))
        return QWidget::eventFilter(watched, event);
    const auto *key = static_cast<QKeyEvent *>(event);
    const Qt::KeyboardModifiers modifiers = key->modifiers() & ~Qt::KeypadModifier;
    const bool enter = (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
                       && (modifiers == Qt::NoModifier || modifiers == Qt::ControlModifier);
    const bool escape = key->key() == Qt::Key_Escape && modifiers == Qt::NoModifier;
    if (!enter && !escape)
        return QWidget::eventFilter(watched, event);
    // 창의 Ctrl+Enter(실행) 단축키가 에디터의 문장을 다시 실행하지 않게 여기서 받는다
    event->accept();
    if (event->type() == QEvent::KeyPress) {
        if (enter)
            execute();
        else
            cancel();
    }
    return true;
}

void BindPanel::build(const QList<BindVariable> &variables, const QHash<QString, SqlBinds::Value> &known)
{
    rememberDrafts();
    // 키 입력을 처리하는 중에 다시 만들 수 있으므로 옛 칸은 나중에 지운다
    while (QLayoutItem *item = m_grid->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            widget->setObjectName(QString()); // 새 칸과 이름이 겹치지 않게
            widget->removeEventFilter(this);
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    m_fields.clear();
    m_types.clear();
    m_variables = variables;

    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    for (int i = 0; i < variables.size(); ++i) {
        const BindVariable &variable = variables[i];
        auto *label = new QLabel(variable.label(), m_rows);
        label->setFont(mono);
        label->setToolTip(variable.label());
        auto *field = new QLineEdit(m_rows);
        field->setObjectName(QStringLiteral("bindValue%1").arg(i));
        field->setMinimumWidth(80);
        auto *type = new QComboBox(m_rows);
        type->setObjectName(QStringLiteral("bindType%1").arg(i));
        type->addItem(tr("Auto"), int(SqlBinds::Value::Type::Auto));
        type->addItem(tr("Text"), int(SqlBinds::Value::Type::Text));
        type->addItem(tr("Raw SQL"), int(SqlBinds::Value::Type::Raw));
        type->addItem(tr("NULL"), int(SqlBinds::Value::Type::Null));
        type->setToolTip(tr("Auto: numbers as they are, anything else as a string.\n"
                            "Text: always a quoted string.\nRaw SQL: as typed (e.g. SYSDATE).\nNULL: NULL."));
        if (variable.kind == BindVariable::Kind::Substitution) {
            type->setVisible(false); // SQL*Plus처럼 입력한 그대로 넣는다
            field->setToolTip(tr("Substitution variable: the text is inserted as typed (add quotes for strings)."));
        }
        connect(type, &QComboBox::currentIndexChanged, field, [field, type] {
            field->setEnabled(type->currentData().toInt() != int(SqlBinds::Value::Type::Null));
        });

        // 이 패널에 넣었던 값이 먼저, 없으면 탭·앱이 기억한 값
        const QHash<QString, SqlBinds::Value> &source = m_drafts.contains(variable.key()) ? m_drafts : known;
        const auto it = source.constFind(variable.key());
        if (it != source.constEnd()) {
            field->setText(it->text);
            type->setCurrentIndex(type->findData(int(it->type)));
        }
        field->installEventFilter(this);
        type->installEventFilter(this);
        m_grid->addWidget(label, i, 0);
        m_grid->addWidget(field, i, 1);
        m_grid->addWidget(type, i, 2);
        m_fields.append(field);
        m_types.append(type);
    }
    if (!m_types.isEmpty())
        setTabOrder(m_types.last(), m_execute);
}

void BindPanel::rememberDrafts()
{
    const QList<SqlBinds::Value> current = values();
    for (int i = 0; i < current.size() && i < m_variables.size(); ++i)
        m_drafts.insert(m_variables[i].key(), current[i]);
}

void BindPanel::setWaiting(bool waiting, const QString &status)
{
    m_waiting = waiting;
    if (!waiting) {
        disconnect(m_documentWatch);
        m_waitingText.clear();
    }
    m_buttons->setVisible(waiting);
    m_status->setText(status);
    m_status->setVisible(!status.isEmpty());
    m_status->setProperty("waiting", waiting);
    m_status->style()->unpolish(m_status);
    m_status->style()->polish(m_status);
}

void BindPanel::closePanel()
{
    cancel();
    hide();
    emit finished();
}
