#include "SnippetDialog.h"

#include "Icons.h"
#include "SqlEditor.h"
#include "Theme.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpressionValidator>
#include <QSplitter>
#include <QVBoxLayout>

namespace {

constexpr int kIndexRole = Qt::UserRole;

QString dialectLabel(const QString &key)
{
    if (key == QLatin1String("oracle"))
        return QStringLiteral("Oracle·Tibero");
    if (key == QLatin1String("postgresql"))
        return QStringLiteral("PostgreSQL");
    if (key == QLatin1String("mysql"))
        return QStringLiteral("MySQL·MariaDB");
    return QCoreApplication::translate("SnippetDialog", "All databases");
}

SqlDialect dialectOf(const QString &key, SqlDialect fallback)
{
    if (key == QLatin1String("oracle"))
        return SqlDialect::Oracle;
    if (key == QLatin1String("postgresql"))
        return SqlDialect::PostgreSql;
    if (key == QLatin1String("mysql"))
        return SqlDialect::MySql;
    return fallback;
}

} // namespace

SnippetDialog::SnippetDialog(SqlDialect dialect, const QString &newBody, QWidget *parent)
    : QDialog(parent)
    , m_snippets(SqlSnippets::library())
    , m_editorDialect(dialect)
{
    setObjectName(QStringLiteral("snippetDialog"));
    setWindowTitle(tr("SQL Snippets"));
    resize(900, 560);

    // 왼쪽: 목록
    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter snippets"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, &SnippetDialog::applyFilter);
    m_list = new QListWidget(this);
    m_list->setObjectName(QStringLiteral("snippetList"));
    m_list->setUniformItemSizes(true);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_loading)
            return;
        QListWidgetItem *item = row >= 0 ? m_list->item(row) : nullptr;
        selectSnippet(item ? item->data(kIndexRole).toInt() : -1);
    });
    auto *add = new QPushButton(Icons::get(QStringLiteral("add")), tr("New"), this);
    add->setToolTip(tr("Make a new snippet"));
    connect(add, &QPushButton::clicked, this, [this] { addSnippet(); });
    m_remove = new QPushButton(tr("Delete"), this);
    connect(m_remove, &QPushButton::clicked, this, &SnippetDialog::removeCurrent);
    auto *restore = new QPushButton(tr("Restore Built-in"), this);
    restore->setToolTip(tr("Put the snippets that come with DBaro back as they were. Your own snippets stay."));
    connect(restore, &QPushButton::clicked, this, &SnippetDialog::restoreDefaults);

    auto *left = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addWidget(m_filter);
    leftLayout->addWidget(m_list, 1);
    auto *listButtons = new QHBoxLayout;
    listButtons->addWidget(add);
    listButtons->addWidget(m_remove);
    listButtons->addStretch();
    listButtons->addWidget(restore);
    leftLayout->addLayout(listButtons);

    // 오른쪽: 고른 스니펫
    m_trigger = new QLineEdit(this);
    m_trigger->setObjectName(QStringLiteral("snippetTrigger"));
    m_trigger->setPlaceholderText(tr("e.g. sel"));
    m_trigger->setToolTip(tr("Type it in the editor and press Tab. Letters, digits and _."));
    m_trigger->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[A-Za-z_][A-Za-z0-9_]{0,39}")), m_trigger));
    m_description = new QLineEdit(this);
    m_description->setObjectName(QStringLiteral("snippetDescription"));
    m_dialect = new QComboBox(this);
    m_dialect->setObjectName(QStringLiteral("snippetDialect"));
    for (const QString &key : {QString(), QStringLiteral("oracle"), QStringLiteral("postgresql"), QStringLiteral("mysql")})
        m_dialect->addItem(dialectLabel(key), key);
    m_body = new SqlEditor(this);
    m_body->setObjectName(QStringLiteral("snippetBody"));
    m_body->setDialect(dialect);
    m_body->setSnippetsEnabled(false); // 여기서 줄임말을 펼치면 자리 표시가 사라진다
    auto *help = new QLabel(tr("${1:table} is a place to fill in: Tab moves to the next one. The same number again repeats what you "
                               "type there. $0 is where the cursor ends up. Write \\$ for a $ before a digit or {."),
                            this);
    help->setWordWrap(true);
    help->setForegroundRole(QPalette::PlaceholderText);

    auto *form = new QFormLayout;
    form->addRow(tr("Abbreviation:"), m_trigger);
    form->addRow(tr("Description:"), m_description);
    form->addRow(tr("Database:"), m_dialect);
    auto *right = new QWidget(this);
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->addLayout(form);
    rightLayout->addWidget(new QLabel(tr("SQL:"), right));
    rightLayout->addWidget(m_body, 1);
    rightLayout->addWidget(help);

    connect(m_trigger, &QLineEdit::textEdited, this, [this] { storeCurrent(); });
    connect(m_description, &QLineEdit::textEdited, this, [this] { storeCurrent(); });
    connect(m_dialect, &QComboBox::activated, this, [this] {
        storeCurrent();
        m_body->setDialect(dialectOf(m_dialect->currentData().toString(), m_editorDialect));
    });
    connect(m_body, &QPlainTextEdit::textChanged, this, [this] { storeCurrent(); });

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({300, 600});

    m_problem = new QLabel(this);
    m_problem->setObjectName(QStringLiteral("snippetProblem"));
    m_problem->setStyleSheet(QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()));
    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(m_buttons, &QDialogButtonBox::accepted, this, &SnippetDialog::accept);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &SnippetDialog::reject);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(m_problem, 1);
    bottom->addWidget(m_buttons);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(splitter, 1);
    layout->addLayout(bottom);

    rebuildList();
    if (!newBody.trimmed().isEmpty()) {
        addSnippet(newBody);
    } else {
        // 지금 DB에서 쓰는 첫 스니펫부터
        int first = -1;
        for (int i = 0; i < m_snippets.size() && first < 0; ++i) {
            if (m_snippets.at(i).appliesTo(dialect))
                first = i;
        }
        selectSnippet(first >= 0 ? first : (m_snippets.isEmpty() ? -1 : 0));
    }
    validate();
}

QPushButton *SnippetDialog::okButton() const
{
    return m_buttons->button(QDialogButtonBox::Ok);
}

QString SnippetDialog::problem() const
{
    return SqlSnippets::problem(m_snippets);
}

void SnippetDialog::rebuildList()
{
    m_loading = true;
    m_list->clear();
    for (int i = 0; i < m_snippets.size(); ++i) {
        auto *item = new QListWidgetItem(Icons::get(QStringLiteral("snippet")), QString(), m_list);
        item->setData(kIndexRole, i);
        updateItem(i);
    }
    m_loading = false;
    applyFilter();
}

void SnippetDialog::updateItem(int index)
{
    for (int row = 0; row < m_list->count(); ++row) {
        QListWidgetItem *item = m_list->item(row);
        if (item->data(kIndexRole).toInt() != index)
            continue;
        const SqlSnippet &snippet = m_snippets.at(index);
        QString text = snippet.trigger.isEmpty() ? tr("(no abbreviation)") : snippet.trigger;
        if (!snippet.description.isEmpty())
            text += QStringLiteral("  —  ") + snippet.description;
        if (!snippet.dialect.isEmpty())
            text += QStringLiteral("  [%1]").arg(dialectLabel(snippet.dialect));
        item->setText(text);
        item->setToolTip(snippet.body);
        return;
    }
}

void SnippetDialog::applyFilter()
{
    const QString filter = m_filter->text().trimmed();
    for (int row = 0; row < m_list->count(); ++row) {
        QListWidgetItem *item = m_list->item(row);
        const SqlSnippet &snippet = m_snippets.at(item->data(kIndexRole).toInt());
        const bool show = filter.isEmpty() || snippet.trigger.contains(filter, Qt::CaseInsensitive)
                          || snippet.description.contains(filter, Qt::CaseInsensitive) || snippet.body.contains(filter, Qt::CaseInsensitive);
        item->setHidden(!show);
    }
}

void SnippetDialog::selectSnippet(int index)
{
    m_current = index >= 0 && index < m_snippets.size() ? index : -1;
    m_loading = true;
    for (int row = 0; row < m_list->count(); ++row) {
        if (m_list->item(row)->data(kIndexRole).toInt() == m_current) {
            m_list->setCurrentRow(row);
            break;
        }
    }
    if (m_current < 0)
        m_list->setCurrentRow(-1);
    m_loading = false;
    showCurrent();
}

void SnippetDialog::showCurrent()
{
    m_loading = true;
    const bool has = m_current >= 0;
    const SqlSnippet snippet = has ? m_snippets.at(m_current) : SqlSnippet();
    m_trigger->setText(snippet.trigger);
    m_description->setText(snippet.description);
    m_dialect->setCurrentIndex(qMax(0, m_dialect->findData(snippet.dialect)));
    m_body->setDialect(dialectOf(snippet.dialect, m_editorDialect));
    m_body->setPlainText(snippet.body);
    for (QWidget *widget : std::initializer_list<QWidget *>{m_trigger, m_description, m_dialect, m_body, m_remove})
        widget->setEnabled(has);
    m_loading = false;
}

void SnippetDialog::storeCurrent()
{
    if (m_loading || m_current < 0)
        return;
    SqlSnippet &snippet = m_snippets[m_current];
    snippet.trigger = m_trigger->text().trimmed();
    snippet.description = m_description->text().trimmed();
    snippet.dialect = m_dialect->currentData().toString();
    snippet.body = m_body->toPlainText();
    updateItem(m_current);
    validate();
}

void SnippetDialog::validate()
{
    const QString text = problem();
    m_problem->setText(text);
    okButton()->setEnabled(text.isEmpty());
}

void SnippetDialog::addSnippet(const QString &body)
{
    SqlSnippet snippet;
    snippet.body = body;
    // 고른 SQL에서 만들면 지금 DB용, 아니면 모든 DB용
    if (!body.isEmpty())
        snippet.dialect = SqlSnippets::dialectKey(m_editorDialect);
    m_snippets.append(snippet);
    m_filter->clear();
    rebuildList();
    selectSnippet(int(m_snippets.size()) - 1);
    validate();
    m_trigger->setFocus();
}

void SnippetDialog::removeCurrent()
{
    if (m_current < 0)
        return;
    const int removed = m_current;
    m_snippets.removeAt(removed);
    rebuildList();
    selectSnippet(qMin(removed, int(m_snippets.size()) - 1));
    validate();
}

void SnippetDialog::restoreDefaults()
{
    const QString trigger = m_current >= 0 ? m_snippets.at(m_current).trigger : QString();
    const QString dialect = m_current >= 0 ? m_snippets.at(m_current).dialect : QString();
    m_snippets = SqlSnippets::restoreDefaults(m_snippets);
    rebuildList();
    int keep = -1;
    for (int i = 0; i < m_snippets.size() && keep < 0; ++i) {
        if (m_snippets.at(i).trigger == trigger && m_snippets.at(i).dialect == dialect)
            keep = i;
    }
    selectSnippet(keep >= 0 ? keep : 0);
    validate();
}

void SnippetDialog::accept()
{
    storeCurrent();
    if (!problem().isEmpty()) {
        validate();
        return;
    }
    QString error;
    if (!SqlSnippets::setLibrary(m_snippets, &error)) {
        QMessageBox::warning(this, windowTitle(), tr("Could not save the snippets.\n%1").arg(error));
        return;
    }
    QDialog::accept();
}
