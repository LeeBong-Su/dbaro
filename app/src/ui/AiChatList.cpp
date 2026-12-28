#include "AiChatList.h"

#include <QAction>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

constexpr int kIdRole = Qt::UserRole + 1;

QString whenText(const QDateTime &time)
{
    const QDate today = QDate::currentDate();
    if (time.date() == today)
        return time.toString(QStringLiteral("HH:mm"));
    return time.toString(time.date().year() == today.year() ? QStringLiteral("MM-dd HH:mm") : QStringLiteral("yyyy-MM-dd"));
}

} // namespace

AiChatList::AiChatList(QWidget *parent)
    : QWidget(parent)
{
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("aiChatFilter"));
    m_filter->setPlaceholderText(tr("Search conversations (all words must match)"));
    m_filter->setClearButtonEnabled(true);
    auto *back = new QPushButton(tr("Back"), this);
    back->setToolTip(tr("Back to the conversation"));
    connect(back, &QPushButton::clicked, this, &AiChatList::closeRequested);
    auto *top = new QHBoxLayout;
    top->addWidget(m_filter, 1);
    top->addWidget(back);

    m_list = new QTreeWidget(this);
    m_list->setObjectName(QStringLiteral("aiChatList"));
    m_list->setRootIsDecorated(false);
    m_list->setUniformRowHeights(true);
    m_list->setAlternatingRowColors(true);
    m_list->setHeaderLabels({tr("Conversation"), tr("Last used"), tr("Cost")});
    m_list->headerItem()->setToolTip(2, tr("Estimated from Anthropic's list prices"));
    m_list->header()->setStretchLastSection(false);
    m_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_list->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_empty = new QLabel(this);
    m_empty->setObjectName(QStringLiteral("aiChatsEmpty"));
    m_empty->setWordWrap(true);
    m_empty->setForegroundRole(QPalette::PlaceholderText);

    m_open = new QPushButton(tr("Open"), this);
    m_rename = new QPushButton(tr("Rename..."), this);
    m_remove = new QPushButton(tr("Delete"), this);
    m_removeAll = new QPushButton(tr("Delete All..."), this);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_open);
    buttons->addWidget(m_rename);
    buttons->addWidget(m_remove);
    buttons->addStretch();
    buttons->addWidget(m_removeAll);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addLayout(top);
    layout->addWidget(m_empty);
    layout->addWidget(m_list, 1);
    layout->addLayout(buttons);

    connect(m_filter, &QLineEdit::textChanged, this, &AiChatList::applyFilter);
    connect(m_list, &QTreeWidget::itemSelectionChanged, this, &AiChatList::updateButtons);
    connect(m_list, &QTreeWidget::itemActivated, this, &AiChatList::openSelected); // 두 번 클릭, Enter
    connect(m_open, &QPushButton::clicked, this, &AiChatList::openSelected);
    connect(m_rename, &QPushButton::clicked, this, &AiChatList::renameSelected);
    connect(m_remove, &QPushButton::clicked, this, &AiChatList::removeSelected);
    connect(m_removeAll, &QPushButton::clicked, this, &AiChatList::removeAll);

    // 목록에서 오른쪽 클릭·F2·Delete
    auto addAction = [this](const QString &text, const QKeySequence &key, void (AiChatList::*slot)()) {
        auto *action = new QAction(text, m_list);
        action->setShortcut(key);
        action->setShortcutContext(Qt::WidgetShortcut);
        connect(action, &QAction::triggered, this, slot);
        m_list->addAction(action);
    };
    addAction(tr("Open"), {}, &AiChatList::openSelected);
    addAction(tr("Rename..."), QKeySequence(Qt::Key_F2), &AiChatList::renameSelected);
    addAction(tr("Delete"), QKeySequence(Qt::Key_Delete), &AiChatList::removeSelected);
    m_list->setContextMenuPolicy(Qt::ActionsContextMenu);
    updateButtons();
}

void AiChatList::reload(const QString &connectionId, const QString &connectionName, const QString &currentId)
{
    m_connectionId = connectionId;
    m_connectionName = connectionName;
    m_currentId = currentId;
    m_searchTexts.clear();
    const QString selected = selectedId();
    m_list->clear();
    for (const AiChat &chat : AiChatStore().list(connectionId)) {
        auto *item = new QTreeWidgetItem(m_list);
        item->setText(0, chat.title);
        item->setText(1, whenText(chat.updated));
        item->setData(0, kIdRole, chat.id);
        if (chat.spent.dollars > 0) {
            item->setText(2, AiCost::money(chat.spent.dollars));
            item->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        }
        item->setToolTip(0, QStringLiteral("%1\n%2").arg(chat.title, tr("%n question(s), started %1", nullptr, chat.questions)
                                                                         .arg(chat.created.toString(QStringLiteral("yyyy-MM-dd HH:mm")))));
        if (chat.id == currentId) {
            QFont font = item->font(0);
            font.setBold(true);
            item->setFont(0, font);
        }
        if (chat.id == selected)
            m_list->setCurrentItem(item);
    }
    applyFilter();
}

QString AiChatList::searchText(const QString &id)
{
    if (const auto it = m_searchTexts.constFind(id); it != m_searchTexts.constEnd())
        return *it;
    QStringList parts;
    if (const std::optional<AiChat> chat = AiChatStore().load(m_connectionId, id)) {
        parts << chat->title;
        for (const QJsonValue &value : chat->entries) {
            const QJsonObject entry = value.toObject();
            parts << entry.value(QStringLiteral("title")).toString() << entry.value(QStringLiteral("text")).toString()
                  << entry.value(QStringLiteral("detail")).toString();
        }
    }
    return *m_searchTexts.insert(id, parts.join(u'\n'));
}

void AiChatList::applyFilter()
{
    static const QRegularExpression spaces(QStringLiteral("\\s+"));
    const QStringList words = m_filter->text().split(spaces, Qt::SkipEmptyParts);
    int visible = 0;
    for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = m_list->topLevelItem(i);
        bool match = true;
        if (!words.isEmpty()) {
            const QString text = searchText(item->data(0, kIdRole).toString());
            for (const QString &word : words)
                match = match && text.contains(word, Qt::CaseInsensitive);
        }
        item->setHidden(!match);
        if (!match && item->isSelected())
            item->setSelected(false);
        visible += match;
    }
    const bool none = m_list->topLevelItemCount() == 0;
    m_empty->setText(none ? tr("No saved conversations for %1 yet.").arg(m_connectionName) : tr("No conversation matches."));
    m_empty->setVisible(none || visible == 0);
    updateButtons();
}

void AiChatList::updateButtons()
{
    const bool one = !selectedId().isEmpty();
    m_open->setEnabled(one);
    m_rename->setEnabled(one);
    m_remove->setEnabled(one);
    m_removeAll->setEnabled(m_list->topLevelItemCount() > 0);
}

QString AiChatList::selectedId() const
{
    const QList<QTreeWidgetItem *> items = m_list->selectedItems();
    return items.isEmpty() ? QString() : items.first()->data(0, kIdRole).toString();
}

void AiChatList::setFilterText(const QString &text)
{
    m_filter->setText(text);
}

int AiChatList::visibleCount() const
{
    int count = 0;
    for (int i = 0; i < m_list->topLevelItemCount(); ++i)
        count += !m_list->topLevelItem(i)->isHidden();
    return count;
}

void AiChatList::select(int visibleIndex)
{
    for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
        if (!m_list->topLevelItem(i)->isHidden() && visibleIndex-- == 0) {
            m_list->setCurrentItem(m_list->topLevelItem(i));
            return;
        }
    }
}

void AiChatList::openSelected()
{
    if (const QString id = selectedId(); !id.isEmpty())
        emit openRequested(id);
}

void AiChatList::renameSelected()
{
    const QString id = selectedId();
    if (id.isEmpty())
        return;
    bool ok = false;
    const QString title = QInputDialog::getText(this, tr("Rename Conversation"), tr("Name"), QLineEdit::Normal,
                                                m_list->selectedItems().first()->text(0), &ok).simplified();
    if (!ok || title.isEmpty())
        return;
    if (!AiChatStore().rename(m_connectionId, id, title)) {
        QMessageBox::warning(this, tr("Rename Conversation"), tr("The conversation could not be renamed."));
        return;
    }
    emit renamed(id, title);
    reload(m_connectionId, m_connectionName, m_currentId);
}

void AiChatList::removeSelected()
{
    const QString id = selectedId();
    if (id.isEmpty())
        return;
    const auto answer = QMessageBox::warning(this, tr("Delete Conversation"),
                                             tr("Delete the conversation \"%1\"? This cannot be undone.").arg(m_list->selectedItems().first()->text(0)),
                                             QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    emit aboutToRemove({id});
    if (!AiChatStore().remove(m_connectionId, id))
        QMessageBox::warning(this, tr("Delete Conversation"), tr("The conversation could not be deleted."));
    reload(m_connectionId, m_connectionName, id == m_currentId ? QString() : m_currentId);
}

void AiChatList::removeAll()
{
    QStringList ids;
    for (int i = 0; i < m_list->topLevelItemCount(); ++i)
        ids << m_list->topLevelItem(i)->data(0, kIdRole).toString();
    if (ids.isEmpty())
        return;
    const auto answer = QMessageBox::warning(this, tr("Delete All Conversations"),
                                             tr("Delete all %n saved conversation(s) of %1? This cannot be undone.", nullptr, int(ids.size()))
                                                 .arg(m_connectionName),
                                             QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    emit aboutToRemove(ids);
    bool ok = true; // 보여 준 것만 지운다 (목록을 연 뒤 생긴 대화는 남긴다)
    for (const QString &id : std::as_const(ids))
        ok = AiChatStore().remove(m_connectionId, id) && ok;
    if (!ok)
        QMessageBox::warning(this, tr("Delete All Conversations"), tr("Some conversations could not be deleted."));
    reload(m_connectionId, m_connectionName, QString());
}
