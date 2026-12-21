#include "MultiRunTab.h"
#include "Icons.h"
#include "QuerySession.h"
#include "ResultPanel.h"
#include "SqlEditor.h"
#include "Theme.h"
#include "core/SqlDialect.h"
#include "core/SqlSafety.h"

#include <QCborMap>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

constexpr int kParallel = 4; // 한 번에 실행하는 연결 수

enum StatusColumn { ConnectionColumn, TypeColumn, StateColumn, RowsColumn, TimeColumn, MessageColumn };

QString preview(const QString &sql)
{
    QString text = sql.simplified();
    if (text.size() > 70)
        text = text.left(67) + QStringLiteral("...");
    return text;
}

QTableWidgetItem *cell(const QString &text)
{
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(text);
    return item;
}

} // namespace

MultiRunTab::MultiRunTab(EngineClient *engine, const QList<ConnectionProfile> &profiles, const QString &currentId,
                         SpecProvider provider, QWidget *parent)
    : QWidget(parent)
    , m_engine(engine)
    , m_provider(std::move(provider))
{
    setObjectName(QStringLiteral("multiRunTab"));

    // 왼쪽: 연결 고르기
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("multiRunFilter"));
    m_filter->setPlaceholderText(tr("Filter connections"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, &MultiRunTab::applyFilter);
    m_connections = new QListWidget(this);
    m_connections->setObjectName(QStringLiteral("multiRunConnections"));
    m_connections->setSelectionMode(QAbstractItemView::NoSelection);
    connect(m_connections, &QListWidget::itemChanged, this, &MultiRunTab::updateButtons);
    connect(m_connections, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        // 이름을 두 번 눌러도 고른다 (체크 상자는 한 번)
        if (item && !m_running)
            item->setCheckState(item->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
    });
    auto *allButton = new QToolButton(this);
    allButton->setText(tr("All"));
    allButton->setToolTip(tr("Check every connection shown"));
    connect(allButton, &QToolButton::clicked, this, [this] {
        for (int i = 0; i < m_connections->count(); ++i) {
            if (!m_connections->item(i)->isHidden())
                m_connections->item(i)->setCheckState(Qt::Checked);
        }
    });
    auto *noneButton = new QToolButton(this);
    noneButton->setText(tr("None"));
    noneButton->setToolTip(tr("Uncheck every connection"));
    connect(noneButton, &QToolButton::clicked, this, [this] {
        for (int i = 0; i < m_connections->count(); ++i)
            m_connections->item(i)->setCheckState(Qt::Unchecked);
    });
    auto *pickRow = new QHBoxLayout;
    pickRow->addWidget(new QLabel(tr("Run on:"), this), 1);
    pickRow->addWidget(allButton);
    pickRow->addWidget(noneButton);
    auto *left = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addLayout(pickRow);
    leftLayout->addWidget(m_filter);
    leftLayout->addWidget(m_connections, 1);

    // 오른쪽 위: SQL과 실행 단추
    m_editor = new SqlEditor(this);
    m_editor->setObjectName(QStringLiteral("multiRunEditor"));
    m_editor->setPlaceholderText(tr("SQL to run on every checked database (statements separated by ;)"));
    m_runButton = new QPushButton(Icons::get(QStringLiteral("run-script")), tr("Run"), this);
    m_runButton->setObjectName(QStringLiteral("multiRunRun"));
    m_runButton->setToolTip(tr("Run the script on every checked database (F5)"));
    m_runButton->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_runButton, &QPushButton::clicked, this, &MultiRunTab::run);
    m_cancelButton = new QPushButton(Icons::get(QStringLiteral("stop")), tr("Cancel"), this);
    m_cancelButton->setObjectName(QStringLiteral("multiRunCancel"));
    connect(m_cancelButton, &QPushButton::clicked, this, &MultiRunTab::cancel);
    m_autoCommit = new QCheckBox(tr("Auto-commit"), this);
    m_autoCommit->setObjectName(QStringLiteral("multiRunAutoCommit"));
    m_autoCommit->setChecked(true);
    m_autoCommit->setToolTip(tr("Commit each statement on its own. Turn it off to commit or roll back every database at the end."));
    m_maxRows = new QSpinBox(this);
    m_maxRows->setObjectName(QStringLiteral("multiRunMaxRows"));
    m_maxRows->setRange(1, 100000);
    m_maxRows->setValue(1000);
    m_maxRows->setToolTip(tr("Rows to read from each database for each result"));
    m_commitButton = new QPushButton(Icons::get(QStringLiteral("commit")), tr("Commit All"), this);
    m_commitButton->setObjectName(QStringLiteral("multiRunCommit"));
    connect(m_commitButton, &QPushButton::clicked, this, &MultiRunTab::commitAll);
    m_rollbackButton = new QPushButton(Icons::get(QStringLiteral("rollback")), tr("Rollback All"), this);
    m_rollbackButton->setObjectName(QStringLiteral("multiRunRollback"));
    connect(m_rollbackButton, &QPushButton::clicked, this, &MultiRunTab::rollbackAll);
    auto *runRow = new QHBoxLayout;
    runRow->addWidget(m_runButton);
    runRow->addWidget(m_cancelButton);
    runRow->addSpacing(12);
    runRow->addWidget(m_autoCommit);
    runRow->addSpacing(12);
    runRow->addWidget(new QLabel(tr("Rows per database:"), this));
    runRow->addWidget(m_maxRows);
    runRow->addStretch(1);
    runRow->addWidget(m_commitButton);
    runRow->addWidget(m_rollbackButton);

    auto *top = new QWidget(this);
    auto *topLayout = new QVBoxLayout(top);
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->addWidget(m_editor, 1);
    topLayout->addLayout(runRow);

    // 오른쪽 아래: 연결마다 상태, 모은 결과
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("multiRunSummary"));
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status = new QTableWidget(0, 6, this);
    m_status->setObjectName(QStringLiteral("multiRunStatus"));
    m_status->setHorizontalHeaderLabels({tr("Connection"), tr("Type"), tr("Status"), tr("Rows"), tr("Time"), tr("Message")});
    m_status->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_status->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_status->setWordWrap(false);
    m_status->verticalHeader()->hide();
    m_status->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_status->horizontalHeader()->setStretchLastSection(true);
    connect(m_status, &QTableWidget::cellActivated, this, [this](int row) {
        // 그 연결의 행만 보인다
        if (const QTableWidgetItem *item = m_status->item(row, ConnectionColumn))
            m_result->setQuickFilter(item->text());
    });
    auto *statusPage = new QWidget(this);
    auto *statusLayout = new QVBoxLayout(statusPage);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    statusLayout->addWidget(m_summary);
    statusLayout->addWidget(m_status, 1);

    m_resultLabel = new QLabel(tr("Result:"), this);
    m_resultBox = new QComboBox(this);
    m_resultBox->setObjectName(QStringLiteral("multiRunResultChoice"));
    m_resultBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    connect(m_resultBox, &QComboBox::activated, this, &MultiRunTab::showResultOf);
    m_result = new ResultPanel(this);
    m_result->setObjectName(QStringLiteral("multiRunResult"));
    connect(m_result, &ResultPanel::editRequested, this,
            [this] { m_result->editUnavailable(tr("Rows from several databases cannot be edited here.")); });
    auto *choiceRow = new QHBoxLayout;
    choiceRow->addWidget(m_resultLabel);
    choiceRow->addWidget(m_resultBox);
    choiceRow->addStretch(1);
    auto *resultPage = new QWidget(this);
    auto *resultLayout = new QVBoxLayout(resultPage);
    resultLayout->setContentsMargins(0, 0, 0, 0);
    resultLayout->addLayout(choiceRow);
    resultLayout->addWidget(m_result, 1);

    auto *bottom = new QSplitter(Qt::Vertical, this);
    bottom->addWidget(statusPage);
    bottom->addWidget(resultPage);
    bottom->setStretchFactor(0, 1);
    bottom->setStretchFactor(1, 3);
    bottom->setChildrenCollapsible(false);

    auto *right = new QSplitter(Qt::Vertical, this);
    right->addWidget(top);
    right->addWidget(bottom);
    right->setStretchFactor(0, 2);
    right->setStretchFactor(1, 3);
    right->setChildrenCollapsible(false);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 4);
    splitter->setChildrenCollapsible(false);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addWidget(splitter, 1);

    fillConnections(profiles, currentId.isEmpty() ? QStringList{} : QStringList{currentId});
    if (const ConnectionProfile *current = [&]() -> const ConnectionProfile * {
            for (const ConnectionProfile &p : profiles) {
                if (p.id == currentId)
                    return &p;
            }
            return nullptr;
        }())
        m_editor->setDialect(sqlDialectFor(current->type));
    m_resultLabel->hide();
    m_resultBox->hide();
    setSummary(tr("Check the databases, write the SQL and run it (F5). Each database runs it in its own session."));
    updateButtons();
}

MultiRunTab::~MultiRunTab()
{
    // 세션은 끊으면서 상태 신호를 보낸다: 이 탭의 멤버가 없어지기 전에 먼저 지운다
    for (QuerySession *session : std::as_const(m_sessions)) {
        session->disconnect(this);
        delete session;
    }
    m_sessions.clear();
}

void MultiRunTab::fillConnections(const QList<ConnectionProfile> &profiles, const QStringList &checked)
{
    m_profiles = profiles;
    QSignalBlocker block(m_connections);
    m_connections->clear();
    for (const ConnectionProfile &profile : profiles) {
        QString text = profile.name;
        if (profile.environment != Environment::None)
            text += QStringLiteral("  · ") + Env::name(profile.environment);
        if (profile.readOnly)
            text += QStringLiteral("  · ") + tr("read-only");
        auto *item = new QListWidgetItem(Icons::get(QStringLiteral("database")), text, m_connections);
        item->setData(Qt::UserRole, profile.id);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(checked.contains(profile.id) ? Qt::Checked : Qt::Unchecked);
        item->setToolTip(QStringLiteral("%1\n%2 %3@%4:%5/%6")
                             .arg(profile.name, Db::typeName(profile.type), profile.user, profile.host)
                             .arg(profile.port)
                             .arg(profile.database));
        const QColor color = Env::color(profile.environment);
        if (color.isValid() && profile.environment == Environment::Production)
            item->setForeground(color);
    }
    applyFilter();
}

void MultiRunTab::setProfiles(const QList<ConnectionProfile> &profiles)
{
    fillConnections(profiles, checkedConnections());
    updateButtons();
}

void MultiRunTab::applyFilter()
{
    const QString filter = m_filter->text().trimmed();
    for (int i = 0; i < m_connections->count(); ++i) {
        QListWidgetItem *item = m_connections->item(i);
        item->setHidden(!filter.isEmpty() && !item->text().contains(filter, Qt::CaseInsensitive)
                        && !item->toolTip().contains(filter, Qt::CaseInsensitive));
    }
}

void MultiRunTab::setSql(const QString &sql)
{
    m_editor->setPlainText(sql);
}

QString MultiRunTab::sql() const
{
    return m_editor->toPlainText();
}

void MultiRunTab::setChecked(const QString &connectionId, bool checked)
{
    for (int i = 0; i < m_connections->count(); ++i) {
        if (m_connections->item(i)->data(Qt::UserRole).toString() == connectionId)
            m_connections->item(i)->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    }
}

QStringList MultiRunTab::checkedConnections() const
{
    QStringList ids;
    for (int i = 0; i < m_connections->count(); ++i) {
        if (m_connections->item(i)->checkState() == Qt::Checked)
            ids << m_connections->item(i)->data(Qt::UserRole).toString();
    }
    return ids;
}

bool MultiRunTab::hasPendingTransactions() const
{
    for (const QuerySession *session : m_sessions) {
        if (session->hasPendingTransaction() || session->hasOpenTransaction())
            return true;
    }
    return false;
}

MultiRunTab::Target *MultiRunTab::target(const QString &connectionId)
{
    for (Target &t : m_targets) {
        if (t.profile.id == connectionId)
            return &t;
    }
    return nullptr;
}

const MultiRunTab::Target *MultiRunTab::target(const QString &connectionId) const
{
    for (const Target &t : m_targets) {
        if (t.profile.id == connectionId)
            return &t;
    }
    return nullptr;
}

MultiRunTab::State MultiRunTab::stateOf(const QString &connectionId) const
{
    const Target *t = target(connectionId);
    return t ? t->state : State::Waiting;
}

QString MultiRunTab::messageOf(const QString &connectionId) const
{
    const Target *t = target(connectionId);
    return t ? t->message : QString();
}

QString MultiRunTab::summaryText() const
{
    return m_summary->text();
}

void MultiRunTab::setSummary(const QString &text, bool error)
{
    m_summary->setText(text);
    m_summary->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
}

bool MultiRunTab::confirm(const QString &question)
{
    if (m_confirmHook)
        return m_confirmHook(question);
    return QMessageBox::warning(this, tr("Run on Multiple Databases"), question, QMessageBox::Yes | QMessageBox::Cancel,
                                QMessageBox::Cancel)
           == QMessageBox::Yes;
}

void MultiRunTab::updateButtons()
{
    const bool pending = hasPendingTransactions();
    m_runButton->setEnabled(!m_running && !checkedConnections().isEmpty());
    m_cancelButton->setVisible(m_running);
    m_commitButton->setVisible(!m_autoCommit->isChecked() || pending);
    m_rollbackButton->setVisible(!m_autoCommit->isChecked() || pending);
    m_commitButton->setEnabled(!m_running && pending);
    m_rollbackButton->setEnabled(!m_running && pending);
    m_autoCommit->setEnabled(!m_running && !pending);
    m_connections->setEnabled(!m_running);
}

QuerySession *MultiRunTab::sessionFor(const QString &connectionId)
{
    if (QuerySession *session = m_sessions.value(connectionId))
        return session;
    auto *session = new QuerySession(m_engine, this);
    connect(session, &QuerySession::message, this, [this, connectionId](const QString &line, bool isError) {
        Target *t = target(connectionId);
        if (!t || !isError)
            return;
        t->lastError = line;
        m_result->appendLog(QStringLiteral("[%1] %2").arg(t->profile.name, line), true);
    });
    connect(session, &QuerySession::resultStarted, this, [this, connectionId](const QCborArray &columns) {
        if (Target *t = target(connectionId)) {
            t->pendingResultSet = true;
            t->pendingColumns = columns;
            t->pendingRows = {};
            t->pendingHasMore = false;
        }
    });
    connect(session, &QuerySession::rowsReceived, this, [this, connectionId](const QCborArray &rows, bool hasMore) {
        if (Target *t = target(connectionId)) {
            t->pendingRows = rows;
            t->pendingHasMore = hasMore;
        }
    });
    connect(session, &QuerySession::statementFinished, this,
            [this, connectionId](const SqlStatement &, bool ok, qint64, qint64 rows, const QString &error) {
                onStatementFinished(connectionId, ok, rows, error);
            });
    connect(session, &QuerySession::stateChanged, this, [this, connectionId] { onSessionState(connectionId); });
    m_sessions.insert(connectionId, session);
    return session;
}

void MultiRunTab::run()
{
    if (m_running)
        return;
    const QString script = m_editor->toPlainText();
    if (script.trimmed().isEmpty()) {
        setSummary(tr("Write the SQL to run."), true);
        return;
    }
    const QStringList ids = checkedConnections();
    if (ids.isEmpty()) {
        setSummary(tr("Check the databases to run it on."), true);
        return;
    }
    if (hasPendingTransactions()) {
        setSummary(tr("The last run left changes that are not committed: commit or roll them back first."), true);
        return;
    }

    QList<Target> targets;
    bool modifies = false;
    bool unfiltered = false;
    QStringList production;
    QStringList readOnly;
    QStringList writable;
    for (const QString &id : ids) {
        const auto found = std::find_if(m_profiles.cbegin(), m_profiles.cend(), [&](const ConnectionProfile &p) { return p.id == id; });
        if (found == m_profiles.cend())
            continue;
        Target t;
        t.profile = *found;
        t.statements = SqlSplitter::split(script, sqlDialectFor(found->type));
        bool mayModify = false;
        for (const SqlStatement &statement : std::as_const(t.statements)) {
            mayModify = mayModify || SqlSafety::mayModify(statement.text);
            unfiltered = unfiltered || SqlSafety::isUnfilteredUpdateOrDelete(statement.text);
        }
        if (mayModify) {
            modifies = true;
            if (found->readOnly) {
                t.state = State::Skipped;
                t.message = tr("Read-only connection: not run, the script can change data.");
                readOnly << found->name;
            } else {
                writable << found->name;
                if (found->environment == Environment::Production)
                    production << found->name;
            }
        }
        targets.append(t);
    }
    if (modifies && !writable.isEmpty()) {
        QString question = tr("This script can change data or structure. Run it on %n database(s)?", nullptr, int(writable.size()))
                           + QStringLiteral("\n\n") + writable.join(QStringLiteral(", "));
        if (!production.isEmpty())
            question += QStringLiteral("\n\n") + tr("PRODUCTION: %1").arg(production.join(QStringLiteral(", ")));
        if (unfiltered)
            question += QStringLiteral("\n\n") + tr("It has an UPDATE or DELETE without a WHERE clause: it changes every row.");
        if (!readOnly.isEmpty())
            question += QStringLiteral("\n\n") + tr("Not run on read-only connections: %1").arg(readOnly.join(QStringLiteral(", ")));
        if (!m_autoCommit->isChecked())
            question += QStringLiteral("\n\n") + tr("Auto-commit is off: commit or roll back every database at the end.");
        if (!confirm(question))
            return;
    }

    // 접속 설정 (비밀번호를 물을 수 있다)
    const bool autoCommit = m_autoCommit->isChecked();
    for (Target &t : targets) {
        if (t.state == State::Skipped)
            continue;
        if (t.statements.isEmpty()) {
            t.state = State::Skipped;
            t.message = tr("Nothing to run.");
        } else if (!m_provider || !m_provider(t.profile, autoCommit, &t.spec)) {
            t.state = State::Skipped;
            t.message = tr("Not run: no password.");
        }
    }

    m_targets = targets;
    m_running = true;
    m_cancelled = false;
    m_runTimer.start();
    m_result->clearLog();
    m_result->startResult({});
    m_choices.clear();
    m_resultBox->clear();
    m_resultLabel->hide();
    m_resultBox->hide();
    m_status->clearContents();
    m_status->setRowCount(int(m_targets.size()));
    for (int row = 0; row < m_targets.size(); ++row) {
        const Target &t = m_targets.at(row);
        m_status->setItem(row, ConnectionColumn, cell(t.profile.name));
        m_status->setItem(row, TypeColumn, cell(Db::typeName(t.profile.type)));
        for (int column = StateColumn; column <= MessageColumn; ++column)
            m_status->setItem(row, column, cell({}));
        updateStatusRow(t);
    }
    m_status->resizeColumnToContents(ConnectionColumn);
    m_status->resizeColumnToContents(TypeColumn);
    setSummary(tr("Running on %n database(s)...", nullptr, int(m_targets.size())));
    updateButtons();
    startNext();
}

void MultiRunTab::startNext()
{
    if (!m_running)
        return;
    int active = 0;
    for (const Target &t : std::as_const(m_targets)) {
        if (t.state == State::Connecting || t.state == State::Running)
            ++active;
    }
    for (Target &t : m_targets) {
        if (active >= kParallel || m_cancelled)
            break;
        if (t.state != State::Waiting)
            continue;
        ++active;
        startTarget(t);
    }
    for (const Target &t : std::as_const(m_targets)) {
        if (t.state == State::Waiting || t.state == State::Connecting || t.state == State::Running)
            return;
    }
    finishRun();
}

void MultiRunTab::startTarget(Target &t)
{
    t.timer.start();
    QuerySession *session = sessionFor(t.profile.id);
    const QString id = t.profile.id;
    if (session->isConnected()) {
        if (session->autoCommit() != m_autoCommit->isChecked())
            session->setAutoCommit(m_autoCommit->isChecked());
        runTarget(id);
        return;
    }
    t.state = State::Connecting;
    updateStatusRow(t);
    QPointer<MultiRunTab> self(this);
    session->connectTo(t.spec, id, [self, id](bool ok) {
        if (!self)
            return;
        Target *t = self->target(id);
        if (!t || t->state != State::Connecting)
            return;
        if (!ok) {
            self->finishTarget(*t, State::Failed,
                               t->lastError.isEmpty() ? tr("Could not connect.") : tr("Could not connect: %1").arg(t->lastError));
            return;
        }
        if (self->m_cancelled) {
            self->finishTarget(*t, State::Cancelled, tr("Cancelled."));
            return;
        }
        self->runTarget(id);
    });
}

void MultiRunTab::runTarget(const QString &connectionId)
{
    Target *t = target(connectionId);
    QuerySession *session = m_sessions.value(connectionId);
    if (!t || !session)
        return;
    t->state = State::Running;
    updateStatusRow(*t);
    session->run(t->statements, m_maxRows->value(), t->profile.queryTimeoutSec);
    if (!session->isBusy()) // 실행하지 못했다 (연결이 끊긴 사이 등)
        finishTarget(*t, State::Failed, t->lastError.isEmpty() ? tr("Could not run.") : t->lastError);
}

void MultiRunTab::onStatementFinished(const QString &connectionId, bool ok, qint64 rows, const QString &error)
{
    Target *t = target(connectionId);
    if (!t || t->state != State::Running)
        return;
    Result result;
    result.ok = ok;
    result.error = error;
    if (ok && t->pendingResultSet) {
        result.resultSet = true;
        result.columns = t->pendingColumns;
        result.rows = t->pendingRows;
        result.hasMore = t->pendingHasMore;
        t->rows = result.rows.size();
    } else if (ok && rows >= 0) {
        result.affected = rows;
        t->affected = qMax<qint64>(0, t->affected) + rows;
    }
    t->pendingResultSet = false;
    t->pendingColumns = {};
    t->pendingRows = {};
    t->pendingHasMore = false;
    t->results.append(result);
    updateStatusRow(*t);
}

void MultiRunTab::onSessionState(const QString &connectionId)
{
    Target *t = target(connectionId);
    QuerySession *session = m_sessions.value(connectionId);
    if (t && session && t->state == State::Running && !session->isBusy()) {
        bool failed = false;
        QString error;
        for (const Result &result : std::as_const(t->results)) {
            if (!result.ok) {
                failed = true;
                error = result.error;
            }
        }
        if (failed) {
            finishTarget(*t, State::Failed, error);
        } else if (t->results.size() < t->statements.size()) {
            finishTarget(*t, State::Cancelled, tr("Stopped after %1 of %2 statements.").arg(t->results.size()).arg(t->statements.size()));
        } else {
            QStringList parts;
            parts << tr("%n statement(s)", nullptr, int(t->statements.size()));
            if (t->affected >= 0)
                parts << tr("%n row(s) affected", nullptr, int(t->affected));
            if (!t->results.isEmpty() && t->results.last().hasMore)
                parts << tr("more rows not read");
            finishTarget(*t, State::Done, parts.join(QStringLiteral(", ")));
        }
        return;
    }
    if (t)
        updateStatusRow(*t);
    if (!m_running) {
        updateButtons();
        emit transactionStateChanged();
    }
}

void MultiRunTab::finishTarget(Target &t, State state, const QString &message)
{
    t.state = state;
    if (!message.isEmpty())
        t.message = message;
    t.elapsedMs = t.timer.isValid() ? t.timer.elapsed() : 0;
    updateStatusRow(t);
    startNext();
}

void MultiRunTab::cancel()
{
    if (!m_running)
        return;
    m_cancelled = true;
    for (Target &t : m_targets) {
        if (t.state == State::Waiting) {
            t.state = State::Cancelled;
            t.message = tr("Cancelled.");
            updateStatusRow(t);
        } else if (t.state == State::Running) {
            if (QuerySession *session = m_sessions.value(t.profile.id))
                session->cancel();
        }
    }
    setSummary(tr("Cancelling..."));
    startNext();
}

void MultiRunTab::finishRun()
{
    if (!m_running)
        return;
    m_running = false;
    int succeeded = 0;
    int failed = 0;
    int skipped = 0;
    for (const Target &t : std::as_const(m_targets)) {
        if (t.state == State::Done)
            ++succeeded;
        else if (t.state == State::Failed)
            ++failed;
        else
            ++skipped;
    }
    buildResultChoices();
    QString text = tr("Done in %1 ms: %2 succeeded, %3 failed, %4 not run.")
                       .arg(m_runTimer.elapsed())
                       .arg(succeeded)
                       .arg(failed)
                       .arg(skipped);
    if (hasPendingTransactions())
        text += u' ' + tr("Changes are not committed yet: Commit All or Rollback All.");
    setSummary(text, failed > 0);
    updateButtons();
    emit transactionStateChanged();
    emit runFinished(succeeded, failed, skipped);
}

void MultiRunTab::updateStatusRow(const Target &t)
{
    int row = -1;
    for (int i = 0; i < m_targets.size(); ++i) {
        if (&m_targets.at(i) == &t)
            row = i;
    }
    if (row < 0 || row >= m_status->rowCount() || !m_status->item(row, StateColumn))
        return;
    QString state;
    switch (t.state) {
    case State::Waiting: state = tr("Waiting"); break;
    case State::Connecting: state = tr("Connecting"); break;
    case State::Running: state = tr("Running %1/%2").arg(t.results.size() + 1).arg(t.statements.size()); break;
    case State::Done: state = tr("Done"); break;
    case State::Failed: state = tr("Failed"); break;
    case State::Skipped: state = tr("Not run"); break;
    case State::Cancelled: state = tr("Cancelled"); break;
    }
    const QuerySession *session = m_sessions.value(t.profile.id);
    if (session && (t.state == State::Done || t.state == State::Failed || t.state == State::Cancelled)
        && (session->hasPendingTransaction() || session->hasOpenTransaction()))
        state += tr(" · not committed");
    m_status->item(row, StateColumn)->setText(state);
    m_status->item(row, StateColumn)->setForeground(t.state == State::Failed ? QBrush(Theme::warningTextColor()) : QBrush());
    const bool hasRows = std::any_of(t.results.cbegin(), t.results.cend(), [](const Result &r) { return r.resultSet; });
    m_status->item(row, RowsColumn)->setText(hasRows ? QString::number(t.rows) : t.affected >= 0 ? QString::number(t.affected) : QString());
    m_status->item(row, TimeColumn)->setText(t.elapsedMs > 0 ? tr("%1 ms").arg(t.elapsedMs) : QString());
    m_status->item(row, MessageColumn)->setText(t.message.section(u'\n', 0, 0));
    m_status->item(row, MessageColumn)->setToolTip(t.message);
}

void MultiRunTab::buildResultChoices()
{
    // 결과 집합이 있는 문장마다 하나 (문장 차례는 연결마다 나눈 차례)
    int statements = 0;
    for (const Target &t : std::as_const(m_targets))
        statements = qMax(statements, int(t.results.size()));
    m_choices.clear();
    m_resultBox->clear();
    for (int index = 0; index < statements; ++index) {
        QString text;
        for (const Target &t : std::as_const(m_targets)) {
            if (index < t.results.size() && t.results.at(index).resultSet) {
                text = preview(t.statements.value(index).text);
                break;
            }
        }
        if (text.isEmpty())
            continue;
        m_choices << index;
        m_resultBox->addItem(QStringLiteral("%1. %2").arg(index + 1).arg(text));
    }
    m_resultLabel->setVisible(m_choices.size() > 1);
    m_resultBox->setVisible(m_choices.size() > 1);
    if (m_choices.isEmpty()) {
        m_result->showLog();
        return;
    }
    m_resultBox->setCurrentIndex(int(m_choices.size()) - 1);
    showResultOf(int(m_choices.size()) - 1);
}

int MultiRunTab::resultCount() const
{
    return int(m_choices.size());
}

void MultiRunTab::showResultOf(int choice)
{
    if (choice < 0 || choice >= m_choices.size())
        return;
    const int index = m_choices.at(choice);
    // 컬럼은 이름으로 맞춘다. 한 결과 안에 같은 이름이 또 있으면 몇 번째인지로 가른다
    QCborArray columns;
    QCborMap first;
    first.insert(QStringLiteral("name"), tr("Connection"));
    first.insert(QStringLiteral("typeName"), QStringLiteral("VARCHAR"));
    columns.append(first);
    QHash<QString, int> places;
    const auto keysOf = [](const QCborArray &resultColumns) {
        QStringList keys;
        QHash<QString, int> seen;
        for (const QCborValue &value : resultColumns) {
            const QString name = value.toMap().value(QStringLiteral("name")).toString();
            const int n = seen[name.toLower()]++;
            keys << (n == 0 ? name.toLower() : name.toLower() + u'\x01' + QString::number(n));
        }
        return keys;
    };
    for (const Target &t : std::as_const(m_targets)) {
        if (index >= t.results.size() || !t.results.at(index).resultSet)
            continue;
        const QCborArray resultColumns = t.results.at(index).columns;
        const QStringList keys = keysOf(resultColumns);
        for (int c = 0; c < keys.size(); ++c) {
            if (places.contains(keys.at(c)))
                continue;
            places.insert(keys.at(c), int(columns.size()));
            columns.append(resultColumns.at(c));
        }
    }
    QCborArray rows;
    for (const Target &t : std::as_const(m_targets)) {
        if (index >= t.results.size() || !t.results.at(index).resultSet)
            continue;
        const Result &result = t.results.at(index);
        const QStringList keys = keysOf(result.columns);
        for (const QCborValue &value : result.rows) {
            const QCborArray source = value.toArray();
            QCborArray row;
            for (int c = 0; c < columns.size(); ++c)
                row.append(QCborValue(QCborValue::Null));
            row[0] = t.profile.name;
            for (int c = 0; c < keys.size() && c < source.size(); ++c)
                row[places.value(keys.at(c))] = source.at(c);
            rows.append(row);
        }
    }
    m_result->startResult(columns);
    m_result->appendRows(rows, false);
    m_result->showResult();
}

void MultiRunTab::commitAll()
{
    for (QuerySession *session : std::as_const(m_sessions)) {
        if (session->hasPendingTransaction() || session->hasOpenTransaction())
            session->commit();
    }
    setSummary(tr("Committed on every database."));
}

void MultiRunTab::rollbackAll()
{
    for (QuerySession *session : std::as_const(m_sessions)) {
        if (session->hasPendingTransaction() || session->hasOpenTransaction())
            session->rollback();
    }
    setSummary(tr("Rolled back on every database."));
}
