#include "StatisticsTab.h"
#include "QuerySession.h"
#include "Theme.h"
#include "core/SqlIdentifiers.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

enum Column { NameColumn, RowsColumn, SizeColumn, AnalyzedColumn, ChangedColumn, PercentColumn, StaleColumn, PartitionsColumn, NoteColumn };

QString str(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toString();
}

QString oracleString(const QString &name)
{
    // DBMS_STATS는 따옴표 없는 이름을 대문자로 바꾼다: 대소문자가 섞인 이름은 "이름"으로
    return u'\'' + SqlIdentifiers::quote(name, SqlDialect::Oracle).replace(u'\'', QLatin1String("''")) + u'\'';
}

} // namespace

QString StatisticsTab::staleText(const QCborMap &table, QString *tip)
{
    if (!table.value(QStringLiteral("stale")).toBool()) {
        if (tip)
            tip->clear();
        return QString();
    }
    const QString reason = str(table, "staleReason");
    QString text = tr("Stale");
    QString why;
    if (reason == u"never") {
        text = tr("Never gathered");
        why = tr("Statistics were never gathered for this table.");
    } else if (reason == u"modified") {
        why = tr("%1% of the rows changed since the statistics were gathered.").arg(table.value(QStringLiteral("changedPercent")).toDouble());
    } else if (reason == u"truncated") {
        why = tr("The table was truncated since the statistics were gathered.");
    } else {
        why = tr("The database marks these statistics as stale (more than 10% of the rows changed).");
    }
    if (tip)
        *tip = why;
    return text;
}

QString StatisticsTab::gatherScript(DbType type, const QString &schema, const QList<QCborMap> &tables, bool wholeSchema)
{
    QStringList lines{tr("-- Gathering statistics reads the whole table and can change execution plans: run it when the load is low.")};
    if (type == DbType::Oracle || type == DbType::Tibero) {
        if (wholeSchema) {
            lines << QStringLiteral("BEGIN\n  DBMS_STATS.GATHER_SCHEMA_STATS(ownname => %1);\nEND;\n/").arg(oracleString(schema));
        } else {
            for (const QCborMap &table : tables) {
                const bool locked = table.value(QStringLiteral("locked")).toBool();
                if (locked)
                    lines << tr("-- The statistics of %1 are locked: force => TRUE gathers them anyway.").arg(str(table, "name"));
                lines << QStringLiteral("BEGIN\n  DBMS_STATS.GATHER_TABLE_STATS(ownname => %1, tabname => %2, cascade => TRUE%3);\nEND;\n/")
                             .arg(oracleString(schema), oracleString(str(table, "name")), locked ? QStringLiteral(", force => TRUE") : QString());
            }
        }
    } else if (type == DbType::PostgreSQL) {
        for (const QCborMap &table : tables)
            lines << QStringLiteral("ANALYZE %1;").arg(SqlIdentifiers::qualified(schema, str(table, "name"), SqlDialect::PostgreSql));
    } else {
        const SqlDialect dialect = sqlDialectFor(type);
        QStringList names;
        for (const QCborMap &table : tables)
            names << SqlIdentifiers::qualified(schema, str(table, "name"), dialect);
        for (int i = 0; i < names.size(); i += 20)
            lines << QStringLiteral("ANALYZE TABLE %1;").arg(names.mid(i, 20).join(QLatin1String(", ")));
    }
    return lines.join(u'\n') + u'\n';
}

StatisticsTab::StatisticsTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent)
    : DbToolTab(engine, profile, parent)
    , m_schema(schema)
{
    setObjectName(QStringLiteral("statisticsTab"));
    m_schemaBox = new QComboBox(this);
    m_schemaBox->setObjectName(QStringLiteral("statisticsSchema"));
    m_schemaBox->setMinimumContentsLength(18);
    m_schemaBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    if (!m_schema.isEmpty())
        m_schemaBox->addItem(m_schema, m_schema);
    connect(m_schemaBox, &QComboBox::activated, this, [this](int index) { setSchema(m_schemaBox->itemData(index).toString()); });
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("statisticsFilter"));
    m_filter->setPlaceholderText(tr("Filter tables"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, &StatisticsTab::applyFilter);
    m_staleOnly = new QCheckBox(tr("Stale only"), this);
    m_staleOnly->setObjectName(QStringLiteral("statisticsStaleOnly"));
    m_staleOnly->setToolTip(tr("Only the tables whose statistics were never gathered or are out of date"));
    connect(m_staleOnly, &QCheckBox::toggled, this, &StatisticsTab::applyFilter);
    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read the statistics again (F5)"));
    m_refresh->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_refresh, &QPushButton::clicked, this, &StatisticsTab::refresh);
    statusLabel()->setObjectName(QStringLiteral("statisticsStatus"));

    auto *header = new QHBoxLayout;
    header->addWidget(new QLabel(tr("Schema:"), this));
    header->addWidget(m_schemaBox);
    header->addWidget(m_filter, 1);
    header->addWidget(m_staleOnly);
    header->addWidget(m_refresh);

    m_table = makeTable({tr("Table"), tr("Rows"), tr("Size"), tr("Last Gathered"), tr("Changed Rows"), tr("Changed %"), tr("Stale"),
                         tr("Partitions"), tr("Note")},
                        QStringLiteral("statisticsTables"), this);
    m_table->horizontalHeaderItem(RowsColumn)->setToolTip(tr("Rows when the statistics were gathered (an estimate on some databases)"));
    m_table->horizontalHeaderItem(ChangedColumn)->setToolTip(tr("Rows inserted, updated and deleted since the statistics were gathered"));
    m_table->horizontalHeader()->setSortIndicator(NameColumn, Qt::AscendingOrder);
    m_table->setColumnWidth(NameColumn, 220);
    m_table->setColumnWidth(AnalyzedColumn, 140);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, &StatisticsTab::loadDetails);

    m_indexSpecs = {{"name", tr("Index"), Spec::Text},
                    {"columns", tr("Columns"), Spec::Text},
                    {"unique", tr("Unique"), Spec::Flag},
                    {"indexType", tr("Type"), Spec::Text},
                    {"rows", tr("Rows"), Spec::Number},
                    {"distinctKeys", tr("Distinct Keys"), Spec::Number},
                    {"levels", tr("Levels"), Spec::Number},
                    {"leafBlocks", tr("Leaf Blocks"), Spec::Number},
                    {"pages", tr("Pages"), Spec::Number},
                    {"clusteringFactor", tr("Clustering Factor"), Spec::Number},
                    {"bytes", tr("Size"), Spec::Bytes},
                    {"scans", tr("Scans"), Spec::Number},
                    {"tuplesRead", tr("Rows Read"), Spec::Number},
                    {"sampleSize", tr("Sample"), Spec::Number},
                    {"lastAnalyzed", tr("Last Gathered"), Spec::Text},
                    {"stale", tr("Stale"), Spec::Flag},
                    {"locked", tr("Locked"), Spec::Flag}};
    m_columnSpecs = {{"name", tr("Column"), Spec::Text},
                     {"dataType", tr("Type"), Spec::Text},
                     {"distinct", tr("Distinct"), Spec::Number},
                     {"nulls", tr("Nulls"), Spec::Number},
                     {"nullFraction", tr("Null %"), Spec::Percent, 1},
                     {"density", tr("Density"), Spec::Decimal, 6},
                     {"avgLength", tr("Avg Length"), Spec::Number},
                     {"histogram", tr("Histogram"), Spec::Text},
                     {"buckets", tr("Buckets"), Spec::Number},
                     {"correlation", tr("Correlation"), Spec::Decimal, 3},
                     {"sampleSize", tr("Sample"), Spec::Number},
                     {"lastAnalyzed", tr("Last Gathered"), Spec::Text}};
    m_partitionSpecs = {{"name", tr("Partition"), Spec::Text},
                        {"parent", tr("Parent"), Spec::Text},
                        {"rows", tr("Rows"), Spec::Number},
                        {"blocks", tr("Blocks"), Spec::Number},
                        {"sampleSize", tr("Sample"), Spec::Number},
                        {"lastAnalyzed", tr("Last Gathered"), Spec::Text},
                        {"stale", tr("Stale"), Spec::Flag},
                        {"locked", tr("Locked"), Spec::Flag}};
    auto headers = [](const QList<Spec> &specs) {
        QStringList list;
        for (const Spec &spec : specs)
            list << spec.header;
        return list;
    };
    m_indexes = makeTable(headers(m_indexSpecs), QStringLiteral("statisticsIndexes"), this);
    m_columns = makeTable(headers(m_columnSpecs), QStringLiteral("statisticsColumns"), this);
    m_partitions = makeTable(headers(m_partitionSpecs), QStringLiteral("statisticsPartitions"), this);
    m_columns->setSortingEnabled(false); // 컬럼 순서 그대로
    m_partitions->setSortingEnabled(false);
    m_detailTabs = new QTabWidget(this);
    m_detailTabs->setObjectName(QStringLiteral("statisticsDetailTabs"));
    m_detailTabs->addTab(m_indexes, tr("Indexes"));
    m_detailTabs->addTab(m_columns, tr("Columns"));
    m_detailTabs->addTab(m_partitions, tr("Partitions"));
    m_detailTitle = new QLabel(tr("Choose a table to see the statistics of its indexes and columns."), this);
    m_detailTitle->setObjectName(QStringLiteral("statisticsDetailTitle"));
    auto *detailPage = new QWidget(this);
    auto *detailLayout = new QVBoxLayout(detailPage);
    detailLayout->setContentsMargins(0, 4, 0, 0);
    detailLayout->addWidget(m_detailTitle);
    detailLayout->addWidget(m_detailTabs, 1);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(m_table);
    splitter->addWidget(detailPage);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setChildrenCollapsible(false);

    m_script = new QToolButton(this);
    m_script->setObjectName(QStringLiteral("statisticsScript"));
    m_script->setText(tr("Gather Script"));
    m_script->setToolTip(tr("Open statements that gather statistics in a query tab (they are not run)"));
    m_script->setPopupMode(QToolButton::MenuButtonPopup);
    auto *menu = new QMenu(m_script);
    menu->addAction(tr("Selected Tables"), this, [this] { openGatherScript(Scope::Selected); });
    menu->addAction(tr("Stale Tables"), this, [this] { openGatherScript(Scope::Stale); });
    menu->addAction(tr("Whole Schema"), this, [this] { openGatherScript(Scope::Schema); });
    m_script->setMenu(menu);
    connect(m_script, &QToolButton::clicked, this, [this] { openGatherScript(Scope::Selected); });

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_script);
    buttons->addSpacing(12);
    buttons->addWidget(statusLabel(), 1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    layout->addLayout(buttons);
}

void StatisticsTab::start(const ConnectSpec &spec)
{
    startSession(spec);
    loadSchemas();
    loadTables();
}

void StatisticsTab::refresh()
{
    m_keep = selectedName();
    loadTables();
}

void StatisticsTab::setSchema(const QString &schema)
{
    if (schema.isEmpty())
        return;
    m_schema = schema;
    int index = m_schemaBox->findData(schema);
    if (index < 0) {
        m_schemaBox->addItem(schema, schema);
        index = m_schemaBox->count() - 1;
    }
    m_schemaBox->setCurrentIndex(index);
    m_keep.clear();
    loadTables();
}

void StatisticsTab::loadSchemas()
{
    QPointer<StatisticsTab> self(this);
    call(QStringLiteral("metaSchemas"), {}, [self](const QCborMap &result) {
        if (!self)
            return;
        QSignalBlocker block(self->m_schemaBox);
        self->m_schemaBox->clear();
        for (const QCborValue &name : result.value(QStringLiteral("names")).toArray())
            self->m_schemaBox->addItem(name.toString(), name.toString());
        int index = self->m_schemaBox->findData(self->m_schema);
        if (index < 0 && !self->m_schema.isEmpty()) {
            self->m_schemaBox->addItem(self->m_schema, self->m_schema);
            index = self->m_schemaBox->count() - 1;
        }
        self->m_schemaBox->setCurrentIndex(index);
    });
}

void StatisticsTab::loadTables()
{
    if (!isStarted() || m_schema.isEmpty() || m_loading)
        return;
    m_loading = true;
    setStatus(tr("Reading statistics of %1...").arg(m_schema));
    QPointer<StatisticsTab> self(this);
    const QString schema = m_schema;
    call(
        QStringLiteral("statsTables"), QCborMap{{QStringLiteral("schema"), schema}},
        [self, schema](const QCborMap &result) {
            if (!self)
                return;
            self->m_loading = false;
            if (schema != self->m_schema) {
                self->loadTables();
                return;
            }
            self->m_tables = result.value(QStringLiteral("tables")).toArray();
            self->m_dictionary = result.value(QStringLiteral("dictionary")).toString();
            QStringList notes;
            for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
                notes << note.toString();
            self->setNotes(notes);
            self->m_loaded = true;
            self->showTables();
            emit self->loaded();
        },
        [self](const EngineError &) {
            if (self)
                self->m_loading = false;
        });
}

void StatisticsTab::showTables()
{
    const QColor warning = Theme::warningTextColor();
    bool partitions = false;
    bool changed = false;
    fill(m_table, int(m_tables.size()), [&](int r) {
        const QCborMap t = m_tables.at(r).toMap();
        auto *name = textItem(str(t, "name"));
        name->setData(Qt::UserRole, r);
        QString tip;
        const QString stale = staleText(t, &tip);
        auto *staleItem = textItem(stale, tip);
        if (!stale.isEmpty()) {
            name->setForeground(warning);
            staleItem->setForeground(warning);
        }
        QStringList notes;
        if (t.value(QStringLiteral("locked")).toBool())
            notes << tr("locked");
        if (t.value(QStringLiteral("temporary")).toBool())
            notes << tr("temporary");
        const QString kind = str(t, "kind");
        if (kind == u"partitioned")
            notes << tr("partitioned");
        else if (kind == u"materialized view")
            notes << tr("materialized view");
        if (t.value(QStringLiteral("partition")).toBool())
            notes << tr("partition");
        if (!str(t, "engine").isEmpty() && str(t, "engine").compare(QLatin1String("InnoDB"), Qt::CaseInsensitive) != 0)
            notes << str(t, "engine");
        if (t.value(QStringLiteral("deadRows")).toInteger() > 0)
            notes << tr("%1 dead rows").arg(QLocale().toString(t.value(QStringLiteral("deadRows")).toInteger()));
        if (!str(t, "lastManual").isEmpty() || !str(t, "lastAuto").isEmpty())
            name->setToolTip(tr("%1\nLast ANALYZE: %2\nLast automatic analyze: %3")
                                 .arg(str(t, "name"), str(t, "lastManual").isEmpty() ? tr("never") : str(t, "lastManual"),
                                      str(t, "lastAuto").isEmpty() ? tr("never") : str(t, "lastAuto")));
        m_table->setItem(r, NameColumn, name);
        m_table->setItem(r, RowsColumn, numberItem(t.value(QStringLiteral("rows"))));
        m_table->setItem(r, SizeColumn, bytesItem(t.value(QStringLiteral("bytes"))));
        m_table->setItem(r, AnalyzedColumn, textItem(str(t, "lastAnalyzed")));
        m_table->setItem(r, ChangedColumn, numberItem(t.value(QStringLiteral("modifications"))));
        m_table->setItem(r, PercentColumn, numberItem(t.value(QStringLiteral("changedPercent")), 1));
        m_table->setItem(r, StaleColumn, staleItem);
        QCborValue count = t.value(QStringLiteral("partitions"));
        auto *partitionItem = numberItem(count);
        if (t.value(QStringLiteral("stalePartitions")).toInteger() > 0) {
            partitionItem->setToolTip(tr("%n stale partition(s)", nullptr, int(t.value(QStringLiteral("stalePartitions")).toInteger())));
            partitionItem->setForeground(warning);
        }
        m_table->setItem(r, PartitionsColumn, partitionItem);
        m_table->setItem(r, NoteColumn, textItem(notes.join(QLatin1String(", "))));
        partitions = partitions || (!count.isNull() && !count.isUndefined() && count.toInteger() > 0);
        changed = changed || !t.value(QStringLiteral("modifications")).isNull();
    });
    m_table->setColumnHidden(PartitionsColumn, !partitions);
    m_table->setColumnHidden(ChangedColumn, !changed);
    m_table->setColumnHidden(PercentColumn, !changed);
    applyFilter();
    if (!m_keep.isEmpty() && selectTable(m_keep))
        return;
    m_keep.clear();
}

void StatisticsTab::applyFilter()
{
    const QString text = m_filter->text().trimmed();
    const bool staleOnly = m_staleOnly->isChecked();
    for (int r = 0; r < m_table->rowCount(); ++r) {
        bool show = text.isEmpty() || m_table->item(r, NameColumn)->text().contains(text, Qt::CaseInsensitive);
        if (show && staleOnly)
            show = !m_table->item(r, StaleColumn)->text().isEmpty();
        m_table->setRowHidden(r, !show);
    }
    updateStatus();
}

int StatisticsTab::visibleRows() const
{
    int count = 0;
    for (int r = 0; r < m_table->rowCount(); ++r)
        count += m_table->isRowHidden(r) ? 0 : 1;
    return count;
}

void StatisticsTab::updateStatus()
{
    if (!m_loaded)
        return;
    int stale = 0;
    for (const QCborValue &value : std::as_const(m_tables))
        stale += value.toMap().value(QStringLiteral("stale")).toBool();
    QString text = tr("%n table(s)", nullptr, int(m_tables.size())) + u", " + tr("%n stale", nullptr, stale);
    if (!m_dictionary.isEmpty())
        text += QStringLiteral(" (%1)").arg(m_dictionary);
    setStatus(text);
}

QString StatisticsTab::selectedName() const
{
    const QList<QCborMap> tables = selectedTables();
    return tables.isEmpty() ? QString() : str(tables.first(), "name");
}

QList<QCborMap> StatisticsTab::selectedTables() const
{
    QList<QCborMap> tables;
    for (const QModelIndex &index : m_table->selectionModel()->selectedRows(NameColumn)) {
        if (!m_table->isRowHidden(index.row()))
            tables << m_tables.at(m_table->item(index.row(), NameColumn)->data(Qt::UserRole).toInt()).toMap();
    }
    return tables;
}

bool StatisticsTab::selectTable(const QString &name)
{
    m_keep = name;
    for (int r = 0; r < m_table->rowCount(); ++r) {
        if (m_table->item(r, NameColumn)->text().compare(name, Qt::CaseInsensitive) == 0) {
            m_table->setRowHidden(r, false);
            m_table->selectRow(r);
            m_table->scrollToItem(m_table->item(r, NameColumn));
            m_keep.clear();
            return true;
        }
    }
    return false;
}

void StatisticsTab::setFilter(const QString &text)
{
    m_filter->setText(text);
}

void StatisticsTab::setStaleOnly(bool on)
{
    m_staleOnly->setChecked(on);
}

void StatisticsTab::loadDetails()
{
    const QString name = selectedName();
    if (name.isEmpty() || name == m_detailTable)
        return;
    m_detailTable = name;
    m_detailLoaded = false;
    const int serial = ++m_detailSerial;
    m_detailTitle->setText(tr("Reading the statistics of %1...").arg(name));
    QPointer<StatisticsTab> self(this);
    call(QStringLiteral("statsDetails"), QCborMap{{QStringLiteral("schema"), m_schema}, {QStringLiteral("table"), name}},
         [self, serial, name](const QCborMap &result) {
             if (!self || serial != self->m_detailSerial)
                 return;
             self->m_details = result;
             const QCborArray indexes = result.value(QStringLiteral("indexes")).toArray();
             const QCborArray columns = result.value(QStringLiteral("columns")).toArray();
             const QCborArray partitions = result.value(QStringLiteral("partitions")).toArray();
             self->showDetails(self->m_indexes, indexes, self->m_indexSpecs);
             self->showDetails(self->m_columns, columns, self->m_columnSpecs);
             self->showDetails(self->m_partitions, partitions, self->m_partitionSpecs);
             self->m_detailTabs->setTabText(0, tr("Indexes (%1)").arg(indexes.size()));
             self->m_detailTabs->setTabText(1, tr("Columns (%1)").arg(columns.size()));
             self->m_detailTabs->setTabText(2, tr("Partitions (%1)").arg(partitions.size()));
             self->m_detailTabs->setTabVisible(2, !partitions.isEmpty());
             QStringList notes;
             for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
                 notes << note.toString();
             self->m_detailTitle->setText(notes.isEmpty() ? tr("Statistics of %1").arg(name)
                                                          : tr("Statistics of %1 (%2)").arg(name, notes.join(u' ')));
             self->m_detailLoaded = true;
             emit self->detailLoaded(name);
         });
}

void StatisticsTab::showDetails(QTableWidget *table, const QCborArray &rows, const QList<Spec> &specs)
{
    const QColor warning = Theme::warningTextColor();
    QList<bool> used(specs.size(), false);
    fill(table, int(rows.size()), [&](int r) {
        const QCborMap row = rows.at(r).toMap();
        for (int c = 0; c < specs.size(); ++c) {
            const Spec &spec = specs.at(c);
            const QCborValue value = row.value(QLatin1String(spec.key));
            QTableWidgetItem *item = nullptr;
            switch (spec.kind) {
            case Spec::Number:
                item = numberItem(value);
                break;
            case Spec::Decimal:
                item = numberItem(value, spec.decimals);
                break;
            case Spec::Percent:
                item = numberItem(value.isDouble() || value.isInteger() ? QCborValue(value.toDouble() * 100) : value, spec.decimals);
                break;
            case Spec::Bytes:
                item = bytesItem(value);
                break;
            case Spec::Flag:
                item = textItem(value.toBool() ? tr("Yes") : QString());
                if (value.toBool() && QLatin1String(spec.key) == QLatin1String("stale"))
                    item->setForeground(warning);
                break;
            case Spec::Text:
                item = textItem(value.isNull() || value.isUndefined() ? QString() : value.toVariant().toString());
                break;
            }
            if (spec.kind == Spec::Flag ? value.toBool() : !(value.isNull() || value.isUndefined()))
                used[c] = true;
            table->setItem(r, c, item);
        }
    });
    for (int c = 0; c < specs.size(); ++c)
        table->setColumnHidden(c, c > 0 && !used.at(c));
    table->resizeColumnsToContents();
}

void StatisticsTab::openGatherScript(Scope scope)
{
    QList<QCborMap> tables;
    if (scope == Scope::Selected) {
        tables = selectedTables();
    } else {
        for (const QCborValue &value : std::as_const(m_tables)) {
            const QCborMap t = value.toMap();
            if (scope == Scope::Schema || t.value(QStringLiteral("stale")).toBool())
                tables << t;
        }
    }
    // 분할 테이블의 파티션은 부모를 모을 때 함께 모인다 (PostgreSQL)
    if (scope != Scope::Selected)
        tables.erase(std::remove_if(tables.begin(), tables.end(), [](const QCborMap &t) { return t.value(QStringLiteral("partition")).toBool(); }),
                     tables.end());
    if (tables.isEmpty() && scope != Scope::Schema) {
        setStatus(scope == Scope::Stale ? tr("No stale statistics in %1.").arg(m_schema) : tr("Choose the tables to gather statistics for."),
                  scope != Scope::Stale);
        return;
    }
    const QString sql = gatherScript(profile().type, m_schema, tables, scope == Scope::Schema);
    emit openSqlRequested(sql, tr("Gather Statistics: %1").arg(tables.size() == 1 && scope != Scope::Schema ? str(tables.first(), "name") : m_schema));
}
