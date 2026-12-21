package dbaro.engine.ipc

import dbaro.engine.ENGINE_VERSION
import dbaro.engine.Log
import dbaro.engine.bool
import dbaro.engine.daemonThreads
import dbaro.engine.driver.DriverRegistry
import dbaro.engine.exec.Connector
import dbaro.engine.exec.DataCompare
import dbaro.engine.exec.Ddl
import dbaro.engine.exec.ErrorInfo
import dbaro.engine.exec.PlanObject
import dbaro.engine.exec.SchemaCompare
import dbaro.engine.exec.Session
import dbaro.engine.exec.SourceSearch
import dbaro.engine.exec.TopSql
import dbaro.engine.int
import dbaro.engine.string
import dbaro.engine.stringList
import dbaro.engine.stringOrNull
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.InputStream
import java.io.OutputStream
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong

/**
 * 앱의 요청을 읽어 처리한다.
 * - 읽기 스레드 하나가 요청을 받아 나눠 준다. 취소(cancel)는 실행 중인 문장과 상관없이 바로 처리한다.
 * - 세션마다 전용 스레드가 있어서 한 세션의 작업은 순서대로, 세션끼리는 동시에 실행된다.
 * - 응답은 여러 스레드에서 오므로 쓰기는 잠금으로 묶는다.
 */
// 이만큼 쉰 세션은 요청을 실행하기 전에 연결이 살아 있는지 묻는다 (테스트는 DBARO_IDLE_CHECK_MS로 줄인다)
private val IDLE_CHECK_MILLIS: Long = System.getenv("DBARO_IDLE_CHECK_MS")?.toLongOrNull() ?: 15_000L

class Server(
    input: InputStream,
    output: OutputStream,
    private val drivers: DriverRegistry,
    private val idleCheckMillis: Long = IDLE_CHECK_MILLIS,
) {
    private val reader = DataInputStream(BufferedInputStream(input))
    private val writer = DataOutputStream(BufferedOutputStream(output))
    private val writeLock = Any()
    private val sessions = ConcurrentHashMap<String, Session>()
    private val sessionIds = AtomicLong(1)
    private val workers = Executors.newCachedThreadPool(daemonThreads("worker"))

    fun run() {
        try {
            while (true) {
                val frame = Framing.read(reader) ?: break
                val message = try {
                    Cbor.decode(frame) as? Map<*, *>
                } catch (e: Exception) {
                    Log.error("Ignoring a malformed message", e)
                    null
                } ?: continue

                val id = (message["id"] as? Number)?.toLong() ?: continue
                try {
                    handle(id, message)
                } catch (e: Throwable) {
                    replyError(id, ErrorInfo.from(e))
                }
            }
        } finally {
            shutdown()
        }
    }

    private fun handle(id: Long, message: Map<*, *>) {
        val method = message["method"] as? String ?: return replyError(id, ErrorInfo.of("Missing method"))
        @Suppress("UNCHECKED_CAST")
        val params = (message["params"] as? Map<String, Any?>) ?: emptyMap()

        when (method) {
            "hello" -> reply(id, mapOf("version" to ENGINE_VERSION, "java" to System.getProperty("java.version")))
            "cancel" -> {
                sessions[params.string("sessionId")]?.cancel()
                reply(id, emptyMap())
            }
            "test" -> workers.execute { respond(id) { Connector.test(drivers, params) } }
            "connect" -> workers.execute {
                respond(id) {
                    val session = Connector.open(drivers, params, "s${sessionIds.getAndIncrement()}")
                    sessions[session.id] = session
                    // 탭이 고른 스키마가 있으면 다시 적용한다 (다시 접속, 앱을 다시 켬)
                    val schemaError = params.stringOrNull("schema")?.takeIf { it.isNotEmpty() }
                        ?.let { session.applyInitialSchema(it) }
                    session.info() + mapOf("schema" to session.currentSchema(), "schemaError" to schemaError)
                }
            }
            "disconnect" -> {
                val session = sessions.remove(params.string("sessionId"))
                if (session == null) reply(id, emptyMap()) else session.submit { respond(id) { session.close(); emptyMap() } }
            }
            "execute" -> withSession(id, params) {
                val binds = (params["binds"] as? List<*>).orEmpty().mapNotNull { item ->
                    (item as? Map<*, *>)?.let { bind ->
                        Session.Bind(bind["value"], bind["type"] as? String ?: "VARCHAR", bind["out"] as? Boolean ?: false)
                    }
                }
                it.execute(params.string("sql"), params.int("pageSize", 500), params.int("queryTimeoutSec", 0), binds)
            }
            "fetch" -> withSession(id, params, checkIdle = false) { it.fetch(params.string("cursorId"), params.int("count", 500)) }
            "closeCursor" -> withSession(id, params, checkIdle = false) { it.closeCursor(params.string("cursorId")); emptyMap() }
            "commit" -> withSession(id, params) { it.commit(); emptyMap() }
            "rollback" -> withSession(id, params) { it.rollback(); emptyMap() }
            "setAutoCommit" -> withSession(id, params) { it.setAutoCommit(params.bool("autoCommit", false)); emptyMap() }
            "explain" -> withSession(id, params) {
                it.explain(params.string("sql"), params.bool("actual", false), params.int("queryTimeoutSec", 0))
            }
            "ddl" -> withSession(id, params) {
                it.ddl(
                    Ddl.Request(
                        params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() },
                        params.string("name"),
                        params.bool("schemaQuoted", false),
                        params.bool("nameQuoted", false),
                        params.stringOrNull("currentSchema")?.takeIf { s -> s.isNotEmpty() },
                    ),
                )
            }
            "tableInfo" -> withSession(id, params) {
                it.tableInfo(
                    Ddl.Request(
                        params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() },
                        params.string("name"),
                        params.bool("schemaQuoted", false),
                        params.bool("nameQuoted", false),
                        params.stringOrNull("currentSchema")?.takeIf { s -> s.isNotEmpty() },
                    ),
                )
            }
            "planObject" -> withSession(id, params) {
                it.planObject(
                    PlanObject.Request(
                        params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() },
                        params.string("name"),
                        params.stringOrNull("type")?.takeIf { s -> s.isNotEmpty() },
                        params.stringOrNull("index")?.takeIf { s -> s.isNotEmpty() },
                        params.stringOrNull("currentSchema")?.takeIf { s -> s.isNotEmpty() },
                    ),
                )
            }
            "executeBatch" -> withSession(id, params) {
                it.executeBatch(params.stringList("statements"), params.bool("stopOnError", true))
            }
            "renameImpact" -> withSession(id, params) {
                it.renameImpact(params.string("schema"), params.string("table"), params.stringOrNull("column")?.takeIf { c -> c.isNotEmpty() })
            }
            "reverseModel" -> withSession(id, params) {
                it.reverseModel(params.string("schema"), only(params), params.bool("includeViews", true))
            }
            "schemaCompare" -> {
                val source = sessions[params.string("sessionId")]
                val target = sessions[params.string("targetSessionId")]
                if (source == null || target == null) replyError(id, ErrorInfo.of("The session is not connected."))
                else workers.execute { respond(id) { SchemaCompare.run(source, target, params) } }
            }
            "dataCompare" -> {
                val source = sessions[params.string("sessionId")]
                val target = sessions[params.string("targetSessionId")]
                if (source == null || target == null) replyError(id, ErrorInfo.lost("The session is not connected."))
                else workers.execute { respond(id) { DataCompare.run(source, target, params) } }
            }
            "users" -> withSession(id, params) { it.users() }
            "userDetails" -> withSession(id, params) {
                it.userDetails(params.string("name"), params.stringOrNull("host"), params.stringOrNull("kind"))
            }
            "objectGrants" -> withSession(id, params) { it.objectGrants(params.string("schema"), params.string("name")) }
            "parameters" -> withSession(id, params) { it.parameters() }
            "statsTables" -> withSession(id, params) { it.statsTables(params.string("schema")) }
            "statsDetails" -> withSession(id, params) { it.statsDetails(params.string("schema"), params.string("table")) }
            "jobs" -> withSession(id, params) { it.jobs(params.bool("includeSystem", false)) }
            "jobRuns" -> withSession(id, params) {
                it.jobRuns(params.string("kind"), params.string("jobId"), params.int("limit", 100).coerceIn(1, 1000))
            }
            "healthCheck" -> withSession(id, params) {
                it.healthCheck(params.string("schema"), (params["checks"] as? List<*>)?.map { c -> c.toString() })
            }
            "compileErrors" -> withSession(id, params) {
                it.compileErrors(params.string("schema"), params.string("name"), (params["types"] as? List<*>).orEmpty().map { t -> t.toString() })
            }
            "invalidObjects" -> withSession(id, params) { it.invalidObjects(params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() }) }
            "compileObject" -> withSession(id, params) {
                it.compileObject(params.string("schema"), params.string("name"), params.string("type"))
            }
            "objectSource" -> withSession(id, params) {
                it.objectSource(params.string("schema"), params.string("name"), params.stringOrNull("type")?.takeIf { t -> t.isNotEmpty() })
            }
            "searchSource" -> withSession(id, params) {
                val types = (params["types"] as? List<*>).orEmpty().map { t -> t.toString().uppercase() }.toSet()
                it.searchSource(
                    SourceSearch.Request(
                        params.string("text"),
                        params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() },
                        params.bool("matchCase", false),
                        params.bool("wholeWord", false),
                        types.ifEmpty { SourceSearch.TYPES.toSet() },
                        params.int("maxMatches", 2000).coerceIn(1, 20_000),
                    ),
                )
            }
            "testDataPlan" -> withSession(id, params) {
                it.testDataPlan(params.string("schema"), params.string("table"), params.stringOrNull("locale") ?: "en")
            }
            "testData" -> withSession(id, params) { it.testData(params) }
            "schemaDdl" -> withSession(id, params) {
                it.schemaDdl(params.string("schema"), only(params), params.bool("includeViews", true), params.bool("includeRoutines", true))
            }
            "monitorSessions" -> withSession(id, params) { it.monitorSessions() }
            "monitorLocks" -> withSession(id, params) { it.monitorLocks() }
            "monitorSpace" -> withSession(id, params) { it.monitorSpace() }
            "killSession" -> withSession(id, params) {
                it.killSession(params.string("targetId"), params.bool("cancelQuery", false))
            }
            "monitorTopSql" -> withSession(id, params) {
                it.monitorTopSql(
                    TopSql.Request(
                        orderBy = params.stringOrNull("orderBy")?.takeIf { o -> o.isNotEmpty() } ?: "elapsed",
                        limit = params.int("limit", TopSql.DEFAULT_LIMIT),
                        excludeSystem = params.bool("excludeSystem", true),
                        allDatabases = params.bool("allDatabases", false),
                        contains = params.stringOrNull("contains"),
                        sqlId = params.stringOrNull("sqlId"),
                    ),
                )
            }
            "monitorSqlPlan" -> withSession(id, params) {
                it.monitorSqlPlan(
                    params.stringOrNull("sqlId")?.takeIf { s -> s.isNotEmpty() },
                    (params["child"] as? Number)?.toLong(),
                    params.stringOrNull("sql"),
                    params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() },
                    params.stringOrNull("database")?.takeIf { s -> s.isNotEmpty() },
                )
            }
            "monitorSqlBinds" -> withSession(id, params) {
                it.monitorSqlBinds(params.string("sqlId"), (params["child"] as? Number)?.toLong())
            }
            "metaSchemas" -> withSession(id, params) { it.schemas() }
            "metaDatabases" -> withSession(id, params) { it.databases() }
            "currentSchema" -> withSession(id, params) { mapOf("schema" to it.currentSchema()) }
            "setSchema" -> withSession(id, params) { it.setSchema(params.string("schema")) }
            "metaObjects" -> withSession(id, params) { it.objects(params.string("schema")) }
            "metaColumns" -> withSession(id, params) { it.columns(params.string("schema"), params.string("table")) }
            "metaResolve" -> withSession(id, params) {
                it.resolveTable(
                    (params["parts"] as? List<*>)?.map { p -> p.toString() } ?: emptyList(),
                    (params["quoted"] as? List<*>)?.map { q -> q == true } ?: emptyList(),
                    params.stringOrNull("schema")?.takeIf { s -> s.isNotEmpty() },
                )
            }
            else -> replyError(id, ErrorInfo.of("Unknown method: $method"))
        }
    }

    /** 리버스 엔지니어링 대상 테이블 (없거나 비면 스키마 전체) */
    private fun only(params: Map<String, Any?>): Set<String>? =
        params.stringList("tables").takeIf { it.isNotEmpty() }?.toSet()

    /**
     * 세션 스레드에서 work를 실행한다.
     * - 오래 쉰 연결(방화벽·DB의 유휴 시간 제한으로 끊겼을 수 있다)은 먼저 살아 있는지 묻고, 끊겼으면 실행하지 않고
     *   connectionLost·notRun 오류를 보낸다 (앱이 다시 접속해서 같은 요청을 다시 보내도 된다).
     * - DB 오류가 나면 연결이 끊긴 탓인지 확인해 connectionLost를 붙인다.
     * checkIdle: fetch처럼 열린 커서를 이어 읽는 요청은 먼저 묻지 않는다 (MariaDB는 ping 전에 남은 행을 다 읽는다).
     */
    private fun withSession(id: Long, params: Map<String, Any?>, checkIdle: Boolean = true, work: (Session) -> Map<String, Any?>) {
        val session = sessions[params.string("sessionId")]
            ?: return replyError(id, ErrorInfo.lost("The session is not connected."))
        session.submit {
            try {
                if (checkIdle && session.idleMillis() >= idleCheckMillis && !session.isAlive()) {
                    replyError(id, ErrorInfo.lost("The connection to the database was lost while it was idle. Nothing was run."))
                    return@submit
                }
                reply(id, work(session))
            } catch (e: Throwable) {
                val info = ErrorInfo.from(e)
                val lost = ErrorInfo.isDatabaseError(e) &&
                    (ErrorInfo.isConnectionLost(e) || (!session.hasOpenCursors && !session.isAlive()))
                replyError(id, if (lost) info + ("connectionLost" to true) else info)
            } finally {
                session.touch()
            }
        }
    }

    private fun respond(id: Long, work: () -> Map<String, Any?>) {
        try {
            reply(id, work())
        } catch (e: Throwable) {
            replyError(id, ErrorInfo.from(e))
        }
    }

    private fun reply(id: Long, result: Map<String, Any?>) = send(mapOf("id" to id, "result" to result))

    private fun replyError(id: Long, error: Map<String, Any?>) = send(mapOf("id" to id, "error" to error))

    private fun send(message: Map<String, Any?>) {
        val bytes = Cbor.encode(message)
        try {
            synchronized(writeLock) { Framing.write(writer, bytes) }
        } catch (e: Exception) {
            Log.error("Could not send a response", e)
        }
    }

    private fun shutdown() {
        for (session in sessions.values) runCatching { session.close() }
        sessions.clear()
        workers.shutdownNow()
    }
}
