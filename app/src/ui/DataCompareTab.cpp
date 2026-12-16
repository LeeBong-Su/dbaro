#include "DataCompareTab.h"

#include "BusyIndicator.h"
#include "Icons.h"
#include "QuerySession.h"
#include "Theme.h"
#include "core/DataSync.h"

#include <QApplication>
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

#include <algorithm>
#include <memory>

namespace {

constexpr int kIndexRole = Qt::UserRole; // 테이블 목록: 결과 안 위치, 행 목록: 행 id

QString str(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toString();
}

qint64 num(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toInteger();
}

QString statusLabel(const QString &status)
{
    if (status == QLatin1String("same"))
        return QCoreApplication::translate("DataCompareTab", "Same");
    if (status == QLatin1String("different"))
        return QCoreApplication::translate("DataCompareTab", "Different");
    if (status == QLatin1String("noKey"))
        return QCoreApplication::translate("DataCompareTab", "No key");
    if (status == QLatin1String("targetMissing"))
        return QCoreApplication::translate("DataCompareTab", "Not in target");
    if (status == QLatin1String("sourceMissing"))
        return QCoreApplication::translate("DataCompareTab", "Not in source");
    if (status == QLatin1String("cancelled"))
        return QCoreApplication::translate("DataCompareTab", "Cancelled");
    return QCoreApplication::translate("DataCompareTab", "Error");
}

QString changeLabel(const QString &change)
{
    if (change == QLatin1String("insert"))
        return QCoreApplication::translate("DataCompareTab", "Insert", "data change");
    if (change == QLatin1String("update"))
        return QCoreApplication::translate("DataCompareTab", "Update", "data change");
    return QCoreApplication::translate("DataCompareTab", "Delete", "data change");
}

QString changeTip(const QString &change)
{
    if (change == QLatin1String("insert"))
        return QCoreApplication::translate("DataCompareTab", "Only in the source: INSERT into the target");
    if (change == QLatin1String("update"))
        return QCoreApplication::translate("DataCompareTab", "Different values: UPDATE the target");
    return QCoreApplication::translate("DataCompareTab", "Only in the target: DELETE from the target");
}

QColor changeColor(const QString &change)
{
    if (change == QLatin1String("insert"))
        return Theme::insertedRowColor();
    if (change == QLatin1String("delete"))
        return Theme::deletedRowColor();
    return {};
}

bool compared(const QString &status)
{
    return status == QLatin1String("same") || status == QLatin1String("different");
}

QString countText(const QCborMap &table, const char *key)
{
    const QCborValue value = table.value(QLatin1String(key));
    return value.isInteger() ? QLocale().toString(value.toInteger()) : QString();
}

// 값 한 칸: NULL은 흐리게
void setValue(QTreeWidgetItem *item, int column, const QCborValue &value)
{
    if (value.isNull() || value.isUndefined()) {
        item->setText(column, QStringLiteral("NULL"));
        item->setForeground(column, QApplication::palette().color(QPalette::PlaceholderText));
        QFont font = item->font(column);
        font.setItalic(true);
        item->setFont(column, font);
        return;
    }
    QString text = value.toString();
    item->setToolTip(column, text.size() > 2000 ? text.left(2000) + QStringLiteral("…") : text);
    text.replace(u'\r', u' ').replace(u'\n', QStringLiteral(" ↵ "));
    item->setText(column, text.size() > 200 ? text.left(200) + QStringLiteral("…") : text);
}

} // namespace

DataCompareTab::DataCompareTab(EngineClient *engine, const SchemaCompareSide &source, const SchemaCompareSide &target,
                               const QStringList &tables, const QStringList &excludeColumns, int maxRows,
                               const QMap<QString, QString> &conditions, QWidget *parent)
    : QWidget(parent)
    , m_sourceSide(source)
    , m_targetSide(target)
    , m_tableNames(tables)
    , m_excludeColumns(excludeColumns)
    , m_maxRows(maxRows)
    , m_conditions(conditions)
{
    setObjectName(QStringLiteral("dataCompareTab"));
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
    m_title->setToolTip(tr("The statements make the rows of the target (right) match the source (left)."));
    m_summary = new QLabel(tr("Comparing..."), this);
    m_summary->setForegroundRole(QPalette::PlaceholderText);
    m_status = new QLabel(this);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read both sides again and compare"));
    connect(m_refresh, &QPushButton::clicked, this, &DataCompareTab::refresh);
    m_scriptButton = new QPushButton(tr("Sync Script"), this);
    m_scriptButton->setObjectName(QStringLiteral("dataCompareScript"));
    m_scriptButton->setToolTip(tr("Open the statements of the selected rows in a new query tab of the target connection. Nothing is run."));
    m_scriptButton->setEnabled(false);
    connect(m_scriptButton, &QPushButton::clicked, this, &DataCompareTab::openScript);

    auto *header = new QHBoxLayout;
    header->addWidget(m_title);
    header->addSpacing(12);
    header->addWidget(m_summary, 1);
    header->addWidget(m_status);
    header->addSpacing(8);
    header->addWidget(m_refresh);
    header->addWidget(m_scriptButton);

    // 왼쪽: 테이블
    m_tables = new QTreeWidget(this);
    m_tables->setObjectName(QStringLiteral("dataCompareTableList"));
    m_tables->setHeaderLabels({tr("Table"), tr("Result"), tr("Source rows"), tr("Target rows"), tr("Only in source"), tr("Different"),
                               tr("Only in target")});
    m_tables->setRootIsDecorated(false);
    m_tables->setUniformRowHeights(true);
    m_tables->header()->setStretchLastSection(false);
    m_tables->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    for (int c = 1; c < m_tables->columnCount(); ++c)
        m_tables->header()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    connect(m_tables, &QTreeWidget::itemChanged, this, &DataCompareTab::onTableItemChanged);
    connect(m_tables, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *item) { showTable(item ? item->data(0, kIndexRole).toInt() : -1); });

    // 오른쪽: 다른 행, 고른 행의 컬럼별 값
    m_filter = new QComboBox(this);
    m_filter->addItem(tr("All differences"), int(RowFilter::All));
    m_filter->addItem(tr("Only in source (insert)"), int(RowFilter::Insert));
    m_filter->addItem(tr("Different (update)"), int(RowFilter::Update));
    m_filter->addItem(tr("Only in target (delete)"), int(RowFilter::Delete));
    connect(m_filter, &QComboBox::activated, this, [this] { fillRows(); });
    m_where = new QLineEdit(this);
    m_where->setObjectName(QStringLiteral("dataCompareWhere"));
    m_where->setClearButtonEnabled(true);
    m_where->setPlaceholderText(tr("All rows (e.g. id > 1000)"));
    m_where->setToolTip(tr("Compare only the rows of this table that meet the condition, on both sides. "
                           "Press Enter or Apply to compare this table again."));
    m_applyWhere = new QPushButton(tr("Apply"), this);
    m_applyWhere->setObjectName(QStringLiteral("dataCompareApplyWhere"));
    m_applyWhere->setToolTip(tr("Compare this table again with the condition"));
    auto apply = [this] {
        if (QTreeWidgetItem *item = m_tables->currentItem())
            compareTable(item->text(0), m_where->text());
    };
    connect(m_applyWhere, &QPushButton::clicked, this, apply);
    connect(m_where, &QLineEdit::returnPressed, this, apply);
    m_tableInfo = new QLabel(this);
    m_tableInfo->setObjectName(QStringLiteral("dataCompareTableInfo"));
    m_tableInfo->setWordWrap(true);
    m_tableInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_rows = new QTreeWidget(this);
    m_rows->setObjectName(QStringLiteral("dataCompareRows"));
    m_rows->setRootIsDecorated(false);
    m_rows->setUniformRowHeights(true);
    m_rows->setAlternatingRowColors(true);
    m_rows->header()->setSectionResizeMode(QHeaderView::Interactive);
    connect(m_rows, &QTreeWidget::itemChanged, this, &DataCompareTab::onRowItemChanged);
    connect(m_rows, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) { showRow(item); });
    m_detail = new QTreeWidget(this);
    m_detail->setObjectName(QStringLiteral("dataCompareDetail"));
    m_detail->setHeaderLabels({tr("Column"), tr("Source"), tr("Target")});
    m_detail->setRootIsDecorated(false);
    m_detail->setUniformRowHeights(true);
    m_detail->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_detail->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_detail->header()->setSectionResizeMode(2, QHeaderView::Stretch);

    auto *rowsPane = new QWidget(this);
    auto *rowsLayout = new QVBoxLayout(rowsPane);
    rowsLayout->setContentsMargins(0, 0, 0, 0);
    auto *rowsBar = new QHBoxLayout;
    rowsBar->addWidget(new QLabel(tr("Show:"), rowsPane));
    rowsBar->addWidget(m_filter);
    rowsBar->addSpacing(12);
    rowsBar->addWidget(new QLabel(QStringLiteral("WHERE"), rowsPane));
    rowsBar->addWidget(m_where, 1);
    rowsBar->addWidget(m_applyWhere);
    rowsLayout->addLayout(rowsBar);
    rowsLayout->addWidget(m_tableInfo);
    rowsLayout->addWidget(m_rows, 1);

    auto *right = new QSplitter(Qt::Vertical, this);
    right->setChildrenCollapsible(false);
    right->addWidget(rowsPane);
    right->addWidget(m_detail);
    right->setStretchFactor(0, 3);
    right->setStretchFactor(1, 2);

    // 바쁨 표시는 스플리터가 아닌 감싼 위젯에 (스플리터는 자식 위젯을 칸으로 넣어 버린다)
    auto *bodyFrame = new QWidget(this);
    auto *bodyLayout = new QHBoxLayout(bodyFrame);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    auto *body = new QSplitter(Qt::Horizontal, bodyFrame);
    bodyLayout->addWidget(body);
    body->setChildrenCollapsible(false);
    body->addWidget(m_tables);
    body->addWidget(right);
    body->setStretchFactor(0, 0);
    body->setStretchFactor(1, 1);
    body->setSizes({600, 900});

    m_notes = new QLabel(this);
    m_notes->setObjectName(QStringLiteral("dataCompareNotes"));
    m_notes->setWordWrap(true);
    m_notes->setForegroundRole(QPalette::PlaceholderText);
    m_notes->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_notes->hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 6);
    layout->addLayout(header);
    layout->addWidget(bodyFrame, 1);
    layout->addWidget(m_notes);

    m_busy = new BusyOverlay(bodyFrame, this);
    connect(m_busy, &BusyOverlay::cancelRequested, this, [this] {
        m_source->interrupt();
        m_target->interrupt();
    });
}

DataCompareTab::~DataCompareTab() = default;

void DataCompareTab::setStatus(const QString &text, bool error)
{
    m_status->setText(text.section(u'\n', 0, 0));
    m_status->setToolTip(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
}

QString DataCompareTab::statusText() const
{
    return m_status->text();
}

QString DataCompareTab::summaryText() const
{
    return m_summary->text();
}

QString DataCompareTab::notesText() const
{
    return m_notes->text();
}

QString DataCompareTab::tableText() const
{
    return m_tableInfo->text();
}

void DataCompareTab::start()
{
    refresh();
}

void DataCompareTab::connectBoth(std::function<void()> work, std::function<void()> failed)
{
    QPointer<DataCompareTab> self(this);
    auto state = std::make_shared<QPair<int, bool>>(2, true); // (남은 수, 모두 성공)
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

void DataCompareTab::finishLoading()
{
    m_loading = false;
    m_busy->stop();
    m_refresh->setEnabled(true);
    m_scriptButton->setEnabled(m_loaded && !m_selected.isEmpty());
    updateWhere();
}

void DataCompareTab::setCondition(const QString &name, const QString &condition)
{
    for (auto it = m_conditions.begin(); it != m_conditions.end();) {
        if (it.key().compare(name, Qt::CaseInsensitive) == 0)
            it = m_conditions.erase(it);
        else
            ++it;
    }
    if (!condition.trimmed().isEmpty())
        m_conditions.insert(name, condition.trimmed());
}

QCborMap DataCompareTab::compareParams() const
{
    QCborMap params;
    params.insert(QStringLiteral("schema"), m_sourceSide.schema);
    params.insert(QStringLiteral("targetSchema"), m_targetSide.schema);
    params.insert(QStringLiteral("targetSessionId"), m_target->sessionId());
    params.insert(QStringLiteral("excludeColumns"), QCborArray::fromStringList(m_excludeColumns));
    params.insert(QStringLiteral("maxRows"), m_maxRows);
    QCborMap conditions;
    for (auto it = m_conditions.cbegin(); it != m_conditions.cend(); ++it)
        conditions.insert(it.key(), it.value());
    params.insert(QStringLiteral("conditions"), conditions);
    return params;
}

void DataCompareTab::refresh()
{
    if (m_loading)
        return;
    m_loading = true;
    m_refresh->setEnabled(false);
    m_scriptButton->setEnabled(false);
    updateWhere();
    setStatus(QString());
    m_busy->start(tr("Comparing rows"), QStringLiteral("%1 → %2").arg(m_sourceSide.label(), m_targetSide.label()), true);
    QPointer<DataCompareTab> self(this);
    connectBoth([self] {
        if (self)
            self->compare();
    }, [self] {
        if (!self)
            return;
        self->finishLoading();
        self->m_summary->setText(tr("Could not connect."));
    });
}

void DataCompareTab::compare()
{
    QCborMap params = compareParams();
    params.insert(QStringLiteral("tables"), QCborArray::fromStringList(m_tableNames));
    QPointer<DataCompareTab> self(this);
    m_source->call(QStringLiteral("dataCompare"), params, [self](const QCborMap &result, const EngineError &error) {
        if (!self)
            return;
        if (error.isError()) {
            self->finishLoading();
            self->m_summary->setText(tr("Could not compare the data."));
            self->setStatus(error.message, true);
            return;
        }
        self->m_loading = false;
        self->m_busy->stop();
        self->m_refresh->setEnabled(true);
        // 멈춰도 그때까지 비교한 테이블은 보인다
        self->showResult(result);
        if (result.value(QStringLiteral("cancelled")).toBool())
            self->setStatus(tr("Cancelled"));
    });
}

void DataCompareTab::compareTable(const QString &name, const QString &condition)
{
    if (m_loading || !m_loaded)
        return;
    const QMap<QString, QString> previous = m_conditions;
    setCondition(name, condition);
    m_loading = true;
    m_refresh->setEnabled(false);
    m_scriptButton->setEnabled(false);
    updateWhere();
    setStatus(QString());
    m_busy->start(tr("Comparing rows"), name, true);
    QPointer<DataCompareTab> self(this);
    connectBoth([self, name, previous] {
        if (self)
            self->compareOne(name, previous);
    }, [self, previous] {
        if (!self)
            return;
        self->m_conditions = previous;
        self->finishLoading();
        self->setStatus(tr("Could not connect."), true);
    });
}

void DataCompareTab::compareOne(const QString &name, const QMap<QString, QString> &previous)
{
    QCborMap params = compareParams();
    params.insert(QStringLiteral("tables"), QCborArray{name});
    params.insert(QStringLiteral("firstId"), m_nextId);
    QPointer<DataCompareTab> self(this);
    m_source->call(QStringLiteral("dataCompare"), params, [self, name, previous](const QCborMap &result, const EngineError &error) {
        if (!self)
            return;
        const QCborArray tables = result.value(QStringLiteral("tables")).toArray();
        int index = -1;
        for (int i = 0; i < self->m_tableResults.size(); ++i) {
            if (str(self->m_tableResults.at(i).toMap(), "name").compare(name, Qt::CaseInsensitive) == 0)
                index = i;
        }
        if (error.isError() || tables.isEmpty() || index < 0) {
            // 조건을 받지 않으면(;·괄호) 앞의 조건으로 되돌린다
            self->m_conditions = previous;
            self->finishLoading();
            self->setStatus(error.isError() ? error.message : tr("Could not compare the data."), true);
            return;
        }
        QCborMap fresh = tables.first().toMap();
        fresh.insert(QStringLiteral("order"), self->m_tableResults.at(index).toMap().value(QStringLiteral("order")));
        for (qint64 id : self->rowIds(index))
            self->m_selected.remove(id);
        QCborMap partial;
        partial.insert(QStringLiteral("tables"), QCborArray{fresh});
        self->m_selected.unite(DataSync::defaultSelection(partial));
        self->m_tableResults[index] = fresh;
        self->m_result.insert(QStringLiteral("tables"), self->m_tableResults);
        for (const QCborValue &row : fresh.value(QStringLiteral("rows")).toArray())
            self->m_nextId = std::max(self->m_nextId, row.toMap().value(QStringLiteral("id")).toInteger() + 1);
        self->finishLoading();
        self->rebuildTables(str(fresh, "name"));
        self->updateSummary();
        const qint64 elapsed = num(result, "elapsedMs");
        self->setStatus(tr("Compared %1 in %2 s").arg(str(fresh, "name"), QLocale().toString(elapsed / 1000.0, 'f', 1)));
    });
}

void DataCompareTab::updateWhere()
{
    const int index = m_shownTable;
    const QCborMap table = index >= 0 && index < m_tableResults.size() ? m_tableResults.at(index).toMap() : QCborMap();
    const QString status = str(table, "status");
    const bool can = m_loaded && !m_loading && index >= 0 && status != QLatin1String("sourceMissing") && status != QLatin1String("targetMissing");
    m_where->setEnabled(can);
    m_applyWhere->setEnabled(can);
}

void DataCompareTab::showResult(const QCborMap &result)
{
    m_result = result;
    m_tableResults = result.value(QStringLiteral("tables")).toArray();
    m_loaded = true;
    m_selected = DataSync::defaultSelection(result);
    m_nextId = 0;
    for (const QCborValue &table : std::as_const(m_tableResults)) {
        for (const QCborValue &row : table.toMap().value(QStringLiteral("rows")).toArray())
            m_nextId = std::max(m_nextId, row.toMap().value(QStringLiteral("id")).toInteger() + 1);
    }

    QStringList notes;
    for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
        notes << note.toString();
    m_notes->setText(notes.join(u'\n'));
    m_notes->setVisible(!notes.isEmpty());
    const qint64 elapsed = num(result, "elapsedMs");
    setStatus(elapsed > 0 ? tr("Compared in %1 s").arg(QLocale().toString(elapsed / 1000.0, 'f', 1)) : QString());

    rebuildTables();
    updateSummary();
}

void DataCompareTab::rebuildTables(const QString &keep)
{
    m_updating = true;
    m_tables->clear();
    m_shownTable = -1;
    QTreeWidgetItem *first = nullptr;
    QTreeWidgetItem *firstDifferent = nullptr;
    for (int i = 0; i < m_tableResults.size(); ++i) {
        const QCborMap table = m_tableResults.at(i).toMap();
        const QString status = str(table, "status");
        auto *item = new QTreeWidgetItem(m_tables);
        item->setData(0, kIndexRole, i);
        item->setIcon(0, Icons::get(QStringLiteral("table")));
        item->setText(0, str(table, "name"));
        const QString where = str(table, "where");
        item->setToolTip(0, where.isEmpty() ? str(table, "name") : QStringLiteral("%1\nWHERE %2").arg(str(table, "name"), where));
        // 조건으로 거른 테이블은 결과에 표시한다
        item->setText(1, where.isEmpty() ? statusLabel(status) : tr("%1 (filtered)").arg(statusLabel(status)));
        const QString message = str(table, "message");
        item->setToolTip(1, message.isEmpty() ? (where.isEmpty() ? statusLabel(status) : QStringLiteral("WHERE ") + where) : message);
        item->setText(2, countText(table, "sourceRows"));
        item->setText(3, countText(table, "targetRows"));
        item->setText(4, countText(table, "sourceOnly"));
        item->setText(5, countText(table, "different"));
        item->setText(6, countText(table, "targetOnly"));
        for (int c = 2; c < m_tables->columnCount(); ++c)
            item->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
        if (status == QLatin1String("same")) {
            for (int c = 0; c < m_tables->columnCount(); ++c)
                item->setForeground(c, palette().color(QPalette::PlaceholderText));
        } else if (!compared(status)) {
            item->setForeground(1, Theme::warningTextColor());
        }
        Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (!table.value(QStringLiteral("rows")).toArray().isEmpty())
            flags |= Qt::ItemIsUserCheckable;
        item->setFlags(flags);
        if (!first)
            first = item;
        if (!firstDifferent && status == QLatin1String("different"))
            firstDifferent = item;
    }
    m_updating = false;
    m_tables->resizeColumnToContents(0);
    m_tables->setColumnWidth(0, qBound(120, m_tables->columnWidth(0) + 8, 280));
    updateChecks();
    if (!keep.isEmpty()) {
        for (int i = 0; i < m_tables->topLevelItemCount(); ++i) {
            if (m_tables->topLevelItem(i)->text(0).compare(keep, Qt::CaseInsensitive) == 0) {
                m_tables->setCurrentItem(m_tables->topLevelItem(i));
                return;
            }
        }
    }
    if (QTreeWidgetItem *pick = firstDifferent ? firstDifferent : first)
        m_tables->setCurrentItem(pick);
    else
        showTable(-1);
}

QList<qint64> DataCompareTab::rowIds(int index) const
{
    QList<qint64> ids;
    if (index < 0 || index >= m_tableResults.size())
        return ids;
    for (const QCborValue &row : m_tableResults.at(index).toMap().value(QStringLiteral("rows")).toArray())
        ids << row.toMap().value(QStringLiteral("id")).toInteger();
    return ids;
}

int DataCompareTab::currentTable() const
{
    QTreeWidgetItem *item = m_tables->currentItem();
    return item ? item->data(0, kIndexRole).toInt() : -1;
}

void DataCompareTab::selectTable(const QString &name)
{
    for (int i = 0; i < m_tables->topLevelItemCount(); ++i) {
        if (m_tables->topLevelItem(i)->text(0).compare(name, Qt::CaseInsensitive) == 0) {
            m_tables->setCurrentItem(m_tables->topLevelItem(i));
            return;
        }
    }
}

void DataCompareTab::setRowFilter(RowFilter filter)
{
    m_filter->setCurrentIndex(m_filter->findData(int(filter)));
    fillRows();
}

void DataCompareTab::showTable(int index)
{
    m_shownTable = index;
    m_detail->clear();
    updateWhere();
    if (index < 0 || index >= m_tableResults.size()) {
        m_where->clear();
        m_tableInfo->setText(m_tableResults.isEmpty() && m_loaded ? tr("No tables to compare.") : QString());
        m_rows->clear();
        m_rows->setColumnCount(1);
        m_rows->setHeaderLabels({tr("Change")});
        return;
    }
    const QCborMap table = m_tableResults.at(index).toMap();
    const QString status = str(table, "status");
    QString where = str(table, "where");
    if (where.isEmpty()) {
        for (auto it = m_conditions.cbegin(); it != m_conditions.cend(); ++it) {
            if (it.key().compare(str(table, "name"), Qt::CaseInsensitive) == 0)
                where = it.value();
        }
    }
    m_where->setText(where);

    // 키·컬럼 정보와 알릴 것
    QStringList lines;
    const QString message = str(table, "message");
    if (!message.isEmpty())
        lines << message;
    if (table.value(QStringLiteral("matchAll")).toBool())
        lines << tr("No key: rows are matched by all their columns. A changed row shows as a Delete and an Insert "
                    "(select both), and each DELETE removes one row.");
    auto names = [&](const char *key) {
        QStringList list;
        for (const QCborValue &value : table.value(QLatin1String(key)).toArray())
            list << (value.isMap() ? value.toMap().value(QStringLiteral("name")).toString() : value.toString());
        return list;
    };
    QStringList facts;
    const QStringList key = names("key");
    if (!key.isEmpty())
        facts << tr("Key: %1").arg(key.join(QStringLiteral(", ")));
    QStringList skipped;
    for (const QCborValue &value : table.value(QStringLiteral("skippedColumns")).toArray()) {
        const QCborMap column = value.toMap();
        const QString reason = str(column, "reason") == QLatin1String("generated") ? tr("generated") : tr("type not supported");
        skipped << QStringLiteral("%1 (%2)").arg(str(column, "name"), reason);
    }
    if (!skipped.isEmpty())
        facts << tr("Not compared: %1").arg(skipped.join(QStringLiteral(", ")));
    if (const QStringList excluded = names("excludedColumns"); !excluded.isEmpty())
        facts << tr("Left out: %1").arg(excluded.join(QStringLiteral(", ")));
    if (const QStringList unmatched = names("unmatchedColumns"); !unmatched.isEmpty())
        facts << tr("Not compared without a key (cannot be sorted): %1").arg(unmatched.join(QStringLiteral(", ")));
    if (const QStringList only = names("sourceOnlyColumns"); !only.isEmpty())
        facts << tr("Columns only in source: %1").arg(only.join(QStringLiteral(", ")));
    if (const QStringList only = names("targetOnlyColumns"); !only.isEmpty())
        facts << tr("Columns only in target: %1").arg(only.join(QStringLiteral(", ")));
    if (!facts.isEmpty())
        lines << facts.join(QStringLiteral(" · "));
    for (const QCborValue &warning : table.value(QStringLiteral("warnings")).toArray())
        lines << tr("Warning: %1").arg(warning.toString());
    if (status == QLatin1String("same"))
        lines << tr("All %1 rows are the same.").arg(QLocale().toString(num(table, "same")));
    m_tableInfo->setText(lines.join(u'\n'));
    const bool warn = !compared(status) || !table.value(QStringLiteral("warnings")).toArray().isEmpty();
    m_tableInfo->setStyleSheet(warn ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());

    QStringList headers{tr("Change")};
    for (const QCborValue &value : table.value(QStringLiteral("columns")).toArray())
        headers << value.toMap().value(QStringLiteral("name")).toString();
    // setHeaderLabels는 컬럼 수를 늘리기만 한다: 컬럼이 적은 테이블로 바꾸면 앞 테이블의 머리글이 남는다
    m_rows->setColumnCount(int(headers.size()));
    m_rows->setHeaderLabels(headers);
    fillRows();
}

void DataCompareTab::fillRows()
{
    m_updating = true;
    m_rows->clear();
    m_detail->clear();
    const int index = m_shownTable;
    if (index < 0 || index >= m_tableResults.size()) {
        m_updating = false;
        return;
    }
    const QCborMap table = m_tableResults.at(index).toMap();
    const QCborArray columns = table.value(QStringLiteral("columns")).toArray();
    const auto filter = RowFilter(m_filter->currentData().toInt());
    const QHash<RowFilter, QString> wanted = {
        {RowFilter::Insert, QStringLiteral("insert")}, {RowFilter::Update, QStringLiteral("update")}, {RowFilter::Delete, QStringLiteral("delete")}};
    QList<QTreeWidgetItem *> items;
    for (const QCborValue &value : table.value(QStringLiteral("rows")).toArray()) {
        const QCborMap row = value.toMap();
        const QString change = str(row, "change");
        if (filter != RowFilter::All && wanted.value(filter) != change)
            continue;
        auto *item = new QTreeWidgetItem;
        const qint64 id = num(row, "id");
        item->setData(0, kIndexRole, id);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(0, m_selected.contains(id) ? Qt::Checked : Qt::Unchecked);
        item->setText(0, changeLabel(change));
        const QString warning = str(row, "warning");
        item->setToolTip(0, warning.isEmpty() ? changeTip(change) : warning);
        if (!warning.isEmpty())
            item->setForeground(0, Theme::warningTextColor());
        const QCborArray values = (change == QLatin1String("delete") ? row.value(QStringLiteral("target")) : row.value(QStringLiteral("source"))).toArray();
        const QCborArray target = row.value(QStringLiteral("target")).toArray();
        QSet<int> changed;
        for (const QCborValue &c : row.value(QStringLiteral("changed")).toArray())
            changed.insert(int(c.toInteger()));
        const QColor rowColor = changeColor(change);
        for (int c = 0; c < columns.size(); ++c) {
            setValue(item, c + 1, values.at(c));
            if (changed.contains(c)) {
                item->setBackground(c + 1, Theme::editedCellColor());
                const QCborValue old = target.at(c);
                item->setToolTip(c + 1, tr("Source: %1\nTarget: %2")
                                            .arg(values.at(c).isNull() ? QStringLiteral("NULL") : values.at(c).toString().left(500),
                                                 old.isNull() ? QStringLiteral("NULL") : old.toString().left(500)));
            } else if (rowColor.isValid()) {
                item->setBackground(c + 1, rowColor);
            }
        }
        if (rowColor.isValid())
            item->setBackground(0, rowColor);
        items << item;
    }
    m_rows->addTopLevelItems(items);
    m_updating = false;
    for (int c = 0; c < m_rows->columnCount(); ++c) {
        m_rows->resizeColumnToContents(c);
        if (m_rows->columnWidth(c) > 320)
            m_rows->setColumnWidth(c, 320);
    }
    if (!items.isEmpty())
        m_rows->setCurrentItem(items.first());
}

void DataCompareTab::showRow(QTreeWidgetItem *item)
{
    m_detail->clear();
    const int index = m_shownTable;
    if (!item || index < 0 || index >= m_tableResults.size())
        return;
    const QCborMap table = m_tableResults.at(index).toMap();
    const qint64 id = item->data(0, kIndexRole).toLongLong();
    QCborMap row;
    for (const QCborValue &value : table.value(QStringLiteral("rows")).toArray()) {
        if (value.toMap().value(QStringLiteral("id")).toInteger() == id) {
            row = value.toMap();
            break;
        }
    }
    const QCborArray columns = table.value(QStringLiteral("columns")).toArray();
    const QCborValue source = row.value(QStringLiteral("source"));
    const QCborValue target = row.value(QStringLiteral("target"));
    QSet<int> changed;
    for (const QCborValue &c : row.value(QStringLiteral("changed")).toArray())
        changed.insert(int(c.toInteger()));
    for (int c = 0; c < columns.size(); ++c) {
        const QCborMap column = columns.at(c).toMap();
        auto *line = new QTreeWidgetItem(m_detail);
        QString name = str(column, "name");
        if (column.value(QStringLiteral("key")).toBool())
            name += QStringLiteral(" 🔑");
        line->setText(0, name);
        line->setToolTip(0, str(column, "type"));
        if (source.isArray())
            setValue(line, 1, source.toArray().at(c));
        if (target.isArray())
            setValue(line, 2, target.toArray().at(c));
        if (changed.contains(c)) {
            QFont font = line->font(0);
            font.setBold(true);
            line->setFont(0, font);
            line->setBackground(1, Theme::editedCellColor());
            line->setBackground(2, Theme::editedCellColor());
        }
    }
}

void DataCompareTab::updateChecks()
{
    m_updating = true;
    for (int i = 0; i < m_tables->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = m_tables->topLevelItem(i);
        if (!(item->flags() & Qt::ItemIsUserCheckable))
            continue;
        const QList<qint64> ids = rowIds(item->data(0, kIndexRole).toInt());
        int on = 0;
        for (qint64 id : ids)
            on += m_selected.contains(id) ? 1 : 0;
        item->setCheckState(0, on == 0 ? Qt::Unchecked : on == ids.size() ? Qt::Checked : Qt::PartiallyChecked);
    }
    for (int i = 0; i < m_rows->topLevelItemCount(); ++i) {
        QTreeWidgetItem *item = m_rows->topLevelItem(i);
        item->setCheckState(0, m_selected.contains(item->data(0, kIndexRole).toLongLong()) ? Qt::Checked : Qt::Unchecked);
    }
    m_updating = false;
}

void DataCompareTab::updateSummary()
{
    int different = 0;
    int same = 0;
    int skipped = 0;
    for (const QCborValue &value : std::as_const(m_tableResults)) {
        const QString status = str(value.toMap(), "status");
        if (status == QLatin1String("different"))
            ++different;
        else if (status == QLatin1String("same"))
            ++same;
        else
            ++skipped;
    }
    QString text = tr("%1 table(s) different · %2 same").arg(different).arg(same);
    if (skipped > 0)
        text += QStringLiteral(" · ") + tr("%1 not compared").arg(skipped);
    text += QStringLiteral(" · ") + tr("%1 row(s) selected").arg(m_selected.size());
    m_summary->setText(text);
    m_scriptButton->setEnabled(m_loaded && !m_loading && !m_selected.isEmpty());
}

void DataCompareTab::onTableItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updating || column != 0 || !(item->flags() & Qt::ItemIsUserCheckable))
        return;
    const bool on = item->checkState(0) != Qt::Unchecked;
    for (qint64 id : rowIds(item->data(0, kIndexRole).toInt())) {
        if (on)
            m_selected.insert(id);
        else
            m_selected.remove(id);
    }
    updateChecks();
    updateSummary();
}

void DataCompareTab::onRowItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updating || column != 0)
        return;
    setRowSelected(item->data(0, kIndexRole).toLongLong(), item->checkState(0) == Qt::Checked);
}

void DataCompareTab::setRowSelected(qint64 id, bool selected)
{
    if (selected)
        m_selected.insert(id);
    else
        m_selected.remove(id);
    updateChecks();
    updateSummary();
}

void DataCompareTab::setTableSelected(const QString &name, bool selected)
{
    for (int i = 0; i < m_tableResults.size(); ++i) {
        if (str(m_tableResults.at(i).toMap(), "name").compare(name, Qt::CaseInsensitive) != 0)
            continue;
        for (qint64 id : rowIds(i)) {
            if (selected)
                m_selected.insert(id);
            else
                m_selected.remove(id);
        }
    }
    updateChecks();
    updateSummary();
}

QString DataCompareTab::script() const
{
    DataSync::Header header;
    header.source = m_sourceSide.label();
    header.target = m_targetSide.label();
    header.generatedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
    return DataSync::script(m_result, m_selected, header);
}

void DataCompareTab::openScript()
{
    if (!m_loaded || m_selected.isEmpty())
        return;
    emit openSqlRequested(script(), tr("Data Sync %1").arg(m_targetSide.schema), m_targetSide.connectionId, m_targetSide.database);
}
