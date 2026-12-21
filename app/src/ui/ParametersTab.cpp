#include "ParametersTab.h"
#include "QuerySession.h"
#include "Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

enum Column { NameColumn, ValueColumn, OtherColumn, DefaultColumn, ChangeColumn, SourceColumn, DescriptionColumn, ColumnCount };

bool oracleFamily(DbType type)
{
    return type == DbType::Oracle || type == DbType::Tibero;
}

bool mysqlFamily(DbType type)
{
    return type == DbType::MySQL || type == DbType::MariaDB;
}

// 비교할 수 있는 연결: 같은 계열 (Oracle·Tibero, MySQL·MariaDB, PostgreSQL)
bool sameFamily(DbType a, DbType b)
{
    if (oracleFamily(a))
        return oracleFamily(b);
    if (mysqlFamily(a))
        return mysqlFamily(b);
    return a == b;
}

QString str(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toString();
}

QString quoted(QString value)
{
    return u'\'' + value.replace(u'\'', QLatin1String("''")) + u'\'';
}

bool numeric(const QString &value)
{
    bool ok = false;
    value.toDouble(&ok);
    return ok;
}

QString oracleValue(const QCborMap &p, const QString &value)
{
    const QString kind = str(p, "kind");
    if (kind == u"boolean" || kind == u"integer" || (kind.isEmpty() && numeric(value)))
        return value;
    if (kind == u"list") {
        QStringList items;
        for (const QString &item : value.split(QLatin1String(", ")))
            items << quoted(item.trimmed());
        return items.join(QLatin1String(", "));
    }
    return quoted(value);
}

QString oracleName(const QString &name)
{
    return name.startsWith(u'_') ? u'"' + name + u'"' : name;
}

} // namespace

QList<ParametersTab::Row> ParametersTab::compare(const QCborArray &here, const QCborArray &there)
{
    QMap<QString, Row> rows;
    for (const QCborValue &value : here) {
        const QCborMap p = value.toMap();
        Row &row = rows[str(p, "name").toLower()];
        row.name = str(p, "name");
        row.here = p;
    }
    for (const QCborValue &value : there) {
        const QCborMap p = value.toMap();
        Row &row = rows[str(p, "name").toLower()];
        if (row.name.isEmpty())
            row.name = str(p, "name");
        row.there = p;
    }
    QList<Row> list;
    list.reserve(rows.size());
    for (Row &row : rows) {
        if (row.here.isEmpty())
            row.state = State::OnlyThere;
        else if (row.there.isEmpty())
            row.state = State::OnlyHere;
        else
            row.state = sameValue(row.here, row.there) ? State::Same : State::Different;
        list.append(row);
    }
    return list;
}

bool ParametersTab::sameValue(const QCborMap &a, const QCborMap &b)
{
    const QString x = str(a, "value").trimmed();
    const QString y = str(b, "value").trimmed();
    const QString kind = str(a, "kind");
    if (kind == u"boolean" || kind == u"enum" || str(b, "kind") == u"boolean")
        return x.compare(y, Qt::CaseInsensitive) == 0;
    return x == y;
}

QString ParametersTab::changeLabel(const QString &changeable)
{
    if (changeable == u"session")
        return tr("Session");
    if (changeable == u"immediate")
        return tr("Immediately");
    if (changeable == u"deferred")
        return tr("New sessions");
    if (changeable == u"reload")
        return tr("Reload");
    if (changeable == u"restart")
        return tr("Restart");
    if (changeable == u"readonly")
        return tr("Read-only");
    return QString();
}

QString ParametersTab::changeScript(DbType type, const QList<Change> &changes)
{
    QStringList lines;
    bool reload = false;
    bool restart = false;
    for (const Change &change : changes) {
        const QCborMap &p = change.parameter;
        const QString name = str(p, "name");
        const QString changeable = str(p, "changeable");
        const bool needsRestart = changeable == u"restart";
        if (changeable == u"readonly") {
            lines << tr("-- %1 cannot be changed (read-only).").arg(name);
            continue;
        }
        restart = restart || needsRestart;
        if (oracleFamily(type)) {
            if (change.reset)
                lines << QStringLiteral("ALTER SYSTEM RESET %1 SCOPE = SPFILE;").arg(oracleName(name)) + tr(" -- back to the default after a restart");
            else if (needsRestart)
                lines << QStringLiteral("ALTER SYSTEM SET %1 = %2 SCOPE = SPFILE;").arg(oracleName(name), oracleValue(p, change.value))
                             + tr(" -- takes effect after a restart");
            else
                lines << QStringLiteral("ALTER SYSTEM SET %1 = %2%3 SCOPE = BOTH;")
                             .arg(oracleName(name), oracleValue(p, change.value),
                                  changeable == u"deferred" ? QStringLiteral(" DEFERRED") : QString());
        } else if (type == DbType::PostgreSQL) {
            const QString value = str(p, "kind") == u"list" ? change.value : quoted(change.value);
            lines << (change.reset ? QStringLiteral("ALTER SYSTEM RESET %1;").arg(name)
                                   : QStringLiteral("ALTER SYSTEM SET %1 = %2;").arg(name, value))
                         + (needsRestart ? tr(" -- takes effect after a restart") : QString());
            reload = reload || !needsRestart;
        } else {
            const QString kind = str(p, "kind");
            const QString value = kind == u"boolean" || kind == u"integer" || kind == u"real" ? change.value : quoted(change.value);
            if (type == DbType::MySQL) {
                if (change.reset)
                    lines << QStringLiteral("SET PERSIST %1 = DEFAULT;").arg(name);
                else if (needsRestart)
                    lines << QStringLiteral("SET PERSIST_ONLY %1 = %2;").arg(name, value) + tr(" -- takes effect after a restart");
                else
                    lines << QStringLiteral("SET PERSIST %1 = %2;").arg(name, value);
            } else if (needsRestart) {
                lines << tr("-- %1 = %2 (read-only while running: set it in the server option file and restart)").arg(name, change.value);
            } else {
                lines << (change.reset ? QStringLiteral("SET GLOBAL %1 = DEFAULT;").arg(name)
                                       : QStringLiteral("SET GLOBAL %1 = %2;").arg(name, value));
            }
        }
    }
    if (reload)
        lines << QStringLiteral("SELECT pg_reload_conf();");
    QStringList header{tr("-- Review before running: these statements change the server settings.")};
    if (type == DbType::MariaDB)
        header << tr("-- SET GLOBAL lasts until the server restarts: also write the values in the server option file.");
    if (restart)
        header << tr("-- Some values take effect only after the server restarts.");
    return header.join(u'\n') + QStringLiteral("\n\n") + lines.join(u'\n') + u'\n';
}

ParametersTab::ParametersTab(EngineClient *engine, const ConnectionProfile &profile, const QList<ConnectionProfile> &profiles,
                             SpecProvider provider, QWidget *parent)
    : DbToolTab(engine, profile, parent)
    , m_provider(std::move(provider))
{
    setObjectName(QStringLiteral("parametersTab"));
    m_other = new QuerySession(engine, this);
    connect(m_other, &QuerySession::message, this, [this](const QString &line, bool isError) {
        if (isError)
            setStatus(line, true);
    });

    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("parametersFilter"));
    m_filter->setPlaceholderText(tr("Filter by name, value or description"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, &ParametersTab::applyFilter);
    m_changedOnly = new QCheckBox(tr("Changed only"), this);
    m_changedOnly->setObjectName(QStringLiteral("parametersChangedOnly"));
    m_changedOnly->setToolTip(tr("Only the parameters set to something other than the default (when comparing: only the differences)"));
    connect(m_changedOnly, &QCheckBox::toggled, this, &ParametersTab::applyFilter);
    m_compareBox = new QComboBox(this);
    m_compareBox->setObjectName(QStringLiteral("parametersCompare"));
    m_compareBox->setMinimumContentsLength(16);
    m_compareBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_compareBox->setToolTip(tr("Compare the values with another database of the same kind"));
    connect(m_compareBox, &QComboBox::activated, this, [this](int index) {
        if (!compareWith(m_compareBox->itemData(index).toString()))
            m_compareBox->setCurrentIndex(m_compareBox->findData(m_otherProfile.id));
    });
    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read the parameters again (F5)"));
    m_refresh->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_refresh, &QPushButton::clicked, this, &ParametersTab::refresh);
    statusLabel()->setObjectName(QStringLiteral("parametersStatus"));

    auto *header = new QHBoxLayout;
    header->addWidget(m_filter, 2);
    header->addWidget(m_changedOnly);
    header->addSpacing(8);
    header->addWidget(new QLabel(tr("Compare with:"), this));
    header->addWidget(m_compareBox, 1);
    header->addWidget(m_refresh);

    m_table = makeTable({tr("Name"), profile.name, QString(), tr("Default"), tr("Applies"), tr("Source"), tr("Description")},
                        QStringLiteral("parametersTable"), this);
    m_table->horizontalHeaderItem(ChangeColumn)->setToolTip(tr("When a change takes effect: in the session, immediately, "
                                                               "in new sessions, after a reload, or after a restart"));
    m_table->setColumnHidden(OtherColumn, true);
    m_table->horizontalHeader()->setSortIndicator(NameColumn, Qt::AscendingOrder);
    m_table->setColumnWidth(NameColumn, 260);
    m_table->setColumnWidth(ValueColumn, 200);
    m_table->setColumnWidth(OtherColumn, 200);
    m_table->setColumnWidth(DefaultColumn, 140);
    m_table->setColumnWidth(ChangeColumn, 100);
    m_table->setColumnWidth(SourceColumn, 140);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &ParametersTab::updateDetail);

    m_detail = new QPlainTextEdit(this);
    m_detail->setObjectName(QStringLiteral("parametersDetail"));
    m_detail->setReadOnly(true);
    m_detail->setPlaceholderText(tr("Choose a parameter to see its description, allowed values and where its value came from."));

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(m_table);
    splitter->addWidget(m_detail);
    splitter->setStretchFactor(0, 4);
    splitter->setStretchFactor(1, 1);
    splitter->setChildrenCollapsible(false);

    m_script = new QToolButton(this);
    m_script->setObjectName(QStringLiteral("parametersScript"));
    m_script->setText(tr("Change Script"));
    m_script->setToolTip(tr("Open statements that set the selected parameters in a query tab (they are not run)"));
    m_script->setToolButtonStyle(Qt::ToolButtonTextOnly);
    connect(m_script, &QToolButton::clicked, this, [this] { openChangeScript(true); });

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_script);
    buttons->addSpacing(12);
    buttons->addWidget(statusLabel(), 1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    layout->addLayout(buttons);

    setProfiles(profiles);
}

ParametersTab::~ParametersTab()
{
    m_other->disconnect(this);
    delete m_other;
    m_other = nullptr;
}

void ParametersTab::setProfiles(const QList<ConnectionProfile> &profiles)
{
    m_profiles.clear();
    for (const ConnectionProfile &p : profiles) {
        if (p.id != profile().id && sameFamily(p.type, profile().type))
            m_profiles.append(p);
    }
    QSignalBlocker block(m_compareBox);
    m_compareBox->clear();
    m_compareBox->addItem(tr("(No comparison)"), QString());
    for (const ConnectionProfile &p : std::as_const(m_profiles))
        m_compareBox->addItem(p.name, p.id);
    const int index = m_compareBox->findData(m_otherProfile.id);
    m_compareBox->setCurrentIndex(index < 0 ? 0 : index);
}

void ParametersTab::start(const ConnectSpec &spec)
{
    startSession(spec);
    load();
}

void ParametersTab::refresh()
{
    load();
    if (!m_otherProfile.id.isEmpty())
        loadOther();
}

void ParametersTab::load()
{
    if (!isStarted())
        return;
    setStatus(tr("Reading parameters..."));
    QPointer<ParametersTab> self(this);
    call(QStringLiteral("parameters"), {}, [self](const QCborMap &result) {
        if (!self)
            return;
        self->m_here = result.value(QStringLiteral("parameters")).toArray();
        self->m_source = result.value(QStringLiteral("source")).toString();
        QStringList notes;
        for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
            notes << note.toString();
        self->setNotes(notes);
        self->m_loaded = true;
        self->rebuild();
        emit self->loaded();
    });
}

bool ParametersTab::compareWith(const QString &connectionId)
{
    if (connectionId == m_otherProfile.id)
        return true;
    if (connectionId.isEmpty()) {
        m_otherProfile = {};
        m_there = {};
        m_otherLoaded = false;
        ++m_otherSerial;
        m_other->disconnectFromServer();
        m_compareBox->setCurrentIndex(0);
        rebuild();
        return true;
    }
    const auto found = std::find_if(m_profiles.cbegin(), m_profiles.cend(), [&](const ConnectionProfile &p) { return p.id == connectionId; });
    if (found == m_profiles.cend())
        return false;
    ConnectSpec spec;
    if (!m_provider || !m_provider(*found, true, &spec))
        return false;
    m_otherProfile = *found;
    m_there = {};
    m_otherLoaded = false;
    m_other->disconnectFromServer();
    m_compareBox->setCurrentIndex(m_compareBox->findData(connectionId));
    const int serial = ++m_otherSerial;
    setStatus(tr("Connecting to %1...").arg(m_otherProfile.name));
    QPointer<ParametersTab> self(this);
    m_other->connectTo(spec, m_otherProfile.id, [self, serial](bool ok) {
        if (!self || serial != self->m_otherSerial)
            return;
        if (ok)
            self->loadOther();
    });
    rebuild();
    return true;
}

void ParametersTab::loadOther()
{
    if (!m_other->isConnected())
        return;
    const int serial = m_otherSerial;
    setStatus(tr("Reading parameters of %1...").arg(m_otherProfile.name));
    QPointer<ParametersTab> self(this);
    m_other->call(QStringLiteral("parameters"), {}, [self, serial](const QCborMap &result, const EngineError &error) {
        if (!self || serial != self->m_otherSerial)
            return;
        if (error.isError()) {
            self->setStatus(tr("Could not read %1: %2").arg(self->m_otherProfile.name, error.message.section(u'\n', 0, 0)), true);
            return;
        }
        self->m_there = result.value(QStringLiteral("parameters")).toArray();
        self->m_otherLoaded = true;
        self->rebuild();
        emit self->compareLoaded();
    });
}

void ParametersTab::rebuild()
{
    const bool comparing = !m_otherProfile.id.isEmpty();
    m_rows = compare(m_here, comparing ? m_there : QCborArray());
    if (!comparing) {
        for (Row &row : m_rows)
            row.state = State::Same;
    }
    m_table->setColumnHidden(OtherColumn, !comparing);
    m_table->setColumnHidden(DefaultColumn, comparing);
    m_table->setColumnHidden(SourceColumn, comparing);
    m_table->horizontalHeaderItem(OtherColumn)->setText(m_otherProfile.name);
    m_changedOnly->setText(comparing ? tr("Differences only") : tr("Changed only"));
    m_script->setPopupMode(comparing ? QToolButton::MenuButtonPopup : QToolButton::DelayedPopup);
    if (comparing) {
        auto *menu = new QMenu(m_script);
        menu->addAction(tr("Make %1 Like %2").arg(m_otherProfile.name, profile().name), this, [this] { openChangeScript(true); });
        menu->addAction(tr("Make %1 Like %2").arg(profile().name, m_otherProfile.name), this, [this] { openChangeScript(false); });
        if (QMenu *old = m_script->menu())
            old->deleteLater();
        m_script->setMenu(menu);
    } else if (QMenu *old = m_script->menu()) {
        m_script->setMenu(nullptr);
        old->deleteLater();
    }

    const QColor warning = Theme::warningTextColor();
    QFont bold = m_table->font();
    bold.setBold(true);
    QPalette palette = m_table->palette();
    const QColor dim = palette.color(QPalette::Disabled, QPalette::Text);
    fill(m_table, int(m_rows.size()), [&](int r) {
        const Row &row = m_rows.at(r);
        const QCborMap &p = row.here.isEmpty() ? row.there : row.here;
        auto *name = textItem(row.name);
        name->setData(Qt::UserRole, r);
        auto valueItem = [&](const QCborMap &map) {
            if (map.isEmpty()) {
                auto *none = textItem(tr("(none)"), tr("This database has no such parameter"));
                none->setForeground(dim);
                return none;
            }
            const QString value = str(map, "value");
            QString tip = value;
            auto *item = textItem(value);
            if (map.value(QStringLiteral("pendingRestart")).toBool()) {
                const QString pending = map.contains(QStringLiteral("spfileValue")) ? str(map, "spfileValue") : str(map, "persisted");
                tip = tr("%1\nChanged to %2: takes effect after a restart").arg(value, pending);
                item->setForeground(warning);
            }
            item->setToolTip(tip);
            return item;
        };
        auto *here = valueItem(row.here);
        auto *there = valueItem(row.there);
        const bool changed = row.here.value(QStringLiteral("isDefault")).isFalse();
        if (!comparing && changed) {
            name->setFont(bold);
            here->setFont(bold);
        }
        if (row.state != State::Same) {
            for (QTableWidgetItem *item : {name, here, there})
                item->setFont(bold);
            if (row.state == State::Different) {
                here->setForeground(warning);
                there->setForeground(warning);
            }
        }
        m_table->setItem(r, NameColumn, name);
        m_table->setItem(r, ValueColumn, here);
        m_table->setItem(r, OtherColumn, there);
        m_table->setItem(r, DefaultColumn, textItem(str(p, "defaultValue")));
        m_table->setItem(r, ChangeColumn, textItem(changeLabel(str(p, "changeable"))));
        m_table->setItem(r, SourceColumn, textItem(str(p, "source")));
        m_table->setItem(r, DescriptionColumn, textItem(str(p, "description")));
    });
    applyFilter();
}

void ParametersTab::applyFilter()
{
    const QString text = m_filter->text().trimmed();
    const bool only = m_changedOnly->isChecked();
    const bool comparing = !m_otherProfile.id.isEmpty();
    for (int r = 0; r < m_table->rowCount(); ++r) {
        const Row &row = m_rows.at(m_table->item(r, NameColumn)->data(Qt::UserRole).toInt());
        bool show = true;
        if (only)
            show = comparing ? row.state != State::Same : row.here.value(QStringLiteral("isDefault")).isFalse();
        if (show && !text.isEmpty()) {
            show = false;
            for (int c : {NameColumn, ValueColumn, OtherColumn, DescriptionColumn}) {
                if (m_table->item(r, c) && m_table->item(r, c)->text().contains(text, Qt::CaseInsensitive)) {
                    show = true;
                    break;
                }
            }
        }
        m_table->setRowHidden(r, !show);
    }
    updateStatus();
}

int ParametersTab::visibleRows() const
{
    int count = 0;
    for (int r = 0; r < m_table->rowCount(); ++r)
        count += m_table->isRowHidden(r) ? 0 : 1;
    return count;
}

void ParametersTab::updateStatus()
{
    if (!m_loaded)
        return;
    if (!m_otherProfile.id.isEmpty()) {
        if (!m_otherLoaded)
            return;
        int different = 0, here = 0, there = 0;
        for (const Row &row : std::as_const(m_rows)) {
            different += row.state == State::Different;
            here += row.state == State::OnlyHere;
            there += row.state == State::OnlyThere;
        }
        if (different + here + there == 0)
            setStatus(tr("No differences in %n parameter(s).", nullptr, int(m_rows.size())));
        else
            setStatus(tr("%n different", nullptr, different) + u", " + tr("%1 only in %2, %3 only in %4").arg(here).arg(profile().name).arg(there).arg(m_otherProfile.name));
        return;
    }
    int changed = 0;
    for (const Row &row : std::as_const(m_rows))
        changed += row.here.value(QStringLiteral("isDefault")).isFalse();
    QString text = tr("%n parameter(s)", nullptr, int(m_rows.size())) + u", " + tr("%n changed from the default", nullptr, changed);
    if (!m_source.isEmpty())
        text += QStringLiteral(" (%1)").arg(m_source);
    setStatus(text);
}

QList<int> ParametersTab::selectedRows() const
{
    QList<int> rows;
    for (const QModelIndex &index : m_table->selectionModel()->selectedRows(NameColumn)) {
        if (!m_table->isRowHidden(index.row()))
            rows << m_table->item(index.row(), NameColumn)->data(Qt::UserRole).toInt();
    }
    std::sort(rows.begin(), rows.end());
    return rows;
}

void ParametersTab::updateDetail()
{
    const QList<int> rows = selectedRows();
    if (rows.isEmpty()) {
        m_detail->clear();
        return;
    }
    const Row &row = m_rows.at(rows.first());
    QStringList lines{row.name};
    auto describe = [&](const QString &label, const QCborMap &p) {
        if (p.isEmpty())
            return;
        lines << QString();
        if (!label.isEmpty())
            lines << label;
        lines << tr("Value: %1").arg(str(p, "value"));
        if (p.contains(QStringLiteral("defaultValue")) && !p.value(QStringLiteral("defaultValue")).isNull())
            lines << tr("Default: %1").arg(str(p, "defaultValue"));
        if (!str(p, "changeable").isEmpty())
            lines << tr("Change takes effect: %1").arg(changeLabel(str(p, "changeable")));
        if (!str(p, "source").isEmpty())
            lines << tr("Source: %1").arg(str(p, "source"));
        if (!str(p, "unit").isEmpty())
            lines << tr("Unit: %1").arg(str(p, "unit"));
        if (!str(p, "min").isEmpty() || !str(p, "max").isEmpty())
            lines << tr("Range: %1 to %2").arg(str(p, "min"), str(p, "max"));
        if (!str(p, "values").isEmpty())
            lines << tr("Allowed values: %1").arg(str(p, "values"));
        if (!str(p, "category").isEmpty())
            lines << tr("Category: %1").arg(str(p, "category"));
        if (p.value(QStringLiteral("pendingRestart")).toBool())
            lines << tr("Changed, but takes effect only after a restart.");
    };
    if (m_otherProfile.id.isEmpty()) {
        describe(QString(), row.here);
    } else {
        describe(profile().name, row.here);
        describe(m_otherProfile.name, row.there);
    }
    const QString description = str(row.here.isEmpty() ? row.there : row.here, "description");
    if (!description.isEmpty())
        lines << QString() << description;
    m_detail->setPlainText(lines.join(u'\n'));
}

void ParametersTab::setFilter(const QString &text)
{
    m_filter->setText(text);
}

void ParametersTab::setChangedOnly(bool on)
{
    m_changedOnly->setChecked(on);
}

void ParametersTab::selectParameter(const QString &name)
{
    for (int r = 0; r < m_table->rowCount(); ++r) {
        if (m_table->item(r, NameColumn)->text().compare(name, Qt::CaseInsensitive) == 0) {
            m_table->setRowHidden(r, false);
            m_table->selectRow(r);
            m_table->scrollToItem(m_table->item(r, NameColumn));
            return;
        }
    }
}

void ParametersTab::openChangeScript(bool toThere)
{
    const bool comparing = !m_otherProfile.id.isEmpty() && m_otherLoaded;
    QList<int> rows = selectedRows();
    if (comparing && rows.isEmpty()) {
        for (int i = 0; i < m_rows.size(); ++i) {
            if (m_rows.at(i).state != State::Same)
                rows << i;
        }
    }
    if (rows.isEmpty()) {
        setStatus(tr("Choose the parameters to change."), true);
        return;
    }
    QList<Change> changes;
    QStringList skipped;
    for (int i : std::as_const(rows)) {
        const Row &row = m_rows.at(i);
        if (!comparing) {
            changes.append({row.here, str(row.here, "value"), false});
            continue;
        }
        if (row.state == State::Same)
            continue;
        const QCborMap &source = toThere ? row.here : row.there;
        const QCborMap &target = toThere ? row.there : row.here;
        if (source.isEmpty() || target.isEmpty()) {
            skipped << row.name;
            continue;
        }
        // 원본이 기본값이고 바꿀 쪽은 바꿔 둔 값이면 기본값으로 되돌린다
        const bool reset = source.value(QStringLiteral("isDefault")).isTrue() && target.value(QStringLiteral("isDefault")).isFalse();
        changes.append({target, str(source, "value"), reset});
    }
    if (changes.isEmpty()) {
        setStatus(tr("Nothing to change: the selected parameters are the same or missing on one side."), true);
        return;
    }
    const ConnectionProfile &target = comparing && toThere ? m_otherProfile : profile();
    QString sql = changeScript(target.type, changes);
    if (!skipped.isEmpty())
        sql += u'\n' + tr("-- Not on both databases: %1").arg(skipped.join(QLatin1String(", "))) + u'\n';
    emit openSqlRequested(sql, tr("Parameters: %1").arg(target.name), target.id, target.database);
}
