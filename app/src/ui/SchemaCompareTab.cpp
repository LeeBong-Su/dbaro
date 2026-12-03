#include "SchemaCompareTab.h"

#include "BusyIndicator.h"
#include "DdlDiffView.h"
#include "Icons.h"
#include "QuerySession.h"
#include "Theme.h"
#include "core/SchemaSync.h"
#include "core/SqlDialect.h"

#include <QCborArray>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <memory>

namespace {

constexpr int kIndexRole = Qt::UserRole;      // 객체 위치 (묶음은 -1), 변경 목록에서는 변경 id
constexpr int kStatusRole = Qt::UserRole + 1; // 묶음의 상태

QString text(const char *source) // QT_TRANSLATE_NOOP로 표시한 글
{
    return QCoreApplication::translate("SchemaCompareTab", source);
}

QString str(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toString();
}

QString kindLabel(const QString &kind)
{
    if (kind == QLatin1String("TABLE"))
        return QCoreApplication::translate("SchemaCompareTab", "Table");
    if (kind == QLatin1String("VIEW"))
        return QCoreApplication::translate("SchemaCompareTab", "View");
    if (kind == QLatin1String("MATERIALIZED VIEW"))
        return QCoreApplication::translate("SchemaCompareTab", "Materialized view");
    if (kind == QLatin1String("SEQUENCE"))
        return QCoreApplication::translate("SchemaCompareTab", "Sequence");
    if (kind == QLatin1String("PROCEDURE"))
        return QCoreApplication::translate("SchemaCompareTab", "Procedure");
    if (kind == QLatin1String("FUNCTION"))
        return QCoreApplication::translate("SchemaCompareTab", "Function");
    if (kind == QLatin1String("PACKAGE"))
        return QCoreApplication::translate("SchemaCompareTab", "Package");
    if (kind == QLatin1String("TYPE"))
        return QCoreApplication::translate("SchemaCompareTab", "Type", "Oracle object type");
    if (kind == QLatin1String("TRIGGER"))
        return QCoreApplication::translate("SchemaCompareTab", "Trigger");
    return kind;
}

QString kindIcon(const QString &kind)
{
    if (kind == QLatin1String("TABLE"))
        return QStringLiteral("table");
    if (kind.endsWith(QLatin1String("VIEW")))
        return QStringLiteral("view");
    if (kind == QLatin1String("SEQUENCE") || kind == QLatin1String("TRIGGER"))
        return QStringLiteral("object");
    return QStringLiteral("routine");
}

QString whatLabel(const QString &what)
{
    static const QHash<QString, const char *> labels = {
        {QStringLiteral("column"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Column")},
        {QStringLiteral("comment"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Comment")},
        {QStringLiteral("index"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Index")},
        {QStringLiteral("primaryKey"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Primary key")},
        {QStringLiteral("unique"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Unique key")},
        {QStringLiteral("foreignKey"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Foreign key")},
        {QStringLiteral("check"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Check")},
        {QStringLiteral("exclusion"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Exclusion constraint")},
        {QStringLiteral("definition"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Definition")},
        {QStringLiteral("spec"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Specification")},
        {QStringLiteral("body"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Body")},
        {QStringLiteral("status"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Enabled")},
        {QStringLiteral("sequence"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Settings")},
        {QStringLiteral("partition"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Partitioning")},
        {QStringLiteral("order"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Column order")},
        {QStringLiteral("options"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Option")},
        {QStringLiteral("dependents"), QT_TRANSLATE_NOOP("SchemaCompareTab", "Dependent views")},
    };
    const auto it = labels.constFind(what);
    return it == labels.cend() ? what : text(it.value());
}

// 변경 한 줄: "Column EMAIL: add", 객체 전체는 "Create" / "Drop"
QString changeText(const QCborMap &change)
{
    const QString what = str(change, "what");
    const QString verb = str(change, "change");
    if (what == QLatin1String("object")) {
        if (verb == QLatin1String("add"))
            return QCoreApplication::translate("SchemaCompareTab", "Create", "schema change");
        if (verb == QLatin1String("drop"))
            return QCoreApplication::translate("SchemaCompareTab", "Drop", "schema change");
        return QCoreApplication::translate("SchemaCompareTab", "Change", "schema change");
    }
    QString verbText = verb;
    if (verb == QLatin1String("add"))
        verbText = QCoreApplication::translate("SchemaCompareTab", "add", "schema change");
    else if (verb == QLatin1String("drop"))
        verbText = QCoreApplication::translate("SchemaCompareTab", "drop", "schema change");
    else if (verb == QLatin1String("modify"))
        verbText = QCoreApplication::translate("SchemaCompareTab", "change", "schema change");
    else if (verb == QLatin1String("rename"))
        verbText = QCoreApplication::translate("SchemaCompareTab", "rename", "schema change");
    QString head = whatLabel(what);
    const QString name = str(change, "name");
    if (!name.isEmpty())
        head += u' ' + name;
    return head + QStringLiteral(": ") + verbText;
}

QString groupLabel(const QString &status)
{
    if (status == QLatin1String("sourceOnly"))
        return QCoreApplication::translate("SchemaCompareTab", "Only in source");
    if (status == QLatin1String("targetOnly"))
        return QCoreApplication::translate("SchemaCompareTab", "Only in target");
    if (status == QLatin1String("different"))
        return QCoreApplication::translate("SchemaCompareTab", "Different");
    return QCoreApplication::translate("SchemaCompareTab", "Same");
}

// PostgreSQL 루틴 이름 "raise_sal(IN p_pct numeric)" → "raise_sal" (DDL 찾기용)
QString plainName(const QString &name)
{
    const qsizetype paren = name.indexOf(u'(');
    return paren > 0 ? name.left(paren) : name;
}

} // namespace

QString SchemaCompareSide::label() const
{
    QString connection = profile.name;
    if (!database.isEmpty())
        connection += u'/' + database;
    return QStringLiteral("%1 · %2").arg(connection, schema);
}

SchemaCompareTab::SchemaCompareTab(EngineClient *engine, const SchemaCompareSide &source, const SchemaCompareSide &target,
                                   const QStringList &kinds, const QCborMap &options, const QStringList &exclude, QWidget *parent)
    : QWidget(parent)
    , m_sourceSide(source)
    , m_targetSide(target)
    , m_kinds(kinds)
    , m_options(options)
    , m_exclude(exclude)
{
    setObjectName(QStringLiteral("schemaCompareTab"));
    m_source = new QuerySession(engine, this);
    m_target = new QuerySession(engine, this);
    for (QuerySession *session : {m_source, m_target}) {
        connect(session, &QuerySession::message, this, [this](const QString &line, bool isError) {
            if (isError)
                setStatus(line, true);
        });
    }

    m_title = new QLabel(QStringLiteral("%1  →  %2").arg(source.label(), target.label()), this);
    QFont titleFont = m_title->font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 2);
    m_title->setFont(titleFont);
    m_title->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_title->setToolTip(tr("Changes make the target (right) match the source (left)."));
    m_summary = new QLabel(tr("Comparing..."), this);
    m_summary->setForegroundRole(QPalette::PlaceholderText);
    m_status = new QLabel(this);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read both schemas again and compare"));
    connect(m_refresh, &QPushButton::clicked, this, &SchemaCompareTab::refresh);
    m_scriptButton = new QPushButton(tr("Sync Script"), this);
    m_scriptButton->setObjectName(QStringLiteral("schemaCompareScript"));
    m_scriptButton->setToolTip(tr("Open the statements of the selected changes in a new query tab of the target connection. Nothing is run."));
    m_scriptButton->setEnabled(false);
    connect(m_scriptButton, &QPushButton::clicked, this, &SchemaCompareTab::openScript);

    auto *header = new QHBoxLayout;
    header->addWidget(m_title);
    header->addSpacing(12);
    header->addWidget(m_summary, 1);
    header->addWidget(m_status);
    header->addSpacing(8);
    header->addWidget(m_refresh);
    header->addWidget(m_scriptButton);

    // 왼쪽: 객체 목록
    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter objects"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, &SchemaCompareTab::applyFilter);
    m_tree = new QTreeWidget(this);
    m_tree->setObjectName(QStringLiteral("schemaCompareObjects"));
    m_tree->setHeaderLabels({tr("Object"), tr("Type"), tr("Changes")});
    m_tree->setUniformRowHeights(true);
    m_tree->header()->setStretchLastSection(false);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    connect(m_tree, &QTreeWidget::itemChanged, this, &SchemaCompareTab::onTreeItemChanged);
    connect(m_tree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) { showObject(objectIndex(item)); });
    auto *left = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addWidget(m_filter);
    leftLayout->addWidget(m_tree, 1);

    // 오른쪽: 변경 목록, DDL 나란히
    m_changes = new QTreeWidget(this);
    m_changes->setObjectName(QStringLiteral("schemaCompareChanges"));
    m_changes->setHeaderLabels({tr("Change"), tr("Warning")});
    m_changes->setRootIsDecorated(false);
    m_changes->setUniformRowHeights(true);
    m_changes->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_changes->header()->setStretchLastSection(true);
    connect(m_changes, &QTreeWidget::itemChanged, this, &SchemaCompareTab::onChangeItemChanged);

    m_ddlMode = new QComboBox(this);
    m_ddlMode->addItem(tr("Compared DDL"), int(DdlMode::Compare));
    m_ddlMode->addItem(tr("Database DDL"), int(DdlMode::Database));
    m_ddlMode->setToolTip(tr("Compared DDL: the definitions as they were compared (the schema name left out, the same order on both sides).\n"
                             "Database DDL: the DDL each database makes for the object."));
    connect(m_ddlMode, &QComboBox::activated, this, [this] { showDdl(currentObject()); });
    m_diff = new DdlDiffView(this);
    m_diff->setDialect(sqlDialectFor(target.profile.type));
    m_diff->setTitles(tr("Source: %1").arg(source.label()), tr("Target: %1").arg(target.label()));

    auto *ddlPane = new QWidget(this);
    auto *ddlLayout = new QVBoxLayout(ddlPane);
    ddlLayout->setContentsMargins(0, 0, 0, 0);
    auto *ddlBar = new QHBoxLayout;
    ddlBar->addWidget(new QLabel(tr("Show:"), ddlPane));
    ddlBar->addWidget(m_ddlMode);
    ddlBar->addStretch();
    ddlLayout->addLayout(ddlBar);
    ddlLayout->addWidget(m_diff, 1);

    auto *right = new QSplitter(Qt::Vertical, this);
    right->setChildrenCollapsible(false);
    right->addWidget(m_changes);
    right->addWidget(ddlPane);
    right->setStretchFactor(0, 1);
    right->setStretchFactor(1, 3);

    auto *body = new QSplitter(Qt::Horizontal, this);
    body->setChildrenCollapsible(false);
    body->addWidget(left);
    body->addWidget(right);
    body->setStretchFactor(0, 0);
    body->setStretchFactor(1, 1);
    body->setSizes({420, 1000}); // 왼쪽 목록에 이름이 다 보이게

    m_notes = new QLabel(this);
    m_notes->setObjectName(QStringLiteral("schemaCompareNotes"));
    m_notes->setWordWrap(true);
    m_notes->setForegroundRole(QPalette::PlaceholderText);
    m_notes->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_notes->hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 6);
    layout->addLayout(header);
    layout->addWidget(body, 1);
    layout->addWidget(m_notes);

    m_busy = new BusyOverlay(body, this);
    connect(m_busy, &BusyOverlay::cancelRequested, this, [this] {
        m_source->interrupt();
        m_target->interrupt();
    });
    m_diff->showMessage(tr("Pick an object on the left."));
}

SchemaCompareTab::~SchemaCompareTab() = default;

void SchemaCompareTab::setStatus(const QString &text, bool error)
{
    m_status->setText(text.section(u'\n', 0, 0));
    m_status->setToolTip(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
}

QString SchemaCompareTab::statusText() const
{
    return m_status->text();
}

QString SchemaCompareTab::summaryText() const
{
    return m_summary->text();
}

QString SchemaCompareTab::notesText() const
{
    return m_notes->text();
}

void SchemaCompareTab::start()
{
    refresh();
}

void SchemaCompareTab::connectBoth(std::function<void()> work, std::function<void()> failed)
{
    QPointer<SchemaCompareTab> self(this);
    // (남은 수, 모두 성공)
    auto state = std::make_shared<QPair<int, bool>>(2, true);
    auto done = [self, state, work, failed](bool ok) {
        if (!ok)
            state->second = false;
        if (--state->first > 0 || !self)
            return;
        if (state->second)
            work();
        else
            failed();
    };
    const QList<QPair<QuerySession *, const SchemaCompareSide *>> sides = {{m_source, &m_sourceSide}, {m_target, &m_targetSide}};
    for (const auto &[session, side] : sides) {
        if (session->isConnected())
            done(true);
        else if (session->isConnecting())
            session->whenConnected(done);
        else
            session->connectTo(side->spec, side->connectionId, done);
    }
}

void SchemaCompareTab::refresh()
{
    if (m_loading)
        return;
    m_loading = true;
    m_refresh->setEnabled(false);
    m_scriptButton->setEnabled(false);
    setStatus(QString());
    m_busy->start(tr("Comparing schemas"), QStringLiteral("%1 → %2").arg(m_sourceSide.label(), m_targetSide.label()), true);
    QPointer<SchemaCompareTab> self(this);
    connectBoth([self] {
        if (self)
            self->compare();
    }, [self] {
        if (!self)
            return;
        self->m_loading = false;
        self->m_busy->stop();
        self->m_refresh->setEnabled(true);
        self->m_summary->setText(tr("Could not connect."));
    });
}

void SchemaCompareTab::compare()
{
    QCborMap params;
    params.insert(QStringLiteral("schema"), m_sourceSide.schema);
    params.insert(QStringLiteral("targetSchema"), m_targetSide.schema);
    params.insert(QStringLiteral("targetSessionId"), m_target->sessionId());
    params.insert(QStringLiteral("kinds"), QCborArray::fromStringList(m_kinds));
    params.insert(QStringLiteral("exclude"), QCborArray::fromStringList(m_exclude));
    params.insert(QStringLiteral("options"), m_options);
    QPointer<SchemaCompareTab> self(this);
    m_source->call(QStringLiteral("schemaCompare"), params, [self](const QCborMap &result, const EngineError &error) {
        if (!self)
            return;
        self->m_loading = false;
        self->m_busy->stop();
        self->m_refresh->setEnabled(true);
        if (error.isError()) {
            self->m_summary->setText(tr("Could not compare the schemas."));
            self->setStatus(error.message, true);
            self->m_scriptButton->setEnabled(!self->m_selected.isEmpty());
            return;
        }
        if (result.value(QStringLiteral("cancelled")).toBool()) {
            self->m_summary->setText(self->m_loaded ? self->m_summary->text() : tr("Cancelled."));
            self->setStatus(tr("Cancelled"));
            self->m_scriptButton->setEnabled(!self->m_selected.isEmpty());
            return;
        }
        self->showResult(result);
    });
}

void SchemaCompareTab::showResult(const QCborMap &result)
{
    m_result = result;
    m_objects = result.value(QStringLiteral("objects")).toArray();
    m_loaded = true;
    m_selected = SchemaSync::defaultSelection(result);
    m_changeObject.clear();
    m_databaseDdl.clear();
    ++m_ddlGeneration;
    for (int i = 0; i < m_objects.size(); ++i) {
        for (const QCborValue &change : m_objects.at(i).toMap().value(QStringLiteral("changes")).toArray())
            m_changeObject.insert(change.toMap().value(QStringLiteral("id")).toInteger(), i);
    }

    QStringList notes;
    for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
        notes << note.toString();
    m_notes->setText(notes.join(u'\n'));
    m_notes->setVisible(!notes.isEmpty());
    const qint64 elapsed = result.value(QStringLiteral("elapsedMs")).toInteger();
    setStatus(elapsed > 0 ? tr("Compared in %1 s").arg(QLocale().toString(elapsed / 1000.0, 'f', 1)) : QString());

    rebuildTree();
    updateSummary();
}

void SchemaCompareTab::rebuildTree()
{
    m_updating = true;
    m_tree->clear();
    const QStringList order = {QStringLiteral("sourceOnly"), QStringLiteral("targetOnly"), QStringLiteral("different"), QStringLiteral("same")};
    QHash<QString, QTreeWidgetItem *> groups;
    for (const QString &status : order) {
        auto *group = new QTreeWidgetItem(m_tree);
        group->setData(0, kIndexRole, -1);
        group->setData(0, kStatusRole, status);
        QFont font = group->font(0);
        font.setBold(true);
        group->setFont(0, font);
        group->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        groups.insert(status, group);
    }
    for (int i = 0; i < m_objects.size(); ++i) {
        const QCborMap object = m_objects.at(i).toMap();
        QTreeWidgetItem *group = groups.value(str(object, "status"), groups.value(QStringLiteral("different")));
        auto *item = new QTreeWidgetItem(group);
        QString name = str(object, "name");
        const QString detail = str(object, "detail");
        if (!detail.isEmpty())
            name += QStringLiteral("  (%1)").arg(detail);
        item->setText(0, name);
        item->setToolTip(0, name);
        item->setIcon(0, Icons::get(kindIcon(str(object, "kind"))));
        item->setText(1, kindLabel(str(object, "kind")));
        item->setData(0, kIndexRole, i);
        const qsizetype changes = object.value(QStringLiteral("changes")).toArray().size();
        if (str(object, "status") == QLatin1String("different"))
            item->setText(2, tr("%n change(s)", nullptr, int(changes)));
        Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (changes > 0)
            flags |= Qt::ItemIsUserCheckable;
        item->setFlags(flags);
    }
    for (const QString &status : order) {
        QTreeWidgetItem *group = groups.value(status);
        const int count = group->childCount();
        group->setText(0, QStringLiteral("%1 (%2)").arg(groupLabel(status)).arg(count));
        if (status != QLatin1String("same") && count > 0)
            group->setFlags(group->flags() | Qt::ItemIsUserCheckable);
        group->setHidden(count == 0);
        group->setExpanded(status != QLatin1String("same"));
    }
    m_updating = false;
    updateChecks();
    applyFilter();

    // 처음에는 바뀐 객체 하나를 보인다
    QTreeWidgetItem *first = nullptr;
    for (const QString &status : {QStringLiteral("different"), QStringLiteral("sourceOnly"), QStringLiteral("targetOnly")}) {
        QTreeWidgetItem *group = groups.value(status);
        if (group->childCount() > 0) {
            first = group->child(0);
            break;
        }
    }
    if (first)
        m_tree->setCurrentItem(first);
    else
        m_diff->showMessage(m_objects.isEmpty() ? tr("No objects to compare.") : tr("The schemas are the same."));
}

void SchemaCompareTab::applyFilter()
{
    const QString filter = m_filter->text().trimmed();
    for (int g = 0; g < m_tree->topLevelItemCount(); ++g) {
        QTreeWidgetItem *group = m_tree->topLevelItem(g);
        int visible = 0;
        for (int c = 0; c < group->childCount(); ++c) {
            QTreeWidgetItem *item = group->child(c);
            const bool show = filter.isEmpty() || item->text(0).contains(filter, Qt::CaseInsensitive);
            item->setHidden(!show);
            visible += show ? 1 : 0;
        }
        group->setHidden(group->childCount() == 0 || (!filter.isEmpty() && visible == 0));
    }
}

QList<qint64> SchemaCompareTab::changeIds(QTreeWidgetItem *item) const
{
    QList<qint64> ids;
    if (!item)
        return ids;
    const int index = item->data(0, kIndexRole).toInt();
    if (index < 0) {
        for (int c = 0; c < item->childCount(); ++c)
            ids += changeIds(item->child(c));
        return ids;
    }
    for (const QCborValue &change : m_objects.at(index).toMap().value(QStringLiteral("changes")).toArray())
        ids << change.toMap().value(QStringLiteral("id")).toInteger();
    return ids;
}

int SchemaCompareTab::objectIndex(QTreeWidgetItem *item) const
{
    return item ? item->data(0, kIndexRole).toInt() : -1;
}

int SchemaCompareTab::currentObject() const
{
    return objectIndex(m_tree->currentItem());
}

void SchemaCompareTab::updateChecks()
{
    m_updating = true;
    auto stateOf = [this](const QList<qint64> &ids) {
        int on = 0;
        for (qint64 id : ids)
            on += m_selected.contains(id) ? 1 : 0;
        return on == 0 ? Qt::Unchecked : on == ids.size() ? Qt::Checked : Qt::PartiallyChecked;
    };
    for (int g = 0; g < m_tree->topLevelItemCount(); ++g) {
        QTreeWidgetItem *group = m_tree->topLevelItem(g);
        for (int c = 0; c < group->childCount(); ++c) {
            QTreeWidgetItem *item = group->child(c);
            if (item->flags() & Qt::ItemIsUserCheckable)
                item->setCheckState(0, stateOf(changeIds(item)));
        }
        if (group->flags() & Qt::ItemIsUserCheckable)
            group->setCheckState(0, stateOf(changeIds(group)));
    }
    for (int i = 0; i < m_changes->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = m_changes->topLevelItem(i);
        item->setCheckState(0, m_selected.contains(item->data(0, kIndexRole).toLongLong()) ? Qt::Checked : Qt::Unchecked);
    }
    m_updating = false;
}

void SchemaCompareTab::updateSummary()
{
    QHash<QString, int> counts;
    for (const QCborValue &object : std::as_const(m_objects))
        counts[str(object.toMap(), "status")] += 1;
    m_summary->setText(tr("%1 different · %2 only in source · %3 only in target · %4 same · %5 change(s) selected")
                           .arg(counts.value(QStringLiteral("different")))
                           .arg(counts.value(QStringLiteral("sourceOnly")))
                           .arg(counts.value(QStringLiteral("targetOnly")))
                           .arg(counts.value(QStringLiteral("same")))
                           .arg(m_selected.size()));
    m_scriptButton->setEnabled(m_loaded && !m_loading && !m_selected.isEmpty());
}

void SchemaCompareTab::onTreeItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updating || column != 0 || !(item->flags() & Qt::ItemIsUserCheckable))
        return;
    const bool on = item->checkState(0) == Qt::Checked;
    for (qint64 id : changeIds(item)) {
        if (on)
            m_selected.insert(id);
        else
            m_selected.remove(id);
    }
    updateChecks();
    updateSummary();
}

void SchemaCompareTab::onChangeItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updating || column != 0)
        return;
    setChangeSelected(item->data(0, kIndexRole).toLongLong(), item->checkState(0) == Qt::Checked);
}

void SchemaCompareTab::setChangeSelected(qint64 id, bool selected)
{
    if (selected)
        m_selected.insert(id);
    else
        m_selected.remove(id);
    updateChecks();
    updateSummary();
}

void SchemaCompareTab::selectObject(const QString &kind, const QString &name)
{
    for (int g = 0; g < m_tree->topLevelItemCount(); ++g) {
        QTreeWidgetItem *group = m_tree->topLevelItem(g);
        for (int c = 0; c < group->childCount(); ++c) {
            const QCborMap object = m_objects.at(objectIndex(group->child(c))).toMap();
            if (str(object, "kind") == kind && str(object, "name") == name) {
                group->setExpanded(true);
                m_tree->setCurrentItem(group->child(c));
                return;
            }
        }
    }
}

void SchemaCompareTab::showObject(int index)
{
    showChanges(index);
    showDdl(index);
}

void SchemaCompareTab::showChanges(int index)
{
    m_updating = true;
    m_changes->clear();
    if (index >= 0 && index < m_objects.size()) {
        const QColor warningColor = Theme::warningTextColor();
        for (const QCborValue &value : m_objects.at(index).toMap().value(QStringLiteral("changes")).toArray()) {
            const QCborMap change = value.toMap();
            auto *item = new QTreeWidgetItem(m_changes);
            const qint64 id = change.value(QStringLiteral("id")).toInteger();
            item->setData(0, kIndexRole, id);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            item->setCheckState(0, m_selected.contains(id) ? Qt::Checked : Qt::Unchecked);
            item->setText(0, changeText(change));
            QString warning = str(change, "warning");
            const bool destructive = change.value(QStringLiteral("destructive")).toBool();
            if (warning.isEmpty() && destructive)
                warning = tr("Drops it from the target.");
            item->setText(1, warning);
            item->setToolTip(1, warning);
            if (!warning.isEmpty() || destructive)
                item->setForeground(1, warningColor);
            if (destructive)
                item->setForeground(0, warningColor);
            // 문장을 툴팁으로
            QStringList statements;
            for (const QCborValue &statement : change.value(QStringLiteral("statements")).toArray())
                statements << str(statement.toMap(), "sql").trimmed();
            item->setToolTip(0, statements.join(QStringLiteral("\n\n")));
        }
    }
    m_updating = false;
}

void SchemaCompareTab::setDdlMode(DdlMode mode)
{
    m_ddlMode->setCurrentIndex(m_ddlMode->findData(int(mode)));
    showDdl(currentObject());
}

void SchemaCompareTab::showDdl(int index)
{
    if (index < 0 || index >= m_objects.size()) {
        m_diff->showMessage(tr("Pick an object on the left."));
        return;
    }
    const bool ignoreWhitespace = m_options.value(QStringLiteral("ignoreWhitespace")).toBool(true);
    if (DdlMode(m_ddlMode->currentData().toInt()) == DdlMode::Database) {
        const auto it = m_databaseDdl.constFind(index);
        if (it != m_databaseDdl.cend())
            m_diff->setTexts(it->first, it->second, ignoreWhitespace);
        else
            loadDatabaseDdl(index);
        return;
    }
    const QCborMap object = m_objects.at(index).toMap();
    m_diff->setTexts(str(object, "sourceDdl"), str(object, "targetDdl"), ignoreWhitespace);
}

void SchemaCompareTab::loadDatabaseDdl(int index)
{
    const QCborMap object = m_objects.at(index).toMap();
    const QString status = str(object, "status");
    const QString name = plainName(str(object, "name"));
    m_diff->showMessage(tr("Reading the DDL of %1...").arg(name));
    const int generation = m_ddlGeneration;
    auto pending = std::make_shared<QPair<QString, QString>>();
    auto remaining = std::make_shared<int>(0);
    QPointer<SchemaCompareTab> self(this);
    auto finish = [self, index, generation, pending, remaining] {
        if (--*remaining > 0 || !self || self->m_ddlGeneration != generation)
            return;
        self->m_databaseDdl.insert(index, *pending);
        if (self->currentObject() == index && DdlMode(self->m_ddlMode->currentData().toInt()) == DdlMode::Database)
            self->showDdl(index);
    };
    auto read = [&](QuerySession *session, const QString &schema, QString *out) {
        QCborMap params;
        params.insert(QStringLiteral("schema"), schema);
        params.insert(QStringLiteral("name"), name);
        params.insert(QStringLiteral("schemaQuoted"), true);
        params.insert(QStringLiteral("nameQuoted"), true);
        params.insert(QStringLiteral("currentSchema"), schema);
        ++*remaining;
        session->call(QStringLiteral("ddl"), params, [finish, out](const QCborMap &result, const EngineError &error) {
            *out = error.isError() ? QStringLiteral("-- ") + error.message.section(u'\n', 0, 0)
                                   : result.value(QStringLiteral("script")).toString();
            finish();
        });
    };
    const bool inSource = status != QLatin1String("targetOnly");
    const bool inTarget = status != QLatin1String("sourceOnly");
    // 두 요청을 다 보낸 뒤에 끝을 센다 (접속이 끊겨 바로 돌아오는 경우)
    ++*remaining;
    if (inSource)
        read(m_source, m_sourceSide.schema, &pending->first);
    if (inTarget)
        read(m_target, m_targetSide.schema, &pending->second);
    finish();
}

QString SchemaCompareTab::script() const
{
    SchemaSync::Header header;
    header.source = m_sourceSide.label();
    header.target = m_targetSide.label();
    header.generatedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
    return SchemaSync::script(m_result, m_selected, header);
}

void SchemaCompareTab::openScript()
{
    if (!m_loaded || m_selected.isEmpty())
        return;
    emit openSqlRequested(script(), tr("Sync %1").arg(m_targetSide.schema), m_targetSide.connectionId, m_targetSide.database);
}
