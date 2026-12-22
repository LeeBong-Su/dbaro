#include "HealthCheckTab.h"
#include "AiDiagnostics.h"
#include "Icons.h"
#include "JobsTab.h"
#include "QuerySession.h"
#include "StatisticsTab.h"
#include "Theme.h"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardPaths>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

enum CheckColumn { CheckNameColumn, CheckFoundColumn };
enum ItemColumn { SeverityColumn, SchemaColumn, ObjectColumn, NameColumn, DetailColumn };

QString plain(const QCborMap &map, const char *key)
{
    const QCborValue value = map.value(QLatin1String(key));
    if (value.isInteger())
        return QString::number(value.toInteger());
    return value.toString();
}

QString number(const QCborMap &map, const char *key)
{
    const QCborValue value = map.value(QLatin1String(key));
    if (value.isInteger())
        return QLocale().toString(value.toInteger());
    if (value.isDouble())
        return QLocale().toString(value.toDouble(), 'f', 0);
    return value.toString();
}

QString percent(const QCborMap &item)
{
    return QLocale().toString(item.value(QStringLiteral("percent")).toDouble(), 'f', 1);
}

int rank(const QString &severity)
{
    if (severity == u"error")
        return 3;
    if (severity == u"warning")
        return 2;
    if (severity == u"info")
        return 1;
    return 0;
}

QColor severityColor(const QString &severity)
{
    if (severity == u"error")
        return Theme::errorUnderlineColor();
    if (severity == u"warning")
        return Theme::warningTextColor();
    return {};
}

QString firstLine(const QString &text)
{
    return text.section(u'\n', 0, 0).trimmed();
}

// 찾은 것의 이름: 객체 (그 안의 이름)
QString objectLabel(const QCborMap &item)
{
    const QString object = plain(item, "object");
    const QString name = plain(item, "name");
    return name.isEmpty() ? object : QStringLiteral("%1 (%2)").arg(object, name);
}

QString typeLabel(const QString &type)
{
    if (type == u"FOREIGN KEY")
        return HealthCheckTab::tr("Foreign key");
    if (type == u"PRIMARY KEY")
        return HealthCheckTab::tr("Primary key");
    if (type == u"UNIQUE")
        return HealthCheckTab::tr("Unique constraint");
    if (type == u"CHECK")
        return HealthCheckTab::tr("Check constraint");
    if (type == u"TRIGGER")
        return HealthCheckTab::tr("Trigger");
    return type;
}

// 점검마다 고치는 문장 앞에 붙일 주의
QString fixNote(const QString &check)
{
    if (check == u"unusable_indexes")
        return HealthCheckTab::tr("-- Rebuilding reads the whole table: on a big table run it when the load is low (or add ONLINE).");
    if (check == u"tablespace_full")
        return HealthCheckTab::tr("-- Check the free disk space first. Without DB_CREATE_FILE_DEST, give the data file a path: ADD DATAFILE '/path/name.dbf'.");
    if (check == u"sequence_limit")
        return HealthCheckTab::tr("-- Changing a column type rewrites the table and locks it while it runs.");
    if (check == u"fk_without_index")
        return HealthCheckTab::tr("-- Creating an index locks writes to the table while it builds (Oracle: add ONLINE, PostgreSQL: add CONCURRENTLY).");
    if (check == u"stale_statistics")
        return HealthCheckTab::tr("-- Gathering statistics reads the whole table and can change execution plans: run it when the load is low.");
    if (check == u"disabled")
        return HealthCheckTab::tr("-- Enabling or validating a constraint fails if existing rows break it, and reads the whole table.");
    if (check == u"risky_settings")
        return HealthCheckTab::tr("-- Some settings only take effect after a restart. Ask whoever runs the server before changing them.");
    if (check == u"duplicate_index" || check == u"unused_index")
        return HealthCheckTab::tr("-- Queries that use a dropped index can slow down: check their plans first (Oracle: try ALTER INDEX ... INVISIBLE before dropping).");
    if (check == u"dead_rows")
        return HealthCheckTab::tr("-- VACUUM does not lock reads or writes, but it reads the whole table.");
    if (check == u"archive_space")
        return HealthCheckTab::tr("-- Dropping a replication slot frees its WAL, but the replica or subscriber that used it must be set up again. "
                                  "Before growing the recovery area, check the disk and delete obsolete backups with RMAN.");
    if (check == u"replication")
        return HealthCheckTab::tr("-- Starting replication again only helps if it was stopped by hand: fix the error first.");
    if (check == u"xid_wraparound")
        return HealthCheckTab::tr("-- VACUUM (FREEZE) reads and writes the whole table: run it when the load is low, biggest age first.");
    return {};
}

QString resultText(const QCborMap &result, QString *severity = nullptr)
{
    if (severity)
        severity->clear();
    if (result.isEmpty())
        return {};
    const QString error = result.value(QStringLiteral("error")).toString();
    if (!error.isEmpty()) {
        if (severity)
            *severity = QStringLiteral("error");
        return HealthCheckTab::tr("Failed: %1").arg(error);
    }
    if (!result.value(QStringLiteral("applicable")).toBool(true))
        return HealthCheckTab::tr("Not applicable");
    int errors = 0, warnings = 0, infos = 0;
    for (const QCborValue &value : result.value(QStringLiteral("items")).toArray()) {
        const QString s = value.toMap().value(QStringLiteral("severity")).toString();
        errors += s == u"error";
        warnings += s == u"warning";
        infos += s == u"info";
    }
    if (errors + warnings + infos == 0)
        return HealthCheckTab::tr("OK");
    if (severity)
        *severity = errors ? QStringLiteral("error") : warnings ? QStringLiteral("warning") : QStringLiteral("info");
    QStringList parts;
    if (errors)
        parts << HealthCheckTab::tr("%n error(s)", nullptr, errors);
    if (warnings)
        parts << HealthCheckTab::tr("%n warning(s)", nullptr, warnings);
    if (infos)
        parts << HealthCheckTab::tr("%n info", nullptr, infos);
    QString text = parts.join(QStringLiteral(", "));
    if (result.value(QStringLiteral("truncated")).toBool())
        text += HealthCheckTab::tr(" (first %n shown)", nullptr, int(result.value(QStringLiteral("items")).toArray().size()));
    return text;
}

QStringList notesOf(const QCborMap &result)
{
    QStringList notes;
    for (const QCborValue &note : result.value(QStringLiteral("notes")).toArray()) {
        if (!note.toString().isEmpty())
            notes << note.toString();
    }
    return notes;
}

QString markdownCell(QString text)
{
    return text.replace(u'\\', QLatin1String("\\\\")).replace(u'|', QLatin1String("\\|")).replace(u'\n', u' ');
}

} // namespace

QStringList HealthCheckTab::checksFor(DbType type)
{
    QStringList checks{QStringLiteral("invalid_objects"),  QStringLiteral("unusable_indexes"), QStringLiteral("failed_jobs"),
                       QStringLiteral("backups"),          QStringLiteral("archive_space"),    QStringLiteral("replication"),
                       QStringLiteral("tablespace_full"),  QStringLiteral("sequence_limit"),   QStringLiteral("xid_wraparound"),
                       QStringLiteral("fk_without_index"), QStringLiteral("no_primary_key"),   QStringLiteral("stale_statistics"),
                       QStringLiteral("disabled"),         QStringLiteral("risky_settings"),   QStringLiteral("duplicate_index"),
                       QStringLiteral("unused_index"),     QStringLiteral("dead_rows")};
    switch (type) {
    case DbType::Oracle:
    case DbType::Tibero:
        checks.removeAll(QStringLiteral("xid_wraparound"));
        checks.removeAll(QStringLiteral("dead_rows"));
        break;
    case DbType::PostgreSQL:
        checks.removeAll(QStringLiteral("invalid_objects"));
        checks.removeAll(QStringLiteral("tablespace_full"));
        break;
    default:
        for (const char *id : {"invalid_objects", "unusable_indexes", "tablespace_full", "xid_wraparound", "fk_without_index", "dead_rows"})
            checks.removeAll(QLatin1String(id));
        if (type == DbType::MariaDB)
            checks.removeAll(QStringLiteral("disabled"));
        break;
    }
    return checks;
}

QString HealthCheckTab::checkTitle(const QString &check)
{
    if (check == u"invalid_objects")
        return tr("Invalid objects");
    if (check == u"unusable_indexes")
        return tr("Unusable indexes");
    if (check == u"failed_jobs")
        return tr("Failed jobs");
    if (check == u"tablespace_full")
        return tr("Tablespaces nearly full");
    if (check == u"sequence_limit")
        return tr("Sequences near their limit");
    if (check == u"fk_without_index")
        return tr("Foreign keys without an index");
    if (check == u"no_primary_key")
        return tr("Tables without a primary key");
    if (check == u"stale_statistics")
        return tr("Stale statistics");
    if (check == u"disabled")
        return tr("Disabled constraints and triggers");
    if (check == u"risky_settings")
        return tr("Risky settings");
    if (check == u"duplicate_index")
        return tr("Redundant indexes");
    if (check == u"unused_index")
        return tr("Unused indexes");
    if (check == u"dead_rows")
        return tr("Dead rows");
    if (check == u"backups")
        return tr("Backups and archiving");
    if (check == u"archive_space")
        return tr("Archive and log space");
    if (check == u"replication")
        return tr("Replication");
    if (check == u"xid_wraparound")
        return tr("Transaction ID wraparound");
    return check;
}

QString HealthCheckTab::checkDescription(const QString &check)
{
    if (check == u"invalid_objects")
        return tr("PL/SQL, views and other objects that fail when they are used. Objects with compile errors need their source fixed; "
                  "the others usually compile again as they are.");
    if (check == u"unusable_indexes")
        return tr("Indexes (or index partitions) the database cannot use: queries skip them and DML on the table can fail. "
                  "They stay this way until rebuilt.");
    if (check == u"failed_jobs")
        return tr("Jobs whose last run failed or that the database stopped after repeated failures, and events that never run "
                  "because the event scheduler is off. Checks the whole database.");
    if (check == u"tablespace_full")
        return tr("Permanent tablespaces more than 85% full, counting what autoextend can still add. Inserts fail when one is full.");
    if (check == u"sequence_limit")
        return tr("Sequences and auto-increment columns that used more than 80% of their range (in PostgreSQL also the range of the "
                  "column that uses the sequence). Inserts fail when the range runs out.");
    if (check == u"fk_without_index")
        return tr("Foreign keys with no index starting with their columns: deleting or updating a parent row scans the child table "
                  "(and locks it in Oracle), and joins on the key are slow.");
    if (check == u"no_primary_key")
        return tr("Tables without a primary key: rows cannot be told apart reliably, and replication, editing tools and data "
                  "compare need a key. A unique index makes it less urgent.");
    if (check == u"stale_statistics")
        return tr("Tables whose optimizer statistics were never gathered or are out of date: the optimizer guesses row counts and "
                  "can pick bad plans.");
    if (check == u"disabled")
        return tr("Constraints that are switched off or that did not check the existing rows, and disabled triggers. "
                  "The data may break the rule they describe.");
    if (check == u"risky_settings")
        return tr("Server settings that can lose or corrupt data in a crash, stop statistics or jobs, or leave memory at the "
                  "small default. Checks the whole server.");
    if (check == u"duplicate_index")
        return tr("Indexes whose columns are the leading columns of another index: the other index serves the same queries, "
                  "and each extra index slows every write.");
    if (check == u"unused_index")
        return tr("Indexes no query used since the statistics started (PostgreSQL, MySQL) or in the last 30 days (Oracle). "
                  "Unique indexes and indexes that serve a foreign key are left out. Check on the primary and replicas "
                  "and over a full business cycle before dropping.");
    if (check == u"dead_rows")
        return tr("Tables with many deleted or updated rows VACUUM has not cleaned up yet: they take space and slow scans.");
    if (check == u"backups")
        return tr("Whether the database can be restored to a point in time: redo or WAL archiving and the binary log, the last "
                  "RMAN backups and failed ones (Oracle), and failing WAL archiving (PostgreSQL). Backups made by other tools "
                  "are not visible here.");
    if (check == u"archive_space")
        return tr("Space that fills up when logs are kept: the Oracle recovery area and archive destinations, WAL held back by "
                  "replication slots (PostgreSQL), and binary logs that are never purged (MySQL, MariaDB). When it is full, "
                  "the database stops or archiving fails.");
    if (check == u"replication")
        return tr("Standby databases and replicas: destinations that fail or have a gap, replicas that stopped or are more "
                  "than 5 minutes behind (an error at 1 hour).");
    if (check == u"xid_wraparound")
        return tr("How much of the transaction ID (and MultiXact) range databases and tables have used since they were last "
                  "frozen. Near the end PostgreSQL stops accepting writes until VACUUM freezes the old rows.");
    return {};
}

QString HealthCheckTab::severityLabel(const QString &severity)
{
    if (severity == u"error")
        return tr("Error");
    if (severity == u"warning")
        return tr("Warning");
    if (severity == u"info")
        return tr("Info");
    return severity;
}

QString HealthCheckTab::detailText(const QString &check, const QCborMap &item, QString *tip)
{
    const QString reason = plain(item, "reason");
    const QString info = plain(item, "info");
    QString text;
    QString more;
    if (check == u"invalid_objects") {
        const int errors = int(item.value(QStringLiteral("value")).toInteger());
        text = errors > 0 ? tr("%n compile error(s)", nullptr, errors) : tr("Invalid without compile errors: compiling it again may be enough");
        if (!info.isEmpty())
            more = tr("Last changed %1").arg(info);
    } else if (check == u"unusable_indexes") {
        const QString type = plain(item, "type");
        if (reason == u"invalid")
            text = tr("Invalid index (left by a failed CREATE INDEX CONCURRENTLY or REINDEX)");
        else if (type == u"PARTITION" || type == u"SUBPARTITION")
            text = tr("Unusable index partition %1").arg(info);
        else
            text = tr("Unusable index");
    } else if (check == u"failed_jobs") {
        if (reason == u"scheduler_off") {
            text = tr("The event scheduler is %1: %n enabled event(s) never run", nullptr, int(item.value(QStringLiteral("value")).toInteger())).arg(info);
        } else {
            const QString started = plain(item, "related");
            text = reason == u"broken" ? tr("Stopped after repeated failures") : tr("Last run failed");
            if (!started.isEmpty())
                text += tr(" (%1)").arg(started);
            if (!info.isEmpty())
                text += QStringLiteral(": ") + firstLine(info);
            more = info;
        }
    } else if (check == u"tablespace_full") {
        text = tr("%1% used: %2 of %3").arg(percent(item), formatBytes(item.value(QStringLiteral("value")).toInteger()),
                                            formatBytes(item.value(QStringLiteral("limit")).toInteger()));
        text += reason == u"fixed" ? tr(", data files do not autoextend") : tr(", counting autoextend");
    } else if (check == u"sequence_limit") {
        text = tr("%1% used: %2 of %3").arg(percent(item), number(item, "value"), number(item, "limit"));
        const QString related = plain(item, "related");
        if (!related.isEmpty())
            text += tr(", column %1 (%2)").arg(related, info);
        else if (reason == u"auto_increment")
            text += tr(", column type %1").arg(plain(item, "type"));
    } else if (check == u"fk_without_index") {
        text = tr("No index on (%1), references %2").arg(plain(item, "columns"), plain(item, "related"));
    } else if (check == u"no_primary_key") {
        const QCborValue rows = item.value(QStringLiteral("value"));
        text = reason == u"unique_index" ? tr("No primary key, but unique index %1").arg(plain(item, "related")) : tr("No primary key or unique index");
        if (rows.isInteger())
            text += tr(", about %1 rows").arg(QLocale().toString(rows.toInteger()));
    } else if (check == u"stale_statistics") {
        QCborMap table{{QStringLiteral("stale"), true}, {QStringLiteral("staleReason"), reason},
                       {QStringLiteral("changedPercent"), item.value(QStringLiteral("percent"))}};
        QString why;
        StatisticsTab::staleText(table, &why);
        text = why;
        if (!info.isEmpty())
            text += QStringLiteral(" ") + tr("Last gathered %1.").arg(info);
    } else if (check == u"disabled") {
        const QString type = typeLabel(plain(item, "type"));
        if (reason == u"not_validated")
            text = tr("%1 is not validated: existing rows were not checked").arg(type);
        else if (reason == u"not_enforced")
            text = tr("%1 is not enforced").arg(type);
        else
            text = tr("%1 is disabled").arg(type);
    } else if (check == u"risky_settings") {
        const QString name = plain(item, "object");
        const QString recommended = plain(item, "related");
        if (reason == u"fsync_off")
            text = tr("fsync is off: a crash or power loss can corrupt the database");
        else if (reason == u"full_page_writes_off")
            text = tr("full_page_writes is off: a crash can leave torn pages that recovery cannot repair");
        else if (reason == u"autovacuum_off")
            text = tr("autovacuum is off: dead rows pile up and statistics are not refreshed");
        else if (reason == u"track_counts_off")
            text = tr("track_counts is off: autovacuum cannot see which tables changed");
        else if (reason == u"synchronous_commit_off")
            text = tr("synchronous_commit is off: the last commits can be lost in a crash (the database stays consistent)");
        else if (reason == u"shared_buffers_default")
            text = tr("shared_buffers is still the default (%1): usually set to about a quarter of the memory").arg(info);
        else if (reason == u"statistics_level_basic")
            text = tr("statistics_level is BASIC: table monitoring, advisors and AWR are off");
        else if (reason == u"job_queue_off")
            text = tr("job_queue_processes is 0: scheduler jobs and DBMS_JOB do not run");
        else if (reason == u"hidden_parameter")
            text = tr("Hidden parameter set to %1: keep it only if Oracle Support asked for it").arg(info);
        else if (reason == u"flush_log_not_1")
            text = tr("innodb_flush_log_at_trx_commit is %1: about a second of commits can be lost in a crash").arg(info);
        else if (reason == u"sync_binlog_0")
            text = tr("sync_binlog is 0: the binary log can lose commits in a crash, breaking replicas and point-in-time recovery");
        else if (reason == u"buffer_pool_default")
            text = tr("innodb_buffer_pool_size is still the default (%1): usually set to most of the memory on a database server").arg(info);
        else
            text = tr("%1 = %2").arg(name, info);
        if (!recommended.isEmpty())
            more = tr("Now %1, recommended %2").arg(info, recommended);
    } else if (check == u"duplicate_index") {
        text = reason == u"same" ? tr("Same columns as %1").arg(plain(item, "related"))
                                 : tr("Leading columns of %1 (%2)").arg(plain(item, "related"), info);
        text = tr("(%1) ").arg(plain(item, "columns")) + text;
    } else if (check == u"unused_index") {
        const QCborValue bytes = item.value(QStringLiteral("value"));
        if (reason == u"not_recently")
            text = tr("Last used %1").arg(info);
        else
            text = info.isEmpty() ? tr("Never used") : tr("Not used since %1").arg(info);
        text = tr("(%1) ").arg(plain(item, "columns")) + text;
        if (bytes.isInteger())
            text += tr(", %1").arg(formatBytes(bytes.toInteger()));
    } else if (check == u"dead_rows") {
        text = tr("%1% dead rows: %2 dead, %3 live").arg(percent(item), number(item, "value"), number(item, "limit"));
        text += info.isEmpty() ? tr(", never vacuumed") : tr(", last vacuumed %1").arg(info);
    } else if (check == u"backups") {
        if (reason == u"noarchivelog")
            text = tr("NOARCHIVELOG: redo is not archived, so there is no point-in-time recovery and no online backup");
        else if (reason == u"never")
            text = tr("No RMAN database backup is recorded");
        else if (reason == u"old")
            text = tr("Last RMAN database backup ended %1, %n day(s) ago", nullptr, int(item.value(QStringLiteral("value")).toInteger())).arg(info);
        else if (reason == u"last_failed")
            text = tr("The last %1 backup failed: %2, started %3").arg(plain(item, "object"), plain(item, "related"), info);
        else if (reason == u"archive_off")
            text = tr("archive_mode is off: WAL is not archived, so there is no point-in-time recovery");
        else if (reason == u"archive_command_empty")
            text = tr("archive_mode is on but archive_command is empty: WAL files pile up until the disk is full");
        else if (reason == u"archive_failing")
            text = tr("WAL archiving is failing: %n failure(s), the last at %1", nullptr, int(item.value(QStringLiteral("value")).toInteger())).arg(info);
        else if (reason == u"binlog_off")
            text = tr("The binary log is off: no point-in-time recovery and no replication");
        if (reason == u"archive_failing" && !plain(item, "related").isEmpty())
            more = tr("Last archived %1").arg(plain(item, "related"));
    } else if (check == u"archive_space") {
        const qint64 bytes = item.value(QStringLiteral("value")).toInteger();
        if (reason == u"recovery_area")
            text = tr("%1% used: %2 of %3, %4 reclaimable")
                       .arg(percent(item), formatBytes(bytes), formatBytes(item.value(QStringLiteral("limit")).toInteger()),
                            formatBytes(info.toLongLong()));
        else if (reason == u"dest_error")
            text = tr("Archiving to %1 fails: %2").arg(plain(item, "related"), firstLine(info));
        else if (reason == u"slot_lost")
            text = tr("The slot lost WAL it still needed: its replica or subscriber cannot continue");
        else if (reason == u"slot_unreserved")
            text = tr("The slot is about to lose WAL it needs (max_slot_wal_keep_size %1)").arg(info);
        else if (reason == u"slot_inactive")
            text = tr("Unused slot holds %1 of WAL").arg(formatBytes(bytes))
                   + (info == u"-1" ? tr(", with no limit (max_slot_wal_keep_size = -1)") : QString());
        else if (reason == u"slot_behind")
            text = tr("The slot's consumer is %1 of WAL behind").arg(formatBytes(bytes));
        else if (reason == u"binlog_no_expiry")
            text = tr("Binary logs are never purged (binlog_expire_logs_seconds = 0): they fill the disk");
    } else if (check == u"replication") {
        const QCborValue lag = item.value(QStringLiteral("value"));
        const QCborValue behind = item.value(QStringLiteral("limit"));
        if (reason == u"dest_error")
            text = tr("Sending redo to the standby fails: %1").arg(firstLine(info));
        else if (reason == u"dest_deferred")
            text = tr("The standby destination is %1: redo is not sent").arg(info);
        else if (reason == u"gap")
            text = tr("Archive gap: %1").arg(info);
        else if (reason == u"not_streaming")
            text = tr("Not streaming: %1").arg(info);
        else if (reason == u"receiver_down")
            text = tr("The WAL receiver is not running: this standby gets no WAL from the primary");
        else if (reason == u"stopped")
            text = tr("Replication is stopped (%1)").arg(plain(item, "type")) + (info.isEmpty() ? QString() : QStringLiteral(": ") + firstLine(info));
        else if (reason == u"lag")
            text = tr("%1 behind").arg(JobsTab::formatDuration(double(lag.toInteger())));
        if (reason != u"lag" && lag.isInteger() && lag.toInteger() > 0)
            text += tr(", %1 behind").arg(JobsTab::formatDuration(double(lag.toInteger())));
        if (behind.isInteger() && behind.toInteger() > 0)
            text += tr(", %1 of WAL to replay").arg(formatBytes(behind.toInteger()));
        if (reason == u"stopped" || reason == u"dest_error")
            more = info;
    } else if (check == u"xid_wraparound") {
        const bool database = plain(item, "type") == u"DATABASE";
        text = (reason == u"mxid" ? tr("%1% of the MultiXact range used (%2 of %3)") : tr("%1% of the transaction ID range used (%2 of %3)"))
                   .arg(percent(item), number(item, "value"), number(item, "limit"));
        text += database ? tr(": freeze its oldest tables (vacuumdb --freeze)") : tr(": VACUUM (FREEZE) it");
    } else {
        text = reason;
    }
    if (tip) {
        QStringList lines{text};
        if (!more.isEmpty() && more != text)
            lines << more;
        *tip = lines.join(u'\n');
    }
    return text.replace(u'\n', u' ');
}

QString HealthCheckTab::fixScript(DbType type, const QList<QPair<QString, QCborMap>> &items)
{
    Q_UNUSED(type)
    QStringList lines{tr("-- Fixes from the DB health check. Review each statement before running it: some lock the table or take long on big tables.")};
    QString group;
    int count = 0;
    for (const auto &[check, item] : items) {
        const QString fix = plain(item, "fix").trimmed();
        if (fix.isEmpty())
            continue;
        if (check != group) {
            group = check;
            lines << QString() << QStringLiteral("-- == %1 ==").arg(checkTitle(check));
            const QString note = fixNote(check);
            if (!note.isEmpty())
                lines << note;
        }
        lines << QStringLiteral("-- %1: %2").arg(objectLabel(item), detailText(check, item)) << fix;
        ++count;
    }
    if (count == 0)
        return {};
    return lines.join(u'\n') + u'\n';
}

QString HealthCheckTab::reportHtml(const ReportInfo &info, const QCborArray &results)
{
    auto esc = [](const QString &text) { return text.toHtmlEscaped(); };
    QString html;
    html += QStringLiteral("<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n<title>%1</title>\n")
                .arg(esc(tr("DB Health Check: %1").arg(info.connection)));
    html += QStringLiteral(
        "<style>\n"
        "body { font-family: 'Segoe UI', 'Malgun Gothic', sans-serif; margin: 24px; color: #222; }\n"
        "h1 { font-size: 22px; } h2 { font-size: 17px; margin-top: 28px; border-bottom: 1px solid #ddd; padding-bottom: 4px; }\n"
        "table { border-collapse: collapse; margin: 8px 0; } th, td { border: 1px solid #ddd; padding: 4px 8px; text-align: left; vertical-align: top; }\n"
        "th { background: #f4f4f4; } .meta th { width: 120px; } .error { color: #c00; font-weight: 600; } .warning { color: #b84a00; }\n"
        ".info { color: #555; } .muted { color: #888; } .note { color: #666; font-size: 13px; }\n"
        "pre { background: #f6f6f6; padding: 8px; overflow-x: auto; font-size: 12px; }\n"
        "</style>\n</head>\n<body>\n");
    html += QStringLiteral("<h1>%1</h1>\n<table class=\"meta\">\n").arg(esc(tr("DB Health Check")));
    const QList<QPair<QString, QString>> meta{{tr("Connection"), info.connection},
                                              {tr("Database"), info.database},
                                              {tr("Schema"), info.schema},
                                              {tr("Checked"), QLocale().toString(info.when, QLocale::LongFormat)}};
    for (const auto &[key, value] : meta)
        html += QStringLiteral("<tr><th>%1</th><td>%2</td></tr>\n").arg(esc(key), esc(value));
    html += QStringLiteral("</table>\n<h2>%1</h2>\n<table>\n<tr><th>%2</th><th>%3</th></tr>\n").arg(esc(tr("Summary")), esc(tr("Check")), esc(tr("Result")));
    for (const QCborValue &value : results) {
        const QCborMap result = value.toMap();
        QString severity;
        const QString text = resultText(result, &severity);
        const QString id = result.value(QStringLiteral("id")).toString();
        const bool applicable = result.value(QStringLiteral("applicable")).toBool(true);
        html += QStringLiteral("<tr><td>%1</td><td class=\"%2\">%3</td></tr>\n")
                    .arg(applicable ? QStringLiteral("<a href=\"#%1\">%2</a>").arg(esc(id), esc(checkTitle(id))) : esc(checkTitle(id)),
                         severity.isEmpty() ? QStringLiteral("muted") : severity, esc(text));
    }
    html += QStringLiteral("</table>\n");
    for (const QCborValue &value : results) {
        const QCborMap result = value.toMap();
        if (!result.value(QStringLiteral("applicable")).toBool(true))
            continue;
        const QString id = result.value(QStringLiteral("id")).toString();
        const QCborArray items = result.value(QStringLiteral("items")).toArray();
        html += QStringLiteral("<h2 id=\"%1\">%2</h2>\n<p>%3</p>\n").arg(esc(id), esc(checkTitle(id)), esc(checkDescription(id)));
        for (const QString &note : notesOf(result))
            html += QStringLiteral("<p class=\"note\">%1</p>\n").arg(esc(note));
        const QString error = result.value(QStringLiteral("error")).toString();
        if (!error.isEmpty()) {
            html += QStringLiteral("<p class=\"error\">%1</p>\n").arg(esc(tr("Failed: %1").arg(error)));
            continue;
        }
        if (items.isEmpty()) {
            html += QStringLiteral("<p class=\"muted\">%1</p>\n").arg(esc(tr("Nothing found.")));
            continue;
        }
        html += QStringLiteral("<table>\n<tr><th>%1</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th></tr>\n")
                    .arg(esc(tr("Severity")), esc(tr("Schema")), esc(tr("Object")), esc(tr("Name")), esc(tr("Detail")));
        QList<QPair<QString, QCborMap>> fixes;
        for (const QCborValue &v : items) {
            const QCborMap item = v.toMap();
            const QString severity = item.value(QStringLiteral("severity")).toString();
            html += QStringLiteral("<tr><td class=\"%1\">%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td></tr>\n")
                        .arg(severity, esc(severityLabel(severity)), esc(plain(item, "schema")), esc(plain(item, "object")),
                             esc(plain(item, "name")), esc(detailText(id, item)));
            fixes.append({id, item});
        }
        html += QStringLiteral("</table>\n");
        const QString script = fixScript(DbType::Oracle, fixes);
        if (!script.isEmpty())
            html += QStringLiteral("<details><summary>%1</summary>\n<pre>%2</pre>\n</details>\n").arg(esc(tr("Fix script")), esc(script));
    }
    html += QStringLiteral("<p class=\"note\">%1</p>\n</body>\n</html>\n").arg(esc(tr("Made with DBaro.")));
    return html;
}

QString HealthCheckTab::reportMarkdown(const ReportInfo &info, const QCborArray &results)
{
    QStringList md;
    md << QStringLiteral("# %1").arg(tr("DB Health Check")) << QString();
    md << QStringLiteral("| | |") << QStringLiteral("|---|---|");
    md << QStringLiteral("| %1 | %2 |").arg(tr("Connection"), markdownCell(info.connection));
    md << QStringLiteral("| %1 | %2 |").arg(tr("Database"), markdownCell(info.database));
    md << QStringLiteral("| %1 | %2 |").arg(tr("Schema"), markdownCell(info.schema));
    md << QStringLiteral("| %1 | %2 |").arg(tr("Checked"), markdownCell(QLocale().toString(info.when, QLocale::LongFormat)));
    md << QString() << QStringLiteral("## %1").arg(tr("Summary")) << QString();
    md << QStringLiteral("| %1 | %2 |").arg(tr("Check"), tr("Result")) << QStringLiteral("|---|---|");
    for (const QCborValue &value : results) {
        const QCborMap result = value.toMap();
        md << QStringLiteral("| %1 | %2 |").arg(markdownCell(checkTitle(result.value(QStringLiteral("id")).toString())), markdownCell(resultText(result)));
    }
    for (const QCborValue &value : results) {
        const QCborMap result = value.toMap();
        if (!result.value(QStringLiteral("applicable")).toBool(true))
            continue;
        const QString id = result.value(QStringLiteral("id")).toString();
        const QCborArray items = result.value(QStringLiteral("items")).toArray();
        md << QString() << QStringLiteral("## %1").arg(checkTitle(id)) << QString() << checkDescription(id);
        for (const QString &note : notesOf(result))
            md << QString() << QStringLiteral("> %1").arg(note);
        const QString error = result.value(QStringLiteral("error")).toString();
        if (!error.isEmpty()) {
            md << QString() << QStringLiteral("**%1**").arg(tr("Failed: %1").arg(error));
            continue;
        }
        if (items.isEmpty()) {
            md << QString() << tr("Nothing found.");
            continue;
        }
        md << QString() << QStringLiteral("| %1 | %2 | %3 | %4 | %5 |").arg(tr("Severity"), tr("Schema"), tr("Object"), tr("Name"), tr("Detail"))
           << QStringLiteral("|---|---|---|---|---|");
        QList<QPair<QString, QCborMap>> fixes;
        for (const QCborValue &v : items) {
            const QCborMap item = v.toMap();
            md << QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                      .arg(markdownCell(severityLabel(item.value(QStringLiteral("severity")).toString())), markdownCell(plain(item, "schema")),
                           markdownCell(plain(item, "object")), markdownCell(plain(item, "name")), markdownCell(detailText(id, item)));
            fixes.append({id, item});
        }
        const QString script = fixScript(DbType::Oracle, fixes);
        if (!script.isEmpty())
            md << QString() << QStringLiteral("```sql") << script.trimmed() << QStringLiteral("```");
    }
    return md.join(u'\n') + u'\n';
}

HealthCheckTab::HealthCheckTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent)
    : DbToolTab(engine, profile, parent)
    , m_schema(schema)
    , m_order(checksFor(profile.type))
{
    setObjectName(QStringLiteral("healthCheckTab"));
    m_schemaBox = new QComboBox(this);
    m_schemaBox->setObjectName(QStringLiteral("healthCheckSchema"));
    m_schemaBox->setMinimumWidth(180);
    if (!schema.isEmpty())
        m_schemaBox->addItem(schema, schema);
    connect(m_schemaBox, &QComboBox::activated, this, [this](int index) { setSchema(m_schemaBox->itemData(index).toString()); });
    m_run = new QPushButton(tr("Check"), this);
    m_run->setObjectName(QStringLiteral("healthCheckRun"));
    m_run->setToolTip(tr("Run all checks on the schema again (F5)"));
    m_run->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_run, &QPushButton::clicked, this, &HealthCheckTab::run);
    m_cancel = new QPushButton(tr("Stop"), this);
    m_cancel->setObjectName(QStringLiteral("healthCheckCancel"));
    m_cancel->setToolTip(tr("Stop after the check that is running"));
    connect(m_cancel, &QPushButton::clicked, this, &HealthCheckTab::cancel);
    m_save = new QPushButton(tr("Save Report..."), this);
    m_save->setObjectName(QStringLiteral("healthCheckSave"));
    m_save->setToolTip(tr("Save the results with the fix scripts as an HTML or Markdown file"));
    connect(m_save, &QPushButton::clicked, this, [this] {
        const QString base = QStringLiteral("health-check-%1-%2.html")
                                 .arg(this->profile().name.isEmpty() ? QStringLiteral("db") : this->profile().name,
                                      m_ranAt.toString(QStringLiteral("yyyyMMdd-HHmm")));
        QString safe = base;
        for (QChar &c : safe) {
            if (QStringLiteral("\\/:*?\"<>|").contains(c))
                c = u'_';
        }
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        QString filter;
        const QString path = QFileDialog::getSaveFileName(this, tr("Save Report"), QDir(dir).filePath(safe),
                                                          tr("HTML (*.html);;Markdown (*.md)"), &filter);
        if (path.isEmpty())
            return;
        QString target = path;
        if (QFileInfo(target).suffix().isEmpty())
            target += filter.contains(QLatin1String("*.md")) ? QStringLiteral(".md") : QStringLiteral(".html");
        if (saveReport(target))
            setStatus(tr("Saved the report to %1").arg(QDir::toNativeSeparators(target)));
    });
    m_askAi = new QPushButton(tr("Ask AI"), this);
    m_askAi->setObjectName(QStringLiteral("healthCheckAskAi"));
    m_askAi->setIcon(Icons::get(QStringLiteral("ai")));
    m_askAi->setToolTip(tr("Ask the AI assistant which findings matter most, in what order to fix them, and how"));
    connect(m_askAi, &QPushButton::clicked, this, [this] {
        emit askAiRequested(aiQuestion(), tr("Health check of %1").arg(m_ranSchema.isEmpty() ? m_schema : m_ranSchema));
    });
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("healthCheckSummary"));
    statusLabel()->setObjectName(QStringLiteral("healthCheckStatus"));

    auto *header = new QHBoxLayout;
    header->addWidget(new QLabel(tr("Schema:"), this));
    header->addWidget(m_schemaBox);
    header->addWidget(m_run);
    header->addWidget(m_cancel);
    header->addSpacing(12);
    header->addWidget(m_summary, 1);
    header->addWidget(m_askAi);
    header->addWidget(m_save);

    m_checks = makeTable({tr("Check"), tr("Found")}, QStringLiteral("healthCheckChecks"), this);
    m_checks->setSortingEnabled(false); // 점검 차례대로
    m_checks->setSelectionMode(QAbstractItemView::SingleSelection);
    m_checks->horizontalHeader()->setSectionResizeMode(CheckNameColumn, QHeaderView::Stretch);
    m_checks->horizontalHeader()->setSectionResizeMode(CheckFoundColumn, QHeaderView::ResizeToContents);
    connect(m_checks, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = m_checks->currentRow();
        if (row < 0 || !m_checks->item(row, CheckNameColumn))
            return;
        const QString check = m_checks->item(row, CheckNameColumn)->data(Qt::UserRole).toString();
        if (check != m_shown) {
            m_shown = check;
            showItems();
        }
    });

    m_title = new QLabel(this);
    m_title->setObjectName(QStringLiteral("healthCheckTitle"));
    QFont bold = m_title->font();
    bold.setBold(true);
    bold.setPointSizeF(bold.pointSizeF() * 1.15);
    m_title->setFont(bold);
    m_description = new QLabel(this);
    m_description->setObjectName(QStringLiteral("healthCheckDescription"));
    m_description->setWordWrap(true);
    m_description->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_items = makeTable({tr("Severity"), tr("Schema"), tr("Object"), tr("Name"), tr("Detail")}, QStringLiteral("healthCheckItems"), this);
    m_items->setSortingEnabled(false); // 엔진이 심한 것부터 늘어놓는다
    m_items->setColumnWidth(SeverityColumn, 80);
    m_items->setColumnWidth(ObjectColumn, 200);
    m_items->setColumnWidth(NameColumn, 200);
    m_items->horizontalHeader()->setStretchLastSection(true);
    connect(m_items, &QTableWidget::itemSelectionChanged, this, &HealthCheckTab::updateButtons);
    connect(m_items, &QTableWidget::cellActivated, this, [this](int row, int) { activateItem(row); });

    m_fix = new QToolButton(this);
    m_fix->setObjectName(QStringLiteral("healthCheckFix"));
    m_fix->setText(tr("Fix Script"));
    m_fix->setToolTip(tr("Open the statements that fix the selected findings (or all of this check) in a query tab. They are not run."));
    m_fix->setPopupMode(QToolButton::MenuButtonPopup);
    connect(m_fix, &QToolButton::clicked, this, [this] { openFixScript(!m_items->selectionModel()->selectedRows().isEmpty()); });
    auto *menu = new QMenu(m_fix);
    menu->addAction(tr("Selected Findings"), this, [this] { openFixScript(true); });
    menu->addAction(tr("All Findings of This Check"), this, [this] { openFixScript(false); });
    menu->addAction(tr("All Checks"), this, &HealthCheckTab::openAllFixes);
    m_fix->setMenu(menu);

    auto *detailPage = new QWidget(this);
    auto *detailLayout = new QVBoxLayout(detailPage);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    detailLayout->addWidget(m_title);
    detailLayout->addWidget(m_description);
    detailLayout->addWidget(m_items, 1);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(m_checks);
    splitter->addWidget(detailPage);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    splitter->setSizes({300, 900});
    splitter->setChildrenCollapsible(false);

    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_fix);
    buttons->addSpacing(12);
    buttons->addWidget(statusLabel(), 1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(header);
    layout->addWidget(splitter, 1);
    layout->addLayout(buttons);
    showChecks();
    showItems();
    updateButtons();
}

void HealthCheckTab::start(const ConnectSpec &spec)
{
    startSession(spec);
    loadSchemas();
    run();
}

void HealthCheckTab::setSchema(const QString &schema)
{
    if (schema.isEmpty())
        return;
    int index = m_schemaBox->findData(schema);
    if (index < 0) {
        m_schemaBox->addItem(schema, schema);
        index = m_schemaBox->count() - 1;
    }
    m_schemaBox->setCurrentIndex(index);
    if (schema == m_schema && (isRunning() || m_finished))
        return;
    m_schema = schema;
    run();
}

void HealthCheckTab::loadSchemas()
{
    QPointer<HealthCheckTab> self(this);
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

void HealthCheckTab::run()
{
    if (!isStarted() || m_schema.isEmpty())
        return;
    ++m_serial;
    m_results.clear();
    m_pending = m_order;
    m_current = -1;
    m_finished = false;
    m_cancelled = false;
    m_ranSchema = m_schema;
    m_ranAt = QDateTime::currentDateTime();
    m_clock.start();
    setNotes({});
    showChecks();
    if (m_shown.isEmpty() && m_checks->rowCount() > 0)
        m_checks->selectRow(0);
    showItems();
    runNext();
}

void HealthCheckTab::cancel()
{
    if (!isRunning())
        return;
    m_cancelled = true;
    m_pending.clear();
    setStatus(tr("Stopping after this check..."));
    updateButtons();
}

void HealthCheckTab::runNext()
{
    if (m_pending.isEmpty() || m_cancelled) {
        m_current = -1;
        m_pending.clear();
        m_finished = !m_cancelled;
        for (const QString &check : std::as_const(m_order))
            updateCheckRow(check);
        updateSummary();
        updateButtons();
        emit finished();
        return;
    }
    const QString check = m_pending.takeFirst();
    m_current = int(m_order.indexOf(check));
    updateCheckRow(check);
    updateButtons();
    setStatus(tr("Checking %1 (%2 of %3)...").arg(checkTitle(check)).arg(m_current + 1).arg(m_order.size()));
    QPointer<HealthCheckTab> self(this);
    const int serial = m_serial;
    call(
        QStringLiteral("healthCheck"),
        QCborMap{{QStringLiteral("schema"), m_ranSchema}, {QStringLiteral("checks"), QCborArray{check}}},
        [self, serial, check](const QCborMap &result) {
            if (!self || serial != self->m_serial)
                return;
            QCborMap one = result.value(QStringLiteral("checks")).toArray().first().toMap();
            if (one.isEmpty())
                one = QCborMap{{QStringLiteral("id"), check}, {QStringLiteral("applicable"), false}};
            self->m_results.insert(check, one);
            self->updateCheckRow(check);
            if (self->m_shown == check)
                self->showItems();
            self->runNext();
        },
        [self, serial, check](const EngineError &error) {
            if (!self || serial != self->m_serial)
                return;
            // 연결이 끊기는 등 엔진 쪽 오류: 나머지 점검도 못 하므로 멈춘다
            self->m_results.insert(check, QCborMap{{QStringLiteral("id"), check}, {QStringLiteral("applicable"), true},
                                                   {QStringLiteral("error"), error.message}});
            self->updateCheckRow(check);
            if (self->m_shown == check)
                self->showItems();
            self->m_pending.clear();
            self->m_current = -1;
            self->updateSummary();
            self->updateButtons();
            emit self->finished();
        });
}

void HealthCheckTab::showChecks()
{
    const QString keep = m_shown;
    fill(m_checks, int(m_order.size()), [&](int r) {
        auto *name = textItem(checkTitle(m_order.at(r)), checkDescription(m_order.at(r)));
        name->setData(Qt::UserRole, m_order.at(r));
        m_checks->setItem(r, CheckNameColumn, name);
        m_checks->setItem(r, CheckFoundColumn, textItem(QString()));
    });
    for (const QString &check : std::as_const(m_order))
        updateCheckRow(check);
    if (!keep.isEmpty())
        selectCheck(keep);
}

void HealthCheckTab::updateCheckRow(const QString &check)
{
    const int row = int(m_order.indexOf(check));
    if (row < 0 || row >= m_checks->rowCount())
        return;
    QTableWidgetItem *found = m_checks->item(row, CheckFoundColumn);
    QTableWidgetItem *name = m_checks->item(row, CheckNameColumn);
    const QCborMap result = m_results.value(check);
    QString severity;
    QString text;
    QString tip;
    if (result.isEmpty()) {
        text = row == m_current ? tr("Checking...") : isRunning() ? tr("Waiting") : m_ranAt.isValid() ? tr("Not run") : QString();
    } else {
        text = resultText(result, &severity);
        tip = text;
        const int count = int(result.value(QStringLiteral("items")).toArray().size());
        if (count > 0 && result.value(QStringLiteral("error")).toString().isEmpty())
            text = QLocale().toString(count);
        else if (!result.value(QStringLiteral("error")).toString().isEmpty())
            text = tr("Failed");
    }
    found->setText(text);
    found->setToolTip(tip);
    found->setForeground(severity.isEmpty() ? m_checks->palette().brush(QPalette::Text) : QBrush(severityColor(severity)));
    QFont font = name->font();
    font.setBold(rank(severity) >= 2);
    name->setFont(font);
    found->setFont(font);
    // 이 DB에서 할 수 없는 점검은 감추고 까닭은 메모로
    const bool hidden = !result.isEmpty() && !result.value(QStringLiteral("applicable")).toBool(true);
    m_checks->setRowHidden(row, hidden);
    if (hidden) {
        QStringList notes = this->notes();
        for (const QString &note : notesOf(result)) {
            const QString line = tr("%1: %2").arg(checkTitle(check), note);
            if (!notes.contains(line))
                notes << line;
        }
        setNotes(notes);
        if (m_shown == check) {
            for (int r = 0; r < m_checks->rowCount(); ++r) {
                if (!m_checks->isRowHidden(r)) {
                    m_checks->selectRow(r);
                    break;
                }
            }
        }
    }
}

bool HealthCheckTab::selectCheck(const QString &check)
{
    const int row = int(m_order.indexOf(check));
    if (row < 0 || m_checks->isRowHidden(row))
        return false;
    m_checks->selectRow(row);
    if (m_shown != check) {
        m_shown = check;
        showItems();
    }
    return true;
}

void HealthCheckTab::showItems()
{
    const QCborMap result = m_results.value(m_shown);
    m_title->setText(m_shown.isEmpty() ? tr("Choose a check") : checkTitle(m_shown));
    QStringList description;
    if (!m_shown.isEmpty())
        description << checkDescription(m_shown);
    description << notesOf(result);
    const QString error = result.value(QStringLiteral("error")).toString();
    if (!error.isEmpty())
        description << tr("Failed: %1").arg(error);
    m_description->setText(description.join(QStringLiteral("\n")));
    const QCborArray items = result.value(QStringLiteral("items")).toArray();
    // 스키마는 DB 전체를 보는 작업 점검에서만 (작업 주인)
    m_items->setColumnHidden(SchemaColumn, m_shown != u"failed_jobs");
    fill(m_items, int(items.size()), [&](int r) {
        const QCborMap item = items.at(r).toMap();
        const QString severity = item.value(QStringLiteral("severity")).toString();
        auto *level = textItem(severityLabel(severity));
        level->setData(Qt::UserRole, r);
        if (rank(severity) >= 2)
            level->setForeground(severityColor(severity));
        QString tip;
        const QString detail = detailText(m_shown, item, &tip);
        const QString fix = plain(item, "fix");
        if (!fix.isEmpty())
            tip += QStringLiteral("\n\n") + fix;
        m_items->setItem(r, SeverityColumn, level);
        m_items->setItem(r, SchemaColumn, textItem(plain(item, "schema")));
        m_items->setItem(r, ObjectColumn, textItem(plain(item, "object")));
        m_items->setItem(r, NameColumn, textItem(plain(item, "name")));
        m_items->setItem(r, DetailColumn, textItem(detail, tip));
    });
    bool names = false;
    for (const QCborValue &v : items)
        names = names || !v.toMap().value(QStringLiteral("name")).toString().isEmpty();
    m_items->setColumnHidden(NameColumn, !names);
    updateButtons();
}

void HealthCheckTab::updateSummary()
{
    int errors = 0, warnings = 0, infos = 0, failed = 0;
    for (const QCborMap &result : std::as_const(m_results)) {
        failed += !result.value(QStringLiteral("error")).toString().isEmpty();
        for (const QCborValue &value : result.value(QStringLiteral("items")).toArray()) {
            const QString s = value.toMap().value(QStringLiteral("severity")).toString();
            errors += s == u"error";
            warnings += s == u"warning";
            infos += s == u"info";
        }
    }
    QStringList parts{tr("%n error(s)", nullptr, errors), tr("%n warning(s)", nullptr, warnings), tr("%n info", nullptr, infos)};
    if (failed)
        parts << tr("%n check(s) failed", nullptr, failed);
    m_summary->setText(parts.join(QStringLiteral(" · ")));
    const QString worst = errors || failed ? QStringLiteral("error") : warnings ? QStringLiteral("warning") : QString();
    QPalette palette = m_summary->palette();
    palette.setColor(QPalette::WindowText, worst.isEmpty() ? this->palette().color(QPalette::WindowText) : severityColor(worst));
    m_summary->setPalette(palette);
    const QString seconds = QLocale().toString(m_clock.elapsed() / 1000.0, 'f', 1);
    if (m_cancelled)
        setStatus(tr("Stopped: %1 of %2 checks done on %3").arg(m_results.size()).arg(m_order.size()).arg(m_ranSchema));
    else if (failed && m_results.size() < m_order.size())
        setStatus(tr("Stopped on an error after %1 of %2 checks").arg(m_results.size()).arg(m_order.size()), true);
    else
        setStatus(tr("Checked %1 in %2 s").arg(m_ranSchema, seconds));
}

void HealthCheckTab::updateButtons()
{
    const bool running = isRunning();
    m_run->setEnabled(!running);
    m_cancel->setEnabled(running && !m_cancelled);
    m_schemaBox->setEnabled(!running);
    m_save->setEnabled(!running && !m_results.isEmpty());
    m_askAi->setEnabled(!running && !m_results.isEmpty());
    bool fixes = false;
    for (const QCborValue &v : m_results.value(m_shown).value(QStringLiteral("items")).toArray())
        fixes = fixes || !v.toMap().value(QStringLiteral("fix")).toString().isEmpty();
    m_fix->setEnabled(fixes || !m_results.isEmpty());
}

QString HealthCheckTab::aiQuestion() const
{
    // 결과를 질문에 넣는다 (AI가 점검을 다시 돌리지 않게). 더 볼 것은 AI가 도구로 본다
    return QStringLiteral("These are the results of DBaro's health check of schema %1 on this database. Tell me which findings "
                          "matter most and in what order to fix them, and why. Look closer with the tools where it helps (for "
                          "example table_stats, describe_table, list_parameters or top_sql), and give the fixes with propose_sql, "
                          "saying what each one risks.\n\n%2")
        .arg(m_ranSchema.isEmpty() ? m_schema : m_ranSchema, AiDiagnostics::formatHealthCheck(results(), 15, 20000));
}

QList<QPair<QString, QCborMap>> HealthCheckTab::selectedItems() const
{
    const QCborArray items = m_results.value(m_shown).value(QStringLiteral("items")).toArray();
    QList<int> rows;
    for (const QModelIndex &index : m_items->selectionModel()->selectedRows())
        rows << index.row();
    std::sort(rows.begin(), rows.end());
    QList<QPair<QString, QCborMap>> list;
    for (int row : std::as_const(rows)) {
        const int i = m_items->item(row, SeverityColumn)->data(Qt::UserRole).toInt();
        list.append({m_shown, items.at(i).toMap()});
    }
    return list;
}

void HealthCheckTab::openFixScript(bool selectedOnly)
{
    QList<QPair<QString, QCborMap>> items;
    if (selectedOnly) {
        items = selectedItems();
    } else {
        for (const QCborValue &v : m_results.value(m_shown).value(QStringLiteral("items")).toArray())
            items.append({m_shown, v.toMap()});
    }
    const QString script = fixScript(profile().type, items);
    if (script.isEmpty()) {
        setStatus(tr("No fix script for these findings: they need a decision rather than a statement."));
        return;
    }
    emit openSqlRequested(script, tr("Fix: %1").arg(checkTitle(m_shown)));
}

void HealthCheckTab::openAllFixes()
{
    QList<QPair<QString, QCborMap>> items;
    for (const QString &check : std::as_const(m_order)) {
        for (const QCborValue &v : m_results.value(check).value(QStringLiteral("items")).toArray())
            items.append({check, v.toMap()});
    }
    const QString script = fixScript(profile().type, items);
    if (script.isEmpty()) {
        setStatus(tr("Nothing to fix by script."));
        return;
    }
    emit openSqlRequested(script, tr("Health Check Fixes"));
}

QCborArray HealthCheckTab::results() const
{
    QCborArray list;
    for (const QString &check : m_order) {
        if (m_results.contains(check))
            list.append(m_results.value(check));
    }
    return list;
}

bool HealthCheckTab::saveReport(const QString &path)
{
    ReportInfo info;
    info.connection = profile().name;
    info.database = Db::typeName(profile().type);
    if (!profile().database.isEmpty())
        info.database += QStringLiteral(" · ") + profile().database;
    info.schema = m_ranSchema;
    info.when = m_ranAt;
    const bool markdown = path.endsWith(QLatin1String(".md"), Qt::CaseInsensitive)
                          || path.endsWith(QLatin1String(".markdown"), Qt::CaseInsensitive);
    const QString text = markdown ? reportMarkdown(info, results()) : reportHtml(info, results());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8()) < 0 || !file.commit()) {
        setStatus(tr("Could not save the report: %1").arg(file.errorString()), true);
        return false;
    }
    return true;
}

void HealthCheckTab::activateItem(int row)
{
    if (row < 0 || row >= m_items->rowCount())
        return;
    const int i = m_items->item(row, SeverityColumn)->data(Qt::UserRole).toInt();
    const QCborMap item = m_results.value(m_shown).value(QStringLiteral("items")).toArray().at(i).toMap();
    emit openRequested(m_shown, item);
}
