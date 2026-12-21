package dbaro.engine.exec

import java.sql.Connection
import java.sql.SQLException
import java.sql.Timestamp

/**
 * PL/SQL 객체 (Oracle·Tibero 프로시저·함수·패키지·트리거·타입, 뷰): 컴파일 오류, INVALID 객체, 다시 컴파일, 고칠 소스.
 *
 * 컴파일 오류의 줄(ALL_ERRORS.LINE)은 저장된 소스 기준이다. 저장된 소스는 객체 종류 낱말(PROCEDURE ...)부터라
 * 1번 줄이 그 낱말이 있는 줄이고 (앞의 CREATE OR REPLACE와 스키마 이름은 저장하지 않는다),
 * 트리거는 머리(BEFORE INSERT ON ...)를 빼고 본문 블록(DECLARE 또는 BEGIN)이 있는 줄이 1번 줄이다.
 * 실행한 문장에서 그 자리를 찾아 오류마다 문장 안의 글자 위치(offset)를 붙인다.
 */
object PlSql {
    /** 컴파일 오류를 남기는 객체 종류 (ALL_ERRORS.TYPE) */
    private val ERROR_TYPES = setOf(
        "PROCEDURE", "FUNCTION", "PACKAGE", "PACKAGE BODY", "TRIGGER", "TYPE", "TYPE BODY", "VIEW", "LIBRARY",
        "JAVA SOURCE", "DIMENSION",
    )

    /** 소스를 고칠 수 있는 종류 */
    val SOURCE_TYPES = setOf("PROCEDURE", "FUNCTION", "PACKAGE", "PACKAGE BODY", "TRIGGER", "TYPE", "TYPE BODY")

    // ---------------------------------------------------------------------
    // 문장 머리 읽기

    /** [end]: 토큰이 끝난 다음 글자 위치 (따옴표 이름은 닫는 따옴표 다음) */
    internal class Token(val text: String, val start: Int, val quoted: Boolean, val end: Int = start + text.length) {
        val upper: String get() = if (quoted) text else text.uppercase()
        fun isWord(word: String) = !quoted && text.equals(word, ignoreCase = true)
    }

    /** 주석·공백을 건너뛰며 낱말·따옴표 이름("" 또는 MySQL ``)·기호를 하나씩 (문자열은 ' 하나로). [limit]개까지 */
    internal fun tokens(sql: String, limit: Int = 400): List<Token> {
        val result = ArrayList<Token>()
        var i = 0
        val n = sql.length
        while (i < n && result.size < limit) {
            val ch = sql[i]
            when {
                ch.isWhitespace() -> i++
                ch == '-' && i + 1 < n && sql[i + 1] == '-' -> {
                    val end = sql.indexOf('\n', i)
                    i = if (end < 0) n else end + 1
                }
                ch == '/' && i + 1 < n && sql[i + 1] == '*' -> {
                    val end = sql.indexOf("*/", i + 2)
                    i = if (end < 0) n else end + 2
                }
                ch == '"' || ch == '`' -> {
                    val close = sql.indexOf(ch, i + 1)
                    val stop = if (close < 0) n else close
                    val next = if (close < 0) n else close + 1
                    result.add(Token(sql.substring(i + 1, stop), i, true, next))
                    i = next
                }
                ch == '\'' -> {
                    var j = i + 1
                    while (j < n) {
                        if (sql[j] == '\'') {
                            if (j + 1 < n && sql[j + 1] == '\'') j += 2 else break
                        } else j++
                    }
                    result.add(Token("'", i, false))
                    i = (j + 1).coerceAtMost(n)
                }
                ch.isLetterOrDigit() || ch == '_' || ch == '$' || ch == '#' -> {
                    var j = i + 1
                    while (j < n && (sql[j].isLetterOrDigit() || sql[j] == '_' || sql[j] == '$' || sql[j] == '#')) j++
                    result.add(Token(sql.substring(i, j), i, false))
                    i = j
                }
                else -> {
                    result.add(Token(ch.toString(), i, false))
                    i++
                }
            }
        }
        return result
    }

    /**
     * 만들거나 컴파일하는 객체.
     * [keywordAt]: 저장된 소스의 1번 줄이 시작하는 글자 위치 (CREATE 문장만. 트리거는 본문 블록의 DECLARE·BEGIN)
     */
    class CompiledUnit(
        val schema: String?,
        val name: String,
        val type: String,
        val errorTypes: List<String>,
        val keywordAt: Int?,
    )

    private fun objectName(tokens: List<Token>, at: Int): Triple<String?, String, Int>? {
        val first = tokens.getOrNull(at) ?: return null
        if (!first.quoted && !(first.text[0].isLetter())) return null
        val dot = tokens.getOrNull(at + 1)
        val second = tokens.getOrNull(at + 2)
        if (dot != null && dot.text == "." && !dot.quoted && second != null && (second.quoted || second.text[0].isLetter()))
            return Triple(first.upper, second.upper, at + 3)
        return Triple(null, first.upper, at + 1)
    }

    /** 객체 종류 낱말 (PACKAGE BODY처럼 두 낱말이면 함께). 다음 자리를 함께 돌려준다 */
    private fun objectType(tokens: List<Token>, at: Int): Pair<String, Int>? {
        val word = tokens.getOrNull(at)?.takeIf { !it.quoted }?.upper ?: return null
        val next = tokens.getOrNull(at + 1)
        return when (word) {
            "PACKAGE", "TYPE" -> if (next != null && next.isWord("BODY")) "$word BODY" to at + 2 else word to at + 1
            "JAVA" -> if (next != null && next.isWord("SOURCE")) "JAVA SOURCE" to at + 2 else null
            "PROCEDURE", "FUNCTION", "TRIGGER", "VIEW", "LIBRARY", "DIMENSION" -> word to at + 1
            "MATERIALIZED" -> if (next != null && next.isWord("VIEW")) "MATERIALIZED VIEW" to at + 2 else null
            "SYNONYM" -> word to at + 1
            else -> null
        }
    }

    /**
     * CREATE [OR REPLACE] [EDITIONABLE|NONEDITIONABLE|EDITIONING] [FORCE|NO FORCE] 종류 [IF NOT EXISTS] [스키마.]이름 ...
     * 또는 ALTER 종류 [스키마.]이름 COMPILE [BODY|SPECIFICATION|PACKAGE]. 아니면 null
     */
    fun parse(sql: String): CompiledUnit? {
        val tokens = tokens(sql)
        val head = tokens.firstOrNull() ?: return null
        return when {
            head.isWord("CREATE") -> parseCreate(tokens)
            head.isWord("ALTER") -> parseAlter(tokens)
            else -> null
        }
    }

    private fun parseCreate(tokens: List<Token>): CompiledUnit? {
        var i = 1
        if (tokens.getOrNull(i)?.isWord("OR") == true && tokens.getOrNull(i + 1)?.isWord("REPLACE") == true) i += 2
        while (true) {
            val word = tokens.getOrNull(i) ?: return null
            when {
                word.isWord("EDITIONABLE") || word.isWord("NONEDITIONABLE") || word.isWord("EDITIONING") || word.isWord("FORCE") -> i++
                word.isWord("NO") && tokens.getOrNull(i + 1)?.isWord("FORCE") == true -> i += 2
                else -> break
            }
        }
        val keyword = tokens[i]
        val (type, afterType) = objectType(tokens, i) ?: return null
        if (type == "MATERIALIZED VIEW" || type == "SYNONYM") return null
        var at = afterType
        if (tokens.getOrNull(at)?.isWord("IF") == true && tokens.getOrNull(at + 1)?.isWord("NOT") == true) at += 3
        val (schema, name, afterName) = objectName(tokens, at) ?: return null
        val base = if (type == "TRIGGER") triggerBody(tokens, afterName) else keyword.start
        return CompiledUnit(schema, name, type, listOf(type), base)
    }

    /** 트리거 머리 뒤 본문 블록이 시작하는 자리 (괄호 밖의 첫 DECLARE·BEGIN, COMPOUND TRIGGER면 null) */
    private fun triggerBody(tokens: List<Token>, from: Int): Int? {
        var depth = 0
        for (index in from until tokens.size) {
            val token = tokens[index]
            when {
                token.text == "(" && !token.quoted -> depth++
                token.text == ")" && !token.quoted -> depth = (depth - 1).coerceAtLeast(0)
                depth > 0 -> Unit
                token.isWord("COMPOUND") -> return null
                token.isWord("DECLARE") || token.isWord("BEGIN") -> return token.start
            }
        }
        return null
    }

    private fun parseAlter(tokens: List<Token>): CompiledUnit? {
        val (type, afterType) = objectType(tokens, 1) ?: return null
        val (schema, name, afterName) = objectName(tokens, afterType) ?: return null
        val compile = tokens.getOrNull(afterName)
        if (compile == null || !compile.isWord("COMPILE")) return null
        val part = tokens.getOrNull(afterName + 1)
        val errorTypes = when (type) {
            "PACKAGE" -> when {
                part?.isWord("BODY") == true -> listOf("PACKAGE BODY")
                part?.isWord("SPECIFICATION") == true -> listOf("PACKAGE")
                else -> listOf("PACKAGE", "PACKAGE BODY")
            }
            "TYPE" -> when {
                part?.isWord("BODY") == true -> listOf("TYPE BODY")
                part?.isWord("SPECIFICATION") == true -> listOf("TYPE")
                else -> listOf("TYPE", "TYPE BODY")
            }
            "MATERIALIZED VIEW", "SYNONYM" -> emptyList()
            else -> listOf(type)
        }
        return CompiledUnit(schema, name, if (errorTypes.size == 1) errorTypes[0] else type, errorTypes, null)
    }

    /** 저장된 소스의 (line, position)이 문장 안에서 몇 번째 글자인지. 줄 끝을 넘으면 줄 끝 */
    internal fun offsetOf(sql: String, base: Int, line: Int, position: Int): Int? {
        if (line < 1 || base < 0 || base > sql.length) return null
        var start = base
        repeat(line - 1) {
            val newline = sql.indexOf('\n', start)
            if (newline < 0) return null
            start = newline + 1
        }
        var end = sql.indexOf('\n', start)
        if (end < 0) end = sql.length
        if (end > start && sql[end - 1] == '\r') end--
        return (start + (position - 1).coerceAtLeast(0)).coerceAtMost(end)
    }

    // ---------------------------------------------------------------------
    // 실행 뒤 컴파일 결과

    /**
     * 쿼리 탭·CLI에서 실행해 성공한 문장이 PL/SQL 객체를 만들거나 컴파일했으면 그 결과 (상태와 오류). 아니면 null.
     * 오류에는 문장 안 위치(offset, 0부터)를 붙인다 (CREATE 문장이고 그 객체의 오류일 때).
     */
    fun compiled(c: Connection, sql: String, currentSchema: () -> String?): Map<String, Any?>? {
        val unit = runCatching { parse(sql) }.getOrNull() ?: return null
        if (unit.errorTypes.isEmpty()) return null
        val owner = unit.schema ?: currentSchema() ?: return null
        val errors = runCatching { errors(c, owner, unit.name, unit.errorTypes) }.getOrElse { return null }
        val status = runCatching { status(c, owner, unit.name, unit.errorTypes) }.getOrNull()
        val located = errors.map { error ->
            val base = unit.keywordAt
            val offset = if (base != null && error["type"] == unit.type)
                offsetOf(sql, base, (error["line"] as Number).toInt(), (error["position"] as Number).toInt())
            else null
            if (offset == null) error else error + ("offset" to offset)
        }
        return mapOf("schema" to owner, "name" to unit.name, "type" to unit.type, "status" to status, "errors" to located)
    }

    /** 객체의 컴파일 오류·경고 (types가 비면 모든 종류). PL/SQL 경고(PLW-)는 warning */
    fun errors(c: Connection, owner: String, name: String, types: List<String> = emptyList()): List<Map<String, Any?>> {
        val typeFilter = if (types.isEmpty()) "" else " AND TYPE IN (${types.joinToString(", ") { "?" }})"
        val params = listOf(owner, name) + types
        fun query(withAttribute: Boolean): List<Map<String, Any?>> {
            val attribute = if (withAttribute) ", ATTRIBUTE" else ""
            return c.prepareStatement(
                "SELECT TYPE, LINE, POSITION, TEXT$attribute FROM ALL_ERRORS WHERE OWNER = ? AND NAME = ?$typeFilter " +
                    "ORDER BY TYPE, SEQUENCE",
            ).use { statement ->
                params.forEachIndexed { index, value -> statement.setString(index + 1, value) }
                statement.executeQuery().use { rs ->
                    buildList {
                        while (rs.next()) {
                            val text = rs.getString(4).orEmpty().trimEnd()
                            val warning = if (withAttribute) rs.getString(5) == "WARNING" else text.startsWith("PLW-")
                            add(
                                mapOf(
                                    "type" to rs.getString(1),
                                    "line" to rs.getLong(2),
                                    "position" to rs.getLong(3),
                                    "text" to text,
                                    "warning" to warning,
                                ),
                            )
                        }
                    }
                }
            }
        }
        // Tibero 등 ATTRIBUTE 컬럼이 없는 DB
        return try {
            query(true)
        } catch (e: SQLException) {
            if (e.errorCode == 904) query(false) else throw e
        }
    }

    /** 객체 상태: 종류 중 하나라도 INVALID면 INVALID. 객체가 없으면 null */
    private fun status(c: Connection, owner: String, name: String, types: List<String>): String? {
        val statuses = c.prepareStatement(
            "SELECT STATUS FROM ALL_OBJECTS WHERE OWNER = ? AND OBJECT_NAME = ? AND OBJECT_TYPE IN (${types.joinToString(", ") { "?" }})",
        ).use { statement ->
            (listOf(owner, name) + types).forEachIndexed { index, value -> statement.setString(index + 1, value) }
            statement.executeQuery().use { rs -> buildList { while (rs.next()) add(rs.getString(1)) } }
        }
        if (statuses.isEmpty()) return null
        return if (statuses.any { it == "INVALID" }) "INVALID" else "VALID"
    }

    // ---------------------------------------------------------------------
    // INVALID 객체

    /**
     * INVALID 객체 목록. [schema]가 null이면 Oracle이 관리하는 스키마를 뺀 모든 스키마.
     * DBA_OBJECTS를 먼저 쓰고 (빠르고 모두 보인다), 권한이 없으면 ALL_OBJECTS.
     */
    fun invalidObjects(dbType: String, c: Connection, schema: String?): Map<String, Any?> {
        val system = TopSql.oracleSystemSchemas(dbType, c)
        fun read(prefix: String): Map<String, Any?> {
            val ownerFilter = if (schema != null) "o.OWNER = ?" else "o.OWNER NOT IN ($system) AND o.OWNER <> 'PUBLIC'"
            val objects = c.prepareStatement(
                "SELECT o.OWNER, o.OBJECT_NAME, o.OBJECT_TYPE, o.LAST_DDL_TIME FROM ${prefix}_OBJECTS o " +
                    "WHERE o.STATUS = 'INVALID' AND $ownerFilter ORDER BY o.OWNER, o.OBJECT_TYPE, o.OBJECT_NAME",
            ).use { statement ->
                if (schema != null) statement.setString(1, schema)
                statement.executeQuery().use { rs ->
                    buildList {
                        while (rs.next() && size < 10_000) {
                            add(
                                linkedMapOf<String, Any?>(
                                    "schema" to rs.getString(1),
                                    "name" to rs.getString(2),
                                    "type" to rs.getString(3),
                                    "lastDdl" to rs.getTimestamp(4)?.let(::timeText),
                                ),
                            )
                        }
                    }
                }
            }
            // 오류 수 (오류가 없이 INVALID인 것은 기댄 객체가 바뀌어 다시 컴파일하면 VALID가 되는 경우가 많다)
            val counts = HashMap<Triple<String, String, String>, Int>()
            runCatching {
                val errorFilter = if (schema != null) "e.OWNER = ?" else "e.OWNER NOT IN ($system)"
                c.prepareStatement(
                    "SELECT e.OWNER, e.NAME, e.TYPE, COUNT(*) FROM ${prefix}_ERRORS e WHERE $errorFilter GROUP BY e.OWNER, e.NAME, e.TYPE",
                ).use { statement ->
                    if (schema != null) statement.setString(1, schema)
                    statement.executeQuery().use { rs ->
                        while (rs.next()) counts[Triple(rs.getString(1), rs.getString(2), rs.getString(3))] = rs.getInt(4)
                    }
                }
            }
            val rows = objects.map { row ->
                row + ("errors" to (counts[Triple(row["schema"].toString(), row["name"].toString(), row["type"].toString())] ?: 0))
            }
            return mapOf("objects" to rows, "dictionary" to prefix, "truncated" to (rows.size >= 10_000))
        }
        return try {
            read("DBA")
        } catch (e: SQLException) {
            read("ALL")
        }
    }

    private fun timeText(time: Timestamp): String = time.toLocalDateTime().withNano(0).toString().replace('T', ' ')

    /** 객체를 다시 컴파일하는 문장 */
    fun compileStatement(schema: String, name: String, type: String): String {
        val qualified = "${Ddl.doubleQuoted(schema)}.${Ddl.doubleQuoted(name)}"
        return when (type.uppercase()) {
            "PACKAGE" -> "ALTER PACKAGE $qualified COMPILE"
            "PACKAGE BODY" -> "ALTER PACKAGE $qualified COMPILE BODY"
            "TYPE" -> "ALTER TYPE $qualified COMPILE"
            "TYPE BODY" -> "ALTER TYPE $qualified COMPILE BODY"
            "PROCEDURE", "FUNCTION", "TRIGGER", "VIEW", "MATERIALIZED VIEW", "DIMENSION", "LIBRARY" ->
                "ALTER ${type.uppercase()} $qualified COMPILE"
            "SYNONYM" -> if (schema == "PUBLIC") "ALTER PUBLIC SYNONYM ${Ddl.doubleQuoted(name)} COMPILE" else "ALTER SYNONYM $qualified COMPILE"
            "JAVA SOURCE" -> "ALTER JAVA SOURCE $qualified COMPILE"
            "JAVA CLASS" -> "ALTER JAVA CLASS $qualified RESOLVE"
            else -> throw SQLException("A ${type.lowercase()} cannot be compiled.")
        }
    }

    /** 다시 컴파일하고 상태·오류를 돌려준다 (오류가 있어도 문장은 성공한다) */
    fun compile(c: Connection, schema: String, name: String, type: String): Map<String, Any?> {
        val sql = compileStatement(schema, name, type)
        c.createStatement().use { it.execute(sql) }
        val types = when (type.uppercase()) {
            "PACKAGE" -> listOf("PACKAGE", "PACKAGE BODY")
            "TYPE" -> listOf("TYPE", "TYPE BODY")
            else -> listOf(type.uppercase())
        }
        val errorTypes = types.filter { it in ERROR_TYPES }
        val errors = if (errorTypes.isEmpty()) emptyList()
        else runCatching { errors(c, schema, name, errorTypes) }.getOrDefault(emptyList())
        return mapOf("sql" to sql, "status" to status(c, schema, name, types), "errors" to errors)
    }

    // ---------------------------------------------------------------------
    // 고칠 소스

    /**
     * 객체를 다시 만드는 CREATE OR REPLACE 문장 (쿼리 탭에서 고쳐 실행하면 컴파일된다).
     * - Oracle·Tibero: ALL_SOURCE 그대로에 스키마 이름을 붙인다. 패키지·타입은 명세와 본문을 함께, 꺼 둔 트리거는 끄는 문장도.
     * - PostgreSQL: pg_get_functiondef (CREATE OR REPLACE)
     * - MariaDB: SHOW CREATE를 CREATE OR REPLACE로, MySQL: DROP ... IF EXISTS 뒤에 SHOW CREATE (MySQL은 바꿔 만들 수 없다)
     * - 뷰·구체화 뷰는 DDL 스크립트 ([Ddl.script], 소스 검색에서 연다)
     */
    fun source(dbType: String, c: Connection, schema: String, name: String, type: String?): Ddl.Result {
        val wanted = type?.uppercase()
        if (wanted == "VIEW" || wanted == "MATERIALIZED VIEW")
            return Ddl.script(dbType, c, Ddl.Request(schema, name, schemaQuoted = true, nameQuoted = true))
        return when (dbType) {
            "oracle", "tibero" -> oracleSource(c, schema, name, type)
            "mysql", "mariadb" -> mySqlSource(c, dbType == "mariadb", schema, name, type)
            else -> Ddl.script(dbType, c, Ddl.Request(schema, name, schemaQuoted = true, nameQuoted = true))
        }
    }

    private fun oracleSource(c: Connection, owner: String, name: String, requested: String?): Ddl.Result {
        val types = c.prepareStatement(
            "SELECT OBJECT_TYPE FROM ALL_OBJECTS WHERE OWNER = ? AND OBJECT_NAME = ? " +
                "AND OBJECT_TYPE IN ('PROCEDURE', 'FUNCTION', 'PACKAGE', 'PACKAGE BODY', 'TRIGGER', 'TYPE', 'TYPE BODY')",
        ).use { statement ->
            statement.setString(1, owner)
            statement.setString(2, name)
            statement.executeQuery().use { rs -> buildSet { while (rs.next()) add(rs.getString(1)) } }
        }
        val wanted = requested?.uppercase()?.removeSuffix(" BODY")
        val type = when {
            wanted != null && (wanted in types || "$wanted BODY" in types) -> wanted
            else -> listOf("PACKAGE", "TYPE", "PROCEDURE", "FUNCTION", "TRIGGER").firstOrNull { it in types || "$it BODY" in types }
        } ?: throw SQLException("No source of $owner.$name: it does not exist or you have no privilege on it.")

        val parts = (if (type == "PACKAGE" || type == "TYPE") listOf(type, "$type BODY") else listOf(type)).mapNotNull { part ->
            val lines = c.prepareStatement("SELECT TEXT FROM ALL_SOURCE WHERE OWNER = ? AND NAME = ? AND TYPE = ? ORDER BY LINE")
                .use { statement ->
                    statement.setString(1, owner)
                    statement.setString(2, name)
                    statement.setString(3, part)
                    statement.executeQuery().use { rs -> buildList { while (rs.next()) add(rs.getString(1).orEmpty()) } }
                }
            if (lines.isEmpty()) null else "CREATE OR REPLACE " + qualify(lines.joinToString("").trimEnd(), owner) + "\n/"
        }
        if (parts.isEmpty()) throw SQLException("No source of $owner.$name: you have no privilege to read it.")
        val script = StringBuilder(parts.joinToString("\n\n"))
        if (type == "TRIGGER") {
            val disabled = runCatching {
                c.prepareStatement("SELECT STATUS FROM ALL_TRIGGERS WHERE OWNER = ? AND TRIGGER_NAME = ?").use { statement ->
                    statement.setString(1, owner)
                    statement.setString(2, name)
                    statement.executeQuery().use { rs -> rs.next() && rs.getString(1) == "DISABLED" }
                }
            }.getOrDefault(false)
            // CREATE OR REPLACE는 트리거를 켠다
            if (disabled) script.append("\n\nALTER TRIGGER ${oracleName(owner)}.${oracleName(name)} DISABLE;")
        }
        return Ddl.Result(owner, name, type, script.append('\n').toString())
    }

    /** 따옴표 없이 써도 되는 이름은 그대로 (대문자 낱말), 아니면 따옴표 */
    internal fun oracleName(name: String): String =
        if (Regex("[A-Z][A-Z0-9_\$#]*").matches(name)) name else Ddl.doubleQuoted(name)

    /**
     * 저장된 소스 첫 줄(PROCEDURE p ...)의 이름 앞에 스키마를 붙인다. 이미 붙어 있으면 그대로.
     * 스키마를 붙여 만든 객체는 Oracle이 저장할 때 스키마 자리를 공백으로 바꿔 두므로 (PROCEDURE      "P")
     * 종류 낱말과 이름 사이의 공백은 한 칸으로, 따옴표가 필요 없는 이름은 따옴표 없이 쓴다.
     */
    internal fun qualify(source: String, owner: String): String {
        val tokens = tokens(source, 12)
        val (_, afterType) = objectType(tokens, 0) ?: return source
        val nameToken = tokens.getOrNull(afterType) ?: return source
        if (tokens.getOrNull(afterType + 1)?.text == ".") return source
        val typeEnd = tokens[afterType - 1].end
        val gap = source.substring(typeEnd, nameToken.start)
        val space = if (gap.isNotEmpty() && gap.all { it == ' ' || it == '\t' }) " " else gap
        val name = if (nameToken.quoted) oracleName(nameToken.text) else nameToken.text
        return source.substring(0, typeEnd) + space + oracleName(owner) + "." + name + source.substring(nameToken.end)
    }

    private fun mySqlSource(c: Connection, mariaDb: Boolean, schema: String, name: String, requested: String?): Ddl.Result {
        val quote = { text: String -> "`" + text.replace("`", "``") + "`" }
        val kind = requested?.uppercase()?.takeIf { it == "PROCEDURE" || it == "FUNCTION" || it == "TRIGGER" || it == "EVENT" }
            ?: c.prepareStatement("SELECT ROUTINE_TYPE FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = ? AND ROUTINE_NAME = ?")
                .use { statement ->
                    statement.setString(1, schema)
                    statement.setString(2, name)
                    statement.executeQuery().use { rs -> if (rs.next()) rs.getString(1) else null }
                }
            ?: "TRIGGER"
        val qualified = "${quote(schema)}.${quote(name)}"
        // SHOW CREATE EVENT는 넷째 컬럼 (Event, sql_mode, time_zone, Create Event)
        val create = c.prepareStatement("SHOW CREATE $kind $qualified").use { statement ->
            statement.executeQuery().use { rs -> if (rs.next()) rs.getString(if (kind == "EVENT") 4 else 3) else null }
        } ?: throw SQLException("No privilege to read the source of $schema.$name.")
        // SHOW CREATE는 스키마 없이 이름만 쓴다: 다른 데이터베이스를 고른 탭에서 실행해도 그 데이터베이스에 만들게 붙인다
        val tokens = tokens(create, 40)
        val keyword = tokens.indexOfFirst { !it.quoted && it.upper == kind }
        var body = create.trim()
        if (keyword >= 0) {
            val nameToken = tokens.getOrNull(keyword + 1)
            if (nameToken != null && tokens.getOrNull(keyword + 2)?.text != ".")
                body = (create.substring(0, nameToken.start) + qualified + create.substring(nameToken.end)).trim()
        }
        val script = if (mariaDb) {
            "DELIMITER $$\n" + body.replaceFirst(Regex("^CREATE\\s+", RegexOption.IGNORE_CASE), "CREATE OR REPLACE ") + "$$\nDELIMITER ;\n"
        } else {
            "DROP $kind IF EXISTS $qualified;\n\nDELIMITER $$\n$body$$\nDELIMITER ;\n"
        }
        return Ddl.Result(schema, name, kind, script)
    }
}
