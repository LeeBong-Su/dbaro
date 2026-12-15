package dbaro.engine.exec

import dbaro.engine.exec.SqlText.Family
import java.sql.Connection
import java.sql.SQLException
import java.sql.Statement

/**
 * 스키마 비교용 스냅샷: 스키마 하나의 테이블(컬럼·키·CHECK·인덱스·코멘트·파티션 키), 뷰, 시퀀스, 루틴, 트리거.
 *
 * 리버스 엔지니어링([Reverse])처럼 스키마 단위 시스템 뷰를 종류마다 한 번씩 읽는다 (객체마다 묻지 않는다).
 * 비교에 필요한 것을 더 읽는다: FK 규칙·DEFERRABLE, CHECK 식, 인덱스 식·DESC·종류, identity·생성 컬럼, 콜레이션.
 * 저장소 절(TABLESPACE, STORAGE, PCTFREE …), 통계, 권한, 시노님, 파티션 목록은 읽지 않는다.
 * - Oracle·Tibero: ALL_TABLES·ALL_TAB_COLS·ALL_CONSTRAINTS·ALL_INDEXES·ALL_SEQUENCES·ALL_VIEWS·ALL_MVIEWS·ALL_SOURCE·ALL_TRIGGERS
 *   (Tibero처럼 없는 컬럼·뷰는 기본 컬럼으로 다시 읽는다)
 * - PostgreSQL: pg_catalog (search_path를 잠시 pg_catalog로 두어 pg_get_*def가 이름을 모두 스키마로 한정하게 한다)
 * - MySQL·MariaDB: information_schema, 루틴은 SHOW CREATE
 */
internal object SchemaModel {
    const val MAX_OBJECTS = 3_000

    class Column(
        val name: String,
        val position: Int,
        val type: String,
        val nullable: Boolean,
        val default: String?,
        /** ALWAYS, BY DEFAULT (identity), AUTO_INCREMENT (MySQL), SERIAL (PostgreSQL serial 컬럼) */
        val identity: String? = null,
        /** 생성 컬럼 식 */
        val generated: String? = null,
        /** VIRTUAL, STORED */
        val generatedKind: String? = null,
        /** MySQL: "문자셋 콜레이션", PostgreSQL: 타입 기본이 아닌 콜레이션 */
        val collation: String? = null,
        val comment: String? = null,
        /** MySQL ON UPDATE … */
        val onUpdate: String? = null,
    )

    class Constraint(
        val name: String,
        /** P(기본 키) U(고유 키) R(외래 키) C(CHECK) X(PostgreSQL 배제 제약) */
        val kind: Char,
        val columns: List<String>,
        val refSchema: String? = null,
        val refTable: String? = null,
        val refColumns: List<String> = emptyList(),
        val onDelete: String? = null,
        val onUpdate: String? = null,
        val deferrable: String? = null,
        val condition: String? = null,
        val enabled: Boolean = true,
        val systemName: Boolean = false,
        /** PostgreSQL pg_get_constraintdef */
        val definition: String? = null,
    )

    class Index(
        val name: String,
        val unique: Boolean,
        /** BITMAP, FUNCTION, DOMAIN (Oracle), 접근 방식(PostgreSQL), FULLTEXT·SPATIAL·HASH (MySQL) */
        val kind: String?,
        val columns: List<String>,
        /** LOCAL(Oracle 파티션), INVISIBLE(MySQL) … */
        val extra: String? = null,
        val systemName: Boolean = false,
        /** PostgreSQL pg_get_indexdef */
        val definition: String? = null,
    )

    class Table(val name: String, val comment: String?) {
        val columns = ArrayList<Column>()
        val constraints = ArrayList<Constraint>()
        val indexes = ArrayList<Index>()
        var partition: String? = null
        val options = LinkedHashMap<String, String>()
    }

    class View(
        val name: String,
        val materialized: Boolean,
        val definition: String,
        val comment: String?,
    ) {
        val columns = ArrayList<String>()
        val columnComments = LinkedHashMap<String, String>()
        val options = LinkedHashMap<String, String>()
    }

    class Sequence(
        val name: String,
        val type: String?,
        val increment: String,
        val min: String?,
        val max: String?,
        val cache: String?,
        val cycle: Boolean,
        val order: Boolean?,
        /** 새로 만들 때의 시작 값 (Oracle은 지금 값, 그 밖은 START) */
        val start: String?,
    )

    class Routine(
        /** FUNCTION, PROCEDURE, PACKAGE, TYPE */
        val kind: String,
        val name: String,
        /** 짝짓는 열쇠. PostgreSQL은 이름(인자 형식) (오버로드) */
        val key: String,
        val source: String,
        /** PACKAGE BODY, TYPE BODY */
        val body: String? = null,
        /** PostgreSQL 반환 형식 (바뀌면 OR REPLACE가 안 된다) */
        val result: String? = null,
        /** PostgreSQL 인자 형식 (DROP FUNCTION에 쓴다) */
        val arguments: String? = null,
    )

    class Trigger(
        val name: String,
        /** PostgreSQL 트리거 이름은 테이블마다라 "테이블.이름" */
        val key: String,
        val table: String?,
        val source: String,
        val enabled: Boolean,
    )

    class Snapshot(val type: String, val family: Family, val schema: String) {
        var product: String = ""
        var version: String = ""
        val tables = LinkedHashMap<String, Table>()
        val views = LinkedHashMap<String, View>()
        val sequences = LinkedHashMap<String, Sequence>()
        val routines = LinkedHashMap<String, Routine>()
        val triggers = LinkedHashMap<String, Trigger>()
        val notes = ArrayList<String>()
        var truncated = false

        /** 이름을 짝짓는 열쇠: MySQL은 서버마다 대소문자 규칙(lower_case_table_names)이 달라 소문자로 */
        fun key(name: String) = if (family == Family.MYSQL) name.lowercase() else name
    }

    class Request(
        val schema: String,
        /** TABLE, VIEW, SEQUENCE, ROUTINE, TRIGGER */
        val kinds: Set<String>,
        /** 빼는 이름 (LIKE 패턴, 대소문자 무시) */
        val exclude: List<String> = emptyList(),
        val cancelled: () -> Boolean = { false },
        /** 이 이름만 읽는다 (대소문자 무시, 데이터 비교). null이면 모두 */
        only: Collection<String>? = null,
        val track: (Statement?) -> Unit = {},
    ) {
        private val patterns = likePatterns(exclude)
        private val only = only?.map { it.lowercase() }?.toSet()

        fun keep(name: String) = (only == null || name.lowercase() in only) && patterns.none { it.matches(name) }
        fun wants(kind: String) = kind in kinds
    }

    /** LIKE 패턴 (`%`·`*` 아무 글자들, `_`·`?` 한 글자) → 정규식, 대소문자 무시 */
    fun likePatterns(likes: List<String>): List<Regex> = likes.map { it.trim() }.filter { it.isNotEmpty() }.map { like ->
        Regex(like.map { ch ->
            when (ch) {
                '%', '*' -> ".*"
                '_', '?' -> "."
                else -> Regex.escape(ch.toString())
            }
        }.joinToString(""), RegexOption.IGNORE_CASE)
    }

    class Cancelled : RuntimeException("Cancelled")

    fun read(type: String, c: Connection, request: Request): Snapshot {
        val family = SqlText.family(type)
            ?: throw SQLException("Schema compare supports Oracle, Tibero, PostgreSQL, MySQL and MariaDB.")
        val snapshot = Snapshot(type, family, request.schema)
        runCatching {
            snapshot.product = c.metaData.databaseProductName
            snapshot.version = c.metaData.databaseProductVersion.lineSequence().first()
        }
        val q = Query(c, request)
        when (family) {
            Family.ORACLE -> Oracle(q, snapshot, request).read()
            Family.POSTGRES -> Postgres(q, snapshot, request, c).read()
            Family.MYSQL -> MySql(q, snapshot, request).read()
        }
        return snapshot
    }

    // ---------------------------------------------------------------------
    // 조회 도우미

    class Query(private val c: Connection, private val request: Request) {
        fun check() {
            if (request.cancelled()) throw Cancelled()
        }

        fun rows(sql: String, vararg params: Any?): List<List<Any?>> {
            check()
            try {
                return c.prepareStatement(sql.trimIndent()).use { statement ->
                    statement.fetchSize = 1000
                    params.forEachIndexed { index, value -> statement.setObject(index + 1, value) }
                    request.track(statement)
                    try {
                        statement.executeQuery().use { rs ->
                            val count = rs.metaData.columnCount
                            val list = ArrayList<List<Any?>>()
                            while (rs.next()) list.add((1..count).map { value(rs.getObject(it)) })
                            list
                        }
                    } finally {
                        request.track(null)
                    }
                }
            } catch (e: SQLException) {
                if (request.cancelled()) throw Cancelled()
                throw e
            }
        }

        /** 컬럼 이름(대문자) → 값. 버전마다 컬럼이 다른 information_schema를 SELECT * 로 읽을 때 */
        fun records(sql: String, vararg params: Any?): List<Map<String, Any?>> {
            check()
            try {
                return c.prepareStatement(sql.trimIndent()).use { statement ->
                    statement.fetchSize = 1000
                    params.forEachIndexed { index, value -> statement.setObject(index + 1, value) }
                    request.track(statement)
                    try {
                        statement.executeQuery().use { rs ->
                            val meta = rs.metaData
                            val labels = (1..meta.columnCount).map { meta.getColumnLabel(it).uppercase() }
                            val list = ArrayList<Map<String, Any?>>()
                            while (rs.next()) list.add(labels.mapIndexed { i, label -> label to value(rs.getObject(i + 1)) }.toMap())
                            list
                        }
                    } finally {
                        request.track(null)
                    }
                }
            } catch (e: SQLException) {
                if (request.cancelled()) throw Cancelled()
                throw e
            }
        }

        /** 버전·제품에 따라 없을 수 있는 뷰·컬럼: 실패하면 null */
        fun optional(sql: String, vararg params: Any?): List<List<Any?>>? = try {
            rows(sql, *params)
        } catch (e: Cancelled) {
            throw e
        } catch (e: SQLException) {
            null
        }

        fun execute(sql: String) {
            c.createStatement().use { it.execute(sql) }
        }

        fun string(sql: String): String? = rows(sql).firstOrNull()?.firstOrNull()?.toString()

        private fun value(v: Any?): Any? = when (v) {
            null -> null
            is java.math.BigDecimal -> v.toPlainString()
            is java.sql.Clob -> v.getSubString(1, v.length().toInt())
            is java.sql.Array -> (v.array as Array<*>).map { it?.toString() }
            is Number -> v.toString()
            is Boolean -> v
            else -> v.toString()
        }
    }

    private fun str(v: Any?): String? = v?.toString()
    private fun text(v: Any?): String? = v?.toString()?.takeIf { it.isNotBlank() }

    // ---------------------------------------------------------------------
    // Oracle·Tibero

    private class Oracle(val q: Query, val s: Snapshot, val r: Request) {
        val owner = r.schema
        val d = '$'

        fun read() {
            val tables = s.tables
            if (r.wants("TABLE")) readTables()
            if (r.wants("VIEW")) readViews()
            // 컬럼은 테이블과 뷰(컬럼 목록)에 함께
            if (tables.isNotEmpty() || s.views.isNotEmpty()) readColumns()
            if (tables.isNotEmpty()) {
                readConstraints()
                readIndexes()
                readPartitions()
            }
            if (r.wants("SEQUENCE")) readSequences()
            if (r.wants("ROUTINE") || r.wants("TRIGGER")) readSource()
        }

        fun readTables() {
            val rows = q.optional(
                """
                SELECT t.table_name, t.temporary, t.duration, t.iot_type, cm.comments
                  FROM all_tables t
                  LEFT JOIN all_tab_comments cm ON cm.owner = t.owner AND cm.table_name = t.table_name
                 WHERE t.owner = ? AND t.table_name NOT LIKE 'BIN$d%' AND t.nested = 'NO' AND t.secondary = 'N' AND t.iot_name IS NULL
                   AND NOT EXISTS (SELECT 1 FROM all_mviews m WHERE m.owner = t.owner AND m.mview_name = t.table_name)
                """,
                owner,
            ) ?: q.rows(
                """
                SELECT t.table_name, NULL, NULL, NULL, cm.comments
                  FROM all_tables t
                  LEFT JOIN all_tab_comments cm ON cm.owner = t.owner AND cm.table_name = t.table_name
                 WHERE t.owner = ? AND t.table_name NOT LIKE 'BIN$d%'
                """,
                owner,
            )
            for (row in rows.sortedBy { str(it[0]) }) {
                val name = str(row[0]) ?: continue
                // 구체화 뷰 로그 등 Oracle이 만든 테이블
                if (name.startsWith("MLOG${d}_") || name.startsWith("RUPD${d}_") || !r.keep(name)) continue
                if (s.tables.size >= MAX_OBJECTS) {
                    s.truncated = true
                    break
                }
                val table = Table(name, text(row[4]))
                if (str(row[1]) == "Y") {
                    table.options["temporary"] =
                        if (str(row[2]) == "SYS${d}SESSION") "GLOBAL TEMPORARY ON COMMIT PRESERVE ROWS" else "GLOBAL TEMPORARY ON COMMIT DELETE ROWS"
                }
                if (str(row[3]) == "IOT") table.options["organization"] = "ORGANIZATION INDEX"
                s.tables[s.key(name)] = table
            }
        }

        fun readViews() {
            val comments = HashMap<String, String>()
            q.rows("SELECT table_name, comments FROM all_tab_comments WHERE owner = ? AND comments IS NOT NULL", owner)
                .forEach { comments[str(it[0])!!] = str(it[1])!! }
            for (row in q.rows("SELECT view_name, text FROM all_views WHERE owner = ? ORDER BY view_name", owner)) {
                val name = str(row[0]) ?: continue
                if (!r.keep(name)) continue
                s.views[s.key(name)] = View(name, false, str(row[1]).orEmpty(), comments[name])
            }
            q.optional("SELECT mview_name, query, refresh_method, refresh_mode, build_mode FROM all_mviews WHERE owner = ? ORDER BY mview_name", owner)
                ?.forEach { row ->
                    val name = str(row[0]) ?: return@forEach
                    if (!r.keep(name)) return@forEach
                    val view = View(name, true, str(row[1]).orEmpty(), comments[name])
                    str(row[2])?.let { view.options["refresh"] = "REFRESH $it ON ${str(row[3]) ?: "DEMAND"}" }
                    s.views[s.key(name)] = view
                }
        }

        fun readColumns() {
            val rows = q.optional(
                """
                SELECT table_name, column_name, column_id, data_type, data_length, data_precision, data_scale,
                       char_length, char_used, nullable, virtual_column, identity_column
                  FROM all_tab_cols
                 WHERE owner = ? AND hidden_column = 'NO' AND table_name NOT LIKE 'BIN$d%'
                 ORDER BY table_name, column_id
                """,
                owner,
            ) ?: q.rows(
                """
                SELECT table_name, column_name, column_id, data_type, data_length, data_precision, data_scale,
                       char_length, char_used, nullable, 'NO', 'NO'
                  FROM all_tab_columns
                 WHERE owner = ? AND table_name NOT LIKE 'BIN$d%'
                 ORDER BY table_name, column_id
                """,
                owner,
            )
            // DATA_DEFAULT는 LONG이라 한 줄씩 읽힌다: 기본값이 있는 컬럼만 따로
            val defaults = HashMap<Pair<String, String>, String>()
            (q.optional("SELECT table_name, column_name, data_default FROM all_tab_cols WHERE owner = ? AND default_length > 0 AND hidden_column = 'NO'", owner)
                ?: q.optional("SELECT table_name, column_name, data_default FROM all_tab_columns WHERE owner = ? AND default_length > 0", owner)
                ?: emptyList()).forEach { row ->
                val value = str(row[2])?.trim()
                if (!value.isNullOrEmpty()) defaults[str(row[0])!! to str(row[1])!!] = value
            }
            val identity = HashMap<Pair<String, String>, String>()
            q.optional("SELECT table_name, column_name, generation_type FROM all_tab_identity_cols WHERE owner = ?", owner)
                ?.forEach { identity[str(it[0])!! to str(it[1])!!] = str(it[2]) ?: "BY DEFAULT" }
            val comments = HashMap<Pair<String, String>, String>()
            q.rows("SELECT table_name, column_name, comments FROM all_col_comments WHERE owner = ? AND comments IS NOT NULL", owner)
                .forEach { comments[str(it[0])!! to str(it[1])!!] = str(it[2])!! }

            for (row in rows) {
                val tableName = str(row[0]) ?: continue
                val name = str(row[1]) ?: continue
                val key = tableName to name
                val table = s.tables[s.key(tableName)]
                val view = s.views[s.key(tableName)]
                if (table == null && view == null) continue
                if (view != null) {
                    view.columns.add(name)
                    comments[key]?.let { view.columnComments[name] = it }
                    continue
                }
                val virtual = str(row[10]) == "YES"
                val identityKind = if (str(row[11]) == "YES") identity[key] ?: "BY DEFAULT" else null
                val default = defaults[key]
                table!!.columns.add(
                    Column(
                        name = name,
                        position = str(row[2])?.toIntOrNull() ?: 0,
                        type = oracleType(str(row[3]).orEmpty(), str(row[4]), str(row[5]), str(row[6]), str(row[7]), str(row[8])),
                        nullable = str(row[9]) != "N",
                        // identity 컬럼의 기본값은 시스템 시퀀스("ISEQ$$_…".nextval), 가상 컬럼은 식
                        default = if (virtual || identityKind != null) null else default,
                        identity = identityKind,
                        generated = if (virtual) default else null,
                        generatedKind = if (virtual) "VIRTUAL" else null,
                        comment = comments[key],
                    ),
                )
            }
        }

        fun readConstraints() {
            val rows = q.rows(
                """
                SELECT c.table_name, c.constraint_name, c.constraint_type, c.status, c.deferrable, c.deferred, c.generated,
                       c.delete_rule, r.owner, r.table_name
                  FROM all_constraints c
                  LEFT JOIN all_constraints r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name
                 WHERE c.owner = ? AND c.constraint_type IN ('P', 'U', 'R', 'C') AND c.table_name NOT LIKE 'BIN$d%'
                """,
                owner,
            )
            val columns = HashMap<String, MutableList<String>>()
            q.rows(
                "SELECT constraint_name, column_name FROM all_cons_columns WHERE owner = ? ORDER BY constraint_name, position",
                owner,
            ).forEach { columns.getOrPut(str(it[0])!!) { ArrayList() }.add(str(it[1]) ?: "?") }
            val refColumns = HashMap<String, MutableList<String>>()
            q.rows(
                """
                SELECT c.constraint_name, rc.column_name
                  FROM all_constraints c
                  JOIN all_cons_columns rc ON rc.owner = c.r_owner AND rc.constraint_name = c.r_constraint_name
                 WHERE c.owner = ? AND c.constraint_type = 'R'
                 ORDER BY c.constraint_name, rc.position
                """,
                owner,
            ).forEach { refColumns.getOrPut(str(it[0])!!) { ArrayList() }.add(str(it[1]) ?: "?") }
            // CHECK 식: 12.2부터 SEARCH_CONDITION_VC (LONG이 아니다). 없으면 LONG으로
            val conditions = HashMap<String, String>()
            (q.optional("SELECT constraint_name, search_condition_vc FROM all_constraints WHERE owner = ? AND constraint_type = 'C'", owner)
                ?: q.rows("SELECT constraint_name, search_condition FROM all_constraints WHERE owner = ? AND constraint_type = 'C'", owner))
                .forEach { row -> str(row[1])?.let { conditions[str(row[0])!!] = it.trim() } }

            for (row in rows.sortedWith(compareBy({ str(it[0]) }, { str(it[1]) }))) {
                val table = s.tables[s.key(str(row[0]) ?: continue)] ?: continue
                val name = str(row[1]) ?: continue
                val kind = str(row[2])!![0]
                val condition = if (kind == 'C') conditions[name] ?: continue else null
                // NOT NULL은 컬럼 정의에 있다 ("COL" IS NOT NULL)
                if (condition != null && notNullCheck.matches(condition)) continue
                val deferrable = if (str(row[4]) == "DEFERRABLE") "DEFERRABLE INITIALLY ${str(row[5]) ?: "IMMEDIATE"}" else null
                table.constraints.add(
                    Constraint(
                        name = name,
                        kind = kind,
                        columns = columns[name].orEmpty(),
                        refSchema = str(row[8]),
                        refTable = str(row[9]),
                        refColumns = refColumns[name].orEmpty(),
                        onDelete = str(row[7])?.takeIf { kind == 'R' && it != "NO ACTION" },
                        deferrable = deferrable,
                        condition = condition,
                        enabled = str(row[3]) != "DISABLED",
                        systemName = str(row[6]) == "GENERATED NAME",
                    ),
                )
            }
        }

        private val notNullCheck = Regex("""^\s*"[^"]+"\s+IS\s+NOT\s+NULL\s*$""", RegexOption.IGNORE_CASE)

        fun readIndexes() {
            val rows = q.optional(
                """
                SELECT i.table_name, i.index_name, i.uniqueness, i.index_type, i.generated,
                       (SELECT p.locality FROM all_part_indexes p WHERE p.owner = i.owner AND p.index_name = i.index_name)
                  FROM all_indexes i
                 WHERE i.table_owner = ? AND i.owner = ? AND i.index_type NOT IN ('LOB', 'IOT - TOP') AND i.table_name NOT LIKE 'BIN$d%'
                   AND (i.owner, i.index_name) NOT IN (SELECT k.index_owner, k.index_name FROM all_constraints k
                        WHERE k.owner = ? AND k.constraint_type IN ('P', 'U') AND k.index_owner IS NOT NULL AND k.index_name IS NOT NULL)
                """,
                owner, owner, owner,
            ) ?: q.rows(
                """
                SELECT i.table_name, i.index_name, i.uniqueness, i.index_type, 'N', NULL
                  FROM all_indexes i
                 WHERE i.table_owner = ? AND i.owner = ? AND i.index_type NOT IN ('LOB', 'IOT - TOP')
                   AND NOT EXISTS (SELECT 1 FROM all_constraints k WHERE k.owner = i.table_owner AND k.table_name = i.table_name
                        AND k.constraint_type IN ('P', 'U') AND k.index_name = i.index_name)
                """,
                owner, owner,
            )
            val columns = HashMap<String, MutableList<String>>()
            val expressions = HashMap<Pair<String, String>, String>()
            q.optional("SELECT index_name, column_position, column_expression FROM all_ind_expressions WHERE index_owner = ? AND table_owner = ?", owner, owner)
                ?.forEach { row -> str(row[2])?.let { expressions[str(row[0])!! to str(row[1])!!] = it.trim() } }
            q.rows(
                """
                SELECT index_name, column_name, column_position, descend FROM all_ind_columns
                 WHERE index_owner = ? AND table_owner = ? ORDER BY index_name, column_position
                """,
                owner, owner,
            ).forEach { row ->
                val index = str(row[0])!!
                var column = expressions[index to str(row[2])!!] ?: Ddl.doubleQuoted(str(row[1]) ?: "?")
                // DESC 컬럼은 식이 "COL"로 나온다
                if (str(row[3]) == "DESC") column += " DESC"
                columns.getOrPut(index) { ArrayList() }.add(column)
            }
            for (row in rows.sortedWith(compareBy({ str(it[0]) }, { str(it[1]) }))) {
                val table = s.tables[s.key(str(row[0]) ?: continue)] ?: continue
                val name = str(row[1]) ?: continue
                val type = str(row[3]).orEmpty()
                val kind = when {
                    type.startsWith("BITMAP") || type.startsWith("FUNCTION-BASED BITMAP") -> "BITMAP"
                    type == "DOMAIN" -> "DOMAIN"
                    else -> null
                }
                table.indexes.add(
                    Index(
                        name = name,
                        unique = str(row[2]) == "UNIQUE",
                        kind = kind,
                        columns = columns[name].orEmpty(),
                        extra = if (str(row[5]) == "LOCAL") "LOCAL" else null,
                        systemName = str(row[4]) == "Y",
                    ),
                )
            }
        }

        fun readPartitions() {
            val keys = HashMap<String, MutableList<String>>()
            q.optional("SELECT name, column_name FROM all_part_key_columns WHERE owner = ? AND object_type = 'TABLE' ORDER BY name, column_position", owner)
                ?.forEach { keys.getOrPut(str(it[0])!!) { ArrayList() }.add(Ddl.doubleQuoted(str(it[1]) ?: "?")) }
            val subKeys = HashMap<String, MutableList<String>>()
            q.optional("SELECT name, column_name FROM all_subpart_key_columns WHERE owner = ? AND object_type = 'TABLE' ORDER BY name, column_position", owner)
                ?.forEach { subKeys.getOrPut(str(it[0])!!) { ArrayList() }.add(Ddl.doubleQuoted(str(it[1]) ?: "?")) }
            q.optional("SELECT table_name, partitioning_type, subpartitioning_type FROM all_part_tables WHERE owner = ?", owner)?.forEach { row ->
                val name = str(row[0]) ?: return@forEach
                val table = s.tables[s.key(name)] ?: return@forEach
                var text = "PARTITION BY ${str(row[1])} (${keys[name].orEmpty().joinToString(", ")})"
                val sub = str(row[2])
                if (sub != null && sub != "NONE") text += " SUBPARTITION BY $sub (${subKeys[name].orEmpty().joinToString(", ")})"
                table.partition = text
            }
        }

        fun readSequences() {
            for (row in q.rows(
                """
                SELECT sequence_name, min_value, max_value, increment_by, cycle_flag, order_flag, cache_size, last_number
                  FROM all_sequences WHERE sequence_owner = ? ORDER BY sequence_name
                """,
                owner,
            )) {
                val name = str(row[0]) ?: continue
                // identity 컬럼의 시스템 시퀀스
                if (name.startsWith("ISEQ${d}${d}_") || !r.keep(name)) continue
                s.sequences[s.key(name)] = Sequence(
                    name = name, type = null, increment = str(row[3]) ?: "1", min = str(row[1]), max = str(row[2]),
                    cache = str(row[6]), cycle = str(row[4]) == "Y", order = str(row[5]) == "Y", start = str(row[7]),
                )
            }
        }

        fun readSource() {
            val types = buildList {
                if (r.wants("ROUTINE")) addAll(listOf("FUNCTION", "PROCEDURE", "PACKAGE", "PACKAGE BODY", "TYPE", "TYPE BODY"))
                if (r.wants("TRIGGER")) add("TRIGGER")
            }
            val sources = LinkedHashMap<Pair<String, String>, StringBuilder>()
            for (row in q.rows(
                "SELECT name, type, text FROM all_source WHERE owner = ? AND type IN (" + types.joinToString(", ") { "'$it'" } +
                    ") ORDER BY name, type, line",
                owner,
            )) {
                sources.getOrPut(str(row[0])!! to str(row[1])!!) { StringBuilder() }.append(str(row[2]).orEmpty())
            }
            fun source(name: String, type: String) = sources[name to type]?.toString()?.trimEnd()

            if (r.wants("ROUTINE")) {
                for ((key, _) in sources) {
                    val (name, type) = key
                    if (type.endsWith(" BODY") || type == "TRIGGER") continue
                    // 파이프라인 함수 등에 Oracle이 만든 타입
                    if (name.startsWith("SYS_PLSQL_") || !r.keep(name)) continue
                    val body = if (type == "PACKAGE" || type == "TYPE") source(name, "$type BODY") else null
                    s.routines[s.key("$type $name")] = Routine(type, name, "$type $name", source(name, type).orEmpty(), body)
                }
                // 스펙 없이 본문만 남은 경우는 없다 (본문은 스펙이 있어야 만들어진다)
            }
            if (r.wants("TRIGGER")) {
                for (row in q.rows(
                    "SELECT trigger_name, table_name, status FROM all_triggers WHERE owner = ? AND (table_name IS NULL OR table_name NOT LIKE 'BIN$d%') ORDER BY trigger_name",
                    owner,
                )) {
                    val name = str(row[0]) ?: continue
                    val table = str(row[1])
                    if (!r.keep(name) || table != null && !r.keep(table)) continue
                    s.triggers[s.key(name)] = Trigger(name, name, table, source(name, "TRIGGER").orEmpty(), str(row[2]) != "DISABLED")
                }
            }
        }
    }

    /** ALL_TAB_COLUMNS의 값으로 Oracle 자료형 글: VARCHAR2(40 BYTE), NUMBER(9,2), NUMBER(*,0) … */
    fun oracleType(dataType: String, length: String?, precision: String?, scale: String?, charLength: String?, charUsed: String?): String {
        return when (dataType) {
            "VARCHAR2", "CHAR", "VARCHAR" ->
                if (charUsed == "C") "$dataType(${charLength ?: length} CHAR)" else "$dataType(${length} BYTE)"
            "NVARCHAR2", "NCHAR" -> "$dataType(${charLength ?: length})"
            "NUMBER" -> when {
                precision == null && scale == null -> "NUMBER"
                precision == null -> "NUMBER(*,$scale)"
                scale == null || scale == "0" -> "NUMBER($precision)"
                else -> "NUMBER($precision,$scale)"
            }
            "FLOAT" -> if (precision != null) "FLOAT($precision)" else "FLOAT"
            "RAW", "UROWID" -> "$dataType($length)"
            else -> dataType
        }
    }

    // ---------------------------------------------------------------------
    // PostgreSQL

    private class Postgres(val q: Query, val s: Snapshot, val r: Request, val c: Connection) {
        val schema = r.schema
        val oids = HashMap<String, Any>() // oid → Table 또는 View

        fun read() {
            // pg_get_*def가 같은 스키마의 이름도 늘 한정하게 한다 (두 스키마를 같은 규칙으로 비교)
            val saved = runCatching { q.string("SHOW search_path") }.getOrNull()
            q.execute("SET search_path TO pg_catalog")
            try {
                if (r.wants("TABLE")) readTables()
                if (r.wants("VIEW")) readViews()
                readColumns()
                if (s.tables.isNotEmpty()) {
                    readConstraints()
                    readIndexes()
                }
                if (r.wants("SEQUENCE")) readSequences()
                if (r.wants("ROUTINE")) readRoutines()
                if (r.wants("TRIGGER")) readTriggers()
            } finally {
                runCatching { q.execute("SET search_path TO " + (saved?.takeIf { it.isNotBlank() } ?: "\"\$user\", public")) }
            }
        }

        val notExtension = "NOT EXISTS (SELECT 1 FROM pg_depend dep WHERE dep.objid = c.oid AND dep.deptype = 'e')"

        fun readTables() {
            for (row in q.rows(
                """
                SELECT c.oid, c.relname, obj_description(c.oid, 'pg_class'),
                       CASE WHEN c.relkind = 'p' THEN pg_get_partkeydef(c.oid) END, c.relpersistence
                  FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                 WHERE n.nspname = ? AND c.relkind IN ('r', 'p') AND NOT c.relispartition AND $notExtension
                 ORDER BY c.relname
                """,
                schema,
            )) {
                val name = str(row[1]) ?: continue
                if (!r.keep(name)) continue
                if (s.tables.size >= MAX_OBJECTS) {
                    s.truncated = true
                    break
                }
                val table = Table(name, text(row[2]))
                str(row[3])?.let { table.partition = "PARTITION BY $it" }
                if (str(row[4]) == "u") table.options["unlogged"] = "UNLOGGED"
                s.tables[s.key(name)] = table
                oids[str(row[0])!!] = table
            }
        }

        fun readViews() {
            for (row in q.rows(
                """
                SELECT c.oid, c.relname, c.relkind, pg_get_viewdef(c.oid, true), obj_description(c.oid, 'pg_class')
                  FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace
                 WHERE n.nspname = ? AND c.relkind IN ('v', 'm') AND $notExtension
                 ORDER BY c.relname
                """,
                schema,
            )) {
                val name = str(row[1]) ?: continue
                if (!r.keep(name)) continue
                val view = View(name, str(row[2]) == "m", str(row[3]).orEmpty(), text(row[4]))
                s.views[s.key(name)] = view
                oids[str(row[0])!!] = view
            }
        }

        fun readColumns() {
            if (oids.isEmpty()) return
            // serial 컬럼: 컬럼이 가진 시퀀스를 nextval로 쓰는 기본값
            val owned = HashMap<String, String>() // "테이블.컬럼" → 시퀀스 이름
            q.rows(
                """
                SELECT t.relname, a.attname, sq.relname
                  FROM pg_depend d
                  JOIN pg_class sq ON sq.oid = d.objid AND sq.relkind = 'S'
                  JOIN pg_class t ON t.oid = d.refobjid
                  JOIN pg_namespace n ON n.oid = t.relnamespace
                  JOIN pg_attribute a ON a.attrelid = t.oid AND a.attnum = d.refobjsubid
                 WHERE n.nspname = ? AND d.deptype = 'a'
                """,
                schema,
            ).forEach { owned["${str(it[0])}.${str(it[1])}"] = str(it[2])!! }

            // 생성 컬럼(attgenerated)은 PostgreSQL 12부터
            val generated = runCatching { c.metaData.databaseMajorVersion >= 12 }.getOrDefault(true)
            val rows = q.rows(
                """
                SELECT a.attrelid, a.attname, a.attnum, format_type(a.atttypid, a.atttypmod), a.attnotnull,
                       pg_get_expr(d.adbin, d.adrelid), a.attidentity, ${if (generated) "a.attgenerated" else "''"},
                       col_description(a.attrelid, a.attnum),
                       CASE WHEN a.attcollation <> 0 AND a.attcollation <> t.typcollation THEN quote_ident(co.collname) END
                  FROM pg_attribute a
                  JOIN pg_class c ON c.oid = a.attrelid
                  JOIN pg_namespace n ON n.oid = c.relnamespace
                  JOIN pg_type t ON t.oid = a.atttypid
                  LEFT JOIN pg_attrdef d ON d.adrelid = a.attrelid AND d.adnum = a.attnum
                  LEFT JOIN pg_collation co ON co.oid = a.attcollation
                 WHERE n.nspname = ? AND c.relkind IN ('r', 'p', 'v', 'm') AND a.attnum > 0 AND NOT a.attisdropped
                 ORDER BY a.attrelid, a.attnum
                """,
                schema,
            )
            for (row in rows) {
                val owner = oids[str(row[0])!!] ?: continue
                val name = str(row[1]) ?: continue
                if (owner is View) {
                    owner.columns.add(name)
                    text(row[8])?.let { owner.columnComments[name] = it }
                    continue
                }
                val table = owner as Table
                var type = str(row[3]).orEmpty()
                var default = text(row[5])
                var identity = when (str(row[6])) {
                    "a" -> "ALWAYS"
                    "d" -> "BY DEFAULT"
                    else -> null
                }
                val generatedKind = if (str(row[7]) == "s") "STORED" else null
                // serial: nextval('스키마.테이블_컬럼_seq'::regclass) → serial 형식, 기본값 없음
                val sequence = owned["${table.name}.$name"]
                if (identity == null && generatedKind == null && sequence != null && default != null &&
                    default.startsWith("nextval(") && default.contains(sequence)
                ) {
                    val serial = when (type) {
                        "integer" -> "serial"
                        "bigint" -> "bigserial"
                        "smallint" -> "smallserial"
                        else -> null
                    }
                    if (serial != null) {
                        type = serial
                        default = null
                        identity = "SERIAL"
                    }
                }
                table.columns.add(
                    Column(
                        name = name,
                        position = str(row[2])?.toIntOrNull() ?: 0,
                        type = type,
                        nullable = row[4] != true,
                        default = if (generatedKind != null) null else default,
                        identity = identity,
                        generated = if (generatedKind != null) default else null,
                        generatedKind = generatedKind,
                        collation = str(row[9]),
                        comment = text(row[8]),
                    ),
                )
            }
        }

        fun readConstraints() {
            for (row in q.rows(
                """
                SELECT c.relname, con.conname, con.contype::text, pg_get_constraintdef(con.oid, true),
                       ARRAY(SELECT a.attname::text FROM unnest(con.conkey) WITH ORDINALITY k(n, o)
                              JOIN pg_attribute a ON a.attrelid = con.conrelid AND a.attnum = k.n ORDER BY k.o),
                       rn.nspname, rc.relname,
                       ARRAY(SELECT a.attname::text FROM unnest(con.confkey) WITH ORDINALITY k(n, o)
                              JOIN pg_attribute a ON a.attrelid = con.confrelid AND a.attnum = k.n ORDER BY k.o)
                  FROM pg_constraint con
                  JOIN pg_class c ON c.oid = con.conrelid
                  JOIN pg_namespace n ON n.oid = c.relnamespace
                  LEFT JOIN pg_class rc ON rc.oid = con.confrelid
                  LEFT JOIN pg_namespace rn ON rn.oid = rc.relnamespace
                 WHERE n.nspname = ? AND c.relkind IN ('r', 'p') AND con.contype IN ('p', 'u', 'f', 'c', 'x')
                 ORDER BY c.relname, con.conname
                """,
                schema,
            )) {
                val table = s.tables[s.key(str(row[0]) ?: continue)] ?: continue
                val name = str(row[1]) ?: continue
                val kind = when (str(row[2])) {
                    "p" -> 'P'
                    "u" -> 'U'
                    "f" -> 'R'
                    "c" -> 'C'
                    else -> 'X'
                }
                @Suppress("UNCHECKED_CAST")
                val columns = (row[4] as? List<String?>).orEmpty().map { it ?: "?" }
                @Suppress("UNCHECKED_CAST")
                val refColumns = (row[7] as? List<String?>).orEmpty().map { it ?: "?" }
                table.constraints.add(
                    Constraint(
                        name = name,
                        kind = kind,
                        columns = columns,
                        refSchema = str(row[5]),
                        refTable = str(row[6]),
                        refColumns = refColumns,
                        systemName = postgresSystemName(table.name, name, kind),
                        definition = str(row[3]),
                    ),
                )
            }
        }

        fun readIndexes() {
            for (row in q.rows(
                """
                SELECT t.relname, ic.relname, i.indisunique, pg_get_indexdef(i.indexrelid), am.amname
                  FROM pg_index i
                  JOIN pg_class ic ON ic.oid = i.indexrelid
                  JOIN pg_class t ON t.oid = i.indrelid
                  JOIN pg_namespace n ON n.oid = t.relnamespace
                  JOIN pg_am am ON am.oid = ic.relam
                 WHERE n.nspname = ? AND t.relkind IN ('r', 'p') AND NOT t.relispartition
                   AND NOT EXISTS (SELECT 1 FROM pg_constraint k WHERE k.conindid = i.indexrelid AND k.conrelid = i.indrelid
                                   AND k.contype IN ('p', 'u', 'x'))
                 ORDER BY t.relname, ic.relname
                """,
                schema,
            )) {
                val table = s.tables[s.key(str(row[0]) ?: continue)] ?: continue
                val name = str(row[1]) ?: continue
                // 분할 테이블의 인덱스는 ON ONLY(부모에만)로 나온다 → 파티션에도 만들어지게
                val definition = str(row[3]).orEmpty().replace(" ON ONLY ", " ON ")
                table.indexes.add(
                    Index(
                        name = name,
                        unique = row[2] == true,
                        kind = str(row[4]),
                        columns = emptyList(),
                        systemName = Regex("^" + Regex.escape(table.name.take(20)) + ".*_idx\\d*$").matches(name),
                        definition = definition,
                    ),
                )
            }
        }

        fun readSequences() {
            for (row in q.rows(
                """
                SELECT c.relname, format_type(sq.seqtypid, NULL), sq.seqstart, sq.seqincrement, sq.seqmin, sq.seqmax, sq.seqcache, sq.seqcycle
                  FROM pg_sequence sq
                  JOIN pg_class c ON c.oid = sq.seqrelid
                  JOIN pg_namespace n ON n.oid = c.relnamespace
                 WHERE n.nspname = ? AND $notExtension
                   AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.objid = c.oid AND d.deptype IN ('a', 'i'))
                 ORDER BY c.relname
                """,
                schema,
            )) {
                val name = str(row[0]) ?: continue
                if (!r.keep(name)) continue
                s.sequences[s.key(name)] = Sequence(
                    name = name, type = str(row[1]), increment = str(row[3]) ?: "1", min = str(row[4]), max = str(row[5]),
                    cache = str(row[6]), cycle = row[7] == true, order = null, start = str(row[2]),
                )
            }
        }

        fun readRoutines() {
            for (row in q.rows(
                """
                SELECT p.proname, pg_get_function_identity_arguments(p.oid), p.prokind::text, pg_get_functiondef(p.oid),
                       pg_get_function_result(p.oid)
                  FROM pg_proc p JOIN pg_namespace n ON n.oid = p.pronamespace
                 WHERE n.nspname = ? AND p.prokind IN ('f', 'p')
                   AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.objid = p.oid AND d.deptype = 'e')
                 ORDER BY p.proname, 2
                """,
                schema,
            )) {
                val name = str(row[0]) ?: continue
                if (!r.keep(name)) continue
                val arguments = str(row[1]).orEmpty()
                val kind = if (str(row[2]) == "p") "PROCEDURE" else "FUNCTION"
                val key = "$name($arguments)"
                s.routines[s.key(key)] = Routine(kind, name, key, str(row[3]).orEmpty().trim(), result = str(row[4]), arguments = arguments)
            }
        }

        fun readTriggers() {
            for (row in q.rows(
                """
                SELECT t.tgname, c.relname, pg_get_triggerdef(t.oid, true), t.tgenabled::text
                  FROM pg_trigger t
                  JOIN pg_class c ON c.oid = t.tgrelid
                  JOIN pg_namespace n ON n.oid = c.relnamespace
                 WHERE n.nspname = ? AND NOT t.tgisinternal AND NOT c.relispartition
                 ORDER BY c.relname, t.tgname
                """,
                schema,
            )) {
                val name = str(row[0]) ?: continue
                val table = str(row[1]) ?: continue
                if (!r.keep(name) || !r.keep(table)) continue
                val key = "$table.$name"
                s.triggers[s.key(key)] = Trigger(name, key, table, str(row[2]).orEmpty(), str(row[3]) != "D")
            }
        }
    }

    /** PostgreSQL이 지어 준 제약 조건 이름: 테이블_pkey, 테이블_컬럼_key, 테이블_컬럼_fkey, 테이블_컬럼_check, 테이블_컬럼_excl (63자로 잘림) */
    fun postgresSystemName(table: String, name: String, kind: Char): Boolean {
        val suffix = when (kind) {
            'P' -> "pkey"
            'U' -> "key"
            'R' -> "fkey"
            'C' -> "check"
            else -> "excl"
        }
        if (!Regex(".*_$suffix\\d*$").matches(name)) return false
        val prefix = table.take(minOf(table.length, 20))
        return name.startsWith(prefix)
    }

    // ---------------------------------------------------------------------
    // MySQL·MariaDB

    private class MySql(val q: Query, val s: Snapshot, val r: Request) {
        val schema = r.schema
        val mariadb = s.type == "mariadb"

        fun read() {
            if (r.wants("TABLE") || r.wants("SEQUENCE")) readTables()
            if (s.tables.isNotEmpty()) {
                readColumns()
                readConstraints()
                readIndexes()
                readPartitions()
            }
            if (r.wants("VIEW")) readViews()
            if (r.wants("ROUTINE")) readRoutines()
            if (r.wants("TRIGGER")) readTriggers()
        }

        fun readTables() {
            for (row in q.records("SELECT * FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? ORDER BY TABLE_NAME", schema)) {
                val name = str(row["TABLE_NAME"]) ?: continue
                if (!r.keep(name)) continue
                val type = str(row["TABLE_TYPE"])
                if (type == "SEQUENCE") {
                    if (r.wants("SEQUENCE")) readSequence(name)
                    continue
                }
                if (type != "BASE TABLE" && type != "SYSTEM VERSIONED" || !r.wants("TABLE")) continue
                if (s.tables.size >= MAX_OBJECTS) {
                    s.truncated = true
                    break
                }
                val table = Table(name, text(row["TABLE_COMMENT"]))
                str(row["ENGINE"])?.let { table.options["engine"] = "ENGINE=$it" }
                str(row["TABLE_COLLATION"])?.let { table.options["collation"] = "COLLATE=$it" }
                if (type == "SYSTEM VERSIONED") table.options["versioning"] = "WITH SYSTEM VERSIONING"
                s.tables[s.key(name)] = table
            }
        }

        /** MariaDB 시퀀스: SHOW CREATE SEQUENCE를 나눠 읽는다 */
        fun readSequence(name: String) {
            val text = runCatching {
                q.rows("SHOW CREATE SEQUENCE " + quote(schema) + "." + quote(name)).firstOrNull()?.getOrNull(1)?.toString()
            }.getOrNull() ?: return
            fun value(word: String) = Regex("""\b$word\s+(-?\d+)""", RegexOption.IGNORE_CASE).find(text)?.groupValues?.get(1)
            s.sequences[s.key(name)] = Sequence(
                name = name, type = null, increment = value("increment by") ?: "1", min = value("minvalue"), max = value("maxvalue"),
                cache = value("cache") ?: if (Regex("\\bnocache\\b", RegexOption.IGNORE_CASE).containsMatchIn(text)) "0" else null,
                cycle = Regex("(?<!no)cycle\\b", RegexOption.IGNORE_CASE).containsMatchIn(text.replace("nocycle", "", true)),
                order = null, start = value("start with"),
            )
        }

        fun readColumns() {
            for (row in q.records("SELECT * FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = ? ORDER BY TABLE_NAME, ORDINAL_POSITION", schema)) {
                val table = s.tables[s.key(str(row["TABLE_NAME"]) ?: continue)] ?: continue
                val extra = str(row["EXTRA"]).orEmpty()
                val generatedExpr = text(row["GENERATION_EXPRESSION"])
                val generatedKind = when {
                    generatedExpr == null -> null
                    extra.contains("STORED", true) || extra.contains("PERSISTENT", true) -> "STORED"
                    else -> "VIRTUAL"
                }
                val charset = str(row["CHARACTER_SET_NAME"])
                val collation = str(row["COLLATION_NAME"])
                table.columns.add(
                    Column(
                        name = str(row["COLUMN_NAME"])!!,
                        position = str(row["ORDINAL_POSITION"])?.toIntOrNull() ?: 0,
                        // 정수 표시 폭은 MySQL 8.0.19부터 쓰지 않는다: int(11) = int
                        type = integerWidth.replace(str(row["COLUMN_TYPE"]).orEmpty()) { it.groupValues[1] },
                        nullable = str(row["IS_NULLABLE"]) != "NO",
                        default = if (generatedKind != null) null else mysqlDefault(str(row["COLUMN_DEFAULT"]), extra),
                        identity = if (extra.contains("auto_increment", true)) "AUTO_INCREMENT" else null,
                        generated = generatedExpr,
                        generatedKind = generatedKind,
                        collation = if (charset != null && collation != null) "$charset $collation" else null,
                        comment = text(row["COLUMN_COMMENT"]),
                        onUpdate = Regex("on update (\\S+)", RegexOption.IGNORE_CASE).find(extra)?.groupValues?.get(1)?.let { normalizeNow(it) },
                    ),
                )
            }
        }

        private val integerWidth = Regex("""^((?:tiny|small|medium|big)?int)\(\d+\)""", RegexOption.IGNORE_CASE)

        /**
         * 기본값을 SQL 식으로: MySQL 8은 문자열을 따옴표 없이 주고 식이면 EXTRA에 DEFAULT_GENERATED가 있다.
         * MariaDB는 이미 SQL 식이다 ('abc', NULL, current_timestamp()).
         */
        fun mysqlDefault(value: String?, extra: String): String? {
            if (value == null) return null
            if (mariadb) return if (value.equals("NULL", ignoreCase = true)) null else normalizeNow(value)
            if (extra.contains("DEFAULT_GENERATED", true)) {
                val now = normalizeNow(value)
                return if (now.startsWith("CURRENT_TIMESTAMP")) now else "($value)"
            }
            if (value.startsWith("b'")) return value
            return "'" + value.replace("\\", "\\\\").replace("'", "''") + "'"
        }

        /** current_timestamp() = CURRENT_TIMESTAMP (MySQL·MariaDB 표기 차이) */
        fun normalizeNow(value: String): String {
            val m = Regex("""^(current_timestamp|now|localtimestamp)\s*(\(\s*(\d*)\s*\))?$""", RegexOption.IGNORE_CASE).find(value.trim())
                ?: return value
            val digits = m.groupValues[3]
            return if (digits.isEmpty()) "CURRENT_TIMESTAMP" else "CURRENT_TIMESTAMP($digits)"
        }

        fun readConstraints() {
            val constraints = q.records("SELECT * FROM information_schema.TABLE_CONSTRAINTS WHERE TABLE_SCHEMA = ?", schema)
            val columns = HashMap<Pair<String, String>, MutableList<String>>()
            val refs = HashMap<Pair<String, String>, Triple<String?, String?, MutableList<String>>>()
            for (row in q.rows(
                """
                SELECT TABLE_NAME, CONSTRAINT_NAME, COLUMN_NAME, REFERENCED_TABLE_SCHEMA, REFERENCED_TABLE_NAME, REFERENCED_COLUMN_NAME
                  FROM information_schema.KEY_COLUMN_USAGE WHERE TABLE_SCHEMA = ? ORDER BY TABLE_NAME, CONSTRAINT_NAME, ORDINAL_POSITION
                """,
                schema,
            )) {
                val key = str(row[0])!! to str(row[1])!!
                columns.getOrPut(key) { ArrayList() }.add(str(row[2]) ?: "?")
                if (row[4] != null) refs.getOrPut(key) { Triple(str(row[3]), str(row[4]), ArrayList()) }.third.add(str(row[5]) ?: "?")
            }
            val rules = HashMap<Pair<String, String>, Pair<String?, String?>>()
            q.rows("SELECT TABLE_NAME, CONSTRAINT_NAME, UPDATE_RULE, DELETE_RULE FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = ?", schema)
                .forEach { rules[str(it[0])!! to str(it[1])!!] = str(it[2]) to str(it[3]) }
            // CHECK: MySQL은 이름이 스키마에서 하나, MariaDB는 테이블마다 (TABLE_NAME이 있다)
            val checks = HashMap<String, String>()
            runCatching { q.records("SELECT * FROM information_schema.CHECK_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = ?", schema) }
                .getOrDefault(emptyList()).forEach { row ->
                    val name = str(row["CONSTRAINT_NAME"]) ?: return@forEach
                    val table = str(row["TABLE_NAME"])
                    checks[if (table != null) "$table.$name" else name] = str(row["CHECK_CLAUSE"]).orEmpty()
                }

            for (row in constraints.sortedWith(compareBy({ str(it["TABLE_NAME"]) }, { str(it["CONSTRAINT_NAME"]) }))) {
                val tableName = str(row["TABLE_NAME"]) ?: continue
                val table = s.tables[s.key(tableName)] ?: continue
                val name = str(row["CONSTRAINT_NAME"]) ?: continue
                val key = tableName to name
                val kind = when (str(row["CONSTRAINT_TYPE"])) {
                    "PRIMARY KEY" -> 'P'
                    "UNIQUE" -> 'U'
                    "FOREIGN KEY" -> 'R'
                    "CHECK" -> 'C'
                    else -> continue
                }
                val ref = refs[key]
                val rule = rules[key]
                val condition = if (kind == 'C') checks["$tableName.$name"] ?: checks[name] ?: continue else null
                table.constraints.add(
                    Constraint(
                        name = name,
                        kind = kind,
                        columns = columns[key].orEmpty(),
                        refSchema = ref?.first,
                        refTable = ref?.second,
                        refColumns = ref?.third.orEmpty(),
                        onDelete = rule?.second?.takeIf { it != "RESTRICT" && it != "NO ACTION" },
                        onUpdate = rule?.first?.takeIf { it != "RESTRICT" && it != "NO ACTION" },
                        condition = condition,
                        enabled = str(row["ENFORCED"]) != "NO",
                        systemName = kind == 'P' || mysqlSystemName(tableName, name, kind) ||
                            // 이름 없는 UNIQUE는 첫 컬럼 이름(겹치면 _2, _3 …)을 쓴다
                            kind == 'U' && columns[key].orEmpty().firstOrNull()?.let { autoIndexName(name, it) } == true ||
                            // MariaDB 컬럼 CHECK는 컬럼 이름을 쓴다
                            mariadb && kind == 'C' && table.columns.any { it.name.equals(name, true) },
                    ),
                )
            }
        }

        fun readIndexes() {
            val skip = HashSet<Pair<String, String>>() // 고유 키·외래 키가 쓰는 인덱스 (제약 조건으로 비교한다)
            for ((key, table) in s.tables) {
                table.constraints.filter { it.kind == 'U' || it.kind == 'R' }.forEach { skip.add(key to it.name.lowercase()) }
            }
            val indexes = LinkedHashMap<Pair<String, String>, MutableList<Map<String, Any?>>>()
            for (row in q.records("SELECT * FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = ? ORDER BY TABLE_NAME, INDEX_NAME, SEQ_IN_INDEX", schema)) {
                val tableName = str(row["TABLE_NAME"]) ?: continue
                val name = str(row["INDEX_NAME"]) ?: continue
                if (name == "PRIMARY" || (s.key(tableName) to name.lowercase()) in skip) continue
                indexes.getOrPut(tableName to name) { ArrayList() }.add(row)
            }
            for ((key, parts) in indexes) {
                val table = s.tables[s.key(key.first)] ?: continue
                val first = parts.first()
                val type = str(first["INDEX_TYPE"]).orEmpty()
                val columns = parts.map { part ->
                    val expression = text(part["EXPRESSION"])
                    var column = if (expression != null) "($expression)" else quote(str(part["COLUMN_NAME"]) ?: "?")
                    str(part["SUB_PART"])?.let { column += "($it)" }
                    if (str(part["COLLATION"]) == "D") column += " DESC"
                    column
                }
                val hidden = str(first["IS_VISIBLE"]) == "NO" || str(first["IGNORED"]) == "YES"
                table.indexes.add(
                    Index(
                        name = key.second,
                        unique = str(first["NON_UNIQUE"]) == "0",
                        kind = type.takeIf { it == "FULLTEXT" || it == "SPATIAL" || it == "HASH" },
                        columns = columns,
                        extra = if (hidden) (if (mariadb) "IGNORED" else "INVISIBLE") else null,
                        systemName = str(first["COLUMN_NAME"])?.let { autoIndexName(key.second, it) } == true,
                    ),
                )
            }
        }

        fun readPartitions() {
            runCatching {
                q.rows(
                    """
                    SELECT TABLE_NAME, PARTITION_METHOD, PARTITION_EXPRESSION, SUBPARTITION_METHOD, SUBPARTITION_EXPRESSION
                      FROM information_schema.PARTITIONS
                     WHERE TABLE_SCHEMA = ? AND PARTITION_NAME IS NOT NULL AND PARTITION_ORDINAL_POSITION = 1
                    """,
                    schema,
                )
            }.getOrDefault(emptyList()).forEach { row ->
                val table = s.tables[s.key(str(row[0]) ?: return@forEach)] ?: return@forEach
                if (table.partition != null) return@forEach
                var text = "PARTITION BY ${str(row[1])} (${str(row[2]).orEmpty()})"
                if (row[3] != null) text += " SUBPARTITION BY ${str(row[3])} (${str(row[4]).orEmpty()})"
                table.partition = text
            }
        }

        fun readViews() {
            for (row in q.records("SELECT * FROM information_schema.VIEWS WHERE TABLE_SCHEMA = ? ORDER BY TABLE_NAME", schema)) {
                val name = str(row["TABLE_NAME"]) ?: continue
                if (!r.keep(name)) continue
                val definition = str(row["VIEW_DEFINITION"]).orEmpty()
                if (definition.isEmpty()) s.notes.add("No privilege to read the definition of view $name (SHOW VIEW).")
                val view = View(name, false, definition, null)
                str(row["CHECK_OPTION"])?.takeIf { it != "NONE" }?.let { view.options["check"] = "WITH $it CHECK OPTION" }
                str(row["SECURITY_TYPE"])?.takeIf { it != "DEFINER" }?.let { view.options["security"] = "SQL SECURITY $it" }
                s.views[s.key(name)] = view
            }
        }

        fun readRoutines() {
            for (row in q.rows(
                "SELECT ROUTINE_NAME, ROUTINE_TYPE FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = ? ORDER BY ROUTINE_TYPE, ROUTINE_NAME",
                schema,
            )) {
                val name = str(row[0]) ?: continue
                val kind = str(row[1]) ?: continue
                if (!r.keep(name)) continue
                val source = runCatching {
                    q.rows("SHOW CREATE $kind ${quote(schema)}.${quote(name)}").firstOrNull()?.getOrNull(2)?.toString()
                }.getOrNull()
                if (source == null) {
                    s.notes.add("No privilege to read the source of $kind $name.")
                    continue
                }
                s.routines[s.key("$kind $name")] = Routine(kind, name, "$kind $name", source.trim())
            }
        }

        fun readTriggers() {
            for (row in q.rows(
                """
                SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE, ACTION_TIMING, EVENT_MANIPULATION, ACTION_ORIENTATION, ACTION_STATEMENT
                  FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA = ? ORDER BY TRIGGER_NAME
                """,
                schema,
            )) {
                val name = str(row[0]) ?: continue
                val table = str(row[1])
                if (!r.keep(name) || table != null && !r.keep(table)) continue
                val source = "CREATE TRIGGER ${quote(name)} ${str(row[2])} ${str(row[3])} ON ${quote(table ?: "?")} FOR EACH ${str(row[4]) ?: "ROW"}\n" +
                    str(row[5]).orEmpty().trim()
                s.triggers[s.key(name)] = Trigger(name, name, table, source, true)
            }
        }
    }

    /** MySQL이 지어 준 이름: 테이블_ibfk_N, 테이블_chk_N */
    fun mysqlSystemName(table: String, name: String, kind: Char): Boolean = when (kind) {
        'R' -> Regex("^" + Regex.escape(table) + "_ibfk_\\d+$", RegexOption.IGNORE_CASE).matches(name)
        'C' -> Regex("^" + Regex.escape(table) + "_chk_\\d+$", RegexOption.IGNORE_CASE).matches(name) ||
            Regex("^CONSTRAINT_\\d+$", RegexOption.IGNORE_CASE).matches(name)
        else -> false
    }

    /** MySQL이 이름 없는 인덱스에 지어 준 이름: 첫 컬럼 이름, 겹치면 컬럼_2 … */
    fun autoIndexName(name: String, firstColumn: String): Boolean =
        name.equals(firstColumn, ignoreCase = true) || Regex("^" + Regex.escape(firstColumn) + "_\\d+$", RegexOption.IGNORE_CASE).matches(name)

    fun quote(name: String) = "`" + name.replace("`", "``") + "`"
}
