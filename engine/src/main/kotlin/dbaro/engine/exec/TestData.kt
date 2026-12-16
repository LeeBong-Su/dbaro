package dbaro.engine.exec

import dbaro.engine.exec.DataCompare.Kind
import dbaro.engine.exec.SqlText.Family
import dbaro.engine.int
import dbaro.engine.string
import dbaro.engine.stringOrNull
import java.math.BigDecimal
import java.math.RoundingMode
import java.sql.BatchUpdateException
import java.sql.Connection
import java.sql.PreparedStatement
import java.sql.SQLException
import java.sql.Statement
import java.sql.Time
import java.sql.Timestamp
import java.sql.Types
import java.time.LocalDate
import java.time.LocalDateTime
import java.time.LocalTime
import java.time.OffsetDateTime
import java.time.format.DateTimeFormatter
import java.time.temporal.ChronoUnit
import java.util.SplittableRandom
import java.util.UUID

/**
 * 테스트 데이터 만들기: 테이블 하나에 그럴듯한 행을 만든다.
 *
 * [plan]은 테이블(컬럼·키·외래 키·CHECK)을 읽어 컬럼마다 만드는 방법(generator)과 그 설정(options, 글)을 고른다.
 * 컬럼 이름과 형식으로 고른다: email → 이메일, phone·tel → 전화번호, *_yn CHAR(1) → Y·N, CHAR(8) *_ymd → 20240131,
 * 기본 키 숫자 → 지금 가장 큰 값 다음부터 차례로, 외래 키 → 부모 테이블에 있는 키 값, CHECK (col IN (...)) → 그 값 중 하나.
 * identity·자동 증가·생성 컬럼은 DB가 채우게 넣지 않는다.
 *
 * [prepare]·[run]은 앱이 고친 설정으로 행을 만든다: 미리보기, INSERT 스크립트, 바로 넣기(JDBC 배치, 묶음마다 세이브포인트).
 * 셀 값은 (seed, 행 번호, 컬럼)으로 정해진다: 같은 seed면 미리보기가 넣을 행의 앞부분과 같고, 나눠 넣어도 같은 행이 나온다.
 * 고유해야 하는 컬럼(기본 키·고유 키)은 행 번호로 만든다 (차례 수, 끝에 번호를 붙인 글, 하루씩 늘어나는 날짜).
 * 외래 키 컬럼만으로 된 복합 키(연결 테이블)는 부모 키의 조합을 겹치지 않게 고른다.
 */
internal object TestData {
    const val MAX_ROWS = 1_000_000
    const val PREVIEW_ROWS = 20
    const val MAX_SCRIPT_ROWS = 10_000
    const val MAX_CHUNK = 20_000
    private const val PARENT_SAMPLE = 10_000
    private const val BATCH = 500

    /** 컬럼 하나의 형식과 한계 */
    class ColumnInfo(
        val column: SchemaModel.Column,
        val kind: Kind,
        val national: Boolean,
        /** 글자 수 (bytes면 UTF-8 바이트 수). null이면 한계 없음 */
        val length: Int?,
        val bytes: Boolean,
        /** 숫자의 가장 큰·작은 값 (형식 범위). null이면 모름 */
        val max: BigDecimal?,
        val min: BigDecimal?,
        /** 소수 자릿수 */
        val scale: Int,
        /** MySQL enum·set, PostgreSQL enum 값 */
        val values: List<String>? = null,
    )

    /** 앱이 보낸 컬럼 설정 */
    class Spec(val name: String, val generator: String, val options: String, val nullPercent: Int, val unique: Boolean)

    fun interface Gen {
        fun value(row: Long, r: SplittableRandom, seed: Long): String?
    }

    class Col(val name: String, val info: ColumnInfo, val spec: Spec, val gen: Gen)

    /** 만들 준비가 된 테이블 (세션에 남겨 두고 같은 설정이면 다시 쓴다) */
    class Prepared(
        val key: String,
        val family: Family,
        val schema: String,
        val table: String,
        val columns: List<Col>,
        val errors: Map<String, String>,
        val notes: List<String>,
    )

    // ---------------------------------------------------------------------
    // 형식

    fun info(family: Family, column: SchemaModel.Column, values: List<String>? = null): ColumnInfo {
        val type = column.type
        val ct = DataCompare.classify(family, type)
        val lower = type.lowercase().trim()
        val base = lower.substringBefore('(').substringBefore(' ').trim()
        val args = Regex("""\(([^)]*)\)""").find(type)?.groupValues?.get(1)
        val first = args?.split(',')?.firstOrNull()?.let { Regex("""\d+""").find(it)?.value?.toIntOrNull() }
        var length: Int? = null
        var bytes = false
        var max: BigDecimal? = null
        var min: BigDecimal? = null
        var scale = 0
        var list = values
        when (ct.kind) {
            Kind.TEXT, Kind.LOB -> {
                length = first ?: when (base) {
                    "tinytext" -> 255
                    "char", "character", "bpchar", "nchar" -> 1
                    else -> null
                }
                if (family == Family.ORACLE && !ct.national && ct.kind == Kind.TEXT && args?.uppercase()?.contains("CHAR") != true) bytes = true
                if (family == Family.MYSQL && (base == "enum" || base == "set")) {
                    list = Regex("""'((?:[^']|'')*)'""").findAll(type).map { it.groupValues[1].replace("''", "'") }.toList()
                    length = null
                }
            }
            Kind.NUMBER -> {
                val unsigned = lower.contains("unsigned")
                val intMax: Long? = when (base) {
                    "tinyint" -> if (unsigned) 255L else 127L
                    "smallint", "smallserial", "int2" -> if (unsigned) 65_535L else 32_767L
                    "mediumint" -> if (unsigned) 16_777_215L else 8_388_607L
                    "int", "integer", "serial", "int4" -> if (unsigned) 4_294_967_295L else 2_147_483_647L
                    "bigint", "bigserial", "int8" -> Long.MAX_VALUE
                    "year" -> 2155L
                    "bool", "boolean" -> 1L
                    else -> null
                }
                if (intMax != null) {
                    max = BigDecimal.valueOf(intMax)
                    min = when {
                        base == "year" -> BigDecimal.valueOf(1901)
                        unsigned || base == "bool" || base == "boolean" -> BigDecimal.ZERO
                        else -> BigDecimal.valueOf(intMax).negate()
                    }
                } else if (args != null) {
                    val parts = args.split(',').map { it.trim() }
                    val precision = if (parts[0] == "*") 38 else parts[0].toIntOrNull()
                    scale = parts.getOrNull(1)?.toIntOrNull()?.coerceAtLeast(0) ?: 0
                    if (precision != null && precision > scale) {
                        max = BigDecimal.TEN.pow(precision - scale).subtract(BigDecimal.ONE.movePointLeft(scale))
                        min = if (unsigned) BigDecimal.ZERO else max.negate()
                    } else if (precision != null) {
                        max = BigDecimal.ONE.subtract(BigDecimal.ONE.movePointLeft(scale))
                        min = max.negate()
                    }
                }
            }
            Kind.BINARY -> length = first
            Kind.BIT -> length = first ?: 1
            else -> {}
        }
        return ColumnInfo(column, ct.kind, ct.national, length, bytes, max, min, scale, list)
    }

    // ---------------------------------------------------------------------
    // 계획: 컬럼마다 만드는 방법 고르기

    fun plan(
        type: String, c: Connection, schema: String, tableName: String, locale: String,
        cancelled: () -> Boolean, track: (Statement?) -> Unit,
    ): Map<String, Any?> {
        val family = SqlText.family(type) ?: throw SQLException("Test data supports Oracle, Tibero, PostgreSQL, MySQL and MariaDB.")
        val table = readTable(type, c, schema, tableName, cancelled, track)
        val ko = locale.startsWith("ko")
        val today = LocalDate.now()
        val notes = ArrayList<String>()
        val rowCount = scalar(c, "SELECT COUNT(*) FROM " + qualified(family, schema, table.name))?.toLongOrNull()

        val keys = uniqueKeys(table)
        val foreignOf = HashMap<String, SchemaModel.Constraint>()
        for (fk in table.constraints.filter { it.kind == 'R' }) for (col in fk.columns) foreignOf.putIfAbsent(col, fk)
        // 단일 컬럼 고유 키 + 외래 키가 아닌 컬럼이 있는 복합 키는 그 컬럼 하나를 고유하게
        val unique = HashSet<String>()
        for (key in keys) {
            if (key.size == 1) unique.add(key[0])
        }
        for (key in keys.filter { it.size > 1 }) {
            if (key.any { it in unique }) continue
            if (key.all { it in foreignOf }) continue // 부모 키 조합으로
            val pick = key.firstOrNull { it !in foreignOf } ?: continue
            unique.add(pick)
        }

        val parentRows = HashMap<String, Int>()
        val columns = ArrayList<Map<String, Any?>>()
        for (col in table.columns) {
            if (cancelled()) throw SchemaModel.Cancelled()
            val enumValues = if (family == Family.POSTGRES && DataCompare.classify(family, col.type).kind == Kind.OTHER) pgEnum(c, col.type) else null
            val info = info(family, col, enumValues)
            val keyText = buildList {
                if (table.constraints.any { it.kind == 'P' && col.name in it.columns }) add("PK")
                else if (keys.any { col.name in it }) add("UK")
                if (col.name in foreignOf) add("FK")
            }.joinToString(" ")
            val fk = foreignOf[col.name]
            var generator: String
            var options = ""
            var locked = false
            var note: String? = null
            val default = col.default?.lowercase().orEmpty()
            when {
                col.generated != null -> {
                    generator = "default"; locked = true
                }
                col.identity == "ALWAYS" -> {
                    generator = "default"; locked = true
                }
                col.identity != null || default.contains("nextval") || default.contains(".nextval") || default.contains("iseq$$") -> generator = "default"
                fk != null -> {
                    val refSchema = fk.refSchema ?: schema
                    val refTable = fk.refTable ?: ""
                    val parentKey = "$refSchema.$refTable"
                    val count = parentRows.getOrPut(fk.name) {
                        runCatching { parentSample(c, family, fk, refSchema, table, 1).size }.getOrDefault(-1)
                    }
                    generator = "foreign"
                    options = foreignText(fk, schema)
                    val self = refSchema.equals(schema, true) && refTable.equals(table.name, true)
                    if (count == 0 && !self) {
                        note = "The parent table $parentKey has no rows: fill it first."
                        if (col.nullable) generator = "null"
                    } else if (count == 0) {
                        if (col.nullable) generator = "null"
                    }
                }
                info.kind == Kind.UNSUPPORTED -> {
                    generator = if (col.nullable || col.default != null) "default" else "null"
                    note = "DBaro cannot make values of type ${col.type}."
                }
                else -> {
                    val start = if (col.name in unique && info.kind == Kind.NUMBER) {
                        scalar(c, "SELECT MAX(" + quoteAlways(family, col.name) + ") FROM " + qualified(family, schema, table.name))
                            ?.toBigDecimalOrNull()?.let { it.setScale(0, RoundingMode.FLOOR) + BigDecimal.ONE }
                    } else null
                    val check = checkValues(table, col.name)
                    val suggestion = if (check != null && col.name !in unique) check
                    else suggest(col.name, table.name, info, col.name in unique, start ?: BigDecimal.ONE, rowCount ?: 0L, ko, today)
                    generator = suggestion.first
                    options = suggestion.second
                }
            }
            columns.add(
                mapOf(
                    "name" to col.name,
                    "type" to col.type,
                    "nullable" to col.nullable,
                    "key" to keyText,
                    "generator" to generator,
                    "options" to options,
                    "nullPercent" to 0,
                    "unique" to (col.name in unique),
                    "locked" to locked,
                    "identity" to (col.identity != null),
                    "generated" to (col.generated != null),
                    "hasDefault" to (col.default != null),
                    "note" to note,
                ),
            )
            note?.let { notes.add("${col.name}: $it") }
        }
        for (k in keys.filter { it.size > 1 && it.any { c -> c in foreignOf } }) {
            val others = k.filter { it !in foreignOf }
            val numeric = others.singleOrNull()?.let { o -> table.columns.firstOrNull { it.name == o } }
                ?.let { DataCompare.classify(family, it.type).kind == Kind.NUMBER } == true
            if (others.isEmpty()) notes.add("${k.joinToString(", ")}: made from combinations of the parent keys, so each combination appears once.")
            else if (numeric) notes.add("${others[0]} is numbered within each ${k.filter { it in foreignOf }.joinToString(", ")}, so each pair appears once.")
        }
        return mapOf(
            "schema" to schema,
            "table" to table.name,
            "rowCount" to rowCount,
            "columns" to columns,
            "notes" to notes,
            "maxRows" to MAX_ROWS,
            "maxScriptRows" to MAX_SCRIPT_ROWS,
        )
    }

    private fun readTable(type: String, c: Connection, schema: String, name: String, cancelled: () -> Boolean, track: (Statement?) -> Unit): SchemaModel.Table {
        val snapshot = SchemaModel.read(type, c, SchemaModel.Request(schema, setOf("TABLE"), emptyList(), cancelled, listOf(name), track))
        return snapshot.tables.values.firstOrNull { it.name == name }
            ?: snapshot.tables.values.firstOrNull { it.name.equals(name, true) }
            ?: throw SQLException("Table $schema.$name was not found.")
    }

    /** 기본 키·고유 키·고유 인덱스 (컬럼 이름 목록, 식 인덱스 빼고) */
    private fun uniqueKeys(table: SchemaModel.Table): List<List<String>> {
        val names = table.columns.map { it.name }.toSet()
        val keys = ArrayList<List<String>>()
        for (k in table.constraints.filter { it.kind == 'P' || it.kind == 'U' }) if (k.columns.isNotEmpty()) keys.add(k.columns)
        for (i in table.indexes.filter { it.unique }) if (i.columns.isNotEmpty() && i.columns.all { it in names }) keys.add(i.columns)
        return keys.distinct()
    }

    private fun foreignText(fk: SchemaModel.Constraint, schema: String): String {
        val owner = fk.refSchema?.takeIf { !it.equals(schema, true) }?.let { "$it." } ?: ""
        return owner + (fk.refTable ?: "") + "(" + fk.refColumns.joinToString(", ") + ")"
    }

    /** CHECK (col IN ('A', 'B')) · col = ANY (ARRAY[...]) · BETWEEN · >= <= 에서 값 */
    private fun checkValues(table: SchemaModel.Table, column: String): Pair<String, String>? {
        val name = Regex.escape(column)
        val ref = """(?:["`]?$name["`]?|\(+["`]?$name["`]?\)*(?:::[\w ]+)?)"""
        for (check in table.constraints.filter { it.kind == 'C' }) {
            val text = (check.condition ?: check.definition ?: continue).replace('\n', ' ').replace("\\'", "'")
            if (!Regex("""(^|[^\w])"?$name"?([^\w]|$)""", RegexOption.IGNORE_CASE).containsMatchIn(text)) continue
            if (Regex("""json_valid\s*\(\s*$ref\s*\)""", RegexOption.IGNORE_CASE).containsMatchIn(text) ||
                Regex("""$ref\s+IS\s+JSON""", RegexOption.IGNORE_CASE).containsMatchIn(text)) return "json" to ""
            if (Regex("""IS\s+NOT\s+NULL\s*\)?\s*$""", RegexOption.IGNORE_CASE).containsMatchIn(text) && !text.contains("IN", true)) continue
            val inList = Regex("""$ref\s+IN\s*\(([^)]*)\)""", RegexOption.IGNORE_CASE).find(text)?.groupValues?.get(1)
                ?: Regex("""$ref\s*=\s*ANY\s*\(+\s*ARRAY\s*\[([^\]]*)]""", RegexOption.IGNORE_CASE).find(text)?.groupValues?.get(1)
            if (inList != null) {
                val quoted = Regex("""'((?:[^']|'')*)'""").findAll(inList).map { it.groupValues[1].replace("''", "'") }.toList()
                val values = quoted.ifEmpty { inList.split(',').map { it.trim().substringBefore("::") }.filter { it.toBigDecimalOrNull() != null } }
                if (values.isNotEmpty()) return "list" to values.joinToString(", ")
            }
            Regex("""$ref\s+BETWEEN\s+\(?(-?[\d.]+)\)?(?:::\w+)?\s+AND\s+\(?(-?[\d.]+)""", RegexOption.IGNORE_CASE).find(text)?.let {
                return "number" to "${it.groupValues[1]}..${it.groupValues[2]}"
            }
            val low = Regex("""$ref\s*(>=?)\s*\(?(-?[\d.]+)""", RegexOption.IGNORE_CASE).find(text)
            val high = Regex("""$ref\s*(<=?)\s*\(?(-?[\d.]+)""", RegexOption.IGNORE_CASE).find(text)
            if (low != null || high != null) {
                val from = low?.let { m -> m.groupValues[2].toBigDecimal().let { if (m.groupValues[1] == ">") it + BigDecimal.ONE else it } } ?: BigDecimal.ZERO
                val to = high?.let { m -> m.groupValues[2].toBigDecimal().let { if (m.groupValues[1] == "<") it - BigDecimal.ONE else it } }
                    ?: from.max(BigDecimal.ZERO) + BigDecimal.valueOf(1000)
                return "number" to "${from.toPlainString()}..${to.toPlainString()}"
            }
        }
        return null
    }

    private fun pgEnum(c: Connection, type: String): List<String>? = runCatching {
        val clean = type.replace("\"", "")
        val name = clean.substringAfterLast('.')
        val owner = clean.substringBeforeLast('.', "")
        val sql = """
            SELECT e.enumlabel FROM pg_catalog.pg_type t
              JOIN pg_catalog.pg_enum e ON e.enumtypid = t.oid
              JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace
             WHERE t.typname = ?${if (owner.isNotEmpty()) " AND n.nspname = ?" else ""}
             ORDER BY e.enumsortorder
        """.trimIndent()
        c.prepareStatement(sql).use { ps ->
            ps.setString(1, name)
            if (owner.isNotEmpty()) ps.setString(2, owner)
            ps.executeQuery().use { rs -> buildList { while (rs.next()) add(rs.getString(1)) } }
        }.ifEmpty { null }
    }.getOrNull()

    private fun scalar(c: Connection, sql: String): String? = runCatching {
        c.createStatement().use { st ->
            st.queryTimeout = 15
            st.executeQuery(sql).use { rs -> if (rs.next()) rs.getString(1) else null }
        }
    }.getOrNull()

    /** 컬럼 이름과 형식으로 고르는 방법과 설정 */
    fun suggest(
        name: String, table: String, info: ColumnInfo, unique: Boolean, start: BigDecimal, rowCount: Long, ko: Boolean, today: LocalDate,
    ): Pair<String, String> {
        val n = name.lowercase()
        val words = n.replace(Regex("([a-z])([A-Z])"), "$1_$2").split('_', ' ', '-', '$', '#').filter { it.isNotEmpty() }
        fun has(vararg w: String) = w.any { it in words }
        fun part(vararg s: String) = s.any { n.contains(it) }
        val length = info.length
        val t = table.lowercase()
        info.values?.takeIf { it.isNotEmpty() }?.let { return "list" to it.joinToString(", ") }
        val years = today.minusYears(3)
        val dateRange = when {
            part("birth", "bday", "dob") -> "1960-01-01..2005-12-31"
            part("expire", "expiry", "due", "until") || has("end", "exp", "to") -> "${today}..${today.plusYears(1)}"
            else -> "$years..$today"
        }
        fun dateFormat(): String? = when {
            length == null -> null
            length == 8 && (part("ymd", "yyyymmdd", "date") || has("dt", "de", "ymd")) -> "yyyyMMdd"
            length == 6 && (part("yyyymm") || has("ym", "month", "mm")) -> "yyyyMM"
            length == 14 && (part("dtm", "dttm", "datetime", "yyyymmddhh") || has("dt", "time", "ts")) -> "yyyyMMddHHmmss"
            length == 10 && (part("date") || has("dt", "ymd")) -> "yyyy-MM-dd"
            length == 19 && (part("date", "time") || has("dt", "dtm", "ts")) -> "yyyy-MM-dd HH:mm:ss"
            length == 4 && has("year", "yyyy", "yr") -> "yyyy"
            length == 4 && (has("hhmm", "time", "tm")) -> "HHmm"
            length == 6 && (has("hhmmss", "time", "tm")) -> "HHmmss"
            else -> null
        }
        when (info.kind) {
            Kind.NUMBER, Kind.FLOAT -> {
                if (unique) return "sequence" to start.toPlainString()
                if (info.kind == Kind.NUMBER && info.scale == 0) {
                    val digits = info.max?.toPlainString()?.length
                    if (digits == 8 && (part("ymd", "date") || has("dt"))) return "date" to "$dateRange | yyyyMMdd"
                    if (digits == 6 && (part("yyyymm") || has("ym"))) return "date" to "$dateRange | yyyyMM"
                }
                val flag = (info.max == BigDecimal.ONE || info.max == BigDecimal.valueOf(9) || info.max == BigDecimal.valueOf(127)) &&
                    (has("yn", "flag", "use", "del", "deleted", "active", "enabled", "is") || n.startsWith("is") || n.endsWith("yn"))
                if (flag || info.column.type.lowercase().replace(" ", "").startsWith("tinyint(1)")) return "boolean" to ""
                val range = when {
                    has("price", "amount", "amt", "cost", "fee", "salary", "sal", "pay", "balance", "total", "tot", "won", "krw", "usd",
                        "revenue", "sales", "budget", "income", "charge") -> "1000..1000000"
                    has("qty", "quantity", "count", "cnt", "stock", "inventory", "num") -> "1..100"
                    has("rate", "ratio", "pct", "percent", "discount", "dc") -> "0..100"
                    has("age") -> "18..80"
                    has("year", "yyyy", "yr") -> "${today.year - 10}..${today.year}"
                    has("month", "mon", "mm") -> "1..12"
                    has("day", "dd") -> "1..28"
                    has("hour", "hh") -> "0..23"
                    has("score", "point", "pt") -> "0..100"
                    has("grade", "rank", "level", "lvl", "priority") -> "1..10"
                    has("lat", "latitude") -> "33.1..38.5"
                    has("lng", "lon", "longitude") -> "126.1..129.5"
                    has("seq", "sort", "order", "ord", "no", "idx", "line") -> "1..100"
                    else -> "1..10000"
                }
                return "number" to clampRange(range, info)
            }
            Kind.TEXT, Kind.LOB -> {
                if (info.column.type.lowercase().contains("json") || has("json")) return "json" to ""
                if (info.kind == Kind.LOB) return "text" to (if (unique) "" else "50..300")
                dateFormat()?.let { f ->
                    if (unique) return "date" to "$years..$today | $f"
                    return "date" to (if (f.startsWith("HH")) "09:00..18:00 | $f" else "$dateRange | $f")
                }
                val lim = length ?: Int.MAX_VALUE
                val flag = n.endsWith("yn") || has("yn", "flag", "useyn", "delyn") || ((n.startsWith("is") || has("use", "del", "deleted", "active", "enabled")) && lim <= 1)
                if (flag && !unique) return "list" to "Y, N"
                if (has("gender", "sex") && !unique) return "list" to (if (lim >= 1) "M, F" else "")
                when {
                    part("email", "mail") -> return "email" to ""
                    has("phone", "tel", "mobile", "hp", "cell", "fax", "contact", "telno", "phoneno") || part("phone", "mobile") -> return "phone" to ""
                    has("zip", "zipcode", "postcode", "postal", "post") || part("zipcode", "postcode") -> return "zip" to ""
                    part("address", "addr") -> return "address" to ""
                    has("city", "location", "loc", "region", "area", "place") -> return "city" to ""
                    has("job", "position", "pos", "jikgub", "jikwi") && !unique ->
                        return "list" to fitList(lim, info.bytes, if (ko) Words.jobsKo else Words.jobsEn)
                    (has("country", "nation") || part("country")) && !unique -> return "list" to fitList(lim, info.bytes, if (ko) Words.countriesKo else Words.countriesEn)
                    (part("dept", "department") && (has("name", "nm") || words.size == 1)) && !unique ->
                        return "list" to fitList(lim, info.bytes, if (ko) Words.departmentsKo else Words.departmentsEn)
                    part("company", "corp", "vendor", "supplier", "client", "biz", "cust_nm", "customer_name") && !part("id", "cd", "code", "no") ->
                        return "company" to ""
                    (part("product", "goods", "item", "prod") && (has("name", "nm") || words.size == 1)) && !unique ->
                        return "list" to fitList(lim, info.bytes, if (ko) Words.productsKo else Words.productsEn)
                    has("first", "fname", "given", "firstname") || part("first_name", "firstname") -> return "firstName" to ""
                    has("last", "lname", "surname", "family", "lastname") || part("last_name", "lastname") -> return "lastName" to ""
                    has("name", "nm", "ename", "fullname", "username") && !part("file", "table", "column", "host", "db", "schema", "domain") ->
                        return "name" to ""
                    has("url", "link", "homepage", "website", "site", "uri", "image", "img", "photo") -> return "url" to ""
                    has("ip") || part("ip_addr", "ipaddr") -> return "ip" to ""
                    (has("uuid", "guid")) && lim >= 32 -> return "uuid" to ""
                    has("password", "pwd", "passwd", "pw") -> return "pattern" to fitPattern("{X}{X}{X}{X}{X}{X}{X}{X}{X}{X}{X}{X}", lim)
                    has("title", "subject", "headline", "summary") -> return "text" to range(10, 40, lim)
                    has("desc", "description", "memo", "remark", "remarks", "note", "notes", "comment", "comments", "content", "contents",
                        "body", "text", "msg", "message", "reason", "detail", "etc", "bigo") -> return "text" to range(20, 200, lim)
                    !unique && (has("status", "stat", "state", "sts", "type", "kind", "gubun", "gbn", "div", "cls", "category", "cat", "grade", "level", "lvl", "role")) -> {
                        val candidates = if (has("status", "stat", "state", "sts"))
                            listOf(listOf("ACTIVE", "INACTIVE", "PENDING"), listOf("READY", "DONE", "FAIL"), listOf("01", "02", "03"), listOf("A", "I", "P"))
                        else listOf(listOf("01", "02", "03"), listOf("1", "2", "3"))
                        return "list" to (candidates.firstOrNull { c -> c.all { it.length <= lim } } ?: candidates.last()).joinToString(", ")
                    }
                    has("id", "login", "account", "userid", "user", "loginid") && !has("no", "seq") ->
                        return "pattern" to fitPattern(if (unique) "user{n+$rowCount}" else "user{#}{#}{#}{#}", lim)
                    has("code", "cd") || n.endsWith("cd") || n.endsWith("code") -> {
                        if (unique) return "pattern" to codePattern(lim, rowCount)
                        return "pattern" to fitPattern("{A}{#}{#}{#}", lim)
                    }
                }
                if (unique) return "pattern" to codePattern(lim, rowCount, n)
                if (lim <= 3) return "pattern" to "{A}".repeat(lim.coerceAtMost(3))
                return "text" to range(5, 30, lim)
            }
            Kind.DATETIME, Kind.DAY, Kind.TIMESTAMP, Kind.TSTZ -> return "date" to dateRange
            Kind.TIME -> return "date" to "09:00..18:00"
            Kind.BOOL -> return "boolean" to ""
            Kind.BIT -> return if ((info.length ?: 1) == 1) "boolean" to "" else "number" to "0..${(1L shl (info.length!!.coerceAtMost(62))) - 1}"
            Kind.UUID -> return "uuid" to ""
            Kind.BINARY, Kind.BLOB -> return if (part("uuid", "guid") && info.length == 16) "uuid" to "" else "bytes" to ""
            Kind.OTHER -> {
                val tl = info.column.type.lowercase()
                return when {
                    tl.startsWith("json") -> "json" to ""
                    tl == "inet" || tl == "cidr" -> "ip" to ""
                    else -> (if (info.column.nullable) "null" else "fixed") to ""
                }
            }
            Kind.UNSUPPORTED -> return "null" to ""
        }
    }

    private fun range(from: Int, to: Int, limit: Int): String {
        val high = to.coerceAtMost(limit)
        val low = from.coerceAtMost(high)
        return "$low..$high"
    }

    private fun clampRange(range: String, info: ColumnInfo): String {
        val (a, b) = range.split("..").map { it.toBigDecimal() }
        var low = a
        var high = b
        info.max?.let { if (high > it) high = it; if (low > it) low = BigDecimal.ZERO.max(info.min ?: BigDecimal.ZERO) }
        info.min?.let { if (low < it) low = it }
        if (low > high) low = high
        val scale = info.scale
        fun show(v: BigDecimal) = if (scale > 0 && v.scale() <= 0) v.setScale(scale).toPlainString() else v.stripTrailingZeros().toPlainString()
        return show(low) + ".." + show(high)
    }

    private fun fitList(limit: Int, bytes: Boolean, values: List<String>): String {
        val fits = values.filter { (if (bytes) it.toByteArray(Charsets.UTF_8).size else it.length) <= limit }
        return (fits.ifEmpty { values.map { it.take(limit) }.distinct() }).joinToString(", ")
    }

    private fun fitPattern(pattern: String, limit: Int): String {
        if (limit == Int.MAX_VALUE) return pattern
        // 자리 표시 하나가 한 글자 ({n...}은 숫자 자리 수만큼이라 넉넉히 둔다)
        val tokens = Regex("""\{[^}]*}|.""").findAll(pattern).map { it.value }.toList()
        val out = StringBuilder()
        var used = 0
        for (t in tokens) {
            val width = if (t.startsWith("{n")) 7 else 1
            if (used + width > limit) break
            out.append(t)
            used += width
        }
        if (pattern.contains("{n") && !out.contains("{n")) return "{n+0}"
        return out.toString()
    }

    private fun codePattern(limit: Int, rowCount: Long, name: String = ""): String {
        val prefix = name.split('_').firstOrNull { it.isNotEmpty() && it.all { ch -> ch in 'a'..'z' } }?.take(8)
        return when {
            prefix != null && limit >= prefix.length + 8 -> "${prefix}_{n+$rowCount}"
            limit >= 8 -> "C{n+$rowCount:${(limit - 1).coerceAtMost(7)}}"
            else -> "{n+$rowCount:$limit}"
        }
    }

    // ---------------------------------------------------------------------
    // 준비: 설정을 읽어 만들 수 있게

    fun specs(params: Map<String, Any?>): List<Spec> = (params["columns"] as? List<*>).orEmpty().mapNotNull { item ->
        val m = item as? Map<*, *> ?: return@mapNotNull null
        val name = m["name"] as? String ?: return@mapNotNull null
        Spec(
            name,
            (m["generator"] as? String)?.ifEmpty { null } ?: "default",
            m["options"] as? String ?: "",
            ((m["nullPercent"] as? Number)?.toInt() ?: 0).coerceIn(0, 100),
            m["unique"] as? Boolean ?: false,
        )
    }

    fun prepare(
        type: String, c: Connection, params: Map<String, Any?>, previous: Prepared?,
        cancelled: () -> Boolean, track: (Statement?) -> Unit,
    ): Prepared {
        val family = SqlText.family(type) ?: throw SQLException("Test data supports Oracle, Tibero, PostgreSQL, MySQL and MariaDB.")
        val schema = params.string("schema")
        val tableName = params.string("table")
        val specs = specs(params)
        val total = (params["total"] as? Number)?.toLong()?.coerceIn(1, MAX_ROWS.toLong()) ?: MAX_ROWS.toLong()
        val locale = params.stringOrNull("locale") ?: "en"
        val key = listOf(schema, tableName, locale, total.toString()).joinToString("\u0001") + "\u0002" +
            specs.joinToString("\u0001") { listOf(it.name, it.generator, it.options, it.nullPercent, it.unique).joinToString("\u0003") }
        if (previous != null && previous.key == key) return previous

        val table = readTable(type, c, schema, tableName, cancelled, track)
        val ko = locale.startsWith("ko")
        val errors = LinkedHashMap<String, String>()
        val notes = ArrayList<String>()
        val byName = table.columns.associateBy { it.name }
        val ctx = Context(family, ko, LocalDate.now(), total)

        // 외래 키 무리: 같은 제약의 컬럼은 같은 부모 행에서
        val foreignSpecs = specs.filter { it.generator == "foreign" }
        val groups = LinkedHashMap<String, ForeignGroup>()
        for (spec in foreignSpecs) {
            val fk = table.constraints.firstOrNull { it.kind == 'R' && spec.name in it.columns }
            if (fk == null) {
                errors[spec.name] = "This column has no foreign key."
                continue
            }
            if (groups.containsKey(fk.name)) continue
            if (cancelled()) throw SchemaModel.Cancelled()
            val refSchema = fk.refSchema ?: schema
            val sample = try {
                parentSample(c, family, fk, refSchema, table, PARENT_SAMPLE)
            } catch (e: SQLException) {
                fk.columns.forEach { errors[it] = "Could not read ${foreignText(fk, schema)}: ${e.message}" }
                continue
            }
            groups[fk.name] = ForeignGroup(groups.size, fk, sample)
        }
        // 자기 참조: 부모 키가 이번에 차례로 만드는 컬럼이면 앞서 만든 행도 고른다
        for (g in groups.values) {
            val fk = g.fk
            val self = (fk.refSchema ?: schema).equals(schema, true) && fk.refTable.equals(table.name, true)
            if (self && fk.refColumns.size == 1) {
                val ref = specs.firstOrNull { it.name == fk.refColumns[0] }
                if (ref != null && (ref.generator == "sequence" || (ref.generator == "number" && ref.unique))) {
                    runCatching { sequenceOf(ref) }.getOrNull()?.let { g.selfSequence = it }
                }
            }
        }
        // 외래 키가 든 고유 키: 부모 키(와 차례 수 하나)의 조합으로 겹치지 않게.
        // (order_id, line_no)면 주문마다 line_no를 시작 값부터 몇 개씩 (테이블 전체로 늘리면 NUMBER(3)을 넘는다)
        val sequences = HashMap<String, SeqDim>()
        for (key in uniqueKeys(table)) {
            val keySpecs = key.map { k -> specs.firstOrNull { it.name == k } }
            if (keySpecs.any { it == null || it.generator == "default" }) continue
            val foreignNames = keySpecs.filterNotNull().filter { it.generator == "foreign" }.map { it.name }
            if (foreignNames.isEmpty()) continue
            val others = keySpecs.filterNotNull().filter { it.generator != "foreign" }
            if (others.size > 1) continue
            val seq = others.firstOrNull()
            if (seq != null && (seq.generator != "sequence" || sequences.containsKey(seq.name))) continue
            val keyGroups = groups.values.filter { g -> g.fk.columns.any { it in foreignNames } }
            if (keyGroups.isEmpty() || keyGroups.any { it.combo != null || it.selfSequence != null }) continue
            val sizes = keyGroups.map { it.sample.size.toLong() }.toMutableList()
            val parents = sizes.fold(1L) { a, b -> if (b <= 0) 0 else if (a > Long.MAX_VALUE / b) Long.MAX_VALUE else a * b }
            var numbering: Pair<BigDecimal, BigDecimal>? = null
            if (seq != null) {
                numbering = try {
                    sequenceOf(seq)
                } catch (e: IllegalArgumentException) {
                    continue
                }
                val (start, step) = numbering
                val needed = if (parents <= 0) 1L else (total + parents - 1) / parents
                val allowed = byName[seq.name]?.let { info(family, it).max }?.let { max ->
                    if (max < start) 1L else ((max - start) / step.abs()).setScale(0, RoundingMode.FLOOR).toLong() + 1
                } ?: Long.MAX_VALUE
                sizes.add(needed.coerceAtMost(allowed).coerceAtLeast(1))
            }
            val combo = Combo(sizes)
            keyGroups.forEachIndexed { i, g ->
                g.combo = combo
                g.place = i
            }
            if (seq != null && numbering != null) sequences[seq.name] = SeqDim(combo, keyGroups.size, numbering.first, numbering.second)
            if (combo.total < total) {
                val message = "Only ${combo.total} different combination(s) of ${key.joinToString(", ")} for $total row(s)."
                key.forEach { errors.putIfAbsent(it, message) }
            }
        }
        ctx.sequences = sequences

        val columns = ArrayList<Col>()
        for ((index, spec) in specs.withIndex()) {
            if (spec.generator == "default") continue
            val column = byName[spec.name] ?: run {
                errors[spec.name] = "The table has no column ${spec.name}."
                null
            } ?: continue
            val info = info(family, column)
            if (column.generated != null || column.identity == "ALWAYS") {
                errors[spec.name] = "The database makes this column's values."
                continue
            }
            val gen = try {
                build(spec, info, ctx, groups.values.firstOrNull { spec.name in it.fk.columns }, index)
            } catch (e: IllegalArgumentException) {
                errors.putIfAbsent(spec.name, e.message ?: e.toString())
                Gen { _, _, _ -> null }
            }
            columns.add(Col(spec.name, info, spec, gen))
        }
        if (columns.isEmpty() && errors.isEmpty()) notes.add("Every column is left to the database (DEFAULT).")
        return Prepared(key, family, schema, table.name, columns, errors, notes)
    }

    class Context(val family: Family, val ko: Boolean, val today: LocalDate, val total: Long) {
        var sequences: Map<String, SeqDim> = emptyMap()
    }

    class ForeignGroup(val index: Int, val fk: SchemaModel.Constraint, val sample: List<List<String?>>) {
        var selfSequence: Pair<BigDecimal, BigDecimal>? = null
        var combo: Combo? = null
        var place = 0
    }

    /** 조합의 한 자리인 차례 수: start + step × (몇 번째) */
    class SeqDim(val combo: Combo, val place: Int, val start: BigDecimal, val step: BigDecimal)

    /** 키 조합: 행 번호 → 자리마다 몇 번째 값 (외래 키 무리는 부모 행, 차례 수는 몇 번째 수). 섞은 차례라 겹치지 않는다 */
    class Combo(val sizes: List<Long>) {
        val total: Long = sizes.fold(1L) { acc, s -> if (s <= 0) 0 else if (acc > Long.MAX_VALUE / s) Long.MAX_VALUE else acc * s }
        @Volatile private var cached: Pair<Long, Long>? = null

        fun digit(row: Long, seed: Long, place: Int): Long {
            if (total <= 0) return -1
            val index = addMod(Math.floorMod(seed, total), mulMod(Math.floorMod(row, total), stride(seed), total), total)
            var rest = index
            for (i in 0 until place) rest /= sizes[i]
            return rest % sizes[place]
        }

        private fun stride(seed: Long): Long {
            cached?.let { if (it.first == seed) return it.second }
            // total과 서로소인 보폭으로 섞는다
            var s = Math.floorMod(seed * 2_654_435_761L + 1, total).coerceAtLeast(1)
            while (total > 1 && gcd(s, total) != 1L) s = if (s + 1 >= total) 1 else s + 1
            cached = seed to s
            return s
        }

        private fun gcd(a: Long, b: Long): Long = if (b == 0L) a else gcd(b, a % b)
        private fun addMod(a: Long, b: Long, m: Long): Long = if (a >= m - b) a - (m - b) else a + b
        private fun mulMod(a: Long, b: Long, m: Long): Long =
            if (a == 0L || b <= Long.MAX_VALUE / a) (a * b) % m
            else java.math.BigInteger.valueOf(a).multiply(java.math.BigInteger.valueOf(b)).mod(java.math.BigInteger.valueOf(m)).toLong()
    }

    private fun parentSample(
        c: Connection, family: Family, fk: SchemaModel.Constraint, refSchema: String, child: SchemaModel.Table, limit: Int,
    ): List<List<String?>> {
        val refTable = fk.refTable ?: throw SQLException("The foreign key ${fk.name} has no parent table.")
        val cols = fk.refColumns.map { quoteAlways(family, it) }
        val sql = "SELECT DISTINCT " + cols.joinToString(", ") + " FROM " + qualified(family, refSchema, refTable) +
            " WHERE " + cols.joinToString(" AND ") { "$it IS NOT NULL" } + " ORDER BY " + cols.joinToString(", ")
        val types = fk.columns.map { name ->
            DataCompare.classify(family, child.columns.firstOrNull { it.name == name }?.type ?: "")
        }
        return c.createStatement().use { st ->
            st.queryTimeout = 30
            st.maxRows = limit
            st.executeQuery(sql).use { rs ->
                val out = ArrayList<List<String?>>()
                while (rs.next() && out.size < limit) out.add(types.indices.map { i -> DataCompare.read(rs, i + 1, types[i]) })
                out
            }
        }
    }

    private fun sequenceOf(spec: Spec): Pair<BigDecimal, BigDecimal> {
        if (spec.generator == "number") {
            val (low, _) = numberRange(spec.options)
            return low to BigDecimal.ONE
        }
        val parts = spec.options.split(',').map { it.trim() }.filter { it.isNotEmpty() }
        val start = parts.getOrNull(0)?.toBigDecimalOrNull() ?: if (parts.isEmpty()) BigDecimal.ONE else throw IllegalArgumentException("Write the first value, and the step after a comma: 1001, 1")
        val step = parts.getOrNull(1)?.toBigDecimalOrNull() ?: if (parts.size < 2) BigDecimal.ONE else throw IllegalArgumentException("The step is not a number.")
        if (step.signum() == 0) throw IllegalArgumentException("The step cannot be 0.")
        return start to step
    }

    private fun numberRange(options: String): Pair<BigDecimal, BigDecimal> {
        val parts = options.split("..").map { it.trim() }
        val low = parts.getOrNull(0)?.toBigDecimalOrNull()
        val high = parts.getOrNull(1)?.toBigDecimalOrNull()
        if (parts.size != 2 || low == null || high == null) throw IllegalArgumentException("Write the range as smallest..largest, like 1..100.")
        if (low > high) throw IllegalArgumentException("The smallest value is larger than the largest.")
        return low to high
    }

    // ---------------------------------------------------------------------
    // 만드는 방법

    fun build(spec: Spec, info: ColumnInfo, ctx: Context, group: ForeignGroup?, index: Int): Gen {
        val ko = ctx.ko
        val unique = spec.unique
        val o = spec.options.trim()
        fun text(f: (Long, SplittableRandom) -> String): Gen = Gen { row, r, _ -> fit(f(row, r), info) }
        fun uniqueText(f: (Long, SplittableRandom) -> String): Gen =
            if (unique) Gen { row, r, _ -> withNumber(f(row, r), row + 1, info) } else text(f)
        return when (spec.generator) {
            "null" -> {
                if (!info.column.nullable) throw IllegalArgumentException("The column is NOT NULL.")
                Gen { _, _, _ -> null }
            }
            "fixed" -> {
                if (unique && ctx.total > 1) throw IllegalArgumentException("A fixed value repeats, but the column must be unique.")
                val value = convertFixed(o, info)
                Gen { _, _, _ -> value }
            }
            "sequence" -> {
                ctx.sequences[spec.name]?.let { d ->
                    checkNumber(d.start, info)
                    checkNumber(d.start + d.step * BigDecimal.valueOf(d.combo.sizes[d.place] - 1), info)
                    return Gen { row, _, seed ->
                        val k = d.combo.digit(row, seed, d.place)
                        if (k < 0) null else number(d.start + d.step * BigDecimal.valueOf(k), info)
                    }
                }
                val (start, step) = sequenceOf(spec)
                checkNumber(start, info)
                checkNumber(start + step * BigDecimal.valueOf(ctx.total - 1), info)
                Gen { row, _, _ -> number(start + step * BigDecimal.valueOf(row), info) }
            }
            "number" -> {
                val (low, high) = numberRange(o)
                checkNumber(low, info)
                checkNumber(high, info)
                val scale = when {
                    info.kind == Kind.NUMBER && info.scale > 0 -> info.scale
                    info.kind == Kind.FLOAT -> maxOf(low.scale(), high.scale(), 2).coerceAtMost(6)
                    info.kind == Kind.NUMBER && info.max != null -> 0
                    else -> maxOf(low.scale(), high.scale(), 0).coerceAtMost(10)
                }
                if (unique) {
                    val count = (high - low).setScale(0, RoundingMode.FLOOR).toLong() + 1
                    if (count < ctx.total) throw IllegalArgumentException("$low..$high has only $count different whole numbers for ${ctx.total} row(s).")
                    Gen { row, _, _ -> number(low.setScale(0, RoundingMode.CEILING) + BigDecimal.valueOf(row), info) }
                } else Gen { _, r, _ -> number(randomNumber(r, low, high, scale), info) }
            }
            "text" -> {
                val limit = info.length ?: 4000
                val (minLength, maxLength) = if (o.isEmpty()) (5.coerceAtMost(limit) to 30.coerceAtMost(limit)) else lengthRange(o)
                uniqueText { _, r -> sentence(r, ko, minLength, maxLength) }
            }
            "pattern" -> {
                if (o.isEmpty()) throw IllegalArgumentException("Write a pattern, like CUST-{n:6}.")
                if (unique && !o.contains("{n")) throw IllegalArgumentException("Put {n} in the pattern: the column must be unique.")
                Gen { row, r, _ -> fit(pattern(o, row, r, ko), info) }
            }
            "list" -> {
                val values = splitList(o)
                if (values.isEmpty()) throw IllegalArgumentException("Write the values separated by commas: A, B, C")
                val converted = values.map { convertFixed(it, info) }
                if (unique) {
                    if (values.toSet().size < ctx.total) throw IllegalArgumentException("${values.size} value(s) for ${ctx.total} row(s), but the column must be unique.")
                    Gen { row, _, _ -> converted[(row % converted.size).toInt()] }
                } else Gen { _, r, _ -> converted[r.nextInt(converted.size)] }
            }
            "boolean" -> when (info.kind) {
                Kind.BOOL -> Gen { _, r, _ -> r.nextBoolean().toString() }
                Kind.NUMBER, Kind.FLOAT, Kind.BIT -> Gen { _, r, _ -> if (r.nextBoolean()) "1" else "0" }
                else -> text { _, r -> if (r.nextBoolean()) "Y" else "N" }
            }
            "date" -> dateGen(o, info, ctx, unique)
            "uuid" -> Gen { _, r, _ ->
                val u = UUID((r.nextLong() and -0xF001L) or 0x4000L, (r.nextLong() and 0x3FFFFFFFFFFFFFFFL) or Long.MIN_VALUE)
                when {
                    info.kind == Kind.BINARY || info.kind == Kind.BLOB -> u.toString().replace("-", "").uppercase()
                    info.length != null && info.length < 36 -> fit(u.toString().replace("-", ""), info)
                    else -> u.toString()
                }
            }
            "bytes" -> {
                val size = (info.length ?: 16).coerceIn(1, 16)
                Gen { _, r, _ -> DataCompare.hex(ByteArray(size) { r.nextInt(256).toByte() }) }
            }
            "json" -> Gen { row, r, _ ->
                val word = Words.pick(r, if (ko) Words.textKo else Words.textEn).replace("\"", "")
                """{"id": ${row + 1}, "name": "$word", "score": ${r.nextInt(101)}}"""
            }
            "name" -> uniqueText { _, r -> personName(r, ko) }
            "firstName" -> uniqueText { _, r -> if (ko) Words.pick(r, Words.givenKo).first else Words.pick(r, Words.givenEn) }
            "lastName" -> uniqueText { _, r -> if (ko) Words.pick(r, Words.surnamesKo).first else Words.pick(r, Words.surnamesEn) }
            "email" -> Gen { row, r, _ ->
                val local = if (ko) Words.pick(r, Words.givenKo).second + "." + Words.pick(r, Words.surnamesKo).second
                else (Words.pick(r, Words.givenEn) + "." + Words.pick(r, Words.surnamesEn)).lowercase()
                val number = if (unique) (row + 1).toString() else (if (r.nextInt(3) == 0) r.nextInt(1, 100).toString() else "")
                val domain = "@" + Words.pick(r, Words.domains)
                val limit = info.length ?: Int.MAX_VALUE
                val room = limit - domain.length - number.length
                if (room >= 1) local.take(room) + number + domain else fit((local + number).take(limit), info)
            }
            "phone" -> uniquePhone(unique, ko, info)
            "zip" -> Gen { row, r, _ ->
                val v = if (unique) (10_000 + row).toString() else if (ko) r.nextInt(1_000, 64_000).toString().padStart(5, '0') else r.nextInt(10_000, 100_000).toString()
                fit(v, info)
            }
            "address" -> uniqueText { _, r -> address(r, ko) }
            "city" -> uniqueText { _, r -> Words.pick(r, if (ko) Words.citiesKo else Words.citiesEn) }
            "company" -> uniqueText { _, r -> company(r, ko) }
            "url" -> Gen { row, r, _ -> fit("https://www.example.com/" + Words.pick(r, Words.textEn) + "/" + (row + 1), info) }
            "ip" -> Gen { row, r, _ ->
                if (unique) "10.${(row shr 16) and 255}.${(row shr 8) and 255}.${row and 255}"
                else Words.pick(r, listOf("192.0.2.", "198.51.100.", "203.0.113.")) + r.nextInt(1, 255)
            }
            "foreign" -> foreignGen(spec, info, group ?: throw IllegalArgumentException("This column has no foreign key."), ctx)
            else -> throw IllegalArgumentException("Unknown way to make values: ${spec.generator}")
        }
    }

    private fun foreignGen(spec: Spec, info: ColumnInfo, g: ForeignGroup, ctx: Context): Gen {
        val position = g.fk.columns.indexOf(spec.name)
        val sample = g.sample
        val self = g.selfSequence
        val combo = g.combo
        if (sample.isEmpty() && self == null) {
            if (info.column.nullable) return Gen { _, _, _ -> null }
            throw IllegalArgumentException("The parent table ${g.fk.refTable} has no rows: fill it first.")
        }
        if (combo != null) return Gen { row, _, seed ->
            val i = combo.digit(row, seed, g.place)
            if (i < 0) null else sample[i.toInt()][position]
        }
        return Gen { row, _, seed ->
            // 같은 제약의 컬럼은 같은 부모 행: 컬럼 대신 제약으로 난수를 정한다
            val r = SplittableRandom(seed + row * 1_000_003L + (100_000 + g.index) * 7_919L)
            if (self != null) {
                val choices = sample.size + row
                if (choices <= 0) return@Gen null
                val i = r.nextLong(choices)
                if (i < sample.size) sample[i.toInt()][position] else number(self.first + self.second * BigDecimal.valueOf(i - sample.size), info)
            } else sample[r.nextInt(sample.size)][position]
        }
    }

    private fun uniquePhone(unique: Boolean, ko: Boolean, info: ColumnInfo): Gen = Gen { row, r, _ ->
        val digits = if (unique) (row % 100_000_000L).toString().padStart(8, '0') else r.nextLong(100_000_000L).toString().padStart(8, '0')
        val v = if (ko) "010-${digits.substring(0, 4)}-${digits.substring(4)}" else "555-${digits.substring(0, 3)}-${digits.substring(4)}"
        val limit = info.length
        fit(if (limit != null && limit < v.length) v.replace("-", "") else v, info)
    }

    private fun dateGen(options: String, info: ColumnInfo, ctx: Context, unique: Boolean): Gen {
        val format = options.substringAfter('|', "").trim().ifEmpty { null }
        val range = options.substringBefore('|').trim()
        val formatter = format?.let {
            try {
                DateTimeFormatter.ofPattern(it)
            } catch (e: IllegalArgumentException) {
                throw IllegalArgumentException("The format $it is not a date format (like yyyyMMdd).")
            }
        }
        val timeOnly = info.kind == Kind.TIME || (format != null && !Regex("[yMd]").containsMatchIn(format))
        val nameWords = info.column.name.lowercase().split('_', ' ').filter { it.isNotEmpty() }
        val withTime = when (info.kind) {
            Kind.DAY -> false
            // Oracle DATE: hired_on·birth_day·*_ymd처럼 날짜만인 이름이면 자정
            Kind.DATETIME -> listOf("on", "day", "birth", "birthday", "dob", "ymd", "bday").none { it in nameWords }
            Kind.TIMESTAMP, Kind.TSTZ, Kind.TIME -> true
            else -> format != null && Regex("[Hhms]").containsMatchIn(format)
        }
        if (info.kind !in setOf(Kind.DATETIME, Kind.DAY, Kind.TIMESTAMP, Kind.TSTZ, Kind.TIME, Kind.TEXT, Kind.LOB, Kind.NUMBER) ) {
            throw IllegalArgumentException("A date does not fit this column.")
        }
        if (info.kind == Kind.NUMBER && formatter == null) throw IllegalArgumentException("Give a number format after |, like 2024-01-01..2024-12-31 | yyyyMMdd")
        val parts = range.split("..").map { it.trim() }
        if (parts.size != 2) throw IllegalArgumentException(if (timeOnly) "Write the range as 09:00..18:00." else "Write the range as 2024-01-01..2024-12-31.")
        val from: LocalDateTime
        val to: LocalDateTime
        if (timeOnly) {
            from = LocalDate.of(2000, 1, 1).atTime(parseTime(parts[0]))
            to = LocalDate.of(2000, 1, 1).atTime(parseTime(parts[1]))
        } else {
            from = parseDateTime(parts[0], ctx.today, false)
            to = parseDateTime(parts[1], ctx.today, true)
        }
        if (from > to) throw IllegalArgumentException("The first date is after the last.")
        val seconds = ChronoUnit.SECONDS.between(from, to)
        val days = ChronoUnit.DAYS.between(from.toLocalDate(), to.toLocalDate())
        val sample = if (formatter != null) runCatching { from.format(formatter) }.getOrElse {
            throw IllegalArgumentException("The format $format does not fit a date: ${it.message}")
        } else null
        if (sample != null && info.kind == Kind.NUMBER && sample.toBigDecimalOrNull() == null) throw IllegalArgumentException("The format $format does not make a number.")
        if (sample != null && info.length != null && sample.length > info.length) throw IllegalArgumentException("$sample is longer than the column (${info.length}).")
        val canonical = DateTimeFormatter.ofPattern("yyyy-MM-dd HH:mm:ss")
        return Gen { row, r, _ ->
            val value = when {
                unique && withTime -> from.plusMinutes(row)
                unique -> from.plusDays(row)
                timeOnly || withTime -> from.plusSeconds(if (seconds <= 0) 0 else r.nextLong(seconds + 1))
                else -> from.toLocalDate().plusDays(if (days <= 0) 0 else r.nextLong(days + 1)).atStartOfDay()
            }
            when {
                formatter != null -> value.format(formatter)
                info.kind == Kind.DAY -> value.toLocalDate().toString()
                info.kind == Kind.TIME -> value.toLocalTime().format(DateTimeFormatter.ofPattern("HH:mm:ss"))
                info.kind == Kind.TEXT || info.kind == Kind.LOB -> fit(if (withTime) value.format(canonical) else value.toLocalDate().toString(), info)
                else -> value.format(canonical)
            }
        }
    }

    private fun parseTime(text: String): LocalTime = try {
        LocalTime.parse(if (text.length == 5) "$text:00" else text)
    } catch (e: Exception) {
        throw IllegalArgumentException("$text is not a time (HH:mm or HH:mm:ss).")
    }

    private fun parseDateTime(text: String, today: LocalDate, end: Boolean): LocalDateTime {
        val t = text.trim()
        when (t.lowercase()) {
            "today" -> return if (end) today.atTime(23, 59, 59) else today.atStartOfDay()
            "now" -> return LocalDateTime.now().withNano(0)
        }
        return try {
            when {
                t.length <= 10 -> LocalDate.parse(t).let { if (end) it.atTime(23, 59, 59) else it.atStartOfDay() }
                t.length == 16 -> LocalDateTime.parse(t.replace(' ', 'T') + ":00")
                else -> LocalDateTime.parse(t.replace(' ', 'T'))
            }
        } catch (e: Exception) {
            throw IllegalArgumentException("$t is not a date (yyyy-MM-dd or yyyy-MM-dd HH:mm:ss).")
        }
    }

    private fun lengthRange(options: String): Pair<Int, Int> {
        val parts = options.split("..").map { it.trim().toIntOrNull() }
        val low = parts.getOrNull(0)
        val high = parts.getOrNull(1) ?: low
        if (low == null || high == null || low < 0 || high < low || parts.size > 2) throw IllegalArgumentException("Write the length as shortest..longest, like 10..40.")
        return low to high
    }

    fun splitList(text: String): List<String> = text.split(',').map { it.trim() }.filter { it.isNotEmpty() }

    private fun convertFixed(value: String, info: ColumnInfo): String = when (info.kind) {
        Kind.NUMBER, Kind.FLOAT -> value.toBigDecimalOrNull()?.toPlainString() ?: throw IllegalArgumentException("$value is not a number.")
        Kind.BOOL -> when (value.lowercase()) {
            "true", "1", "y", "yes", "t" -> "true"
            "false", "0", "n", "no", "f" -> "false"
            else -> throw IllegalArgumentException("$value is not true or false.")
        }
        Kind.DAY -> runCatching { LocalDate.parse(value).toString() }.getOrElse { throw IllegalArgumentException("$value is not a date (yyyy-MM-dd).") }
        Kind.DATETIME, Kind.TIMESTAMP, Kind.TSTZ ->
            DateTimeFormatter.ofPattern("yyyy-MM-dd HH:mm:ss").format(parseDateTime(value, LocalDate.now(), false))
        Kind.BIT -> if (value.all { it == '0' || it == '1' }) value else throw IllegalArgumentException("$value is not bits (like 101).")
        Kind.TEXT, Kind.LOB -> fit(value, info)
        else -> value
    }

    private fun checkNumber(value: BigDecimal, info: ColumnInfo) {
        if (info.kind != Kind.NUMBER && info.kind != Kind.FLOAT && info.kind != Kind.BIT) return
        info.max?.let { if (value > it) throw IllegalArgumentException("${value.toPlainString()} is larger than ${info.column.type} allows (${it.toPlainString()}).") }
        info.min?.let { if (value < it) throw IllegalArgumentException("${value.toPlainString()} is smaller than ${info.column.type} allows (${it.toPlainString()}).") }
    }

    private fun number(value: BigDecimal, info: ColumnInfo): String = when (info.kind) {
        Kind.BIT -> value.toLong().coerceAtLeast(0).toString(2)
        Kind.TEXT, Kind.LOB -> fit(value.toPlainString(), info)
        else -> value.toPlainString()
    }

    private fun randomNumber(r: SplittableRandom, low: BigDecimal, high: BigDecimal, scale: Int): BigDecimal {
        if (scale == 0) {
            val a = low.setScale(0, RoundingMode.CEILING)
            val b = high.setScale(0, RoundingMode.FLOOR)
            if (a > b) return a
            val span = b - a
            return if (span < BigDecimal.valueOf(Long.MAX_VALUE)) a + BigDecimal.valueOf(r.nextLong(span.toLong() + 1)) else a + (span * BigDecimal.valueOf(r.nextDouble())).setScale(0, RoundingMode.FLOOR)
        }
        val v = low + (high - low) * BigDecimal.valueOf(r.nextDouble())
        return v.setScale(scale, RoundingMode.HALF_UP).min(high.setScale(scale, RoundingMode.FLOOR)).max(low.setScale(scale, RoundingMode.CEILING))
    }

    private val PLACEHOLDER = Regex("""\{(n(?:\+(\d+))?(?::(\d+))?|#|A|a|X|word|name|first|last)}""")

    fun pattern(pattern: String, row: Long, r: SplittableRandom, ko: Boolean): String = PLACEHOLDER.replace(pattern) { m ->
        val token = m.groupValues[1]
        when {
            token.startsWith("n") -> {
                val value = (row + 1 + (m.groupValues[2].toLongOrNull() ?: 0)).toString()
                m.groupValues[3].toIntOrNull()?.let { value.padStart(it, '0') } ?: value
            }
            token == "#" -> r.nextInt(10).toString()
            token == "A" -> ('A' + r.nextInt(26)).toString()
            token == "a" -> ('a' + r.nextInt(26)).toString()
            token == "X" -> "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"[r.nextInt(32)].toString()
            token == "word" -> Words.pick(r, if (ko) Words.textKo else Words.textEn)
            token == "name" -> personName(r, ko)
            token == "first" -> if (ko) Words.pick(r, Words.givenKo).first else Words.pick(r, Words.givenEn)
            else -> if (ko) Words.pick(r, Words.surnamesKo).first else Words.pick(r, Words.surnamesEn)
        }
    }

    private fun personName(r: SplittableRandom, ko: Boolean): String =
        if (ko) Words.pick(r, Words.surnamesKo).first + Words.pick(r, Words.givenKo).first
        else Words.pick(r, Words.givenEn) + " " + Words.pick(r, Words.surnamesEn)

    private fun company(r: SplittableRandom, ko: Boolean): String =
        if (ko) (if (r.nextInt(3) == 0) "(주)" else "") + Words.pick(r, Words.companyKo) + Words.pick(r, Words.companySuffixKo)
        else Words.pick(r, Words.surnamesEn) + " " + Words.pick(r, Words.companySuffixEn)

    private fun address(r: SplittableRandom, ko: Boolean): String =
        if (ko) Words.pick(r, Words.districtsKo) + " " + Words.pick(r, Words.roadsKo) + " " + r.nextInt(1, 300)
        else "${r.nextInt(1, 9999)} ${Words.pick(r, Words.streetsEn)}, ${Words.pick(r, Words.citiesEn)}"

    private fun sentence(r: SplittableRandom, ko: Boolean, minLength: Int, maxLength: Int): String {
        val target = if (maxLength <= minLength) maxLength else r.nextInt(minLength, maxLength + 1)
        if (target <= 0) return ""
        val words = if (ko) Words.textKo else Words.textEn
        val out = StringBuilder()
        while (out.length < target) {
            if (out.isNotEmpty()) out.append(' ')
            out.append(Words.pick(r, words))
        }
        var s = out.toString()
        if (s.length > target) s = s.substring(0, target).trimEnd()
        if (!ko && s.isNotEmpty()) s = s[0].uppercaseChar() + s.substring(1)
        return s
    }

    /** 글 길이를 컬럼에 맞춘다 (Oracle BYTE는 UTF-8 바이트로) */
    fun fit(value: String, info: ColumnInfo): String {
        if (info.kind != Kind.TEXT && info.kind != Kind.LOB) return value
        val limit = info.length ?: return value
        return cut(value, limit, info.bytes)
    }

    private fun cut(value: String, limit: Int, bytes: Boolean): String {
        if (limit <= 0) return ""
        if (!bytes) {
            if (value.codePointCount(0, value.length) <= limit) return value
            return value.substring(0, value.offsetByCodePoints(0, limit))
        }
        if (value.toByteArray(Charsets.UTF_8).size <= limit) return value
        var used = 0
        var i = 0
        while (i < value.length) {
            val cp = value.codePointAt(i)
            val size = when {
                cp < 0x80 -> 1
                cp < 0x800 -> 2
                cp < 0x10000 -> 3
                else -> 4
            }
            if (used + size > limit) break
            used += size
            i += Character.charCount(cp)
        }
        return value.substring(0, i)
    }

    /** 고유해야 하는 글: 끝에 번호를 붙인다 (자르더라도 번호는 남긴다) */
    private fun withNumber(base: String, n: Long, info: ColumnInfo): String {
        val suffix = n.toString()
        val limit = info.length ?: return "$base $suffix"
        if (suffix.length >= limit) return suffix.takeLast(limit)
        val room = limit - suffix.length - 1
        return if (room <= 0) suffix else cut(base, room, info.bytes).trimEnd() + "_" + suffix
    }

    // ---------------------------------------------------------------------
    // 만들기: 미리보기, 스크립트, 넣기

    fun row(p: Prepared, seed: Long, row: Long): Array<String?> = Array(p.columns.size) { i ->
        val col = p.columns[i]
        val r = SplittableRandom(seed + row * 1_000_003L + i * 7_919L)
        if (col.spec.nullPercent > 0 && col.info.column.nullable && r.nextInt(100) < col.spec.nullPercent) null
        else col.gen.value(row, r, seed)
    }

    fun run(c: Connection, p: Prepared, params: Map<String, Any?>, cancelled: () -> Boolean, track: (Statement?) -> Unit): Map<String, Any?> {
        val mode = params.stringOrNull("mode") ?: "preview"
        val seed = (params["seed"] as? Number)?.toLong() ?: 1L
        val offset = (params["offset"] as? Number)?.toLong()?.coerceAtLeast(0) ?: 0L
        val errors = p.errors.map { mapOf("column" to it.key, "message" to it.value) }
        return when (mode) {
            "preview" -> {
                val count = params.int("count", PREVIEW_ROWS).coerceIn(1, 200)
                val rows = (0 until count).map { k -> row(p, seed, offset + k).toList() }
                mapOf("columns" to p.columns.map { it.name }, "rows" to rows, "errors" to errors, "notes" to p.notes)
            }
            "script" -> {
                requireReady(p)
                val count = params.int("count", 100).coerceIn(1, MAX_SCRIPT_ROWS)
                val head = "INSERT INTO " + DataCompare.Statements.quote(p.family, p.schema) + "." + DataCompare.Statements.quote(p.family, p.table) +
                    " (" + p.columns.joinToString(", ") { DataCompare.Statements.quote(p.family, it.name) } + ") VALUES ("
                val statements = ArrayList<String>(count)
                for (k in 0 until count) {
                    if (cancelled()) break
                    val values = row(p, seed, offset + k)
                    statements.add(head + p.columns.indices.joinToString(", ") { i ->
                        val col = p.columns[i]
                        DataCompare.Statements.literal(p.family, col.info.kind, col.info.national, values[i])
                    } + ")")
                }
                mapOf("statements" to statements, "cancelled" to cancelled(), "notes" to p.notes)
            }
            "insert" -> {
                requireReady(p)
                val count = params.int("count", 100).coerceIn(1, MAX_CHUNK)
                insert(c, p, seed, offset, count, cancelled, track)
            }
            else -> throw SQLException("Unknown mode: $mode")
        }
    }

    private fun requireReady(p: Prepared) {
        if (p.errors.isNotEmpty()) {
            val (column, message) = p.errors.entries.first()
            throw SQLException("$column: $message")
        }
        if (p.columns.isEmpty()) throw SQLException("There is no column to fill: every column is left to the database.")
    }

    private fun insert(c: Connection, p: Prepared, seed: Long, offset: Long, count: Int, cancelled: () -> Boolean, track: (Statement?) -> Unit): Map<String, Any?> {
        val start = System.nanoTime()
        val sql = "INSERT INTO " + qualified(p.family, p.schema, p.table) + " (" + p.columns.joinToString(", ") { quoteAlways(p.family, it.name) } +
            ") VALUES (" + p.columns.joinToString(", ") { "?" } + ")"
        val wasAuto = c.autoCommit
        // 묶음 하나는 다 들어가거나 하나도 안 들어간다: 자동 커밋이면 묶음마다 커밋, 아니면 세이브포인트
        if (wasAuto) c.autoCommit = false
        val savepoint = if (!wasAuto) c.setSavepoint() else null
        var inserted = 0
        var done = 0
        try {
            c.prepareStatement(sql).use { ps ->
                track(ps)
                var pending = 0
                for (k in 0 until count) {
                    if (cancelled()) break
                    bind(ps, p, row(p, seed, offset + k))
                    ps.addBatch()
                    pending++
                    done++
                    if (pending == BATCH) {
                        ps.executeBatch()
                        inserted += pending
                        pending = 0
                    }
                }
                if (pending > 0 && !cancelled()) {
                    ps.executeBatch()
                    inserted += pending
                }
            }
            if (cancelled()) {
                undo(c, savepoint, wasAuto)
                return mapOf("inserted" to 0, "cancelled" to true, "elapsedMs" to (System.nanoTime() - start) / 1_000_000)
            }
            if (wasAuto) c.commit() else runCatching { c.releaseSavepoint(savepoint) }
            return mapOf("inserted" to inserted, "cancelled" to false, "elapsedMs" to (System.nanoTime() - start) / 1_000_000)
        } catch (e: SQLException) {
            undo(c, savepoint, wasAuto)
            if (cancelled()) return mapOf("inserted" to 0, "cancelled" to true, "elapsedMs" to (System.nanoTime() - start) / 1_000_000)
            val failedAt = offset + inserted + ((e as? BatchUpdateException)?.updateCounts?.size ?: 0)
            val reason = generateSequence(e as Throwable) { (it as? SQLException)?.nextException ?: it.cause }
                .take(4).mapNotNull { it.message }.distinct().joinToString("\n")
            val values = runCatching { row(p, seed, failedAt).toList() }.getOrNull()
            return mapOf(
                "inserted" to 0,
                "cancelled" to false,
                "error" to reason,
                "failedRow" to failedAt,
                "failedValues" to values?.let { v -> p.columns.indices.associate { p.columns[it].name to v[it] } },
                "elapsedMs" to (System.nanoTime() - start) / 1_000_000,
            )
        } finally {
            track(null)
            if (wasAuto) runCatching { c.autoCommit = true }
        }
    }

    private fun undo(c: Connection, savepoint: java.sql.Savepoint?, wasAuto: Boolean) {
        runCatching { if (wasAuto || savepoint == null) c.rollback() else c.rollback(savepoint) }
    }

    private fun bind(ps: PreparedStatement, p: Prepared, values: Array<String?>) {
        for ((i, col) in p.columns.withIndex()) {
            val index = i + 1
            val v = values[i]
            val kind = col.info.kind
            if (v == null) {
                ps.setNull(index, sqlType(kind, p.family))
                continue
            }
            when (kind) {
                Kind.NUMBER -> ps.setBigDecimal(index, BigDecimal(v))
                Kind.FLOAT -> ps.setDouble(index, v.toDouble())
                Kind.TEXT, Kind.LOB -> if (col.info.national) ps.setNString(index, v) else ps.setString(index, v)
                Kind.DATETIME, Kind.TIMESTAMP -> ps.setTimestamp(index, Timestamp.valueOf(v))
                Kind.TSTZ -> {
                    val m = Regex("""^(.*\S)\s*([+-]\d\d:\d\d)$""").find(v)
                    if (m != null) ps.setObject(index, OffsetDateTime.parse(m.groupValues[1].replace(' ', 'T') + m.groupValues[2]))
                    else ps.setTimestamp(index, Timestamp.valueOf(v))
                }
                Kind.DAY -> ps.setDate(index, java.sql.Date.valueOf(v))
                Kind.TIME -> ps.setTime(index, Time.valueOf(v.substringBefore('.')))
                Kind.BOOL -> ps.setBoolean(index, v.equals("true", true) || v == "1")
                Kind.BIT -> ps.setLong(index, v.toLong(2))
                Kind.UUID -> if (p.family == Family.POSTGRES) ps.setObject(index, UUID.fromString(v)) else ps.setString(index, v)
                Kind.BINARY, Kind.BLOB -> ps.setBytes(index, unhex(v))
                Kind.OTHER, Kind.UNSUPPORTED -> if (p.family == Family.POSTGRES) ps.setObject(index, v, Types.OTHER) else ps.setString(index, v)
            }
        }
    }

    private fun sqlType(kind: Kind, family: Family): Int = when (kind) {
        Kind.NUMBER -> Types.NUMERIC
        Kind.FLOAT -> Types.DOUBLE
        Kind.TEXT -> Types.VARCHAR
        Kind.LOB -> if (family == Family.ORACLE) Types.CLOB else Types.VARCHAR
        Kind.DATETIME, Kind.TIMESTAMP, Kind.TSTZ -> Types.TIMESTAMP
        Kind.DAY -> Types.DATE
        Kind.TIME -> Types.TIME
        Kind.BOOL -> Types.BOOLEAN
        Kind.BIT -> Types.BIGINT
        Kind.BINARY -> Types.VARBINARY
        Kind.BLOB -> if (family == Family.ORACLE) Types.BLOB else Types.VARBINARY
        Kind.UUID, Kind.OTHER, Kind.UNSUPPORTED -> if (family == Family.POSTGRES) Types.OTHER else Types.VARCHAR
    }

    private fun unhex(text: String): ByteArray = ByteArray(text.length / 2) { i -> text.substring(i * 2, i * 2 + 2).toInt(16).toByte() }

    private fun quoteAlways(family: Family, name: String) = if (family == Family.MYSQL) "`" + name.replace("`", "``") + "`" else Ddl.doubleQuoted(name)

    private fun qualified(family: Family, schema: String, table: String) = quoteAlways(family, schema) + "." + quoteAlways(family, table)

    // ---------------------------------------------------------------------
    // 낱말

    object Words {
        fun <T> pick(r: SplittableRandom, list: List<T>): T = list[r.nextInt(list.size)]

        val surnamesKo = listOf(
            "김" to "kim", "김" to "kim", "김" to "kim", "김" to "kim", "이" to "lee", "이" to "lee", "이" to "lee", "박" to "park", "박" to "park",
            "최" to "choi", "최" to "choi", "정" to "jung", "정" to "jung", "강" to "kang", "조" to "cho", "윤" to "yoon", "장" to "jang",
            "임" to "lim", "한" to "han", "오" to "oh", "서" to "seo", "신" to "shin", "권" to "kwon", "황" to "hwang", "안" to "ahn",
            "송" to "song", "류" to "ryu", "전" to "jeon", "홍" to "hong", "고" to "ko", "문" to "moon", "양" to "yang", "손" to "son",
            "배" to "bae", "백" to "baek", "허" to "heo", "남" to "nam", "노" to "noh",
        )
        val givenKo = listOf(
            "민준" to "minjun", "서준" to "seojun", "도윤" to "doyun", "예준" to "yejun", "시우" to "siwoo", "하준" to "hajun",
            "주원" to "juwon", "지호" to "jiho", "지후" to "jihu", "준우" to "junwoo", "준서" to "junseo", "건우" to "gunwoo",
            "도현" to "dohyun", "현우" to "hyunwoo", "지훈" to "jihoon", "우진" to "woojin", "선우" to "sunwoo", "서진" to "seojin",
            "민재" to "minjae", "현준" to "hyunjun", "연우" to "yeonwoo", "유준" to "yujun", "정우" to "jungwoo", "승우" to "seungwoo",
            "승현" to "seunghyun", "시윤" to "siyoon", "준혁" to "junhyuk", "은우" to "eunwoo", "지환" to "jihwan", "승민" to "seungmin",
            "서연" to "seoyeon", "서윤" to "seoyoon", "지우" to "jiwoo", "서현" to "seohyun", "민서" to "minseo", "하은" to "haeun",
            "하윤" to "hayoon", "윤서" to "yoonseo", "지유" to "jiyu", "지민" to "jimin", "채원" to "chaewon", "지윤" to "jiyoon",
            "은서" to "eunseo", "수아" to "sua", "다은" to "daeun", "예은" to "yeeun", "지아" to "jia", "수빈" to "subin",
            "소율" to "soyul", "예린" to "yerin", "예원" to "yewon", "지원" to "jiwon", "소윤" to "soyoon", "지안" to "jian",
            "하린" to "harin", "시은" to "sieun", "유진" to "yujin", "채은" to "chaeeun", "가은" to "gaeun", "민지" to "minji",
        )
        val givenEn = listOf(
            "James", "Mary", "John", "Patricia", "Robert", "Jennifer", "Michael", "Linda", "William", "Elizabeth", "David", "Barbara",
            "Richard", "Susan", "Joseph", "Jessica", "Thomas", "Sarah", "Charles", "Karen", "Daniel", "Nancy", "Matthew", "Lisa",
            "Anthony", "Betty", "Mark", "Sandra", "Steven", "Ashley", "Paul", "Emily", "Andrew", "Donna", "Joshua", "Michelle",
        )
        val surnamesEn = listOf(
            "Smith", "Johnson", "Williams", "Brown", "Jones", "Garcia", "Miller", "Davis", "Rodriguez", "Martinez", "Hernandez",
            "Lopez", "Gonzalez", "Wilson", "Anderson", "Thomas", "Taylor", "Moore", "Jackson", "Martin", "Lee", "Perez", "Thompson",
            "White", "Harris", "Sanchez", "Clark", "Ramirez", "Lewis", "Robinson",
        )
        val domains = listOf("example.com", "example.net", "example.org")
        val textKo = listOf(
            "데이터", "고객", "주문", "상품", "배송", "결제", "확인", "요청", "처리", "완료", "등록", "변경", "취소", "안내", "서비스",
            "관리", "시스템", "회원", "정보", "문의", "답변", "이벤트", "할인", "재고", "입고", "출고", "정산", "보고서", "일정", "회의",
            "프로젝트", "개발", "테스트", "운영", "점검", "계약", "매출", "분석", "품질", "검토", "승인", "반려", "접수", "발송", "예약",
            "갱신", "만료", "신규", "기존", "기본", "추가", "사항", "내용", "결과", "기준", "대상", "기간", "목록", "상세", "금액",
            "수량", "단가", "합계", "비고", "참고", "진행", "예정",
        )
        val textEn = listOf(
            "order", "customer", "product", "delivery", "payment", "request", "review", "report", "service", "account", "update",
            "cancel", "notice", "system", "member", "info", "question", "answer", "event", "discount", "stock", "invoice", "schedule",
            "meeting", "project", "release", "test", "daily", "weekly", "monthly", "new", "basic", "extra", "detail", "result",
            "target", "period", "list", "amount", "quantity", "price", "total", "note", "pending", "approved", "shipped", "returned",
        )
        val citiesKo = listOf("서울", "부산", "인천", "대구", "대전", "광주", "울산", "수원", "성남", "고양", "용인", "창원", "청주", "전주", "천안", "제주")
        val citiesEn = listOf(
            "Springfield", "Riverside", "Franklin", "Greenville", "Bristol", "Clinton", "Fairview", "Salem", "Madison", "Georgetown",
            "Arlington", "Ashland",
        )
        val districtsKo = listOf(
            "서울특별시 강남구", "서울특별시 서초구", "서울특별시 송파구", "서울특별시 마포구", "서울특별시 종로구", "서울특별시 영등포구",
            "서울특별시 용산구", "서울특별시 성동구", "서울특별시 관악구", "부산광역시 해운대구", "부산광역시 부산진구", "부산광역시 동래구",
            "대구광역시 수성구", "인천광역시 연수구", "인천광역시 부평구", "광주광역시 서구", "대전광역시 유성구", "울산광역시 남구",
            "경기도 성남시 분당구", "경기도 수원시 영통구", "경기도 고양시 일산동구", "경기도 용인시 수지구", "경기도 화성시", "경기도 부천시",
            "강원특별자치도 춘천시", "충청북도 청주시 흥덕구", "충청남도 천안시 서북구", "전북특별자치도 전주시 완산구", "전라남도 여수시",
            "경상북도 포항시 남구", "경상남도 창원시 성산구", "제주특별자치도 제주시",
        )
        val roadsKo = listOf(
            "중앙로", "세종대로", "테헤란로", "한강대로", "올림픽로", "판교역로", "해운대로", "시청로", "대학로", "공원로", "역삼로",
            "강남대로", "월드컵로", "경인로", "문화로", "새마을로", "번영로", "평화로",
        )
        val streetsEn = listOf("Main St", "Oak Ave", "Maple St", "Cedar Rd", "Park Ave", "Elm St", "Lake Rd", "Hill St", "Pine Ave", "River Rd")
        val companyKo = listOf("한빛", "미래", "대한", "새롬", "누리", "푸른", "바른", "하나", "동방", "세종", "태평", "금강", "한결", "다온")
        val companySuffixKo = listOf("전자", "물산", "건설", "식품", "상사", "테크", "소프트", "제약", "화학", "유통", "정보통신", "물류")
        val companySuffixEn = listOf("Industries", "Systems", "Labs", "Group", "Foods", "Logistics", "Partners", "Trading")
        val departmentsKo = listOf("영업부", "인사부", "재무부", "개발팀", "기획팀", "마케팅팀", "고객지원팀", "품질관리팀", "구매팀", "총무팀")
        val jobsKo = listOf("사원", "주임", "대리", "과장", "차장", "부장", "이사")
        val jobsEn = listOf("STAFF", "CLERK", "ANALYST", "ENGINEER", "MANAGER", "DIRECTOR")
        val departmentsEn = listOf("Sales", "HR", "Finance", "Engineering", "Planning", "Marketing", "Support", "Quality", "Purchasing", "Admin")
        val productsKo = listOf("노트북", "모니터", "키보드", "마우스", "스마트폰", "태블릿", "이어폰", "프린터", "의자", "책상", "커피", "녹차", "생수", "우유", "라면")
        val productsEn = listOf(
            "Laptop", "Monitor", "Keyboard", "Mouse", "Smartphone", "Tablet", "Earphones", "Printer", "Chair", "Desk", "Coffee",
            "Green Tea", "Water", "Milk", "Noodles",
        )
        val countriesKo = listOf("대한민국", "미국", "일본", "중국", "베트남", "독일", "영국", "프랑스", "캐나다", "호주")
        val countriesEn = listOf("Korea", "United States", "Japan", "China", "Vietnam", "Germany", "United Kingdom", "France", "Canada", "Australia")
    }
}
