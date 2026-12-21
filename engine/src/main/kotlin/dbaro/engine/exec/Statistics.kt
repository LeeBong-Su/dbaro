package dbaro.engine.exec

import java.sql.Connection
import java.sql.SQLException

/**
 * 통계 정보: 한 스키마의 테이블 통계(행 수, 마지막으로 모은 때, 오래된 통계)와 한 테이블의 인덱스·컬럼·파티션 통계.
 * 통계를 모으는 문장(DBMS_STATS, ANALYZE)은 앱이 만든다.
 *
 * 테이블마다 `name`, `rows`(통계의 행 수), `blocks`, `bytes`, `lastAnalyzed`, `modifications`(그 뒤 바뀐 행),
 * `changedPercent`, `stale`(오래됨), `staleReason`(never·modified·flag), `locked`, `partitioned`, `partitions`, `stalePartitions`.
 *
 * - Oracle·Tibero: DBA_(못 읽으면 ALL_)TAB_STATISTICS·TAB_MODIFICATIONS·IND_STATISTICS·TAB_COL_STATISTICS.
 *   STALE_STATS가 그대로 오래됨 표시다. 바뀐 행 수는 메모리에서 15분쯤마다 내려 쓰므로 먼저 FLUSH_DATABASE_MONITORING_INFO를
 *   해 본다(ANALYZE ANY 권한). *_TAB_STATISTICS가 없으면(Tibero) *_TABLES·*_INDEXES·*_TAB_COLUMNS의 통계 컬럼.
 * - PostgreSQL: pg_class(reltuples), pg_stat_all_tables(n_mod_since_analyze, 마지막 ANALYZE·자동 ANALYZE),
 *   오래됨은 autovacuum이 ANALYZE를 하는 기준(autovacuum_analyze_threshold + scale_factor × 행 수, 테이블 설정 우선)을 넘었을 때.
 *   분할 테이블(부모)은 autovacuum이 ANALYZE하지 않아 한 번도 모으지 않았으면 오래됨.
 * - MySQL·MariaDB: information_schema.TABLES·STATISTICS, 읽을 수 있으면 mysql.innodb_table_stats(마지막으로 모은 때)·
 *   INNODB_TABLESTATS(바뀐 행)·COLUMN_STATISTICS(MySQL 히스토그램)·mysql.column_stats(MariaDB).
 */
internal object Statistics {
    private const val STALE_PERCENT = 10.0 // Oracle 기본 STALE_PERCENT, InnoDB 자동 다시 계산 기준

    private fun oracleFamily(type: String) = type == "oracle" || type == "tibero"

    fun tables(type: String, c: Connection, schema: String): Map<String, Any?> {
        val notes = ArrayList<String>()
        val result = when {
            oracleFamily(type) -> oracleTables(c, schema, notes)
            type == "postgres" -> postgresTables(c, schema, notes)
            type == "mysql" || type == "mariadb" -> mysqlTables(type, c, schema, notes)
            else -> throw SQLException("Statistics are not supported for $type.")
        }
        return result + ("notes" to notes)
    }

    fun details(type: String, c: Connection, schema: String, table: String): Map<String, Any?> {
        val notes = ArrayList<String>()
        val result = when {
            oracleFamily(type) -> oracleDetails(c, schema, table, notes)
            type == "postgres" -> postgresDetails(c, schema, table, notes)
            type == "mysql" || type == "mariadb" -> mysqlDetails(type, c, schema, table, notes)
            else -> throw SQLException("Statistics are not supported for $type.")
        }
        return result + ("notes" to notes)
    }

    private fun long(v: Any?): Long? = when (v) {
        null -> null
        is Number -> v.toLong()
        else -> v.toString().toBigDecimalOrNull()?.toLong()
    }

    private fun double(v: Any?): Double? = when (v) {
        null -> null
        is Number -> v.toDouble()
        else -> v.toString().toDoubleOrNull()
    }

    private fun percent(modifications: Long?, rows: Long?): Double? {
        if (modifications == null || rows == null) return null
        if (rows <= 0) return if (modifications > 0) 100.0 else 0.0
        return Math.round(modifications * 1000.0 / rows) / 10.0
    }

    // ---------------------------------------------------------------------
    // Oracle·Tibero

    private fun dictionary(c: Connection): String =
        if (runCatching { Monitor.rows(c, "SELECT 1 FROM dba_tab_statistics WHERE 1 = 0") }.isSuccess) "dba"
        else if (runCatching { Monitor.rows(c, "SELECT 1 FROM all_tab_statistics WHERE 1 = 0") }.isSuccess) "all"
        else if (runCatching { Monitor.rows(c, "SELECT 1 FROM dba_tables WHERE 1 = 0") }.isSuccess) "dba-tables"
        else "all-tables"

    private fun oracleTables(c: Connection, schema: String, notes: MutableList<String>): Map<String, Any?> {
        // 바뀐 행 수를 지금 것으로 (권한이 없으면 15분쯤 늦을 수 있다)
        val flushed = runCatching { c.createStatement().use { it.execute("BEGIN DBMS_STATS.FLUSH_DATABASE_MONITORING_INFO; END;") } }.isSuccess
        if (!flushed) notes.add("Changed rows can be up to 15 minutes behind: flushing the monitoring info needs the ANALYZE ANY privilege.")
        val dict = dictionary(c)
        val prefix = if (dict.startsWith("dba")) "dba" else "all"
        val sizes = runCatching {
            val view = if (prefix == "dba") "dba_segments WHERE owner = ? AND" else "user_segments WHERE ? = USER AND"
            Monitor.rows(c, "SELECT segment_name, SUM(bytes) AS bytes FROM $view segment_type LIKE 'TABLE%' GROUP BY segment_name", schema)
                .associate { it["segment_name"].toString() to long(it["bytes"]) }
        }.getOrDefault(emptyMap())
        val modifications = runCatching {
            Monitor.rows(
                c,
                """
                SELECT table_name, SUM(inserts + updates + deletes) AS changes, MAX(truncated) AS truncated,
                       TO_CHAR(MAX(timestamp), 'YYYY-MM-DD HH24:MI:SS') AS changed_at
                FROM ${prefix}_tab_modifications WHERE table_owner = ? AND partition_name IS NULL GROUP BY table_name
                """,
                schema,
            ).associateBy { it["table_name"].toString() }
        }.getOrDefault(emptyMap())
        val tables = ArrayList<Map<String, Any?>>()
        if (dict == "dba" || dict == "all") {
            val partitions = Monitor.rows(
                c,
                """
                SELECT table_name, COUNT(*) AS partitions, SUM(CASE WHEN stale_stats = 'YES' OR last_analyzed IS NULL THEN 1 ELSE 0 END) AS stale
                FROM ${prefix}_tab_statistics WHERE owner = ? AND object_type = 'PARTITION' GROUP BY table_name
                """,
                schema,
            ).associateBy { it["table_name"].toString() }
            for (r in Monitor.rows(
                c,
                """
                SELECT s.table_name, s.num_rows, s.blocks, s.avg_row_len, s.sample_size, s.stale_stats, s.stattype_locked,
                       TO_CHAR(s.last_analyzed, 'YYYY-MM-DD HH24:MI:SS') AS last_analyzed, t.temporary, t.partitioned
                FROM ${prefix}_tab_statistics s
                JOIN ${prefix}_tables t ON t.owner = s.owner AND t.table_name = s.table_name
                WHERE s.owner = ? AND s.object_type = 'TABLE' AND s.table_name NOT LIKE 'BIN$%'
                  AND NVL(t.iot_type, 'X') <> 'IOT_OVERFLOW' AND NVL(t.nested, 'NO') = 'NO'
                ORDER BY s.table_name
                """,
                schema,
            )) {
                val name = r["table_name"].toString()
                val p = partitions[name]
                tables.add(oracleTable(r, modifications[name], sizes[name], long(p?.get("partitions")), long(p?.get("stale"))))
            }
        } else {
            notes.add("Partition statistics and stale flags are not shown: *_TAB_STATISTICS could not be read.")
            for (r in Monitor.rows(
                c,
                """
                SELECT table_name, num_rows, blocks, avg_row_len, sample_size, TO_CHAR(last_analyzed, 'YYYY-MM-DD HH24:MI:SS') AS last_analyzed,
                       temporary, partitioned
                FROM ${prefix}_tables WHERE owner = ? AND table_name NOT LIKE 'BIN$%' ORDER BY table_name
                """,
                schema,
            )) {
                val name = r["table_name"].toString()
                tables.add(oracleTable(r, modifications[name], sizes[name], null, null))
            }
        }
        return mapOf("tables" to tables, "dictionary" to prefix.uppercase(), "monitoringFlushed" to flushed)
    }

    private fun oracleTable(r: Map<String, Any?>, m: Map<String, Any?>?, bytes: Long?, partitions: Long?, stalePartitions: Long?): Map<String, Any?> {
        val rows = long(r["num_rows"])
        val analyzed = r["last_analyzed"]?.toString()
        val changes = long(m?.get("changes"))
        val changed = percent(changes, rows)
        val flag = r["stale_stats"]?.toString()
        val temporary = r["temporary"]?.toString() == "Y"
        val (stale, reason) = when {
            temporary -> false to null // 임시 테이블은 세션마다 다르다
            analyzed == null -> true to "never"
            flag == "YES" -> true to "flag"
            m?.get("truncated")?.toString() == "YES" -> true to "truncated"
            flag == null && changed != null && changed > STALE_PERCENT -> true to "modified"
            else -> false to null
        }
        return mapOf(
            "name" to r["table_name"],
            "rows" to rows,
            "blocks" to long(r["blocks"]),
            "bytes" to bytes,
            "avgRowLength" to long(r["avg_row_len"]),
            "sampleSize" to long(r["sample_size"]),
            "lastAnalyzed" to analyzed,
            "modifications" to changes,
            "changedPercent" to changed,
            "changedAt" to m?.get("changed_at"),
            "stale" to stale,
            "staleReason" to reason,
            "locked" to (r["stattype_locked"] != null),
            "temporary" to temporary,
            "partitioned" to (r["partitioned"]?.toString() == "YES"),
            "partitions" to partitions,
            "stalePartitions" to stalePartitions,
        )
    }

    private fun oracleDetails(c: Connection, schema: String, table: String, notes: MutableList<String>): Map<String, Any?> {
        val dict = dictionary(c)
        val prefix = if (dict.startsWith("dba")) "dba" else "all"
        val full = dict == "dba" || dict == "all"
        val indexes = if (full) Monitor.rows(
            c,
            """
            SELECT s.index_name, s.num_rows, s.distinct_keys, s.leaf_blocks, s.blevel, s.clustering_factor, s.sample_size,
                   s.stale_stats, s.stattype_locked, TO_CHAR(s.last_analyzed, 'YYYY-MM-DD HH24:MI:SS') AS last_analyzed, i.uniqueness, i.index_type
            FROM ${prefix}_ind_statistics s JOIN ${prefix}_indexes i ON i.owner = s.owner AND i.index_name = s.index_name
            WHERE s.table_owner = ? AND s.table_name = ? AND s.object_type = 'INDEX'
            ORDER BY s.index_name
            """,
            schema, table,
        ) else Monitor.rows(
            c,
            """
            SELECT index_name, num_rows, distinct_keys, leaf_blocks, blevel, clustering_factor, sample_size, uniqueness, index_type,
                   TO_CHAR(last_analyzed, 'YYYY-MM-DD HH24:MI:SS') AS last_analyzed
            FROM ${prefix}_indexes WHERE table_owner = ? AND table_name = ? ORDER BY index_name
            """,
            schema, table,
        )
        val columns = Monitor.rows(
            c,
            """
            SELECT column_name, data_type, num_distinct, num_nulls, density, num_buckets, histogram, avg_col_len, sample_size,
                   TO_CHAR(last_analyzed, 'YYYY-MM-DD HH24:MI:SS') AS last_analyzed
            FROM ${prefix}_tab_columns WHERE owner = ? AND table_name = ? ORDER BY column_id
            """,
            schema, table,
        )
        val partitions = if (full) Monitor.rows(
            c,
            """
            SELECT partition_name, subpartition_name, object_type, num_rows, blocks, sample_size, stale_stats, stattype_locked,
                   TO_CHAR(last_analyzed, 'YYYY-MM-DD HH24:MI:SS') AS last_analyzed, partition_position
            FROM ${prefix}_tab_statistics WHERE owner = ? AND table_name = ? AND object_type IN ('PARTITION', 'SUBPARTITION')
            ORDER BY partition_position, subpartition_position
            """,
            schema, table,
        ) else emptyList()
        if (!full) notes.add("Partition statistics are not shown: *_TAB_STATISTICS could not be read.")
        return mapOf(
            "indexes" to indexes.map { r ->
                mapOf(
                    "name" to r["index_name"],
                    "unique" to (r["uniqueness"]?.toString() == "UNIQUE"),
                    "indexType" to r["index_type"],
                    "rows" to long(r["num_rows"]),
                    "distinctKeys" to long(r["distinct_keys"]),
                    "leafBlocks" to long(r["leaf_blocks"]),
                    "levels" to long(r["blevel"]),
                    "clusteringFactor" to long(r["clustering_factor"]),
                    "sampleSize" to long(r["sample_size"]),
                    "lastAnalyzed" to r["last_analyzed"],
                    "stale" to (r["last_analyzed"] == null || r["stale_stats"]?.toString() == "YES"),
                    "locked" to (r["stattype_locked"] != null),
                )
            },
            "columns" to columns.map { r ->
                mapOf(
                    "name" to r["column_name"],
                    "dataType" to r["data_type"],
                    "distinct" to long(r["num_distinct"]),
                    "nulls" to long(r["num_nulls"]),
                    "density" to double(r["density"]),
                    "buckets" to long(r["num_buckets"]),
                    "histogram" to r["histogram"]?.toString()?.takeUnless { it == "NONE" },
                    "avgLength" to long(r["avg_col_len"]),
                    "sampleSize" to long(r["sample_size"]),
                    "lastAnalyzed" to r["last_analyzed"],
                )
            },
            "partitions" to partitions.map { r ->
                mapOf(
                    "name" to (r["subpartition_name"] ?: r["partition_name"]),
                    "parent" to (if (r["subpartition_name"] != null) r["partition_name"] else null),
                    "kind" to r["object_type"],
                    "rows" to long(r["num_rows"]),
                    "blocks" to long(r["blocks"]),
                    "sampleSize" to long(r["sample_size"]),
                    "lastAnalyzed" to r["last_analyzed"],
                    "stale" to (r["last_analyzed"] == null || r["stale_stats"]?.toString() == "YES"),
                    "locked" to (r["stattype_locked"] != null),
                )
            },
        )
    }

    // ---------------------------------------------------------------------
    // PostgreSQL

    private fun postgresTables(c: Connection, schema: String, notes: MutableList<String>): Map<String, Any?> {
        val major = c.metaData.databaseMajorVersion
        val settings = Monitor.rows(c, "SELECT name, setting FROM pg_settings WHERE name IN ('autovacuum', 'autovacuum_analyze_threshold', 'autovacuum_analyze_scale_factor', 'track_counts')")
            .associate { it["name"].toString() to it["setting"]?.toString() }
        val threshold = settings["autovacuum_analyze_threshold"]?.toLongOrNull() ?: 50L
        val scale = settings["autovacuum_analyze_scale_factor"]?.toDoubleOrNull() ?: 0.1
        if (settings["autovacuum"] == "off") notes.add("autovacuum is off: statistics are gathered only by ANALYZE.")
        if (settings["track_counts"] == "off") notes.add("track_counts is off: changed rows are not counted.")
        val kinds = if (major >= 10) "('r', 'p', 'm')" else "('r', 'm')"
        val modified = if (major > 9 || (major == 9 && c.metaData.databaseMinorVersion >= 4)) "s.n_mod_since_analyze" else "NULL::bigint"
        val partition = if (major >= 10) "c.relispartition" else "false"
        val rows = Monitor.rows(
            c,
            """
            SELECT c.relname, c.relkind, c.reltuples::bigint AS reltuples, c.relpages, $partition AS is_partition,
                   CASE WHEN c.relkind = 'p' THEN NULL ELSE pg_total_relation_size(c.oid) END AS bytes,
                   CASE WHEN c.relkind = 'p' THEN 0 ELSE pg_relation_size(c.oid) END AS heap_bytes,
                   s.n_live_tup, s.n_dead_tup, $modified AS n_mod_since_analyze,
                   to_char(s.last_analyze, 'YYYY-MM-DD HH24:MI:SS') AS last_analyze,
                   to_char(s.last_autoanalyze, 'YYYY-MM-DD HH24:MI:SS') AS last_autoanalyze,
                   to_char(GREATEST(s.last_vacuum, s.last_autovacuum), 'YYYY-MM-DD HH24:MI:SS') AS last_vacuum,
                   array_to_string(c.reloptions, ',') AS reloptions,
                   (SELECT count(*) FROM pg_inherits i WHERE i.inhparent = c.oid) AS partitions
            FROM pg_class c
            JOIN pg_namespace n ON n.oid = c.relnamespace
            LEFT JOIN pg_stat_all_tables s ON s.relid = c.oid
            WHERE n.nspname = ? AND c.relkind IN $kinds
            ORDER BY c.relname
            """,
            schema,
        )
        val tables = rows.map { r ->
            val options = r["reloptions"]?.toString().orEmpty().split(',').mapNotNull { o ->
                o.split('=', limit = 2).takeIf { it.size == 2 }?.let { it[0] to it[1] }
            }.toMap()
            val partitioned = r["relkind"] == "p"
            val reltuples = long(r["reltuples"])
            val estimate = reltuples?.takeIf { it >= 0 } // 14+: -1 = 한 번도 모으지 않음
            val analyze = r["last_analyze"]?.toString()
            val auto = r["last_autoanalyze"]?.toString()
            val last = listOfNotNull(analyze, auto).maxOrNull()
            val changes = long(r["n_mod_since_analyze"])
            val limit = (options["autovacuum_analyze_threshold"]?.toLongOrNull() ?: threshold) +
                (options["autovacuum_analyze_scale_factor"]?.toDoubleOrNull() ?: scale) * (estimate ?: 0L)
            val live = long(r["n_live_tup"])
            val (stale, reason) = when {
                // 행 수는 통계 수집기가 늦게 알릴 수 있어 데이터 페이지가 있는지도 본다
                last == null && (partitioned || (live ?: estimate ?: 0L) > 0 || (changes ?: 0L) > 0 || (long(r["heap_bytes"]) ?: 0L) > 0) -> true to "never"
                changes != null && changes > limit -> true to "modified"
                else -> false to null
            }
            mapOf(
                "name" to r["relname"],
                "kind" to when (r["relkind"]) { "p" -> "partitioned"; "m" -> "materialized view"; else -> "table" },
                "rows" to estimate,
                "liveRows" to live,
                "deadRows" to long(r["n_dead_tup"]),
                "blocks" to long(r["relpages"]),
                "bytes" to long(r["bytes"]),
                "lastAnalyzed" to last,
                "lastManual" to analyze,
                "lastAuto" to auto,
                "lastVacuum" to r["last_vacuum"],
                "modifications" to changes,
                "changedPercent" to percent(changes, estimate ?: live),
                "analyzeThreshold" to limit.toLong(),
                "stale" to stale,
                "staleReason" to reason,
                "locked" to false,
                "partitioned" to partitioned,
                "partition" to (r["is_partition"] == true),
                "partitions" to long(r["partitions"])?.takeIf { partitioned },
            )
        }
        return mapOf("tables" to tables, "dictionary" to "pg_stat_all_tables")
    }

    private fun postgresDetails(c: Connection, schema: String, table: String, notes: MutableList<String>): Map<String, Any?> {
        val indexes = Monitor.rows(
            c,
            """
            SELECT i.relname, x.indisunique, x.indisprimary, i.reltuples::bigint AS reltuples, i.relpages, pg_relation_size(i.oid) AS bytes,
                   s.idx_scan, s.idx_tup_read, s.idx_tup_fetch, am.amname
            FROM pg_index x
            JOIN pg_class t ON t.oid = x.indrelid
            JOIN pg_namespace n ON n.oid = t.relnamespace
            JOIN pg_class i ON i.oid = x.indexrelid
            LEFT JOIN pg_am am ON am.oid = i.relam
            LEFT JOIN pg_stat_all_indexes s ON s.indexrelid = i.oid
            WHERE n.nspname = ? AND t.relname = ?
            ORDER BY i.relname
            """,
            schema, table,
        )
        val rows = long(Monitor.rows(c, "SELECT c.reltuples::bigint AS r FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace WHERE n.nspname = ? AND c.relname = ?", schema, table)
            .firstOrNull()?.get("r"))?.takeIf { it >= 0 }
        val columns = Monitor.rows(
            c,
            """
            SELECT a.attname, format_type(a.atttypid, a.atttypmod) AS data_type, s.null_frac, s.avg_width, s.n_distinct, s.correlation,
                   s.most_common_vals IS NOT NULL AS has_mcv, s.histogram_bounds IS NOT NULL AS has_histogram,
                   COALESCE(array_length(s.histogram_bounds::text::text[], 1), 0) AS buckets, s.attname IS NOT NULL AS has_stats
            FROM pg_attribute a
            JOIN pg_class t ON t.oid = a.attrelid
            JOIN pg_namespace n ON n.oid = t.relnamespace
            LEFT JOIN pg_stats s ON s.schemaname = n.nspname AND s.tablename = t.relname AND s.attname = a.attname AND NOT s.inherited
            WHERE n.nspname = ? AND t.relname = ? AND a.attnum > 0 AND NOT a.attisdropped
            ORDER BY a.attnum
            """,
            schema, table,
        )
        if (columns.isNotEmpty() && columns.none { it["has_stats"] == true })
            notes.add("No column statistics: the table was never analyzed, or you cannot read its columns (pg_stats shows only those you can SELECT).")
        return mapOf(
            "indexes" to indexes.map { r ->
                mapOf(
                    "name" to r["relname"],
                    "unique" to (r["indisunique"] == true),
                    "primary" to (r["indisprimary"] == true),
                    "indexType" to r["amname"],
                    "rows" to long(r["reltuples"])?.takeIf { it >= 0 },
                    "leafBlocks" to long(r["relpages"]),
                    "bytes" to long(r["bytes"]),
                    "scans" to long(r["idx_scan"]),
                    "tuplesRead" to long(r["idx_tup_read"]),
                    "tuplesFetched" to long(r["idx_tup_fetch"]),
                )
            },
            "columns" to columns.map { r ->
                val nd = double(r["n_distinct"])
                val nullFrac = double(r["null_frac"])
                mapOf(
                    "name" to r["attname"],
                    "dataType" to r["data_type"],
                    // n_distinct < 0: 행 수에 대한 비율
                    "distinct" to nd?.let { if (it < 0) rows?.let { n -> Math.round(-it * n) } else Math.round(it) },
                    "distinctRatio" to nd?.takeIf { it < 0 }?.let { -it },
                    "nulls" to nullFrac?.let { f -> rows?.let { n -> Math.round(f * n) } },
                    "nullFraction" to nullFrac,
                    "avgLength" to long(r["avg_width"]),
                    "correlation" to double(r["correlation"]),
                    "histogram" to when {
                        r["has_histogram"] == true && r["has_mcv"] == true -> "MCV + HISTOGRAM"
                        r["has_histogram"] == true -> "HISTOGRAM"
                        r["has_mcv"] == true -> "MCV"
                        else -> null
                    },
                    "buckets" to long(r["buckets"])?.takeIf { it > 0 },
                    "analyzed" to (r["has_stats"] == true),
                )
            },
            "partitions" to emptyList<Any>(),
        )
    }

    // ---------------------------------------------------------------------
    // MySQL·MariaDB

    private fun mysqlTables(type: String, c: Connection, schema: String, notes: MutableList<String>): Map<String, Any?> {
        // MySQL 8은 information_schema.TABLES의 통계를 하루까지 캐시한다: 이 세션에서는 바로 읽게
        if (type == "mysql") runCatching { c.createStatement().use { it.execute("SET SESSION information_schema_stats_expiry = 0") } }
        val rows = Monitor.rows(
            c,
            """
            SELECT table_name, engine, table_rows, avg_row_length, data_length, index_length, data_free, create_options,
                   DATE_FORMAT(update_time, '%Y-%m-%d %H:%i:%s') AS update_time
            FROM information_schema.tables WHERE table_schema = ? AND table_type = 'BASE TABLE' ORDER BY table_name
            """,
            schema,
        )
        val stats = runCatching {
            Monitor.rows(
                c,
                "SELECT table_name, n_rows, DATE_FORMAT(last_update, '%Y-%m-%d %H:%i:%s') AS last_update FROM mysql.innodb_table_stats WHERE database_name = ?",
                schema,
            ).associateBy { it["table_name"].toString() }
        }.getOrNull()
        if (stats == null) notes.add("When statistics were last gathered is not known: mysql.innodb_table_stats could not be read.")
        val view = if (type == "mysql") "innodb_tablestats" else "innodb_sys_tablestats"
        val counters = runCatching {
            Monitor.rows(c, "SELECT name, num_rows, modified_counter FROM information_schema.$view WHERE name LIKE ?", "$schema/%")
                .associateBy { it["name"].toString().substringAfter('/') }
        }.getOrNull()
        if (counters == null) notes.add("Changed rows are not known: information_schema.${view.uppercase()} needs the PROCESS privilege.")
        if (type == "mysql") notes.add("Row counts of InnoDB tables are estimates.")
        val tables = rows.map { r ->
            val name = r["table_name"].toString()
            val s = stats?.get(name)
            val counter = counters?.get(name)
            val estimate = long(s?.get("n_rows")) ?: long(r["table_rows"])
            val changes = long(counter?.get("modified_counter"))
            val changed = percent(changes, long(counter?.get("num_rows")) ?: estimate)
            val innodb = r["engine"]?.toString().equals("InnoDB", true)
            val analyzed = s?.get("last_update")?.toString()
            val (stale, reason) = when {
                innodb && stats != null && s == null && (estimate ?: 0L) > 0 -> true to "never"
                changed != null && changed > STALE_PERCENT -> true to "modified"
                else -> false to null
            }
            mapOf(
                "name" to name,
                "engine" to r["engine"],
                "rows" to estimate,
                "bytes" to ((long(r["data_length"]) ?: 0L) + (long(r["index_length"]) ?: 0L)),
                "avgRowLength" to long(r["avg_row_length"]),
                "lastAnalyzed" to analyzed,
                "lastChanged" to r["update_time"],
                "modifications" to changes,
                "changedPercent" to changed,
                "stale" to stale,
                "staleReason" to reason,
                "locked" to false,
                "persistent" to r["create_options"]?.toString()?.let { o ->
                    when {
                        o.contains("stats_persistent=0", true) -> false
                        o.contains("stats_persistent=1", true) -> true
                        else -> null
                    }
                },
                "partitioned" to (r["create_options"]?.toString()?.contains("partitioned", true) == true),
            )
        }
        return mapOf("tables" to tables, "dictionary" to if (stats != null) "mysql.innodb_table_stats" else "information_schema.tables")
    }

    private fun mysqlDetails(type: String, c: Connection, schema: String, table: String, notes: MutableList<String>): Map<String, Any?> {
        if (type == "mysql") runCatching { c.createStatement().use { it.execute("SET SESSION information_schema_stats_expiry = 0") } }
        val parts = Monitor.rows(
            c,
            """
            SELECT index_name, seq_in_index, column_name, cardinality, non_unique, index_type
            FROM information_schema.statistics WHERE table_schema = ? AND table_name = ? ORDER BY index_name, seq_in_index
            """,
            schema, table,
        )
        val innodb = runCatching {
            Monitor.rows(
                c,
                """
                SELECT index_name, stat_name, stat_value, sample_size, DATE_FORMAT(last_update, '%Y-%m-%d %H:%i:%s') AS last_update
                FROM mysql.innodb_index_stats WHERE database_name = ? AND table_name = ?
                """,
                schema, table,
            ).groupBy { it["index_name"].toString() }
        }.getOrNull()
        val indexes = parts.groupBy { it["index_name"].toString() }.map { (name, cols) ->
            val stats = innodb?.get(name).orEmpty()
            fun stat(key: String) = long(stats.firstOrNull { it["stat_name"] == key }?.get("stat_value"))
            mapOf(
                "name" to name,
                "unique" to (long(cols.first()["non_unique"]) == 0L),
                "primary" to (name == "PRIMARY"),
                "indexType" to cols.first()["index_type"],
                "columns" to cols.joinToString(", ") { it["column_name"]?.toString() ?: "(expression)" },
                "distinctKeys" to long(cols.last()["cardinality"]),
                "leafBlocks" to stat("n_leaf_pages"),
                "pages" to stat("size"),
                "sampleSize" to long(stats.firstOrNull()?.get("sample_size")),
                "lastAnalyzed" to stats.firstOrNull()?.get("last_update"),
            )
        }
        val columns = Monitor.rows(
            c,
            "SELECT column_name, column_type FROM information_schema.columns WHERE table_schema = ? AND table_name = ? ORDER BY ordinal_position",
            schema, table,
        )
        val histograms: Map<String, Map<String, Any?>> = if (type == "mysql") runCatching {
            Monitor.rows(
                c,
                """
                SELECT column_name, histogram->>'$."histogram-type"' AS htype, histogram->>'$."number-of-buckets-specified"' AS buckets,
                       histogram->>'$."last-updated"' AS updated, histogram->>'$."null-values"' AS nulls
                FROM information_schema.column_statistics WHERE schema_name = ? AND table_name = ?
                """,
                schema, table,
            ).associateBy { it["column_name"].toString() }
        }.getOrDefault(emptyMap()) else runCatching {
            Monitor.rows(
                c,
                "SELECT column_name, hist_type AS htype, hist_size AS buckets, nulls_ratio AS nulls, avg_frequency, avg_length FROM mysql.column_stats WHERE db_name = ? AND table_name = ?",
                schema, table,
            ).associateBy { it["column_name"].toString() }
        }.getOrElse {
            notes.add("Column statistics are not shown: mysql.column_stats could not be read.")
            emptyMap()
        }
        return mapOf(
            "indexes" to indexes,
            "columns" to columns.map { r ->
                val h = histograms[r["column_name"].toString()]
                mapOf(
                    "name" to r["column_name"],
                    "dataType" to r["column_type"],
                    "histogram" to h?.get("htype")?.toString()?.uppercase(),
                    "buckets" to long(h?.get("buckets")),
                    "nullFraction" to double(h?.get("nulls")),
                    "avgLength" to double(h?.get("avg_length"))?.let { Math.round(it) },
                    "lastAnalyzed" to h?.get("updated")?.toString()?.take(19),
                    "analyzed" to (h != null),
                )
            },
            "partitions" to emptyList<Any>(),
        )
    }
}
