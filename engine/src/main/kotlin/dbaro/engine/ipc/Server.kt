package dbaro.engine.ipc

import dbaro.engine.ENGINE_VERSION
import dbaro.engine.Log
import dbaro.engine.bool
import dbaro.engine.daemonThreads
import dbaro.engine.driver.DriverRegistry
import dbaro.engine.exec.Connector
import dbaro.engine.exec.Ddl
import dbaro.engine.exec.ErrorInfo
import dbaro.engine.exec.PlanObject
import dbaro.engine.exec.SchemaCompare
import dbaro.engine.exec.Session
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
class Server(input: InputStream, output: OutputStream, private val drivers: DriverRegistry) {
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
            "fetch" -> withSession(id, params) { it.fetch(params.string("cursorId"), params.int("count", 500)) }
            "closeCursor" -> withSession(id, params) { it.closeCursor(params.string("cursorId")); emptyMap() }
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

    private fun withSession(id: Long, params: Map<String, Any?>, work: (Session) -> Map<String, Any?>) {
        val session = sessions[params.string("sessionId")]
            ?: return replyError(id, ErrorInfo.of("The session is not connected."))
        session.submit { respond(id) { work(session) } }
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
