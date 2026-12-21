#include "InvalidObjectsTab.h"
#include "QuerySession.h"
#include "Theme.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace {

enum ObjectColumn { SchemaColumn, NameColumn, TypeColumn, ErrorsColumn, LastDdlColumn };

// 소스를 고칠 수 있는 종류 (엔진 objectSource)
bool hasSource(const QString &type)
{
    static const QSet<QString> types{QStringLiteral("PROCEDURE"), QStringLiteral("FUNCTION"), QStringLiteral("PACKAGE"),
                                     QStringLiteral("PACKAGE BODY"), QStringLiteral("TRIGGER"), QStringLiteral("TYPE"),
                                     QStringLiteral("TYPE BODY")};
    return types.contains(type);
}

// 기대는 쪽이 나중에 오게 컴파일하는 차례 (명세 → 독립 루틴 → 뷰 → 트리거 → 본문)
int compileRank(const QString &type)
{
    static const QStringList order{QStringLiteral("TYPE"),      QStringLiteral("PACKAGE"),           QStringLiteral("FUNCTION"),
                                   QStringLiteral("PROCEDURE"), QStringLiteral("VIEW"),              QStringLiteral("SYNONYM"),
                                   QStringLiteral("MATERIALIZED VIEW"), QStringLiteral("TRIGGER"), QStringLiteral("TYPE BODY"),
                                   QStringLiteral("PACKAGE BODY")};
    const int index = int(order.indexOf(type));
    return index < 0 ? int(order.size()) : index;
}

QString keyOf(const QString &schema, const QString &name, const QString &type)
{
    return schema + u'|' + name + u'|' + type;
}

QTableWidgetItem *item(const QString &text)
{
    auto *cell = new QTableWidgetItem(text);
    cell->setToolTip(text);
    return cell;
}

} // namespace

InvalidObjectsTab::InvalidObjectsTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent)
    : QWidget(parent)
    , m_profile(profile)
    , m_schema(schema)
{
    setObjectName(QStringLiteral("invalidObjectsTab"));
    m_session = new QuerySession(engine, this);
    connect(m_session, &QuerySession::message, this, [this](const QString &line, bool isError) {
        if (isError)
            setStatus(line, true);
    });

    auto *schemaLabel = new QLabel(tr("Schema:"), this);
    m_schemaBox = new QComboBox(this);
    m_schemaBox->setObjectName(QStringLiteral("invalidSchema"));
    m_schemaBox->setMinimumContentsLength(18);
    m_schemaBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_schemaBox->addItem(tr("(All schemas)"), QString());
    if (!m_schema.isEmpty())
        m_schemaBox->addItem(m_schema, m_schema);
    m_schemaBox->setCurrentIndex(m_schemaBox->findData(m_schema));
    connect(m_schemaBox, &QComboBox::activated, this, [this](int index) { setSchema(m_schemaBox->itemData(index).toString()); });
    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read the invalid objects again (F5)"));
    m_refresh->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_refresh, &QPushButton::clicked, this, &InvalidObjectsTab::refresh);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("invalidStatus"));
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);

    auto *header = new QHBoxLayout;
    header->addWidget(schemaLabel);
    header->addWidget(m_schemaBox);
    header->addWidget(m_refresh);
    header->addSpacing(12);
    header->addWidget(m_status, 1);

    m_objects = new QTableWidget(0, 5, this);
    m_objects->setObjectName(QStringLiteral("invalidObjects"));
    m_objects->setHorizontalHeaderLabels({tr("Schema"), tr("Name"), tr("Type"), tr("Errors"), tr("Last DDL")});
    m_objects->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_objects->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_objects->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_objects->setWordWrap(false);
    m_objects->verticalHeader()->hide();
    m_objects->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_objects->horizontalHeader()->setStretchLastSection(true);
    m_objects->setSortingEnabled(true);
    m_objects->horizontalHeader()->setSortIndicator(SchemaColumn, Qt::AscendingOrder);
    connect(m_objects, &QTableWidget::itemSelectionChanged, this, [this] {
        updateButtons();
        loadErrors();
    });
    connect(m_objects, &QTableWidget::cellActivated, this, [this] { editSelected(); });

    m_errorsTitle = new QLabel(this);
    m_errorsTitle->setObjectName(QStringLiteral("invalidErrorsTitle"));
    m_errors = new QTableWidget(0, 3, this);
    m_errors->setObjectName(QStringLiteral("invalidErrors"));
    m_errors->setHorizontalHeaderLabels({tr("Line"), tr("Column"), tr("Message")});
    m_errors->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_errors->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_errors->setWordWrap(false);
    m_errors->verticalHeader()->hide();
    m_errors->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_errors->horizontalHeader()->setStretchLastSection(true);
    connect(m_errors, &QTableWidget::cellActivated, this, [this] { editSelected(); });

    auto *errorsPage = new QWidget(this);
    auto *errorsLayout = new QVBoxLayout(errorsPage);
    errorsLayout->setContentsMargins(0, 4, 0, 0);
    errorsLayout->addWidget(m_errorsTitle);
    errorsLayout->addWidget(m_errors, 1);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(m_objects);
    splitter->addWidget(errorsPage);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setChildrenCollapsible(false);

    m_compile = new QPushButton(tr("Compile"), this);
    m_compile->setObjectName(QStringLiteral("invalidCompile"));
    m_compile->setToolTip(tr("Compile the selected objects again (ALTER ... COMPILE)"));
    connect(m_compile, &QPushButton::clicked, this, &InvalidObjectsTab::compileSelected);
    m_compileAll = new QPushButton(tr("Compile All"), this);
    m_compileAll->setObjectName(QStringLiteral("invalidCompileAll"));
    m_compileAll->setToolTip(tr("Compile every object in the list, again while fewer stay invalid (up to three times)"));
    connect(m_compileAll, &QPushButton::clicked, this, &InvalidObjectsTab::compileAll);
    m_edit = new QPushButton(tr("Edit Source"), this);
    m_edit->setObjectName(QStringLiteral("invalidEdit"));
    m_edit->setToolTip(tr("Open the source of the selected object in a new query tab, fix it there and run it"));
    connect(m_edit, &QPushButton::clicked, this, &InvalidObjectsTab::editSelected);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_compile);
    buttons->addWidget(m_compileAll);
    buttons->addWidget(m_edit);
    buttons->addStretch(1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    layout->addLayout(buttons);

    m_errorsTitle->setText(tr("Compile errors of the selected object"));
    updateButtons();
}

InvalidObjectsTab::~InvalidObjectsTab() = default;

void InvalidObjectsTab::start(const ConnectSpec &spec)
{
    m_spec = spec;
    m_started = true;
    loadSchemas();
    loadList();
}

void InvalidObjectsTab::refresh()
{
    if (!m_started || m_compiling)
        return;
    loadList();
}

void InvalidObjectsTab::setSchema(const QString &schema)
{
    m_schema = schema;
    int index = m_schemaBox->findData(schema);
    if (index < 0) {
        m_schemaBox->addItem(schema, schema);
        index = m_schemaBox->count() - 1;
    }
    m_schemaBox->setCurrentIndex(index);
    refresh();
}

QString InvalidObjectsTab::statusText() const
{
    return m_status->text();
}

void InvalidObjectsTab::setStatus(const QString &text, bool error)
{
    m_status->setText(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
    m_status->setToolTip(error ? text : QString());
}

void InvalidObjectsTab::showError(const EngineError &error)
{
    setStatus(tr("Could not read: %1").arg(error.message.section(u'\n', 0, 0)), true);
    m_status->setToolTip(error.message);
}

void InvalidObjectsTab::connectThen(std::function<void()> work)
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
    QPointer<InvalidObjectsTab> self(this);
    m_session->connectTo(m_spec, m_profile.id, [self, work](bool ok) {
        if (!self)
            return;
        if (ok)
            work();
        else
            self->m_listLoading = false;
    });
}

void InvalidObjectsTab::loadSchemas()
{
    QPointer<InvalidObjectsTab> self(this);
    connectThen([self] {
        if (!self)
            return;
        self->m_session->call(QStringLiteral("metaSchemas"), {}, [self](const QCborMap &result, const EngineError &error) {
            if (!self || error.isError())
                return;
            self->m_schemasLoaded = true;
            const QString current = self->m_schema;
            QSignalBlocker block(self->m_schemaBox);
            self->m_schemaBox->clear();
            self->m_schemaBox->addItem(tr("(All schemas)"), QString());
            for (const QCborValue &name : result.value(QStringLiteral("names")).toArray())
                self->m_schemaBox->addItem(name.toString(), name.toString());
            int index = self->m_schemaBox->findData(current);
            if (index < 0) {
                self->m_schemaBox->addItem(current, current);
                index = self->m_schemaBox->count() - 1;
            }
            self->m_schemaBox->setCurrentIndex(index);
        });
    });
}

void InvalidObjectsTab::loadList()
{
    if (m_listLoading)
        return;
    m_listLoading = true;
    QPointer<InvalidObjectsTab> self(this);
    connectThen([self] {
        if (!self)
            return;
        self->setStatus(tr("Reading invalid objects..."));
        QCborMap params;
        if (!self->m_schema.isEmpty())
            params.insert(QStringLiteral("schema"), self->m_schema);
        self->m_session->call(QStringLiteral("invalidObjects"), params, [self](const QCborMap &result, const EngineError &error) {
            if (!self)
                return;
            self->m_listLoading = false;
            if (error.isError()) {
                self->showError(error);
                if (self->m_finishPass)
                    self->finishPass(false);
                return;
            }
            self->showList(result);
            if (self->m_finishPass)
                self->finishPass(true);
        });
    });
}

void InvalidObjectsTab::showList(const QCborMap &result)
{
    QString keep = m_keepSelection;
    if (keep.isEmpty()) {
        const QList<Target> selected = selectedTargets();
        if (!selected.isEmpty())
            keep = keyOf(selected.first().schema, selected.first().name, selected.first().type);
    }
    m_keepSelection.clear();
    m_list = result.value(QStringLiteral("objects")).toArray();
    m_loaded = true;

    const bool sorting = m_objects->isSortingEnabled();
    m_objects->setSortingEnabled(false);
    {
        QSignalBlocker block(m_objects);
        m_objects->clearContents();
        m_objects->setRowCount(int(m_list.size()));
        int row = 0;
        for (const QCborValue &value : std::as_const(m_list)) {
            const QCborMap object = value.toMap();
            const QString schema = object.value(QStringLiteral("schema")).toString();
            const QString name = object.value(QStringLiteral("name")).toString();
            const QString type = object.value(QStringLiteral("type")).toString();
            const int errors = int(object.value(QStringLiteral("errors")).toInteger());
            auto *schemaItem = item(schema);
            schemaItem->setData(Qt::UserRole, keyOf(schema, name, type));
            m_objects->setItem(row, SchemaColumn, schemaItem);
            auto *nameItem = item(name);
            nameItem->setForeground(Theme::errorUnderlineColor());
            m_objects->setItem(row, NameColumn, nameItem);
            m_objects->setItem(row, TypeColumn, item(type));
            auto *errorsItem = new QTableWidgetItem;
            errorsItem->setData(Qt::DisplayRole, errors);
            if (errors == 0)
                errorsItem->setToolTip(tr("No compile errors: an object it depends on changed. Compiling it again usually makes it valid."));
            m_objects->setItem(row, ErrorsColumn, errorsItem);
            m_objects->setItem(row, LastDdlColumn, item(object.value(QStringLiteral("lastDdl")).toString()));
            ++row;
        }
    }
    m_objects->setSortingEnabled(sorting);
    m_objects->resizeColumnsToContents();
    m_objects->horizontalHeader()->setStretchLastSection(true);

    const qsizetype count = m_list.size();
    QString status = count == 0 ? tr("No invalid objects.") : tr("%n invalid object(s)", nullptr, int(count));
    if (result.value(QStringLiteral("dictionary")).toString() == u"ALL" && m_schema.isEmpty())
        status += QStringLiteral(" · ") + tr("only objects you can see (no access to DBA_OBJECTS)");
    if (result.value(QStringLiteral("truncated")).toBool())
        status += QStringLiteral(" · ") + tr("only the first 10,000");
    if (!m_compiling)
        setStatus(status);

    // 고른 것을 다시 (없어졌으면 첫 행)
    int select = count > 0 ? 0 : -1;
    for (int row = 0; row < m_objects->rowCount() && !keep.isEmpty(); ++row) {
        if (m_objects->item(row, SchemaColumn)->data(Qt::UserRole).toString() == keep) {
            select = row;
            break;
        }
    }
    if (select >= 0)
        m_objects->setCurrentCell(select, NameColumn, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    else
        showErrors({});
    updateButtons();
    emit loaded();
}

QList<InvalidObjectsTab::Target> InvalidObjectsTab::selectedTargets() const
{
    QList<Target> targets;
    QSet<int> rows;
    for (const QModelIndex &index : m_objects->selectionModel()->selectedRows())
        rows.insert(index.row());
    QList<int> sorted(rows.begin(), rows.end());
    std::sort(sorted.begin(), sorted.end());
    for (int row : sorted) {
        targets.append({m_objects->item(row, SchemaColumn)->text(), m_objects->item(row, NameColumn)->text(),
                        m_objects->item(row, TypeColumn)->text()});
    }
    return targets;
}

bool InvalidObjectsTab::selectObject(const QString &schema, const QString &name, const QString &type)
{
    for (int row = 0; row < m_objects->rowCount(); ++row) {
        if (m_objects->item(row, SchemaColumn)->text().compare(schema, Qt::CaseInsensitive) == 0
            && m_objects->item(row, NameColumn)->text().compare(name, Qt::CaseInsensitive) == 0
            && (type.isEmpty() || m_objects->item(row, TypeColumn)->text() == type)) {
            m_objects->setCurrentCell(row, NameColumn, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            return true;
        }
    }
    return false;
}

void InvalidObjectsTab::loadErrors()
{
    const QList<Target> selected = selectedTargets();
    const int serial = ++m_errorSerial;
    if (selected.size() != 1) {
        m_errorsTitle->setText(selected.isEmpty() ? tr("Compile errors of the selected object")
                                                  : tr("%n objects selected", nullptr, int(selected.size())));
        showErrors({});
        return;
    }
    const Target target = selected.first();
    m_errorsTitle->setText(tr("Compile errors of %1 %2.%3").arg(target.type, target.schema, target.name));
    QCborMap params;
    params.insert(QStringLiteral("schema"), target.schema);
    params.insert(QStringLiteral("name"), target.name);
    params.insert(QStringLiteral("types"), QCborArray{target.type});
    QPointer<InvalidObjectsTab> self(this);
    m_session->call(QStringLiteral("compileErrors"), params, [self, serial, target](const QCborMap &result, const EngineError &error) {
        if (!self || serial != self->m_errorSerial)
            return;
        if (error.isError()) {
            self->m_errorsTitle->setText(tr("Could not read the compile errors: %1").arg(error.message.section(u'\n', 0, 0)));
            self->showErrors({});
            return;
        }
        self->showErrors(result.value(QStringLiteral("errors")).toArray());
        emit self->errorsLoaded(target.schema, target.name, target.type);
    });
}

void InvalidObjectsTab::showErrors(const QCborArray &errors)
{
    m_errors->clearContents();
    m_errors->setRowCount(int(errors.size()));
    int row = 0;
    for (const QCborValue &value : errors) {
        const QCborMap error = value.toMap();
        const bool warning = error.value(QStringLiteral("warning")).toBool();
        auto *line = new QTableWidgetItem;
        line->setData(Qt::DisplayRole, error.value(QStringLiteral("line")).toInteger());
        line->setForeground(warning ? Theme::warningUnderlineColor() : Theme::errorUnderlineColor());
        auto *column = new QTableWidgetItem;
        column->setData(Qt::DisplayRole, error.value(QStringLiteral("position")).toInteger());
        const QString text = error.value(QStringLiteral("text")).toString();
        auto *message = new QTableWidgetItem(text.simplified());
        message->setToolTip(text);
        m_errors->setItem(row, 0, line);
        m_errors->setItem(row, 1, column);
        m_errors->setItem(row, 2, message);
        ++row;
    }
    m_errors->resizeColumnsToContents();
    m_errors->horizontalHeader()->setStretchLastSection(true);
}

void InvalidObjectsTab::updateButtons()
{
    const QList<Target> selected = selectedTargets();
    const bool idle = !m_compiling;
    const QString readOnly = tr("This connection is read-only.");
    m_compile->setEnabled(idle && !m_profile.readOnly && !selected.isEmpty());
    m_compileAll->setEnabled(idle && !m_profile.readOnly && m_objects->rowCount() > 0);
    m_compile->setToolTip(m_profile.readOnly ? readOnly : tr("Compile the selected objects again (ALTER ... COMPILE)"));
    m_compileAll->setToolTip(m_profile.readOnly ? readOnly
                                                : tr("Compile every object in the list, again while fewer stay invalid (up to three times)"));
    m_edit->setEnabled(selected.size() == 1 && hasSource(selected.first().type));
    m_refresh->setEnabled(idle);
    m_schemaBox->setEnabled(idle);
}

void InvalidObjectsTab::editSelected()
{
    const QList<Target> selected = selectedTargets();
    if (selected.size() == 1 && hasSource(selected.first().type))
        emit editSourceRequested(selected.first().schema, selected.first().name, selected.first().type);
}

bool InvalidObjectsTab::confirmCompile(int count)
{
    if (m_profile.environment != Environment::Production)
        return true;
    const QString question = tr("Compile %n object(s) on the production database %1?", nullptr, count).arg(m_profile.name);
    if (m_confirmHook)
        return m_confirmHook(question);
    return QMessageBox::question(this, tr("Compile"), question) == QMessageBox::Yes;
}

void InvalidObjectsTab::compileSelected()
{
    const QList<Target> targets = selectedTargets();
    if (targets.isEmpty() || m_compiling || m_profile.readOnly || !confirmCompile(int(targets.size())))
        return;
    if (targets.size() == 1)
        m_keepSelection = keyOf(targets.first().schema, targets.first().name, targets.first().type);
    runCompile(targets, 1, false);
}

void InvalidObjectsTab::compileAll()
{
    if (m_compiling || m_profile.readOnly || m_list.isEmpty() || !confirmCompile(int(m_list.size())))
        return;
    QList<Target> targets;
    for (const QCborValue &value : std::as_const(m_list)) {
        const QCborMap object = value.toMap();
        targets.append({object.value(QStringLiteral("schema")).toString(), object.value(QStringLiteral("name")).toString(),
                        object.value(QStringLiteral("type")).toString()});
    }
    runCompile(targets, 1, true);
}

void InvalidObjectsTab::runCompile(QList<Target> targets, int pass, bool repeat)
{
    std::stable_sort(targets.begin(), targets.end(),
                     [](const Target &a, const Target &b) { return compileRank(a.type) < compileRank(b.type); });
    m_compiling = true;
    m_repeat = repeat;
    m_pass = pass;
    m_before = int(m_list.size());
    m_queue = targets;
    m_total = int(targets.size());
    if (pass == 1) {
        m_valid = m_invalid = m_failed = 0;
        m_failures.clear();
    }
    updateButtons();
    QPointer<InvalidObjectsTab> self(this);
    connectThen([self] {
        if (self)
            self->compileNext();
    });
}

void InvalidObjectsTab::finishPass(bool listed)
{
    m_finishPass = false;
    const int remaining = int(m_list.size());
    if (listed && m_repeat && remaining > 0 && remaining < m_before && m_pass < 3) {
        QList<Target> targets;
        for (const QCborValue &value : std::as_const(m_list)) {
            const QCborMap object = value.toMap();
            targets.append({object.value(QStringLiteral("schema")).toString(), object.value(QStringLiteral("name")).toString(),
                            object.value(QStringLiteral("type")).toString()});
        }
        runCompile(targets, m_pass + 1, true);
        return;
    }
    m_compiling = false;
    updateButtons();
    if (listed) {
        QString status = tr("Compiled: %1 valid, %2 still invalid").arg(m_valid).arg(remaining);
        if (m_failed > 0)
            status += QStringLiteral(" · ") + tr("%n could not be compiled", nullptr, m_failed);
        setStatus(status, m_failed > 0);
        if (!m_failures.isEmpty())
            m_status->setToolTip(m_failures.join(u'\n'));
    }
    emit compileFinished(m_valid, remaining, m_failed);
}

void InvalidObjectsTab::compileNext()
{
    if (m_queue.isEmpty()) {
        // 한 차례가 끝났다: 목록을 다시 읽고(finishPass), 전부 컴파일이면 나아지는 동안 되풀이한다
        emit objectsChanged();
        m_finishPass = true;
        m_listLoading = false;
        loadList();
        return;
    }
    const Target target = m_queue.takeFirst();
    const int done = m_total - int(m_queue.size());
    setStatus(m_pass > 1 ? tr("Compiling again (%1/%2): %3 %4.%5").arg(done).arg(m_total).arg(target.type, target.schema, target.name)
                         : tr("Compiling (%1/%2): %3 %4.%5").arg(done).arg(m_total).arg(target.type, target.schema, target.name));
    QCborMap params;
    params.insert(QStringLiteral("schema"), target.schema);
    params.insert(QStringLiteral("name"), target.name);
    params.insert(QStringLiteral("type"), target.type);
    QPointer<InvalidObjectsTab> self(this);
    m_session->call(QStringLiteral("compileObject"), params, [self, target](const QCborMap &result, const EngineError &error) {
        if (!self)
            return;
        if (error.isError()) {
            ++self->m_failed;
            self->m_failures << QStringLiteral("%1 %2.%3: %4").arg(target.type, target.schema, target.name, error.message.section(u'\n', 0, 0));
        } else if (result.value(QStringLiteral("status")).toString() == u"VALID") {
            ++self->m_valid;
            emit self->objectCompiled(target.schema, target.name, target.type, true);
        } else {
            ++self->m_invalid;
            emit self->objectCompiled(target.schema, target.name, target.type, false);
        }
        self->compileNext();
    });
}
