package dbaro.engine.exec

import java.sql.Connection
import java.sql.SQLException
import java.util.Locale

/**
 * Top SQL: 많이 쓴 SQL 순위, SQL_ID로 찾기, 그 SQL의 계획과 바인드 값.
 * 통계는 DB가 문장마다 쌓아 둔 누적 값이다 (문장이 공유 풀·통계 표에 들어온 뒤부터).
 *
 * - Oracle: V$SQLAREA(문장마다 합친 값), SQL_ID로 찾으면 V$SQL(자식 커서마다). 계획은 DBMS_XPLAN.DISPLAY_CURSOR,
 *   바인드 값은 V$SQL_BIND_CAPTURE, 없으면 계획에 남은 peeked 바인드(V$SQL_PLAN.OTHER_XML).
 *   AWR(DBA_HIST_*)은 Diagnostics Pack 라이선스가 있어야 해서 읽지 않는다.
 * - Tibero: Oracle과 같은 이름의 뷰를 읽는다 (실제 DB로 확인하지 못함)
 * - PostgreSQL: pg_stat_statements 확장 (서버가 shared_preload_libraries로 올리고, 그 DB에 CREATE EXTENSION).
 *   값 자리는 $1로 바뀐 글이다. 계획은 EXPLAIN (PostgreSQL 16+는 $1이 있어도 GENERIC_PLAN으로)
 * - MySQL·MariaDB: performance_schema.events_statements_summary_by_digest (값 자리는 ?).
 *   MySQL 8은 실제 값이 든 예시 문장(QUERY_SAMPLE_TEXT)이 있어 그것으로 EXPLAIN 한다. MariaDB는 performance_schema가 기본으로 꺼져 있다.
 *
 * 계획을 보려고 실행하는 EXPLAIN은 읽기 전용 트랜잭션 안에서 하고 되돌린다. 문장 하나만, 계획을 볼 수 있는 종류만 받는다.
 */
object TopSql {
    const val DEFAULT_LIMIT = 50
    private const val MAX_LIMIT = 500
    private const val MAX_PLANS = 5
    private val ORACLE_SQL_ID = Regex("^[0-9a-z]{13}$")
    private val PG_PARAMETER = Regex("""\$\d+""")
    private val DOLLAR_TAG = Regex("""\$[A-Za-z_]*\$""")
    private val EXPLAINABLE = setOf("SELECT", "WITH", "VALUES", "TABLE", "INSERT", "UPDATE", "DELETE", "MERGE")
    private const val V_SQL = "v\$sql"
    private const val V_SQLAREA = "v\$sqlarea"

    /** Oracle 11g처럼 ALL_USERS.ORACLE_MAINTAINED가 없을 때 빼는 스키마 (Tibero 포함) */
    private val ORACLE_SYSTEM_SCHEMAS = listOf(
        "SYS", "SYSTEM", "DBSNMP", "SYSMAN", "OUTLN", "MDSYS", "ORDSYS", "ORDDATA", "ORDPLUGINS", "EXFSYS", "WMSYS",
        "CTXSYS", "XDB", "OLAPSYS", "APPQOSSYS", "AUDSYS", "GSMADMIN_INTERNAL", "ORACLE_OCM", "LBACSYS", "DVSYS",
        "OJVMSYS", "DBSFWUSER", "REMOTE_SCHEDULER_AGENT", "SYSBACKUP", "SYSDG", "SYSKM", "SYSRAC", "XS\$NULL",
        "SYSCAT", "SYSGIS", "TIBERO", "TIBERO1",
    )
    private val MYSQL_SYSTEM_SCHEMAS = "'mysql', 'sys', 'performance_schema', 'information_schema'"

    /**
     * orderBy: elapsed(경과 시간 합), cpu, reads(Oracle buffer gets, PostgreSQL shared 블록, MySQL 살펴본 행),
     * diskReads(물리 읽기), executions, rows, avgElapsed(한 번 실행에 든 시간)
     */
    data class Request(
        val orderBy: String = "elapsed",
        val limit: Int = DEFAULT_LIMIT,
        val excludeSystem: Boolean = true, // Oracle·MySQL: 시스템 스키마가 파싱한 SQL을 뺀다
        val allDatabases: Boolean = false, // PostgreSQL: 모든 DB의 문장 (기본은 지금 DB만)
        val contains: String? = null,      // 글에 이 말이 든 문장만 (대소문자 무시)
        val sqlId: String? = null,         // Oracle SQL_ID(자식 커서마다 한 줄), PostgreSQL queryid, MySQL digest
    )

    private class Result {
        var available = true
        var setup: String? = null
        var setupSql: String? = null
        var since: String? = null
        var orderBy = "elapsed"
        val notes = ArrayList<String>()
    }

    fun list(type: String, c: Connection, request: Request): Map<String, Any?> {
        val result = Result()
        result.orderBy = request.orderBy
        val limit = request.limit.coerceIn(1, MAX_LIMIT)
        val r = request.copy(
            limit = limit,
            contains = request.contains?.trim()?.takeIf { it.isNotEmpty() },
            sqlId = request.sqlId?.trim()?.takeIf { it.isNotEmpty() },
        )
        val statements = try {
            when (type) {
                "oracle", "tibero" -> oracle(type, c, r, result)
                "postgres" -> postgres(c, r, result)
                "mysql", "mariadb" -> mysql(type, c, r, result)
                else -> throw SQLException("Top SQL is not supported for $type.")
            }
        } catch (e: SQLException) {
            throw hint(type, e)
        }
        return mapOf(
            "statements" to statements, "available" to result.available, "setup" to result.setup,
            "setupSql" to result.setupSql, "since" to result.since, "orderBy" to result.orderBy, "notes" to result.notes,
        )
    }

    // ---------------------------------------------------------------------
    // Oracle·Tibero

    private fun oracle(type: String, c: Connection, r: Request, result: Result): List<Map<String, Any?>> {
        val key = when (r.orderBy) {
            "cpu" -> "a.cpu_time"
            "reads" -> "a.buffer_gets"
            "diskReads" -> "a.disk_reads"
            "executions" -> "a.executions"
            "rows" -> "a.rows_processed"
            "avgElapsed" -> "a.elapsed_time / NULLIF(a.executions, 0)"
            else -> "a.elapsed_time".also { result.orderBy = "elapsed" }
        }
        val children = r.sqlId != null
        val where = ArrayList<String>()
        val binds = ArrayList<Any?>()
        if (children) {
            val id = r.sqlId!!.lowercase(Locale.ROOT)
            if (!ORACLE_SQL_ID.matches(id)) throw IllegalArgumentException("A SQL_ID is 13 letters and digits, like 7b2twsn8vgfsc.")
            where += "a.sql_id = ?"
            binds += id
        } else {
            if (r.excludeSystem) where += "a.parsing_schema_name NOT IN (${oracleSystemSchemas(type, c)})"
            if (r.contains != null) {
                where += "UPPER(a.sql_text) LIKE ? ESCAPE '\\'"
                binds += "%" + likeEscape(r.contains.uppercase(Locale.ROOT)) + "%"
            }
        }
        val share = if (r.orderBy == "avgElapsed") "NULL" else "RATIO_TO_REPORT($key) OVER ()"
        val sql = """
            SELECT t.*,
                   (SELECT q.sql_fulltext FROM $V_SQL q WHERE q.sql_id = t.sql_id AND ROWNUM = 1) AS full_text,
                   (SELECT COUNT(DISTINCT q.plan_hash_value) FROM $V_SQL q WHERE q.sql_id = t.sql_id) AS plans
              FROM (
                SELECT a.sql_id, a.parsing_schema_name, a.module, a.command_type, a.sql_text,
                       a.executions, a.elapsed_time, a.cpu_time, a.buffer_gets, a.disk_reads, a.rows_processed,
                       a.user_io_wait_time, a.application_wait_time, a.concurrency_wait_time, a.cluster_wait_time,
                       a.plan_hash_value, a.parse_calls, a.sorts, a.first_load_time, a.last_active_time,
                       ${if (children) "a.child_number, NULL AS version_count" else "NULL AS child_number, a.version_count"},
                       $share AS share_of_total
                  FROM ${if (children) V_SQL else V_SQLAREA} a
                 ${if (where.isEmpty()) "" else "WHERE " + where.joinToString(" AND ")}
                 ORDER BY $key DESC NULLS LAST${if (children) ", a.child_number" else ""}
              ) t
             WHERE ROWNUM <= ${r.limit}
        """
        val rows = Monitor.rows(c, sql, *binds.toTypedArray())
        result.since = runCatching {
            Monitor.scalar(c, "SELECT TO_CHAR(startup_time, 'YYYY-MM-DD HH24:MI:SS') FROM v\$instance")
        }.getOrNull()?.let { "instance started $it" }
        if (children && rows.isEmpty()) {
            result.notes += "SQL_ID ${r.sqlId} is not in the shared pool (V\$SQL). It may have aged out or run on another instance."
        }
        return rows.map { row ->
            val sqlId = row.str("sql_id")
            val child = row.long("child_number")
            val executions = row.long("executions")
            val elapsed = row.micros("elapsed_time")
            statement(
                id = if (child != null) "$sqlId/$child" else sqlId.orEmpty(),
                sqlId = sqlId,
                child = child,
                sql = row.str("full_text") ?: row.str("sql_text"),
                normalized = false,
                kind = oracleCommand(row.long("command_type")),
                schema = row.str("parsing_schema_name"),
                module = row.str("module"),
                executions = executions,
                elapsedMs = elapsed,
                avgElapsedMs = average(elapsed, executions),
                cpuMs = row.micros("cpu_time"),
                ioWaitMs = row.micros("user_io_wait_time"),
                lockWaitMs = row.micros("application_wait_time"),
                concurrencyWaitMs = row.micros("concurrency_wait_time"),
                clusterWaitMs = row.micros("cluster_wait_time"),
                logicalReads = row.long("buffer_gets"),
                physicalReads = row.long("disk_reads"),
                rows = row.long("rows_processed"),
                planHash = row.str("plan_hash_value"),
                plans = row.long("plans"),
                versions = row.long("version_count"),
                parseCalls = row.long("parse_calls"),
                sorts = row.long("sorts"),
                firstSeen = row.str("first_load_time")?.replace('/', ' '),
                lastActive = row.str("last_active_time"),
                share = row.dbl("share_of_total"),
            )
        }
    }

    /** Oracle이 관리하는 스키마 (12c+ ALL_USERS.ORACLE_MAINTAINED, 없으면 잘 알려진 이름) */
    internal fun oracleSystemSchemas(type: String, c: Connection): String {
        if (type == "oracle") {
            val maintained = runCatching {
                Monitor.scalar(c, "SELECT COUNT(*) FROM all_users WHERE oracle_maintained = 'Y' AND ROWNUM = 1")
            }.isSuccess
            if (maintained) return "SELECT u.username FROM all_users u WHERE u.oracle_maintained = 'Y'"
        }
        return ORACLE_SYSTEM_SCHEMAS.joinToString(", ") { "'$it'" }
    }

    private fun oracleCommand(type: Long?): String? = when (type) {
        2L -> "INSERT"
        3L -> "SELECT"
        6L -> "UPDATE"
        7L -> "DELETE"
        189L -> "MERGE"
        47L -> "PL/SQL"
        170L -> "CALL"
        null -> null
        else -> "OTHER"
    }

    // ---------------------------------------------------------------------
    // PostgreSQL

    private fun postgres(c: Connection, r: Request, result: Result): List<Map<String, Any?>> {
        val preload = runCatching { Monitor.scalar(c, "SHOW shared_preload_libraries") }.getOrNull().orEmpty()
        val loaded = preload.split(',').any { it.trim().trim('"') == "pg_stat_statements" }
        val withLibrary = if (preload.isBlank()) "pg_stat_statements" else "$preload, pg_stat_statements"
        val restart = "ALTER SYSTEM SET shared_preload_libraries = '${withLibrary.replace("'", "''")}';\n" +
            "-- restart PostgreSQL, then in this database:\n"
        val schema = Monitor.rows(
            c,
            "SELECT n.nspname FROM pg_extension e JOIN pg_namespace n ON n.oid = e.extnamespace WHERE e.extname = 'pg_stat_statements'",
        ).firstOrNull()?.str("nspname")
        if (schema == null) {
            result.available = false
            result.setup = if (loaded) {
                "The server loads pg_stat_statements, but this database has no pg_stat_statements extension. " +
                    "Create it once (needs a superuser or a database owner)."
            } else {
                "Top SQL needs the pg_stat_statements extension. Add it to shared_preload_libraries, restart PostgreSQL, " +
                    "then create the extension in this database (needs a superuser)."
            }
            result.setupSql = (if (loaded) "" else restart) + "CREATE EXTENSION pg_stat_statements;"
            return emptyList()
        }
        val view = "${quoteIdent(schema)}.pg_stat_statements"
        val columns = try {
            c.createStatement().use { st ->
                st.executeQuery("SELECT * FROM $view WHERE false").use { rs ->
                    (1..rs.metaData.columnCount).map { rs.metaData.getColumnName(it).lowercase(Locale.ROOT) }.toSet()
                }
            }
        } catch (e: SQLException) {
            if (e.message?.contains("shared_preload_libraries") != true) throw e
            result.available = false
            result.setup = "The pg_stat_statements extension is created, but the server does not load it. " +
                "Add it to shared_preload_libraries and restart PostgreSQL (needs a superuser)."
            result.setupSql = restart.substringBefore("\n-- restart") + "\n-- then restart PostgreSQL"
            return emptyList()
        }
        fun col(vararg names: String) = names.firstOrNull { it in columns }
        val total = col("total_exec_time", "total_time")!!
        val mean = col("mean_exec_time", "mean_time")!!
        val max = col("max_exec_time", "max_time")
        val ioRead = col("shared_blk_read_time", "blk_read_time")
        val ioWrite = col("shared_blk_write_time", "blk_write_time")
        val ioTiming = runCatching { Monitor.scalar(c, "SHOW track_io_timing") }.getOrNull() == "on"

        val key = when (r.orderBy) {
            "reads" -> "(s.shared_blks_hit + s.shared_blks_read)"
            "diskReads" -> "s.shared_blks_read"
            "executions" -> "s.calls"
            "rows" -> "s.rows"
            "avgElapsed" -> "s.$mean"
            "elapsed" -> "s.$total"
            else -> "s.$total".also {
                result.notes += "PostgreSQL does not count CPU time per statement: sorted by elapsed time."
                result.orderBy = "elapsed"
            }
        }
        val where = ArrayList<String>()
        val binds = ArrayList<Any?>()
        if (r.sqlId != null) {
            where += "s.queryid::text = ?"
            binds += r.sqlId
        } else {
            if (r.contains != null) {
                where += "s.query ILIKE ? ESCAPE '\\'"
                binds += "%" + likeEscape(r.contains) + "%"
            }
        }
        if (!r.allDatabases) where += "s.dbid = (SELECT oid FROM pg_database WHERE datname = current_database())"
        val share = if (r.orderBy == "avgElapsed") "NULL" else "($key)::float8 / NULLIF(SUM(($key)::float8) OVER (), 0)"
        val sql = """
            SELECT s.queryid::text AS queryid, s.userid::text AS userid, s.dbid::text AS dbid, r.rolname, d.datname, s.query,
                   s.calls, s.$total AS total_ms, s.$mean AS mean_ms, ${max?.let { "s.$it" } ?: "NULL"} AS max_ms, s.rows,
                   s.shared_blks_hit + s.shared_blks_read AS blocks, s.shared_blks_read AS reads, s.temp_blks_written,
                   ${if (ioTiming && ioRead != null && ioWrite != null) "s.$ioRead + s.$ioWrite" else "NULL"} AS io_ms,
                   ${col("total_plan_time")?.let { "s.$it" } ?: "NULL"} AS plan_ms,
                   ${col("stats_since")?.let { "s.$it" } ?: "NULL"} AS stats_since,
                   $share AS share_of_total
              FROM $view s
              LEFT JOIN pg_roles r ON r.oid = s.userid
              LEFT JOIN pg_database d ON d.oid = s.dbid
             ${if (where.isEmpty()) "" else "WHERE " + where.joinToString(" AND ")}
             ORDER BY $key DESC NULLS LAST
             LIMIT ${r.limit}
        """
        val rows = Monitor.rows(c, sql, *binds.toTypedArray())
        result.since = runCatching {
            Monitor.rows(c, "SELECT stats_reset FROM ${quoteIdent(schema)}.pg_stat_statements_info").firstOrNull()?.str("stats_reset")
        }.getOrNull()?.let { "counted since the statistics were reset $it" }
        if (rows.any { it.str("query") == "<insufficient privilege>" }) {
            result.notes += "Statements of other users show as <insufficient privilege>. The pg_read_all_stats role shows them."
        }
        return rows.map { row ->
            val calls = row.long("calls")
            val elapsed = row.dbl("total_ms")
            val text = row.str("query")
            statement(
                id = "${row.str("queryid")}:${row.str("userid")}:${row.str("dbid")}",
                sqlId = row.str("queryid"),
                sql = text,
                normalized = true,
                kind = text?.let { ActualPlan.statementKind(it) },
                user = row.str("rolname"),
                database = row.str("datname"),
                executions = calls,
                elapsedMs = elapsed,
                avgElapsedMs = row.dbl("mean_ms"),
                maxElapsedMs = row.dbl("max_ms"),
                ioWaitMs = row.dbl("io_ms"),
                logicalReads = row.long("blocks"),
                physicalReads = row.long("reads"),
                rows = row.long("rows"),
                tempWrites = row.long("temp_blks_written"),
                planMs = row.dbl("plan_ms")?.takeIf { it > 0 },
                firstSeen = row.str("stats_since"),
                share = row.dbl("share_of_total"),
            )
        }
    }

    // ---------------------------------------------------------------------
    // MySQL·MariaDB

    private fun mysql(type: String, c: Connection, r: Request, result: Result): List<Map<String, Any?>> {
        val on = Monitor.scalar(c, "SELECT @@performance_schema")
        if (on != "1" && !on.equals("ON", ignoreCase = true)) {
            result.available = false
            val section = if (type == "mariadb") "[mariadb]" else "[mysqld]"
            result.setup = "performance_schema is turned off on this server, so it keeps no statement statistics. " +
                "Turn it on in the server configuration (my.cnf) and restart the server."
            result.setupSql = "$section\nperformance_schema = ON"
            return emptyList()
        }
        val digests = runCatching {
            Monitor.scalar(c, "SELECT ENABLED FROM performance_schema.setup_consumers WHERE NAME = 'statements_digest'")
        }.getOrNull()
        if (digests.equals("NO", ignoreCase = true)) {
            result.notes += "The statements_digest consumer is turned off, so new statements are not counted. " +
                "UPDATE performance_schema.setup_consumers SET ENABLED = 'YES' WHERE NAME = 'statements_digest' turns it on."
        }
        val table = "performance_schema.events_statements_summary_by_digest"
        val columns = c.createStatement().use { st ->
            st.executeQuery("SELECT * FROM $table LIMIT 0").use { rs ->
                (1..rs.metaData.columnCount).map { rs.metaData.getColumnName(it).uppercase(Locale.ROOT) }.toSet()
            }
        }
        // MySQL 8.0.28+는 SUM_CPU_TIME이 있지만 events_statements_cpu 소비자가 켜져 있어야 센다 (기본은 꺼짐: 모두 0)
        val cpuConsumer = runCatching {
            Monitor.scalar(c, "SELECT ENABLED FROM performance_schema.setup_consumers WHERE NAME = 'events_statements_cpu'")
        }.getOrNull()
        val hasCpu = "SUM_CPU_TIME" in columns && cpuConsumer.equals("YES", ignoreCase = true)
        val hasSample = "QUERY_SAMPLE_TEXT" in columns
        val key = when (r.orderBy) {
            "cpu" -> if (hasCpu) "SUM_CPU_TIME" else null
            "reads" -> "SUM_ROWS_EXAMINED"
            "executions" -> "COUNT_STAR"
            "rows" -> "(SUM_ROWS_SENT + SUM_ROWS_AFFECTED)"
            "avgElapsed" -> "AVG_TIMER_WAIT"
            "elapsed" -> "SUM_TIMER_WAIT"
            else -> null
        } ?: "SUM_TIMER_WAIT".also {
            result.notes += when {
                r.orderBy != "cpu" -> "This server does not count physical reads per statement: sorted by elapsed time."
                "SUM_CPU_TIME" in columns -> "CPU time per statement is not counted (the events_statements_cpu consumer is off): sorted by elapsed time. " +
                    "UPDATE performance_schema.setup_consumers SET ENABLED = 'YES' WHERE NAME = 'events_statements_cpu' turns it on."
                else -> "This server does not count CPU time per statement (MySQL 8.0.28+ does): sorted by elapsed time."
            }
            result.orderBy = "elapsed"
        }
        val where = ArrayList<String>()
        val binds = ArrayList<Any?>()
        if (r.sqlId != null) {
            where += "DIGEST = ?"
            binds += r.sqlId
        } else {
            if (r.excludeSystem) where += "(SCHEMA_NAME IS NULL OR SCHEMA_NAME NOT IN ($MYSQL_SYSTEM_SCHEMAS))"
            if (r.contains != null) {
                // 다이제스트 글은 `dept_name` <> ? 처럼 식별자를 감싸고 토큰마다 띄어 쓴다: 공백과 ` 를 빼고 비교한다.
                // 예시 문장(MySQL 8)은 친 글 그대로도 찾는다
                // 다이제스트는 <> 를 != 로 바꿔 적는다
                val compact = r.contains.filterNot { it.isWhitespace() || it == '`' }.replace("<>", "!=")
                where += "(REPLACE(REPLACE(REPLACE(REPLACE(DIGEST_TEXT, '`', ''), ' ', ''), '\\n', ''), '\\t', '') LIKE ?" +
                    (if (hasSample) " OR QUERY_SAMPLE_TEXT LIKE ?" else "") + ")"
                binds += "%" + likeEscape(compact) + "%"
                if (hasSample) binds += "%" + likeEscape(r.contains) + "%"
            }
        }
        val share = if (r.orderBy == "avgElapsed") "NULL" else "$key / NULLIF(SUM($key) OVER (), 0)"
        val ps = "1000000000" // 피코초 → 밀리초
        val sql = """
            SELECT SCHEMA_NAME AS schema_name, DIGEST AS digest, DIGEST_TEXT AS digest_text, COUNT_STAR AS calls,
                   SUM_TIMER_WAIT / $ps AS total_ms, AVG_TIMER_WAIT / $ps AS mean_ms, MAX_TIMER_WAIT / $ps AS max_ms,
                   SUM_LOCK_TIME / $ps AS lock_ms, SUM_ROWS_SENT AS rows_sent, SUM_ROWS_AFFECTED AS rows_affected,
                   SUM_ROWS_EXAMINED AS rows_examined, SUM_CREATED_TMP_DISK_TABLES AS tmp_disk_tables, SUM_SORT_ROWS AS sort_rows,
                   SUM_NO_INDEX_USED + SUM_NO_GOOD_INDEX_USED AS no_index, FIRST_SEEN AS first_seen, LAST_SEEN AS last_seen,
                   ${if (hasCpu) "SUM_CPU_TIME / $ps" else "NULL"} AS cpu_ms,
                   ${if (hasSample) "QUERY_SAMPLE_TEXT" else "NULL"} AS sample,
                   $share AS share_of_total
              FROM $table
             ${if (where.isEmpty()) "" else "WHERE " + where.joinToString(" AND ")}
             ORDER BY $key DESC
             LIMIT ${r.limit}
        """
        val rows = Monitor.rows(c, sql, *binds.toTypedArray())
        result.since = runCatching {
            val uptime = Monitor.rows(c, "SHOW GLOBAL STATUS LIKE 'Uptime'").firstOrNull()?.let { it["value"] ?: it["variable_value"] }
            Monitor.rows(c, "SELECT DATE_FORMAT(NOW() - INTERVAL ? SECOND, '%Y-%m-%d %H:%i:%s') AS t", uptime.toString().toLong())
                .firstOrNull()?.str("t")?.let { "counted since the server started $it" }
        }.getOrNull()
        return rows.map { row ->
            val calls = row.long("calls")
            val digest = row.str("digest")
            val text = row.str("digest_text")
            statement(
                id = "${row.str("schema_name").orEmpty()}:${digest.orEmpty()}",
                sqlId = digest,
                // 다이제스트 표가 차면 새 문장은 다이제스트 없는 한 줄에 모인다 (performance_schema_digests_size)
                sql = if (digest == null) null else text,
                sample = row.str("sample")?.takeIf { it.isNotBlank() },
                normalized = true,
                kind = text?.let { ActualPlan.statementKind(it) },
                schema = row.str("schema_name"),
                executions = calls,
                elapsedMs = row.dbl("total_ms"),
                avgElapsedMs = row.dbl("mean_ms"),
                maxElapsedMs = row.dbl("max_ms"),
                cpuMs = row.dbl("cpu_ms"),
                lockWaitMs = row.dbl("lock_ms"),
                rowsExamined = row.long("rows_examined"),
                rows = (row.long("rows_sent") ?: 0) + (row.long("rows_affected") ?: 0),
                tmpDiskTables = row.long("tmp_disk_tables"),
                sortRows = row.long("sort_rows"),
                noIndexUsed = row.long("no_index"),
                firstSeen = row.str("first_seen"),
                lastActive = row.str("last_seen"),
                share = row.dbl("share_of_total"),
                overflow = digest == null,
            )
        }
    }

    // ---------------------------------------------------------------------
    // 계획

    /**
     * Oracle·Tibero: 공유 풀에 있는 커서의 계획 (계획 해시마다 하나, 많이 쓴 것부터 [MAX_PLANS]개). child를 주면 그 자식만.
     * PostgreSQL·MySQL: [sql]을 EXPLAIN (실행하지 않음). [schema]는 MySQL 문장이 실행된 기본 DB, [database]는 PostgreSQL DB.
     */
    fun plan(type: String, c: Connection, sqlId: String?, child: Long?, sql: String?, schema: String?, database: String?): Map<String, Any?> =
        try {
            when (type) {
                "oracle", "tibero" -> oraclePlan(c, sqlId ?: throw IllegalArgumentException("No SQL_ID."), child)
                "postgres" -> postgresPlan(c, sql, database)
                "mysql", "mariadb" -> mysqlPlan(type, c, sql, schema)
                else -> throw SQLException("Plans are not supported for $type.")
            }
        } catch (e: SQLException) {
            throw hint(type, e)
        }

    private fun oraclePlan(c: Connection, sqlId: String, child: Long?): Map<String, Any?> {
        val id = sqlId.lowercase(Locale.ROOT)
        require(ORACLE_SQL_ID.matches(id)) { "Invalid SQL_ID: $sqlId" }
        val cursors = Monitor.rows(
            c,
            """
            SELECT plan_hash_value, child_number, children, execs, elapsed, gets, last_active FROM (
                SELECT q.plan_hash_value, q.child_number,
                       COUNT(*) OVER (PARTITION BY q.plan_hash_value) AS children,
                       SUM(q.executions) OVER (PARTITION BY q.plan_hash_value) AS execs,
                       SUM(q.elapsed_time) OVER (PARTITION BY q.plan_hash_value) AS elapsed,
                       SUM(q.buffer_gets) OVER (PARTITION BY q.plan_hash_value) AS gets,
                       MAX(q.last_active_time) OVER (PARTITION BY q.plan_hash_value) AS last_active,
                       ROW_NUMBER() OVER (PARTITION BY q.plan_hash_value
                                          ORDER BY q.last_active_time DESC NULLS LAST, q.child_number DESC) AS rn
                  FROM $V_SQL q
                 WHERE q.sql_id = ?${if (child != null) " AND q.child_number = ?" else ""}
            ) WHERE rn = 1
             ORDER BY elapsed DESC NULLS LAST
            """,
            *listOfNotNull<Any>(id, child).toTypedArray(),
        )
        if (cursors.isEmpty()) {
            val what = if (child != null) "Child cursor $child of SQL_ID $id" else "SQL_ID $id"
            val text = "$what is not in the shared pool (V\$SQL), so its plan cannot be read.\n" +
                "(DBaro does not read AWR history: DBA_HIST_* needs the Diagnostics Pack license.)"
            return mapOf("text" to text, "plans" to emptyList<Any>(), "found" to false)
        }
        val plans = ArrayList<Map<String, Any?>>()
        val text = StringBuilder()
        if (cursors.size > 1) {
            text.append("-- SQL_ID $id has ${cursors.size} plans in the shared pool")
            if (cursors.size > MAX_PLANS) text.append(" (the $MAX_PLANS with the most elapsed time are shown)")
            text.append(".\n\n")
        }
        for (cursor in cursors.take(MAX_PLANS)) {
            val childNumber = cursor.long("child_number")
            val executions = cursor.long("execs")
            val elapsed = cursor.micros("elapsed")
            val output = runCatching {
                c.prepareStatement("SELECT plan_table_output FROM TABLE(DBMS_XPLAN.DISPLAY_CURSOR(?, ?, 'TYPICAL +PEEKED_BINDS'))").use { st ->
                    st.setString(1, id)
                    st.setObject(2, childNumber)
                    st.executeQuery().use { rs -> buildList { while (rs.next()) add(rs.getString(1).orEmpty()) }.joinToString("\n") }
                }
            }.getOrElse { "-- DBMS_XPLAN.DISPLAY_CURSOR failed: ${it.message}" }
            val summary = buildString {
                append("-- Plan hash value ${cursor.str("plan_hash_value")}: ")
                val children = cursor.long("children") ?: 1
                append(if (children == 1L) "child $childNumber" else "$children child cursors (showing child $childNumber)")
                append(", ${executions ?: 0} executions")
                average(elapsed, executions)?.let { append(", ${ms(it)} per execution") }
                cursor.long("gets")?.let { gets -> executions?.takeIf { it > 0 }?.let { append(", ${gets / it} buffer gets per execution") } }
                cursor.str("last_active")?.let { append(", last active $it") }
            }
            text.append(summary).append('\n').append(output.trimEnd()).append("\n\n")
            // 계획 비교용 트리 (쿼리 탭의 예상 계획과 같은 모양). 읽지 못하면 글만
            val tree = cursorPlan(c, id, childNumber, cursor.str("plan_hash_value"))?.let { Explain.oraclePlan(it, null) }
            plans += mapOf(
                "planHash" to cursor.str("plan_hash_value"), "child" to childNumber, "children" to cursor.long("children"),
                "executions" to executions, "elapsedMs" to elapsed, "avgElapsedMs" to average(elapsed, executions),
                "lastActive" to cursor.str("last_active"), "text" to output,
                "columns" to tree?.get("columns"), "nodes" to tree?.get("nodes"),
            )
        }
        return mapOf("text" to text.toString().trimEnd(), "plans" to plans, "found" to true)
    }

    /**
     * 자식 커서의 계획 단계 (V$SQL_PLAN, 컬럼 이름은 대문자). 같은 자식 번호가 둘 남은 드문 경우(무효가 된 커서)에도
     * 한 커서만 쓰도록 계획 해시로 거르고 ID가 겹치면 처음 것만. Tibero처럼 컬럼이 조금 달라도 되게 실패하면 *로 한 번 더
     */
    private fun cursorPlan(c: Connection, sqlId: String, child: Long?, planHash: String?): List<Map<String, Any?>>? {
        if (child == null) return null
        val columns = "ID, PARENT_ID, OPERATION, OPTIONS, OBJECT_OWNER, OBJECT_NAME, OBJECT_TYPE, CARDINALITY, BYTES, COST, TIME, " +
            "PARTITION_START, PARTITION_STOP, ACCESS_PREDICATES, FILTER_PREDICATES"
        val hash = planHash?.toLongOrNull()
        fun read(select: String): List<Map<String, Any?>> =
            c.prepareStatement(
                "SELECT $select FROM V\$SQL_PLAN WHERE SQL_ID = ? AND CHILD_NUMBER = ?${if (hash != null) " AND PLAN_HASH_VALUE = ?" else ""} ORDER BY ID",
            ).use { st ->
                st.queryTimeout = 30
                st.setString(1, sqlId)
                st.setLong(2, child)
                if (hash != null) st.setLong(3, hash)
                st.executeQuery().use { Explain.readRows(it) }
            }
        val rows = runCatching { read(columns) }.recoverCatching { read("*") }.getOrNull() ?: return null
        return rows.distinctBy { it["ID"]?.toString() }.takeIf { it.isNotEmpty() }
    }

    private fun postgresPlan(c: Connection, sql: String?, database: String?): Map<String, Any?> {
        val text = explainable(sql)
        val current = Monitor.scalar(c, "SELECT current_database()")
        if (database != null && database != current) {
            throw IllegalArgumentException("This statement ran in database $database. Open it in a query tab on that database to see its plan.")
        }
        val parameters = PG_PARAMETER.findAll(withoutLiterals(text)).maxOfOrNull { it.value.drop(1).toInt() } ?: 0
        val version = Monitor.scalar(c, "SHOW server_version_num")?.toIntOrNull() ?: 0
        if (parameters > 0 && version < 120000) {
            throw IllegalArgumentException(
                "The statement has parameters (\$1, \$2 ...) in place of values. PostgreSQL 12 or later can show its generic plan; " +
                    "here, open it in a query tab, put in values and press Ctrl+E.",
            )
        }
        // 값 자리($1)가 있으면 그 자리를 둔 채 일반 계획(generic plan)을 본다. EXPLAIN (GENERIC_PLAN)(16+)은 JDBC가 확장 프로토콜로
        // 보내 $1을 이 문장의 파라미터로 여겨(값을 달라고 한다) 쓸 수 없다: PREPARE로 준비하고 일반 계획을 쓰게 해서 EXPLAIN EXECUTE.
        // 준비한 문장은 트랜잭션을 되돌려도 남으므로 끝나면 지운다. 이름은 늘 같게 (pg_stat_statements에 이름마다 한 줄씩 쌓이지 않게)
        val prepared = "dbaro_plan"
        if (parameters > 0 && Monitor.rows(c, "SELECT 1 FROM pg_prepared_statements WHERE name = ?", prepared).isNotEmpty()) {
            c.createStatement().use { it.execute("DEALLOCATE $prepared") } // 전에 지우지 못하고 남은 것
        }
        val lines = try {
            ActualPlan.rolledBack(c) {
                c.createStatement().use { st ->
                    st.queryTimeout = 30
                    st.execute("SET TRANSACTION READ ONLY")
                    val explain = if (parameters > 0) {
                        st.execute("SET LOCAL plan_cache_mode = force_generic_plan")
                        st.execute("PREPARE $prepared AS $text")
                        "EXPLAIN EXECUTE $prepared(${List(parameters) { "NULL" }.joinToString(", ")})"
                    } else {
                        "EXPLAIN $text"
                    }
                    st.executeQuery(explain).use { rs -> buildList { while (rs.next()) add(rs.getString(1).orEmpty()) } }
                }
            }
        } finally {
            if (parameters > 0) runCatching { c.createStatement().use { it.execute("DEALLOCATE $prepared") } }
        }
        val head = if (parameters > 0) "-- Generic plan: \$1, \$2 ... stand for values (PREPARE, plan_cache_mode = force_generic_plan)\n" else ""
        return mapOf("text" to head + lines.joinToString("\n"), "plans" to emptyList<Any>(), "found" to true)
    }

    private fun mysqlPlan(type: String, c: Connection, sql: String?, schema: String?): Map<String, Any?> {
        if (sql.isNullOrBlank()) {
            throw IllegalArgumentException(
                if (type == "mariadb") "MariaDB keeps only the normalized text (? for values), which cannot be explained. " +
                    "Open it in a query tab, put in values and press Ctrl+E."
                else "There is no sample statement with values for this digest. Open it in a query tab, put in values and press Ctrl+E.",
            )
        }
        val text = explainable(sql, mysql = true)
        val previous = c.catalog
        val switch = schema != null && schema != previous
        try {
            if (switch) c.catalog = schema
            val out = try {
                ActualPlan.rolledBack(c) {
                    c.createStatement().use { st ->
                        st.queryTimeout = 30
                        // MySQL은 읽기 전용 트랜잭션에서 EXPLAIN DELETE 같은 DML 계획도 막는다: 조회만 읽기 전용으로 (어느 쪽이든 되돌린다)
                        if (ActualPlan.statementKind(text) in setOf("SELECT", "WITH", "VALUES", "TABLE")) st.execute("SET TRANSACTION READ ONLY")
                        val tree = if (type == "mysql") {
                            runCatching {
                                st.executeQuery("EXPLAIN FORMAT=TREE $text").use { rs ->
                                    buildList { while (rs.next()) add(rs.getString(1).orEmpty()) }.joinToString("\n")
                                }
                            }.getOrNull()
                        } else null
                        tree ?: st.executeQuery("EXPLAIN $text").use { rs ->
                            val (columns, rows) = Explain.readTable(rs)
                            table(columns, rows)
                        }
                    }
                }
            } catch (e: SQLException) {
                if (text.length >= 1000) {
                    throw SQLException("${e.message}\nThe sample statement may be cut off (performance_schema_max_sql_text_length).", e.sqlState, e.errorCode, e)
                }
                throw e
            }
            val head = "-- Plan of the sample statement (one execution's values)" + (schema?.let { " in $it" } ?: "") + "\n"
            return mapOf("text" to head + out, "plans" to emptyList<Any>(), "found" to true)
        } finally {
            if (switch) runCatching { c.catalog = previous }
        }
    }

    /** EXPLAIN 할 수 있는 문장 하나 (끝의 ; 는 뗀다). 아니면 IllegalArgumentException */
    private fun explainable(sql: String?, mysql: Boolean = false): String {
        val text = sql?.trim()?.trimEnd(';')?.trim()
        if (text.isNullOrEmpty() || text == "<insufficient privilege>") throw IllegalArgumentException("There is no statement text to explain.")
        val kind = ActualPlan.statementKind(text)
        if (kind !in EXPLAINABLE && !(mysql && kind == "REPLACE")) {
            throw IllegalArgumentException("Only SELECT, INSERT, UPDATE, DELETE and MERGE statements have a plan ($kind).")
        }
        if (';' in withoutLiterals(text, mysql)) throw IllegalArgumentException("The text has more than one statement, so it is not explained.")
        return text
    }

    /**
     * 문자열·인용 식별자·주석·달러 인용을 지운 글 (; 와 $1 을 찾을 때). 닫히지 않은 것은 끝까지.
     * 서버보다 덜 지우는 쪽으로만 틀려야 한다 (그러면 ; 가 보여 거절할 뿐이다).
     * [mysql]: MySQL·MariaDB 규칙. 문자열 안의 \ 가 이스케이프이고, # 주석과 `식별자`가 있다.
     * PostgreSQL 표준 문자열에서 \ 는 그냥 글자라, MySQL처럼 읽으면 'a\' 뒤의 ; 를 문자열 안으로 잘못 보게 된다.
     * PostgreSQL 달러 인용($tag$)은 식별자 글자 바로 뒤에서는 시작하지 않는다 (a$b$는 식별자).
     */
    internal fun withoutLiterals(sql: String, mysql: Boolean = false): String {
        val out = StringBuilder()
        var i = 0
        while (i < sql.length) {
            val ch = sql[i]
            val end = when {
                ch == '\'' || ch == '"' || (mysql && ch == '`') -> {
                    var j = i + 1
                    while (j < sql.length) {
                        if (mysql && ch != '`' && sql[j] == '\\') {
                            j += 2
                            continue
                        }
                        if (sql[j] == ch) {
                            if (j + 1 < sql.length && sql[j + 1] == ch) j += 2 else break
                        } else {
                            j++
                        }
                    }
                    j + 1
                }
                sql.startsWith("--", i) || (mysql && ch == '#') -> sql.indexOf('\n', i).let { if (it < 0) sql.length else it }
                sql.startsWith("/*", i) -> sql.indexOf("*/", i + 2).let { if (it < 0) sql.length else it + 2 }
                !mysql && ch == '$' && (i == 0 || !identifierChar(sql[i - 1])) -> {
                    val tag = DOLLAR_TAG.find(sql, i)?.takeIf { it.range.first == i }?.value
                    if (tag != null) sql.indexOf(tag, i + tag.length).let { if (it < 0) sql.length else it + tag.length } else -1
                }
                else -> -1
            }
            if (end < 0) {
                out.append(ch)
                i++
            } else {
                out.append(' ')
                i = minOf(end, sql.length)
            }
        }
        return out.toString()
    }

    private fun identifierChar(c: Char) = c.isLetterOrDigit() || c == '_' || c == '$'

    // ---------------------------------------------------------------------
    // 바인드 값 (Oracle·Tibero)

    /**
     * SQL_ID의 전체 글과 바인드 값. child를 주면 그 자식 커서, 아니면 가장 최근에 바인드를 잡은 자식.
     * V$SQL_BIND_CAPTURE(기본 15분마다 잡음, WHERE 절의 바인드만)에 없는 자리는 계획을 만들 때 엿본 값(peeked)으로 채운다.
     */
    fun binds(type: String, c: Connection, sqlId: String, child: Long?): Map<String, Any?> {
        if (type != "oracle" && type != "tibero") throw SQLException("Bind values are read only for Oracle and Tibero.")
        val id = sqlId.trim().lowercase(Locale.ROOT)
        require(ORACLE_SQL_ID.matches(id)) { "Invalid SQL_ID: $sqlId" }
        try {
            val captured = runCatching { captures(c, id, true) }.getOrElse { captures(c, id, false) }
            // 자식 커서를 골랐으면 그것 그대로 (파싱한 스키마가 다를 수 있다), 아니면 가장 최근에 바인드를 잡은 자식
            val chosenChild = child
                ?: captured.filter { it.str("was_captured") == "YES" }.maxByOrNull { it.str("last_captured").orEmpty() }?.long("child_number")
            val cursor = Monitor.rows(
                c,
                """
                SELECT * FROM (
                    SELECT q.child_number, q.sql_fulltext, q.parsing_schema_name, q.plan_hash_value, q.last_active_time
                      FROM $V_SQL q
                     WHERE q.sql_id = ?${if (chosenChild != null) " AND q.child_number = ?" else ""}
                     ORDER BY q.last_active_time DESC NULLS LAST
                ) WHERE ROWNUM = 1
                """,
                *listOfNotNull<Any>(id, chosenChild).toTypedArray(),
            ).firstOrNull()
                ?: return mapOf(
                    "found" to false, "sqlId" to id, "binds" to emptyList<Any>(),
                    "notes" to listOf("SQL_ID $id is not in the shared pool (V\$SQL)."),
                )
            val childNumber = cursor.long("child_number")
            val fromCapture = captured.filter { it.long("child_number") == childNumber }
            val peeked = runCatching { peeked(c, id, childNumber) }.getOrDefault(emptyMap())

            val binds = ArrayList<Map<String, Any?>>()
            val seen = HashSet<String>()
            val positions = (fromCapture.mapNotNull { it.long("position") } + peeked.keys).distinct().sorted()
            for (position in positions) {
                val cap = fromCapture.firstOrNull { it.long("position") == position }
                val peek = peeked[position]
                val name = (cap?.str("name") ?: peek?.get("name") as String? ?: ":$position").uppercase(Locale.ROOT)
                if (cap?.long("dup_position") != null || !seen.add(name)) continue // 같은 이름을 두 번 쓴 자리
                val useCapture = cap != null && cap.str("was_captured") == "YES"
                binds += mapOf(
                    "name" to name,
                    "position" to position,
                    "dataType" to (cap?.str("datatype_string") ?: peek?.get("dataType")),
                    "value" to if (useCapture) cap!!.str("bind_value") else peek?.get("value"),
                    "known" to (useCapture || peek?.get("known") == true),
                    "source" to if (useCapture) "captured" else if (peek?.get("known") == true) "peeked" else null,
                    "capturedAt" to if (useCapture) cap!!.str("last_captured") else null,
                )
            }
            val notes = ArrayList<String>()
            if (binds.any { it["known"] != true }) {
                notes += "Some bind values were not captured (V\$SQL_BIND_CAPTURE keeps WHERE clause binds about every 15 minutes)."
            }
            return mapOf(
                "found" to true, "sqlId" to id, "child" to childNumber, "sql" to cursor.str("sql_fulltext"),
                "schema" to cursor.str("parsing_schema_name"), "planHash" to cursor.str("plan_hash_value"),
                "lastActive" to cursor.str("last_active_time"), "binds" to binds, "notes" to notes,
            )
        } catch (e: SQLException) {
            throw hint(type, e)
        }
    }

    private fun captures(c: Connection, id: String, typed: Boolean): List<Map<String, Any?>> {
        // VALUE_STRING은 날짜·시각이 비어 있거나 세션 형식이라, 날짜·시각은 ANYDATA에서 꺼내 정한 형식으로
        val value = if (typed) {
            """
            CASE b.datatype
                WHEN 12 THEN TO_CHAR(ANYDATA.ACCESSDATE(b.value_anydata), 'YYYY-MM-DD HH24:MI:SS')
                WHEN 180 THEN TO_CHAR(ANYDATA.ACCESSTIMESTAMP(b.value_anydata), 'YYYY-MM-DD HH24:MI:SS.FF')
                ELSE b.value_string END
            """
        } else "b.value_string"
        return Monitor.rows(
            c,
            """
            SELECT b.child_number, b.name, b.position, b.dup_position, b.datatype, b.datatype_string, b.was_captured,
                   TO_CHAR(b.last_captured, 'YYYY-MM-DD HH24:MI:SS') AS last_captured, $value AS bind_value
              FROM v${'$'}sql_bind_capture b
             WHERE b.sql_id = ?
             ORDER BY b.child_number, b.position
            """,
            id,
        )
    }

    /** 계획을 만들 때 엿본 바인드 값 (V$SQL_PLAN.OTHER_XML의 peeked_binds). 자리 → {name, dataType, value, known} */
    private fun peeked(c: Connection, id: String, child: Long?): Map<Long, Map<String, Any?>> {
        if (child == null) return emptyMap()
        val rows = Monitor.rows(
            c,
            """
            SELECT x.nam, x.pos, x.dty, x.frm, x.val,
                   CASE WHEN x.dty IN (1, 96) AND x.frm = 2 THEN TO_CHAR(UTL_RAW.CAST_TO_NVARCHAR2(HEXTORAW(x.val)))
                        WHEN x.dty IN (1, 96) THEN UTL_RAW.CAST_TO_VARCHAR2(HEXTORAW(x.val))
                        WHEN x.dty = 2 THEN TO_CHAR(UTL_RAW.CAST_TO_NUMBER(HEXTORAW(x.val)), 'TM9', 'NLS_NUMERIC_CHARACTERS=''.,''')
                   END AS decoded
              FROM v${'$'}sql_plan p,
                   XMLTABLE('/*/peeked_binds/bind' PASSING XMLTYPE(p.other_xml)
                            COLUMNS nam VARCHAR2(128) PATH '@nam', pos NUMBER PATH '@pos', dty NUMBER PATH '@dty',
                                    frm NUMBER PATH '@frm', val VARCHAR2(4000) PATH '.') x
             WHERE p.sql_id = ? AND p.child_number = ? AND p.other_xml IS NOT NULL
            """,
            id, child,
        )
        val result = LinkedHashMap<Long, Map<String, Any?>>()
        for (row in rows) {
            val position = row.long("pos") ?: continue
            val dty = row.long("dty")
            val hex = row.str("val")
            val value = when (dty) {
                12L -> hex?.let { oracleDate(it) }
                180L -> hex?.let { oracleDate(it) }
                else -> row.str("decoded")
            }
            result[position] = mapOf(
                "name" to row.str("nam"),
                "dataType" to when (dty) {
                    1L -> "VARCHAR2"; 96L -> "CHAR"; 2L -> "NUMBER"; 12L -> "DATE"; 180L -> "TIMESTAMP"; else -> "TYPE $dty"
                },
                "value" to value,
                // 값이 없는 bind 요소는 NULL을 엿본 것
                "known" to (hex == null || value != null),
            )
        }
        return result
    }

    /** Oracle DATE(7바이트)·TIMESTAMP(11바이트) 내부 형식 → 'YYYY-MM-DD HH24:MI:SS[.FF]' */
    internal fun oracleDate(hex: String): String? {
        if (hex.length != 14 && hex.length != 22) return null
        val b = hex.chunked(2).map { it.toInt(16) }
        val year = (b[0] - 100) * 100 + (b[1] - 100)
        val base = String.format(Locale.ROOT, "%04d-%02d-%02d %02d:%02d:%02d", year, b[2], b[3], b[4] - 1, b[5] - 1, b[6] - 1)
        if (b.size == 7) return base
        val nanos = (b[7].toLong() shl 24) or (b[8].toLong() shl 16) or (b[9].toLong() shl 8) or b[10].toLong()
        return base + "." + String.format(Locale.ROOT, "%09d", nanos).trimEnd('0').ifEmpty { "0" }
    }

    // ---------------------------------------------------------------------
    // 도우미

    private fun statement(
        id: String, sqlId: String?, sql: String?, normalized: Boolean, kind: String?, executions: Long?,
        elapsedMs: Double?, avgElapsedMs: Double?, logicalReads: Long? = null, rows: Long?, share: Double?,
        child: Long? = null, sample: String? = null, schema: String? = null, user: String? = null, database: String? = null,
        module: String? = null, maxElapsedMs: Double? = null, cpuMs: Double? = null, ioWaitMs: Double? = null,
        lockWaitMs: Double? = null, concurrencyWaitMs: Double? = null, clusterWaitMs: Double? = null,
        physicalReads: Long? = null, rowsExamined: Long? = null, planHash: String? = null, plans: Long? = null,
        versions: Long? = null, parseCalls: Long? = null, sorts: Long? = null, sortRows: Long? = null,
        tempWrites: Long? = null, tmpDiskTables: Long? = null, noIndexUsed: Long? = null, planMs: Double? = null,
        firstSeen: String? = null, lastActive: String? = null, overflow: Boolean = false,
    ): Map<String, Any?> = mapOf(
        "id" to id, "sqlId" to sqlId, "child" to child, "sql" to sql, "sample" to sample, "normalized" to normalized,
        "kind" to kind, "schema" to schema, "user" to user, "database" to database, "module" to module,
        "executions" to executions, "elapsedMs" to elapsedMs, "avgElapsedMs" to avgElapsedMs, "maxElapsedMs" to maxElapsedMs,
        "cpuMs" to cpuMs, "ioWaitMs" to ioWaitMs, "lockWaitMs" to lockWaitMs, "concurrencyWaitMs" to concurrencyWaitMs,
        "clusterWaitMs" to clusterWaitMs, "logicalReads" to logicalReads, "physicalReads" to physicalReads,
        "rowsExamined" to rowsExamined, "rows" to rows, "planHash" to planHash, "plans" to plans, "versions" to versions,
        "parseCalls" to parseCalls, "sorts" to sorts, "sortRows" to sortRows, "tempWrites" to tempWrites,
        "tmpDiskTables" to tmpDiskTables, "noIndexUsed" to noIndexUsed, "planMs" to planMs, "firstSeen" to firstSeen,
        "lastActive" to lastActive, "share" to share, "overflow" to overflow,
    )

    /** 권한이 없어서 난 오류에 무엇이 필요한지 덧붙인다 */
    private fun hint(type: String, e: SQLException): SQLException {
        val message = e.message ?: return e
        if ((type == "mysql" || type == "mariadb") && message.contains("performance_schema", ignoreCase = true) &&
            (message.contains("denied", ignoreCase = true))
        ) {
            return SQLException("$message\nNeeds SELECT on performance_schema (GRANT SELECT ON performance_schema.* TO ...).", e.sqlState, e.errorCode, e)
        }
        return Monitor.explain(type, e)
    }

    private fun likeEscape(text: String) = text.replace("\\", "\\\\").replace("%", "\\%").replace("_", "\\_")

    private fun quoteIdent(name: String) = "\"" + name.replace("\"", "\"\"") + "\""

    private fun average(total: Double?, count: Long?): Double? = if (total != null && count != null && count > 0) total / count else null

    private fun ms(value: Double): String = when {
        value >= 1000 -> String.format(Locale.ROOT, "%.2f s", value / 1000)
        value >= 1 -> String.format(Locale.ROOT, "%.1f ms", value)
        else -> String.format(Locale.ROOT, "%.3f ms", value)
    }

    /** EXPLAIN 표를 글로 (MySQL 5.7·MariaDB) */
    private fun table(columns: List<String>, rows: List<List<String?>>): String {
        val widths = columns.indices.map { i -> maxOf(columns[i].length, rows.maxOfOrNull { (it.getOrNull(i) ?: "NULL").length } ?: 0) }
        fun line(cells: List<String>) = cells.indices.joinToString(" | ") { cells[it].padEnd(widths[it]) }.trimEnd()
        return buildString {
            append(line(columns)).append('\n')
            append(widths.joinToString("-+-") { "-".repeat(it) }).append('\n')
            rows.forEach { row -> append(line(columns.indices.map { row.getOrNull(it) ?: "NULL" })).append('\n') }
        }.trimEnd()
    }

    private fun Map<String, Any?>.str(key: String): String? = this[key]?.toString()

    private fun Map<String, Any?>.long(key: String): Long? = when (val v = this[key]) {
        null -> null
        is Number -> v.toLong()
        else -> v.toString().toBigDecimalOrNull()?.toLong()
    }

    private fun Map<String, Any?>.dbl(key: String): Double? = when (val v = this[key]) {
        null -> null
        is Number -> v.toDouble()
        else -> v.toString().toDoubleOrNull()
    }

    /** 마이크로초 → 밀리초 (Oracle 시간 컬럼) */
    private fun Map<String, Any?>.micros(key: String): Double? = dbl(key)?.let { it / 1000.0 }
}
