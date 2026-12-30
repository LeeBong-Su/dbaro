#include "AiSettingsDialog.h"

#include "ai/AiChatStore.h"
#include "ai/AiSettings.h"
#include "ai/AiUsage.h"
#include "core/SensitiveData.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

AiSettingsDialog::AiSettingsDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("AI Assistant Settings"));
    const AiSettings settings = AiSettings::load();

    m_key = new QLineEdit(this);
    m_key->setObjectName(QStringLiteral("aiApiKey"));
    m_key->setEchoMode(QLineEdit::Password);
    m_key->setPlaceholderText(AiSettings::hasStoredApiKey() ? tr("Saved (type to replace)") : tr("sk-ant-..."));
    m_keyState = new QLabel(this);
    m_keyState->setForegroundRole(QPalette::PlaceholderText);
    m_keyState->setWordWrap(true);
    if (AiSettings::hasStoredApiKey())
#ifdef Q_OS_MACOS
        m_keyState->setText(tr("A key is saved in the login keychain."));
#else
        m_keyState->setText(tr("A key is saved in Windows Credential Manager (DBaro/connection/ai-anthropic)."));
#endif
    else if (!qEnvironmentVariable("ANTHROPIC_API_KEY").isEmpty())
        m_keyState->setText(tr("Using the ANTHROPIC_API_KEY environment variable."));
    else
#ifdef Q_OS_MACOS
        m_keyState->setText(tr("Create a key at console.anthropic.com. It is kept in the login keychain, not in a file."));
#else
        m_keyState->setText(tr("Create a key at console.anthropic.com. It is kept in Windows Credential Manager, not in a file."));
#endif
    auto *remove = new QPushButton(tr("Remove"), this);
    remove->setEnabled(AiSettings::hasStoredApiKey());
    connect(remove, &QPushButton::clicked, this, [this, remove] {
        AiSettings::removeApiKey();
        remove->setEnabled(false);
        m_key->setPlaceholderText(tr("sk-ant-..."));
        m_keyState->setText(tr("The saved key was removed."));
    });
    auto *keyRow = new QHBoxLayout;
    keyRow->addWidget(m_key, 1);
    keyRow->addWidget(remove);

    m_model = new QComboBox(this);
    for (const auto &[id, name] : AiSettings::models())
        m_model->addItem(name, id);
    m_model->setCurrentIndex(qMax(0, m_model->findData(settings.model)));
    m_effort = new QComboBox(this);
    m_effort->addItems(AiSettings::efforts());
    m_effort->setCurrentText(settings.effort);
    m_effort->setToolTip(tr("How hard the model thinks. Higher is more thorough but slower and uses more tokens."));
    m_baseUrl = new QLineEdit(settings.baseUrl, this);
    m_baseUrl->setToolTip(tr("Change only for an Anthropic-compatible gateway or proxy your company provides."));

    m_sendRows = new QCheckBox(tr("Send query results to the AI (otherwise only column names and row counts)"), this);
    m_sendRows->setChecked(settings.sendRows);
    m_sendRows->setToolTip(tr("When off, values in the SQL of other sessions and in shared plans (string literals, bind values) "
                              "are hidden from the AI too. Claude Code gets the same through DBaro."));
    m_maxRows = new QSpinBox(this);
    m_maxRows->setRange(1, 1000);
    m_maxRows->setValue(settings.maxRows);
    m_mask = new QCheckBox(tr("Mask personal data in the results"), this);
    m_mask->setObjectName(QStringLiteral("aiMaskPersonal"));
    m_mask->setChecked(settings.maskPersonal);
    m_mask->setToolTip(tr("Values of the listed columns, and values anywhere that look like a resident registration number, a phone or card number "
                          "or an email address, are replaced with [masked] before anything is sent. Claude Code gets the same through DBaro. "
                          "SQL you write or select yourself is sent as it is."));
    m_columns = settings.sensitiveColumns;
    m_columnsButton = new QPushButton(tr("Columns..."), this);
    m_columnsButton->setObjectName(QStringLiteral("aiMaskColumns"));
    m_columnsButton->setAutoDefault(false);
    connect(m_columnsButton, &QPushButton::clicked, this, &AiSettingsDialog::editColumns);
    auto *maskRow = new QHBoxLayout;
    maskRow->addWidget(m_mask);
    maskRow->addWidget(m_columnsButton);
    maskRow->addStretch();
    auto updateMask = [this] {
        m_mask->setEnabled(m_sendRows->isChecked()); // 값을 보내지 않으면 가릴 것도 없다
        m_columnsButton->setEnabled(m_sendRows->isChecked() && m_mask->isChecked());
    };
    connect(m_sendRows, &QCheckBox::toggled, this, updateMask);
    connect(m_mask, &QCheckBox::toggled, this, updateMask);
    updateMask();

    auto limitBox = [this](const QString &name, double value, double max, double step) {
        auto *box = new QDoubleSpinBox(this);
        box->setObjectName(name);
        box->setPrefix(QStringLiteral("$"));
        box->setDecimals(2);
        box->setRange(0, max);
        box->setSingleStep(step);
        box->setSpecialValueText(tr("No limit"));
        box->setValue(value);
        return box;
    };
    m_questionLimit = limitBox(QStringLiteral("aiQuestionLimit"), settings.questionLimit, 100, 0.25);
    m_questionLimit->setToolTip(tr("When one question comes close to this, the AI is told to finish, and it stops when it passes it. "
                                   "It can go a little over: the cost of an answer is known only after it arrives."));
    m_monthLimit = limitBox(QStringLiteral("aiMonthLimit"), settings.monthLimit, 100000, 5);
    m_monthLimit->setToolTip(tr("When this month's use on this PC reaches this, no more questions are sent. "
                                "To limit the whole account, set a spend limit in the Claude Console."));
    auto *spent = new QLabel(this);
    spent->setObjectName(QStringLiteral("aiMonthSpent"));
    spent->setWordWrap(true);
    spent->setForegroundRole(QPalette::PlaceholderText);
    const QList<AiUsageStore::Line> month = AiUsageStore().month();
    if (month.isEmpty()) {
        spent->setText(tr("Nothing used this month."));
    } else {
        double total = 0;
        QStringList models;
        for (const AiUsageStore::Line &line : month) {
            total += line.spent.dollars;
            models << QStringLiteral("%1 %2").arg(AiSettings::modelName(line.model),
                                                  line.spent.priced ? AiCost::money(line.spent.dollars) : tr("(price not known)"));
        }
        spent->setText(tr("Used this month on this PC: %1 (%2). Estimated from Anthropic's list prices.").arg(AiCost::money(total), models.join(QStringLiteral(", "))));
    }

    m_ask = new QCheckBox(tr("Ask before every query the AI runs (always on for production connections)"), this);
    m_ask->setChecked(settings.askBeforeQuery);
    m_saveChats = new QCheckBox(tr("Save conversations on this PC, to open them again in Chats"), this);
    m_saveChats->setObjectName(QStringLiteral("aiSaveChats"));
    m_saveChats->setChecked(settings.saveChats);
    m_saveChats->setToolTip(tr("Saved: your questions (with the SQL or session you ask about), the AI's answers and table definitions it read. "
                               "Not saved: rows of query results, session and Top SQL lists the AI read, and passwords in SQL. "
                               "An answer can still quote values the AI saw. The last %1 conversations of each connection are kept. "
                               "Turning this off keeps the conversations already saved: delete them in Chats.")
                                .arg(AiChatStore::kMaxPerConnection));

    auto *form = new QFormLayout;
    form->addRow(tr("Anthropic API key"), keyRow);
    form->addRow(QString(), m_keyState);
    form->addRow(tr("Model"), m_model);
    form->addRow(tr("Effort"), m_effort);
    form->addRow(tr("API address"), m_baseUrl);
    form->addRow(tr("Rows per query"), m_maxRows);
    form->addRow(tr("Limit per question"), m_questionLimit);
    form->addRow(tr("Limit per month"), m_monthLimit);
    form->addRow(QString(), spent);

    auto *note = new QLabel(tr("The assistant only runs read-only queries. Statements that change data or structure are shown "
                               "to you to open in a query tab. Requests are billed to the API key's account."),
                            this);
    note->setWordWrap(true);
    note->setForegroundRole(QPalette::PlaceholderText);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &AiSettingsDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_sendRows);
    layout->addLayout(maskRow);
    layout->addWidget(m_ask);
    layout->addWidget(m_saveChats);
    layout->addWidget(note);
    layout->addWidget(buttons);
    resize(560, sizeHint().height());
}

void AiSettingsDialog::save()
{
    const QString key = m_key->text().trimmed();
    if (!key.isEmpty()) {
        QString error;
        if (!AiSettings::saveApiKey(key, &error)) {
            QMessageBox::warning(this, windowTitle(), tr("Could not save the API key: %1").arg(error));
            return;
        }
    }
    AiSettings settings = AiSettings::load();
    settings.model = m_model->currentData().toString();
    settings.effort = m_effort->currentText();
    settings.baseUrl = m_baseUrl->text().trimmed();
    settings.sendRows = m_sendRows->isChecked();
    settings.maxRows = m_maxRows->value();
    settings.maskPersonal = m_mask->isChecked();
    settings.sensitiveColumns = m_columns;
    settings.questionLimit = m_questionLimit->value();
    settings.monthLimit = m_monthLimit->value();
    settings.askBeforeQuery = m_ask->isChecked();
    settings.saveChats = m_saveChats->isChecked();
    settings.save();
    accept();
}

void AiSettingsDialog::editColumns()
{
    SensitiveColumnsDialog dialog(m_columns, this);
    if (dialog.exec() == QDialog::Accepted)
        m_columns = dialog.columns();
}

SensitiveColumnsDialog::SensitiveColumnsDialog(const QStringList &columns, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Columns with Personal Data"));
    auto *intro = new QLabel(tr("One column name per line. A name matches whole words: TEL matches CUST_TEL and telNo, not HOTEL. "
                                "Use * for any characters (*_ENC), and start a line with ! for an exception (!IP_ADDR). "
                                "Names of people are not in the list: add your own columns, for example CUST_NM."),
                             this);
    intro->setWordWrap(true);
    intro->setForegroundRole(QPalette::PlaceholderText);
    m_edit = new QPlainTextEdit(columns.join(u'\n'), this);
    m_edit->setObjectName(QStringLiteral("aiSensitiveColumns"));
    m_try = new QLineEdit(this);
    m_try->setObjectName(QStringLiteral("aiTryColumn"));
    m_try->setPlaceholderText(tr("Type a column name to try it"));
    m_result = new QLabel(this);
    m_result->setObjectName(QStringLiteral("aiTryResult"));
    connect(m_try, &QLineEdit::textChanged, this, &SensitiveColumnsDialog::check);
    connect(m_edit, &QPlainTextEdit::textChanged, this, &SensitiveColumnsDialog::check);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this,
            [this] { m_edit->setPlainText(SensitiveData::defaultPatterns().join(u'\n')); });

    auto *tryRow = new QHBoxLayout;
    tryRow->addWidget(m_try, 1);
    tryRow->addWidget(m_result);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addWidget(m_edit, 1);
    layout->addLayout(tryRow);
    layout->addWidget(buttons);
    resize(460, 520);
}

QStringList SensitiveColumnsDialog::columns() const
{
    QStringList list;
    for (const QString &line : m_edit->toPlainText().split(u'\n')) {
        if (!line.trimmed().isEmpty() && !list.contains(line.trimmed()))
            list << line.trimmed();
    }
    return list;
}

void SensitiveColumnsDialog::check()
{
    const QString name = m_try->text().trimmed();
    m_result->setText(name.isEmpty() ? QString() : SensitiveData(columns()).matchesColumn(name) ? tr("Masked") : tr("Sent as it is"));
}
