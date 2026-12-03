#include "SchemaCompareDialog.h"

#include "MetadataService.h"
#include "Theme.h"

#include <QCborArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

const auto kTargetKey = QStringLiteral("schemaCompare/target/%1");
const auto kKindsKey = QStringLiteral("schemaCompare/kinds");
const auto kOptionsKey = QStringLiteral("schemaCompare/options");
const auto kExcludeKey = QStringLiteral("schemaCompare/exclude");

// 같이 비교할 수 있는 DB 종류
int family(DbType type)
{
    switch (type) {
    case DbType::Oracle:
    case DbType::Tibero:
        return 0;
    case DbType::PostgreSQL:
        return 1;
    case DbType::MySQL:
    case DbType::MariaDB:
        return 2;
    }
    return -1;
}

} // namespace

SchemaCompareDialog::SchemaCompareDialog(const QList<ConnectionProfile> &profiles, MetadataService *metadata,
                                         const QString &metadataId, const QString &schema, QWidget *parent)
    : QDialog(parent)
    , m_profiles(profiles)
    , m_metadata(metadata)
{
    setWindowTitle(tr("Schema Compare"));
    setObjectName(QStringLiteral("schemaCompareDialog"));

    auto *intro = new QLabel(tr("Compare two schemas and make a script that changes the target to match the source. "
                                "The script opens in a query tab of the target connection; nothing is run."),
                             this);
    intro->setWordWrap(true);

    auto *grid = new QGridLayout;
    buildPicker(m_source, tr("Source"), grid, 0);
    auto *swapButton = new QToolButton(this);
    swapButton->setText(QStringLiteral("⇄"));
    swapButton->setToolTip(tr("Swap source and target"));
    connect(swapButton, &QToolButton::clicked, this, &SchemaCompareDialog::swap);
    grid->addWidget(swapButton, 2, 2, Qt::AlignCenter);
    buildPicker(m_target, tr("Target"), grid, 3);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(4, 1);

    // 비교할 종류
    auto *kindsBox = new QGroupBox(tr("Compare"), this);
    auto *kindsLayout = new QHBoxLayout(kindsBox);
    const QSettings settings;
    const QStringList savedKinds = settings.value(kKindsKey).toStringList();
    const QList<QPair<QString, QString>> kinds = {
        {QStringLiteral("TABLE"), tr("Tables")},
        {QStringLiteral("VIEW"), tr("Views")},
        {QStringLiteral("SEQUENCE"), tr("Sequences")},
        {QStringLiteral("ROUTINE"), tr("Procedures, functions, packages")},
        {QStringLiteral("TRIGGER"), tr("Triggers")},
    };
    for (const auto &[key, label] : kinds) {
        auto *box = new QCheckBox(label, kindsBox);
        box->setChecked(savedKinds.isEmpty() || savedKinds.contains(key));
        kindsLayout->addWidget(box);
        m_kinds.append({key, box});
        connect(box, &QCheckBox::toggled, this, &SchemaCompareDialog::validate);
    }
    kindsLayout->addStretch();

    // 옵션
    auto *optionsBox = new QGroupBox(tr("Options"), this);
    auto *optionsLayout = new QGridLayout(optionsBox);
    const QVariantMap savedOptions = settings.value(kOptionsKey).toMap();
    struct Option
    {
        QString key;
        QString label;
        QString tip;
        bool on;
    };
    const QList<Option> options = {
        {QStringLiteral("ignoreSystemNames"), tr("Ignore system-generated names"),
         tr("Constraints and indexes the database named (SYS_C…, emp_pkey, emp_ibfk_1) are matched by their definition"), true},
        {QStringLiteral("ignoreColumnOrder"), tr("Ignore column order"),
         tr("Only MySQL and MariaDB can move a column; other databases need the table to be created again"), true},
        {QStringLiteral("compareComments"), tr("Compare comments"), QString(), true},
        {QStringLiteral("ignoreWhitespace"), tr("Ignore whitespace in views and routines"), QString(), true},
        {QStringLiteral("ignoreCase"), tr("Ignore case in views and routines"), tr("Strings and quoted names are always compared as they are"), false},
        {QStringLiteral("includeStorage"), tr("Include storage clauses in new tables (Oracle)"),
         tr("TABLESPACE, STORAGE and segment attributes from the source"), false},
        {QStringLiteral("ignoreDefiner"), tr("Ignore DEFINER (MySQL, MariaDB)"), QString(), true},
    };
    for (int i = 0; i < options.size(); ++i) {
        const Option &option = options[i];
        auto *box = new QCheckBox(option.label, optionsBox);
        box->setToolTip(option.tip);
        box->setChecked(savedOptions.value(option.key, option.on).toBool());
        optionsLayout->addWidget(box, i / 2, i % 2);
        m_options.append({option.key, box});
    }

    m_exclude = new QLineEdit(this);
    m_exclude->setPlaceholderText(tr("e.g. TMP_%, %_BAK"));
    m_exclude->setToolTip(tr("Names to leave out, separated by commas. % or * matches any text, _ or ? one character."));
    m_exclude->setText(settings.value(kExcludeKey).toString());
    auto *excludeRow = new QHBoxLayout;
    excludeRow->addWidget(new QLabel(tr("Leave out:"), this));
    excludeRow->addWidget(m_exclude, 1);

    m_message = new QLabel(this);
    m_message->setWordWrap(true);
    m_message->setObjectName(QStringLiteral("schemaCompareMessage"));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_ok = buttons->addButton(tr("Compare"), QDialogButtonBox::AcceptRole);
    m_ok->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(grid);
    layout->addWidget(kindsBox);
    layout->addWidget(optionsBox);
    layout->addLayout(excludeRow);
    layout->addWidget(m_message);
    layout->addWidget(buttons);
    resize(760, sizeHint().height());

    // 원본: 부른 곳의 연결·DB·스키마. 대상: 이 원본으로 마지막에 비교한 대상 (없으면 같은 연결)
    const QString connectionId = Db::baseProfileId(metadataId);
    selectConnection(m_source, connectionId, Db::databaseOf(metadataId), schema);
    const QStringList last = settings.value(kTargetKey.arg(connectionId)).toString().split(u'\n');
    if (last.size() == 3 && std::any_of(m_profiles.cbegin(), m_profiles.cend(), [&](const ConnectionProfile &p) { return p.id == last[0]; }))
        selectConnection(m_target, last[0], last[1], last[2]);
    else
        selectConnection(m_target, connectionId, Db::databaseOf(metadataId), QString());
    validate();
}

void SchemaCompareDialog::buildPicker(Picker &picker, const QString &title, QGridLayout *grid, int column)
{
    auto *heading = new QLabel(QStringLiteral("<b>%1</b>").arg(title), this);
    grid->addWidget(heading, 0, column, 1, 2);

    picker.connection = new QComboBox(this);
    for (const ConnectionProfile &profile : std::as_const(m_profiles))
        picker.connection->addItem(QStringLiteral("%1 (%2)").arg(profile.name, Db::typeName(profile.type)), profile.id);
    picker.database = new QComboBox(this);
    picker.databaseLabel = new QLabel(tr("Database:"), this);
    picker.schema = new QComboBox(this);
    picker.schema->setEditable(true);
    picker.schema->setInsertPolicy(QComboBox::NoInsert);

    grid->addWidget(new QLabel(tr("Connection:"), this), 1, column);
    grid->addWidget(picker.connection, 1, column + 1);
    grid->addWidget(picker.databaseLabel, 2, column);
    grid->addWidget(picker.database, 2, column + 1);
    grid->addWidget(new QLabel(tr("Schema:"), this), 3, column);
    grid->addWidget(picker.schema, 3, column + 1);

    Picker *p = &picker;
    connect(picker.connection, &QComboBox::activated, this, [this, p] {
        selectConnection(*p, p->connection->currentData().toString(), QString(), QString());
        validate();
    });
    connect(picker.database, &QComboBox::activated, this, [this, p] {
        loadSchemas(*p, QString());
        validate();
    });
    connect(picker.schema, &QComboBox::currentTextChanged, this, &SchemaCompareDialog::validate);
}

const ConnectionProfile *SchemaCompareDialog::profileOf(const Picker &picker) const
{
    const QString id = picker.connection->currentData().toString();
    for (const ConnectionProfile &profile : m_profiles) {
        if (profile.id == id)
            return &profile;
    }
    return nullptr;
}

QString SchemaCompareDialog::metadataIdOf(const Picker &picker) const
{
    const ConnectionProfile *profile = profileOf(picker);
    if (!profile)
        return {};
    const QString database = !picker.database->isHidden() ? picker.database->currentText() : QString();
    return Db::metadataId(profile->id, database == profile->database ? QString() : database);
}

SchemaCompareDialog::Side SchemaCompareDialog::side(const Picker &picker) const
{
    Side s;
    const ConnectionProfile *profile = profileOf(picker);
    if (!profile)
        return s;
    s.connectionId = profile->id;
    s.database = Db::databaseOf(metadataIdOf(picker));
    s.schema = picker.schema->currentText().trimmed();
    return s;
}

void SchemaCompareDialog::selectConnection(Picker &picker, const QString &connectionId, const QString &database, const QString &schema)
{
    const int index = picker.connection->findData(connectionId);
    if (index >= 0)
        picker.connection->setCurrentIndex(index);
    const ConnectionProfile *profile = profileOf(picker);
    const bool databases = profile && Db::canSwitchDatabase(profile->type);
    picker.databaseLabel->setVisible(databases);
    picker.database->setVisible(databases);
    picker.database->clear();
    picker.schema->clear();
    ++picker.databaseGeneration; // 앞 연결의 목록이 늦게 와도 버린다
    ++picker.schemaGeneration;
    if (!profile)
        return;
    if (databases) {
        picker.database->addItem(database.isEmpty() ? profile->database : database);
        loadDatabases(picker, database.isEmpty() ? profile->database : database, schema);
    } else {
        loadSchemas(picker, schema);
    }
}

void SchemaCompareDialog::setTarget(const QString &connectionId, const QString &database, const QString &schema)
{
    selectConnection(m_target, connectionId, database, schema);
    validate();
}

void SchemaCompareDialog::loadDatabases(Picker &picker, const QString &preferred, const QString &schema)
{
    // 스키마는 지금 보이는 DB(preferred)로 바로 읽는다. DB 목록은 오면 채우기만 한다
    loadSchemas(picker, schema);
    if (!m_metadata)
        return;
    const ConnectionProfile *profile = profileOf(picker);
    if (!profile)
        return;
    const int generation = ++picker.databaseGeneration;
    QPointer<SchemaCompareDialog> self(this);
    Picker *p = &picker;
    m_metadata->request(profile->id, QStringLiteral("metaDatabases"), {}, [self, p, generation, preferred](const QCborMap &result, const QString &) {
        if (!self || p->databaseGeneration != generation)
            return;
        QStringList names;
        for (const QCborValue &name : result.value(QStringLiteral("names")).toArray())
            names << name.toString();
        if (!preferred.isEmpty() && !names.contains(preferred))
            names.prepend(preferred);
        p->database->clear();
        p->database->addItems(names);
        p->database->setCurrentText(preferred);
    });
}

void SchemaCompareDialog::loadSchemas(Picker &picker, const QString &preferred)
{
    // 목록을 읽는 동안에도 고른 스키마를 보인다
    if (!preferred.isEmpty())
        picker.schema->setEditText(preferred);
    if (!m_metadata)
        return;
    const QString metadataId = metadataIdOf(picker);
    if (metadataId.isEmpty())
        return;
    const int generation = ++picker.schemaGeneration;
    QPointer<SchemaCompareDialog> self(this);
    Picker *p = &picker;
    m_metadata->request(metadataId, QStringLiteral("metaSchemas"), {}, [self, p, generation, preferred](const QCborMap &result, const QString &error) {
        if (!self || p->schemaGeneration != generation)
            return;
        QStringList names;
        for (const QCborValue &name : result.value(QStringLiteral("names")).toArray())
            names << name.toString();
        const QString current = preferred.isEmpty() ? result.value(QStringLiteral("current")).toString() : preferred;
        if (!current.isEmpty() && !names.contains(current))
            names.prepend(current);
        p->schema->blockSignals(true);
        p->schema->clear();
        p->schema->addItems(names);
        p->schema->setCurrentText(current);
        p->schema->blockSignals(false);
        if (!error.isEmpty())
            self->m_message->setText(error.section(u'\n', 0, 0));
        self->validate();
    });
}

void SchemaCompareDialog::swap()
{
    const Side source = this->source();
    const Side target = this->target();
    selectConnection(m_source, target.connectionId, target.database, target.schema);
    selectConnection(m_target, source.connectionId, source.database, source.schema);
    validate();
}

QStringList SchemaCompareDialog::kinds() const
{
    QStringList list;
    for (const auto &[key, box] : m_kinds) {
        if (box->isChecked())
            list << key;
    }
    return list;
}

QCborMap SchemaCompareDialog::options() const
{
    QCborMap map;
    for (const auto &[key, box] : m_options)
        map.insert(key, box->isChecked());
    return map;
}

QStringList SchemaCompareDialog::exclude() const
{
    QStringList list;
    for (const QString &part : m_exclude->text().split(u',', Qt::SkipEmptyParts)) {
        if (!part.trimmed().isEmpty())
            list << part.trimmed();
    }
    return list;
}

QString SchemaCompareDialog::warning() const
{
    const ConnectionProfile *target = profileOf(m_target);
    const ConnectionProfile *source = profileOf(m_source);
    QStringList lines;
    if (target && target->environment == Environment::Production)
        lines << tr("The target is a production database. Review the script carefully before you run it.");
    if ((target && target->type == DbType::Tibero) || (source && source->type == DbType::Tibero))
        lines << tr("Tibero follows the Oracle rules and has not been verified on Tibero.");
    if (source && target && source->type != target->type && family(source->type) == 2)
        lines << tr("MySQL and MariaDB differ in default values, collations and CHECK names.");
    return lines.join(u'\n');
}

void SchemaCompareDialog::validate()
{
    const ConnectionProfile *source = profileOf(m_source);
    const ConnectionProfile *target = profileOf(m_target);
    const Side s = this->source();
    const Side t = this->target();
    if (!source || !target)
        m_problem = tr("Pick a source and a target connection.");
    else if (family(source->type) != family(target->type))
        m_problem = tr("Only databases of the same kind can be compared (%1 and %2).").arg(Db::typeName(source->type), Db::typeName(target->type));
    else if (s.schema.isEmpty() || t.schema.isEmpty())
        m_problem = tr("Pick a source and a target schema.");
    else if (s.connectionId == t.connectionId && s.database == t.database && s.schema == t.schema)
        m_problem = tr("The source and the target are the same schema.");
    else if (kinds().isEmpty())
        m_problem = tr("Pick at least one kind of object.");
    else
        m_problem.clear();
    m_ok->setEnabled(m_problem.isEmpty());
    const QString warning = this->warning();
    m_message->setText(m_problem.isEmpty() ? warning : m_problem);
    m_message->setStyleSheet(m_message->text().isEmpty() ? QString() : QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()));
}

void SchemaCompareDialog::accept()
{
    validate();
    if (!m_problem.isEmpty())
        return;
    QSettings settings;
    const Side s = source();
    const Side t = target();
    settings.setValue(kTargetKey.arg(s.connectionId), QStringList{t.connectionId, t.database, t.schema}.join(u'\n'));
    settings.setValue(kKindsKey, kinds());
    QVariantMap saved;
    for (const auto &[key, box] : m_options)
        saved.insert(key, box->isChecked());
    settings.setValue(kOptionsKey, saved);
    settings.setValue(kExcludeKey, m_exclude->text());
    QDialog::accept();
}
