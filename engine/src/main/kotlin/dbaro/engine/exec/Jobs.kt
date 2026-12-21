package dbaro.engine.exec

import java.sql.Connection
import java.sql.SQLException
import java.time.Duration
import java.time.LocalDate
import java.time.LocalDateTime
import java.time.ZoneId
import java.time.ZonedDateTime
import java.time.format.DateTimeFormatter
import java.time.temporal.ChronoUnit

/**
 * 작업(Job) 보기: DB 안에서 정해진 때에 도는 작업의 목록과 실행 기록.
 *
 * 작업마다 `kind`(scheduler·dbms_job·pg_cron·pgagent·event), `id`(실행 기록을 물을 때 쓰는 값), `owner`, `name`, `enabled`,
 * `state`, `schedule`, `lastStart`, `lastDuration`(초), `lastStatus`(succeeded·failed·running·...), `lastError`, `nextRun`,
 * `runs`, `failures`, `action`(실행하는 내용), `comments`. 시각은 이 세션의 시간대(엔진 PC의 시간대)로 보인다
 * (MySQL 이벤트는 이벤트 시간대).
 *
 * - Oracle: DBA_(못 읽으면 ALL_)SCHEDULER_JOBS와 SCHEDULER_JOB_RUN_DETAILS, 옛 DBMS_JOB은 DBA_JOBS(→ USER_JOBS).
 *   19c부터 DBMS_JOB 작업은 DBMS_JOB$_번호라는 스케줄러 작업이기도 해서 DBA_JOBS 쪽으로만 보인다.
 *   Oracle이 관리하는 스키마의 작업은 includeSystem일 때만.
 * - PostgreSQL: pg_cron(cron.job·job_run_details, 다음 실행은 cron 식과 cron.timezone으로 계산), pgAgent(pgagent.pga_job·pga_joblog).
 *   pg_cron 작업은 cron.database_name의 DB에만 있다.
 * - MySQL·MariaDB: information_schema.EVENTS (다음 실행은 STARTS + 간격으로 계산). 실행 기록은 남지 않는다 (LAST_EXECUTED만).
 */
internal object Jobs {
    private val TIME = DateTimeFormatter.ofPattern("yyyy-MM-dd HH:mm:ss")

    fun list(type: String, c: Connection, includeSystem: Boolean): Map<String, Any?> {
        val notes = ArrayList<String>()
        val jobs = when (type) {
            "oracle", "tibero" -> oracle(type, c, includeSystem, notes)
            "postgres" -> postgres(c, notes)
            "mysql", "mariadb" -> mysql(c, notes)
            else -> throw SQLException("Jobs are not supported for $type.")
        }
        return mapOf("jobs" to jobs, "notes" to notes)
    }

    fun runs(type: String, c: Connection, kind: String, id: String, limit: Int): Map<String, Any?> {
        val notes = ArrayList<String>()
        val runs = when (kind) {
            "scheduler" -> oracleRuns(c, id.substringBefore('.'), id.substringAfter('.'), limit)
            "dbms_job" -> {
                // 19c+: DBMS_JOB 작업도 스케줄러 기록에 DBMS_JOB$_번호로 남는다
                val owner = runCatching { Monitor.rows(c, "SELECT schema_user FROM dba_jobs WHERE job = ?", id.toLong()) }
                    .getOrElse { Monitor.rows(c, "SELECT schema_user FROM user_jobs WHERE job = ?", id.toLong()) }
                    .firstOrNull()?.get("schema_user")?.toString()
                val list = owner?.let { runCatching { oracleRuns(c, it, "DBMS_JOB\$_$id", limit) }.getOrNull() }.orEmpty()
                if (list.isEmpty()) notes.add("DBMS_JOB keeps no run history before Oracle 19c: only the last run and the failure count.")
                list
            }
            "pg_cron" -> Monitor.rows(
                c,
                """
                SELECT runid, status, return_message, command,
                       to_char(start_time, 'YYYY-MM-DD HH24:MI:SS') AS start_time, to_char(end_time, 'YYYY-MM-DD HH24:MI:SS') AS end_time,
                       EXTRACT(EPOCH FROM (end_time - start_time)) AS duration
                FROM cron.job_run_details WHERE jobid = ? ORDER BY start_time DESC NULLS LAST LIMIT $limit
                """,
                id.toLong(),
            ).map { r ->
                run(r["start_time"], r["end_time"], r["duration"], cronStatus(r["status"]?.toString()), null, r["return_message"])
            }
            "pgagent" -> Monitor.rows(
                c,
                """
                SELECT l.jlgid, l.jlgstatus, to_char(l.jlgstart, 'YYYY-MM-DD HH24:MI:SS') AS start_time, EXTRACT(EPOCH FROM l.jlgduration) AS duration,
                       (SELECT string_agg(s.jstname || ' (' || sl.jslstatus || COALESCE(', ' || sl.jslresult, '') || ')' ||
                                          COALESCE(': ' || NULLIF(sl.jsloutput, ''), ''), E'\n' ORDER BY sl.jslid)
                        FROM pgagent.pga_jobsteplog sl JOIN pgagent.pga_jobstep s ON s.jstid = sl.jsljstid WHERE sl.jsljlgid = l.jlgid) AS output
                FROM pgagent.pga_joblog l WHERE l.jlgjobid = ? ORDER BY l.jlgstart DESC LIMIT $limit
                """,
                id.toInt(),
            ).map { r -> run(r["start_time"], null, r["duration"], agentStatus(r["jlgstatus"]?.toString()), null, r["output"]) }
            "event" -> {
                notes.add("MySQL and MariaDB keep no run history for events: only the last time each one ran.")
                emptyList()
            }
            else -> throw SQLException("Unknown job kind: $kind")
        }
        return mapOf("runs" to runs, "notes" to notes)
    }

    private fun run(start: Any?, end: Any?, duration: Any?, status: String?, error: Any?, message: Any?): Map<String, Any?> = mapOf(
        "start" to start,
        "end" to end,
        "duration" to ((duration as? Number)?.toDouble() ?: duration?.toString()?.toDoubleOrNull()),
        "status" to status,
        "error" to error,
        "message" to message?.toString()?.takeIf { it.isNotBlank() },
    )

    // ---------------------------------------------------------------------
    // Oracle

    private const val SECONDS = "EXTRACT(DAY FROM %1\$s) * 86400 + EXTRACT(HOUR FROM %1\$s) * 3600 + EXTRACT(MINUTE FROM %1\$s) * 60 + EXTRACT(SECOND FROM %1\$s)"

    private fun seconds(column: String) = "ROUND(${SECONDS.format(column)}, 3)"

    private fun oracleStatus(status: String?): String? = when (status?.uppercase()) {
        null -> null
        "SUCCEEDED" -> "succeeded"
        "FAILED" -> "failed"
        "RUNNING" -> "running"
        "STOPPED" -> "stopped"
        else -> status.lowercase()
    }

    private fun oracle(type: String, c: Connection, includeSystem: Boolean, notes: MutableList<String>): List<Map<String, Any?>> {
        val jobs = ArrayList<Map<String, Any?>>()
        val system = TopSql.oracleSystemSchemas(type, c)
        val legacy = oracleLegacy(c, includeSystem, system, notes)
        val legacyNumbers = legacy.map { it["id"].toString() }.toSet()
        val prefix = when {
            runCatching { Monitor.rows(c, "SELECT 1 FROM dba_scheduler_jobs WHERE 1 = 0") }.isSuccess -> "dba"
            runCatching { Monitor.rows(c, "SELECT 1 FROM all_scheduler_jobs WHERE 1 = 0") }.isSuccess -> {
                notes.add("Only the jobs you can see are listed: DBA_SCHEDULER_JOBS could not be read.")
                "all"
            }
            else -> null
        }
        if (prefix == null) {
            if (type == "oracle") notes.add("Scheduler jobs could not be read.")
            return legacy
        }
        val filter = if (includeSystem) "" else "WHERE j.owner NOT IN ($system)"
        val last = runCatching {
            Monitor.rows(
                c,
                """
                SELECT owner, job_name, status, error#, additional_info FROM (
                  SELECT d.owner, d.job_name, d.status, d.error#, d.additional_info,
                         ROW_NUMBER() OVER (PARTITION BY d.owner, d.job_name ORDER BY d.log_date DESC) AS rn
                  FROM ${prefix}_scheduler_job_run_details d ${filter.replace("j.owner", "d.owner")}
                ) WHERE rn = 1
                """,
            ).associateBy { it["owner"].toString() + "." + it["job_name"] }
        }.getOrDefault(emptyMap())
        for (r in Monitor.rows(
            c,
            """
            SELECT j.owner, j.job_name, j.job_type, j.job_action, j.program_name, j.schedule_name, j.schedule_type, j.repeat_interval,
                   j.enabled, j.state, j.run_count, j.failure_count, j.comments, j.job_class,
                   TO_CHAR(j.last_start_date AT LOCAL, 'YYYY-MM-DD HH24:MI:SS') AS last_start,
                   ${seconds("j.last_run_duration")} AS last_duration,
                   TO_CHAR(j.next_run_date AT LOCAL, 'YYYY-MM-DD HH24:MI:SS') AS next_run,
                   TO_CHAR(j.start_date AT LOCAL, 'YYYY-MM-DD HH24:MI:SS') AS start_date
            FROM ${prefix}_scheduler_jobs j $filter
            ORDER BY j.owner, j.job_name
            """,
        )) {
            val owner = r["owner"].toString()
            val name = r["job_name"].toString()
            if (name.startsWith("DBMS_JOB\$_") && name.removePrefix("DBMS_JOB\$_") in legacyNumbers) continue
            val l = last["$owner.$name"]
            val enabled = r["enabled"]?.toString().equals("TRUE", true)
            val state = r["state"]?.toString()
            jobs.add(
                mapOf(
                    "kind" to "scheduler",
                    "id" to "$owner.$name",
                    "owner" to owner,
                    "name" to name,
                    "enabled" to enabled,
                    "state" to state,
                    "jobType" to (r["job_type"] ?: r["program_name"]?.let { "PROGRAM" }),
                    "schedule" to (r["repeat_interval"] ?: r["schedule_name"]?.let { "schedule $it" } ?: r["schedule_type"]),
                    "start" to r["start_date"],
                    "lastStart" to r["last_start"],
                    "lastDuration" to (r["last_duration"] as? Number)?.toDouble(),
                    "lastStatus" to (if (state == "RUNNING") "running" else oracleStatus(l?.get("status")?.toString())),
                    "lastError" to l?.let { e ->
                        val code = (e["error#"] as? Number)?.toLong() ?: 0L
                        // ADDITIONAL_INFO에 보통 "ORA-20123: ..."가 들어 있다: 있으면 그것만, 없으면 번호
                        val info = e["additional_info"]?.toString()?.trim()?.takeIf { it.isNotEmpty() }
                        when {
                            code == 0L -> null
                            info != null && info.contains("ORA-") -> info
                            info != null -> "ORA-%05d\n%s".format(code, info)
                            else -> "ORA-%05d".format(code)
                        }
                    },
                    "nextRun" to (if (enabled) r["next_run"] else null),
                    "runs" to (r["run_count"] as? Number)?.toLong(),
                    "failures" to (r["failure_count"] as? Number)?.toLong(),
                    "action" to (r["job_action"] ?: r["program_name"]?.let { "PROGRAM $it" }),
                    "comments" to r["comments"],
                    "jobClass" to r["job_class"],
                    "system" to (owner == "SYS" || owner == "SYSTEM"),
                ),
            )
        }
        return legacy + jobs
    }

    private fun oracleLegacy(c: Connection, includeSystem: Boolean, system: String, notes: MutableList<String>): List<Map<String, Any?>> {
        val filter = if (includeSystem) "" else "WHERE schema_user NOT IN ($system)"
        val rows = runCatching {
            Monitor.rows(
                c,
                """
                SELECT job, log_user, schema_user, broken, interval, failures, what,
                       TO_CHAR(last_date, 'YYYY-MM-DD HH24:MI:SS') AS last_date, TO_CHAR(this_date, 'YYYY-MM-DD HH24:MI:SS') AS this_date,
                       TO_CHAR(next_date, 'YYYY-MM-DD HH24:MI:SS') AS next_date, total_time
                FROM dba_jobs $filter ORDER BY job
                """,
            )
        }.getOrElse {
            runCatching {
                Monitor.rows(
                    c,
                    """
                    SELECT job, log_user, schema_user, broken, interval, failures, what,
                           TO_CHAR(last_date, 'YYYY-MM-DD HH24:MI:SS') AS last_date, TO_CHAR(this_date, 'YYYY-MM-DD HH24:MI:SS') AS this_date,
                           TO_CHAR(next_date, 'YYYY-MM-DD HH24:MI:SS') AS next_date, total_time
                    FROM user_jobs ORDER BY job
                    """,
                )
            }.getOrDefault(emptyList())
        }
        return rows.map { r ->
            val broken = r["broken"]?.toString() == "Y"
            val failures = (r["failures"] as? Number)?.toLong()
            mapOf(
                "kind" to "dbms_job",
                "id" to r["job"].toString(),
                "owner" to r["schema_user"],
                "name" to r["job"].toString(),
                "enabled" to !broken,
                "state" to when {
                    broken -> "BROKEN"
                    r["this_date"] != null -> "RUNNING"
                    else -> "SCHEDULED"
                },
                "jobType" to "DBMS_JOB",
                "schedule" to r["interval"],
                "lastStart" to r["last_date"],
                "lastStatus" to when {
                    r["this_date"] != null -> "running"
                    failures != null && failures > 0 -> "failed"
                    r["last_date"] != null -> "succeeded"
                    else -> null
                },
                "nextRun" to (if (broken) null else r["next_date"]),
                "failures" to failures,
                "action" to r["what"],
                "totalSeconds" to (r["total_time"] as? Number)?.toLong(),
            )
        }
    }

    private fun oracleRuns(c: Connection, owner: String, name: String, limit: Int): List<Map<String, Any?>> {
        val prefix = if (runCatching { Monitor.rows(c, "SELECT 1 FROM dba_scheduler_job_run_details WHERE 1 = 0") }.isSuccess) "dba" else "all"
        // OUTPUT·ERRORS(CLOB)는 18c부터 (BINARY_OUTPUT BLOB은 읽지 않는다)
        fun query(extra: String) = Monitor.rows(
            c,
            """
            SELECT * FROM (
              SELECT d.status, d.error#, d.additional_info$extra, TO_CHAR(d.actual_start_date AT LOCAL, 'YYYY-MM-DD HH24:MI:SS') AS start_text,
                     TO_CHAR(d.log_date AT LOCAL, 'YYYY-MM-DD HH24:MI:SS') AS end_text, ${seconds("d.run_duration")} AS duration_seconds
              FROM ${prefix}_scheduler_job_run_details d WHERE d.owner = ? AND d.job_name = ? ORDER BY d.log_date DESC
            ) WHERE ROWNUM <= $limit
            """,
            owner, name,
        )
        return runCatching { query(", d.output, d.errors") }.getOrElse { query("") }.map { r ->
            val code = (r["error#"] as? Number)?.toLong() ?: 0L
            val message = listOfNotNull(
                r["errors"]?.toString()?.takeIf { it.isNotBlank() },
                r["additional_info"]?.toString()?.takeIf { it.isNotBlank() },
                r["output"]?.toString()?.takeIf { it.isNotBlank() },
            ).distinct().joinToString("\n")
            run(r["start_text"], r["end_text"], r["duration_seconds"], oracleStatus(r["status"]?.toString()),
                if (code != 0L) "ORA-%05d".format(code) else null, message)
        }
    }

    // ---------------------------------------------------------------------
    // PostgreSQL

    private fun cronStatus(status: String?): String? = when (status) {
        null -> null
        "succeeded" -> "succeeded"
        "failed" -> "failed"
        "starting", "running", "sending", "connecting" -> "running"
        else -> status
    }

    private fun agentStatus(status: String?): String? = when (status) {
        null -> null
        "s" -> "succeeded"
        "f", "i" -> "failed"
        "r" -> "running"
        "d" -> "aborted"
        else -> status
    }

    private fun postgres(c: Connection, notes: MutableList<String>): List<Map<String, Any?>> {
        val jobs = ArrayList<Map<String, Any?>>()
        val exists = Monitor.rows(c, "SELECT to_regclass('cron.job') IS NOT NULL AS cron, to_regclass('cron.job_run_details') IS NOT NULL AS details, to_regclass('pgagent.pga_job') IS NOT NULL AS agent, current_database() AS db, current_setting('cron.database_name', true) AS cron_db, current_setting('cron.timezone', true) AS cron_zone")
            .first()
        if (exists["cron"] == true) jobs.addAll(pgCron(c, exists["details"] == true, exists["cron_zone"]?.toString(), notes))
        if (exists["agent"] == true) jobs.addAll(pgAgent(c))
        if (exists["cron"] != true && exists["agent"] != true) {
            val cronDb = exists["cron_db"]?.toString()?.takeIf { it.isNotEmpty() }
            notes.add(
                if (cronDb != null && cronDb != exists["db"]) "pg_cron keeps its jobs in the database $cronDb: connect to it to see them."
                else "No job scheduler in this database: install pg_cron (cron.job) or pgAgent (pgagent.pga_job).",
            )
        }
        return jobs
    }

    private fun pgCron(c: Connection, details: Boolean, zone: String?, notes: MutableList<String>): List<Map<String, Any?>> {
        val last = if (details) Monitor.rows(
            c,
            """
            SELECT DISTINCT ON (jobid) jobid, status, return_message, to_char(start_time, 'YYYY-MM-DD HH24:MI:SS') AS start_time,
                   EXTRACT(EPOCH FROM (end_time - start_time)) AS duration
            FROM cron.job_run_details ORDER BY jobid, start_time DESC NULLS LAST
            """,
        ).associateBy { it["jobid"].toString() } else emptyMap()
        val counts = if (details) Monitor.rows(
            c,
            "SELECT jobid, count(*) AS runs, count(*) FILTER (WHERE status = 'failed') AS failures FROM cron.job_run_details GROUP BY jobid",
        ).associateBy { it["jobid"].toString() } else emptyMap()
        if (!details) notes.add("This pg_cron keeps no run history (cron.job_run_details comes with pg_cron 1.4).")
        val cronZone = runCatching { ZoneId.of(zone ?: "GMT") }.getOrDefault(ZoneId.of("GMT"))
        val now = ZonedDateTime.now()
        return Monitor.rows(c, "SELECT * FROM cron.job ORDER BY jobid").map { r ->
            val id = r["jobid"].toString()
            val schedule = r["schedule"]?.toString().orEmpty()
            val active = r["active"] != false
            val l = last[id]
            val n = counts[id]
            mapOf(
                "kind" to "pg_cron",
                "id" to id,
                "owner" to r["username"],
                "name" to (r["jobname"]?.toString()?.takeIf { it.isNotEmpty() } ?: id),
                "enabled" to active,
                "state" to if (active) "ACTIVE" else "INACTIVE",
                "jobType" to "pg_cron",
                "schedule" to schedule,
                "database" to r["database"],
                "lastStart" to l?.get("start_time"),
                "lastDuration" to (l?.get("duration") as? Number)?.toDouble(),
                "lastStatus" to cronStatus(l?.get("status")?.toString()),
                "lastError" to (if (l?.get("status") == "failed") l["return_message"] else null),
                "nextRun" to (if (active) Cron.next(schedule, now.withZoneSameInstant(cronZone))?.withZoneSameInstant(now.zone)?.format(TIME) else null),
                "runs" to (n?.get("runs") as? Number)?.toLong(),
                "failures" to (n?.get("failures") as? Number)?.toLong(),
                "action" to r["command"],
            )
        }
    }

    private fun pgAgent(c: Connection): List<Map<String, Any?>> {
        val last = Monitor.rows(
            c,
            """
            SELECT DISTINCT ON (jlgjobid) jlgjobid, jlgstatus, to_char(jlgstart, 'YYYY-MM-DD HH24:MI:SS') AS start_time,
                   EXTRACT(EPOCH FROM jlgduration) AS duration
            FROM pgagent.pga_joblog ORDER BY jlgjobid, jlgstart DESC
            """,
        ).associateBy { it["jlgjobid"].toString() }
        val counts = Monitor.rows(
            c,
            "SELECT jlgjobid, count(*) AS runs, count(*) FILTER (WHERE jlgstatus IN ('f', 'i')) AS failures FROM pgagent.pga_joblog GROUP BY jlgjobid",
        ).associateBy { it["jlgjobid"].toString() }
        return Monitor.rows(
            c,
            """
            SELECT j.jobid, j.jobname, j.jobdesc, j.jobenabled, to_char(j.jobnextrun, 'YYYY-MM-DD HH24:MI:SS') AS next_run,
                   (SELECT string_agg(s.jscname, ', ' ORDER BY s.jscname) FROM pgagent.pga_schedule s WHERE s.jscjobid = j.jobid AND s.jscenabled) AS schedules,
                   (SELECT string_agg(t.jstname || ': ' || t.jstcode, E'\n' ORDER BY t.jstname) FROM pgagent.pga_jobstep t WHERE t.jstjobid = j.jobid AND t.jstenabled) AS steps
            FROM pgagent.pga_job j ORDER BY j.jobname
            """,
        ).map { r ->
            val id = r["jobid"].toString()
            val enabled = r["jobenabled"] == true
            val l = last[id]
            val status = agentStatus(l?.get("jlgstatus")?.toString())
            mapOf(
                "kind" to "pgagent",
                "id" to id,
                "owner" to null,
                "name" to r["jobname"],
                "enabled" to enabled,
                "state" to if (enabled) "ENABLED" else "DISABLED",
                "jobType" to "pgAgent",
                "schedule" to r["schedules"],
                "lastStart" to l?.get("start_time"),
                "lastDuration" to (l?.get("duration") as? Number)?.toDouble(),
                "lastStatus" to status,
                "nextRun" to (if (enabled) r["next_run"] else null),
                "runs" to (counts[id]?.get("runs") as? Number)?.toLong(),
                "failures" to (counts[id]?.get("failures") as? Number)?.toLong(),
                "action" to r["steps"],
                "comments" to r["jobdesc"]?.toString()?.takeIf { it.isNotEmpty() },
            )
        }
    }

    // ---------------------------------------------------------------------
    // MySQL·MariaDB

    private fun mysql(c: Connection, notes: MutableList<String>): List<Map<String, Any?>> {
        val scheduler = runCatching { Monitor.scalar(c, "SELECT @@global.event_scheduler") }.getOrNull()
        if (scheduler != null && !scheduler.equals("ON", true))
            notes.add("The event scheduler is $scheduler: events do not run. SET GLOBAL event_scheduler = ON starts it.")
        return Monitor.rows(
            c,
            """
            SELECT e.event_schema, e.event_name, e.definer, e.time_zone, e.event_definition, e.event_type,
                   DATE_FORMAT(e.execute_at, '%Y-%m-%d %H:%i:%s') AS execute_at, e.interval_value, e.interval_field,
                   DATE_FORMAT(e.starts, '%Y-%m-%d %H:%i:%s') AS starts, DATE_FORMAT(e.ends, '%Y-%m-%d %H:%i:%s') AS ends,
                   e.status, e.on_completion, DATE_FORMAT(e.created, '%Y-%m-%d %H:%i:%s') AS created,
                   DATE_FORMAT(e.last_executed, '%Y-%m-%d %H:%i:%s') AS last_executed, e.event_comment,
                   DATE_FORMAT(CASE WHEN e.time_zone = 'SYSTEM' OR e.time_zone = @@session.time_zone THEN NOW()
                                    ELSE COALESCE(CONVERT_TZ(NOW(), @@session.time_zone, e.time_zone), NOW()) END, '%Y-%m-%d %H:%i:%s') AS now_at
            FROM information_schema.events e ORDER BY e.event_schema, e.event_name
            """,
        ).map { r ->
            val enabled = r["status"]?.toString() == "ENABLED"
            val recurring = r["event_type"]?.toString() == "RECURRING"
            val now = parse(r["now_at"])
            val schedule = if (recurring) buildString {
                append("EVERY ").append(r["interval_value"]).append(' ').append(r["interval_field"])
                r["starts"]?.let { append(" STARTS ").append(it) }
                r["ends"]?.let { append(" ENDS ").append(it) }
            } else "AT ${r["execute_at"]}"
            val next = when {
                !enabled || now == null -> null
                recurring -> nextEventRun(parse(r["starts"]) ?: parse(r["created"]), r["interval_value"]?.toString(), r["interval_field"]?.toString(), parse(r["ends"]), now)
                else -> parse(r["execute_at"])?.takeIf { it.isAfter(now) }
            }
            mapOf(
                "kind" to "event",
                "id" to "${r["event_schema"]}.${r["event_name"]}",
                "owner" to r["event_schema"],
                "name" to r["event_name"],
                "enabled" to enabled,
                "state" to r["status"],
                "jobType" to r["event_type"],
                "schedule" to schedule,
                "timeZone" to r["time_zone"],
                "definer" to r["definer"],
                "lastStart" to r["last_executed"],
                "nextRun" to next?.format(TIME),
                "action" to r["event_definition"],
                "comments" to r["event_comment"]?.toString()?.takeIf { it.isNotEmpty() },
                "onCompletion" to r["on_completion"],
            )
        }
    }

    private fun parse(value: Any?): LocalDateTime? = value?.toString()?.let { runCatching { LocalDateTime.parse(it, TIME) }.getOrNull() }

    /**
     * 반복 이벤트의 다음 실행: starts + k × 간격 중 now보다 뒤인 첫 때 (ends를 넘으면 없음).
     * 간격은 MySQL INTERVAL 단위 (YEAR, QUARTER, MONTH, WEEK, DAY, HOUR, MINUTE, SECOND와 YEAR_MONTH, DAY_HOUR 같은 묶음: '1:30').
     */
    internal fun nextEventRun(starts: LocalDateTime?, value: String?, field: String?, ends: LocalDateTime?, now: LocalDateTime): LocalDateTime? {
        if (starts == null || value == null || field == null) return null
        val parts = value.trim().removePrefix("'").removeSuffix("'").split(Regex("[^0-9]+")).filter { it.isNotEmpty() }.map { it.toLong() }
        if (parts.isEmpty()) return null
        fun tail(n: Int): List<Long> = List(maxOf(0, n - parts.size)) { 0L } + parts.takeLast(n)
        var months = 0L
        var seconds = 0L
        when (field.uppercase()) {
            "YEAR" -> months = parts[0] * 12
            "QUARTER" -> months = parts[0] * 3
            "MONTH" -> months = parts[0]
            "YEAR_MONTH" -> tail(2).let { months = it[0] * 12 + it[1] }
            "WEEK" -> seconds = parts[0] * 7 * 86400
            "DAY" -> seconds = parts[0] * 86400
            "HOUR" -> seconds = parts[0] * 3600
            "MINUTE" -> seconds = parts[0] * 60
            "SECOND" -> seconds = parts[0]
            "DAY_HOUR" -> tail(2).let { seconds = it[0] * 86400 + it[1] * 3600 }
            "DAY_MINUTE" -> tail(3).let { seconds = it[0] * 86400 + it[1] * 3600 + it[2] * 60 }
            "DAY_SECOND" -> tail(4).let { seconds = it[0] * 86400 + it[1] * 3600 + it[2] * 60 + it[3] }
            "HOUR_MINUTE" -> tail(2).let { seconds = it[0] * 3600 + it[1] * 60 }
            "HOUR_SECOND" -> tail(3).let { seconds = it[0] * 3600 + it[1] * 60 + it[2] }
            "MINUTE_SECOND" -> tail(2).let { seconds = it[0] * 60 + it[1] }
            else -> return null
        }
        val next: LocalDateTime = when {
            !now.isBefore(starts) && months > 0 -> {
                var k = maxOf(0L, ChronoUnit.MONTHS.between(starts, now) / months)
                var at = starts.plusMonths(k * months)
                while (!at.isAfter(now)) at = starts.plusMonths(++k * months)
                at
            }
            !now.isBefore(starts) && seconds > 0 -> {
                val k = Duration.between(starts, now).seconds / seconds + 1
                starts.plusSeconds(k * seconds)
            }
            months > 0 || seconds > 0 -> starts
            else -> return null
        }
        return next.takeIf { ends == null || !it.isAfter(ends) }
    }

    /**
     * cron 식의 다음 때 (분 시 일 월 요일; *, 목록, 범위, /간격, JAN·MON 같은 이름, 일의 $ = 그 달 마지막 날,
     * @hourly·@daily·@weekly·@monthly·@yearly). pg_cron의 'N seconds'와 @reboot는 null.
     * 일과 요일을 둘 다 정하면 어느 하나만 맞아도 된다 (cron 규칙).
     */
    internal object Cron {
        private val MONTHS = listOf("JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC")
        private val DAYS = listOf("SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT")

        fun next(expression: String, from: ZonedDateTime): ZonedDateTime? {
            val text = when (expression.trim().lowercase()) {
                "@yearly", "@annually" -> "0 0 1 1 *"
                "@monthly" -> "0 0 1 * *"
                "@weekly" -> "0 0 * * 0"
                "@daily", "@midnight" -> "0 0 * * *"
                "@hourly" -> "0 * * * *"
                else -> expression.trim()
            }
            val fields = text.split(Regex("\\s+"))
            if (fields.size != 5) return null
            val minutes = field(fields[0], 0, 59, emptyList()) ?: return null
            val hours = field(fields[1], 0, 23, emptyList()) ?: return null
            val lastDay = fields[2] == "$"
            val days = if (lastDay) emptySet() else field(fields[2], 1, 31, emptyList()) ?: return null
            val months = field(fields[3], 1, 12, MONTHS, 1) ?: return null
            val weekdays = (field(fields[4], 0, 7, DAYS) ?: return null).map { it % 7 }.toSet()
            val dayStar = fields[2].startsWith("*")
            val weekStar = fields[4].startsWith("*")
            fun dayMatches(date: LocalDate): Boolean {
                val dom = if (lastDay) date.dayOfMonth == date.lengthOfMonth() else date.dayOfMonth in days
                val dow = (date.dayOfWeek.value % 7) in weekdays // 일요일 = 0
                return when {
                    lastDay -> dom && (weekStar || dow)
                    dayStar && weekStar -> true
                    dayStar -> dow
                    weekStar -> dom
                    else -> dom || dow
                }
            }
            val start = from.truncatedTo(ChronoUnit.MINUTES).plusMinutes(1)
            var date = start.toLocalDate()
            repeat(366 * 5) {
                if (date.monthValue in months && dayMatches(date)) {
                    for (h in hours.sorted()) {
                        for (m in minutes.sorted()) {
                            val at = ZonedDateTime.of(date.atTime(h, m), from.zone)
                            if (!at.isBefore(start)) return at
                        }
                    }
                }
                date = date.plusDays(1)
            }
            return null
        }

        private fun field(text: String, min: Int, max: Int, names: List<String>, nameBase: Int = 0): Set<Int>? {
            val result = HashSet<Int>()
            fun value(s: String): Int? {
                val index = names.indexOf(s.uppercase())
                return if (index >= 0) index + nameBase else s.toIntOrNull()
            }
            for (part in text.split(',')) {
                val (range, step) = part.split('/', limit = 2).let { it[0] to (it.getOrNull(1)?.toIntOrNull() ?: if (it.size > 1) return null else 1) }
                if (step <= 0) return null
                val (from, to) = when {
                    range == "*" -> min to max
                    range.contains('-') -> (value(range.substringBefore('-')) ?: return null) to (value(range.substringAfter('-')) ?: return null)
                    else -> (value(range) ?: return null).let { it to if (part.contains('/')) max else it }
                }
                if (from < min || to > max || from > to) return null
                for (v in from..to step step) result.add(v)
            }
            return result
        }
    }
}
