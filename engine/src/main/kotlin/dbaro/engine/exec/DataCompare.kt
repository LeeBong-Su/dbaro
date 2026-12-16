package dbaro.engine.exec

import dbaro.engine.exec.SchemaModel.Snapshot
import dbaro.engine.exec.SchemaModel.Table
import dbaro.engine.exec.SqlText.Family
import dbaro.engine.int
import dbaro.engine.string
import dbaro.engine.stringList
import java.math.BigDecimal
import java.sql.ResultSet
import java.sql.SQLException
import java.time.LocalDate
import java.time.LocalDateTime
import java.time.LocalTime
import java.time.OffsetDateTime
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter
import java.util.Locale
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.ExecutionException
import java.util.concurrent.Future
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * 데이터 비교: 두 스키마의 같은 테이블을 키(기본 키, 없으면 NOT NULL 컬럼만인 고유 키)로 맞대어
 * 원본에만 있는 행(INSERT), 대상에만 있는 행(DELETE), 값이 다른 행(UPDATE)을 찾고 대상을 원본에 맞추는 문장을 만든다.
 * 문장은 실행하지 않는다.
 *
 * 키가 없는 테이블은 정렬할 수 있는 모든 컬럼으로 짝짓는다 (matchAll): 같은 행이 여럿이면 그 수만큼 맞대고,
 * 값이 바뀐 행은 대상에만(DELETE, 한 행만 지운다)과 원본에만(INSERT)으로 보인다. LOB처럼 정렬할 수 없는 컬럼은 비교하지 않고 INSERT에만 쓴다.
 * 테이블마다 WHERE 조건을 주면 두 쪽 모두 그 행만 읽는다.
 * 원본·대상의 DB 종류가 달라도 된다 (Oracle ↔ PostgreSQL ↔ MySQL): 값은 대상 컬럼 형식의 글로 맞춰 비교하고
 * (날짜만 ↔ 날짜·시각, boolean ↔ 숫자) 문장은 대상 DB의 문법으로 쓴다.
 *
 * 두 세션에서 키 순서로(ORDER BY) 함께 읽으며 한 행씩 맞대므로 테이블이 커도 행을 메모리에 쌓지 않는다.
 * 문자열 키는 DB마다 정렬 규칙(콜레이션)이 달라 유니코드 순서로 정렬해 읽는다:
 * Oracle `NLSSORT(TO_NCHAR(c), 'NLS_SORT=BINARY')`(UTF-16 순서), PostgreSQL `convert_to(c, 'UTF8')`,
 * MySQL `CAST(CONVERT(c USING utf8mb4) AS BINARY)`(코드 포인트 순서). 읽은 키가 그 순서를 어기면
 * 그 테이블은 비교하지 않는다 (틀린 결과 대신 오류).
 */
internal object DataCompare {
    const val DEFAULT_MAX_ROWS = 1000
    const val MAX_ROWS_LIMIT = 100_000
    /** 화면에 보낼 값의 최대 글자 수 (문장에는 값 전체를 쓴다) */
    private const val MAX_DISPLAY = 2000
    private const val QUEUE_SIZE = 512

    enum class Kind(val keyable: Boolean) {
        NUMBER(true), FLOAT(true), TEXT(true), LOB(false),
        /** Oracle DATE (시각까지) */
        DATETIME(true),
        /** 날짜만 (PostgreSQL·MySQL date) */
        DAY(true),
        TIMESTAMP(true), TSTZ(true), TIME(true),
        BINARY(true), BLOB(false), BOOL(true),
        /** MySQL BIT(n) */
        BIT(false),
        UUID(true),
        /** 글로 읽고 글로 넣는 그 밖의 형식 (json, interval, 배열 …). 키로는 쓰지 않는다 */
        OTHER(false),
        UNSUPPORTED(false),
    }

    class ColumnType(val kind: Kind, val national: Boolean = false, val fixed: Boolean = false)

    /** 비교하는 컬럼 하나: 원본 이름, 대상 이름, 원본·대상 형식 */
    class Col(val name: String, val targetName: String, val type: ColumnType, val typeText: String, val targetType: ColumnType)

    /** 비교할 테이블 하나 (키 컬럼이 앞에) */
    class Plan(
        /** 원본 DB 종류 */
        val family: Family,
        val table: String,
        val targetSchema: String,
        val targetTable: String,
        val columns: List<Col>,
        val keyCount: Int,
        val maxRows: Int,
        /** 대상 identity 컬럼 이름 → ALWAYS, BY DEFAULT, SERIAL, AUTO_INCREMENT */
        val identity: Map<String, String> = emptyMap(),
        /** 대상 DB 종류 (문장은 이 문법으로) */
        val targetFamily: Family = family,
        /** 키가 없어 앞의 keyCount개 컬럼(정렬할 수 있는 모든 컬럼)으로 짝짓는다. 같은 행이 여럿일 수 있다 */
        val matchAll: Boolean = false,
        /** 두 쪽에 붙이는 WHERE 조건 */
        val where: String? = null,
    ) {
        val keys get() = columns.subList(0, keyCount)
        /** 형식이 달라 원본 값을 대상 형식으로 바꿔야 하는 컬럼이 있는지 */
        val converts = columns.any { it.type.kind != it.targetType.kind }
    }

    class DiffRow(
        val id: Long,
        /** insert(원본에만), update(값이 다름), delete(대상에만) */
        val change: String,
        val source: Array<String?>?,
        val target: Array<String?>?,
        val changed: List<Int>,
        val sql: String,
        val warning: String?,
    )

    class Outcome {
        var sourceRows = 0L
        var targetRows = 0L
        var same = 0L
        var sourceOnly = 0L
        var targetOnly = 0L
        var different = 0L
        val rows = ArrayList<DiffRow>()
        val differences get() = sourceOnly + targetOnly + different
        val truncated get() = differences > rows.size
    }

    /** 키 순서를 어긴 행이 왔을 때 */
    class OrderBroken(message: String) : RuntimeException(message)

    // ---------------------------------------------------------------------
    // 실행

    fun run(source: Session, target: Session, params: Map<String, Any?>): Map<String, Any?> {
        val start = System.nanoTime()
        val sourceFamily = SqlText.family(source.dbType)
        val targetFamily = SqlText.family(target.dbType)
        if (sourceFamily == null || targetFamily == null) {
            throw SQLException("Data compare supports Oracle, Tibero, PostgreSQL, MySQL and MariaDB.")
        }
        val schema = params.string("schema")
        val targetSchema = params.string("targetSchema")
        val tables = params.stringList("tables").distinct()
        if (tables.isEmpty()) throw SQLException("Pick the tables to compare.")
        val exclude = SchemaModel.likePatterns(params.stringList("excludeColumns"))
        val maxRows = params.int("maxRows", DEFAULT_MAX_ROWS).coerceIn(1, MAX_ROWS_LIMIT)
        val conditions = conditions(params["conditions"], sourceFamily, targetFamily)

        source.resetCancel()
        target.resetCancel()
        val cancelled = { source.cancelled || target.cancelled }
        val kinds = setOf("TABLE")
        val sourceRead = source.call { c ->
            SchemaModel.read(source.dbType, c, SchemaModel.Request(schema, kinds, emptyList(), cancelled, tables) { source.track(it) })
        }
        val targetRead = target.call { c ->
            SchemaModel.read(target.dbType, c, SchemaModel.Request(targetSchema, kinds, emptyList(), cancelled, tables) { target.track(it) })
        }
        val src: Snapshot
        val tgt: Snapshot
        try {
            src = sourceRead.await()
            tgt = targetRead.await()
        } catch (e: SchemaModel.Cancelled) {
            return mapOf("cancelled" to true, "tables" to emptyList<Any>(), "elapsedMs" to elapsed(start))
        }

        val order = dependencyOrder(tables, src)
        var nextId = (params["firstId"] as? Number)?.toLong() ?: 0L
        val results = ArrayList<Map<String, Any?>>()
        var stopped = false
        for (name in tables) {
            val tableStart = System.nanoTime()
            val base = linkedMapOf<String, Any?>("name" to name, "order" to order.indexOf(name))
            if (stopped || cancelled()) {
                stopped = true
                results.add(base + mapOf("status" to "cancelled", "targetName" to name))
                continue
            }
            val s = find(src, name)
            val t = find(tgt, s?.name ?: name)
            if (s == null) {
                results.add(base + mapOf("status" to "sourceMissing", "targetName" to (t?.name ?: name), "message" to "The table is not in the source schema."))
                continue
            }
            base["name"] = s.name
            if (t == null) {
                results.add(base + mapOf("status" to "targetMissing", "targetName" to name, "message" to "The table is not in the target schema."))
                continue
            }
            base["targetName"] = t.name
            val where = conditions[name.lowercase()] ?: conditions[s.name.lowercase()]
            if (where != null) base["where"] = where
            val layout = layout(sourceFamily, s, t, exclude, targetFamily)
            base.putAll(layout.info())
            if (layout.problem != null) {
                results.add(base + mapOf("status" to layout.status, "message" to layout.problem))
                continue
            }
            val plan = Plan(sourceFamily, s.name, targetSchema, t.name, layout.columns, layout.keyCount, maxRows, layout.identity,
                targetFamily, layout.matchAll, where)
            val outcome = try {
                compareTable(source, target, schema, plan, { nextId++ }, cancelled)
            } catch (e: SchemaModel.Cancelled) {
                stopped = true
                results.add(base + mapOf("status" to "cancelled"))
                continue
            } catch (e: OrderBroken) {
                results.add(base + mapOf("status" to "error", "message" to e.message))
                continue
            } catch (e: Exception) {
                if (cancelled()) {
                    stopped = true
                    results.add(base + mapOf("status" to "cancelled"))
                } else {
                    results.add(base + mapOf("status" to "error", "message" to (ErrorInfo.from(e)["message"] ?: e.toString())))
                }
                continue
            }
            val selfReference = s.constraints.any { it.kind == 'R' && it.refTable == s.name && sameSchema(src, it.refSchema) }
            results.add(base + tableResult(plan, outcome, layout, selfReference) + ("elapsedMs" to elapsed(tableStart)))
        }

        val notes = ArrayList<String>()
        if (source.dbType == "tibero" || target.dbType == "tibero") notes.add("Tibero follows the Oracle rules and has not been verified on Tibero.")
        if (sourceFamily != targetFamily) {
            notes.add("The databases are of different kinds: values are compared in the form of the target column " +
                "(a date and a date with time at midnight, true/false and 1/0 are the same).")
            if (sourceFamily == Family.ORACLE || targetFamily == Family.ORACLE) {
                notes.add("Oracle stores an empty string as NULL, and its DATE has no fractions of a second.")
            }
        }
        return mapOf(
            "tables" to results,
            "prologue" to if (targetFamily == Family.MYSQL) listOf("SET FOREIGN_KEY_CHECKS = 0;") else emptyList(),
            "epilogue" to if (targetFamily == Family.MYSQL) listOf("SET FOREIGN_KEY_CHECKS = 1;") else emptyList(),
            "notes" to notes,
            "source" to info(src),
            "target" to info(tgt),
            "cancelled" to stopped,
            "elapsedMs" to elapsed(start),
        )
    }

    private fun elapsed(start: Long) = (System.nanoTime() - start) / 1_000_000

    /**
     * 테이블 이름(소문자) → WHERE 조건. 조건은 식 하나여야 한다: 문자열·주석 밖의 ;나 짝이 맞지 않는 괄호는 받지 않는다
     * (읽는 SQL에 `WHERE (조건)`으로 넣으므로 괄호를 닫고 다른 것을 이어 붙이지 못하게).
     */
    fun conditions(value: Any?, vararg families: Family): Map<String, String> {
        val map = value as? Map<*, *> ?: return emptyMap()
        val out = HashMap<String, String>()
        for ((key, raw) in map) {
            val table = key?.toString() ?: continue
            val where = (raw as? String)?.trim()?.takeIf { it.isNotEmpty() } ?: continue
            for (family in families.distinct()) checkCondition(table, where, family)
            out[table.lowercase()] = where
        }
        return out
    }

    private fun checkCondition(table: String, where: String, family: Family) {
        var depth = 0
        for (token in SqlText.tokens(where, family)) {
            val broken = when {
                token.kind == SqlText.Kind.COMMENT && token.text.startsWith("/*") && !token.text.endsWith("*/") -> true
                token.kind == SqlText.Kind.STRING -> token.text.length < 2 || token.text.last() != '\'' && token.text.last() != '"'
                token.kind != SqlText.Kind.OTHER -> false
                token.text == ";" -> true
                token.text == "(" -> { depth++; false }
                token.text == ")" -> --depth < 0
                else -> false
            }
            if (broken) throw SQLException("The condition for $table must be one expression: no ; outside strings, parentheses in pairs and strings closed.")
        }
        if (depth != 0) throw SQLException("The condition for $table must be one expression: no ; outside strings, parentheses in pairs and strings closed.")
    }

    private fun info(s: Snapshot) = mapOf("type" to s.type, "product" to s.product, "version" to s.version, "schema" to s.schema)

    private fun <T> Future<T>.await(): T = try {
        get()
    } catch (e: ExecutionException) {
        throw e.cause ?: e
    }

    /** 이름 그대로, 없으면 대소문자를 무시하고 */
    private fun find(side: Snapshot, name: String): Table? =
        side.tables[side.key(name)] ?: side.tables.values.firstOrNull { it.name.equals(name, ignoreCase = true) }

    private fun sameSchema(side: Snapshot, schema: String?) =
        schema == null || schema.equals(side.schema, ignoreCase = side.family == Family.MYSQL) || schema == side.schema

    /** 외래 키를 따라 가리켜지는 테이블을 먼저 (고른 테이블 안에서). 서로 가리키면 고른 순서 */
    fun dependencyOrder(tables: List<String>, src: Snapshot): List<String> {
        val chosen = tables.associateBy { src.key(it) }
        val result = ArrayList<String>()
        val state = HashMap<String, Int>() // 1 방문 중, 2 끝
        fun visit(name: String) {
            val key = src.key(name)
            if (state[key] != null) return
            state[key] = 1
            src.tables[key]?.constraints?.filter { it.kind == 'R' && sameSchema(src, it.refSchema) }?.forEach { fk ->
                val parent = fk.refTable ?: return@forEach
                chosen[src.key(parent)]?.let { if (state[src.key(it)] == null) visit(it) }
            }
            state[key] = 2
            result.add(name)
        }
        tables.forEach { visit(it) }
        return result
    }

    // ---------------------------------------------------------------------
    // 컬럼 짝짓기

    class Layout(
        val columns: List<Col>,
        val keyCount: Int,
        val identity: Map<String, String>,
        val sourceOnly: List<String>,
        val targetOnly: List<String>,
        val skipped: List<Pair<String, String>>,
        val excluded: List<String>,
        /** INSERT가 있을 때만 알릴 것 */
        val insertWarnings: List<String>,
        val status: String = "ok",
        val problem: String? = null,
        /** 키가 없어 정렬할 수 있는 모든 컬럼으로 짝짓는다 */
        val matchAll: Boolean = false,
        /** matchAll에서 정렬할 수 없어 비교하지 않는 컬럼 (INSERT에는 쓴다) */
        val unmatched: List<String> = emptyList(),
    ) {
        fun info(): Map<String, Any?> = mapOf(
            "key" to if (matchAll) emptyList() else columns.take(keyCount).map { it.name },
            "matchAll" to matchAll,
            "columns" to columns.mapIndexed { i, c -> mapOf("name" to c.name, "type" to c.typeText, "key" to (!matchAll && i < keyCount)) },
            "sourceOnlyColumns" to sourceOnly,
            "targetOnlyColumns" to targetOnly,
            "skippedColumns" to skipped.map { mapOf("name" to it.first, "reason" to it.second) },
            "excludedColumns" to excluded,
            "unmatchedColumns" to unmatched,
        )
    }

    /** 값을 글로 맞대어 비교할 수 있는 형식끼리 (원본 → 대상). 바꾸는 법은 [convert] */
    fun compatible(a: Kind, b: Kind): Boolean {
        if (a == Kind.UNSUPPORTED || b == Kind.UNSUPPORTED) return false
        if (a == b) return true
        val ga = valueGroup(a)
        val gb = valueGroup(b)
        if (ga != 0 && ga == gb) return true
        if (setOf(a, b) == setOf(Kind.BOOL, Kind.NUMBER)) return true
        // 숫자·날짜를 글자 컬럼으로 옮긴 경우는 글로 비교한다
        return ga == 3 && (gb == 1 || gb == 2) || gb == 3 && (ga == 1 || ga == 2)
    }

    private fun valueGroup(kind: Kind) = when (kind) {
        Kind.NUMBER, Kind.FLOAT -> 1
        Kind.DATETIME, Kind.TIMESTAMP, Kind.DAY -> 2
        Kind.TEXT, Kind.LOB, Kind.OTHER, Kind.UUID -> 3
        Kind.BINARY, Kind.BLOB -> 4
        else -> 0
    }

    /** 키로 맞댈 수 있는 형식끼리: 두 DB가 같은 순서로 보내는 것 */
    fun keyPair(a: Kind, b: Kind): Boolean {
        if (!a.keyable || !b.keyable) return false
        if (a == b) return true
        fun group(kind: Kind) = when (kind) {
            Kind.NUMBER, Kind.FLOAT -> 1
            Kind.DATETIME, Kind.TIMESTAMP, Kind.DAY -> 2
            Kind.TEXT, Kind.UUID -> 3
            else -> 0
        }
        return group(a) != 0 && group(a) == group(b)
    }

    /** 원본 값(원본 형식의 글) → 대상 형식의 글 */
    fun convert(value: String?, from: Kind, to: Kind): String? {
        if (value == null || from == to) return value
        return when {
            from == Kind.BOOL && to == Kind.NUMBER -> when (value) { "true" -> "1"; "false" -> "0"; else -> value }
            from == Kind.NUMBER && to == Kind.BOOL -> value.toBigDecimalOrNull()?.let { if (it.signum() == 0) "false" else "true" } ?: value
            (from == Kind.DATETIME || from == Kind.TIMESTAMP) && to == Kind.DAY ->
                if (value.length == 19 && value.endsWith(" 00:00:00")) value.substring(0, 10) else value
            from == Kind.DAY && (to == Kind.DATETIME || to == Kind.TIMESTAMP) -> if (value.length == 10) "$value 00:00:00" else value
            to == Kind.UUID -> value.lowercase()
            else -> value
        }
    }

    fun layout(family: Family, s: Table, t: Table, exclude: List<Regex>, targetFamily: Family = family): Layout {
        // MySQL 컬럼 이름은 대소문자를 가리지 않는다. DB 종류가 다르면 (Oracle EMP_ID ↔ PostgreSQL emp_id) 대소문자를 무시한다
        fun key(name: String) = if (family == Family.MYSQL || family != targetFamily) name.lowercase() else name
        val targetColumns = t.columns.associateBy { key(it.name) }
        val sourceColumns = s.columns.associateBy { key(it.name) }
        val warnings = ArrayList<String>()

        val keyColumns = s.constraints.firstOrNull { it.kind == 'P' }?.columns
            ?: s.constraints.filter { it.kind == 'U' }.firstOrNull { uk ->
                uk.columns.isNotEmpty() && uk.columns.all { name -> sourceColumns[key(name)]?.nullable == false }
            }?.columns
        val sourceOnly = s.columns.filter { key(it.name) !in targetColumns }.map { it.name }
        val targetOnly = t.columns.filter { key(it.name) !in sourceColumns }.map { it.name }
        val skipped = ArrayList<Pair<String, String>>()
        val excluded = ArrayList<String>()

        fun empty(status: String, problem: String) =
            Layout(emptyList(), 0, emptyMap(), sourceOnly, targetOnly, skipped, excluded, warnings, status, problem)

        val keyNames = keyColumns.orEmpty().map { key(it) }.toSet()
        val keys = ArrayList<Col>()
        for (name in keyColumns.orEmpty()) {
            val sc = sourceColumns[key(name)] ?: return empty("error", "The key column $name is not in the source table.")
            val tc = targetColumns[key(name)] ?: return empty("error", "The key column $name is not in the target table.")
            val st = classify(family, sc.type)
            val tt = classify(targetFamily, tc.type)
            if (!st.kind.keyable) return empty("noKey", "The key column ${sc.name} (${sc.type}) has a type that cannot be compared.")
            if (!keyPair(st.kind, tt.kind)) return empty("error", "The key column ${sc.name} has different types: ${sc.type} and ${tc.type}.")
            keys.add(Col(sc.name, tc.name, st, sc.type, tt))
        }
        val matchAll = keys.isEmpty()
        val others = ArrayList<Col>()
        val unmatched = ArrayList<Col>()
        for (sc in s.columns) {
            if (key(sc.name) in keyNames) continue
            val tc = targetColumns[key(sc.name)] ?: continue
            when {
                sc.generated != null || tc.generated != null -> skipped.add(sc.name to "generated")
                exclude.any { it.matches(sc.name) } -> excluded.add(sc.name)
                else -> {
                    val st = classify(family, sc.type)
                    val tt = classify(targetFamily, tc.type)
                    val col = Col(sc.name, tc.name, st, sc.type, tt)
                    when {
                        !compatible(st.kind, tt.kind) -> skipped.add(sc.name to "type")
                        !matchAll -> others.add(col)
                        // 키가 없으면 정렬할 수 있는 컬럼이 모두 키가 된다
                        keyPair(st.kind, tt.kind) -> keys.add(col)
                        else -> unmatched.add(col)
                    }
                }
            }
        }
        if (matchAll && keys.isEmpty()) {
            return empty("noKey", "The table has no key and no column that can be sorted, so its rows cannot be matched.")
        }
        val identity = t.columns.filter { it.identity != null }.associate { it.name to it.identity!! }
        val columns = keys + others + unmatched
        if (targetFamily == Family.ORACLE) {
            columns.filter { identity[it.targetName] == "ALWAYS" }.forEach {
                warnings.add("${it.targetName} is GENERATED ALWAYS AS IDENTITY: Oracle refuses its values in INSERT. " +
                    "Change it to GENERATED BY DEFAULT before you run the inserts.")
            }
        }
        targetOnly.mapNotNull { name -> t.columns.firstOrNull { it.name == name } }
            .filter { !it.nullable && it.default == null && it.identity == null && it.generated == null }
            .forEach { warnings.add("${it.name} is only in the target, NOT NULL and has no default: inserts will fail.") }
        return Layout(columns, keys.size, identity, sourceOnly, targetOnly, skipped, excluded, warnings,
            matchAll = matchAll, unmatched = unmatched.map { it.name })
    }

    fun classify(family: Family, type: String): ColumnType = when (family) {
        Family.ORACLE -> {
            val t = type.trim().uppercase()
            when (t.substringBefore('(').trim()) {
                "NUMBER", "FLOAT", "INTEGER", "INT", "SMALLINT", "DECIMAL", "NUMERIC" -> ColumnType(Kind.NUMBER)
                "BINARY_FLOAT", "BINARY_DOUBLE" -> ColumnType(Kind.FLOAT)
                "VARCHAR2", "VARCHAR" -> ColumnType(Kind.TEXT)
                "CHAR" -> ColumnType(Kind.TEXT, fixed = true)
                "NVARCHAR2" -> ColumnType(Kind.TEXT, national = true)
                "NCHAR" -> ColumnType(Kind.TEXT, national = true, fixed = true)
                "CLOB", "JSON" -> ColumnType(Kind.LOB)
                "NCLOB" -> ColumnType(Kind.LOB, national = true)
                "DATE" -> ColumnType(Kind.DATETIME)
                "RAW" -> ColumnType(Kind.BINARY)
                "BLOB" -> ColumnType(Kind.BLOB)
                "BOOLEAN" -> ColumnType(Kind.BOOL)
                else -> when {
                    t.startsWith("TIMESTAMP") && t.endsWith("WITH TIME ZONE") && !t.contains("LOCAL") -> ColumnType(Kind.TSTZ)
                    t.startsWith("TIMESTAMP") -> ColumnType(Kind.TIMESTAMP)
                    else -> ColumnType(Kind.UNSUPPORTED)
                }
            }
        }
        Family.POSTGRES -> {
            val t = type.trim().lowercase()
            when {
                t.endsWith("]") -> ColumnType(Kind.OTHER)
                t in setOf("smallint", "integer", "bigint", "smallserial", "serial", "bigserial") || t.startsWith("numeric") || t.startsWith("decimal") ->
                    ColumnType(Kind.NUMBER)
                t == "real" || t == "double precision" -> ColumnType(Kind.FLOAT)
                t.startsWith("character varying") || t.startsWith("varchar") || t in setOf("text", "citext", "name", "\"char\"") -> ColumnType(Kind.TEXT)
                t.startsWith("character") || t.startsWith("char") || t == "bpchar" -> ColumnType(Kind.TEXT, fixed = true)
                t == "bytea" -> ColumnType(Kind.BINARY)
                t == "boolean" -> ColumnType(Kind.BOOL)
                t == "date" -> ColumnType(Kind.DAY)
                t.startsWith("timestamp") && t.endsWith("with time zone") -> ColumnType(Kind.TSTZ)
                t.startsWith("timestamp") -> ColumnType(Kind.TIMESTAMP)
                t.startsWith("time") && t.endsWith("with time zone") -> ColumnType(Kind.OTHER)
                t.startsWith("time") -> ColumnType(Kind.TIME)
                t == "uuid" -> ColumnType(Kind.UUID)
                else -> ColumnType(Kind.OTHER)
            }
        }
        Family.MYSQL -> {
            val t = type.trim().lowercase()
            when (t.substringBefore('(').substringBefore(' ').trim()) {
                "tinyint", "smallint", "mediumint", "int", "integer", "bigint", "decimal", "numeric", "dec", "fixed", "year", "bool", "boolean" ->
                    ColumnType(Kind.NUMBER)
                "float", "double", "real" -> ColumnType(Kind.FLOAT)
                "char", "varchar", "tinytext", "text", "mediumtext", "longtext", "enum", "set" -> ColumnType(Kind.TEXT)
                "binary", "varbinary" -> ColumnType(Kind.BINARY)
                "tinyblob", "blob", "mediumblob", "longblob" -> ColumnType(Kind.BLOB)
                "date" -> ColumnType(Kind.DAY)
                "datetime", "timestamp" -> ColumnType(Kind.TIMESTAMP)
                "time" -> ColumnType(Kind.TIME)
                "bit" -> ColumnType(Kind.BIT)
                "json" -> ColumnType(Kind.OTHER)
                else -> ColumnType(Kind.UNSUPPORTED)
            }
        }
    }

    // ---------------------------------------------------------------------
    // 읽기

    /**
     * 읽는 SQL: 키 순서로. 이름은 늘 따옴표로 (스크립트에 보이지 않는다).
     * 키가 없으면(nullsFirst) 키 컬럼에 NULL이 있을 수 있어 NULL을 맨 앞으로 맞춘다 (MySQL은 원래 앞).
     * 조건은 괄호로 감싸고 줄을 바꿔 닫는다 (조건 끝의 -- 주석이 뒤를 먹지 않게)
     */
    fun select(
        family: Family, schema: String, table: String, columns: List<Pair<String, ColumnType>>, keyCount: Int,
        where: String? = null, nullsFirst: Boolean = false,
    ): String {
        val q = { name: String -> if (family == Family.MYSQL) "`" + name.replace("`", "``") + "`" else Ddl.doubleQuoted(name) }
        val nulls = if (nullsFirst && family != Family.MYSQL) " NULLS FIRST" else ""
        val order = columns.take(keyCount).joinToString(", ") { (name, type) ->
            (if (type.kind != Kind.TEXT) q(name) else when (family) {
                Family.ORACLE -> "NLSSORT(TO_NCHAR(${q(name)}), 'NLS_SORT=BINARY')"
                Family.POSTGRES -> "convert_to(${q(name)}, 'UTF8')"
                Family.MYSQL -> "CAST(CONVERT(${q(name)} USING utf8mb4) AS BINARY)"
            }) + nulls
        }
        val filter = if (where.isNullOrBlank()) "" else " WHERE ($where\n)"
        return "SELECT " + columns.joinToString(", ") { q(it.first) } + " FROM " + q(schema) + "." + q(table) + filter + " ORDER BY " + order
    }

    private object End

    /** 한쪽을 읽어 큐에 넣는다 (그 세션 스레드에서). 끝나면 End */
    private fun produce(session: Session, sql: String, types: List<ColumnType>, queue: ArrayBlockingQueue<Any>, stop: AtomicBoolean): Future<Unit> =
        session.call { c ->
            // PostgreSQL은 자동 커밋이면 결과를 한꺼번에 받으므로 잠시 끄고 커서로 나눠 받는다
            val restore = session.dbType == "postgres" && c.autoCommit
            if (restore) c.autoCommit = false
            try {
                c.createStatement(ResultSet.TYPE_FORWARD_ONLY, ResultSet.CONCUR_READ_ONLY).use { statement ->
                    // MySQL 드라이버는 Integer.MIN_VALUE일 때만 한 행씩 받는다 (아니면 다 받아 둔다)
                    statement.fetchSize = if (session.dbType == "mysql") Int.MIN_VALUE else 1000
                    session.track(statement)
                    try {
                        statement.executeQuery(sql).use { rs ->
                            while (!stop.get() && rs.next()) {
                                val row = Array(types.size) { i -> read(rs, i + 1, types[i]) }
                                while (!queue.offer(row, 100, TimeUnit.MILLISECONDS)) {
                                    if (stop.get()) break
                                }
                            }
                            // 남은 행을 다 읽지 않고 멈춘다 (MySQL은 닫을 때 남은 행을 다 읽는다)
                            if (stop.get()) runCatching { statement.cancel() }
                        }
                    } finally {
                        session.track(null)
                    }
                }
            } finally {
                if (restore) {
                    runCatching { c.rollback() }
                    runCatching { c.autoCommit = true }
                }
            }
            while (!stop.get() && !queue.offer(End, 100, TimeUnit.MILLISECONDS)) Unit
        }

    private fun compareTable(source: Session, target: Session, schema: String, plan: Plan, nextId: () -> Long, cancelled: () -> Boolean): Outcome {
        val stop = AtomicBoolean(false)
        val sourceQueue = ArrayBlockingQueue<Any>(QUEUE_SIZE)
        val targetQueue = ArrayBlockingQueue<Any>(QUEUE_SIZE)
        val sourceSql = select(plan.family, schema, plan.table, plan.columns.map { it.name to it.type }, plan.keyCount, plan.where, plan.matchAll)
        val targetSql = select(plan.targetFamily, plan.targetSchema, plan.targetTable, plan.columns.map { it.targetName to it.targetType }, plan.keyCount,
            plan.where, plan.matchAll)
        val sourceRead = produce(source, sourceSql, plan.columns.map { it.type }, sourceQueue, stop)
        val targetRead = produce(target, targetSql, plan.columns.map { it.targetType }, targetQueue, stop)

        fun next(queue: ArrayBlockingQueue<Any>, read: Future<Unit>): Array<String?>? {
            while (true) {
                val item = queue.poll(100, TimeUnit.MILLISECONDS)
                @Suppress("UNCHECKED_CAST")
                if (item != null) return if (item === End) null else item as Array<String?>
                if (cancelled()) throw SchemaModel.Cancelled()
                if (read.isDone) {
                    read.await() // 읽다가 난 오류
                    val last = queue.poll() ?: return null
                    @Suppress("UNCHECKED_CAST")
                    return if (last === End) null else last as Array<String?>
                }
            }
        }

        try {
            return merge(plan, { next(sourceQueue, sourceRead) }, { next(targetQueue, targetRead) }, nextId, cancelled)
        } catch (e: Throwable) {
            stop.set(true)
            if (e is SchemaModel.Cancelled) {
                source.cancel()
                target.cancel()
            }
            runCatching { sourceRead.get(30, TimeUnit.SECONDS) }
            runCatching { targetRead.get(30, TimeUnit.SECONDS) }
            throw e
        } finally {
            stop.set(true)
        }
    }

    // ---------------------------------------------------------------------
    // 맞대기

    private class Item(val values: Array<String?>, val key: Array<Any?>)

    /**
     * 키 순서로 오는 두 행 흐름을 맞댄다. DB 없이 부를 수 있다 (단위 테스트).
     * 원본 값은 대상 형식으로 바꿔 맞댄다. 키가 없으면(matchAll) 같은 키가 이어 올 수 있고 키가 같으면 같은 행이다
     */
    fun merge(plan: Plan, source: () -> Array<String?>?, target: () -> Array<String?>?, nextId: () -> Long, cancelled: () -> Boolean = { false }): Outcome {
        val order = keyOrder(plan)
        val outcome = Outcome()
        var lastSource: Item? = null
        var lastTarget: Item? = null
        // 키가 있으면 키가 같은 행이 다시 오면 순서를 어긴 것
        val strict = if (plan.matchAll) 0 else -1

        fun item(values: Array<String?>) = Item(values, Array(plan.keyCount) { sortKey(plan.keys[it].type, values[it]) })

        fun nextSource(): Item? {
            var values = source() ?: return null
            if (plan.converts) values = Array(values.size) { convert(values[it], plan.columns[it].type.kind, plan.columns[it].targetType.kind) }
            val item = item(values)
            lastSource?.let { if (order.compare(it.key, item.key) > strict) throw broken("source", plan, item) }
            lastSource = item
            outcome.sourceRows++
            return item
        }

        fun nextTarget(): Item? {
            val values = target() ?: return null
            val item = item(values)
            lastTarget?.let { if (order.compare(it.key, item.key) > strict) throw broken("target", plan, item) }
            lastTarget = item
            outcome.targetRows++
            return item
        }

        fun keep(change: String, s: Array<String?>?, t: Array<String?>?, changed: List<Int>) {
            if (outcome.rows.size >= plan.maxRows) return
            val (sql, warning) = when (change) {
                "insert" -> Statements.insert(plan, s!!)
                "update" -> Statements.update(plan, s!!, changed)
                else -> Statements.delete(plan, t!!)
            }
            outcome.rows.add(DiffRow(nextId(), change, s?.let { display(plan, it) }, t?.let { display(plan, it) }, changed, sql, warning))
        }

        var a = nextSource()
        var b = nextTarget()
        var steps = 0
        while (a != null || b != null) {
            if (++steps % 1024 == 0 && cancelled()) throw SchemaModel.Cancelled()
            val c = when {
                a == null -> 1
                b == null -> -1
                else -> order.compare(a.key, b.key)
            }
            when {
                c == 0 -> {
                    // 키가 없으면 정렬한 모든 컬럼이 같으니 같은 행 (나머지는 비교하지 않는 컬럼)
                    val changed = if (plan.matchAll) emptyList() else (plan.keyCount until plan.columns.size).filter { a!!.values[it] != b!!.values[it] }
                    if (changed.isEmpty()) {
                        outcome.same++
                    } else {
                        outcome.different++
                        keep("update", a!!.values, b!!.values, changed)
                    }
                    a = nextSource()
                    b = nextTarget()
                }
                c < 0 -> {
                    outcome.sourceOnly++
                    keep("insert", a!!.values, null, emptyList())
                    a = nextSource()
                }
                else -> {
                    outcome.targetOnly++
                    keep("delete", null, b!!.values, emptyList())
                    b = nextTarget()
                }
            }
        }
        return outcome
    }

    private fun broken(side: String, plan: Plan, item: Item): OrderBroken {
        val key = plan.keys.indices.joinToString(", ") { "${plan.keys[it].name}=${item.values[it]}" }.let { if (it.length > 300) it.take(300) + "…" else it }
        val why = if (plan.family != plan.targetFamily && plan.keys.any { it.type.kind == Kind.TEXT })
            " Text with characters beyond U+FFFF (emoji) can sort differently in Oracle." else ""
        return OrderBroken("The $side rows did not come in key order (at $key), so this table was not compared.$why")
    }

    private fun sortKey(type: ColumnType, value: String?): Any? = when (type.kind) {
        Kind.NUMBER, Kind.FLOAT -> value?.toBigDecimalOrNull() ?: value
        else -> value
    }

    /**
     * DB가 보내는 키 순서와 같은 비교: 문자열은 Oracle이 UTF-16 순서, 그 밖은 코드 포인트 순서.
     * 한쪽만 Oracle이면 코드 포인트 순서로 (U+FFFF 너머 글자가 U+E000~U+FFFF 글자와 같은 자리에 있을 때만 다르다: 그러면 순서를 어겼다고 멈춘다)
     */
    private fun keyOrder(plan: Plan): Comparator<Array<Any?>> {
        val codePoints = plan.family != Family.ORACLE || plan.targetFamily != Family.ORACLE
        val kinds = plan.keys.map { it.type.kind }
        return Comparator { x, y ->
            for (i in kinds.indices) {
                val a = x[i]
                val b = y[i]
                val c = when {
                    a == null && b == null -> 0
                    a == null -> -1
                    b == null -> 1
                    a is BigDecimal && b is BigDecimal -> a.compareTo(b)
                    kinds[i] == Kind.TEXT && codePoints -> compareCodePoints(a.toString(), b.toString())
                    else -> a.toString().compareTo(b.toString())
                }
                if (c != 0) return@Comparator c
            }
            0
        }
    }

    fun compareCodePoints(a: String, b: String): Int {
        var i = 0
        var j = 0
        while (i < a.length && j < b.length) {
            val x = a.codePointAt(i)
            val y = b.codePointAt(j)
            if (x != y) return x.compareTo(y)
            i += Character.charCount(x)
            j += Character.charCount(y)
        }
        return (a.length - i).compareTo(b.length - j)
    }

    private fun display(plan: Plan, values: Array<String?>): Array<String?> = Array(values.size) { i ->
        val value = values[i] ?: return@Array null
        val binary = plan.columns[i].type.kind == Kind.BINARY || plan.columns[i].type.kind == Kind.BLOB
        val text = if (binary) "0x$value" else value
        if (text.length > MAX_DISPLAY) text.take(MAX_DISPLAY) + "…" else text
    }

    // ---------------------------------------------------------------------
    // 값 읽기: 비교·정렬·문장에 같이 쓰는 글 (canonical)

    private val SECONDS = DateTimeFormatter.ofPattern("yyyy-MM-dd HH:mm:ss")
    private val CLOCK = DateTimeFormatter.ofPattern("HH:mm:ss")

    private fun fraction(nano: Int) = if (nano == 0) "" else "." + String.format(Locale.ROOT, "%09d", nano).trimEnd('0')

    fun dateTime(value: LocalDateTime): String = value.format(SECONDS) + fraction(value.nano)

    fun number(text: String): String = text.trim().toBigDecimalOrNull()?.stripTrailingZeros()?.toPlainString() ?: text.trim()

    fun floating(value: Double): String =
        if (value.isNaN() || value.isInfinite()) value.toString() else BigDecimal(value.toString()).stripTrailingZeros().toPlainString()

    fun hex(bytes: ByteArray): String {
        val digits = "0123456789ABCDEF"
        val out = StringBuilder(bytes.size * 2)
        for (b in bytes) {
            out.append(digits[(b.toInt() shr 4) and 0xF]).append(digits[b.toInt() and 0xF])
        }
        return out.toString()
    }

    fun read(rs: ResultSet, i: Int, type: ColumnType): String? = when (type.kind) {
        Kind.NUMBER -> rs.getString(i)?.let { number(it) }
        Kind.FLOAT -> rs.getDouble(i).let { if (rs.wasNull()) null else floating(it) }
        Kind.TEXT -> rs.getString(i)?.let { if (type.fixed) it.trimEnd(' ') else it }
        Kind.LOB, Kind.OTHER -> rs.getString(i)
        Kind.UUID -> rs.getString(i)?.lowercase()
        Kind.DATETIME, Kind.TIMESTAMP -> try {
            rs.getObject(i, LocalDateTime::class.java)?.let { dateTime(it) }
        } catch (e: Exception) {
            rs.getTimestamp(i)?.let { dateTime(it.toLocalDateTime()) }
        }
        Kind.TSTZ -> try {
            rs.getObject(i, OffsetDateTime::class.java)?.let { dateTime(it.withOffsetSameInstant(ZoneOffset.UTC).toLocalDateTime()) + " +00:00" }
        } catch (e: Exception) {
            rs.getString(i)
        }
        Kind.DAY -> try {
            rs.getObject(i, LocalDate::class.java)?.toString()
        } catch (e: Exception) {
            rs.getString(i)
        }
        Kind.TIME -> try {
            rs.getObject(i, LocalTime::class.java)?.let { it.format(CLOCK) + fraction(it.nano) }
        } catch (e: Exception) {
            rs.getString(i)
        }
        Kind.BINARY, Kind.BLOB -> rs.getBytes(i)?.let { hex(it) }
        Kind.BOOL -> rs.getBoolean(i).let { if (rs.wasNull()) null else it.toString() }
        Kind.BIT -> when (val value = rs.getObject(i)) {
            null -> null
            is Boolean -> if (value) "1" else "0"
            is ByteArray -> value.joinToString("") { Integer.toBinaryString(it.toInt() and 0xFF).padStart(8, '0') }.trimStart('0').ifEmpty { "0" }
            is Number -> java.lang.Long.toBinaryString(value.toLong())
            else -> value.toString()
        }
        Kind.UNSUPPORTED -> null
    }

    // ---------------------------------------------------------------------
    // 결과

    private fun tableResult(plan: Plan, o: Outcome, layout: Layout, selfReference: Boolean): Map<String, Any?> {
        val warnings = ArrayList<String>()
        if (o.sourceOnly > 0) warnings.addAll(layout.insertWarnings)
        if (plan.where != null && !plan.matchAll && (o.sourceOnly > 0 || o.targetOnly > 0)) {
            warnings.add("Only rows that meet the condition are compared: a row the condition picks on one side only shows as only in " +
                "that side, and its INSERT can hit a key that is already in the target.")
        }
        if (selfReference && plan.targetFamily != Family.MYSQL && (o.sourceOnly > 0 || o.targetOnly > 0)) {
            warnings.add("${plan.targetTable} has a foreign key to itself: rows that point to other rows may need another order.")
        }
        if (o.truncated) {
            warnings.add("Only the first ${o.rows.size} of ${o.differences} differences are listed and in the script. Compare again after you run it.")
        }
        return mapOf(
            "status" to if (o.differences == 0L) "same" else "different",
            "sourceRows" to o.sourceRows,
            "targetRows" to o.targetRows,
            "same" to o.same,
            "sourceOnly" to o.sourceOnly,
            "targetOnly" to o.targetOnly,
            "different" to o.different,
            "truncated" to o.truncated,
            "rows" to o.rows.map { row ->
                mapOf(
                    "id" to row.id,
                    "change" to row.change,
                    "source" to row.source?.toList(),
                    "target" to row.target?.toList(),
                    "changed" to row.changed,
                    "sql" to row.sql,
                    "warning" to row.warning,
                )
            },
            "after" to Statements.after(plan),
            "warnings" to warnings,
        )
    }

    // ---------------------------------------------------------------------
    // 문장

    object Statements {
        private val ORACLE_RESERVED = setOf(
            "ACCESS", "ADD", "ALL", "ALTER", "AND", "ANY", "AS", "ASC", "AUDIT", "BETWEEN", "BY", "CHAR", "CHECK", "CLUSTER", "COLUMN",
            "COMMENT", "COMPRESS", "CONNECT", "CREATE", "CURRENT", "DATE", "DECIMAL", "DEFAULT", "DELETE", "DESC", "DISTINCT", "DROP",
            "ELSE", "EXCLUSIVE", "EXISTS", "FILE", "FLOAT", "FOR", "FROM", "GRANT", "GROUP", "HAVING", "IDENTIFIED", "IMMEDIATE", "IN",
            "INCREMENT", "INDEX", "INITIAL", "INSERT", "INTEGER", "INTERSECT", "INTO", "IS", "LEVEL", "LIKE", "LOCK", "LONG",
            "MAXEXTENTS", "MINUS", "MLSLABEL", "MODE", "MODIFY", "NOAUDIT", "NOCOMPRESS", "NOT", "NOWAIT", "NULL", "NUMBER", "OF",
            "OFFLINE", "ON", "ONLINE", "OPTION", "OR", "ORDER", "PCTFREE", "PRIOR", "PUBLIC", "RAW", "RENAME", "RESOURCE", "REVOKE",
            "ROW", "ROWID", "ROWNUM", "ROWS", "SELECT", "SESSION", "SET", "SHARE", "SIZE", "SMALLINT", "START", "SUCCESSFUL", "SYNONYM",
            "SYSDATE", "TABLE", "THEN", "TO", "TRIGGER", "UID", "UNION", "UNIQUE", "UPDATE", "USER", "VALIDATE", "VALUES", "VARCHAR",
            "VARCHAR2", "VIEW", "WHENEVER", "WHERE", "WITH",
        )

        /** 스크립트에 쓰는 이름: 필요할 때만 따옴표 (MySQL은 늘 백틱) */
        fun quote(family: Family, name: String): String = when (family) {
            Family.ORACLE -> if (Regex("^[A-Z][A-Z0-9_$#]*$").matches(name) && name !in ORACLE_RESERVED) name else Ddl.doubleQuoted(name)
            Family.POSTGRES -> if (Regex("^[a-z_][a-z0-9_$]*$").matches(name) && name !in PostgresSync.reserved) name else Ddl.doubleQuoted(name)
            Family.MYSQL -> "`" + name.replace("`", "``") + "`"
        }

        private fun table(plan: Plan) = quote(plan.targetFamily, plan.targetSchema) + "." + quote(plan.targetFamily, plan.targetTable)

        private class TooLong(message: String) : RuntimeException(message)

        /** 원본 값 → 대상 DB의 리터럴 */
        fun literal(family: Family, kind: Kind, national: Boolean, value: String?): String {
            if (value == null) return "NULL"
            return when (kind) {
                Kind.NUMBER, Kind.FLOAT -> if (value.toBigDecimalOrNull() != null) value else text(family, false, value)
                Kind.TEXT, Kind.LOB, Kind.OTHER, Kind.UUID, Kind.UNSUPPORTED -> text(family, national, value)
                // Oracle DATE: 다른 DB의 timestamp에서 온 값은 소수 초가 있을 수 있다
                Kind.DATETIME -> if (family != Family.ORACLE) "'$value'"
                else if (value.contains('.')) "CAST(TIMESTAMP '$value' AS DATE)" else "TO_DATE('$value', 'YYYY-MM-DD HH24:MI:SS')"
                Kind.DAY -> if (family == Family.ORACLE) "DATE '$value'" else "'$value'"
                Kind.TIMESTAMP, Kind.TSTZ -> if (family == Family.ORACLE) "TIMESTAMP '$value'" else "'$value'"
                Kind.TIME -> "'$value'"
                Kind.BINARY, Kind.BLOB -> when (family) {
                    // SQL 문장의 RAW 리터럴은 2000바이트까지
                    Family.ORACLE -> if (value.length > 4000) throw TooLong("The value is longer than 2000 bytes, too long for an Oracle literal.") else "HEXTORAW('$value')"
                    Family.POSTGRES -> "decode('${value.lowercase()}', 'hex')"
                    Family.MYSQL -> "X'$value'"
                }
                Kind.BOOL -> if (family == Family.ORACLE) value.uppercase() else value
                Kind.BIT -> "b'$value'"
            }
        }

        private fun text(family: Family, national: Boolean, value: String): String = when (family) {
            Family.ORACLE -> {
                val prefix = if (national) "N" else ""
                // 문자열 리터럴은 4000바이트까지: 길면 1000글자씩 CLOB으로 이어 붙인다
                if (value.toByteArray(Charsets.UTF_8).size <= 4000) {
                    prefix + "'" + value.replace("'", "''") + "'"
                } else {
                    chunks(value, 1000).joinToString(" || ") { (if (national) "TO_NCLOB(" else "TO_CLOB(") + prefix + "'" + it.replace("'", "''") + "')" }
                }
            }
            Family.POSTGRES -> "'" + value.replace("'", "''") + "'"
            // 역슬래시는 sql_mode(NO_BACKSLASH_ESCAPES)에 따라 뜻이 달라지므로 그런 글은 16진수로
            Family.MYSQL -> if (value.any { it == '\\' || it.code == 0 }) "_utf8mb4 X'" + hex(value.toByteArray(Charsets.UTF_8)) + "'"
            else "'" + value.replace("'", "''") + "'"
        }

        private fun chunks(value: String, size: Int): List<String> {
            val out = ArrayList<String>()
            var i = 0
            while (i < value.length) {
                var end = minOf(i + size, value.length)
                if (end < value.length && Character.isHighSurrogate(value[end - 1])) end--
                out.add(value.substring(i, end))
                i = end
            }
            return out
        }

        /** 값은 이미 대상 형식의 글이다 ([merge]가 바꿔 둔다) */
        private fun lit(plan: Plan, index: Int, value: String?): String {
            val col = plan.columns[index]
            return literal(plan.targetFamily, col.targetType.kind, col.targetType.national, value)
        }

        private fun where(plan: Plan, values: Array<String?>) = (0 until plan.keyCount).joinToString(" AND ") {
            val name = quote(plan.targetFamily, plan.columns[it].targetName)
            if (values[it] == null) "$name IS NULL" else "$name = ${lit(plan, it, values[it])}"
        }

        private fun guarded(plan: Plan, values: Array<String?>, build: () -> String): Pair<String, String?> = try {
            build() to null
        } catch (e: TooLong) {
            val key = (0 until plan.keyCount).joinToString(", ") { "${plan.columns[it].name}=${values[it]}" }
            "-- WARNING: $key: ${e.message}" to e.message
        }

        fun insert(plan: Plan, values: Array<String?>): Pair<String, String?> = guarded(plan, values) {
            val names = plan.columns.joinToString(", ") { quote(plan.targetFamily, it.targetName) }
            val literals = plan.columns.indices.joinToString(", ") { lit(plan, it, values[it]) }
            val overriding = plan.targetFamily == Family.POSTGRES && plan.columns.any { plan.identity[it.targetName] == "ALWAYS" }
            "INSERT INTO ${table(plan)} ($names) " + (if (overriding) "OVERRIDING SYSTEM VALUE " else "") + "VALUES ($literals);"
        }

        fun update(plan: Plan, values: Array<String?>, changed: List<Int>): Pair<String, String?> = guarded(plan, values) {
            val set = changed.joinToString(", ") { "${quote(plan.targetFamily, plan.columns[it].targetName)} = ${lit(plan, it, values[it])}" }
            "UPDATE ${table(plan)} SET $set WHERE ${where(plan, values)};"
        }

        /** 키가 없으면 같은 행이 여럿일 수 있어 한 행만 지운다 */
        fun delete(plan: Plan, values: Array<String?>): Pair<String, String?> = guarded(plan, values) {
            val condition = where(plan, values)
            if (!plan.matchAll) "DELETE FROM ${table(plan)} WHERE $condition;"
            else when (plan.targetFamily) {
                Family.ORACLE -> "DELETE FROM ${table(plan)} WHERE $condition AND ROWNUM = 1;"
                Family.POSTGRES -> "DELETE FROM ${table(plan)} WHERE ctid = (SELECT ctid FROM ${table(plan)} WHERE $condition LIMIT 1);"
                Family.MYSQL -> "DELETE FROM ${table(plan)} WHERE $condition LIMIT 1;"
            }
        }

        /** INSERT를 실행한 뒤: PostgreSQL identity·serial 시퀀스를 들어간 값 뒤로 */
        fun after(plan: Plan): List<String> {
            if (plan.targetFamily != Family.POSTGRES) return emptyList()
            return plan.columns.filter { plan.identity[it.targetName] in setOf("ALWAYS", "BY DEFAULT", "SERIAL") }.map { col ->
                val name = table(plan).replace("'", "''")
                val column = quote(plan.targetFamily, col.targetName)
                "SELECT setval(pg_get_serial_sequence('$name', '${col.targetName.replace("'", "''")}'), " +
                    "COALESCE((SELECT MAX($column) FROM ${table(plan)}), 0) + 1, false);"
            }
        }
    }
}
