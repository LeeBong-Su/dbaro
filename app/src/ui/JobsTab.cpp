#include "JobsTab.h"
#include "QuerySession.h"
#include "Theme.h"
#include "core/SqlIdentifiers.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QLocale>
#include <QPointer>
#include <QSet>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

enum Column { OwnerColumn, NameColumn, KindColumn, StateColumn, ScheduleColumn, LastColumn, DurationColumn, ResultColumn, NextColumn,
              RunsColumn, FailuresColumn, CommentsColumn };
enum RunColumn { StartColumn, EndColumn, RunDurationColumn, StatusColumn, ErrorColumn, MessageColumn };

QString str(const QCborMap &map, const char *key)
{
    return map.value(QLatin1String(key)).toString();
}

QString kindLabel(const QString &kind)
{
    if (kind == u"scheduler")
        return JobsTab::tr("Scheduler");
    if (kind == u"dbms_job")
        return QStringLiteral("DBMS_JOB");
    if (kind == u"pg_cron")
        return QStringLiteral("pg_cron");
    if (kind == u"pgagent")
        return QStringLiteral("pgAgent");
    if (kind == u"event")
        return JobsTab::tr("Event");
    return kind;
}

QString keyOf(const QCborMap &job)
{
    return str(job, "kind") + u'|' + str(job, "id");
}

} // namespace

QString JobsTab::formatDuration(double seconds)
{
    if (seconds < 60)
        return tr("%1 s").arg(QLocale().toString(seconds, 'f', seconds < 10 ? 1 : 0));
    const qint64 total = qRound64(seconds);
    if (total < 3600)
        return tr("%1 min %2 s").arg(total / 60).arg(total % 60);
    return tr("%1 h %2 min").arg(total / 3600).arg((total % 3600) / 60);
}

QString JobsTab::resultLabel(const QString &status)
{
    if (status == u"succeeded")
        return tr("Succeeded");
    if (status == u"failed")
        return tr("Failed");
    if (status == u"running")
        return tr("Running");
    if (status == u"stopped")
        return tr("Stopped");
    if (status == u"aborted")
        return tr("Aborted");
    return status;
}

QString JobsTab::jobScript(DbType type, const QCborMap &job, Action action)
{
    const QString kind = str(job, "kind");
    const QString id = str(job, "id");
    const QString header = tr("-- Review before running: %1 %2").arg(kindLabel(kind), str(job, "name")) + u'\n';
    if (kind == u"scheduler") {
        const QString name = u'\'' + SqlIdentifiers::qualified(str(job, "owner"), str(job, "name"), SqlDialect::Oracle).replace(u'\'', QLatin1String("''")) + u'\'';
        QString call;
        switch (action) {
        case Action::RunNow:
            call = QStringLiteral("DBMS_SCHEDULER.RUN_JOB(job_name => %1, use_current_session => FALSE)").arg(name);
            break;
        case Action::Enable:
            call = QStringLiteral("DBMS_SCHEDULER.ENABLE(%1)").arg(name);
            break;
        case Action::Disable:
            call = QStringLiteral("DBMS_SCHEDULER.DISABLE(%1)").arg(name);
            break;
        case Action::Drop:
            call = QStringLiteral("DBMS_SCHEDULER.DROP_JOB(%1)").arg(name);
            break;
        }
        return header + QStringLiteral("BEGIN\n  %1;\nEND;\n/\n").arg(call);
    }
    if (kind == u"dbms_job") {
        QString call;
        switch (action) {
        case Action::RunNow:
            call = QStringLiteral("DBMS_JOB.RUN(%1)").arg(id);
            break;
        case Action::Enable:
            call = QStringLiteral("DBMS_JOB.BROKEN(%1, FALSE)").arg(id);
            break;
        case Action::Disable:
            call = QStringLiteral("DBMS_JOB.BROKEN(%1, TRUE)").arg(id);
            break;
        case Action::Drop:
            call = QStringLiteral("DBMS_JOB.REMOVE(%1)").arg(id);
            break;
        }
        return header + tr("-- DBMS_JOB changes only the jobs of the user running it, and needs a COMMIT.") + u'\n'
               + QStringLiteral("BEGIN\n  %1;\nEND;\n/\nCOMMIT;\n").arg(call);
    }
    if (kind == u"pg_cron") {
        switch (action) {
        case Action::RunNow:
            return header + tr("-- pg_cron cannot start a job now. This is the command it runs (in the database %1):").arg(str(job, "database"))
                   + u'\n' + str(job, "action") + u'\n';
        case Action::Enable:
            return header + QStringLiteral("SELECT cron.alter_job(%1, active := true);\n").arg(id);
        case Action::Disable:
            return header + QStringLiteral("SELECT cron.alter_job(%1, active := false);\n").arg(id);
        case Action::Drop:
            return header + QStringLiteral("SELECT cron.unschedule(%1);\n").arg(id);
        }
    }
    if (kind == u"pgagent") {
        switch (action) {
        case Action::RunNow:
            return header + QStringLiteral("UPDATE pgagent.pga_job SET jobnextrun = now() WHERE jobid = %1;\n").arg(id);
        case Action::Enable:
            return header + QStringLiteral("UPDATE pgagent.pga_job SET jobenabled = true WHERE jobid = %1;\n").arg(id);
        case Action::Disable:
            return header + QStringLiteral("UPDATE pgagent.pga_job SET jobenabled = false WHERE jobid = %1;\n").arg(id);
        case Action::Drop:
            return header + QStringLiteral("DELETE FROM pgagent.pga_job WHERE jobid = %1;\n").arg(id);
        }
    }
    // MySQL·MariaDB 이벤트
    const QString name = SqlIdentifiers::qualified(str(job, "owner"), str(job, "name"), sqlDialectFor(type));
    switch (action) {
    case Action::RunNow:
        return header + tr("-- An event cannot be started by hand. This is what it runs:") + u'\n' + str(job, "action") + u'\n';
    case Action::Enable:
        return header + QStringLiteral("ALTER EVENT %1 ENABLE;\n").arg(name);
    case Action::Disable:
        return header + QStringLiteral("ALTER EVENT %1 DISABLE;\n").arg(name);
    case Action::Drop:
        return header + QStringLiteral("DROP EVENT %1;\n").arg(name);
    }
    return header;
}

JobsTab::JobsTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent)
    : DbToolTab(engine, profile, parent)
{
    setObjectName(QStringLiteral("jobsTab"));
    m_filter = new QLineEdit(this);
    m_filter->setObjectName(QStringLiteral("jobsFilter"));
    m_filter->setPlaceholderText(tr("Filter by owner, name, schedule or action"));
    m_filter->setClearButtonEnabled(true);
    connect(m_filter, &QLineEdit::textChanged, this, &JobsTab::applyFilter);
    m_failedOnly = new QCheckBox(tr("Failed only"), this);
    m_failedOnly->setObjectName(QStringLiteral("jobsFailedOnly"));
    m_failedOnly->setToolTip(tr("Only the jobs whose last run failed"));
    connect(m_failedOnly, &QCheckBox::toggled, this, &JobsTab::applyFilter);
    m_system = new QCheckBox(tr("System jobs"), this);
    m_system->setObjectName(QStringLiteral("jobsSystem"));
    m_system->setToolTip(tr("Also list the jobs of the schemas Oracle maintains (SYS and others)"));
    m_system->setVisible(profile.type == DbType::Oracle || profile.type == DbType::Tibero);
    connect(m_system, &QCheckBox::toggled, this, [this] {
        m_keep = keyOf(selectedJob());
        loadJobs();
    });
    m_refresh = new QPushButton(tr("Refresh"), this);
    m_refresh->setToolTip(tr("Read the jobs again (F5)"));
    m_refresh->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_refresh, &QPushButton::clicked, this, &JobsTab::refresh);
    statusLabel()->setObjectName(QStringLiteral("jobsStatus"));

    auto *header = new QHBoxLayout;
    header->addWidget(m_filter, 1);
    header->addWidget(m_failedOnly);
    header->addWidget(m_system);
    header->addWidget(m_refresh);

    m_table = makeTable({tr("Owner"), tr("Name"), tr("Kind"), tr("State"), tr("Schedule"), tr("Last Run"), tr("Duration"), tr("Result"),
                         tr("Next Run"), tr("Runs"), tr("Failures"), tr("Comments")},
                        QStringLiteral("jobsTable"), this);
    m_table->horizontalHeader()->setSortIndicator(OwnerColumn, Qt::AscendingOrder);
    m_table->setColumnWidth(NameColumn, 220);
    m_table->setColumnWidth(ScheduleColumn, 220);
    m_table->setColumnWidth(LastColumn, 140);
    m_table->setColumnWidth(NextColumn, 140);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
        updateButtons();
        loadRuns();
    });
    connect(m_table, &QTableWidget::cellActivated, this, [this] {
        if (m_edit->isEnabled())
            editSelected();
    });

    m_runsTable = makeTable({tr("Start"), tr("End"), tr("Duration"), tr("Result"), tr("Error"), tr("Message")}, QStringLiteral("jobsRuns"), this);
    m_runsTable->setSortingEnabled(false); // 최근 것부터
    m_action = new QPlainTextEdit(this);
    m_action->setObjectName(QStringLiteral("jobsAction"));
    m_action->setReadOnly(true);
    m_action->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_detailTabs = new QTabWidget(this);
    m_detailTabs->setObjectName(QStringLiteral("jobsDetailTabs"));
    m_detailTabs->addTab(m_runsTable, tr("Run History"));
    m_detailTabs->addTab(m_action, tr("Definition"));
    m_detailTitle = new QLabel(tr("Choose a job to see its run history and what it runs."), this);
    m_detailTitle->setObjectName(QStringLiteral("jobsDetailTitle"));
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
    m_script->setObjectName(QStringLiteral("jobsScript"));
    m_script->setText(tr("Script"));
    m_script->setToolTip(tr("Open a statement that runs, enables, disables or drops the selected job in a query tab (it is not run)"));
    m_script->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(m_script);
    menu->addAction(tr("Run Now"), this, [this] { openScript(Action::RunNow); });
    menu->addAction(tr("Enable"), this, [this] { openScript(Action::Enable); });
    menu->addAction(tr("Disable"), this, [this] { openScript(Action::Disable); });
    menu->addSeparator();
    menu->addAction(tr("Drop"), this, [this] { openScript(Action::Drop); });
    m_script->setMenu(menu);
    m_edit = new QPushButton(tr("Edit Source"), this);
    m_edit->setObjectName(QStringLiteral("jobsEdit"));
    m_edit->setToolTip(tr("Open the definition of the selected event in a query tab"));
    m_edit->setVisible(profile.type == DbType::MySQL || profile.type == DbType::MariaDB);
    connect(m_edit, &QPushButton::clicked, this, &JobsTab::editSelected);

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_script);
    buttons->addWidget(m_edit);
    buttons->addSpacing(12);
    buttons->addWidget(statusLabel(), 1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    layout->addLayout(buttons);
    updateButtons();
}

void JobsTab::start(const ConnectSpec &spec)
{
    startSession(spec);
    loadJobs();
}

void JobsTab::refresh()
{
    m_keep = keyOf(selectedJob());
    m_runsFor.clear(); // 고른 작업의 기록도 다시
    loadJobs();
}

void JobsTab::setIncludeSystem(bool on)
{
    m_system->setChecked(on);
}

void JobsTab::loadJobs()
{
    if (!isStarted() || m_loading)
        return;
    m_loading = true;
    setStatus(tr("Reading jobs..."));
    QPointer<JobsTab> self(this);
    call(
        QStringLiteral("jobs"), QCborMap{{QStringLiteral("includeSystem"), m_system->isChecked()}},
        [self](const QCborMap &result) {
            if (!self)
                return;
            self->m_loading = false;
            self->m_jobs = result.value(QStringLiteral("jobs")).toArray();
            QStringList notes;
            for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
                notes << note.toString();
            self->setNotes(notes);
            self->m_loaded = true;
            self->showJobs();
            emit self->loaded();
        },
        [self](const EngineError &) {
            if (self)
                self->m_loading = false;
        });
}

void JobsTab::showJobs()
{
    const QColor warning = Theme::warningTextColor();
    QSet<QString> kinds;
    QPalette palette = m_table->palette();
    const QColor dim = palette.color(QPalette::Disabled, QPalette::Text);
    fill(m_table, int(m_jobs.size()), [&](int r) {
        const QCborMap job = m_jobs.at(r).toMap();
        kinds.insert(str(job, "kind"));
        auto *owner = textItem(str(job, "owner"));
        owner->setData(Qt::UserRole, r);
        auto *name = textItem(str(job, "name"));
        const bool enabled = job.value(QStringLiteral("enabled")).toBool();
        auto *state = textItem(str(job, "state"));
        if (!enabled) {
            name->setForeground(dim);
            state->setForeground(dim);
        }
        const QString status = str(job, "lastStatus");
        auto *result = textItem(resultLabel(status), str(job, "lastError"));
        if (status == u"failed") {
            result->setForeground(warning);
            name->setForeground(warning);
        }
        QCborValue duration = job.value(QStringLiteral("lastDuration"));
        auto *durationItem = new NumberTableItem;
        durationItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        if (duration.isDouble() || duration.isInteger()) {
            durationItem->setData(Qt::UserRole, duration.toDouble());
            durationItem->setText(formatDuration(duration.toDouble()));
        }
        auto *failures = numberItem(job.value(QStringLiteral("failures")));
        if (job.value(QStringLiteral("failures")).toInteger() > 0)
            failures->setForeground(warning);
        m_table->setItem(r, OwnerColumn, owner);
        m_table->setItem(r, NameColumn, name);
        m_table->setItem(r, KindColumn, textItem(kindLabel(str(job, "kind"))));
        m_table->setItem(r, StateColumn, state);
        m_table->setItem(r, ScheduleColumn, textItem(str(job, "schedule")));
        m_table->setItem(r, LastColumn, textItem(str(job, "lastStart")));
        m_table->setItem(r, DurationColumn, durationItem);
        m_table->setItem(r, ResultColumn, result);
        m_table->setItem(r, NextColumn, textItem(str(job, "nextRun")));
        m_table->setItem(r, RunsColumn, numberItem(job.value(QStringLiteral("runs"))));
        m_table->setItem(r, FailuresColumn, failures);
        m_table->setItem(r, CommentsColumn, textItem(str(job, "comments")));
    });
    m_table->setColumnHidden(KindColumn, kinds.size() < 2);
    const bool events = kinds.size() == 1 && kinds.contains(QStringLiteral("event"));
    m_table->setColumnHidden(DurationColumn, events);
    m_table->setColumnHidden(ResultColumn, events);
    m_table->setColumnHidden(RunsColumn, events);
    m_table->setColumnHidden(FailuresColumn, events);
    applyFilter();
    if (!m_keep.isEmpty()) {
        for (int r = 0; r < m_table->rowCount(); ++r) {
            if (keyOf(m_jobs.at(m_table->item(r, OwnerColumn)->data(Qt::UserRole).toInt()).toMap()) == m_keep) {
                m_table->selectRow(r);
                break;
            }
        }
        m_keep.clear();
    }
    updateButtons();
}

void JobsTab::applyFilter()
{
    const QString text = m_filter->text().trimmed();
    const bool failedOnly = m_failedOnly->isChecked();
    for (int r = 0; r < m_table->rowCount(); ++r) {
        const QCborMap job = m_jobs.at(m_table->item(r, OwnerColumn)->data(Qt::UserRole).toInt()).toMap();
        bool show = !failedOnly || str(job, "lastStatus") == u"failed";
        if (show && !text.isEmpty()) {
            show = false;
            for (const char *key : {"owner", "name", "schedule", "action", "comments"}) {
                if (str(job, key).contains(text, Qt::CaseInsensitive)) {
                    show = true;
                    break;
                }
            }
        }
        m_table->setRowHidden(r, !show);
    }
    updateStatus();
}

int JobsTab::visibleRows() const
{
    int count = 0;
    for (int r = 0; r < m_table->rowCount(); ++r)
        count += m_table->isRowHidden(r) ? 0 : 1;
    return count;
}

void JobsTab::updateStatus()
{
    if (!m_loaded)
        return;
    int failed = 0;
    int disabled = 0;
    for (const QCborValue &value : std::as_const(m_jobs)) {
        const QCborMap job = value.toMap();
        failed += str(job, "lastStatus") == u"failed";
        disabled += !job.value(QStringLiteral("enabled")).toBool();
    }
    QString text = tr("%n job(s)", nullptr, int(m_jobs.size()));
    if (disabled > 0)
        text += u", " + tr("%n disabled", nullptr, disabled);
    if (failed > 0)
        text += u", " + tr("%n failed last time", nullptr, failed);
    setStatus(text);
    // 엔진이 왜 없는지 알려 주었으면 (pg_cron이 없음 등) 그대로
    if (m_jobs.isEmpty() && !notes().isEmpty())
        setStatus(tr("No jobs. %1").arg(notes().join(u' ')));
}

QCborMap JobsTab::selectedJob() const
{
    const QList<QTableWidgetSelectionRange> ranges = m_table->selectedRanges();
    for (const QTableWidgetSelectionRange &range : ranges) {
        for (int r = range.topRow(); r <= range.bottomRow(); ++r) {
            if (!m_table->isRowHidden(r) && m_table->item(r, OwnerColumn))
                return m_jobs.at(m_table->item(r, OwnerColumn)->data(Qt::UserRole).toInt()).toMap();
        }
    }
    return {};
}

bool JobsTab::selectJob(const QString &owner, const QString &name)
{
    for (int r = 0; r < m_table->rowCount(); ++r) {
        if (m_table->item(r, OwnerColumn)->text().compare(owner, Qt::CaseInsensitive) == 0
            && m_table->item(r, NameColumn)->text().compare(name, Qt::CaseInsensitive) == 0) {
            m_table->setRowHidden(r, false);
            m_table->selectRow(r);
            m_table->scrollToItem(m_table->item(r, NameColumn));
            return true;
        }
    }
    return false;
}

void JobsTab::setFilter(const QString &text)
{
    m_filter->setText(text);
}

void JobsTab::setFailedOnly(bool on)
{
    m_failedOnly->setChecked(on);
}

void JobsTab::updateButtons()
{
    const QCborMap job = selectedJob();
    m_script->setEnabled(!job.isEmpty());
    m_edit->setEnabled(str(job, "kind") == u"event");
}

void JobsTab::loadRuns()
{
    const QCborMap job = selectedJob();
    if (job.isEmpty())
        return;
    const QString key = keyOf(job);
    if (key == m_runsFor)
        return;
    m_runsFor = key;
    m_runsLoaded = false;

    QStringList lines;
    auto add = [&](const QString &label, const QString &value) {
        if (!value.isEmpty())
            lines << label.arg(value);
    };
    add(tr("Schedule: %1"), str(job, "schedule"));
    add(tr("Next run: %1"), str(job, "nextRun"));
    add(tr("Type: %1"), str(job, "jobType"));
    add(tr("Job class: %1"), str(job, "jobClass"));
    add(tr("Database: %1"), str(job, "database"));
    add(tr("Definer: %1"), str(job, "definer"));
    add(tr("Time zone: %1"), str(job, "timeZone"));
    add(tr("Last error: %1"), str(job, "lastError"));
    lines << QString() << str(job, "action");
    m_action->setPlainText(lines.join(u'\n'));

    const int serial = ++m_runsSerial;
    const QString title = str(job, "owner").isEmpty() ? str(job, "name") : str(job, "owner") + u'.' + str(job, "name");
    m_detailTitle->setText(tr("Reading the run history of %1...").arg(title));
    QPointer<JobsTab> self(this);
    call(QStringLiteral("jobRuns"),
         QCborMap{{QStringLiteral("kind"), str(job, "kind")}, {QStringLiteral("jobId"), str(job, "id")}, {QStringLiteral("limit"), 100}},
         [self, serial, title, job](const QCborMap &result) {
             if (!self || serial != self->m_runsSerial)
                 return;
             self->m_runs = result.value(QStringLiteral("runs")).toArray();
             self->m_runNotes.clear();
             for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray())
                 self->m_runNotes << note.toString();
             const QColor warning = Theme::warningTextColor();
             fill(self->m_runsTable, int(self->m_runs.size()), [&](int r) {
                 const QCborMap run = self->m_runs.at(r).toMap();
                 const QCborValue duration = run.value(QStringLiteral("duration"));
                 auto *status = textItem(resultLabel(str(run, "status")));
                 if (str(run, "status") == u"failed")
                     status->setForeground(warning);
                 auto *durationItem = new NumberTableItem;
                 durationItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
                 if (duration.isDouble() || duration.isInteger()) {
                     durationItem->setData(Qt::UserRole, duration.toDouble());
                     durationItem->setText(formatDuration(duration.toDouble()));
                 }
                 QString message = str(run, "message");
                 self->m_runsTable->setItem(r, StartColumn, textItem(str(run, "start")));
                 self->m_runsTable->setItem(r, EndColumn, textItem(str(run, "end")));
                 self->m_runsTable->setItem(r, RunDurationColumn, durationItem);
                 self->m_runsTable->setItem(r, StatusColumn, status);
                 self->m_runsTable->setItem(r, ErrorColumn, textItem(str(run, "error")));
                 self->m_runsTable->setItem(r, MessageColumn, textItem(message.simplified(), message));
             });
             QString text = tr("Run history of %1: %n run(s)", nullptr, int(self->m_runs.size())).arg(title);
             if (!self->m_runNotes.isEmpty())
                 text += u' ' + self->m_runNotes.join(u' ');
             self->m_detailTitle->setText(text);
             self->m_runsLoaded = true;
             emit self->runsLoaded(str(job, "id"));
         });
}

void JobsTab::openScript(Action action)
{
    const QCborMap job = selectedJob();
    if (job.isEmpty()) {
        setStatus(tr("Choose a job."), true);
        return;
    }
    emit openSqlRequested(jobScript(profile().type, job, action), tr("Job: %1").arg(str(job, "name")));
}

void JobsTab::editSelected()
{
    const QCborMap job = selectedJob();
    if (str(job, "kind") == u"event")
        emit editSourceRequested(str(job, "owner"), str(job, "name"), QStringLiteral("EVENT"));
}
