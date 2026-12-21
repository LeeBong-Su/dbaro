package dbaro.engine.exec

import dbaro.engine.Log
import dbaro.engine.daemonThreads
import java.sql.CallableStatement
import java.sql.Connection
import java.sql.PreparedStatement
import java.sql.ResultSet
import java.sql.Statement
import java.sql.Types
import java.util.concurrent.Callable
import java.util.concurrent.Executors
import java.util.concurrent.Future

/**
 * 연결 하나. 앱의 쿼리 탭 하나와 짝을 이룬다.
 * 모든 작업은 세션 전용 스레드에서 순서대로 실행되고, cancel만 다른 스레드에서 바로 불린다.
 * 결과는 페이지 단위로 보낸다. 남은 행이 있으면 커서를 열어 두고 fetch로 이어서 가져온다.
 */
class Session(val id: String, private val type: String, private val connection: Connection) : AutoCloseable {
    companion object {
        private const val MAX_OBJECTS = 20_000
        private val DML_KEYWORDS = setOf("INSERT", "UPDATE", "DELETE", "MERGE")
    }

    private class Cursor(val statement: Statement, val resultSet: ResultSet, val types: IntArray) {
        fun close() {
            runCatching { resultSet.close() }
            runCatching { statement.close() }
        }
    }

    private class Page(val rows: List<List<Any?>>, val hasMore: Boolean)

    private val executor = Executors.newSingleThreadExecutor(daemonThreads("session-$id"))
    private val cursors = HashMap<String, Cursor>()
    private var cursorSeq = 0

    @Volatile
    private var running: Statement? = null

    @Volatile
    private var cancelRequested = false

    // Oracle 계열은 DBMS_OUTPUT을 켜 두고, 실행이 끝날 때마다 쌓인 줄을 가져온다.
    private val readsServerOutput = (type == "oracle" || type == "tibero") && enableServerOutput()

    fun submit(task: () -> Unit) {
        executor.execute { task() }
    }

    // 마지막으로 DB와 주고받은 때. 오래 쉰 연결은 방화벽·DB의 유휴 시간 제한으로 끊겼을 수 있다
    @Volatile
    private var lastUsedNanos = System.nanoTime()

    fun idleMillis(): Long = (System.nanoTime() - lastUsedNanos) / 1_000_000

    fun touch() {
        lastUsedNanos = System.nanoTime()
    }

    /** 연결이 살아 있는지 DB에 한 번 묻는다 (최대 5초). 세션 스레드에서 부른다 */
    fun isAlive(): Boolean = runCatching { !connection.isClosed && connection.isValid(5) }.getOrDefault(false)

    /** 열린 커서가 있는지: MariaDB는 남은 행을 다 읽어야 다른 명령(ping)을 보낼 수 있다 */
    val hasOpenCursors: Boolean get() = cursors.isNotEmpty()

    // 스키마 비교 ([SchemaCompare]): 두 세션 스레드에서 함께 읽는다
    internal val dbType: String get() = type
    internal val cancelled: Boolean get() = cancelRequested
    internal fun resetCancel() {
        cancelRequested = false
    }
    internal fun track(statement: Statement?) {
        running = statement
    }
    internal fun <T> call(work: (Connection) -> T): Future<T> = executor.submit(Callable { work(connection) })

    fun info(): Map<String, Any?> {
        val meta = connection.metaData
        return mapOf(
            "sessionId" to id,
            "product" to meta.databaseProductName,
            "productVersion" to meta.databaseProductVersion,
            "driverName" to meta.driverName,
            "driverVersion" to meta.driverVersion,
            "autoCommit" to connection.autoCommit,
        )
    }

    /**
     * 위치 바인드 (?) 하나. [out]이면 CallableStatement의 OUT 파라미터로 등록하고 실행한 뒤 값을 돌려준다.
     * [type]: VARCHAR, NUMERIC, CLOB (CLI의 VARIABLE)
     */
    class Bind(val value: Any?, val type: String, val out: Boolean)

    fun execute(sql: String, pageSize: Int, queryTimeoutSec: Int, binds: List<Bind> = emptyList()): Map<String, Any?> {
        // DESC는 SQL*Plus·psql의 명령이라 Oracle·Tibero·PostgreSQL 서버가 모르므로 딕셔너리로 직접 답한다.
        if (binds.isEmpty() && Describe.supports(type)) Describe.parse(sql)?.let { return describe(it) }

        val callable = binds.any { it.out }
        val statement: Statement = when {
            binds.isEmpty() -> connection.createStatement()
            callable -> connection.prepareCall(sql)
            else -> connection.prepareStatement(sql)
        }
        var keepOpen = false
        val start = System.nanoTime()
        try {
            if (queryTimeoutSec > 0) statement.queryTimeout = queryTimeoutSec
            statement.fetchSize = pageSize
            if (statement is PreparedStatement) bindAll(statement, binds)

            running = statement
            val hasResultSet = try {
                if (statement is PreparedStatement) statement.execute() else statement.execute(sql)
            } finally {
                running = null
            }
            val executedAt = System.nanoTime()

            val result = linkedMapOf<String, Any?>()
            // OUT 파라미터가 있는 호출(PL/SQL 블록)은 결과 표 없이 OUT 값만 돌려준다.
            // 드라이버에 따라(H2) OUT 값이 결과 집합의 첫 행에 묶여 있으면 그 행으로 옮겨 읽는다.
            if (statement is CallableStatement) {
                val outs = runCatching { readOuts(statement, binds) }.getOrElse { error ->
                    if (!hasResultSet || statement.resultSet?.next() != true) throw error
                    readOuts(statement, binds)
                }
                result["kind"] = "update"
                result["updateCount"] = -1L
                result["outBinds"] = outs
            } else if (hasResultSet) {
                val resultSet = statement.resultSet
                val meta = resultSet.metaData
                val types = IntArray(meta.columnCount) { meta.getColumnType(it + 1) }
                result["kind"] = "resultSet"
                result["columns"] = (1..meta.columnCount).map { column ->
                    mapOf(
                        "name" to meta.getColumnLabel(column),
                        "typeName" to meta.getColumnTypeName(column),
                        "numeric" to Values.isNumeric(types[column - 1]),
                    )
                }
                val page = readPage(resultSet, types, pageSize)
                result["rows"] = page.rows
                result["hasMore"] = page.hasMore
                if (page.hasMore) {
                    val cursorId = "c${++cursorSeq}"
                    cursors[cursorId] = Cursor(statement, resultSet, types)
                    result["cursorId"] = cursorId
                    keepOpen = true
                }
            } else {
                result["kind"] = "update"
                result["updateCount"] = statement.updateCount.toLong()
            }
            val finishedAt = System.nanoTime()
            result["elapsedMs"] = (finishedAt - start) / 1_000_000
            result["executeMs"] = (executedAt - start) / 1_000_000 // 나머지는 첫 페이지를 읽은 시간
            result["warnings"] = warnings(statement)
            // PL/SQL 객체를 만들었거나 컴파일했으면 상태와 컴파일 오류 (Oracle·Tibero)
            // (그때 오는 경고 "ORA-17110: 경고와 함께 실행이 완료되었습니다"는 컴파일 결과가 대신한다)
            if (oracleFamily && result["kind"] == "update" && binds.isEmpty()) {
                PlSql.compiled(connection, sql) { currentSchema() }?.let { compiled ->
                    result["compiled"] = compiled
                    result["warnings"] = (result["warnings"] as List<*>).filterNot { it.toString().contains("ORA-17110") }
                }
            }
            result["output"] = readServerOutput()
            if (result["kind"] == "update" || (result["kind"] == "resultSet" && locksRows(sql)))
                openTransaction(sql)?.let { result["inTransaction"] = it }
            return result
        } finally {
            if (!keepOpen) runCatching { statement.close() }
        }
    }

    /**
     * 수동 커밋에서 이 문장 뒤에 트랜잭션이 열려 있는지 DB에 묻는다 (Oracle). 묻지 않았으면 null.
     * 앱(쿼리 탭·CLI)은 이 값이 있으면 문장 글로 짐작하지 않고 이 값으로 "커밋 안 된 변경"을 표시한다.
     * - PL/SQL 블록(EXEC 포함)은 바인드 변수에 값만 넣었을 수도, 데이터를 바꿨을 수도 있다
     * - DDL은 Oracle이 앞뒤로 커밋하므로 그 전의 변경까지 커밋된다
     * - SELECT ... FOR UPDATE는 행을 잠가 트랜잭션을 연다 (Oracle은 잠긴 행이 없어도 연다)
     * INSERT·UPDATE·DELETE·MERGE는 묻지 않는다: 바꾼 행이 있으면 열려 있고,
     * 스크립트의 DML마다 한 번 더 주고받지 않게 한다. 그냥 SELECT도 묻지 않는다.
     */
    private fun openTransaction(sql: String): Boolean? {
        if (type != "oracle" || connection.autoCommit) return null
        val keyword = SqlText.tokens(sql, SqlText.Family.ORACLE)
            .firstOrNull { it.kind == SqlText.Kind.WORD }?.text?.uppercase()
        if (keyword in DML_KEYWORDS) return null
        return runCatching {
            connection.createStatement().use { st ->
                st.executeQuery("SELECT DBMS_TRANSACTION.LOCAL_TRANSACTION_ID FROM DUAL").use { rs ->
                    rs.next() && rs.getString(1) != null
                }
            }
        }.onFailure { Log.error("Could not check the open transaction", it) }.getOrNull()
    }

    /** Oracle 수동 커밋의 SELECT ... FOR UPDATE (주석·문자열 밖의 FOR UPDATE). 열린 트랜잭션을 물을 문장 */
    private fun locksRows(sql: String): Boolean {
        if (type != "oracle" || connection.autoCommit) return false
        val words = SqlText.tokens(sql, SqlText.Family.ORACLE)
            .filter { it.kind == SqlText.Kind.WORD }
            .map { it.text.uppercase() }
        return words.zipWithNext().any { (a, b) -> a == "FOR" && b == "UPDATE" }
    }

    private fun jdbcType(type: String): Int = when (type.uppercase()) {
        "NUMERIC", "NUMBER" -> Types.NUMERIC
        "CLOB" -> Types.CLOB
        else -> Types.VARCHAR
    }

    private fun bindAll(statement: PreparedStatement, binds: List<Bind>) {
        binds.forEachIndexed { i, bind ->
            val index = i + 1
            val jdbc = jdbcType(bind.type)
            when {
                bind.out -> (statement as CallableStatement).registerOutParameter(index, jdbc)
                bind.value == null -> statement.setNull(index, jdbc)
                jdbc == Types.NUMERIC -> {
                    val number = bind.value.toString().trim().toBigDecimalOrNull()
                    if (number != null) statement.setBigDecimal(index, number) else statement.setString(index, bind.value.toString())
                }
                else -> statement.setString(index, bind.value.toString())
            }
        }
    }

    private fun readOuts(statement: CallableStatement, binds: List<Bind>): List<Any?> =
        binds.mapIndexed { index, bind -> if (bind.out) outValue(statement.getObject(index + 1)) else null }

    /** OUT 파라미터 값 (결과 표와 같은 규칙: 큰 숫자는 문자열, CLOB은 64K 글자까지) */
    private fun outValue(value: Any?): Any? = when (value) {
        null -> null
        is java.sql.Clob -> value.getSubString(1, minOf(value.length(), 65_536L).toInt())
        is java.math.BigDecimal -> value.toPlainString()
        is Int, is Long, is Short, is Byte -> (value as Number).toLong()
        is Double, is Float -> (value as Number).toDouble()
        is Boolean -> value
        else -> value.toString()
    }

    /** DESC 결과. 행이 적으므로 한 번에 모두 보낸다. */
    private fun describe(target: Describe.Target): Map<String, Any?> {
        val start = System.nanoTime()
        // PostgreSQL은 트랜잭션 안에서 문장이 하나라도 실패하면 트랜잭션 전체가 막힌다.
        // 사용자의 열린 트랜잭션을 지키려고 세이브포인트 안에서 조회한다.
        val savepoint = if (type == "postgres" && !connection.autoCommit) connection.setSavepoint() else null
        val table = try {
            Describe.describe(type, connection, target)
        } catch (e: Exception) {
            savepoint?.let { runCatching { connection.rollback(it) } }
            throw e
        }
        savepoint?.let { runCatching { connection.releaseSavepoint(it) } }
        val elapsedMs = (System.nanoTime() - start) / 1_000_000
        return linkedMapOf(
            "kind" to "resultSet",
            "columns" to table.columns.map { mapOf("name" to it, "typeName" to "VARCHAR2", "numeric" to false) },
            "rows" to table.rows,
            "hasMore" to false,
            "elapsedMs" to elapsedMs,
            "executeMs" to elapsedMs,
            "warnings" to emptyList<String>(),
            "output" to emptyList<String>(),
        )
    }

    fun fetch(cursorId: String, count: Int): Map<String, Any?> {
        val cursor = cursors[cursorId] ?: throw IllegalStateException("The result is no longer available.")
        val start = System.nanoTime()
        val page = try {
            readPage(cursor.resultSet, cursor.types, count)
        } catch (e: Exception) {
            cursors.remove(cursorId)?.close()
            throw e
        }
        if (!page.hasMore) cursors.remove(cursorId)?.close()
        return mapOf("rows" to page.rows, "hasMore" to page.hasMore, "elapsedMs" to (System.nanoTime() - start) / 1_000_000)
    }

    /**
     * 실행 계획. 보통은 예상 계획이라 문장을 실행하지 않는다.
     * [actual]이면 문장을 실행해서 얻은 실제 계획이고, 바꾼 데이터는 되돌린다 ([ActualPlan]). 실행 중에는 cancel로 멈출 수 있다.
     */
    fun explain(sql: String, actual: Boolean = false, queryTimeoutSec: Int = 0): Map<String, Any?> {
        val start = System.nanoTime()
        val plan = if (!actual) {
            Explain.explain(type, connection, sql)
        } else {
            cancelRequested = false
            ActualPlan.explain(type, connection, sql, queryTimeoutSec) { running = it }
        }
        return plan + ("elapsedMs" to (System.nanoTime() - start) / 1_000_000)
    }

    /** 객체 하나의 DDL 스크립트 (코멘트, 인덱스, 트리거, 시노님, 권한 포함) */
    fun ddl(request: Ddl.Request): Map<String, Any?> = Ddl.script(type, connection, request).toMap()

    /** 테이블 구조 (컬럼, 기본 키, 인덱스, 외래 키) */
    fun tableInfo(request: Ddl.Request): Map<String, Any?> = TableInfo.describe(type, connection, request)

    fun planObject(request: PlanObject.Request): Map<String, Any?> = PlanObject.describe(type, connection, request)

    /** 이름 바꾸기 리팩토링 ([Refactor]): 테이블·컬럼 이름을 쓰는 DB 객체와 그 소스 */
    fun renameImpact(schema: String, table: String, column: String?): Map<String, Any?> =
        timed { Refactor.renameImpact(type, connection, schema, table, column) }

    /** 리버스 엔지니어링 ([Reverse]): 스키마 모델(테이블·컬럼·키·인덱스) */
    fun reverseModel(schema: String, only: Set<String>?, includeViews: Boolean): Map<String, Any?> =
        timed { Reverse.model(type, connection, schema, only, includeViews) }

    /** 스키마 전체 DDL. 객체 사이에서 cancel로 멈춘다. */
    fun schemaDdl(schema: String, only: Set<String>?, includeViews: Boolean, includeRoutines: Boolean): Map<String, Any?> {
        cancelRequested = false
        return timed {
            Reverse.schemaDdl(type, connection, schema, only, includeViews, includeRoutines, { cancelRequested }, { running = it })
        }
    }

    /** 모니터링 ([Monitor]): 세션 목록, 락 대기, 용량, 세션 종료 */
    fun monitorSessions(): Map<String, Any?> = timed { Monitor.sessions(type, connection) }
    fun monitorLocks(): Map<String, Any?> = timed { Monitor.locks(type, connection) }
    fun monitorSpace(): Map<String, Any?> = timed { Monitor.space(type, connection) }
    fun killSession(sessionId: String, cancelQuery: Boolean): Map<String, Any?> = Monitor.kill(type, connection, sessionId, cancelQuery)

    /** Top SQL ([TopSql]): 많이 쓴 SQL, SQL_ID로 찾기, 그 SQL의 계획과 바인드 값 */
    fun monitorTopSql(request: TopSql.Request): Map<String, Any?> = timed { TopSql.list(type, connection, request) }
    fun monitorSqlPlan(sqlId: String?, child: Long?, sql: String?, schema: String?, database: String?): Map<String, Any?> =
        timed { TopSql.plan(type, connection, sqlId, child, sql, schema, database) }
    fun monitorSqlBinds(sqlId: String, child: Long?): Map<String, Any?> = timed { TopSql.binds(type, connection, sqlId, child) }

    /** 사용자·권한 ([Users]): 사용자·롤 목록, 한 사용자의 권한과 다시 만드는 스크립트, 한 객체에 준 권한 */
    fun users(): Map<String, Any?> = timed { Users.list(type, connection) }
    fun userDetails(name: String, host: String?, kind: String?): Map<String, Any?> = timed { Users.details(type, connection, name, host, kind) }
    fun objectGrants(schema: String, name: String): Map<String, Any?> = timed { Users.objectGrants(type, connection, schema, name) }

    /** 파라미터 ([Parameters]): 서버 설정값과 기본값, 바꾸면 언제 적용되나 */
    fun parameters(): Map<String, Any?> = timed { Parameters.list(type, connection) }

    /** 통계 정보 ([Statistics]): 스키마의 테이블 통계와 오래된 통계, 한 테이블의 인덱스·컬럼·파티션 통계 */
    fun statsTables(schema: String): Map<String, Any?> = timed { Statistics.tables(type, connection, schema) }
    fun statsDetails(schema: String, table: String): Map<String, Any?> = timed { Statistics.details(type, connection, schema, table) }

    /** 작업 ([Jobs]): 스케줄러 작업·DBMS_JOB·pg_cron·pgAgent·이벤트 목록과 실행 기록 */
    fun jobs(includeSystem: Boolean): Map<String, Any?> = timed { Jobs.list(type, connection, includeSystem) }
    fun jobRuns(kind: String, jobId: String, limit: Int): Map<String, Any?> = timed { Jobs.runs(type, connection, kind, jobId, limit) }

    /** DB 점검 ([HealthCheck]): 손봐야 할 것과 고치는 문장. checks가 비면 모든 점검 */
    fun healthCheck(schema: String, checks: List<String>?): Map<String, Any?> = timed { HealthCheck.run(type, connection, schema, checks) }

    // PL/SQL 객체 (컴파일 오류·INVALID 객체·다시 컴파일은 Oracle·Tibero, 고칠 소스는 모든 DB의 루틴)
    private fun requireOracle() {
        if (!oracleFamily) throw java.sql.SQLException("Only Oracle and Tibero keep compile errors and invalid objects.")
    }

    fun compileErrors(schema: String, name: String, types: List<String>): Map<String, Any?> {
        requireOracle()
        return mapOf("errors" to PlSql.errors(connection, schema, name, types))
    }

    fun invalidObjects(schema: String?): Map<String, Any?> {
        requireOracle()
        return timed { PlSql.invalidObjects(type, connection, schema) }
    }

    fun compileObject(schema: String, name: String, objectType: String): Map<String, Any?> {
        requireOracle()
        return PlSql.compile(connection, schema, name, objectType)
    }

    fun objectSource(schema: String, name: String, objectType: String?): Map<String, Any?> =
        PlSql.source(type, connection, schema, name, objectType).toMap()

    /** DB 안 소스 검색 ([SourceSearch]): 루틴·패키지·트리거·타입·뷰의 소스에서 글을 찾는다 (Cancel로 멈춘다) */
    fun searchSource(request: SourceSearch.Request): Map<String, Any?> {
        cancelRequested = false
        return timed { SourceSearch.run(type, connection, request, { cancelRequested }) { running = it } }
    }

    /** 테스트 데이터 ([TestData]): 컬럼마다 만드는 방법 고르기, 미리보기·스크립트·넣기 (같은 설정이면 읽어 둔 부모 키를 다시 쓴다) */
    private var testDataPrepared: TestData.Prepared? = null

    fun testDataPlan(schema: String, table: String, locale: String): Map<String, Any?> {
        cancelRequested = false
        return timed { TestData.plan(type, connection, schema, table, locale, { cancelRequested }) { running = it } }
    }

    fun testData(params: Map<String, Any?>): Map<String, Any?> {
        cancelRequested = false
        return timed {
            val prepared = TestData.prepare(type, connection, params, testDataPrepared, { cancelRequested }) { running = it }
            testDataPrepared = prepared
            TestData.run(connection, prepared, params, { cancelRequested }) { running = it }
        }
    }

    private fun timed(work: () -> Map<String, Any?>): Map<String, Any?> {
        val start = System.nanoTime()
        return work() + ("elapsedMs" to (System.nanoTime() - start) / 1_000_000)
    }

    /**
     * 문장 여러 개를 차례로 실행한다 (데이터 불러오기, 결과 편집 적용). 앱과 한 번만 주고받는다.
     * JDBC 배치는 실패한 지점을 드라이버마다 다르게 알려 줘서 쓰지 않고, 하나씩 실행해 정확히 남긴다.
     * stopOnError가 아니면 실패한 문장을 건너뛰고 계속한다 (PostgreSQL 트랜잭션은 문장마다 세이브포인트로 지킨다).
     * 문장 사이에서 cancel을 받으면 거기서 멈춘다.
     */
    fun executeBatch(statements: List<String>, stopOnError: Boolean): Map<String, Any?> {
        val start = System.nanoTime()
        cancelRequested = false
        var executed = 0
        var failed = 0
        var affected = 0L
        var stoppedAt = -1
        val errors = ArrayList<Map<String, Any?>>()
        val guard = type == "postgres" && !stopOnError && !connection.autoCommit
        connection.createStatement().use { statement ->
            for ((index, sql) in statements.withIndex()) {
                if (cancelRequested) {
                    stoppedAt = index
                    break
                }
                val savepoint = if (guard) connection.setSavepoint() else null
                try {
                    running = statement
                    statement.execute(sql)
                    affected += statement.updateCount.coerceAtLeast(0)
                    executed++
                    savepoint?.let { runCatching { connection.releaseSavepoint(it) } }
                } catch (e: Exception) {
                    savepoint?.let { runCatching { connection.rollback(it) } }
                    failed++
                    if (errors.size < 100) errors.add(mapOf("index" to index, "message" to (e.message ?: e.toString())))
                    if (stopOnError) {
                        stoppedAt = index
                        break
                    }
                } finally {
                    running = null
                }
            }
        }
        return mapOf(
            "executed" to executed,
            "failed" to failed,
            "skipped" to statements.size - executed - failed, // 멈춘 뒤 실행하지 않은 문장
            "affected" to affected,
            "stoppedAt" to stoppedAt,
            "cancelled" to cancelRequested,
            "errors" to errors,
            "elapsedMs" to (System.nanoTime() - start) / 1_000_000,
        )
    }

    fun closeCursor(cursorId: String) {
        cursors.remove(cursorId)?.close()
    }

    fun cancel() {
        cancelRequested = true
        val statement = running ?: return
        runCatching { statement.cancel() }.onFailure { Log.error("Cancel failed", it) }
    }

    // ---------------------------------------------------------------------
    // 메타데이터 (Database Explorer). JDBC DatabaseMetaData를 쓴다.
    // MySQL·MariaDB는 데이터베이스(catalog)가 스키마 역할을 하므로 catalog로 조회한다.

    private val usesCatalogs = type == "mysql" || type == "mariadb"
    private val oracleFamily = type == "oracle" || type == "tibero"

    /** 이 세션의 지금 스키마 (MySQL·MariaDB는 데이터베이스). 모르면 null */
    fun currentSchema(): String? = runCatching {
        when {
            oracleFamily -> queryString("SELECT SYS_CONTEXT('USERENV', 'CURRENT_SCHEMA') FROM DUAL")
            type == "postgres" -> queryString("SELECT current_schema()")
            usesCatalogs -> queryString("SELECT DATABASE()")
            else -> connection.schema
        }
    }.getOrNull()

    /**
     * 이 세션의 기본 스키마를 바꾼다 (이름은 정확한 이름, 따옴표 없이).
     * Oracle·Tibero `ALTER SESSION SET CURRENT_SCHEMA`, PostgreSQL `SET search_path`(public은 뒤에 남긴다),
     * MySQL·MariaDB `USE`, 그 밖은 JDBC setSchema. 실행한 문장(`sql`)과 바꾼 뒤의 스키마(`schema`)를 돌려준다.
     */
    fun setSchema(name: String): Map<String, Any?> {
        require(name.isNotEmpty()) { "Schema name is empty" }
        val sql = when {
            oracleFamily -> "ALTER SESSION SET CURRENT_SCHEMA = ${doubleQuoted(name)}"
            type == "postgres" ->
                if (name == "public") "SET search_path TO public" else "SET search_path TO ${doubleQuoted(name)}, public"
            usesCatalogs -> "USE `" + name.replace("`", "``") + "`"
            else -> null
        }
        if (sql != null) connection.createStatement().use { it.execute(sql) } else connection.schema = name
        return mapOf("schema" to currentSchema(), "sql" to sql)
    }

    private fun doubleQuoted(name: String) = "\"" + name.replace("\"", "\"\"") + "\""

    private fun queryString(sql: String): String? =
        connection.createStatement().use { st -> st.executeQuery(sql).use { rs -> if (rs.next()) rs.getString(1) else null } }

    /**
     * 접속하자마자 탭이 고른 스키마로 바꾼다. 실패해도(스키마가 사라짐, 권한 없음) 접속은 그대로 두고 오류 글을 돌려준다.
     * PostgreSQL 수동 커밋은 SET이 트랜잭션 안에서 실행되므로 바로 커밋해서 나중에 롤백해도 돌아가지 않게 한다.
     */
    fun applyInitialSchema(name: String): String? {
        val error = runCatching { setSchema(name) }.exceptionOrNull()
        if (type == "postgres" && !connection.autoCommit) {
            runCatching { if (error == null) connection.commit() else connection.rollback() }
        }
        return error?.let { it.message ?: it.toString() }
    }

    fun schemas(): Map<String, Any?> {
        val meta = connection.metaData
        val names = ArrayList<String>()
        (if (usesCatalogs) meta.catalogs else meta.schemas).use { rs ->
            while (rs.next()) rs.getString(1)?.let { names.add(it) }
        }
        val current = runCatching { if (usesCatalogs) connection.catalog else connection.schema }.getOrNull()
        return mapOf("names" to names.sorted(), "current" to current)
    }

    /**
     * 같은 서버의 데이터베이스 목록 (PostgreSQL). 접속할 수 있는 것만, 템플릿은 뺀다.
     * PostgreSQL은 세션 안에서 데이터베이스를 바꿀 수 없어서 앱이 고른 데이터베이스로 다시 접속한다.
     * 다른 DB는 빈 목록 (MySQL·MariaDB의 데이터베이스는 스키마 목록에 나온다).
     */
    fun databases(): Map<String, Any?> {
        if (type != "postgres") return mapOf("names" to emptyList<String>(), "current" to null)
        val names = ArrayList<String>()
        connection.createStatement().use { st ->
            st.executeQuery("SELECT datname FROM pg_database WHERE datallowconn AND NOT datistemplate ORDER BY datname")
                .use { rs -> while (rs.next()) rs.getString(1)?.let { names.add(it) } }
        }
        return mapOf("names" to names, "current" to queryString("SELECT current_database()"))
    }

    fun objects(schema: String): Map<String, Any?> {
        val meta = connection.metaData
        val catalog = if (usesCatalogs) schema else null
        val schemaPattern = if (usesCatalogs) null else pattern(schema)
        val objects = ArrayList<Map<String, Any?>>()

        val untyped = ArrayList<String>() // 드라이버가 종류를 주지 않은 객체
        meta.getTables(catalog, schemaPattern, "%", null).use { rs ->
            while (rs.next() && objects.size < MAX_OBJECTS) {
                val name = rs.getString("TABLE_NAME")
                val tableType = rs.getString("TABLE_TYPE")
                if (tableType == null) untyped.add(name)
                objects.add(
                    mapOf(
                        "name" to name,
                        "type" to (tableType ?: "TABLE"),
                        "remarks" to rs.getString("REMARKS"),
                    ),
                )
            }
        }
        // PostgreSQL JDBC는 분할 테이블의 인덱스(relkind 'I')에 종류를 주지 않는다. 테이블로 보이지 않게 pg_class에서 찾는다
        if (type == "postgres" && untyped.isNotEmpty()) {
            val kinds = runCatching { postgresRelkinds(schema, untyped) }.getOrDefault(emptyMap())
            for (i in objects.indices) {
                val kind = kinds[objects[i]["name"]] ?: continue
                objects[i] = objects[i] + ("type" to relkindType(kind))
            }
        }

        // 함수와 프로시저. Oracle의 패키지 안 루틴(카탈로그 = 패키지 이름)은 제외한다.
        val functions = HashSet<String>()
        runCatching {
            meta.getFunctions(catalog, schemaPattern, "%").use { rs ->
                while (rs.next() && objects.size < MAX_OBJECTS) {
                    if (oracleFamily && rs.getString("FUNCTION_CAT") != null) continue
                    val name = rs.getString("FUNCTION_NAME") ?: continue
                    if (functions.add(name)) objects.add(mapOf("name" to name, "type" to "FUNCTION", "remarks" to rs.getString("REMARKS")))
                }
            }
        }
        runCatching {
            val procedures = HashSet<String>()
            meta.getProcedures(catalog, schemaPattern, "%").use { rs ->
                while (rs.next() && objects.size < MAX_OBJECTS) {
                    if (oracleFamily && rs.getString("PROCEDURE_CAT") != null) continue
                    val name = rs.getString("PROCEDURE_NAME") ?: continue
                    if (name !in functions && procedures.add(name)) {
                        objects.add(mapOf("name" to name, "type" to "PROCEDURE", "remarks" to rs.getString("REMARKS")))
                    }
                }
            }
        }
        if (oracleFamily) runCatching { addOraclePlSql(schema, objects) }
        return mapOf("objects" to objects, "truncated" to (objects.size >= MAX_OBJECTS))
    }

    /**
     * Oracle·Tibero: JDBC 메타데이터에 없는 패키지·트리거·타입을 더하고, INVALID 객체에 표시(invalid)를 붙인다
     * (패키지 본문·타입 본문이 INVALID면 그 패키지·타입).
     */
    private fun addOraclePlSql(schema: String, objects: ArrayList<Map<String, Any?>>) {
        fun read(generatedFilter: Boolean): List<Triple<String, String, String>> = connection.prepareStatement(
            "SELECT OBJECT_NAME, OBJECT_TYPE, STATUS FROM ALL_OBJECTS WHERE OWNER = ? " +
                "AND (OBJECT_TYPE IN ('PACKAGE', 'TRIGGER', 'TYPE') OR STATUS = 'INVALID')" +
                (if (generatedFilter) " AND GENERATED = 'N'" else ""),
        ).use { st ->
            st.setString(1, schema)
            st.executeQuery().use { rs -> buildList { while (rs.next()) add(Triple(rs.getString(1), rs.getString(2), rs.getString(3))) } }
        }
        val rows = runCatching { read(true) }.getOrElse { read(false) }
        val invalid = rows.filter { it.third == "INVALID" }
            .map { it.first to it.second.removeSuffix(" BODY") }.toSet()
        for (i in objects.indices) {
            val entry = objects[i]
            if ((entry["name"] to entry["type"]) in invalid) objects[i] = entry + ("invalid" to true)
        }
        val known = objects.map { it["name"] to it["type"] }.toHashSet()
        for ((name, objectType, _) in rows) {
            if (objectType != "PACKAGE" && objectType != "TRIGGER" && objectType != "TYPE") continue
            if (objectType == "TYPE" && name.startsWith("SYS_PLSQL_")) continue
            if (!known.add(name to objectType) || objects.size >= MAX_OBJECTS) continue
            val entry = mapOf<String, Any?>("name" to name, "type" to objectType, "remarks" to null)
            objects.add(if ((name to objectType) in invalid) entry + ("invalid" to true) else entry)
        }
    }

    private fun postgresRelkinds(schema: String, names: List<String>): Map<String, String> {
        val kinds = HashMap<String, String>()
        connection.prepareStatement(
            "SELECT c.relname, c.relkind::text FROM pg_catalog.pg_class c " +
                "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace WHERE n.nspname = ? AND c.relname = ANY(?)",
        ).use { st ->
            st.setString(1, schema)
            st.setArray(2, connection.createArrayOf("text", names.toTypedArray()))
            st.executeQuery().use { rs -> while (rs.next()) kinds[rs.getString(1)] = rs.getString(2) }
        }
        return kinds
    }

    private fun relkindType(kind: String) = when (kind) {
        "i", "I" -> "INDEX"
        "S" -> "SEQUENCE"
        "v" -> "VIEW"
        "m" -> "MATERIALIZED VIEW"
        "p" -> "PARTITIONED TABLE"
        "f" -> "FOREIGN TABLE"
        "c" -> "TYPE"
        else -> "TABLE"
    }

    fun columns(schema: String, table: String): Map<String, Any?> {
        val meta = connection.metaData
        val catalog = if (usesCatalogs) schema else null
        val exactSchema = if (usesCatalogs) null else schema

        val primaryKey = HashSet<String>()
        runCatching {
            meta.getPrimaryKeys(catalog, exactSchema, table).use { rs ->
                while (rs.next()) rs.getString("COLUMN_NAME")?.let { primaryKey.add(it) }
            }
        }

        val columns = ArrayList<Map<String, Any?>>()
        meta.getColumns(catalog, if (usesCatalogs) null else pattern(schema), pattern(table), "%").use { rs ->
            while (rs.next()) {
                val name = rs.getString("COLUMN_NAME")
                columns.add(
                    mapOf(
                        "name" to name,
                        "type" to columnType(rs),
                        "nullable" to (rs.getInt("NULLABLE") != java.sql.DatabaseMetaData.columnNoNulls),
                        "primaryKey" to (name in primaryKey),
                        "default" to rs.getString("COLUMN_DEF")?.trim(),
                        "remarks" to rs.getString("REMARKS"),
                    ),
                )
            }
        }
        return mapOf("columns" to columns)
    }

    /**
     * SQL 검사(앱의 SqlInspect)용: 문장에 쓴 테이블 이름 하나가 이 세션에서 무엇을 가리키는지 DB에 직접 묻는다.
     * `SELECT * FROM 이름 WHERE 1=0`(Oracle·Tibero) / `LIMIT 0`(그 밖)을 실행해 보므로 시노님(PUBLIC 포함)·
     * search_path·임시 테이블·권한까지 그 문장을 실행할 때와 똑같이 풀린다. 행은 읽지 않는다.
     * [parts]는 문장에 쓴 이름 조각(스키마, 이름), [quoted]는 조각마다 따옴표로 감쌌는지.
     * [schema]를 주면 그 스키마를 현재 스키마로 두고 묻는다(쿼리 탭이 고른 스키마). 물은 뒤에는 원래대로 돌린다.
     * 결과 `status`: found(`columns`: 컬럼 이름들), missing(DB가 없다고 답함), unknown(다른 오류: 권한, 깨진 뷰, 시간 초과 등).
     */
    fun resolveTable(parts: List<String>, quoted: List<Boolean>, schema: String?): Map<String, Any?> {
        require(parts.size in 1..3 && quoted.size == parts.size) { "A table name has one to three parts." }
        val quote = if (usesCatalogs) '`' else '"'
        val name = parts.indices.joinToString(".") { i ->
            val part = parts[i]
            require(part.isNotEmpty()) { "Empty name part" }
            if (quoted[i]) {
                quote + part.replace(quote.toString(), "$quote$quote") + quote
            } else {
                require(!part[0].isDigit() && part.all { it.isLetterOrDigit() || it == '_' || it == '$' || it == '#' }) {
                    "Not a plain name: $part"
                }
                part
            }
        }
        val probe = if (oracleFamily) "SELECT * FROM $name WHERE 1=0" else "SELECT * FROM $name LIMIT 0"
        return withCurrentSchema(schema) {
            try {
                connection.createStatement().use { st ->
                    runCatching { st.queryTimeout = 10 }
                    st.executeQuery(probe).use { rs ->
                        val meta = rs.metaData
                        mapOf("status" to "found", "columns" to (1..meta.columnCount).map { meta.getColumnName(it) })
                    }
                }
            } catch (e: java.sql.SQLException) {
                mapOf("status" to (if (isMissingTable(e)) "missing" else "unknown"), "message" to (e.message ?: e.toString()))
            }
        }
    }

    private fun isMissingTable(e: java.sql.SQLException): Boolean = when {
        // ORA-00942 table or view does not exist (볼 권한이 없을 때도 같은 오류), ORA-00980 synonym translation is no longer valid
        type == "oracle" -> e.errorCode == 942 || e.errorCode == 980
        // TBR-8033 Specified schema object was not found
        type == "tibero" -> e.errorCode == 8033 || e.errorCode == -8033
        // 42P01 undefined_table, 3F000 invalid_schema_name
        type == "postgres" -> e.sqlState == "42P01" || e.sqlState == "3F000"
        // 1146 Table doesn't exist, 1049 Unknown database
        usesCatalogs -> e.errorCode == 1146 || e.errorCode == 1049
        else -> false
    }

    /** [schema]를 잠시 현재 스키마로 두고 [work]를 실행한 뒤 원래대로 돌린다. 이미 그 스키마거나 비었으면 그대로 실행한다. */
    private fun <T> withCurrentSchema(schema: String?, work: () -> T): T {
        if (schema.isNullOrEmpty()) return work()
        val current = currentSchema()
        if (schema == current) return work()
        // PostgreSQL은 search_path 전체를 되돌린다 (setSchema는 "스키마, public"으로 바꾼다)
        val saved = if (type == "postgres") runCatching { queryString("SHOW search_path") }.getOrNull() else current
        if (saved == null) return work() // 되돌릴 수 없으면(MySQL에서 고른 DB가 없음) 바꾸지 않는다
        setSchema(schema)
        try {
            return work()
        } finally {
            runCatching {
                if (type == "postgres") {
                    connection.prepareStatement("SELECT set_config('search_path', ?, false)").use { st ->
                        st.setString(1, saved)
                        st.executeQuery().close()
                    }
                } else {
                    setSchema(saved)
                }
            }
        }
    }

    /** 메타데이터 조회는 LIKE 패턴이므로 이름의 _ 와 % 를 이스케이프한다. */
    private fun pattern(name: String): String {
        val escape = runCatching { connection.metaData.searchStringEscape }.getOrNull()
        if (escape.isNullOrEmpty()) return name
        return name.replace(escape, escape + escape).replace("_", escape + "_").replace("%", escape + "%")
    }

    /** 탐색기·자동완성의 컬럼 타입 글 (테이블 상세·리버스 엔지니어링과 같은 규칙) */
    private fun columnType(rs: ResultSet): String = TableInfo.columnType(rs)

    fun commit() = connection.commit()

    fun rollback() = connection.rollback()

    fun setAutoCommit(autoCommit: Boolean) {
        connection.autoCommit = autoCommit
    }

    override fun close() {
        for (cursor in cursors.values) cursor.close()
        cursors.clear()
        // 커밋하지 않은 변경은 버린다 (드라이버마다 close 때의 동작이 달라서 명시적으로 롤백).
        runCatching { if (!connection.autoCommit) connection.rollback() }
        runCatching { connection.close() }
        executor.shutdown()
    }

    private fun readPage(resultSet: ResultSet, types: IntArray, count: Int): Page {
        val rows = ArrayList<List<Any?>>(minOf(count, 1000))
        while (rows.size < count && resultSet.next()) {
            rows.add(List(types.size) { Values.read(resultSet, it + 1, types[it]) })
        }
        return Page(rows, rows.size == count)
    }

    private fun warnings(statement: Statement): List<String> {
        val messages = ArrayList<String>()
        var warning = runCatching { statement.warnings }.getOrNull()
        while (warning != null && messages.size < 100) {
            messages.add(warning.message ?: warning.toString())
            warning = warning.nextWarning
        }
        return messages
    }

    private fun enableServerOutput(): Boolean = try {
        connection.createStatement().use { it.execute("BEGIN DBMS_OUTPUT.ENABLE(NULL); END;") }
        true
    } catch (e: Exception) {
        Log.info("DBMS_OUTPUT is not available: ${e.message}")
        false
    }

    private fun readServerOutput(): List<String> {
        if (!readsServerOutput) return emptyList()
        val lines = ArrayList<String>()
        try {
            connection.prepareCall("BEGIN DBMS_OUTPUT.GET_LINE(?, ?); END;").use { call ->
                call.registerOutParameter(1, Types.VARCHAR)
                call.registerOutParameter(2, Types.INTEGER)
                while (lines.size < 10_000) {
                    call.execute()
                    if (call.getInt(2) != 0) break
                    lines.add(call.getString(1) ?: "")
                }
            }
        } catch (e: Exception) {
            Log.info("Could not read DBMS_OUTPUT: ${e.message}")
        }
        return lines
    }
}
