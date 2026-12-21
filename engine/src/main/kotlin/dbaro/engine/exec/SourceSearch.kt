package dbaro.engine.exec

import java.sql.Connection
import java.sql.PreparedStatement
import java.sql.SQLException
import java.sql.Statement

/**
 * DB 안 소스 검색: 프로시저·함수·패키지·트리거·타입·뷰의 저장된 소스에서 글을 찾는다 (grep처럼 줄 단위).
 * - Oracle·Tibero: DBA_SOURCE (권한이 없으면 ALL_SOURCE). 뷰는 DBA_VIEWS·ALL_VIEWS의 TEXT_VC로 거른 뒤
 *   4000바이트를 넘는 뷰만 TEXT(LONG)를 읽는다. 구체화 뷰는 MVIEWS.QUERY
 * - PostgreSQL: 함수·프로시저 prosrc (확장이 만든 것 제외), 뷰·구체화 뷰 pg_get_viewdef
 * - MySQL·MariaDB: information_schema의 ROUTINES·VIEWS·TRIGGERS·EVENTS
 *
 * DB에서는 대소문자를 가리지 않는 LIKE로 넉넉히 거르고, 대소문자 구분과 낱말 단위는 여기서 다시 본다.
 * 줄 번호는 DB가 저장한 소스 기준이다: Oracle은 ALL_SOURCE.LINE (패키지 본문은 본문 안의 줄, 오류 스택과 같다),
 * PostgreSQL 함수는 본문($$ 안), 뷰는 정의 안의 줄.
 */
object SourceSearch {
    /** 찾을 수 있는 종류 */
    val TYPES = listOf(
        "PROCEDURE", "FUNCTION", "PACKAGE", "PACKAGE BODY", "TRIGGER", "TYPE", "TYPE BODY", "VIEW", "MATERIALIZED VIEW", "EVENT",
    )

    private val ORACLE_SOURCE_TYPES = listOf("PROCEDURE", "FUNCTION", "PACKAGE", "PACKAGE BODY", "TRIGGER", "TYPE", "TYPE BODY")
    private const val MYSQL_SYSTEM = "('mysql', 'sys', 'performance_schema', 'information_schema')"

    /** 한 줄에 보이는 글의 최대 길이 (MySQL 뷰 정의처럼 한 줄이 아주 길면 찾은 곳 둘레만) */
    private const val LINE_LIMIT = 400

    class Request(
        val text: String,
        /** null이면 DB가 관리하는 스키마를 뺀 모든 스키마 */
        val schema: String?,
        val matchCase: Boolean = false,
        val wholeWord: Boolean = false,
        val types: Set<String> = TYPES.toSet(),
        val maxMatches: Int = 2000,
    )

    fun run(dbType: String, c: Connection, request: Request, cancelled: () -> Boolean, running: (Statement?) -> Unit): Map<String, Any?> {
        if (request.text.isBlank()) throw SQLException("Enter the text to search for.")
        val found = Found(request, cancelled)
        try {
            when (dbType) {
                "oracle", "tibero" -> oracle(dbType, c, found, running)
                "postgres" -> postgres(c, found, running)
                "mysql", "mariadb" -> mySql(c, found, running)
                else -> throw SQLException("Searching the source is not supported for this database.")
            }
        } catch (e: SQLException) {
            // 취소: 그때까지 찾은 것을 돌려준다
            if (!cancelled()) throw e
        } finally {
            running(null)
        }
        return mapOf(
            "matches" to found.matches,
            "objects" to found.objects.size,
            "truncated" to found.truncated,
            "cancelled" to cancelled(),
            "dictionary" to found.dictionary,
        )
    }

    // ---------------------------------------------------------------------
    // 찾기

    /** [line]에서 [needle]이 처음 나오는 자리 (0부터), 없으면 -1. 낱말 단위면 앞뒤가 이름 글자가 아닌 곳만 */
    internal fun find(line: String, needle: String, matchCase: Boolean, wholeWord: Boolean): Int {
        if (needle.isEmpty()) return -1
        var from = 0
        while (from <= line.length - needle.length) {
            val at = line.indexOf(needle, from, ignoreCase = !matchCase)
            if (at < 0) return -1
            val startOk = !wholeWord || !wordChar(needle.first()) || at == 0 || !wordChar(line[at - 1])
            val end = at + needle.length
            val endOk = !wholeWord || !wordChar(needle.last()) || end == line.length || !wordChar(line[end])
            if (startOk && endOk) return at
            from = at + 1
        }
        return -1
    }

    private fun wordChar(ch: Char) = ch.isLetterOrDigit() || ch == '_' || ch == '$' || ch == '#'

    /** LIKE 패턴 (! 를 이스케이프 문자로: MySQL 문자열의 \ 규칙과 부딪히지 않게) */
    internal fun likePattern(text: String, upper: Boolean): String {
        val escaped = buildString {
            for (ch in if (upper) text.uppercase() else text) {
                if (ch == '!' || ch == '%' || ch == '_') append('!')
                append(ch)
            }
        }
        return "%$escaped%"
    }

    /** 긴 줄은 찾은 곳 둘레만 (앞뒤를 … 로) */
    internal fun excerpt(line: String, at: Int, length: Int): String {
        if (line.length <= LINE_LIMIT) return line
        val start = (at - 80).coerceAtLeast(0)
        val end = (at + length + LINE_LIMIT - 80).coerceAtMost(line.length)
        return (if (start > 0) "…" else "") + line.substring(start, end) + (if (end < line.length) "…" else "")
    }

    private class Found(val request: Request, val cancelled: () -> Boolean) {
        val matches = ArrayList<Map<String, Any?>>()
        val objects = LinkedHashSet<String>()
        var truncated = false
        var dictionary: String? = null

        /** 더 찾지 않는다 (가득 찼거나 취소) */
        val done: Boolean get() = truncated || cancelled()

        fun line(schema: String, name: String, type: String, number: Int, raw: String) {
            if (done) return
            val text = raw.trimEnd('\n', '\r').replace("\r", "").replace('\n', ' ')
            val at = find(text, request.text, request.matchCase, request.wholeWord)
            if (at < 0) return
            if (matches.size >= request.maxMatches) {
                truncated = true
                return
            }
            objects.add("$schema\u0000$name\u0000$type")
            matches.add(
                linkedMapOf(
                    "schema" to schema,
                    "name" to name,
                    "type" to type,
                    "line" to number,
                    "column" to at + 1,
                    "text" to excerpt(text, at, request.text.length),
                ),
            )
        }

        /** 여러 줄인 소스 하나 */
        fun source(schema: String, name: String, type: String, text: String?) {
            if (text == null) return
            text.split('\n').forEachIndexed { index, line -> line(schema, name, type, index + 1, line) }
        }
    }

    private fun PreparedStatement.bind(params: List<Any?>): PreparedStatement {
        params.forEachIndexed { index, value -> setObject(index + 1, value) }
        return this
    }

    /** 결과를 한 행씩 읽는다. 가득 차거나 취소하면 멈춘다 */
    private fun each(c: Connection, sql: String, params: List<Any?>, found: Found, running: (Statement?) -> Unit, row: (java.sql.ResultSet) -> Unit) {
        if (found.done) return
        c.prepareStatement(sql.trimIndent()).use { statement ->
            statement.fetchSize = 500
            running(statement)
            statement.bind(params).executeQuery().use { rs ->
                while (!found.done && rs.next()) row(rs)
            }
        }
    }

    // ---------------------------------------------------------------------
    // Oracle·Tibero

    private fun oracle(dbType: String, c: Connection, found: Found, running: (Statement?) -> Unit) {
        val request = found.request
        val system = TopSql.oracleSystemSchemas(dbType, c)
        val text = if (request.matchCase) "TEXT" else "UPPER(TEXT)"
        val like = likePattern(request.text, !request.matchCase)
        fun owner(column: String) = if (request.schema != null) "$column = ?" else "$column NOT IN ($system)"
        val ownerParams = listOfNotNull(request.schema)

        // DBA_ 뷰가 빠르고 모두 보인다. 권한이 없으면 ALL_
        val prefix = listOf("DBA", "ALL").first { prefix ->
            prefix == "ALL" || runCatching {
                c.createStatement().use { it.executeQuery("SELECT 1 FROM DBA_SOURCE WHERE ROWNUM = 1").use { } }
            }.isSuccess
        }
        found.dictionary = prefix

        val sourceTypes = ORACLE_SOURCE_TYPES.filter { it in request.types }
        if (sourceTypes.isNotEmpty()) {
            each(
                c,
                "SELECT OWNER, NAME, TYPE, LINE, TEXT FROM ${prefix}_SOURCE WHERE ${owner("OWNER")} " +
                    "AND TYPE IN (${sourceTypes.joinToString(", ") { "'$it'" }}) AND $text LIKE ? ESCAPE '!' " +
                    "ORDER BY OWNER, NAME, TYPE, LINE",
                ownerParams + like,
                found, running,
            ) { rs -> found.line(rs.getString(1), rs.getString(2), rs.getString(3), rs.getInt(4), rs.getString(5).orEmpty()) }
        }

        if ("VIEW" in request.types) oracleViews(c, prefix, owner("OWNER"), ownerParams, like, found, running)

        if ("MATERIALIZED VIEW" in request.types && !found.done) {
            // QUERY는 LONG이라 LIKE로 거를 수 없다 (구체화 뷰는 많지 않다)
            runCatching {
                each(c, "SELECT OWNER, MVIEW_NAME, QUERY FROM ${prefix}_MVIEWS WHERE ${owner("OWNER")} ORDER BY OWNER, MVIEW_NAME",
                    ownerParams, found, running) { rs ->
                    found.source(rs.getString(1), rs.getString(2), "MATERIALIZED VIEW", rs.getString(3))
                }
            }.onFailure { if (found.cancelled()) throw it }
        }
    }

    private fun oracleViews(
        c: Connection, prefix: String, ownerFilter: String, ownerParams: List<Any?>, like: String, found: Found,
        running: (Statement?) -> Unit,
    ) {
        if (found.done) return
        val textVc = if (found.request.matchCase) "TEXT_VC" else "UPPER(TEXT_VC)"
        // TEXT_VC (12c부터): 앞 4000바이트. 그보다 긴 뷰는 TEXT를 따로 읽는다
        val long = ArrayList<Pair<String, String>>()
        val viaTextVc = try {
            each(
                c,
                "SELECT OWNER, VIEW_NAME, CASE WHEN TEXT_VC IS NULL OR LENGTHB(TEXT_VC) >= 3990 THEN 1 ELSE 0 END, TEXT_VC " +
                    "FROM ${prefix}_VIEWS WHERE $ownerFilter AND ($textVc LIKE ? ESCAPE '!' OR TEXT_VC IS NULL OR LENGTHB(TEXT_VC) >= 3990) " +
                    "ORDER BY OWNER, VIEW_NAME",
                ownerParams + like,
                found, running,
            ) { rs ->
                if (rs.getInt(3) == 1) long.add(rs.getString(1) to rs.getString(2))
                else found.source(rs.getString(1), rs.getString(2), "VIEW", rs.getString(4))
            }
            true
        } catch (e: SQLException) {
            // TEXT_VC가 없다 (11g, Tibero)
            if (found.cancelled()) throw e
            false
        }
        if (viaTextVc && long.isEmpty()) return
        // 긴 뷰 (또는 TEXT_VC가 없는 DB의 모든 뷰): TEXT(LONG)를 읽어 여기서 찾는다
        val wanted = long.toHashSet()
        val longFilter = if (viaTextVc) " AND LENGTHB(TEXT_VC) >= 3990" else ""
        each(
            c,
            "SELECT OWNER, VIEW_NAME, TEXT FROM ${prefix}_VIEWS WHERE $ownerFilter$longFilter ORDER BY OWNER, VIEW_NAME",
            ownerParams, found, running,
        ) { rs ->
            val owner = rs.getString(1)
            val name = rs.getString(2)
            if (!viaTextVc || (owner to name) in wanted) found.source(owner, name, "VIEW", rs.getString(3))
        }
    }

    // ---------------------------------------------------------------------
    // PostgreSQL

    private fun postgres(c: Connection, found: Found, running: (Statement?) -> Unit) {
        val request = found.request
        val like = likePattern(request.text, upper = false)
        val op = if (request.matchCase) "LIKE" else "ILIKE"
        val schemaFilter = if (request.schema != null) "n.nspname = ?"
        else "n.nspname NOT IN ('pg_catalog', 'information_schema') AND n.nspname !~ '^pg_(toast|temp_)'"
        val schemaParams = listOfNotNull(request.schema)

        val routines = listOf("FUNCTION", "PROCEDURE").filter { it in request.types }
        if (routines.isNotEmpty()) {
            val pg11 = runCatching { c.metaData.databaseMajorVersion >= 11 }.getOrDefault(true)
            val kind = if (pg11) "CASE p.prokind WHEN 'p' THEN 'PROCEDURE' ELSE 'FUNCTION' END" else "'FUNCTION'"
            val kinds = buildList {
                if ("FUNCTION" in routines) add("'f'")
                if ("PROCEDURE" in routines) add("'p'")
            }
            val kindFilter = if (pg11) "p.prokind IN (${kinds.joinToString(", ")})" else "NOT p.proisagg"
            if (pg11 || "FUNCTION" in routines) {
                each(
                    c,
                    """
                    SELECT n.nspname, p.proname, $kind, p.prosrc
                      FROM pg_proc p
                      JOIN pg_namespace n ON n.oid = p.pronamespace
                      JOIN pg_language l ON l.oid = p.prolang
                     WHERE $kindFilter AND l.lanname NOT IN ('c', 'internal') AND $schemaFilter
                       AND p.prosrc $op ? ESCAPE '!'
                       AND NOT EXISTS (SELECT 1 FROM pg_depend d WHERE d.classid = 'pg_proc'::regclass AND d.objid = p.oid AND d.deptype = 'e')
                     ORDER BY 1, 2, p.oid
                    """,
                    schemaParams + like,
                    found, running,
                ) { rs -> found.source(rs.getString(1), rs.getString(2), rs.getString(3), rs.getString(4)) }
            }
        }

        val relkinds = buildList {
            if ("VIEW" in request.types) add("'v'")
            if ("MATERIALIZED VIEW" in request.types) add("'m'")
        }
        if (relkinds.isNotEmpty()) {
            each(
                c,
                """
                SELECT n.nspname, c.relname, CASE c.relkind WHEN 'm' THEN 'MATERIALIZED VIEW' ELSE 'VIEW' END, d.def
                  FROM pg_class c
                  JOIN pg_namespace n ON n.oid = c.relnamespace
                  CROSS JOIN LATERAL (SELECT pg_get_viewdef(c.oid, true) AS def) d
                 WHERE c.relkind IN (${relkinds.joinToString(", ")}) AND $schemaFilter
                   AND d.def $op ? ESCAPE '!'
                   AND NOT EXISTS (SELECT 1 FROM pg_depend e WHERE e.classid = 'pg_class'::regclass AND e.objid = c.oid AND e.deptype = 'e')
                 ORDER BY 1, 2
                """,
                schemaParams + like,
                found, running,
            ) { rs -> found.source(rs.getString(1), rs.getString(2), rs.getString(3), rs.getString(4)) }
        }
    }

    // ---------------------------------------------------------------------
    // MySQL·MariaDB

    private fun mySql(c: Connection, found: Found, running: (Statement?) -> Unit) {
        val request = found.request
        val like = likePattern(request.text, !request.matchCase)
        fun filter(schemaColumn: String, column: String): String {
            val schema = if (request.schema != null) "$schemaColumn = ?" else "$schemaColumn NOT IN $MYSQL_SYSTEM"
            val text = if (request.matchCase) column else "UPPER($column)"
            return "$schema AND $text LIKE ? ESCAPE '!'"
        }
        val params = listOfNotNull(request.schema) + like

        val routines = listOf("PROCEDURE", "FUNCTION").filter { it in request.types }
        if (routines.isNotEmpty()) {
            each(
                c,
                "SELECT ROUTINE_SCHEMA, ROUTINE_NAME, ROUTINE_TYPE, ROUTINE_DEFINITION FROM information_schema.ROUTINES " +
                    "WHERE ROUTINE_TYPE IN (${routines.joinToString(", ") { "'$it'" }}) AND ${filter("ROUTINE_SCHEMA", "ROUTINE_DEFINITION")} " +
                    "ORDER BY 1, 2",
                params, found, running,
            ) { rs -> found.source(rs.getString(1), rs.getString(2), rs.getString(3), rs.getString(4)) }
        }
        if ("TRIGGER" in request.types) {
            each(
                c,
                "SELECT TRIGGER_SCHEMA, TRIGGER_NAME, ACTION_STATEMENT FROM information_schema.TRIGGERS " +
                    "WHERE ${filter("TRIGGER_SCHEMA", "ACTION_STATEMENT")} ORDER BY 1, 2",
                params, found, running,
            ) { rs -> found.source(rs.getString(1), rs.getString(2), "TRIGGER", rs.getString(3)) }
        }
        if ("VIEW" in request.types) {
            each(
                c,
                "SELECT TABLE_SCHEMA, TABLE_NAME, VIEW_DEFINITION FROM information_schema.VIEWS " +
                    "WHERE ${filter("TABLE_SCHEMA", "VIEW_DEFINITION")} ORDER BY 1, 2",
                params, found, running,
            ) { rs -> found.source(rs.getString(1), rs.getString(2), "VIEW", rs.getString(3)) }
        }
        if ("EVENT" in request.types) {
            each(
                c,
                "SELECT EVENT_SCHEMA, EVENT_NAME, EVENT_DEFINITION FROM information_schema.EVENTS " +
                    "WHERE ${filter("EVENT_SCHEMA", "EVENT_DEFINITION")} ORDER BY 1, 2",
                params, found, running,
            ) { rs -> found.source(rs.getString(1), rs.getString(2), "EVENT", rs.getString(3)) }
        }
    }
}
