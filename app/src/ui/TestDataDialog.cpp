#include "TestDataDialog.h"

#include "QuerySession.h"
#include "Theme.h"

#include <QComboBox>
#include <QDate>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace {

const QString kGenerators[] = {
    QStringLiteral("default"), QStringLiteral("null"),      QStringLiteral("fixed"),    QStringLiteral("sequence"),
    QStringLiteral("number"),  QStringLiteral("text"),      QStringLiteral("pattern"),  QStringLiteral("list"),
    QStringLiteral("boolean"), QStringLiteral("date"),      QStringLiteral("uuid"),     QStringLiteral("name"),
    QStringLiteral("firstName"), QStringLiteral("lastName"), QStringLiteral("email"),   QStringLiteral("phone"),
    QStringLiteral("address"), QStringLiteral("city"),      QStringLiteral("zip"),      QStringLiteral("company"),
    QStringLiteral("url"),     QStringLiteral("ip"),        QStringLiteral("json"),     QStringLiteral("bytes"),
    QStringLiteral("foreign"),
};

bool takesOptions(const QString &generator)
{
    static const QSet<QString> with = {QStringLiteral("fixed"), QStringLiteral("sequence"), QStringLiteral("number"),
                                       QStringLiteral("text"),  QStringLiteral("pattern"),  QStringLiteral("list"),
                                       QStringLiteral("date")};
    return with.contains(generator);
}

// 방법을 바꾸면 처음 넣어 둘 설정
QString defaultOptions(const QString &generator)
{
    if (generator == QLatin1String("number"))
        return QStringLiteral("1..1000");
    if (generator == QLatin1String("sequence"))
        return QStringLiteral("1");
    if (generator == QLatin1String("text"))
        return QStringLiteral("5..30");
    if (generator == QLatin1String("pattern"))
        return QStringLiteral("{A}{#}{#}{#}");
    if (generator == QLatin1String("list"))
        return QStringLiteral("A, B, C");
    if (generator == QLatin1String("date")) {
        const QDate today = QDate::currentDate();
        return today.addYears(-3).toString(Qt::ISODate) + QStringLiteral("..") + today.toString(Qt::ISODate);
    }
    return {};
}

} // namespace

TestDataDialog::TestDataDialog(QuerySession *session, const QString &schema, const QString &table, QWidget *parent)
    : QDialog(parent), m_session(session), m_schema(schema), m_table(table)
{
    setObjectName(QStringLiteral("testDataDialog"));
    setWindowTitle(tr("Generate Test Data"));
    resize(1080, 720);
    m_seed = QRandomGenerator::global()->bounded(1, 1 << 30);

    m_title = new QLabel(this);
    m_title->setObjectName(QStringLiteral("testDataTitle"));
    QFont bold = m_title->font();
    bold.setBold(true);
    m_title->setFont(bold);

    m_rows = new QSpinBox(this);
    m_rows->setObjectName(QStringLiteral("testDataRows"));
    m_rows->setRange(1, 1000000);
    m_rows->setValue(100);
    m_rows->setGroupSeparatorShown(true);
    m_rows->setAccelerated(true);
    m_rows->setToolTip(tr("How many rows to make (up to 1,000,000)"));

    m_locale = new QComboBox(this);
    m_locale->setObjectName(QStringLiteral("testDataLocale"));
    m_locale->addItem(tr("Korean"), QStringLiteral("ko"));
    m_locale->addItem(tr("English"), QStringLiteral("en"));
    m_locale->setCurrentIndex(QLocale().language() == QLocale::Korean ? 0 : 1);
    m_locale->setToolTip(tr("The language of names, addresses and words"));

    m_newValues = new QPushButton(tr("New Values"), this);
    m_newValues->setObjectName(QStringLiteral("testDataNewValues"));
    m_newValues->setToolTip(tr("Make different random values with the same settings"));

    auto *top = new QHBoxLayout;
    top->addWidget(new QLabel(tr("Rows:"), this));
    top->addWidget(m_rows);
    top->addSpacing(12);
    top->addWidget(new QLabel(tr("Values in:"), this));
    top->addWidget(m_locale);
    top->addSpacing(12);
    top->addWidget(m_newValues);
    top->addStretch(1);

    m_columns = new QTableWidget(0, 6, this);
    m_columns->setObjectName(QStringLiteral("testDataColumns"));
    m_columns->setHorizontalHeaderLabels({tr("Column"), tr("Type"), tr("Key"), tr("Values"), tr("Settings"), tr("NULL %")});
    m_columns->verticalHeader()->hide();
    m_columns->setSelectionMode(QAbstractItemView::SingleSelection);
    m_columns->setEditTriggers(QAbstractItemView::AllEditTriggers);
    m_columns->horizontalHeader()->setSectionResizeMode(OptionsColumn, QHeaderView::Stretch);
    m_columns->setColumnWidth(NameColumn, 170);
    m_columns->setColumnWidth(TypeColumn, 190);
    m_columns->setColumnWidth(KeyColumn, 60);
    m_columns->setColumnWidth(GeneratorColumn, 170);
    m_columns->setColumnWidth(NullColumn, 92);

    m_preview = new QTableWidget(0, 0, this);
    m_preview->setObjectName(QStringLiteral("testDataPreview"));
    m_preview->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_preview->setWordWrap(false);
    m_preview->verticalHeader()->setDefaultSectionSize(m_preview->fontMetrics().height() + 6);

    auto *previewBox = new QWidget(this);
    auto *previewLayout = new QVBoxLayout(previewBox);
    previewLayout->setContentsMargins(0, 4, 0, 0);
    auto *previewTitle = new QLabel(tr("Preview: the first rows, as they will be inserted"), previewBox);
    previewLayout->addWidget(previewTitle);
    previewLayout->addWidget(m_preview, 1);

    auto *split = new QSplitter(Qt::Vertical, this);
    split->addWidget(m_columns);
    split->addWidget(previewBox);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setChildrenCollapsible(false);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("testDataStatus"));
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_script = new QPushButton(tr("Open as SQL"), this);
    m_script->setObjectName(QStringLiteral("testDataScript"));
    m_insert = new QPushButton(tr("Insert"), this);
    m_insert->setObjectName(QStringLiteral("testDataInsert"));
    m_insert->setDefault(true);
    auto *cancel = new QPushButton(tr("Cancel"), this);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    buttons->addWidget(m_script);
    buttons->addWidget(m_insert);
    buttons->addWidget(cancel);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_title);
    layout->addLayout(top);
    layout->addWidget(split, 1);
    layout->addWidget(m_status);
    layout->addLayout(buttons);

    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(350);
    connect(m_previewTimer, &QTimer::timeout, this, &TestDataDialog::refreshPreview);

    connect(m_rows, &QSpinBox::valueChanged, this, [this] {
        updateButtons();
        schedulePreview();
    });
    connect(m_locale, &QComboBox::currentIndexChanged, this, [this] { load(); });
    connect(m_newValues, &QPushButton::clicked, this, &TestDataDialog::newValues);
    connect(m_columns, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (!m_filling && item->column() == OptionsColumn)
            schedulePreview();
    });
    connect(m_insert, &QPushButton::clicked, this, &TestDataDialog::chooseInsert);
    connect(m_script, &QPushButton::clicked, this, &TestDataDialog::chooseScript);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);

    m_title->setText(tr("Test data for %1").arg(targetDisplay()));
    updateButtons();
}

void TestDataDialog::start()
{
    load();
}

int TestDataDialog::rowCount() const
{
    return m_rows->value();
}

QString TestDataDialog::locale() const
{
    return m_locale->currentData().toString();
}

QString TestDataDialog::targetDisplay() const
{
    return m_schema.isEmpty() ? m_table : m_schema + u'.' + m_table;
}

QString TestDataDialog::generatorLabel(const QString &generator)
{
    static const QHash<QString, const char *> labels = {
        {QStringLiteral("default"), QT_TR_NOOP("Database default (left out)")},
        {QStringLiteral("null"), QT_TR_NOOP("NULL")},
        {QStringLiteral("fixed"), QT_TR_NOOP("Fixed value")},
        {QStringLiteral("sequence"), QT_TR_NOOP("Sequence (1, 2, 3, ...)")},
        {QStringLiteral("number"), QT_TR_NOOP("Random number")},
        {QStringLiteral("text"), QT_TR_NOOP("Random words")},
        {QStringLiteral("pattern"), QT_TR_NOOP("Pattern")},
        {QStringLiteral("list"), QT_TR_NOOP("One of a list")},
        {QStringLiteral("boolean"), QT_TR_NOOP("True or false")},
        {QStringLiteral("date"), QT_TR_NOOP("Date and time")},
        {QStringLiteral("uuid"), QT_TR_NOOP("UUID")},
        {QStringLiteral("name"), QT_TR_NOOP("Person name")},
        {QStringLiteral("firstName"), QT_TR_NOOP("First name")},
        {QStringLiteral("lastName"), QT_TR_NOOP("Last name")},
        {QStringLiteral("email"), QT_TR_NOOP("Email")},
        {QStringLiteral("phone"), QT_TR_NOOP("Phone number")},
        {QStringLiteral("address"), QT_TR_NOOP("Address")},
        {QStringLiteral("city"), QT_TR_NOOP("City")},
        {QStringLiteral("zip"), QT_TR_NOOP("Postal code")},
        {QStringLiteral("company"), QT_TR_NOOP("Company name")},
        {QStringLiteral("url"), QT_TR_NOOP("URL")},
        {QStringLiteral("ip"), QT_TR_NOOP("IP address")},
        {QStringLiteral("json"), QT_TR_NOOP("JSON")},
        {QStringLiteral("bytes"), QT_TR_NOOP("Random bytes")},
        {QStringLiteral("foreign"), QT_TR_NOOP("Key of the parent table")},
    };
    const char *label = labels.value(generator);
    return label ? tr(label) : generator;
}

QString TestDataDialog::optionsHint(const QString &generator)
{
    if (generator == QLatin1String("number"))
        return tr("Smallest..largest, like 1..100 (decimals follow the column type)");
    if (generator == QLatin1String("sequence"))
        return tr("The first value, and the step after a comma: 1001, 1");
    if (generator == QLatin1String("text"))
        return tr("Length in characters, shortest..longest: 10..40");
    if (generator == QLatin1String("pattern"))
        return tr("{n} row number ({n:6} six digits, {n+100} from 101), {#} digit, {A} capital letter, {a} small letter, "
                  "{X} letter or digit, {word}, {name}. Other characters stay as they are: CUST-{n:6}");
    if (generator == QLatin1String("list"))
        return tr("Values separated by commas: A, B, C");
    if (generator == QLatin1String("date"))
        return tr("First..last date (yyyy-MM-dd, yyyy-MM-dd HH:mm:ss, today, now), and a format after | for text and "
                  "number columns: 2024-01-01..today | yyyyMMdd");
    if (generator == QLatin1String("fixed"))
        return tr("The value for every row");
    if (generator == QLatin1String("foreign"))
        return tr("Values that exist in the parent table (up to 10,000 of them)");
    return {};
}

void TestDataDialog::load()
{
    if (!m_session)
        return;
    m_loaded = false;
    m_previewTimer->stop();
    ++m_previewSerial;
    updateButtons();
    setStatus(tr("Reading the columns of %1...").arg(targetDisplay()));
    QCborMap params;
    params.insert(QStringLiteral("schema"), m_schema);
    params.insert(QStringLiteral("table"), m_table);
    params.insert(QStringLiteral("locale"), locale());
    QPointer<TestDataDialog> self(this);
    const QString wanted = locale();
    m_session->call(QStringLiteral("testDataPlan"), params, [self, wanted](const QCborMap &result, const EngineError &error) {
        if (!self || wanted != self->locale())
            return;
        if (error.isError()) {
            self->m_failure = error.message;
            self->setStatus(tr("Could not read the table: %1").arg(error.message), true);
            emit self->loaded();
            return;
        }
        self->showPlan(result);
    });
}

void TestDataDialog::showPlan(const QCborMap &plan)
{
    m_filling = true;
    m_columns->setRowCount(0);
    m_unique.clear();
    m_errors.clear();
    m_notes.clear();
    for (const QCborValue &note : plan.value(QStringLiteral("notes")).toArray())
        m_notes << note.toString();
    m_maxScriptRows = int(plan.value(QStringLiteral("maxScriptRows")).toInteger(10000));
    const QCborValue rows = plan.value(QStringLiteral("rowCount"));
    m_title->setText(rows.isInteger() ? tr("Test data for %1 (%Ln row(s) now)", nullptr, int(rows.toInteger())).arg(targetDisplay())
                                      : tr("Test data for %1").arg(targetDisplay()));

    const QCborArray columns = plan.value(QStringLiteral("columns")).toArray();
    m_columns->setRowCount(int(columns.size()));
    for (int row = 0; row < columns.size(); ++row) {
        const QCborMap c = columns[row].toMap();
        const QString name = c.value(QStringLiteral("name")).toString();
        const QString generator = c.value(QStringLiteral("generator")).toString();
        const QString options = c.value(QStringLiteral("options")).toString();
        const QString key = c.value(QStringLiteral("key")).toString();
        const bool nullable = c.value(QStringLiteral("nullable")).toBool();
        const bool locked = c.value(QStringLiteral("locked")).toBool();
        const bool canDefault = nullable || c.value(QStringLiteral("hasDefault")).toBool() || c.value(QStringLiteral("identity")).toBool() ||
                                c.value(QStringLiteral("generated")).toBool();
        m_unique.insert(name, c.value(QStringLiteral("unique")).toBool());

        auto *nameItem = new QTableWidgetItem(name);
        nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        nameItem->setData(Qt::UserRole, generator); // 처음 고른 방법과 설정 (다시 고르면 되돌린다)
        nameItem->setData(Qt::UserRole + 1, options);
        const QString note = c.value(QStringLiteral("note")).toString();
        if (!note.isEmpty())
            nameItem->setToolTip(note);
        m_columns->setItem(row, NameColumn, nameItem);
        auto *typeItem = new QTableWidgetItem(nullable ? c.value(QStringLiteral("type")).toString()
                                                       : c.value(QStringLiteral("type")).toString() + QStringLiteral(" NOT NULL"));
        typeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        m_columns->setItem(row, TypeColumn, typeItem);
        auto *keyItem = new QTableWidgetItem(key);
        keyItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (m_unique.value(name))
            keyItem->setToolTip(tr("Values must not repeat: they are made from the row number"));
        m_columns->setItem(row, KeyColumn, keyItem);

        auto *box = new QComboBox(m_columns);
        box->setObjectName(QStringLiteral("testDataGenerator"));
        for (const QString &g : kGenerators) {
            if (locked && g != QLatin1String("default"))
                continue;
            if (g == QLatin1String("default") && !canDefault)
                continue;
            if (g == QLatin1String("null") && !nullable)
                continue;
            if (g == QLatin1String("foreign") && !key.contains(QLatin1String("FK")))
                continue;
            box->addItem(generatorLabel(g), g);
        }
        int index = box->findData(generator);
        if (index < 0) {
            box->addItem(generatorLabel(generator), generator);
            index = box->count() - 1;
        }
        box->setCurrentIndex(index);
        box->setEnabled(!locked);
        if (locked)
            box->setToolTip(tr("The database makes this column's values (identity or generated column)."));
        m_columns->setCellWidget(row, GeneratorColumn, box);
        connect(box, &QComboBox::currentIndexChanged, this, [this, box] {
            if (m_filling)
                return;
            for (int r = 0; r < m_columns->rowCount(); ++r) {
                if (m_columns->cellWidget(r, GeneratorColumn) != box)
                    continue;
                const QString g = box->currentData().toString();
                QTableWidgetItem *nameItem = m_columns->item(r, NameColumn);
                m_filling = true;
                m_columns->item(r, OptionsColumn)->setText(
                    g == nameItem->data(Qt::UserRole).toString() ? nameItem->data(Qt::UserRole + 1).toString() : defaultOptions(g));
                m_filling = false;
                updateRowState(r);
            }
            schedulePreview();
        });

        auto *optionsItem = new QTableWidgetItem(options);
        m_columns->setItem(row, OptionsColumn, optionsItem);

        auto *nulls = new QSpinBox(m_columns);
        nulls->setRange(0, 100);
        nulls->setSuffix(QStringLiteral(" %"));
        nulls->setValue(int(c.value(QStringLiteral("nullPercent")).toInteger()));
        nulls->setEnabled(nullable);
        nulls->setToolTip(nullable ? tr("How many of the values are NULL") : tr("The column is NOT NULL"));
        m_columns->setCellWidget(row, NullColumn, nulls);
        connect(nulls, &QSpinBox::valueChanged, this, [this] {
            if (!m_filling)
                schedulePreview();
        });
        updateRowState(row);
    }
    m_filling = false;
    m_loaded = true;
    m_failure.clear();
    updateButtons();
    setStatus(m_notes.join(u'\n'));
    emit loaded();
    refreshPreview();
}

void TestDataDialog::updateRowState(int row)
{
    QComboBox *box = generatorBox(row);
    QTableWidgetItem *options = m_columns->item(row, OptionsColumn);
    if (!box || !options)
        return;
    const QString g = box->currentData().toString();
    const bool editable = takesOptions(g);
    const bool wasFilling = m_filling;
    m_filling = true;
    options->setFlags(editable ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable)
                               : (Qt::ItemIsSelectable | (g == QLatin1String("foreign") ? Qt::ItemIsEnabled : Qt::NoItemFlags)));
    if (!editable && g != QLatin1String("foreign"))
        options->setText(QString());
    options->setToolTip(optionsHint(g));
    m_filling = wasFilling;
    if (QSpinBox *nulls = nullBox(row)) {
        const bool nullable = !m_columns->item(row, TypeColumn)->text().endsWith(QLatin1String(" NOT NULL"));
        nulls->setEnabled(nullable && g != QLatin1String("default") && g != QLatin1String("null"));
    }
}

void TestDataDialog::schedulePreview()
{
    if (!m_loaded)
        return;
    m_previewTimer->start();
    updateButtons();
}

void TestDataDialog::refreshPreview()
{
    if (!m_session || !m_loaded)
        return;
    m_previewTimer->stop();
    const int serial = ++m_previewSerial;
    QPointer<TestDataDialog> self(this);
    m_session->call(QStringLiteral("testData"), params(QStringLiteral("preview"), 0, qMin(rowCount(), 20)),
                    [self, serial](const QCborMap &result, const EngineError &error) {
                        if (!self || serial != self->m_previewSerial)
                            return;
                        if (error.isError()) {
                            self->m_errors.clear();
                            self->m_errors.insert(QString(), error.message);
                            self->setStatus(tr("Could not make the rows: %1").arg(error.message), true);
                            self->updateButtons();
                            emit self->previewed();
                            return;
                        }
                        self->showPreview(result);
                    });
}

void TestDataDialog::showPreview(const QCborMap &result)
{
    m_errors.clear();
    for (const QCborValue &e : result.value(QStringLiteral("errors")).toArray()) {
        const QCborMap m = e.toMap();
        m_errors.insert(m.value(QStringLiteral("column")).toString(), m.value(QStringLiteral("message")).toString());
    }
    // 오류가 있는 컬럼은 이름과 설정 칸을 칠한다
    m_filling = true;
    for (int row = 0; row < m_columns->rowCount(); ++row) {
        const QString name = m_columns->item(row, NameColumn)->text();
        const QString error = m_errors.value(name);
        for (int col : {int(NameColumn), int(OptionsColumn)}) {
            QTableWidgetItem *item = m_columns->item(row, col);
            item->setBackground(error.isEmpty() ? QBrush() : QBrush(Theme::deletedRowColor()));
            if (col == OptionsColumn) {
                const QString hint = optionsHint(generatorOf(name));
                item->setToolTip(error.isEmpty() ? hint : error + (hint.isEmpty() ? QString() : QStringLiteral("\n\n") + hint));
            }
        }
    }
    m_filling = false;

    const QCborArray columns = result.value(QStringLiteral("columns")).toArray();
    const QCborArray rows = result.value(QStringLiteral("rows")).toArray();
    m_preview->clear();
    m_preview->setColumnCount(int(columns.size()));
    QStringList headers;
    for (const QCborValue &c : columns)
        headers << c.toString();
    m_preview->setHorizontalHeaderLabels(headers);
    m_preview->setRowCount(int(rows.size()));
    QFont italic = m_preview->font();
    italic.setItalic(true);
    const QColor muted = palette().color(QPalette::PlaceholderText);
    for (int r = 0; r < rows.size(); ++r) {
        const QCborArray values = rows[r].toArray();
        for (int c = 0; c < values.size() && c < columns.size(); ++c) {
            auto *item = new QTableWidgetItem;
            if (values[c].isNull() || values[c].isUndefined()) {
                item->setText(QStringLiteral("NULL"));
                item->setFont(italic);
                item->setForeground(muted);
            } else {
                QString text = values[c].toString();
                item->setToolTip(text.size() > 60 ? text.left(2000) : QString());
                item->setText(text.left(200));
            }
            m_preview->setItem(r, c, item);
        }
    }
    for (int c = 0; c < m_preview->columnCount(); ++c) {
        m_preview->resizeColumnToContents(c);
        if (m_preview->columnWidth(c) > 260)
            m_preview->setColumnWidth(c, 260);
    }
    for (int c = 0; c < columns.size(); ++c) {
        if (m_errors.contains(columns[c].toString()))
            m_preview->horizontalHeaderItem(c)->setForeground(Theme::warningTextColor());
    }

    QStringList lines;
    if (!m_errors.isEmpty()) {
        QStringList problems;
        for (auto it = m_errors.cbegin(); it != m_errors.cend(); ++it)
            problems << (it.key().isEmpty() ? it.value() : it.key() + QStringLiteral(": ") + it.value());
        lines << tr("Fix these settings first:") << problems;
        setStatus(lines.join(u'\n'), true);
    } else {
        lines << m_notes;
        lines << tr("Ready to make %Ln row(s) in %1.", nullptr, rowCount()).arg(targetDisplay());
        setStatus(lines.join(u'\n'));
    }
    updateButtons();
    emit previewed();
}

void TestDataDialog::updateButtons()
{
    const bool ready = m_loaded && m_session && m_errors.isEmpty() && !m_previewTimer->isActive();
    m_insert->setEnabled(ready);
    const bool scriptable = rowCount() <= m_maxScriptRows;
    m_script->setEnabled(ready && scriptable);
    m_script->setToolTip(scriptable ? tr("Open the INSERT statements in a new query tab, to look at or change before running them")
                                    : tr("A script is made for up to %L1 rows. Insert bigger amounts directly.").arg(m_maxScriptRows));
    m_insert->setToolTip(tr("Insert the rows in the query tab's transaction (in manual commit, commit or roll back afterwards)"));
    m_newValues->setEnabled(m_loaded);
}

void TestDataDialog::setStatus(const QString &text, bool error)
{
    m_status->setText(text);
    QPalette p = m_status->palette();
    p.setColor(QPalette::WindowText, error ? Theme::warningTextColor() : palette().color(QPalette::WindowText));
    m_status->setPalette(p);
}

QString TestDataDialog::statusText() const
{
    return m_status->text();
}

QCborArray TestDataDialog::columnSpecs() const
{
    QCborArray specs;
    for (int row = 0; row < m_columns->rowCount(); ++row) {
        const QString name = m_columns->item(row, NameColumn)->text();
        QCborMap spec;
        spec.insert(QStringLiteral("name"), name);
        spec.insert(QStringLiteral("generator"), generatorOf(name));
        spec.insert(QStringLiteral("options"), m_columns->item(row, OptionsColumn)->text().trimmed());
        spec.insert(QStringLiteral("nullPercent"), nullBox(row) && nullBox(row)->isEnabled() ? nullBox(row)->value() : 0);
        spec.insert(QStringLiteral("unique"), m_unique.value(name));
        specs.append(spec);
    }
    return specs;
}

QCborMap TestDataDialog::params(const QString &mode, qint64 offset, int count) const
{
    QCborMap p;
    p.insert(QStringLiteral("schema"), m_schema);
    p.insert(QStringLiteral("table"), m_table);
    p.insert(QStringLiteral("locale"), locale());
    p.insert(QStringLiteral("seed"), m_seed);
    p.insert(QStringLiteral("total"), rowCount());
    p.insert(QStringLiteral("columns"), columnSpecs());
    p.insert(QStringLiteral("mode"), mode);
    p.insert(QStringLiteral("offset"), offset);
    p.insert(QStringLiteral("count"), count);
    return p;
}

int TestDataDialog::rowOf(const QString &column) const
{
    for (int row = 0; row < m_columns->rowCount(); ++row) {
        if (m_columns->item(row, NameColumn)->text().compare(column, Qt::CaseInsensitive) == 0)
            return row;
    }
    return -1;
}

QComboBox *TestDataDialog::generatorBox(int row) const
{
    return qobject_cast<QComboBox *>(m_columns->cellWidget(row, GeneratorColumn));
}

QSpinBox *TestDataDialog::nullBox(int row) const
{
    return qobject_cast<QSpinBox *>(m_columns->cellWidget(row, NullColumn));
}

QString TestDataDialog::generatorOf(const QString &column) const
{
    const int row = rowOf(column);
    QComboBox *box = row >= 0 ? generatorBox(row) : nullptr;
    return box ? box->currentData().toString() : QString();
}

QString TestDataDialog::optionsOf(const QString &column) const
{
    const int row = rowOf(column);
    return row >= 0 ? m_columns->item(row, OptionsColumn)->text() : QString();
}

void TestDataDialog::setGenerator(const QString &column, const QString &generator, const QString &options)
{
    const int row = rowOf(column);
    QComboBox *box = row >= 0 ? generatorBox(row) : nullptr;
    if (!box)
        return;
    const int index = box->findData(generator);
    if (index >= 0)
        box->setCurrentIndex(index);
    if (!options.isNull())
        setOptions(column, options);
}

void TestDataDialog::setOptions(const QString &column, const QString &options)
{
    const int row = rowOf(column);
    if (row >= 0)
        m_columns->item(row, OptionsColumn)->setText(options);
}

void TestDataDialog::setNullPercent(const QString &column, int percent)
{
    const int row = rowOf(column);
    if (QSpinBox *box = row >= 0 ? nullBox(row) : nullptr)
        box->setValue(percent);
}

void TestDataDialog::setRowCount(int rows)
{
    m_rows->setValue(rows);
}

void TestDataDialog::setLocale(const QString &locale)
{
    const int index = m_locale->findData(locale);
    if (index >= 0)
        m_locale->setCurrentIndex(index);
}

void TestDataDialog::newValues()
{
    m_seed = QRandomGenerator::global()->bounded(1, 1 << 30);
    refreshPreview();
}

void TestDataDialog::chooseInsert()
{
    if (!m_insert->isEnabled())
        return;
    m_action = Action::Insert;
    accept();
}

void TestDataDialog::chooseScript()
{
    if (!m_script->isEnabled())
        return;
    m_action = Action::Script;
    accept();
}
