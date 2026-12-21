package dbaro.engine.exec

import dbaro.engine.exec.SqlText.Family
import java.math.BigDecimal
import java.math.RoundingMode
import java.sql.Connection
import java.sql.SQLException

/**
 * DB 점검: 한 스키마(작업·테이블스페이스·설정은 DB 전체)에서 손봐야 할 것을 찾아, 고치는 문장과 함께 돌려준다.
 * 점검마다 따로 돌려(`checks`) 한 점검이 실패하거나 오래 걸려도 나머지는 볼 수 있다.
 *
 * 점검마다 `id`, `applicable`(이 DB에 해당하나), `severity`(찾은 것 중 가장 심한 것), `items`, `notes`, `error`, `elapsedMs`.
 * 찾은 것마다 `severity`(error·warning·info), `schema`, `object`, `name`, `type`, `columns`, `value`, `limit`, `percent`,
 * `reason`(점검마다 정한 말), `info`, `related`, `fix`(고치는 문장, 없으면 null). 글은 앱이 `reason`으로 만든다.
 *
 * - invalid_objects: INVALID PL/SQL·뷰 (Oracle·Tibero). 컴파일 오류가 있으면 error
 * - unusable_indexes: 쓸 수 없는 인덱스·인덱스 파티션 (Oracle UNUSABLE, PostgreSQL indisvalid = false)
 * - failed_jobs: 마지막 실행이 실패했거나 멈춘(BROKEN) 작업, 이벤트 스케줄러가 꺼져 돌지 않는 이벤트
 * - tablespace_full: 최대 크기(자동 확장 포함)의 85% 넘게 찬 테이블스페이스 (Oracle·Tibero, 임시·UNDO 빼고)
 * - sequence_limit: 최댓값의 80% 넘게 쓴 시퀀스·AUTO_INCREMENT (PostgreSQL은 그 시퀀스를 쓰는 컬럼 형식의 한도도)
 * - fk_without_index: 인덱스 없는 외래 키 (Oracle·PostgreSQL. InnoDB는 외래 키마다 인덱스를 스스로 만든다)
 * - no_primary_key: 기본 키 없는 테이블 (유니크 인덱스가 있으면 info)
 * - stale_statistics: 모은 적 없거나 오래된 통계 ([Statistics])
 * - disabled: 꺼 둔·검증하지 않은 제약 조건, 꺼 둔 트리거
 * - risky_settings: 데이터를 잃거나 통계·작업이 멈출 수 있는 설정, 기본값 그대로인 메모리 설정
 * - duplicate_index: 다른 인덱스의 앞 컬럼과 같아 필요 없는 인덱스
 * - unused_index: 쓰이지 않은 인덱스 (PostgreSQL idx_scan, Oracle DBA_INDEX_USAGE 30일, MySQL performance_schema).
 *   유니크·제약 인덱스와 외래 키에 쓰이는 인덱스는 뺀다
 * - dead_rows: 죽은 행이 많은 테이블 (PostgreSQL)
 * - backups: 백업·아카이브 (Oracle NOARCHIVELOG·RMAN 백업 기록, PostgreSQL WAL 아카이브, MySQL·MariaDB 바이너리 로그)
 * - archive_space: 아카이브·로그 공간 (Oracle 복구 영역·아카이브 대상 오류, PostgreSQL 복제 슬롯이 붙잡은 WAL,
 *   MySQL·MariaDB 바이너리 로그 보관 기간)
 * - replication: 복제 (Oracle Data Guard 대상 오류·간격·지연, PostgreSQL 복제 상태·지연, MySQL·MariaDB 복제 스레드·지연).
 *   복제 항목의 value는 지연 초, limit은 뒤처진 바이트
 * - xid_wraparound: 트랜잭션 ID(XID)·MultiXact가 한 바퀴 돌기까지 남은 정도 (PostgreSQL, DB와 스키마의 테이블)
 *
 * 설정을 바꿔 고치는 것은 `parameter`에 파라미터 이름을 담는다 (앱이 파라미터 탭에서 고른다).
 */
internal object HealthCheck {
    val CHECKS = listOf(
        "invalid_objects", "unusable_indexes", "failed_jobs", "backups", "archive_space", "replication",
        "tablespace_full", "sequence_limit", "xid_wraparound", "fk_without_index", "no_primary_key", "stale_statistics",
        "disabled", "risky_settings", "duplicate_index", "unused_index", "dead_rows",
    )

    const val ERROR = "error"
    const val WARNING = "warning"
    const val INFO = "info"
    private const val MAX_ITEMS = 1000

    private fun rank(severity: String?) = when (severity) {
        ERROR -> 3
        WARNING -> 2
        INFO -> 1
        else -> 0
    }

    private class NotApplicable(message: String) : RuntimeException(message)

    private class Ctx(val type: String, val c: Connection, val schema: String) {
        val family: Family = SqlText.family(type) ?: throw SQLException("Health checks are not supported for $type.")
        val oracle get() = family == Family.ORACLE
        val postgres get() = family == Family.POSTGRES
        val mysql get() = family == Family.MYSQL
        val notes = ArrayList<String>()

        /** DBA_ 뷰를 읽을 수 있으면 DBA, 아니면 ALL */
        val dictionary: String by lazy {
            if (runCatching { Monitor.scalar(c, "SELECT 1 FROM DBA_INDEXES WHERE ROWNUM = 1") }.isSuccess) "DBA" else "ALL"
        }

        fun q(name: String) = DataCompare.Statements.quote(family, name)
        fun qualified(name: String) = q(schema) + "." + q(name)
        fun rows(sql: String, vararg binds: Any?) = Monitor.rows(c, sql, *binds)

        fun item(
            severity: String, obj: String?, name: String? = null, type: String? = null, columns: String? = null,
            value: Any? = null, limit: Any? = null, percent: Double? = null, reason: String? = null, info: String? = null,
            related: String? = null, fix: String? = null, schema: String? = this.schema, parameter: String? = null,
        ): Map<String, Any?> = linkedMapOf(
            "severity" to severity, "schema" to schema, "object" to obj, "name" to name, "type" to type, "columns" to columns,
            "value" to value, "limit" to limit, "percent" to percent?.let { Math.round(it * 10) / 10.0 }, "reason" to reason,
            "info" to info, "related" to related, "fix" to fix, "parameter" to parameter,
        )
    }

    fun run(type: String, c: Connection, schema: String, checks: List<String>?): Map<String, Any?> {
        val ids = checks?.filter { it in CHECKS }?.takeIf { it.isNotEmpty() } ?: CHECKS
        if (type == "mysql") runCatching { c.createStatement().use { it.execute("SET SESSION information_schema_stats_expiry = 0") } }
        return mapOf("checks" to ids.map { runOne(it, type, c, schema) })
    }

    private fun runOne(id: String, type: String, c: Connection, schema: String): Map<String, Any?> {
        val started = System.nanoTime()
        val x = Ctx(type, c, schema)
        var applicable = true
        var error: String? = null
        val items = try {
            when (id) {
                "invalid_objects" -> invalidObjects(x)
                "unusable_indexes" -> unusableIndexes(x)
                "failed_jobs" -> failedJobs(x)
                "backups" -> backups(x)
                "archive_space" -> archiveSpace(x)
                "replication" -> replication(x)
                "xid_wraparound" -> xidWraparound(x)
                "tablespace_full" -> tablespaceFull(x)
                "sequence_limit" -> sequenceLimit(x)
                "fk_without_index" -> fkWithoutIndex(x)
                "no_primary_key" -> noPrimaryKey(x)
                "stale_statistics" -> staleStatistics(x)
                "disabled" -> disabled(x)
                "risky_settings" -> riskySettings(x)
                "duplicate_index" -> duplicateIndexes(x)
                "unused_index" -> unusedIndexes(x)
                "dead_rows" -> deadRows(x)
                else -> emptyList()
            }
        } catch (e: NotApplicable) {
            applicable = false
            x.notes.add(e.message.orEmpty())
            emptyList()
        } catch (e: Exception) {
            error = (e.message ?: e.javaClass.simpleName).lineSequence().first()
            emptyList()
        }
        val sorted = items.sortedWith(
            compareByDescending<Map<String, Any?>> { rank(it["severity"] as String?) }
                .thenBy { it["schema"]?.toString().orEmpty() }
                .thenBy { it["object"]?.toString().orEmpty() }
                .thenBy { it["name"]?.toString().orEmpty() },
        )
        return linkedMapOf(
            "id" to id,
            "applicable" to applicable,
            "severity" to sorted.maxByOrNull { rank(it["severity"] as String?) }?.get("severity"),
            "items" to sorted.take(MAX_ITEMS),
            "truncated" to (sorted.size > MAX_ITEMS),
            "notes" to x.notes,
            "error" to error,
            "elapsedMs" to (System.nanoTime() - started) / 1_000_000,
        )
    }

    // ---------------------------------------------------------------------
    // 도우미

    private fun Map<String, Any?>.str(key: String): String? = this[key]?.toString()
    private fun Map<String, Any?>.long(key: String): Long? = when (val v = this[key]) {
        null -> null
        is Number -> v.toLong()
        else -> v.toString().toBigDecimalOrNull()?.toLong()
    }
    private fun Map<String, Any?>.decimal(key: String): BigDecimal? = when (val v = this[key]) {
        null -> null
        is BigDecimal -> v
        is Number -> BigDecimal(v.toString())
        else -> v.toString().toBigDecimalOrNull()
    }

    /** Long에 들면 Long, 아니면 Double (Oracle 시퀀스 최댓값은 10^28) */
    private fun number(v: BigDecimal?): Any? = v?.let { runCatching { it.longValueExact() }.getOrElse { _ -> it.toDouble() } }

    private fun severityOf(percent: Double, warning: Double, error: Double): String? = when {
        percent >= error -> ERROR
        percent >= warning -> WARNING
        else -> null
    }

    private fun oracleLiteral(x: Ctx, name: String) = "'" + x.q(name).replace("'", "''") + "'"

    private fun dropIndex(x: Ctx, table: String, index: String): String =
        if (x.mysql) "ALTER TABLE ${x.qualified(table)} DROP INDEX ${x.q(index)};" else "DROP INDEX ${x.qualified(index)};"

    /** PostgreSQL "1 2" (int2vector)·"{1,2}" (배열) → 번호 목록 */
    private fun numbers(text: String?): List<Int> =
        text.orEmpty().trim('{', '}').split(' ', ',').mapNotNull { it.trim().toIntOrNull() }

    private class Index(
        val table: String, val name: String, val columns: List<String>, val keys: List<String>, val unique: Boolean,
        val kind: String, val constraint: String?,
    )

    private class ForeignKey(val table: String, val name: String, val columns: List<String>, val keys: List<String>, val references: String?)

    /** 인덱스 (식·부분 인덱스는 뺀다). keys는 견줄 값: Oracle·MySQL 컬럼 이름, PostgreSQL 컬럼 번호와 정렬 */
    private fun indexes(x: Ctx): List<Index> = when {
        x.oracle -> {
            val p = x.dictionary
            val constraints = x.rows(
                "SELECT index_name, constraint_name FROM ${p}_CONSTRAINTS WHERE owner = ? AND constraint_type IN ('P', 'U') AND index_name IS NOT NULL",
                x.schema,
            ).associate { it.str("index_name") to it.str("constraint_name") }
            x.rows(
                """
                SELECT i.table_name, i.index_name, i.uniqueness, i.index_type, c.column_name
                  FROM ${p}_INDEXES i
                  JOIN ${p}_IND_COLUMNS c ON c.index_owner = i.owner AND c.index_name = i.index_name
                 WHERE i.table_owner = ? AND i.owner = ? AND i.index_type IN ('NORMAL', 'NORMAL/REV', 'BITMAP')
                   AND i.table_name NOT LIKE 'BIN${'$'}%'
                 ORDER BY i.table_name, i.index_name, c.column_position
                """,
                x.schema, x.schema,
            ).groupBy { it.str("table_name").orEmpty() to it.str("index_name").orEmpty() }.map { (key, rows) ->
                val columns = rows.mapNotNull { it.str("column_name") }
                Index(key.first, key.second, columns, columns, rows.first().str("uniqueness") == "UNIQUE",
                      rows.first().str("index_type").orEmpty(), constraints[key.second])
            }
        }
        x.postgres -> {
            fun sql(keyCount: String) = """
                SELECT t.relname AS table_name, i.relname AS index_name, x.indisunique, am.amname, x.indkey::text AS keys,
                       x.indoption::text AS options, $keyCount AS nkeys,
                       (SELECT k.conname FROM pg_constraint k WHERE k.conindid = x.indexrelid AND k.contype IN ('p', 'u', 'x') LIMIT 1) AS constraint_name,
                       (SELECT string_agg(a.attname, E'\n' ORDER BY k.o) FROM unnest(x.indkey) WITH ORDINALITY AS k(n, o)
                          JOIN pg_attribute a ON a.attrelid = x.indrelid AND a.attnum = k.n) AS cols
                  FROM pg_index x
                  JOIN pg_class i ON i.oid = x.indexrelid
                  JOIN pg_class t ON t.oid = x.indrelid
                  JOIN pg_namespace n ON n.oid = t.relnamespace
                  JOIN pg_am am ON am.oid = i.relam
                 WHERE n.nspname = ? AND x.indpred IS NULL AND x.indexprs IS NULL AND NOT t.relispartition
            """
            // INCLUDE 컬럼(11 이상의 indnkeyatts 뒤)은 견주지 않는다
            val rows = runCatching { x.rows(sql("x.indnkeyatts"), x.schema) }.getOrElse { x.rows(sql("x.indnatts"), x.schema) }
            rows.map { r ->
                val count = r.long("nkeys")?.toInt() ?: Int.MAX_VALUE
                val numbers = numbers(r.str("keys")).take(count)
                val options = numbers(r.str("options"))
                Index(
                    r.str("table_name").orEmpty(), r.str("index_name").orEmpty(),
                    r.str("cols").orEmpty().split('\n').filter { it.isNotEmpty() }.take(count),
                    numbers.mapIndexed { i, n -> "$n:${options.getOrElse(i) { 0 }}" },
                    r["indisunique"] == true, r.str("amname").orEmpty(), r.str("constraint_name"),
                )
            }
        }
        else -> x.rows(
            """
            SELECT TABLE_NAME AS table_name, INDEX_NAME AS index_name, NON_UNIQUE AS non_unique, INDEX_TYPE AS index_type,
                   COLUMN_NAME AS column_name, SUB_PART AS sub_part
              FROM information_schema.STATISTICS
             WHERE TABLE_SCHEMA = ?
             ORDER BY TABLE_NAME, INDEX_NAME, SEQ_IN_INDEX
            """,
            x.schema,
        ).groupBy { it.str("table_name").orEmpty() to it.str("index_name").orEmpty() }.mapNotNull { (key, rows) ->
            // 식 인덱스(MySQL 8, 컬럼 이름이 없음)는 뺀다
            if (rows.any { it["column_name"] == null }) return@mapNotNull null
            val columns = rows.map { it.str("column_name").orEmpty() }
            Index(
                key.first, key.second, columns,
                rows.map { r -> r.str("column_name").orEmpty() + (r.long("sub_part")?.let { "($it)" } ?: "") },
                rows.first().long("non_unique") == 0L, rows.first().str("index_type").orEmpty(),
                if (key.second == "PRIMARY") "PRIMARY" else null,
            )
        }
    }

    /** 외래 키 (keys는 인덱스와 견줄 값) */
    private fun foreignKeys(x: Ctx): List<ForeignKey> = when {
        x.oracle -> {
            val p = x.dictionary
            x.rows(
                """
                SELECT c.table_name, c.constraint_name, cc.column_name, r.table_name AS r_table
                  FROM ${p}_CONSTRAINTS c
                  JOIN ${p}_CONS_COLUMNS cc ON cc.owner = c.owner AND cc.constraint_name = c.constraint_name AND cc.table_name = c.table_name
                  LEFT JOIN ${p}_CONSTRAINTS r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name
                 WHERE c.owner = ? AND c.constraint_type = 'R' AND c.table_name NOT LIKE 'BIN${'$'}%'
                 ORDER BY c.table_name, c.constraint_name, cc.position
                """,
                x.schema,
            ).groupBy { it.str("table_name").orEmpty() to it.str("constraint_name").orEmpty() }.map { (key, rows) ->
                val columns = rows.mapNotNull { it.str("column_name") }
                ForeignKey(key.first, key.second, columns, columns, rows.first().str("r_table"))
            }
        }
        x.postgres -> {
            fun sql(partition: String) = """
                SELECT t.relname AS table_name, c.conname, c.conkey::text AS keys, rt.relname AS r_table,
                       (SELECT string_agg(a.attname, E'\n' ORDER BY k.o) FROM unnest(c.conkey) WITH ORDINALITY AS k(n, o)
                          JOIN pg_attribute a ON a.attrelid = c.conrelid AND a.attnum = k.n) AS cols
                  FROM pg_constraint c
                  JOIN pg_class t ON t.oid = c.conrelid
                  JOIN pg_namespace n ON n.oid = t.relnamespace
                  JOIN pg_class rt ON rt.oid = c.confrelid
                 WHERE n.nspname = ? AND c.contype = 'f' $partition
                 ORDER BY t.relname, c.conname
            """
            val rows = runCatching { x.rows(sql("AND NOT t.relispartition"), x.schema) }.getOrElse { x.rows(sql(""), x.schema) }
            rows.map { r ->
                ForeignKey(
                    r.str("table_name").orEmpty(), r.str("conname").orEmpty(),
                    r.str("cols").orEmpty().split('\n').filter { it.isNotEmpty() }, numbers(r.str("keys")).map { "$it" },
                    r.str("r_table"),
                )
            }
        }
        else -> x.rows(
            """
            SELECT TABLE_NAME AS table_name, CONSTRAINT_NAME AS constraint_name, COLUMN_NAME AS column_name,
                   REFERENCED_TABLE_NAME AS r_table
              FROM information_schema.KEY_COLUMN_USAGE
             WHERE TABLE_SCHEMA = ? AND REFERENCED_TABLE_NAME IS NOT NULL
             ORDER BY TABLE_NAME, CONSTRAINT_NAME, ORDINAL_POSITION
            """,
            x.schema,
        ).groupBy { it.str("table_name").orEmpty() to it.str("constraint_name").orEmpty() }.map { (key, rows) ->
            val columns = rows.mapNotNull { it.str("column_name") }
            ForeignKey(key.first, key.second, columns, columns, rows.first().str("r_table"))
        }
    }

    /** 인덱스의 앞 컬럼들이 외래 키 컬럼과 같다 (순서는 상관없음: Oracle·PostgreSQL 모두 그 인덱스로 찾는다) */
    private fun serves(indexKeys: List<String>, fk: ForeignKey, byNumber: Boolean): Boolean {
        val keys = if (byNumber) indexKeys.map { it.substringBefore(':') } else indexKeys
        return keys.size >= fk.keys.size && keys.take(fk.keys.size).toSet() == fk.keys.toSet()
    }

    // ---------------------------------------------------------------------
    // 점검

    private fun invalidObjects(x: Ctx): List<Map<String, Any?>> {
        if (!x.oracle) throw NotApplicable("Only Oracle and Tibero keep invalid objects.")
        @Suppress("UNCHECKED_CAST")
        val objects = PlSql.invalidObjects(x.type, x.c, x.schema)["objects"] as List<Map<String, Any?>>
        return objects.map { o ->
            val errors = o.long("errors") ?: 0L
            val name = o.str("name").orEmpty()
            val type = o.str("type").orEmpty()
            val compile = PlSql.compileStatement(x.schema, name, type)
            x.item(
                if (errors > 0) ERROR else WARNING, name, type = type, value = errors, info = o.str("lastDdl"),
                reason = if (errors > 0) "errors" else "no_errors", fix = if (compile.endsWith(";")) compile else "$compile;",
            )
        }
    }

    private fun unusableIndexes(x: Ctx): List<Map<String, Any?>> = when {
        x.oracle -> {
            val p = x.dictionary
            val indexes = "SELECT table_name, index_name, NULL AS part, 'INDEX' AS kind FROM ${p}_INDEXES WHERE owner = ? AND status = 'UNUSABLE'"
            val partitions = """
                SELECT i.table_name, i.index_name, ip.partition_name AS part, 'PARTITION' AS kind
                  FROM ${p}_IND_PARTITIONS ip JOIN ${p}_INDEXES i ON i.owner = ip.index_owner AND i.index_name = ip.index_name
                 WHERE ip.index_owner = ? AND ip.status = 'UNUSABLE'
                UNION ALL
                SELECT i.table_name, i.index_name, sp.subpartition_name AS part, 'SUBPARTITION' AS kind
                  FROM ${p}_IND_SUBPARTITIONS sp JOIN ${p}_INDEXES i ON i.owner = sp.index_owner AND i.index_name = sp.index_name
                 WHERE sp.index_owner = ? AND sp.status = 'UNUSABLE'
            """
            // 파티션 뷰가 없는 DB(Tibero 등)는 인덱스만
            val rows = runCatching { x.rows("$indexes UNION ALL $partitions", x.schema, x.schema, x.schema) }
                .getOrElse { x.rows(indexes, x.schema) }
            rows.map { r ->
                val index = r.str("index_name").orEmpty()
                val part = r.str("part")
                val kind = r.str("kind").orEmpty()
                val rebuild = when (kind) {
                    "PARTITION" -> " PARTITION ${x.q(part.orEmpty())}"
                    "SUBPARTITION" -> " SUBPARTITION ${x.q(part.orEmpty())}"
                    else -> ""
                }
                x.item(ERROR, r.str("table_name"), index, type = kind, info = part, reason = "unusable",
                       fix = "ALTER INDEX ${x.qualified(index)} REBUILD$rebuild;")
            }
        }
        x.postgres -> x.rows(
            """
            SELECT t.relname AS table_name, i.relname AS index_name
              FROM pg_index x
              JOIN pg_class i ON i.oid = x.indexrelid
              JOIN pg_class t ON t.oid = x.indrelid
              JOIN pg_namespace n ON n.oid = i.relnamespace
             WHERE n.nspname = ? AND NOT x.indisvalid
            """,
            x.schema,
        ).map { r ->
            val index = r.str("index_name").orEmpty()
            x.item(ERROR, r.str("table_name"), index, type = "INDEX", reason = "invalid", fix = "REINDEX INDEX ${x.qualified(index)};")
        }
        else -> throw NotApplicable("MySQL and MariaDB do not leave indexes unusable.")
    }

    private fun failedJobs(x: Ctx): List<Map<String, Any?>> {
        val result = Jobs.list(x.type, x.c, false)
        @Suppress("UNCHECKED_CAST")
        val jobs = result["jobs"] as List<Map<String, Any?>>
        @Suppress("UNCHECKED_CAST")
        (result["notes"] as? List<String>)?.filterNot { it.contains("event scheduler", ignoreCase = true) }?.let { x.notes.addAll(it) }
        val items = ArrayList<Map<String, Any?>>()
        for (job in jobs) {
            val owner = job.str("owner")
            val state = job.str("state")?.uppercase()
            when {
                job["lastStatus"] == "failed" -> items += x.item(
                    ERROR, job.str("name"), schema = owner, type = job.str("kind"), value = job["failures"], reason = "failed",
                    info = job.str("lastError"), related = job.str("lastStart"),
                )
                state == "BROKEN" -> items += x.item(
                    WARNING, job.str("name"), schema = owner, type = job.str("kind"), value = job["failures"], reason = "broken",
                    info = job.str("lastError"), related = job.str("lastStart"),
                )
            }
        }
        if (x.mysql) {
            val scheduler = runCatching { Monitor.scalar(x.c, "SELECT @@global.event_scheduler") }.getOrNull()
            val events = jobs.count { it["kind"] == "event" && it["enabled"] == true }
            if (scheduler != null && !scheduler.equals("ON", ignoreCase = true) && events > 0) {
                val set = if (x.type == "mysql") "SET PERSIST" else "SET GLOBAL"
                items += x.item(WARNING, "event_scheduler", schema = null, value = events, info = scheduler, reason = "scheduler_off",
                                fix = "$set event_scheduler = ON;")
            }
        }
        return items
    }

    private fun tablespaceFull(x: Ctx): List<Map<String, Any?>> {
        if (!x.oracle) {
            throw NotApplicable(
                if (x.postgres) "PostgreSQL tablespaces grow with the disk: watch the disk space instead."
                else "MySQL and MariaDB tablespaces grow with the disk: watch the disk space instead.",
            )
        }
        val list = try {
            Monitor.oracleTablespaces(x.c)
        } catch (e: SQLException) {
            throw NotApplicable("Reading tablespace usage needs the DBA views (SELECT_CATALOG_ROLE).")
        }
        return list.mapNotNull { t ->
            val type = t.str("type")
            if (type == "TEMPORARY" || type == "UNDO") return@mapNotNull null
            val used = t.long("usedBytes") ?: return@mapNotNull null
            val limit = (t.long("maxBytes") ?: 0L).takeIf { it > 0 } ?: t.long("allocatedBytes") ?: return@mapNotNull null
            if (limit <= 0) return@mapNotNull null
            val percent = used * 100.0 / limit
            val severity = severityOf(percent, 85.0, 95.0) ?: return@mapNotNull null
            val name = t.str("name").orEmpty()
            x.item(
                severity, name, schema = null, type = type, value = used, limit = limit, percent = percent,
                reason = if (t["autoextend"] == true) "autoextend" else "fixed",
                fix = "ALTER TABLESPACE ${x.q(name)} ADD DATAFILE SIZE 1G AUTOEXTEND ON NEXT 256M MAXSIZE UNLIMITED;",
            )
        }
    }

    private fun sequenceLimit(x: Ctx): List<Map<String, Any?>> = when {
        x.oracle -> x.rows(
            "SELECT sequence_name, min_value, max_value, increment_by, cycle_flag, last_number FROM ${x.dictionary}_SEQUENCES WHERE sequence_owner = ?",
            x.schema,
        ).mapNotNull { r ->
            if (r.str("cycle_flag") == "Y") return@mapNotNull null
            val min = r.decimal("min_value") ?: return@mapNotNull null
            val max = r.decimal("max_value") ?: return@mapNotNull null
            val last = r.decimal("last_number") ?: return@mapNotNull null
            val up = (r.decimal("increment_by") ?: BigDecimal.ONE).signum() >= 0
            val range = max - min
            if (range.signum() <= 0) return@mapNotNull null
            val percent = ((if (up) last - min else max - last).multiply(BigDecimal(100)).divide(range, 4, RoundingMode.HALF_UP)).toDouble()
            val severity = severityOf(percent, 80.0, 95.0) ?: return@mapNotNull null
            val name = r.str("sequence_name").orEmpty()
            x.item(
                severity, name, type = "SEQUENCE", value = number(last), limit = number(if (up) max else min), percent = percent,
                reason = "sequence", fix = "ALTER SEQUENCE ${x.qualified(name)} ${if (up) "NOMAXVALUE" else "NOMINVALUE"};",
            )
        }
        x.postgres -> postgresSequences(x)
        else -> mysqlAutoIncrements(x) + (if (x.type == "mariadb") mariadbSequences(x) else emptyList())
    }

    private fun columnLimit(type: String?): BigDecimal? = when (type?.lowercase()) {
        "smallint" -> BigDecimal(Short.MAX_VALUE.toInt())
        "integer" -> BigDecimal(Int.MAX_VALUE)
        "bigint" -> BigDecimal(Long.MAX_VALUE)
        else -> null
    }

    private fun postgresSequences(x: Ctx): List<Map<String, Any?>> {
        val rows = try {
            x.rows(
                """
                SELECT s.sequencename, s.data_type::text AS data_type, s.min_value, s.max_value, s.increment_by, s.cycle, s.last_value,
                       t.relname AS table_name, a.attname AS column_name, format_type(a.atttypid, a.atttypmod) AS column_type,
                       d.deptype::text AS deptype
                  FROM pg_sequences s
                  JOIN pg_namespace n ON n.nspname = s.schemaname
                  JOIN pg_class c ON c.relnamespace = n.oid AND c.relname = s.sequencename
                  LEFT JOIN pg_depend d ON d.objid = c.oid AND d.classid = 'pg_class'::regclass AND d.refclassid = 'pg_class'::regclass
                                       AND d.deptype IN ('a', 'i')
                  LEFT JOIN pg_class t ON t.oid = d.refobjid
                  LEFT JOIN pg_attribute a ON a.attrelid = d.refobjid AND a.attnum = d.refobjsubid
                 WHERE s.schemaname = ?
                """,
                x.schema,
            )
        } catch (e: SQLException) {
            throw NotApplicable("Reading sequences needs PostgreSQL 10 or later (pg_sequences).")
        }
        return rows.mapNotNull { r ->
            if (r["cycle"] == true) return@mapNotNull null
            // 한 번도 쓰지 않았거나 읽을 권한이 없으면 last_value가 비어 있다
            val last = r.decimal("last_value") ?: return@mapNotNull null
            val min = r.decimal("min_value") ?: return@mapNotNull null
            val sequenceMax = r.decimal("max_value") ?: return@mapNotNull null
            val up = (r.decimal("increment_by") ?: BigDecimal.ONE).signum() >= 0
            if (!up) return@mapNotNull null
            val columnMax = columnLimit(r.str("column_type"))
            val max = if (columnMax != null && columnMax < sequenceMax) columnMax else sequenceMax
            val range = max - min
            if (range.signum() <= 0) return@mapNotNull null
            val percent = (last - min).multiply(BigDecimal(100)).divide(range, 4, RoundingMode.HALF_UP).toDouble()
            val severity = severityOf(percent, 80.0, 95.0) ?: return@mapNotNull null
            val name = r.str("sequencename").orEmpty()
            val table = r.str("table_name")
            val column = r.str("column_name")
            val bigint = columnLimit("bigint")!!
            val fix = buildList {
                if (table != null && column != null && (columnMax ?: bigint) < bigint) add("ALTER TABLE ${x.qualified(table)} ALTER COLUMN ${x.q(column)} TYPE bigint;")
                // 식별 컬럼의 시퀀스는 컬럼 형식을 따라 바뀐다
                if (r.str("deptype") != "i" && r.str("data_type") != "bigint") add("ALTER SEQUENCE ${x.qualified(name)} AS bigint;")
            }.joinToString("\n").takeIf { it.isNotEmpty() }
            x.item(
                severity, name, type = "SEQUENCE", value = number(last), limit = number(max), percent = percent, reason = "sequence",
                related = if (table != null && column != null) "$table.$column" else null, info = r.str("column_type"), fix = fix,
            )
        }
    }

    private fun mysqlAutoIncrements(x: Ctx): List<Map<String, Any?>> = x.rows(
        """
        SELECT t.TABLE_NAME AS table_name, c.COLUMN_NAME AS column_name, c.DATA_TYPE AS data_type, c.COLUMN_TYPE AS column_type,
               c.COLUMN_COMMENT AS column_comment, t.AUTO_INCREMENT AS next_value
          FROM information_schema.TABLES t
          JOIN information_schema.COLUMNS c ON c.TABLE_SCHEMA = t.TABLE_SCHEMA AND c.TABLE_NAME = t.TABLE_NAME
         WHERE t.TABLE_SCHEMA = ? AND t.AUTO_INCREMENT IS NOT NULL AND c.EXTRA LIKE '%auto_increment%'
        """,
        x.schema,
    ).mapNotNull { r ->
        val next = r.decimal("next_value") ?: return@mapNotNull null
        val unsigned = r.str("column_type").orEmpty().contains("unsigned", ignoreCase = true)
        val max = when (r.str("data_type")?.lowercase()) {
            "tinyint" -> if (unsigned) 255L else 127L
            "smallint" -> if (unsigned) 65535L else 32767L
            "mediumint" -> if (unsigned) 16777215L else 8388607L
            "int", "integer" -> if (unsigned) 4294967295L else 2147483647L
            "bigint" -> if (unsigned) null else Long.MAX_VALUE
            else -> null
        }?.let { BigDecimal(it) } ?: (if (unsigned) BigDecimal("18446744073709551615") else return@mapNotNull null)
        val used = (next - BigDecimal.ONE).max(BigDecimal.ZERO)
        val percent = used.multiply(BigDecimal(100)).divide(max, 4, RoundingMode.HALF_UP).toDouble()
        val severity = severityOf(percent, 80.0, 95.0) ?: return@mapNotNull null
        val table = r.str("table_name").orEmpty()
        val column = r.str("column_name").orEmpty()
        val comment = r.str("column_comment").orEmpty().takeIf { it.isNotEmpty() }?.let { " COMMENT '" + it.replace("'", "''") + "'" } ?: ""
        x.item(
            severity, table, column, type = r.str("column_type"), value = number(used), limit = number(max), percent = percent,
            reason = "auto_increment",
            fix = if (r.str("data_type").equals("bigint", true)) null
                  else "ALTER TABLE ${x.qualified(table)} MODIFY ${x.q(column)} BIGINT${if (unsigned) " UNSIGNED" else ""} NOT NULL AUTO_INCREMENT$comment;",
        )
    }

    private fun mariadbSequences(x: Ctx): List<Map<String, Any?>> {
        val names = runCatching {
            x.rows("SELECT TABLE_NAME AS name FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? AND TABLE_TYPE = 'SEQUENCE'", x.schema)
                .mapNotNull { it.str("name") }
        }.getOrDefault(emptyList())
        return names.take(200).mapNotNull { name ->
            val r = runCatching {
                x.rows("SELECT next_not_cached_value, minimum_value, maximum_value, increment, cycle_option FROM ${x.qualified(name)}").firstOrNull()
            }.getOrNull() ?: return@mapNotNull null
            if (r.long("cycle_option") == 1L) return@mapNotNull null
            val next = r.decimal("next_not_cached_value") ?: return@mapNotNull null
            val min = r.decimal("minimum_value") ?: return@mapNotNull null
            val max = r.decimal("maximum_value") ?: return@mapNotNull null
            if ((r.decimal("increment") ?: BigDecimal.ONE).signum() < 0 || (max - min).signum() <= 0) return@mapNotNull null
            val percent = (next - min).multiply(BigDecimal(100)).divide(max - min, 4, RoundingMode.HALF_UP).toDouble()
            val severity = severityOf(percent, 80.0, 95.0) ?: return@mapNotNull null
            x.item(severity, name, type = "SEQUENCE", value = number(next), limit = number(max), percent = percent, reason = "sequence",
                   fix = "ALTER SEQUENCE ${x.qualified(name)} NO MAXVALUE;")
        }
    }

    private fun fkWithoutIndex(x: Ctx): List<Map<String, Any?>> {
        if (x.mysql) throw NotApplicable("InnoDB creates an index for every foreign key itself.")
        val byTable = indexes(x).groupBy { it.table }
        // PostgreSQL은 앞 컬럼이 보통 컬럼인 식 인덱스, 다른 접근 방법의 인덱스도 외래 키를 찾는 데 쓰인다
        val loose = if (x.postgres) postgresIndexKeys(x) else emptyMap()
        return foreignKeys(x).mapNotNull { fk ->
            val keys = byTable[fk.table].orEmpty().map { it.keys } + loose[fk.table].orEmpty()
            if (keys.any { serves(it, fk, x.postgres) }) return@mapNotNull null
            val columns = fk.columns.joinToString(", ") { x.q(it) }
            val fix = if (x.postgres) "CREATE INDEX ON ${x.qualified(fk.table)} ($columns);"
                      else "CREATE INDEX ${x.qualified(fk.name.take(27) + "_IX")} ON ${x.qualified(fk.table)} ($columns);"
            x.item(WARNING, fk.table, fk.name, type = "FOREIGN KEY", columns = fk.columns.joinToString(", "), related = fk.references,
                   reason = "no_index", fix = fix)
        }
    }

    /** PostgreSQL: 식 인덱스를 뺀 모든 인덱스의 키 컬럼 번호 (부분 인덱스도, INCLUDE 컬럼은 빼고) */
    private fun postgresIndexKeys(x: Ctx): Map<String, List<List<String>>> {
        fun sql(keyCount: String) = """
            SELECT t.relname AS table_name, x.indkey::text AS keys, $keyCount AS nkeys
              FROM pg_index x JOIN pg_class t ON t.oid = x.indrelid JOIN pg_namespace n ON n.oid = t.relnamespace
             WHERE n.nspname = ? AND x.indpred IS NULL
        """
        val rows = runCatching { x.rows(sql("x.indnkeyatts"), x.schema) }.getOrElse { x.rows(sql("x.indnatts"), x.schema) }
        return rows.groupBy({ it.str("table_name").orEmpty() }) { r ->
            numbers(r.str("keys")).take(r.long("nkeys")?.toInt() ?: Int.MAX_VALUE).takeWhile { it != 0 }.map { "$it:0" }
        }
    }

    private fun noPrimaryKey(x: Ctx): List<Map<String, Any?>> {
        val rows = when {
            x.oracle -> {
                val p = x.dictionary
                val base = """
                    SELECT t.table_name, t.num_rows AS row_count,
                           (SELECT MIN(i.index_name) FROM ${p}_INDEXES i
                             WHERE i.table_owner = t.owner AND i.table_name = t.table_name AND i.uniqueness = 'UNIQUE') AS unique_index
                      FROM ${p}_TABLES t
                     WHERE t.owner = ? AND t.temporary = 'N' AND t.table_name NOT LIKE 'BIN${'$'}%'
                       AND t.table_name NOT LIKE 'MLOG${'$'}%' AND t.table_name NOT LIKE 'RUPD${'$'}%'
                       AND NOT EXISTS (SELECT 1 FROM ${p}_CONSTRAINTS c WHERE c.owner = t.owner AND c.table_name = t.table_name AND c.constraint_type = 'P')
                """
                // 구체화 뷰·외부 테이블·중첩 테이블은 뺀다 (그 뷰가 없는 DB는 기본만)
                val extra = """
                       AND t.nested = 'NO' AND t.secondary = 'N'
                       AND NOT EXISTS (SELECT 1 FROM ${p}_MVIEWS m WHERE m.owner = t.owner AND m.mview_name = t.table_name)
                       AND NOT EXISTS (SELECT 1 FROM ${p}_EXTERNAL_TABLES e WHERE e.owner = t.owner AND e.table_name = t.table_name)
                """
                runCatching { x.rows("$base $extra ORDER BY t.table_name", x.schema) }.getOrElse { x.rows("$base ORDER BY t.table_name", x.schema) }
            }
            x.postgres -> x.rows(
                """
                SELECT c.relname AS table_name, CASE WHEN c.reltuples >= 0 THEN c.reltuples::bigint END AS row_count,
                       (SELECT min(i.relname) FROM pg_index x JOIN pg_class i ON i.oid = x.indexrelid
                         WHERE x.indrelid = c.oid AND x.indisunique) AS unique_index
                  FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                 WHERE n.nspname = ? AND c.relkind IN ('r', 'p') AND NOT c.relispartition
                   AND NOT EXISTS (SELECT 1 FROM pg_constraint k WHERE k.conrelid = c.oid AND k.contype = 'p')
                   AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.classid = 'pg_class'::regclass AND d.objid = c.oid AND d.deptype = 'e')
                 ORDER BY c.relname
                """,
                x.schema,
            )
            else -> x.rows(
                """
                SELECT t.TABLE_NAME AS table_name, t.TABLE_ROWS AS row_count, t.ENGINE AS engine,
                       (SELECT MIN(s.INDEX_NAME) FROM information_schema.STATISTICS s
                         WHERE s.TABLE_SCHEMA = t.TABLE_SCHEMA AND s.TABLE_NAME = t.TABLE_NAME AND s.NON_UNIQUE = 0) AS unique_index
                  FROM information_schema.TABLES t
                 WHERE t.TABLE_SCHEMA = ? AND t.TABLE_TYPE = 'BASE TABLE'
                   AND NOT EXISTS (SELECT 1 FROM information_schema.TABLE_CONSTRAINTS k
                                    WHERE k.TABLE_SCHEMA = t.TABLE_SCHEMA AND k.TABLE_NAME = t.TABLE_NAME AND k.CONSTRAINT_TYPE = 'PRIMARY KEY')
                 ORDER BY t.TABLE_NAME
                """,
                x.schema,
            )
        }
        return rows.map { r ->
            val unique = r.str("unique_index")
            x.item(if (unique != null) INFO else WARNING, r.str("table_name"), type = r.str("engine"), value = r.long("row_count"),
                   related = unique, reason = if (unique != null) "unique_index" else "no_key")
        }
    }

    private fun staleStatistics(x: Ctx): List<Map<String, Any?>> {
        val result = Statistics.tables(x.type, x.c, x.schema)
        @Suppress("UNCHECKED_CAST")
        (result["notes"] as? List<String>)?.let { x.notes.addAll(it) }
        @Suppress("UNCHECKED_CAST")
        val tables = result["tables"] as List<Map<String, Any?>>
        return tables.filter { it["stale"] == true }.map { t ->
            val name = t.str("name").orEmpty()
            val fix = when {
                x.oracle -> "BEGIN\n  DBMS_STATS.GATHER_TABLE_STATS(ownname => ${oracleLiteral(x, x.schema)}, tabname => ${oracleLiteral(x, name)}, " +
                    "cascade => TRUE${if (t["locked"] == true) ", force => TRUE" else ""});\nEND;\n/"
                x.postgres -> "ANALYZE ${x.qualified(name)};"
                else -> "ANALYZE TABLE ${x.qualified(name)};"
            }
            x.item(WARNING, name, value = t["rows"], percent = (t["changedPercent"] as? Number)?.toDouble(), reason = t.str("staleReason"),
                   info = t.str("lastAnalyzed"), fix = fix)
        }
    }

    private fun disabled(x: Ctx): List<Map<String, Any?>> = when {
        x.oracle -> {
            val p = x.dictionary
            val constraints = x.rows(
                """
                SELECT table_name, constraint_name, constraint_type, status, validated FROM ${p}_CONSTRAINTS
                 WHERE owner = ? AND constraint_type IN ('P', 'U', 'R', 'C') AND (status = 'DISABLED' OR validated = 'NOT VALIDATED')
                   AND table_name NOT LIKE 'BIN${'$'}%'
                """,
                x.schema,
            ).map { r ->
                val table = r.str("table_name").orEmpty()
                val name = r.str("constraint_name").orEmpty()
                val off = r.str("status") == "DISABLED"
                val kind = when (r.str("constraint_type")) {
                    "P" -> "PRIMARY KEY"
                    "U" -> "UNIQUE"
                    "R" -> "FOREIGN KEY"
                    else -> "CHECK"
                }
                x.item(
                    if (off) WARNING else INFO, table, name, type = kind, reason = if (off) "disabled" else "not_validated",
                    fix = if (off) "ALTER TABLE ${x.qualified(table)} ENABLE CONSTRAINT ${x.q(name)};"
                          else "ALTER TABLE ${x.qualified(table)} MODIFY CONSTRAINT ${x.q(name)} VALIDATE;",
                )
            }
            val triggers = x.rows(
                "SELECT table_name, trigger_name FROM ${p}_TRIGGERS WHERE owner = ? AND status = 'DISABLED' AND trigger_name NOT LIKE 'BIN${'$'}%'",
                x.schema,
            ).map { r ->
                val trigger = r.str("trigger_name").orEmpty()
                x.item(INFO, r.str("table_name") ?: trigger, trigger, type = "TRIGGER", reason = "disabled",
                       fix = "ALTER TRIGGER ${x.qualified(trigger)} ENABLE;")
            }
            constraints + triggers
        }
        x.postgres -> {
            val constraints = x.rows(
                """
                SELECT t.relname AS table_name, c.conname, c.contype::text AS contype
                  FROM pg_constraint c JOIN pg_class t ON t.oid = c.conrelid JOIN pg_namespace n ON n.oid = t.relnamespace
                 WHERE n.nspname = ? AND NOT c.convalidated
                """,
                x.schema,
            ).map { r ->
                val table = r.str("table_name").orEmpty()
                val name = r.str("conname").orEmpty()
                x.item(WARNING, table, name, type = if (r.str("contype") == "f") "FOREIGN KEY" else "CHECK", reason = "not_validated",
                       fix = "ALTER TABLE ${x.qualified(table)} VALIDATE CONSTRAINT ${x.q(name)};")
            }
            val triggers = x.rows(
                """
                SELECT t.relname AS table_name, g.tgname
                  FROM pg_trigger g JOIN pg_class t ON t.oid = g.tgrelid JOIN pg_namespace n ON n.oid = t.relnamespace
                 WHERE n.nspname = ? AND NOT g.tgisinternal AND g.tgenabled = 'D'
                """,
                x.schema,
            ).map { r ->
                val table = r.str("table_name").orEmpty()
                val trigger = r.str("tgname").orEmpty()
                x.item(INFO, table, trigger, type = "TRIGGER", reason = "disabled",
                       fix = "ALTER TABLE ${x.qualified(table)} ENABLE TRIGGER ${x.q(trigger)};")
            }
            constraints + triggers
        }
        else -> {
            // MySQL 8.0.16 이상의 NOT ENFORCED CHECK. MariaDB는 끌 수 있는 제약·트리거가 없다
            val rows = try {
                x.rows(
                    """
                    SELECT TABLE_NAME AS table_name, CONSTRAINT_NAME AS constraint_name FROM information_schema.TABLE_CONSTRAINTS
                     WHERE TABLE_SCHEMA = ? AND CONSTRAINT_TYPE = 'CHECK' AND ENFORCED = 'NO'
                    """,
                    x.schema,
                )
            } catch (e: SQLException) {
                throw NotApplicable("This database cannot switch off constraints or triggers.")
            }
            rows.map { r ->
                val table = r.str("table_name").orEmpty()
                val name = r.str("constraint_name").orEmpty()
                x.item(WARNING, table, name, type = "CHECK", reason = "not_enforced",
                       fix = "ALTER TABLE ${x.qualified(table)} ALTER CHECK ${x.q(name)} ENFORCED;")
            }
        }
    }

    private fun riskySettings(x: Ctx): List<Map<String, Any?>> {
        val result = Parameters.list(x.type, x.c)
        @Suppress("UNCHECKED_CAST")
        val parameters = (result["parameters"] as List<Map<String, Any?>>).associateBy { it.str("name").orEmpty().lowercase() }
        fun value(name: String) = parameters[name]?.str("value")?.trim()
        fun isDefault(name: String) = parameters[name]?.get("isDefault") == true
        val items = ArrayList<Map<String, Any?>>()
        fun add(severity: String, name: String, reason: String, recommended: String?, fix: String?) {
            items += x.item(severity, parameters[name]?.str("name") ?: name, schema = null, type = parameters[name]?.str("changeable"),
                            info = value(name), related = recommended, reason = reason, fix = fix)
        }
        when {
            x.postgres -> {
                fun set(name: String, v: String) = "ALTER SYSTEM SET $name = $v;\nSELECT pg_reload_conf();"
                if (value("fsync").equals("off", true)) add(ERROR, "fsync", "fsync_off", "on", set("fsync", "on"))
                if (value("full_page_writes").equals("off", true)) add(ERROR, "full_page_writes", "full_page_writes_off", "on", set("full_page_writes", "on"))
                if (value("autovacuum").equals("off", true)) add(WARNING, "autovacuum", "autovacuum_off", "on", set("autovacuum", "on"))
                if (value("track_counts").equals("off", true)) add(WARNING, "track_counts", "track_counts_off", "on", set("track_counts", "on"))
                if (value("synchronous_commit").equals("off", true)) add(INFO, "synchronous_commit", "synchronous_commit_off", "on", set("synchronous_commit", "on"))
                if (isDefault("shared_buffers")) add(INFO, "shared_buffers", "shared_buffers_default", null, null)
            }
            x.oracle -> {
                if (value("statistics_level").equals("BASIC", true)) {
                    add(WARNING, "statistics_level", "statistics_level_basic", "TYPICAL", "ALTER SYSTEM SET statistics_level = TYPICAL SCOPE = BOTH;")
                }
                if (value("job_queue_processes") == "0") {
                    val default = parameters["job_queue_processes"]?.str("defaultValue")?.takeIf { it.isNotBlank() && it != "0" } ?: "20"
                    add(WARNING, "job_queue_processes", "job_queue_off", default, "ALTER SYSTEM SET job_queue_processes = $default SCOPE = BOTH;")
                }
                parameters.values.filter { it.str("name").orEmpty().startsWith("_") && it["isDefault"] != true }.forEach { p ->
                    val name = p.str("name").orEmpty()
                    add(INFO, name.lowercase(), "hidden_parameter", null, "ALTER SYSTEM RESET \"$name\" SCOPE = SPFILE;")
                }
            }
            else -> {
                val set = if (x.type == "mysql") "SET PERSIST" else "SET GLOBAL"
                val flush = value("innodb_flush_log_at_trx_commit")
                if (flush != null && flush != "1") {
                    add(WARNING, "innodb_flush_log_at_trx_commit", "flush_log_not_1", "1", "$set innodb_flush_log_at_trx_commit = 1;")
                }
                if (value("log_bin").equals("ON", true) && value("sync_binlog") == "0") {
                    add(INFO, "sync_binlog", "sync_binlog_0", "1", "$set sync_binlog = 1;")
                }
                if (isDefault("innodb_buffer_pool_size")) add(INFO, "innodb_buffer_pool_size", "buffer_pool_default", null, null)
            }
        }
        return items
    }

    private fun duplicateIndexes(x: Ctx): List<Map<String, Any?>> {
        val items = ArrayList<Map<String, Any?>>()
        for ((table, list) in indexes(x).groupBy { it.table }) {
            for (a in list) {
                if (a.constraint != null) continue // 기본 키·유니크 제약의 인덱스는 지우지 않는다
                val cover = list.firstOrNull { b ->
                    if (b === a || b.kind != a.kind || b.keys.size < a.keys.size || b.keys.take(a.keys.size) != a.keys) return@firstOrNull false
                    val same = b.keys.size == a.keys.size
                    // 유니크 인덱스는 같은 컬럼의 유니크 인덱스가 있을 때만 필요 없다
                    if (a.unique && !(b.unique && same)) return@firstOrNull false
                    if (!same) return@firstOrNull true
                    // 컬럼이 같으면 하나만 지운다: 제약 인덱스 > 유니크 > 이름순으로 남긴다
                    b.constraint != null || (b.unique && !a.unique) || (b.unique == a.unique && a.name > b.name)
                } ?: continue
                items += x.item(INFO, table, a.name, columns = a.columns.joinToString(", "), related = cover.name,
                                info = cover.columns.joinToString(", "), reason = if (cover.keys.size == a.keys.size) "same" else "prefix",
                                fix = dropIndex(x, table, a.name))
            }
        }
        return items
    }

    private fun unusedIndexes(x: Ctx): List<Map<String, Any?>> {
        val fks = foreignKeys(x).groupBy { it.table }
        fun servesForeignKey(table: String, columns: List<String>) = fks[table].orEmpty().any { fk ->
            columns.size >= fk.columns.size && columns.take(fk.columns.size).toSet() == fk.columns.toSet()
        }
        return when {
            x.postgres -> {
                val since = runCatching {
                    Monitor.scalar(x.c, "SELECT COALESCE(stats_reset, pg_postmaster_start_time())::timestamp(0)::text FROM pg_stat_database WHERE datname = current_database()")
                }.getOrNull()
                x.rows(
                    """
                    SELECT s.relname AS table_name, s.indexrelname AS index_name, pg_relation_size(s.indexrelid) AS bytes,
                           (SELECT string_agg(a.attname, E'\n' ORDER BY k.o) FROM unnest(x.indkey) WITH ORDINALITY AS k(n, o)
                              JOIN pg_attribute a ON a.attrelid = x.indrelid AND a.attnum = k.n) AS cols
                      FROM pg_stat_all_indexes s
                      JOIN pg_index x ON x.indexrelid = s.indexrelid
                      JOIN pg_class t ON t.oid = x.indrelid
                     WHERE s.schemaname = ? AND s.idx_scan = 0 AND NOT x.indisunique AND NOT x.indisprimary AND t.relkind <> 'p'
                       AND NOT EXISTS (SELECT 1 FROM pg_constraint k WHERE k.conindid = x.indexrelid AND k.contype IN ('p', 'u', 'x'))
                    """,
                    x.schema,
                ).mapNotNull { r ->
                    val table = r.str("table_name").orEmpty()
                    val columns = r.str("cols").orEmpty().split('\n').filter { it.isNotEmpty() }
                    if (servesForeignKey(table, columns)) return@mapNotNull null
                    val index = r.str("index_name").orEmpty()
                    x.item(INFO, table, index, columns = columns.joinToString(", "), value = r.long("bytes"), info = since, reason = "never",
                           fix = dropIndex(x, table, index))
                }
            }
            x.oracle -> {
                val columns = indexes(x).associate { it.name to it.columns }
                val rows = try {
                    x.rows(
                        """
                        SELECT i.table_name, i.index_name, o.created, u.last_used,
                               (SELECT SUM(s.bytes) FROM DBA_SEGMENTS s WHERE s.owner = i.owner AND s.segment_name = i.index_name) AS bytes
                          FROM DBA_INDEXES i
                          JOIN DBA_OBJECTS o ON o.owner = i.owner AND o.object_name = i.index_name AND o.object_type = 'INDEX'
                          LEFT JOIN DBA_INDEX_USAGE u ON u.owner = i.owner AND u.name = i.index_name
                         WHERE i.table_owner = ? AND i.owner = ? AND i.uniqueness = 'NONUNIQUE'
                           AND i.index_type IN ('NORMAL', 'NORMAL/REV', 'BITMAP')
                           AND o.created < SYSDATE - 30 AND (u.last_used IS NULL OR u.last_used < SYSDATE - 30)
                           AND NOT EXISTS (SELECT 1 FROM DBA_CONSTRAINTS k WHERE k.index_owner = i.owner AND k.index_name = i.index_name)
                        """,
                        x.schema, x.schema,
                    )
                } catch (e: SQLException) {
                    throw NotApplicable("Index usage needs Oracle 12.2 or later and the DBA views (DBA_INDEX_USAGE).")
                }
                x.notes.add("Oracle samples index usage (DBA_INDEX_USAGE): indexes not used in the last 30 days, created more than 30 days ago.")
                rows.mapNotNull { r ->
                    val table = r.str("table_name").orEmpty()
                    val index = r.str("index_name").orEmpty()
                    val cols = columns[index].orEmpty()
                    if (servesForeignKey(table, cols)) return@mapNotNull null
                    val last = r.str("last_used")
                    x.item(INFO, table, index, columns = cols.joinToString(", "), value = r.long("bytes"),
                           info = last ?: r.str("created"), reason = if (last == null) "never" else "not_recently", fix = dropIndex(x, table, index))
                }
            }
            else -> {
                val enabled = runCatching { Monitor.scalar(x.c, "SELECT @@performance_schema") }.getOrNull()
                if (enabled == "0" || enabled.equals("OFF", true)) throw NotApplicable("performance_schema is off: index usage is not recorded.")
                val rows = try {
                    x.rows(
                        """
                        SELECT OBJECT_NAME AS table_name, INDEX_NAME AS index_name FROM performance_schema.table_io_waits_summary_by_index_usage
                         WHERE OBJECT_SCHEMA = ? AND INDEX_NAME IS NOT NULL AND INDEX_NAME <> 'PRIMARY' AND COUNT_STAR = 0
                        """,
                        x.schema,
                    )
                } catch (e: SQLException) {
                    throw NotApplicable("Reading index usage needs SELECT on performance_schema.")
                }
                val since = runCatching {
                    Monitor.scalar(x.c, "SELECT DATE_FORMAT(NOW() - INTERVAL VARIABLE_VALUE SECOND, '%Y-%m-%d %H:%i:%s') FROM performance_schema.global_status WHERE VARIABLE_NAME = 'Uptime'")
                }.getOrNull()
                val known = indexes(x).associateBy { it.table to it.name }
                rows.mapNotNull { r ->
                    val table = r.str("table_name").orEmpty()
                    val index = r.str("index_name").orEmpty()
                    val ix = known[table to index] ?: return@mapNotNull null
                    if (ix.unique || servesForeignKey(table, ix.columns)) return@mapNotNull null
                    x.item(INFO, table, index, columns = ix.columns.joinToString(", "), info = since, reason = "never", fix = dropIndex(x, table, index))
                }
            }
        }
    }

    private fun deadRows(x: Ctx): List<Map<String, Any?>> {
        if (!x.postgres) throw NotApplicable("Only PostgreSQL leaves dead rows for VACUUM to clean up.")
        return x.rows(
            """
            SELECT relname AS table_name, n_live_tup, n_dead_tup,
                   GREATEST(last_vacuum, last_autovacuum)::timestamp(0)::text AS last_vacuum
              FROM pg_stat_all_tables
             WHERE schemaname = ? AND n_dead_tup >= 1000 AND n_dead_tup > 0.2 * GREATEST(n_live_tup, 1)
            """,
            x.schema,
        ).map { r ->
            val live = r.long("n_live_tup") ?: 0L
            val dead = r.long("n_dead_tup") ?: 0L
            val percent = dead * 100.0 / (live + dead).coerceAtLeast(1)
            val table = r.str("table_name").orEmpty()
            x.item(if (percent >= 50) WARNING else INFO, table, value = dead, limit = live, percent = percent, info = r.str("last_vacuum"),
                   reason = "dead_rows", fix = "VACUUM (ANALYZE) ${x.qualified(table)};")
        }
    }

    // ---------------------------------------------------------------------
    // 백업·복제

    private const val LAG_WARNING = 300L  // 복제 지연 5분
    private const val LAG_ERROR = 3600L   // 1시간
    private const val GB = 1024L * 1024 * 1024

    private fun lagSeverity(seconds: Long?): String? = when {
        seconds == null -> null
        seconds >= LAG_ERROR -> ERROR
        seconds >= LAG_WARNING -> WARNING
        else -> null
    }

    private fun mysqlVariable(x: Ctx, name: String): String? =
        runCatching { Monitor.scalar(x.c, "SELECT @@global.$name") }.getOrNull()

    private fun on(value: String?) = value != null && (value == "1" || value.equals("ON", true))

    private fun backups(x: Ctx): List<Map<String, Any?>> = when {
        x.oracle -> oracleBackups(x)
        x.postgres -> postgresArchiving(x)
        else -> {
            x.notes.add("MySQL and MariaDB do not record backups made with mysqldump or other tools: check the backup tool for them.")
            if (on(mysqlVariable(x, "log_bin"))) emptyList()
            else listOf(x.item(WARNING, "log_bin", schema = null, type = "SETTING", info = "OFF", reason = "binlog_off", parameter = "log_bin"))
        }
    }

    private fun oracleBackups(x: Ctx): List<Map<String, Any?>> {
        val logMode = try {
            Monitor.scalar(x.c, "SELECT log_mode FROM V\$DATABASE")
        } catch (e: SQLException) {
            throw NotApplicable("Reading the backup state needs SELECT_CATALOG_ROLE (V\$DATABASE, V\$RMAN_BACKUP_JOB_DETAILS).")
        }
        val items = ArrayList<Map<String, Any?>>()
        if (logMode == "NOARCHIVELOG") {
            items += x.item(WARNING, "LOG_MODE", schema = null, type = "DATABASE", info = logMode, reason = "noarchivelog")
        }
        val jobs = try {
            x.rows(
                """
                SELECT input_type, status, TO_CHAR(start_time, 'YYYY-MM-DD HH24:MI:SS') AS started,
                       TO_CHAR(end_time, 'YYYY-MM-DD HH24:MI:SS') AS ended, ROUND((SYSDATE - end_time) * 24) AS hours_ago
                  FROM V${'$'}RMAN_BACKUP_JOB_DETAILS
                 ORDER BY start_time DESC
                """,
            )
        } catch (e: SQLException) {
            x.notes.add("The RMAN backup history (V\$RMAN_BACKUP_JOB_DETAILS) could not be read.")
            return items
        }
        x.notes.add(
            "Only RMAN backups recorded in the control file are seen (as long as control_file_record_keep_time keeps them): " +
                "storage snapshots, Data Pump exports and other tools are not.",
        )
        fun ok(status: String?) = status != null && status.startsWith("COMPLETED") && status != "COMPLETED WITH ERRORS"
        // 종류마다 마지막 작업이 실패했으면 오류
        for ((input, list) in jobs.groupBy { it.str("input_type").orEmpty() }) {
            val last = list.firstOrNull { it.str("status") != "RUNNING" } ?: continue
            val status = last.str("status")
            if (status == "FAILED" || status == "COMPLETED WITH ERRORS") {
                items += x.item(ERROR, input, schema = null, type = "RMAN", info = last.str("started"), related = status, reason = "last_failed")
            }
        }
        // 데이터베이스 백업(전체·증분)이 없거나 7일 넘게 지났으면 경고
        val database = jobs.firstOrNull { it.str("input_type") in setOf("DB FULL", "DB INCR") && ok(it.str("status")) }
        if (database == null) {
            items += x.item(WARNING, "DB", schema = null, type = "RMAN", reason = "never")
        } else {
            val hours = database.long("hours_ago") ?: 0L
            if (hours >= 24 * 7) {
                items += x.item(WARNING, "DB", schema = null, type = "RMAN", value = hours / 24, info = database.str("ended"),
                                related = database.str("input_type"), reason = "old")
            }
        }
        return items
    }

    private fun postgresArchiving(x: Ctx): List<Map<String, Any?>> {
        x.notes.add("PostgreSQL does not record base backups: check the backup tool (pgBackRest, Barman, pg_basebackup) for them.")
        val mode = Monitor.scalar(x.c, "SELECT current_setting('archive_mode')")
        if (mode == "off") {
            return listOf(x.item(WARNING, "archive_mode", schema = null, type = "SETTING", info = mode, reason = "archive_off", parameter = "archive_mode"))
        }
        val items = ArrayList<Map<String, Any?>>()
        val command = Monitor.scalar(x.c, "SELECT current_setting('archive_command')").orEmpty()
        val library = runCatching { Monitor.scalar(x.c, "SELECT current_setting('archive_library', true)") }.getOrNull().orEmpty()
        if (command.isBlank() && library.isBlank()) {
            // 아카이브는 켰지만 명령이 없으면 WAL이 쌓이기만 한다
            items += x.item(ERROR, "archive_command", schema = null, type = "SETTING", info = mode, reason = "archive_command_empty",
                            parameter = "archive_command")
        }
        val archiver = x.rows(
            """
            SELECT archived_count, last_archived_wal, last_archived_time::timestamp(0)::text AS last_archived,
                   failed_count, last_failed_wal, last_failed_time::timestamp(0)::text AS last_failed,
                   (last_failed_time IS NOT NULL AND (last_archived_time IS NULL OR last_failed_time > last_archived_time)) AS failing
              FROM pg_stat_archiver
            """,
        ).firstOrNull()
        if (archiver != null && archiver["failing"] == true) {
            items += x.item(
                ERROR, archiver.str("last_failed_wal") ?: "archiver", schema = null, type = "WAL", value = archiver.long("failed_count"),
                info = archiver.str("last_failed"), related = archiver.str("last_archived"), reason = "archive_failing",
                parameter = if (library.isNotBlank()) "archive_library" else "archive_command",
            )
        }
        return items
    }

    private fun archiveSpace(x: Ctx): List<Map<String, Any?>> = when {
        x.oracle -> oracleArchiveSpace(x)
        x.postgres -> postgresSlots(x)
        else -> mysqlBinlogRetention(x)
    }

    private fun oracleArchiveSpace(x: Ctx): List<Map<String, Any?>> {
        val (logMode, areas) = try {
            Monitor.scalar(x.c, "SELECT log_mode FROM V\$DATABASE") to
                x.rows("SELECT name, space_limit, space_used, space_reclaimable, number_of_files FROM V\$RECOVERY_FILE_DEST")
        } catch (e: SQLException) {
            throw NotApplicable("Reading the recovery area needs SELECT_CATALOG_ROLE (V\$RECOVERY_FILE_DEST, V\$ARCHIVE_DEST).")
        }
        val used = areas.filter { (it.long("space_limit") ?: 0L) > 0 }
        if (logMode == "NOARCHIVELOG" && used.isEmpty()) {
            throw NotApplicable("The database does not archive redo logs (NOARCHIVELOG) and has no recovery area.")
        }
        val items = ArrayList<Map<String, Any?>>()
        for (area in used) {
            val limit = area.long("space_limit")!!
            val reclaimable = area.long("space_reclaimable") ?: 0L
            val full = (area.long("space_used") ?: 0L) - reclaimable
            val percent = full * 100.0 / limit
            val severity = severityOf(percent, 85.0, 95.0) ?: continue
            val bigger = (limit * 3 / 2 + GB - 1) / GB
            items += x.item(
                severity, area.str("name"), schema = null, type = "RECOVERY AREA", value = full, limit = limit, percent = percent,
                info = reclaimable.toString(), reason = "recovery_area", parameter = "db_recovery_file_dest_size",
                fix = "ALTER SYSTEM SET db_recovery_file_dest_size = ${bigger}G SCOPE = BOTH;",
            )
        }
        if (used.isEmpty()) x.notes.add("Archived logs go to a file system directory: its free space cannot be read with SQL.")
        // 대기 DB로 보내는 대상은 복제 점검에서 본다
        x.rows(
            """
            SELECT dest_name, destination, status, error FROM V${'$'}ARCHIVE_DEST
             WHERE destination IS NOT NULL AND target <> 'STANDBY' AND status IN ('ERROR', 'BAD PARAM', 'FULL')
            """,
        ).forEach { d ->
            items += x.item(ERROR, d.str("dest_name"), schema = null, type = "ARCHIVE DEST", info = d.str("error") ?: d.str("status"),
                            related = d.str("destination"), reason = "dest_error")
        }
        return items
    }

    private fun postgresSlots(x: Ctx): List<Map<String, Any?>> {
        fun sql(walStatus: String) = """
            SELECT slot_name, slot_type, active, $walStatus AS wal_status,
                   pg_wal_lsn_diff(CASE WHEN pg_is_in_recovery() THEN pg_last_wal_receive_lsn() ELSE pg_current_wal_lsn() END,
                                   restart_lsn)::bigint AS retained
              FROM pg_replication_slots
        """
        val slots = try {
            runCatching { x.rows(sql("wal_status")) }.getOrElse { x.rows(sql("NULL::text")) }
        } catch (e: SQLException) {
            throw NotApplicable("Reading replication slots needs PostgreSQL 10 or later.")
        }
        val keep = runCatching { Monitor.scalar(x.c, "SELECT current_setting('max_slot_wal_keep_size')") }.getOrNull()
        return slots.mapNotNull { s ->
            val name = s.str("slot_name").orEmpty()
            val retained = s.long("retained")
            val status = s.str("wal_status")
            val active = s["active"] == true
            val (severity, reason) = when {
                status == "lost" -> ERROR to "slot_lost"
                status == "unreserved" -> WARNING to "slot_unreserved"
                !active -> (if ((retained ?: 0L) >= GB) WARNING else INFO) to "slot_inactive"
                (retained ?: 0L) >= 4 * GB -> WARNING to "slot_behind"
                else -> return@mapNotNull null
            }
            x.item(
                severity, name, schema = null, type = s.str("slot_type"), value = retained, related = status, info = keep, reason = reason,
                parameter = "max_slot_wal_keep_size",
                fix = if (active) null else "SELECT pg_drop_replication_slot('${name.replace("'", "''")}');",
            )
        }
    }

    private fun mysqlBinlogRetention(x: Ctx): List<Map<String, Any?>> {
        if (!on(mysqlVariable(x, "log_bin"))) throw NotApplicable("The binary log is off.")
        // 바이너리 로그 크기 (REPLICATION CLIENT가 있으면)
        runCatching { x.rows("SHOW BINARY LOGS") }.getOrNull()?.let { logs ->
            val bytes = logs.sumOf { it.long("file_size") ?: 0L }
            x.notes.add("Binary logs: ${logs.size} files, ${bytes / (1024 * 1024)} MB.")
        }
        val seconds = mysqlVariable(x, "binlog_expire_logs_seconds")?.toLongOrNull()
        val days = mysqlVariable(x, "expire_logs_days")?.toDoubleOrNull()
        if ((seconds ?: 0L) > 0 || (days ?: 0.0) > 0) return emptyList()
        val set = if (x.type == "mysql") "SET PERSIST" else "SET GLOBAL"
        return listOf(
            x.item(WARNING, "binlog_expire_logs_seconds", schema = null, type = "SETTING", info = "0", related = "604800",
                   reason = "binlog_no_expiry", parameter = "binlog_expire_logs_seconds", fix = "$set binlog_expire_logs_seconds = 604800;"),
        )
    }

    private fun replication(x: Ctx): List<Map<String, Any?>> = when {
        x.oracle -> oracleReplication(x)
        x.postgres -> postgresReplication(x)
        else -> mysqlReplication(x)
    }

    /** Oracle "+DD HH:MI:SS" 간격 → 초 */
    private fun intervalSeconds(text: String?): Long? {
        val m = Regex("""([+-]?)(\d+)\s+(\d+):(\d+):(\d+)""").find(text ?: return null) ?: return null
        val (sign, d, h, mi, se) = m.destructured
        val total = d.toLong() * 86400 + h.toLong() * 3600 + mi.toLong() * 60 + se.toLong()
        return if (sign == "-") -total else total
    }

    private fun oracleReplication(x: Ctx): List<Map<String, Any?>> {
        val role = try {
            Monitor.scalar(x.c, "SELECT database_role FROM V\$DATABASE")
        } catch (e: SQLException) {
            throw NotApplicable("Reading Data Guard needs SELECT_CATALOG_ROLE (V\$DATABASE, V\$ARCHIVE_DEST_STATUS).")
        }
        val items = ArrayList<Map<String, Any?>>()
        if (role == "PRIMARY") {
            val base = "SELECT d.dest_name, d.destination, d.status, d.error, %s AS gap FROM V\$ARCHIVE_DEST d " +
                "LEFT JOIN V\$ARCHIVE_DEST_STATUS s ON s.dest_id = d.dest_id WHERE d.target = 'STANDBY' AND d.destination IS NOT NULL"
            val dests = runCatching { x.rows(base.format("s.gap_status")) }.getOrElse { x.rows(base.format("NULL")) }
            if (dests.isEmpty()) throw NotApplicable("No standby database is configured (Data Guard).")
            for (d in dests) {
                val status = d.str("status")
                val error = d.str("error")?.takeIf { it.isNotBlank() }
                val gap = d.str("gap")
                when {
                    status in setOf("ERROR", "BAD PARAM", "FULL") || error != null ->
                        items += x.item(ERROR, d.str("dest_name"), schema = null, type = "STANDBY", info = error ?: status,
                                        related = d.str("destination"), reason = "dest_error")
                    status == "DEFERRED" || status == "DISABLED" ->
                        items += x.item(WARNING, d.str("dest_name"), schema = null, type = "STANDBY", info = status,
                                        related = d.str("destination"), reason = "dest_deferred")
                    gap != null && gap != "NO GAP" ->
                        items += x.item(WARNING, d.str("dest_name"), schema = null, type = "STANDBY", info = gap,
                                        related = d.str("destination"), reason = "gap")
                }
            }
        } else {
            val stats = x.rows("SELECT name, value FROM V\$DATAGUARD_STATS WHERE name IN ('transport lag', 'apply lag')")
            for (s in stats) {
                val seconds = intervalSeconds(s.str("value"))
                val severity = lagSeverity(seconds) ?: continue
                items += x.item(severity, s.str("name"), schema = null, type = role, value = seconds, reason = "lag")
            }
            if (stats.isEmpty()) x.notes.add("This standby reports no lag (V\$DATAGUARD_STATS is empty): check that redo apply is running.")
        }
        return items
    }

    private fun postgresReplication(x: Ctx): List<Map<String, Any?>> {
        val standby = Monitor.scalar(x.c, "SELECT pg_is_in_recovery()") == "t"
        val items = ArrayList<Map<String, Any?>>()
        if (!standby) {
            val replicas = x.rows(
                """
                SELECT application_name, client_addr::text AS client, state, sync_state,
                       EXTRACT(EPOCH FROM replay_lag)::bigint AS lag, pg_wal_lsn_diff(pg_current_wal_lsn(), replay_lsn)::bigint AS bytes
                  FROM pg_stat_replication
                """,
            )
            if (replicas.isEmpty()) throw NotApplicable("This server has no connected replicas and is not a replica.")
            if (replicas.any { it["state"] == null }) x.notes.add("Replica details need superuser or pg_read_all_stats.")
            for (r in replicas) {
                val name = r.str("application_name")?.takeIf { it.isNotBlank() } ?: r.str("client") ?: "replica"
                val state = r.str("state")
                val lag = r.long("lag")
                when {
                    state != null && state != "streaming" ->
                        items += x.item(WARNING, name, schema = null, type = r.str("sync_state"), value = lag, limit = r.long("bytes"),
                                        related = r.str("client"), info = state, reason = "not_streaming")
                    lagSeverity(lag) != null ->
                        items += x.item(lagSeverity(lag)!!, name, schema = null, type = r.str("sync_state"), value = lag, limit = r.long("bytes"),
                                        related = r.str("client"), info = state, reason = "lag")
                }
            }
        } else {
            val receiver = runCatching { x.rows("SELECT status, sender_host FROM pg_stat_wal_receiver") }
                .getOrElse { x.rows("SELECT status, NULL::text AS sender_host FROM pg_stat_wal_receiver") }.firstOrNull()
            val primary = receiver?.str("sender_host") ?: "primary"
            when {
                receiver == null -> items += x.item(ERROR, "wal receiver", schema = null, type = "STANDBY", reason = "receiver_down")
                receiver.str("status") != "streaming" ->
                    items += x.item(WARNING, primary, schema = null, type = "STANDBY", info = receiver.str("status"), reason = "not_streaming")
            }
            val lag = x.rows(
                """
                SELECT CASE WHEN pg_last_wal_receive_lsn() = pg_last_wal_replay_lsn() THEN 0
                            ELSE EXTRACT(EPOCH FROM now() - pg_last_xact_replay_timestamp())::bigint END AS lag,
                       pg_wal_lsn_diff(pg_last_wal_receive_lsn(), pg_last_wal_replay_lsn())::bigint AS bytes
                """,
            ).firstOrNull()
            val seconds = lag?.long("lag")
            lagSeverity(seconds)?.let { items += x.item(it, primary, schema = null, type = "STANDBY", value = seconds, limit = lag?.long("bytes"), reason = "lag") }
        }
        return items
    }

    private fun mysqlReplication(x: Ctx): List<Map<String, Any?>> {
        val rows = try {
            if (x.type == "mariadb") runCatching { x.rows("SHOW ALL SLAVES STATUS") }.getOrElse { x.rows("SHOW SLAVE STATUS") }
            else runCatching { x.rows("SHOW REPLICA STATUS") }.getOrElse { e ->
                if ((e as? SQLException)?.errorCode == 1227) throw e
                x.rows("SHOW SLAVE STATUS")
            }
        } catch (e: SQLException) {
            if (e.errorCode == 1227) {
                throw NotApplicable(
                    if (x.type == "mariadb") "Reading the replication status needs the SLAVE MONITOR privilege (REPLICATION CLIENT before 10.5)."
                    else "Reading the replication status needs the REPLICATION CLIENT privilege.",
                )
            }
            throw e
        }
        if (rows.isEmpty()) throw NotApplicable("This server is not a replica. Replication from this server is checked on its replicas.")
        val mysql = x.type == "mysql"
        return rows.mapNotNull { r ->
            fun v(vararg keys: String) = keys.firstNotNullOfOrNull { r.str(it)?.takeIf { s -> s.isNotEmpty() } }
            val io = v("replica_io_running", "slave_io_running")
            val sql = v("replica_sql_running", "slave_sql_running")
            val lag = v("seconds_behind_source", "seconds_behind_master")?.toLongOrNull()
            val channel = v("channel_name", "connection_name")
            val host = v("source_host", "master_host")
            val error = v("last_sql_error") ?: v("last_io_error")
            val name = channel ?: host ?: "replication"
            if (io != "Yes" || sql != "Yes") {
                val start = when {
                    mysql -> "START REPLICA" + (channel?.let { " FOR CHANNEL '${it.replace("'", "''")}'" } ?: "") + ";"
                    channel != null -> "START SLAVE '${channel.replace("'", "''")}';"
                    else -> "START SLAVE;"
                }
                x.item(ERROR, name, schema = null, type = "IO $io / SQL $sql", value = lag, related = host, info = error, reason = "stopped",
                       fix = if (error == null) start else null)
            } else {
                val severity = lagSeverity(lag) ?: return@mapNotNull null
                x.item(severity, name, schema = null, type = "IO $io / SQL $sql", value = lag, related = host, reason = "lag")
            }
        }
    }

    private fun xidWraparound(x: Ctx): List<Map<String, Any?>> {
        if (!x.postgres) throw NotApplicable("Only PostgreSQL transaction IDs wrap around and need freezing.")
        val limit = 2147483648.0 // 2^31: 여기서 한 바퀴 돈다
        fun setting(name: String, default: Double) =
            runCatching { Monitor.scalar(x.c, "SELECT current_setting('$name')") }.getOrNull()?.toDoubleOrNull() ?: default
        // 경고: 25% 또는 autovacuum이 얼려야 할 나이 + 10%p, 오류: 50% 또는 경고 + 15%p (95%까지)
        fun thresholds(freeze: Double): Pair<Double, Double> {
            val warning = maxOf(25.0, freeze * 100 / limit + 10).coerceAtMost(90.0)
            return warning to maxOf(50.0, warning + 15).coerceAtMost(95.0)
        }
        val xid = thresholds(setting("autovacuum_freeze_max_age", 2e8))
        val mxid = thresholds(setting("autovacuum_multixact_freeze_max_age", 4e8))
        val items = ArrayList<Map<String, Any?>>()
        fun check(obj: String, type: String, age: Long?, kind: String, table: Boolean) {
            val percent = (age ?: return) * 100 / limit
            val (warning, error) = if (kind == "xid") xid else mxid
            val severity = severityOf(percent, warning, error) ?: return
            items += x.item(
                severity, obj, schema = if (table) x.schema else null, type = type, value = age, limit = limit.toLong(), percent = percent,
                reason = kind, fix = if (table) "VACUUM (FREEZE, VERBOSE) ${x.qualified(obj)};" else null,
            )
        }
        val databases = runCatching {
            x.rows("SELECT datname, age(datfrozenxid)::bigint AS xid_age, mxid_age(datminmxid)::bigint AS mxid_age FROM pg_database WHERE datallowconn")
        }.getOrElse { x.rows("SELECT datname, age(datfrozenxid)::bigint AS xid_age, NULL::bigint AS mxid_age FROM pg_database WHERE datallowconn") }
        for (d in databases) {
            check(d.str("datname").orEmpty(), "DATABASE", d.long("xid_age"), "xid", false)
            check(d.str("datname").orEmpty(), "DATABASE", d.long("mxid_age"), "mxid", false)
        }
        val tables = x.rows(
            """
            SELECT c.relname, GREATEST(age(c.relfrozenxid), COALESCE(age(t.relfrozenxid), 0))::bigint AS xid_age,
                   GREATEST(mxid_age(c.relminmxid), COALESCE(mxid_age(t.relminmxid), 0))::bigint AS mxid_age
              FROM pg_class c
              JOIN pg_namespace n ON n.oid = c.relnamespace
              LEFT JOIN pg_class t ON t.oid = c.reltoastrelid
             WHERE n.nspname = ? AND c.relkind IN ('r', 'm')
            """,
            x.schema,
        )
        for (t in tables) {
            check(t.str("relname").orEmpty(), "TABLE", t.long("xid_age"), "xid", true)
            check(t.str("relname").orEmpty(), "TABLE", t.long("mxid_age"), "mxid", true)
        }
        return items
    }
}
