#pragma once

#include "DbToolTab.h"

#include <QCborArray>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QToolButton;

// 작업(Job) 탭: DB 안에서 정해진 때 도는 작업(엔진 jobs: Oracle 스케줄러·DBMS_JOB, pg_cron·pgAgent, MySQL·MariaDB 이벤트)의
// 목록, 다음 실행, 마지막 결과와 고른 작업의 실행 기록(jobRuns). 지금 실행·켜기·끄기·지우기 문장은 쿼리 탭에 열 뿐 실행하지 않는다.
class JobsTab : public DbToolTab
{
    Q_OBJECT

public:
    enum class Action { RunNow, Enable, Disable, Drop };
    static QString jobScript(DbType type, const QCborMap &job, Action action);
    static QString formatDuration(double seconds);
    static QString resultLabel(const QString &status);

    JobsTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent = nullptr);

    void start(const ConnectSpec &spec);
    void refresh();
    void setIncludeSystem(bool on);
    void setFilter(const QString &text);
    void setFailedOnly(bool on);
    bool selectJob(const QString &owner, const QString &name);
    void openScript(Action action);
    void editSelected(); // 이벤트의 정의를 소스 탭으로 (editSourceRequested)

    bool isLoaded() const { return m_loaded; }
    bool isRunsLoaded() const { return m_runsLoaded; }
    QCborArray jobs() const { return m_jobs; }
    QCborArray runs() const { return m_runs; }
    QStringList runNotes() const { return m_runNotes; }
    QTableWidget *jobsTable() const { return m_table; }
    QTableWidget *runsTable() const { return m_runsTable; }
    QPlainTextEdit *actionText() const { return m_action; }
    QCheckBox *systemBox() const { return m_system; }
    QCheckBox *failedOnlyBox() const { return m_failedOnly; }
    QPushButton *editButton() const { return m_edit; }
    int visibleRows() const;

signals:
    void loaded();
    void runsLoaded(const QString &jobId);
    void openSqlRequested(const QString &sql, const QString &title);
    void editSourceRequested(const QString &schema, const QString &name, const QString &type);

private:
    void loadJobs();
    void showJobs();
    void loadRuns();
    void applyFilter();
    void updateStatus();
    void updateButtons();
    QCborMap selectedJob() const;

    QCborArray m_jobs;
    QCborArray m_runs;
    QStringList m_runNotes;
    QString m_keep; // 다시 읽은 뒤 고를 작업 (kind|id)
    QString m_runsFor;
    int m_runsSerial = 0;
    bool m_loaded = false;
    bool m_runsLoaded = false;
    bool m_loading = false;

    QLineEdit *m_filter = nullptr;
    QCheckBox *m_system = nullptr;
    QCheckBox *m_failedOnly = nullptr;
    QPushButton *m_refresh = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_detailTitle = nullptr;
    QTabWidget *m_detailTabs = nullptr;
    QTableWidget *m_runsTable = nullptr;
    QPlainTextEdit *m_action = nullptr;
    QToolButton *m_script = nullptr;
    QPushButton *m_edit = nullptr;
};
