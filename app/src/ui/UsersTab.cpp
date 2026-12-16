#include "UsersTab.h"

#include "BusyIndicator.h"
#include "QuerySession.h"
#include "SqlHighlighter.h"
#include "Theme.h"
#include "core/SqlDialect.h"
#include "core/SqlIdentifiers.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
constexpr auto kShowSystemKey = "users/showSystem";
constexpr int kRevokeRole = Qt::UserRole;
constexpr int kGrantRole = Qt::UserRole + 1;
constexpr int kIndexRole = Qt::UserRole + 2;

enum ListColumn { NameColumn, KindColumn, StatusColumn, DetailColumn, CreatedColumn, ExpiresColumn, LastLoginColumn };

bool oracleFamily(DbType type) { return type == DbType::Oracle || type == DbType::Tibero; }
bool mysqlFamily(DbType type) { return type == DbType::MySQL || type == DbType::MariaDB; }

QTableWidget *makeTable(const QStringList &headers, QWidget *parent)
{
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 8);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setAlternatingRowColors(true);
    table->setWordWrap(false);
    table->setFrameShape(QFrame::NoFrame);
    return table;
}

QString text(const QCborValue &value)
{
    if (value.isString()) {
        QString s = value.toString();
        // 날짜는 분까지 (Oracle TIMESTAMP WITH TIME ZONE은 글자로 온다)
        static const QRegularExpression date(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}[ T]\\d{2}:\\d{2}"));
        if (date.match(s).hasMatch())
            return s.left(16).replace(u'T', u' ');
        return s;
    }
    if (value.isInteger())
        return QString::number(value.toInteger());
    if (value.isDouble())
        return QString::number(value.toDouble());
    return {};
}

QStringList strings(const QCborValue &value)
{
    QStringList list;
    for (const QCborValue &item : value.toArray())
        list << item.toString();
    return list;
}

QString yes(bool on)
{
    return on ? UsersTab::tr("Yes") : QString();
}

QString bytes(const QCborValue &value)
{
    const qint64 n = value.toInteger(-1);
    if (n < 0)
        return UsersTab::tr("unlimited");
    if (n >= 1024LL * 1024 * 1024 && n % (1024LL * 1024 * 1024) == 0)
        return QStringLiteral("%1 GB").arg(n / (1024LL * 1024 * 1024));
    return QStringLiteral("%1 MB").arg(QLocale().toString(double(n) / (1024 * 1024), 'f', n % (1024 * 1024) == 0 ? 0 : 1));
}

QString joinStatements(const QStringList &list)
{
    return list.isEmpty() ? QString() : list.join(QStringLiteral(";\n")) + u';';
}
} // namespace

UsersTab::UsersTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent)
    , m_profile(profile)
{
    setObjectName(QStringLiteral("usersTab"));
    m_session = new QuerySession(engine, this);
    connect(m_session, &QuerySession::message, this, [this](const QString &line, bool isError) {
        if (isError)
            setStatus(line, true);
    });

    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read the users, roles and privileges again (F5)"));
    m_refresh->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_refresh, &QPushButton::clicked, this, &UsersTab::refresh);
    auto *newUser = new QPushButton(tr("New User..."), this);
    newUser->setObjectName(QStringLiteral("usersNewUser"));
    newUser->setToolTip(tr("Open a CREATE USER script to fill in, in a new query tab"));
    connect(newUser, &QPushButton::clicked, this, [this] { emit openSqlRequested(newUserScript(), tr("New User")); });
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("usersStatus"));
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *header = new QHBoxLayout;
    header->addWidget(m_refresh);
    header->addWidget(newUser);
    header->addSpacing(12);
    header->addWidget(m_status, 1);

    // 왼쪽: 사용자와 롤
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("usersFilter"));
    m_filter->setPlaceholderText(tr("Filter users and roles"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, [this] { fillList(); });
    m_showSystem = new QCheckBox(tr("System accounts"), this);
    m_showSystem->setObjectName(QStringLiteral("usersShowSystem"));
    m_showSystem->setToolTip(tr("Also show the accounts and roles the database made for itself"));
    m_showSystem->setChecked(QSettings().value(kShowSystemKey, false).toBool());
    connect(m_showSystem, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue(kShowSystemKey, on);
        fillList(false);
    });
    m_principals = makeTable({tr("Name"), tr("Type"), tr("Status"), tr("Details"), tr("Created"), tr("Expires"), tr("Last Login")}, this);
    m_principals->setObjectName(QStringLiteral("usersList"));
    m_principals->setSelectionMode(QAbstractItemView::SingleSelection);
    m_principals->setSortingEnabled(true);
    m_principals->horizontalHeader()->setSortIndicator(NameColumn, Qt::AscendingOrder); // 기본은 이름 오름차순
    m_principals->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_principals, &QWidget::customContextMenuRequested, this, &UsersTab::showMenu);
    connect(m_principals, &QTableWidget::itemSelectionChanged, this, [this] {
        updateButtons();
        loadDetails();
    });
    auto *left = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    auto *filterRow = new QHBoxLayout;
    filterRow->addWidget(m_filter, 1);
    filterRow->addWidget(m_showSystem);
    leftLayout->addLayout(filterRow);
    leftLayout->addWidget(m_principals, 1);

    // 오른쪽: 고른 것의 권한
    m_title = new QLabel(this);
    m_title->setObjectName(QStringLiteral("usersDetailTitle"));
    m_title->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("usersDetailSummary"));
    m_summary->setWordWrap(true);
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_system = makeTable({tr("Privilege"), tr("Admin Option")}, this);
    m_system->setObjectName(QStringLiteral("usersSystemPrivileges"));
    m_roles = makeTable({tr("Role"), tr("Admin Option"), tr("Default")}, this);
    m_roles->setObjectName(QStringLiteral("usersRoles"));
    m_objects = makeTable({tr("Type"), tr("Schema"), tr("Object"), tr("Column"), tr("Privilege"), tr("Grantable"), tr("Grantor")}, this);
    m_objects->setObjectName(QStringLiteral("usersObjectPrivileges"));
    m_members = makeTable({tr("Member"), tr("Admin Option")}, this);
    m_members->setObjectName(QStringLiteral("usersMembers"));
    for (QTableWidget *t : {m_system, m_roles, m_objects, m_members}) {
        t->setSelectionMode(QAbstractItemView::ExtendedSelection);
        t->setSortingEnabled(true);
        t->horizontalHeader()->setSortIndicator(0, Qt::AscendingOrder);
        connect(t, &QTableWidget::itemSelectionChanged, this, &UsersTab::updateButtons);
    }
    m_script = new QPlainTextEdit(this);
    m_script->setObjectName(QStringLiteral("usersScript"));
    m_script->setReadOnly(true);
    m_script->setFrameShape(QFrame::NoFrame);
    m_script->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_script->setLineWrapMode(QPlainTextEdit::NoWrap);
    auto *highlighter = new SqlHighlighter(m_script->document());
    highlighter->setDialect(sqlDialectFor(profile.type));
    highlighter->setDarkTheme(Theme::current() == Theme::Kind::Dark);

    m_pages = new QTabWidget(this);
    m_pages->setObjectName(QStringLiteral("usersPages"));
    m_pages->setDocumentMode(true);
    m_pages->addTab(m_system, {});
    m_pages->addTab(m_roles, {});
    m_pages->addTab(m_objects, {});
    m_pages->addTab(m_members, {});
    m_pages->addTab(m_script, tr("Script"));
    connect(m_pages, &QTabWidget::currentChanged, this, &UsersTab::updateButtons);

    m_notes = new QLabel(this);
    m_notes->setObjectName(QStringLiteral("usersNotes"));
    m_notes->setWordWrap(true);
    m_notes->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_notes->setStyleSheet(QStringLiteral("color: gray;"));

    m_grant = new QPushButton(tr("Grant..."), this);
    m_grant->setObjectName(QStringLiteral("usersGrant"));
    m_grant->setToolTip(tr("Choose object privileges, roles or system privileges to grant, and open the GRANT statements in a new query tab"));
    connect(m_grant, &QPushButton::clicked, this, &UsersTab::grant);
    m_revoke = new QPushButton(tr("Revoke Selected"), this);
    m_revoke->setObjectName(QStringLiteral("usersRevoke"));
    m_revoke->setToolTip(tr("Open REVOKE statements for the selected rows in a new query tab (they are not run)"));
    connect(m_revoke, &QPushButton::clicked, this, &UsersTab::revokeSelected);
    m_openScript = new QPushButton(tr("Open Script"), this);
    m_openScript->setObjectName(QStringLiteral("usersOpenScript"));
    m_openScript->setToolTip(tr("Open the statements that make this user or role again with its privileges, in a new query tab"));
    connect(m_openScript, &QPushButton::clicked, this, &UsersTab::openScript);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_notes, 1);
    buttons->addWidget(m_grant);
    buttons->addWidget(m_revoke);
    buttons->addWidget(m_openScript);

    auto *right = new QWidget(this);
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(4);
    rightLayout->addWidget(m_title);
    rightLayout->addWidget(m_summary);
    rightLayout->addWidget(m_pages, 1);
    rightLayout->addLayout(buttons);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 8);
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    m_busy = new BusyOverlay(m_pages, this);
    m_busy->setDelay(250);

    // 페이지 이름은 DBMS마다 (PostgreSQL은 시스템 권한 대신 롤 속성, MySQL은 전역 권한)
    const QString systemLabel = m_profile.type == DbType::PostgreSQL ? tr("Attributes")
                                : mysqlFamily(m_profile.type)         ? tr("Global Privileges")
                                                                      : tr("System Privileges");
    m_system->setHorizontalHeaderItem(0, new QTableWidgetItem(m_profile.type == DbType::PostgreSQL ? tr("Attribute") : tr("Privilege")));
    if (mysqlFamily(m_profile.type))
        m_system->setHorizontalHeaderItem(1, new QTableWidgetItem(tr("Grant Option")));
    m_pages->setTabText(int(Page::System), systemLabel);
    m_pages->setTabText(int(Page::Roles), tr("Granted Roles"));
    m_pages->setTabText(int(Page::Objects), tr("Object Privileges"));
    m_pages->setTabText(int(Page::Members), tr("Members"));
    updateButtons();
}

UsersTab::~UsersTab() = default;

void UsersTab::start(const ConnectSpec &spec)
{
    m_spec = spec;
    m_started = true;
    loadList();
}

void UsersTab::refresh()
{
    if (!m_started)
        return;
    m_pendingSelection = selectedName();
    loadList();
}

QTableWidget *UsersTab::table(Page page) const
{
    switch (page) {
    case Page::System: return m_system;
    case Page::Roles: return m_roles;
    case Page::Objects: return m_objects;
    case Page::Members: return m_members;
    case Page::Script: return nullptr;
    }
    return nullptr;
}

QString UsersTab::statusText() const
{
    return m_status->text();
}

QString UsersTab::notesText() const
{
    return m_notes->text();
}

QString UsersTab::detailTitle() const
{
    return m_title->text();
}

void UsersTab::showPage(Page page)
{
    m_pages->setCurrentIndex(int(page));
}

void UsersTab::setStatus(const QString &text, bool error)
{
    m_status->setText(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
    m_status->setToolTip(error ? text : QString());
}

void UsersTab::connectThen(std::function<void()> work)
{
    if (m_session->isConnected()) {
        work();
        return;
    }
    if (m_session->isConnecting()) {
        m_session->whenConnected([work](bool ok) {
            if (ok)
                work();
        });
        return;
    }
    setStatus(tr("Connecting..."));
    QPointer<UsersTab> self(this);
    m_session->connectTo(m_spec, m_profile.id, [self, work](bool ok) {
        if (!self)
            return;
        if (ok)
            work();
        else
            self->m_listLoading = false;
    });
}

void UsersTab::loadList()
{
    if (m_listLoading)
        return;
    m_listLoading = true;
    QPointer<UsersTab> self(this);
    connectThen([self] {
        if (!self)
            return;
        self->setStatus(tr("Reading users and roles..."));
        self->m_session->call(QStringLiteral("users"), {}, [self](const QCborMap &result, const EngineError &error) {
            if (!self)
                return;
            self->m_listLoading = false;
            if (error.isError()) {
                self->showError(error);
                return;
            }
            self->showList(result);
        });
    });
}

void UsersTab::showError(const EngineError &error)
{
    setStatus(tr("Could not read: %1").arg(error.message.section(u'\n', 0, 0)), true);
    m_status->setToolTip(error.message);
}

void UsersTab::showList(const QCborMap &result)
{
    m_list = result.value(QStringLiteral("principals")).toArray();
    m_current = result.value(QStringLiteral("current")).toString();
    m_full = result.value(QStringLiteral("full")).toBool(true);
    m_loaded = true;
    int users = 0;
    int roles = 0;
    for (const QCborValue &value : m_list) {
        const QCborMap p = value.toMap();
        if (p.value(QStringLiteral("system")).toBool())
            continue;
        (p.value(QStringLiteral("kind")).toString() == u"role" ? roles : users)++;
    }
    QString status = tr("%n user(s)", nullptr, users) + QStringLiteral(" · ") + tr("%n role(s)", nullptr, roles);
    const QStringList notes = strings(result.value(QStringLiteral("notes")));
    if (!notes.isEmpty())
        status += QStringLiteral(" · ") + notes.join(u' ');
    setStatus(status, !m_full);
    if (m_pendingSelection.isEmpty())
        m_pendingSelection = selectedName();
    fillList(true);
    emit loaded();
}

void UsersTab::fillList(bool reloadDetails)
{
    const QString keep = m_pendingSelection.isEmpty() ? selectedName() : m_pendingSelection;
    m_pendingSelection.clear();
    const QString filter = m_filter->text().trimmed();
    const bool showSystem = m_showSystem->isChecked();
    {
        const QSignalBlocker blocker(m_principals);
        m_principals->setSortingEnabled(false);
        m_principals->clearContents();
        m_principals->setRowCount(0);
        QVector<bool> used(m_principals->columnCount(), false);
        used[NameColumn] = used[KindColumn] = true;
        int row = 0;
        for (int i = 0; i < m_list.size(); ++i) {
            const QCborMap p = m_list[i].toMap();
            const QString name = p.value(QStringLiteral("name")).toString();
            if (!showSystem && p.value(QStringLiteral("system")).toBool() && name != m_current)
                continue;
            if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive))
                continue;
            const bool role = p.value(QStringLiteral("kind")).toString() == u"role";
            QString detail;
            if (m_profile.type == DbType::PostgreSQL) {
                detail = strings(p.value(QStringLiteral("attributes"))).join(u' ');
                const QString comment = p.value(QStringLiteral("comment")).toString();
                if (!comment.isEmpty())
                    detail += (detail.isEmpty() ? QString() : QStringLiteral(" · ")) + comment;
            } else if (oracleFamily(m_profile.type)) {
                QStringList parts;
                if (!role) {
                    parts << p.value(QStringLiteral("defaultTablespace")).toString();
                    const QString profile = p.value(QStringLiteral("profile")).toString();
                    if (!profile.isEmpty() && profile != u"DEFAULT")
                        parts << tr("profile %1").arg(profile);
                }
                const QString auth = p.value(QStringLiteral("authentication")).toString();
                if (!auth.isEmpty() && auth != u"PASSWORD" && auth != u"NONE" && auth != u"NO")
                    parts << auth;
                parts.removeAll(QString());
                detail = parts.join(QStringLiteral(" · "));
            } else {
                detail = p.value(QStringLiteral("authentication")).toString();
            }
            const QStringList cells{name,
                                    role ? tr("Role") : tr("User"),
                                    text(p.value(QStringLiteral("status"))),
                                    detail,
                                    text(p.value(QStringLiteral("created"))),
                                    text(p.value(QStringLiteral("expires"))),
                                    text(p.value(QStringLiteral("lastLogin")))};
            m_principals->insertRow(row);
            for (int c = 0; c < cells.size(); ++c) {
                auto *item = new QTableWidgetItem(cells[c]);
                if (c == NameColumn) {
                    item->setData(kIndexRole, i);
                    if (name == m_current) {
                        QFont font = item->font();
                        font.setBold(true);
                        item->setFont(font);
                        item->setToolTip(tr("The account this tab is connected with"));
                    }
                }
                if (c == StatusColumn && p.value(QStringLiteral("locked")).toBool())
                    item->setForeground(Theme::warningTextColor());
                if (p.value(QStringLiteral("system")).toBool())
                    item->setForeground(QColor(Qt::gray));
                m_principals->setItem(row, c, item);
                if (!cells[c].isEmpty())
                    used[c] = true;
            }
            ++row;
        }
        for (int c = 0; c < m_principals->columnCount(); ++c)
            m_principals->setColumnHidden(c, !used[c]);
        m_principals->setSortingEnabled(true);
        m_principals->resizeColumnsToContents();
        for (int c = 0; c < m_principals->columnCount(); ++c)
            m_principals->setColumnWidth(c, qMin(m_principals->columnWidth(c) + 12, 260));

        // 고른 것을 그대로, 처음에는 접속한 사용자를
        int select = -1;
        const QString want = keep.isEmpty() ? m_current : keep;
        for (int r = 0; r < m_principals->rowCount(); ++r) {
            if (m_principals->item(r, NameColumn)->text().compare(want, Qt::CaseInsensitive) == 0) {
                select = r;
                break;
            }
        }
        if (select < 0 && m_principals->rowCount() > 0 && keep.isEmpty())
            select = 0;
        if (select >= 0)
            m_principals->setCurrentCell(select, NameColumn); // 지금 행도 함께 옮긴다 (전에 고른 자리가 남지 않게)
        else
            m_principals->clearSelection();
    } // 신호를 막은 채로 채우고 골랐으니, 고른 것의 권한은 여기서 읽는다
    updateButtons();
    const QString now = selectedName();
    if (reloadDetails || now.isEmpty() || now != m_details.value(QStringLiteral("name")).toString())
        loadDetails();
}

QCborMap UsersTab::selectedPrincipal() const
{
    const QList<QTableWidgetItem *> items = m_principals->selectedItems();
    for (QTableWidgetItem *item : items) {
        const QTableWidgetItem *name = m_principals->item(item->row(), NameColumn);
        if (!name)
            continue;
        const int index = name->data(kIndexRole).toInt();
        if (index >= 0 && index < m_list.size())
            return m_list[index].toMap();
    }
    return {};
}

QString UsersTab::selectedName() const
{
    return selectedPrincipal().value(QStringLiteral("name")).toString();
}

bool UsersTab::selectPrincipal(const QString &name)
{
    for (int pass = 0; pass < 2; ++pass) {
        for (int r = 0; r < m_principals->rowCount(); ++r) {
            if (m_principals->item(r, NameColumn)->text().compare(name, Qt::CaseInsensitive) == 0) {
                m_principals->setCurrentCell(r, NameColumn);
                m_principals->scrollToItem(m_principals->item(r, NameColumn));
                return true;
            }
        }
        // 숨긴 것(시스템 계정, 거른 것)이면 다 보이게 하고 한 번 더
        if (pass == 0) {
            m_filter->clear();
            if (!m_showSystem->isChecked())
                m_showSystem->setChecked(true);
        }
    }
    return false;
}

QString UsersTab::grantee() const
{
    const QString fromDetails = m_details.value(QStringLiteral("grantee")).toString();
    return fromDetails.isEmpty() ? selectedPrincipal().value(QStringLiteral("grantee")).toString() : fromDetails;
}

void UsersTab::loadDetails()
{
    const QCborMap p = selectedPrincipal();
    const int serial = ++m_detailSerial;
    if (p.isEmpty()) {
        m_details = {};
        m_title->clear();
        m_summary->clear();
        m_notes->clear();
        for (QTableWidget *t : {m_system, m_roles, m_objects, m_members})
            t->setRowCount(0);
        m_script->clear();
        m_busy->stop();
        updateButtons();
        return;
    }
    const QString name = p.value(QStringLiteral("name")).toString();
    const bool role = p.value(QStringLiteral("kind")).toString() == u"role";
    m_title->setText(QStringLiteral("<b>%1</b>  <span style='color:gray'>%2</span>")
                         .arg(name.toHtmlEscaped(), role ? tr("Role") : tr("User")));
    QCborMap params;
    if (mysqlFamily(m_profile.type)) {
        params.insert(QStringLiteral("name"), p.value(QStringLiteral("user")).toString());
        params.insert(QStringLiteral("host"), p.value(QStringLiteral("host")).toString());
    } else {
        params.insert(QStringLiteral("name"), name);
    }
    params.insert(QStringLiteral("kind"), role ? QStringLiteral("role") : QStringLiteral("user"));
    m_busy->start(tr("Reading privileges"), name);
    QPointer<UsersTab> self(this);
    connectThen([self, params, serial, name] {
        if (!self || serial != self->m_detailSerial)
            return;
        self->m_session->call(QStringLiteral("userDetails"), params, [self, serial, name](const QCborMap &result, const EngineError &error) {
            if (!self || serial != self->m_detailSerial)
                return;
            self->m_busy->stop();
            if (error.isError()) {
                self->m_details = {};
                self->m_summary->setText(tr("Could not read the privileges of %1: %2").arg(name, error.message.section(u'\n', 0, 0)));
                self->m_summary->setToolTip(error.message);
                self->updateButtons();
                return;
            }
            self->showDetails(result);
            emit self->detailsLoaded(name);
        });
    });
}

void UsersTab::showDetails(const QCborMap &result)
{
    m_details = result;
    const QCborMap p = selectedPrincipal();
    const bool role = result.value(QStringLiteral("kind")).toString() == u"role";

    auto fill = [](QTableWidget *table, const QCborArray &rows, const std::function<QStringList(const QCborMap &)> &cells) {
        table->setSortingEnabled(false);
        table->clearContents();
        table->setRowCount(int(rows.size()));
        for (int r = 0; r < rows.size(); ++r) {
            const QCborMap row = rows[r].toMap();
            const QStringList values = cells(row);
            for (int c = 0; c < values.size(); ++c) {
                auto *item = new QTableWidgetItem(values[c]);
                item->setData(kRevokeRole, row.value(QStringLiteral("revoke")).toString());
                item->setData(kGrantRole, row.value(QStringLiteral("grant")).toString());
                item->setToolTip(row.value(QStringLiteral("grant")).toString());
                table->setItem(r, c, item);
            }
        }
        table->setSortingEnabled(true);
        table->resizeColumnsToContents();
        for (int c = 0; c + 1 < table->columnCount(); ++c)
            table->setColumnWidth(c, qMin(table->columnWidth(c) + 16, 320));
    };
    const QCborArray system = result.value(QStringLiteral("systemPrivileges")).toArray();
    const QCborArray roles = result.value(QStringLiteral("roles")).toArray();
    const QCborArray objects = result.value(QStringLiteral("objectPrivileges")).toArray();
    const QCborArray members = result.value(QStringLiteral("members")).toArray();
    fill(m_system, system, [](const QCborMap &r) {
        return QStringList{r.value(QStringLiteral("privilege")).toString(), yes(r.value(QStringLiteral("admin")).toBool())};
    });
    fill(m_roles, roles, [](const QCborMap &r) {
        const QCborValue def = r.value(QStringLiteral("default"));
        return QStringList{r.value(QStringLiteral("role")).toString(), yes(r.value(QStringLiteral("admin")).toBool()),
                           def.isBool() ? yes(def.toBool()) : QString()};
    });
    fill(m_objects, objects, [](const QCborMap &r) {
        return QStringList{r.value(QStringLiteral("objectType")).toString(), r.value(QStringLiteral("schema")).toString(),
                           r.value(QStringLiteral("object")).toString(), r.value(QStringLiteral("column")).toString(),
                           r.value(QStringLiteral("privilege")).toString(), yes(r.value(QStringLiteral("grantable")).toBool()),
                           r.value(QStringLiteral("grantor")).toString()};
    });
    fill(m_members, members, [](const QCborMap &r) {
        return QStringList{r.value(QStringLiteral("grantee")).toString(), yes(r.value(QStringLiteral("admin")).toBool())};
    });
    m_roles->setColumnHidden(2, oracleFamily(m_profile.type) || mysqlFamily(m_profile.type) ? role : true);
    m_system->setColumnHidden(1, m_profile.type == DbType::PostgreSQL); // 롤 속성에는 ADMIN OPTION이 없다
    // 객체 권한: 컬럼·준 사람이 하나도 없으면 숨긴다 (MySQL은 준 사람을 기록하지 않는다)
    for (int c : {3, 6}) {
        bool any = false;
        for (int r = 0; r < m_objects->rowCount() && !any; ++r)
            any = m_objects->item(r, c) && !m_objects->item(r, c)->text().isEmpty();
        m_objects->setColumnHidden(c, !any);
    }
    m_script->setPlainText(result.value(QStringLiteral("script")).toString());

    const QString systemLabel = m_profile.type == DbType::PostgreSQL ? tr("Attributes")
                                : mysqlFamily(m_profile.type)         ? tr("Global Privileges")
                                                                      : tr("System Privileges");
    m_pages->setTabText(int(Page::System), QStringLiteral("%1 (%2)").arg(systemLabel).arg(system.size()));
    m_pages->setTabText(int(Page::Roles), QStringLiteral("%1 (%2)").arg(tr("Granted Roles")).arg(roles.size()));
    m_pages->setTabText(int(Page::Objects), QStringLiteral("%1 (%2)").arg(tr("Object Privileges")).arg(objects.size()));
    m_pages->setTabText(int(Page::Members), role ? QStringLiteral("%1 (%2)").arg(tr("Members")).arg(members.size()) : tr("Members"));
    m_pages->setTabEnabled(int(Page::Members), role);
    if (!role && m_pages->currentIndex() == int(Page::Members))
        m_pages->setCurrentIndex(int(Page::System));

    // 요약: 상태, 만든 날, 기본 테이블스페이스·할당량, 가진 객체
    QStringList summary;
    const QString status = text(p.value(QStringLiteral("status")));
    if (!status.isEmpty())
        summary << status;
    const QString created = text(p.value(QStringLiteral("created")));
    if (!created.isEmpty())
        summary << tr("created %1").arg(created);
    const QString expires = text(p.value(QStringLiteral("expires")));
    if (!expires.isEmpty())
        summary << tr("expires %1").arg(expires);
    const QString changed = text(p.value(QStringLiteral("passwordChanged")));
    if (!changed.isEmpty())
        summary << tr("password changed %1").arg(changed);
    const QString tablespace = p.value(QStringLiteral("defaultTablespace")).toString();
    if (!tablespace.isEmpty())
        summary << tr("default tablespace %1").arg(tablespace);
    for (const QCborValue &value : result.value(QStringLiteral("quotas")).toArray()) {
        const QCborMap q = value.toMap();
        summary << tr("quota %1 on %2").arg(bytes(q.value(QStringLiteral("maxBytes"))), q.value(QStringLiteral("tablespace")).toString());
    }
    const qint64 limit = p.value(QStringLiteral("connectionLimit")).toInteger(-1);
    if (limit > 0)
        summary << tr("at most %n connection(s)", nullptr, int(limit));
    for (const QCborValue &value : result.value(QStringLiteral("owns")).toArray()) {
        const QCborMap o = value.toMap();
        const int n = int(o.value(QStringLiteral("count")).toInteger());
        const QString kind = o.value(QStringLiteral("objectType")).toString();
        summary << (kind == u"DATABASE" ? tr("owns %n database(s)", nullptr, n)
                    : kind == u"SCHEMA" ? tr("owns %n schema(s)", nullptr, n)
                                        : tr("owns %n table(s), view(s) or sequence(s)", nullptr, n));
    }
    m_summary->setText(summary.join(QStringLiteral(" · ")));
    m_summary->setToolTip({});
    m_notes->setText(strings(result.value(QStringLiteral("notes"))).join(u' '));
    updateButtons();
}

void UsersTab::updateButtons()
{
    const bool have = !m_details.isEmpty() && !selectedName().isEmpty();
    const QCborMap p = selectedPrincipal();
    const bool publicRole = p.value(QStringLiteral("grantee")).toString() == u"PUBLIC";
    QTableWidget *t = table(Page(m_pages->currentIndex()));
    m_revoke->setEnabled(have && t && t->selectionModel() && t->selectionModel()->hasSelection());
    m_grant->setEnabled(!p.isEmpty() && (!publicRole || !mysqlFamily(m_profile.type)));
    m_openScript->setEnabled(have && !m_script->toPlainText().isEmpty());
}

QStringList UsersTab::revokeStatements() const
{
    QTableWidget *t = table(Page(m_pages->currentIndex()));
    if (!t)
        return {};
    QList<int> rows;
    for (const QModelIndex &index : t->selectionModel()->selectedRows())
        rows << index.row();
    std::sort(rows.begin(), rows.end());
    QStringList list;
    for (int r : rows) {
        const QString revoke = t->item(r, 0) ? t->item(r, 0)->data(kRevokeRole).toString() : QString();
        if (!revoke.isEmpty() && !list.contains(revoke))
            list << revoke;
    }
    return list;
}

void UsersTab::revokeSelected()
{
    const QStringList list = revokeStatements();
    if (list.isEmpty())
        return;
    emit openSqlRequested(joinStatements(list), tr("Revoke: %1").arg(selectedName()));
}

void UsersTab::openScript()
{
    const QString script = m_script->toPlainText();
    if (script.isEmpty())
        return;
    emit openSqlRequested(script, tr("Script: %1").arg(selectedName()));
}

void UsersTab::grant()
{
    const QCborMap p = selectedPrincipal();
    if (p.isEmpty())
        return;
    const QString self = p.value(QStringLiteral("grantee")).toString();
    QStringList roles;
    for (const QCborValue &value : m_list) {
        const QCborMap r = value.toMap();
        const QString g = r.value(QStringLiteral("grantee")).toString();
        if (r.value(QStringLiteral("kind")).toString() == u"role" && g != self && g != u"PUBLIC")
            roles << g;
    }
    GrantDialog dialog(m_profile.type, p.value(QStringLiteral("name")).toString(), grantee(), roles, this);
    bool accepted;
    if (m_grantHook) {
        m_grantHook(&dialog);
        accepted = dialog.result() == QDialog::Accepted;
    } else {
        accepted = dialog.exec() == QDialog::Accepted;
    }
    const QStringList list = dialog.statements();
    if (accepted && !list.isEmpty())
        emit openSqlRequested(joinStatements(list), tr("Grant: %1").arg(p.value(QStringLiteral("name")).toString()));
}

QString UsersTab::newUserScript() const
{
    const QString user = QStringLiteral("new_user");
    const QString password = QStringLiteral("change_me");
    QString database = m_profile.database;
    if (oracleFamily(m_profile.type)) {
        return tr("-- Change the name, password and tablespace, then run it (F5)") + u'\n'
               + QStringLiteral("CREATE USER %1 IDENTIFIED BY \"%2\"\n  DEFAULT TABLESPACE USERS\n  QUOTA UNLIMITED ON USERS;\n"
                                "GRANT CREATE SESSION TO %1;\n"
                                "GRANT CREATE TABLE, CREATE VIEW, CREATE SEQUENCE, CREATE PROCEDURE, CREATE SYNONYM TO %1;\n")
                     .arg(user, password);
    }
    if (m_profile.type == DbType::PostgreSQL) {
        if (database.isEmpty())
            database = QStringLiteral("postgres");
        return tr("-- Change the name and password, then run it (F5)") + u'\n'
               + QStringLiteral("CREATE ROLE %1 WITH LOGIN PASSWORD '%2';\n"
                                "GRANT CONNECT ON DATABASE %3 TO %1;\n"
                                "GRANT USAGE ON SCHEMA public TO %1;\n"
                                "GRANT SELECT, INSERT, UPDATE, DELETE ON ALL TABLES IN SCHEMA public TO %1;\n"
                                "ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT SELECT, INSERT, UPDATE, DELETE ON TABLES TO %1;\n")
                     .arg(user, password, SqlIdentifiers::quote(database, SqlDialect::PostgreSql));
    }
    if (database.isEmpty())
        database = QStringLiteral("your_database");
    return tr("-- Change the name, host and password, then run it (F5)") + u'\n'
           + QStringLiteral("CREATE USER '%1'@'%' IDENTIFIED BY '%2';\n"
                            "GRANT SELECT, INSERT, UPDATE, DELETE ON `%3`.* TO '%1'@'%';\n")
                 .arg(user, password, QString(database).replace(u'`', QStringLiteral("``")));
}

QString UsersTab::lockScript(bool lock) const
{
    const QCborMap p = selectedPrincipal();
    const QString g = grantee();
    if (p.isEmpty() || g.isEmpty())
        return {};
    if (m_profile.type == DbType::PostgreSQL)
        return QStringLiteral("ALTER ROLE %1 %2;").arg(g, lock ? QStringLiteral("NOLOGIN") : QStringLiteral("LOGIN"));
    return QStringLiteral("ALTER USER %1 ACCOUNT %2;").arg(g, lock ? QStringLiteral("LOCK") : QStringLiteral("UNLOCK"));
}

QString UsersTab::dropScript() const
{
    const QCborMap p = selectedPrincipal();
    const QString g = grantee();
    if (p.isEmpty() || g.isEmpty())
        return {};
    const bool role = p.value(QStringLiteral("kind")).toString() == u"role";
    if (oracleFamily(m_profile.type)) {
        if (role)
            return QStringLiteral("DROP ROLE %1;").arg(g);
        return tr("-- CASCADE also drops every object the user owns") + u'\n' + QStringLiteral("DROP USER %1 CASCADE;").arg(g);
    }
    if (m_profile.type == DbType::PostgreSQL) {
        const QString to = m_current.isEmpty() ? QStringLiteral("postgres") : SqlIdentifiers::quote(m_current, SqlDialect::PostgreSql);
        return tr("-- REASSIGN OWNED and DROP OWNED work in the current database only: run them in every database where the role owns objects")
               + u'\n' + QStringLiteral("REASSIGN OWNED BY %1 TO %2;\nDROP OWNED BY %1;\nDROP ROLE %1;").arg(g, to);
    }
    return QStringLiteral("DROP %1 %2;").arg(role ? QStringLiteral("ROLE") : QStringLiteral("USER"), g);
}

void UsersTab::showMenu(const QPoint &pos)
{
    QTableWidgetItem *item = m_principals->itemAt(pos);
    if (!item)
        return;
    m_principals->selectRow(item->row());
    const QCborMap p = selectedPrincipal();
    if (p.isEmpty())
        return;
    const QString name = p.value(QStringLiteral("name")).toString();
    const bool role = p.value(QStringLiteral("kind")).toString() == u"role";
    const bool publicRole = p.value(QStringLiteral("grantee")).toString() == u"PUBLIC";
    QMenu menu(this);
    menu.addAction(tr("Grant..."), this, &UsersTab::grant)->setEnabled(m_grant->isEnabled());
    menu.addAction(tr("Open Script"), this, &UsersTab::openScript)->setEnabled(m_openScript->isEnabled());
    menu.addSeparator();
    if (!role) {
        const bool locked = p.value(QStringLiteral("locked")).toBool()
                            || (m_profile.type == DbType::PostgreSQL
                                && !strings(p.value(QStringLiteral("attributes"))).contains(QStringLiteral("LOGIN")));
        menu.addAction(locked ? tr("Unlock Account...") : tr("Lock Account..."), this, [this, locked, name] {
            emit openSqlRequested(lockScript(!locked), (locked ? tr("Unlock: %1") : tr("Lock: %1")).arg(name));
        });
    }
    if (!publicRole) {
        menu.addAction(role ? tr("Drop Role...") : tr("Drop User..."), this,
                       [this, name] { emit openSqlRequested(dropScript(), tr("Drop: %1").arg(name)); });
    }
    menu.addSeparator();
    menu.addAction(tr("Copy Name"), this, [name] { QGuiApplication::clipboard()->setText(name); });
    menu.exec(m_principals->viewport()->mapToGlobal(pos));
}

// ---------------------------------------------------------------------------
// GrantDialog

QStringList GrantDialog::objectPrivileges(DbType type)
{
    if (type == DbType::PostgreSQL)
        return {QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
                QStringLiteral("TRUNCATE"), QStringLiteral("REFERENCES"), QStringLiteral("TRIGGER"), QStringLiteral("USAGE"),
                QStringLiteral("CREATE")};
    if (mysqlFamily(type))
        return {QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
                QStringLiteral("CREATE"), QStringLiteral("DROP"), QStringLiteral("ALTER"), QStringLiteral("INDEX"),
                QStringLiteral("REFERENCES"), QStringLiteral("TRIGGER"), QStringLiteral("CREATE VIEW"), QStringLiteral("SHOW VIEW"),
                QStringLiteral("EXECUTE")};
    return {QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
            QStringLiteral("EXECUTE"), QStringLiteral("REFERENCES"), QStringLiteral("ALTER"), QStringLiteral("INDEX"),
            QStringLiteral("READ")};
}

QStringList GrantDialog::systemPrivileges(DbType type)
{
    if (type == DbType::PostgreSQL)
        return {QStringLiteral("LOGIN"), QStringLiteral("CREATEDB"), QStringLiteral("CREATEROLE"), QStringLiteral("REPLICATION"),
                QStringLiteral("BYPASSRLS"), QStringLiteral("SUPERUSER")};
    if (mysqlFamily(type))
        return {QStringLiteral("SELECT"), QStringLiteral("PROCESS"), QStringLiteral("RELOAD"), QStringLiteral("SHOW DATABASES"),
                QStringLiteral("REPLICATION CLIENT"), QStringLiteral("REPLICATION SLAVE"), QStringLiteral("CREATE USER"),
                QStringLiteral("EVENT"), QStringLiteral("FILE")};
    return {QStringLiteral("CREATE SESSION"), QStringLiteral("CREATE TABLE"), QStringLiteral("CREATE VIEW"),
            QStringLiteral("CREATE SEQUENCE"), QStringLiteral("CREATE PROCEDURE"), QStringLiteral("CREATE TRIGGER"),
            QStringLiteral("CREATE SYNONYM"), QStringLiteral("CREATE MATERIALIZED VIEW"), QStringLiteral("CREATE TYPE"),
            QStringLiteral("UNLIMITED TABLESPACE"), QStringLiteral("SELECT ANY TABLE"), QStringLiteral("SELECT ANY DICTIONARY")};
}

QStringList GrantDialog::build(DbType type, const QString &grantee, const Request &request)
{
    const bool pg = type == DbType::PostgreSQL;
    const bool mysql = mysqlFamily(type);
    QStringList out;
    auto add = [&out](const QString &statement) {
        if (!out.contains(statement))
            out << statement;
    };
    const QString withGrant = request.grantOption ? QStringLiteral(" WITH GRANT OPTION") : QString();
    const QString withAdmin = request.adminOption ? QStringLiteral(" WITH ADMIN OPTION") : QString();
    if (!request.privileges.isEmpty()) {
        static const QStringList schemaLevel{QStringLiteral("USAGE"), QStringLiteral("CREATE")};
        for (QString object : request.objects) {
            object = object.trimmed();
            while (object.endsWith(u';') || object.endsWith(u','))
                object.chop(1);
            object = object.trimmed();
            if (object.isEmpty())
                continue;
            const int dot = object.lastIndexOf(u'.');
            const QString schema = dot > 0 ? object.left(dot) : QString();
            const QString name = dot >= 0 ? object.mid(dot + 1) : object;
            if (pg) {
                QStringList onSchema;
                QStringList onTables;
                for (const QString &p : request.privileges)
                    (schemaLevel.contains(p) ? onSchema : onTables) << p;
                const QString schemaName = dot < 0 ? object : schema;
                if (!onSchema.isEmpty() && !schemaName.isEmpty())
                    add(QStringLiteral("GRANT %1 ON SCHEMA %2 TO %3%4").arg(onSchema.join(QStringLiteral(", ")), schemaName, grantee, withGrant));
                if (onTables.isEmpty())
                    continue;
                if (name == u"*")
                    add(QStringLiteral("GRANT %1 ON ALL TABLES IN SCHEMA %2 TO %3%4")
                            .arg(onTables.join(QStringLiteral(", ")), schema, grantee, withGrant));
                else if (dot >= 0 || onSchema.isEmpty())
                    add(QStringLiteral("GRANT %1 ON TABLE %2 TO %3%4").arg(onTables.join(QStringLiteral(", ")), object, grantee, withGrant));
                continue;
            }
            if (!mysql && name == u"*")
                continue; // Oracle·Tibero에는 스키마 전체에 주는 객체 권한이 없다
            add(QStringLiteral("GRANT %1 ON %2 TO %3%4").arg(request.privileges.join(QStringLiteral(", ")), object, grantee, withGrant));
        }
    }
    for (const QString &role : request.roles)
        add(QStringLiteral("GRANT %1 TO %2%3").arg(role, grantee, withAdmin));
    if (!request.system.isEmpty()) {
        if (pg)
            add(QStringLiteral("ALTER ROLE %1 WITH %2").arg(grantee, request.system.join(u' ')));
        else if (mysql)
            add(QStringLiteral("GRANT %1 ON *.* TO %2%3")
                    .arg(request.system.join(QStringLiteral(", ")), grantee,
                         request.adminOption ? QStringLiteral(" WITH GRANT OPTION") : QString()));
        else
            for (const QString &p : request.system)
                add(QStringLiteral("GRANT %1 TO %2%3").arg(p, grantee, withAdmin));
    }
    return out;
}

namespace {
QListWidget *checkList(const QStringList &items, bool wrap, QWidget *parent)
{
    auto *list = new QListWidget(parent);
    if (wrap) {
        list->setFlow(QListView::LeftToRight);
        list->setWrapping(true);
        list->setResizeMode(QListView::Adjust);
        list->setSpacing(2);
    }
    for (const QString &text : items) {
        auto *item = new QListWidgetItem(text, list);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    return list;
}

QStringList checked(const QListWidget *list)
{
    QStringList out;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked)
            out << list->item(i)->text();
    return out;
}
} // namespace

GrantDialog::GrantDialog(DbType type, const QString &granteeDisplay, const QString &grantee, const QStringList &roles, QWidget *parent)
    : QDialog(parent)
    , m_type(type)
    , m_grantee(grantee)
{
    setObjectName(QStringLiteral("grantDialog"));
    setWindowTitle(tr("Grant to %1").arg(granteeDisplay));
    const bool pg = type == DbType::PostgreSQL;
    const bool mysql = mysqlFamily(type);

    auto *intro = new QLabel(tr("Choose what to grant to <b>%1</b>. The statements open in a new query tab, where you check and run them.")
                                 .arg(granteeDisplay.toHtmlEscaped()),
                             this);
    intro->setWordWrap(true);

    auto *objectsBox = new QGroupBox(tr("Object privileges"), this);
    m_objects = new QPlainTextEdit(objectsBox);
    m_objects->setObjectName(QStringLiteral("grantObjects"));
    m_objects->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_objects->setPlaceholderText(pg      ? QStringLiteral("public.emp\npublic.*\npublic")
                                  : mysql ? QStringLiteral("shop.orders\nshop.*")
                                          : QStringLiteral("HR.EMP\nHR.DEPT"));
    m_objects->setFixedHeight(m_objects->fontMetrics().height() * 5 + 12);
    auto *objectsHint = new QLabel(pg      ? tr("One per line. schema.* is every table of the schema; a schema name alone takes USAGE and CREATE.")
                                   : mysql ? tr("One per line. db.* is the whole database.")
                                           : tr("One per line, as schema.name. Oracle has no grant on a whole schema: name each object."),
                                   objectsBox);
    objectsHint->setWordWrap(true);
    objectsHint->setStyleSheet(QStringLiteral("color: gray;"));
    m_privileges = checkList(objectPrivileges(type), true, objectsBox);
    m_privileges->setObjectName(QStringLiteral("grantPrivileges"));
    m_privileges->setFixedHeight(m_privileges->fontMetrics().height() * 4 + 16);
    m_grantOption = new QCheckBox(tr("WITH GRANT OPTION (can grant it to others)"), objectsBox);
    auto *objectsLayout = new QVBoxLayout(objectsBox);
    objectsLayout->addWidget(m_objects);
    objectsLayout->addWidget(objectsHint);
    objectsLayout->addWidget(m_privileges);
    objectsLayout->addWidget(m_grantOption);

    auto *rolesBox = new QGroupBox(tr("Roles"), this);
    m_roles = checkList(roles, false, rolesBox);
    m_roles->setObjectName(QStringLiteral("grantRoles"));
    m_adminOption = new QCheckBox(pg || mysql ? tr("WITH ADMIN OPTION") : tr("WITH ADMIN OPTION (roles and system privileges)"), rolesBox);
    auto *rolesLayout = new QVBoxLayout(rolesBox);
    rolesLayout->addWidget(m_roles, 1);
    rolesLayout->addWidget(m_adminOption);

    auto *systemBox = new QGroupBox(pg ? tr("Role attributes") : mysql ? tr("Global privileges (ON *.*)") : tr("System privileges"), this);
    m_system = checkList(systemPrivileges(type), false, systemBox);
    m_system->setObjectName(QStringLiteral("grantSystem"));
    auto *systemLayout = new QVBoxLayout(systemBox);
    systemLayout->addWidget(m_system, 1);

    m_preview = new QPlainTextEdit(this);
    m_preview->setObjectName(QStringLiteral("grantPreview"));
    m_preview->setReadOnly(true);
    m_preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_preview->setFixedHeight(m_preview->fontMetrics().height() * 6 + 12);
    auto *highlighter = new SqlHighlighter(m_preview->document());
    highlighter->setDialect(sqlDialectFor(type));
    highlighter->setDarkTheme(Theme::current() == Theme::Kind::Dark);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_ok = buttons->addButton(tr("Open as SQL"), QDialogButtonBox::AcceptRole);
    m_ok->setObjectName(QStringLiteral("grantOpen"));
    m_ok->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *grid = new QGridLayout;
    grid->addWidget(objectsBox, 0, 0);
    grid->addWidget(rolesBox, 0, 1);
    grid->addWidget(systemBox, 0, 2);
    grid->setColumnStretch(0, 3);
    grid->setColumnStretch(1, 2);
    grid->setColumnStretch(2, 2);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(grid, 1);
    layout->addWidget(new QLabel(tr("Statements:"), this));
    layout->addWidget(m_preview);
    layout->addWidget(buttons);
    resize(980, 600);

    connect(m_objects, &QPlainTextEdit::textChanged, this, &GrantDialog::updatePreview);
    for (QListWidget *list : {m_privileges, m_roles, m_system})
        connect(list, &QListWidget::itemChanged, this, &GrantDialog::updatePreview);
    connect(m_grantOption, &QCheckBox::toggled, this, &GrantDialog::updatePreview);
    connect(m_adminOption, &QCheckBox::toggled, this, &GrantDialog::updatePreview);
    updatePreview();
}

void GrantDialog::check(QListWidget *list, const QString &text, bool on)
{
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->text().compare(text, Qt::CaseInsensitive) == 0)
            list->item(i)->setCheckState(on ? Qt::Checked : Qt::Unchecked);
}

QStringList GrantDialog::statements() const
{
    Request request;
    request.objects = m_objects->toPlainText().split(u'\n');
    request.privileges = checked(m_privileges);
    request.grantOption = m_grantOption->isChecked();
    request.roles = checked(m_roles);
    request.adminOption = m_adminOption->isChecked();
    request.system = checked(m_system);
    return build(m_type, m_grantee, request);
}

void GrantDialog::updatePreview()
{
    const QStringList list = statements();
    m_preview->setPlainText(joinStatements(list));
    m_ok->setEnabled(!list.isEmpty());
}
