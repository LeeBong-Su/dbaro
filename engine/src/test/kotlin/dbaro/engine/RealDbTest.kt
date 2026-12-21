package dbaro.engine

import dbaro.engine.driver.DriverRegistry
import dbaro.engine.exec.Connector
import dbaro.engine.exec.Ddl
import dbaro.engine.exec.PlanObject
import dbaro.engine.exec.DataCompare
import dbaro.engine.exec.SchemaCompare
import dbaro.engine.exec.Session
import dbaro.engine.exec.SourceSearch
import dbaro.engine.exec.TopSql
import org.junit.jupiter.api.Assumptions.assumeTrue
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.Paths
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.test.AfterTest
import kotlin.test.BeforeTest
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertFailsWith
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue
import kotlin.test.fail

/*
 * 실제 DB(dev/docker-compose.yml + dev/seed)로 엔진 기능을 확인한다.
 * dev/.env 가 없거나 그 DB가 localhost에서 돌고 있지 않으면 건너뛴다 (보통의 gradlew test는 그대로 통과).
 * DBARO_REAL_DB=off 면 항상 건너뛴다. 드라이버는 앱과 같은 ~/.dbaro/drivers 를 쓴다 (없으면 내려받는다).
 * 결과는 build/real-db/<type>.txt 에도 남겨 눈으로 확인할 수 있게 한다.
 */

class OracleRealDbTest : RealDbTest("oracle", 1521, "FREEPDB1", hrSchema = "DBARO_HR")
class PostgresRealDbTest : RealDbTest("postgres", 5432, "dbaro", hrSchema = "hr")
class MySqlRealDbTest : RealDbTest("mysql", 3307, "dbaro", hrSchema = "dbaro_hr")
class MariaDbRealDbTest : RealDbTest("mariadb", 3306, "dbaro", hrSchema = "dbaro_hr")

@Suppress("UNCHECKED_CAST")
abstract class RealDbTest(
    private val type: String,
    private val port: Int,
    private val database: String,
    private val hrSchema: String,
) {
    companion object {
        private val env: Map<String, String>? by lazy { loadEnv() }
        private val drivers by lazy { DriverRegistry(Paths.get(System.getProperty("user.home"), ".dbaro", "drivers")) }

        private fun loadEnv(): Map<String, String>? {
            if (System.getenv("DBARO_REAL_DB").equals("off", ignoreCase = true)) return null
            var dir: Path? = Paths.get(System.getProperty("user.dir")).toAbsolutePath()
            while (dir != null) {
                val file = dir.resolve("dev").resolve(".env")
                if (Files.isRegularFile(file)) {
                    return Files.readAllLines(file).map { it.trim() }
                        .filter { it.isNotEmpty() && !it.startsWith("#") && it.contains('=') }
                        .associate { it.substringBefore('=').trim() to it.substringAfter('=').trim() }
                }
                dir = dir.parent
            }
            return null
        }

        private fun reachable(port: Int): Boolean = runCatching {
            Socket().use { it.connect(InetSocketAddress("localhost", port), 500) }
        }.isSuccess
    }

    private val oracle = type == "oracle"
    private val catalogs = type == "mysql" || type == "mariadb"
    private lateinit var session: Session
    private lateinit var schema: String
    private val report = StringBuilder()

    /** 이름 그대로 쓰는 DB(Oracle은 대문자로 저장) */
    private fun n(name: String) = if (oracle) name.uppercase() else name

    @BeforeTest
    fun open() {
        val env = env
        assumeTrue(env != null, "dev/.env not found (or DBARO_REAL_DB=off)")
        assumeTrue(reachable(port), "$type is not running on localhost:$port")
        session = connect(autoCommit = true)
        schema = if (oracle) env!!.getValue("DB_USER").uppercase() else if (catalogs) database else "public"
    }

    @AfterTest
    fun close() {
        if (::session.isInitialized) session.close()
        if (report.isNotEmpty()) {
            val file = Paths.get("build", "real-db", "$type.txt")
            Files.createDirectories(file.parent)
            Files.writeString(file, report.toString(), Charsets.UTF_8,
                java.nio.file.StandardOpenOption.CREATE, java.nio.file.StandardOpenOption.APPEND)
        }
    }

    /** admin: 모든 세션을 보고 끊을 수 있는 사용자 (Oracle SYSTEM, MySQL·MariaDB root, PostgreSQL은 앱 사용자가 superuser) */
    private fun connect(autoCommit: Boolean, admin: Boolean = false): Session {
        val env = env!!
        val url = when (type) {
            "oracle" -> "jdbc:oracle:thin:@//localhost:$port/$database"
            "postgres" -> "jdbc:postgresql://localhost:$port/$database"
            else -> "jdbc:$type://localhost:$port/$database"
        }
        val (user, password) = when {
            admin && oracle -> "system" to env["ORACLE_PASSWORD"]
            admin && catalogs -> "root" to env["ROOT_PASSWORD"]
            else -> env["DB_USER"] to env["DB_PASSWORD"]
        }
        return Connector.open(
            drivers,
            mapOf("type" to type, "url" to url, "user" to user, "password" to password, "autoCommit" to autoCommit),
            "real-$type-${System.nanoTime()}",
        )
    }

    private fun dump(title: String, value: Any?) {
        report.append("===== ").append(title).append('\n')
        report.append(if (value is String) value else pretty(value)).append("\n\n")
    }

    private fun pretty(value: Any?, indent: String = ""): String = when (value) {
        is Map<*, *> -> value.entries.joinToString("\n") { (k, v) ->
            if (v is Map<*, *> || (v is List<*> && v.any { it is Map<*, *> || it is List<*> })) "$indent$k:\n" + pretty(v, "$indent  ")
            else "$indent$k: ${short(v)}"
        }
        is List<*> -> value.joinToString("\n") { v ->
            if (v is Map<*, *>) "$indent-\n" + pretty(v, "$indent  ") else "$indent- ${short(v)}"
        }
        else -> indent + short(value)
    }

    private fun short(v: Any?): String = v.toString().let { if (it.length > 400) it.take(400) + "...(${it.length})" else it }

    private fun query(sql: String): List<List<Any?>> = session.execute(sql, 1000, 0)["rows"] as List<List<Any?>>

    private fun scalar(sql: String): Any? = query(sql).first().first()

    /** 숫자 값 (NUMERIC·DECIMAL·Oracle NUMBER는 자릿수를 지키려고 문자열로 온다) */
    private fun num(value: Any?): Double = value.toString().toDouble()

    private fun request(name: String, schema: String? = null) = Ddl.Request(schema, n(name), false, false, null)

    // ---------------------------------------------------------------------

    /**
     * DB 접근 제어 게이트웨이처럼 SSL 없이 중계되는 MySQL 8: caching_sha2_password 계정은 서버 캐시가 비어 있으면
     * 비밀번호를 서버 공개 키로 보내야 한다 (allowPublicKeyRetrieval이 없으면 "Public Key Retrieval is not allowed").
     */
    @Test
    fun mysqlLoginWithoutSslWhenTheServerHasNoCachedPassword() {
        assumeTrue(type == "mysql", "MySQL 8 caching_sha2_password only")
        val env = env!!
        val admin = java.util.Properties().apply {
            setProperty("user", "root")
            setProperty("password", env["ROOT_PASSWORD"])
        }
        drivers.driver("mysql", null, null).connect("jdbc:mysql://localhost:$port/$database", admin).use { root ->
            root.createStatement().use { it.execute("FLUSH PRIVILEGES") } // 로그인 캐시를 비운다
        }
        Connector.open(
            drivers,
            mapOf("type" to type, "url" to "jdbc:mysql://localhost:$port/$database?sslMode=DISABLED",
                  "user" to env["DB_USER"], "password" to env["DB_PASSWORD"], "autoCommit" to true),
            "real-nossl-${System.nanoTime()}",
        ).use { plain ->
            val result = plain.execute("SELECT 1 AS one", 10, 0)
            dump("login without SSL", result)
            assertEquals(listOf(listOf<Any?>(1L)), (result["rows"] as List<List<Any?>>).map { row -> row.map { (it as Number).toLong() } })
        }
    }

    @Test
    fun metadata() {
        val schemas = session.schemas()
        dump("schemas", schemas)
        val names = schemas["names"] as List<String>
        assertContains(names, schema)
        assertContains(names, hrSchema)

        val objects = (session.objects(schema)["objects"] as List<Map<String, Any?>>)
        dump("objects", objects)
        val byName = objects.associate { (it["name"] as String) to (it["type"] as String) }
        for (table in listOf("dept", "emp", "orders", "order_item", "shipment", "sales_hist")) {
            assertTrue(byName[n(table)]?.contains("TABLE") == true, "$table in $byName")
        }
        assertTrue(byName[n("emp_dept_v")]?.contains("VIEW") == true, "view: $byName")
        assertEquals("FUNCTION", byName[n("emp_count")], "function: $byName")
        assertEquals("PROCEDURE", byName[n("raise_salary")], "procedure: $byName")
        assertEquals("사원", objects.first { it["name"] == n("emp") }["remarks"])
        // 분할 테이블의 인덱스는 테이블이 아니다 (PostgreSQL JDBC는 relkind 'I'에 종류를 주지 않는다)
        if (type == "postgres") assertEquals("INDEX", byName["sales_hist_date_ix"], "partitioned index: $byName")
        assertTrue(objects.none { it["type"] == null }, "untyped: $objects")

        val columns = session.columns(schema, n("emp"))["columns"] as List<Map<String, Any?>>
        dump("columns emp", columns)
        assertEquals(n("emp_id"), columns.first()["name"])
        assertEquals(true, columns.first()["primaryKey"])
        assertEquals("사원 이름", columns.first { it["name"] == n("emp_name") }["remarks"])
        assertEquals(false, columns.first { it["name"] == n("emp_name") }["nullable"])

        val hrColumns = session.columns(hrSchema, n("region"))["columns"] as List<Map<String, Any?>>
        assertEquals(listOf(n("region_id"), n("region_name")), hrColumns.map { it["name"] })

        // PostgreSQL만 데이터베이스 목록을 준다 (템플릿 제외). 다른 DB는 빈 목록
        val databases = session.databases()
        dump("databases", databases)
        val databaseNames = databases["names"] as List<String>
        if (type == "postgres") {
            assertContains(databaseNames, database)
            assertTrue(databaseNames.none { it.startsWith("template") }, "templates: $databaseNames")
            assertEquals(database, databases["current"])
        } else {
            assertTrue(databaseNames.isEmpty(), "$type: $databaseNames")
        }
    }

    @Test
    fun executeFetchAndValues() {
        val first = session.execute("SELECT order_id, status FROM orders ORDER BY order_id", 100, 0)
        assertEquals(100, (first["rows"] as List<*>).size)
        assertEquals(true, first["hasMore"])
        val next = session.fetch(first["cursorId"] as String, 100)
        assertEquals(101.0, num((next["rows"] as List<List<Any?>>).first().first()))

        val types = session.execute("SELECT * FROM data_types ORDER BY id", 100, 0)
        dump("data_types columns", types["columns"])
        dump("data_types rows", types["rows"])
        val rows = types["rows"] as List<List<Any?>>
        assertEquals(3, rows.size)
        assertEquals("가나다 abc", rows[0][1])
        assertTrue(rows[1].drop(1).all { it == null }, "row 2 is all NULL: ${rows[1]}")
        val long = rows[2].filterIsInstance<String>().maxBy { it.length }
        assertEquals(8000, long.length, "long text is read whole")

        val names = (types["columns"] as List<Map<String, Any?>>).map { (it["name"] as String).lowercase() }
        fun value(column: String) = rows[0][names.indexOf(column)]
        if (catalogs) {
            assertEquals("18446744073709551615", value("c_bigint"), "BIGINT UNSIGNED beyond Long")
            assertEquals("10100101", value("c_bit"), "BIT(8)")
            assertEquals(2024L, value("c_year"), "YEAR")
        }
        if (oracle) {
            assertEquals(true, value("c_boolean"))
            assertContains(value("c_json").toString(), "DBaro")
        }

        val korean = query("SELECT dept_name FROM dept WHERE dept_id = 20")
        assertEquals("개발", korean.first().first())
    }

    @Test
    fun bindsAndBatch() {
        val result = session.execute(
            "SELECT emp_name FROM emp WHERE emp_id = ? AND job = ?", 10, 0,
            listOf(Session.Bind("7", "NUMBER", false), Session.Bind("STAFF", "VARCHAR", false)),
        )
        assertEquals("사원007", (result["rows"] as List<List<Any?>>).first().first())

        val batch = session.executeBatch(
            listOf(
                "CREATE TABLE batch_probe (id INT PRIMARY KEY)",
                "INSERT INTO batch_probe VALUES (1)",
                "INSERT INTO batch_probe VALUES (1)",
                "DROP TABLE batch_probe",
            ),
            stopOnError = false,
        )
        dump("batch", batch)
        assertEquals(3, (batch["executed"] as Number).toInt())
        assertEquals(1, (batch["failed"] as Number).toInt())
    }

    @Test
    fun cancelsALongQuery() {
        val worker = Executors.newSingleThreadExecutor()
        try {
            val started = System.nanoTime()
            val future = worker.submit<Map<String, Any?>> {
                session.execute("SELECT COUNT(*) FROM order_item a CROSS JOIN order_item b WHERE a.qty + b.qty > 0", 100, 0)
            }
            Thread.sleep(1500)
            session.cancel()
            val error = runCatching { future.get(20, TimeUnit.SECONDS) }.exceptionOrNull()
            val seconds = (System.nanoTime() - started) / 1e9
            dump("cancel", "after %.1f s: %s".format(seconds, error?.cause ?: error))
            assertNotNull(error, "the query was stopped")
            assertTrue(seconds < 15, "stopped quickly ($seconds s)")
        } finally {
            worker.shutdownNow()
        }
        // 세션은 계속 쓸 수 있다
        assertEquals(5, num(scalar("SELECT COUNT(*) FROM dept")).toInt())
    }

    @Test
    fun describe() {
        val result = session.execute("DESC emp", 100, 0)
        dump("desc emp", result["columns"].toString() + "\n" + pretty(result["rows"]))
        val rows = result["rows"] as List<List<Any?>>
        assertTrue(rows.size >= 9, "rows: $rows")
        assertTrue(rows.any { row -> row.any { it.toString().equals("emp_name", ignoreCase = true) } })
    }

    @Test
    fun estimatedPlan() {
        val plan = session.explain("SELECT e.emp_name, o.amount FROM emp e JOIN orders o ON o.emp_id = e.emp_id WHERE o.status = 'NEW'")
        dump("estimated plan", plan)
        val nodes = plan["nodes"] as List<Map<String, Any?>>
        assertTrue(nodes.isNotEmpty())
        val objects = nodes.mapNotNull { it["object"] as Map<String, Any?>? }
        assertTrue(objects.any { (it["name"] as String).equals("orders", ignoreCase = true) }, "objects: $objects")
        if (oracle) {
            assertContains(plan["text"] as String, "Plan hash value")
            // SYS.PLAN_TABLE$(세션 임시 표)에 넣고 지우지 않는다
            assertTrue(num(scalar("SELECT COUNT(*) FROM SYS.PLAN_TABLE\$ WHERE STATEMENT_ID LIKE 'DBARO%'")) > 0)
        }
    }

    @Test
    fun estimatedPlanIgnoresAnOldPlanTableInTheSchema() {
        assumeTrue(oracle, "Oracle only")
        // 예전 utlxplan.sql로 만든 개인 PLAN_TABLE(컬럼이 맞지 않는 표)이 있어도 SYS.PLAN_TABLE$를 쓰므로 된다
        session.execute("CREATE TABLE plan_table (statement_id VARCHAR2(30), note VARCHAR2(10))", 0, 0)
        try {
            val plan = session.explain("SELECT * FROM emp WHERE dept_id = 10")
            assertTrue((plan["nodes"] as List<*>).isNotEmpty())
            assertContains(plan["text"] as String, "EMP")
            assertEquals(0.0, num(scalar("SELECT COUNT(*) FROM plan_table")))
        } finally {
            session.execute("DROP TABLE plan_table PURGE", 0, 0)
        }
    }

    @Test
    fun actualPlanOfAQuery() {
        if (oracle) {
            // 시드처럼 히스토그램 없는 통계여야 예상이 빗나간다. 오래 띄워 둔 컨테이너는 밤마다 도는 자동 통계 작업이
            // WHERE에 쓰인 STATUS에 히스토그램을 만들어 예상이 정확해지므로, 그랬으면 다시 모으고 앞으로 만들지 않게 한다.
            val histograms = num(scalar("SELECT COUNT(*) FROM USER_TAB_COL_STATISTICS WHERE TABLE_NAME = 'ORDERS' AND HISTOGRAM <> 'NONE'"))
            if (histograms > 0) {
                session.execute(
                    "BEGIN DBMS_STATS.SET_TABLE_PREFS(USER, 'ORDERS', 'METHOD_OPT', 'FOR ALL COLUMNS SIZE 1'); " +
                        "DBMS_STATS.GATHER_TABLE_STATS(USER, 'ORDERS', method_opt => 'FOR ALL COLUMNS SIZE 1', no_invalidate => FALSE); END;",
                    0, 0,
                )
            }
        }
        val plan = session.explain("SELECT * FROM orders WHERE status = 'NEW'", actual = true)
        dump("actual plan (status = NEW)", plan)
        assertEquals(true, plan["actual"])
        assertEquals(false, plan["rolledBack"])
        assertEquals(100L, (plan["resultRows"] as Number?)?.toLong() ?: 100L)
        val nodes = plan["nodes"] as List<Map<String, Any?>>
        assertTrue(nodes.isNotEmpty(), "nodes")
        val rows = nodes.mapNotNull { it["rows"] as Map<String, Any?>? }
        assertTrue(rows.any { (it["actual"] as Number?)?.toDouble() == 100.0 }, "some step returned the 100 rows: $rows")
        if (oracle) {
            // 히스토그램 없이 모은 통계라 예상은 약 3만 행 → 크게 빗나간 것으로 칠해져야 한다
            assertTrue(rows.any { r ->
                val e = (r["estimated"] as Number?)?.toDouble() ?: return@any false
                val a = (r["actual"] as Number?)?.toDouble() ?: return@any false
                e >= a * 10 && e - a >= 100
            }, "misestimate: $rows")
            val text = plan["text"] as String
            for (section in listOf("Query Block Name", "Outline Data", "Predicate Information", "Column Projection Information", "A-Rows")) {
                assertContains(text, section)
            }
            assertEquals(true, plan["textFirst"])
        }
    }

    @Test
    fun actualPlanWithMemory() {
        // 해시 조인·정렬로 작업 메모리를 쓰는 계획 (Oracle은 OMem·1Mem·Used-Mem)
        val plan = session.explain(
            "SELECT o.status, COUNT(*), SUM(i.qty * i.price) FROM orders o JOIN order_item i ON i.order_id = o.order_id " +
                "GROUP BY o.status ORDER BY 2 DESC",
            actual = true,
        )
        dump("actual plan (join + sort)", plan)
        val nodes = plan["nodes"] as List<Map<String, Any?>>
        assertTrue(nodes.isNotEmpty())
        if (oracle) {
            // 표의 작업 영역 크기가 DBMS_XPLAN 글의 HASH JOIN 줄과 같다 (단위: 바이트를 K·M으로)
            val columns = plan["columns"] as List<String>
            val join = nodes.first { (it["cells"] as List<*>)[0] == "HASH JOIN" }["cells"] as List<String>
            val line = (plan["text"] as String).lines().first { it.contains("HASH JOIN") }
            for (column in listOf("OMem", "1Mem")) assertContains(line, join[columns.indexOf(column)] + "|")
            assertContains(line, join[columns.indexOf("Used-Mem")].substringBefore(" ("))
        }
    }

    @Test
    fun actualPlanRollsBackDml() {
        val before = num(scalar("SELECT SUM(salary) FROM emp WHERE dept_id = 10"))
        val plan = session.explain("UPDATE emp SET salary = 0 WHERE dept_id = 10", actual = true)
        dump("actual plan (update)", plan)
        assertEquals(true, plan["rolledBack"])
        assertEquals(before, num(scalar("SELECT SUM(salary) FROM emp WHERE dept_id = 10")))

        // 수동 커밋: 앞서 바꾼 것은 남고 분석한 문장만 되돌린다
        session.setAutoCommit(false)
        session.execute("UPDATE dept SET location = 'X' WHERE dept_id = 50", 10, 0)
        session.explain("DELETE FROM shipment WHERE shipment_id < 100", actual = true)
        assertEquals("X", scalar("SELECT location FROM dept WHERE dept_id = 50"))
        assertTrue(num(scalar("SELECT COUNT(*) FROM shipment WHERE shipment_id < 100")).toInt() > 0)
        session.rollback()
        assertEquals("인천", scalar("SELECT location FROM dept WHERE dept_id = 50"))
    }

    @Test
    fun ddlScripts() {
        val targets = mutableListOf("emp", "order_item", "shipment", "sales_hist", "emp_dept_v", "emp_count", "raise_salary")
        if (oracle) targets += listOf("order_seq", "order_api", "emp_touch_trg")
        if (type == "postgres") targets += listOf("order_seq", "emp_touch")
        for (name in targets) {
            val result = runCatching { session.ddl(request(name)) }
            result.onFailure { dump("ddl $name FAILED", it.toString()) }
            val script = result.getOrElse { fail("DDL of $name: $it") }["script"] as String
            dump("ddl $name", script)
            assertTrue(script.contains(n(name), ignoreCase = true), "$name in its DDL")
        }
        val emp = session.ddl(request("emp"))["script"] as String
        assertContains(emp, "emp_mgr_fk", ignoreCase = true)
        assertContains(emp, "사원")
        val item = session.ddl(request("order_item"))["script"] as String
        assertContains(item, "PRIMARY KEY", ignoreCase = true)
        // 스크립트를 그대로 다시 실행할 수 있게: 분할 정의와 파티션, 제약이 쓰는 인덱스는 따로 만들지 않음
        val sales = session.ddl(request("sales_hist"))["script"] as String
        assertContains(sales, "PARTITION BY RANGE", ignoreCase = true)
        if (type == "postgres") {
            assertContains(sales, "PARTITION OF public.sales_hist FOR VALUES FROM ('2023-01-01')")
            assertEquals("PROCEDURE", session.ddl(request("raise_salary"))["type"])
            val partition = session.ddl(request("sales_hist_2023"))["script"] as String
            dump("ddl sales_hist_2023", partition)
            assertFalse(partition.contains("CREATE INDEX"), "the partition's index comes from the parent's")
            assertContains(partition, "CREATE TABLE public.sales_hist_2023 PARTITION OF public.sales_hist\nFOR VALUES FROM")
        }
        if (oracle) {
            assertFalse(Regex("CREATE UNIQUE INDEX \"\\w+\".\"(EMP_PK|EMP_EMAIL_UK)\"").containsMatchIn(emp), emp)
            assertContains(emp, "CREATE INDEX \"$schema\".\"EMP_DEPT_IX\"")
            assertFalse(emp.contains("\n   COMMENT"), "statements start at the line start")
        }
    }

    @Test
    fun tableInfo() {
        val info = session.tableInfo(request("order_item"))
        dump("tableInfo order_item", info)
        assertEquals(listOf(n("order_id"), n("line_no")), info["primaryKey"].let { pk ->
            (pk as? Map<String, Any?>)?.get("columns") ?: pk
        })
        val foreignKeys = info["foreignKeys"] as List<Map<String, Any?>>
        assertEquals(setOf(n("orders"), n("product")), foreignKeys.map { it["refTable"] }.toSet())
        val referencedBy = info["referencedBy"] as List<Map<String, Any?>>
        val shipment = referencedBy.single { it["table"] == n("shipment") }
        assertEquals(listOf(n("order_id"), n("line_no")), shipment["columns"])

        val emp = session.tableInfo(request("emp"))
        val self = (emp["foreignKeys"] as List<Map<String, Any?>>).single { it["refTable"] == n("emp") }
        assertEquals(listOf(n("mgr_id")), self["columns"])
        assertEquals("사원", emp["remarks"])
    }

    @Test
    fun planObject() {
        val result = session.planObject(PlanObject.Request(null, n("orders_status_ix"), "INDEX", n("orders_status_ix"), null))
        dump("planObject orders_status_ix", result)
        val table = result["table"] as Map<String, Any?>
        assertEquals(n("orders"), table["name"])
    }

    @Test
    fun switchesSchema() {
        val result = session.setSchema(hrSchema)
        dump("setSchema", result)
        assertEquals(hrSchema, result["schema"])
        assertEquals(3, num(scalar("SELECT COUNT(*) FROM region")).toInt())
        val info = session.tableInfo(Ddl.Request(null, n("office"), false, false, hrSchema))
        assertEquals(n("region"), (info["foreignKeys"] as List<Map<String, Any?>>).single()["refTable"])
        session.setSchema(schema)
        assertEquals(schema, session.currentSchema())
    }

    @Test
    fun resolvesTableNamesLikeTheStatementWould() {
        fun resolve(vararg parts: String, quoted: Boolean = false, schema: String? = null) =
            session.resolveTable(parts.toList(), parts.map { quoted }, schema)

        val emp = resolve("emp")
        dump("resolveTable emp", emp)
        assertEquals("found", emp["status"])
        assertEquals(n("emp_id"), (emp["columns"] as List<String>).first())
        assertContains(emp["columns"] as List<String>, n("dept_id"))
        assertEquals("missing", resolve("no_such_table_zz")["status"])
        // MySQL·MariaDB는 볼 수 없는 데이터베이스를 "권한 없음"(1142)으로 답한다. 권한 문제와 구분할 수 없어 표시하지 않는다
        assertEquals(if (catalogs) "unknown" else "missing", resolve("no_such_schema_zz", "emp")["status"])
        assertEquals("found", resolve(hrSchema, "region")["status"])

        // 다른 스키마의 테이블: 그 스키마를 현재 스키마로 두고 물으면 찾고, 물은 뒤에는 원래 스키마로 돌아온다
        assertEquals("missing", resolve("region")["status"])
        assertEquals("found", resolve("region", schema = hrSchema)["status"])
        assertEquals(schema, session.currentSchema())
        assertEquals("found", resolve("emp")["status"])

        when (type) {
            "oracle" -> {
                assertEquals("found", resolve("dual")["status"])
                assertEquals("found", resolve("all_users")["status"]) // PUBLIC 시노님
                assertEquals("missing", resolve("emp", quoted = true)["status"]) // "emp"는 EMP가 아니다
            }
            "postgres" -> {
                assertEquals("found", resolve("pg_class")["status"]) // pg_catalog는 늘 찾는 경로에 있다
                assertEquals("missing", resolve("EMP", quoted = true)["status"])
                // 기본 search_path("$user", public)로 돌아왔는지
                assertEquals("missing", resolve("region")["status"])
            }
        }
    }

    @Test
    fun renameImpactListsWhatUsesTheTable() {
        val impact = session.renameImpact(schema, n("emp"), null)
        val objects = impact["objects"] as List<Map<String, Any?>>
        dump("renameImpact emp", objects.joinToString("\n") {
            "${it["type"]} ${it["schema"]}.${it["name"]} auto=${it["autoUpdated"]} before=${it["before"]} " +
                "source=${(it["source"] as String?)?.lineSequence()?.firstOrNull()}"
        } + "\nnotes=${impact["notes"]}")
        val view = objects.firstOrNull { it["name"] == n("emp_dept_v") } ?: fail("emp_dept_v is missing: $objects")
        if (type == "postgres") {
            assertEquals(true, view["autoUpdated"])
        } else {
            assertContains((view["source"] as String).uppercase(), "CREATE OR REPLACE")
        }
        // 루틴도 찾는다 (emp를 쓰는 함수·프로시저)
        assertTrue(objects.any { it["type"] == "PROCEDURE" || it["type"] == "FUNCTION" }, "routines: $objects")
        assertTrue(objects.filter { it["source"] != null }.all { (it["source"] as String).isNotBlank() })

        val columnImpact = session.renameImpact(schema, n("emp"), n("dept_id"))
        dump("renameImpact emp.dept_id", (columnImpact["objects"] as List<Map<String, Any?>>).map { "${it["type"]} ${it["name"]}" })
        assertTrue((columnImpact["objects"] as List<*>).isNotEmpty())
    }

    @Test
    fun viewIsRecreatedFromItsSourceAfterTheRename() {
        fun drop() {
            for (sql in listOf("DROP VIEW ren_v", "DROP TABLE ren_t", "DROP TABLE ren_t2")) runCatching { session.execute(sql, 10, 0) }
        }
        drop()
        try {
            session.execute("CREATE TABLE ren_t (id INT PRIMARY KEY, amount INT)", 10, 0)
            session.execute("CREATE VIEW ren_v AS SELECT id, amount FROM ren_t", 10, 0)
            val view = (session.renameImpact(schema, n("ren_t"), null)["objects"] as List<Map<String, Any?>>)
                .first { it["name"] == n("ren_v") }
            session.execute(if (catalogs) "RENAME TABLE ren_t TO ren_t2" else "ALTER TABLE ren_t RENAME TO ren_t2", 10, 0)
            if (view["autoUpdated"] != true) {
                // 앱이 하는 것처럼 소스의 이름만 바꿔 다시 만든다 (끝의 ; 는 JDBC로 보낼 때 뺀다)
                val sql = Regex("(?i)(?<![\\w$#])ren_t(?![\\w$#])").replace(view["source"] as String, "ren_t2").trim().removeSuffix(";").trim()
                dump("recreated view", sql)
                session.execute(sql, 10, 0)
            }
            assertEquals(0, num(scalar("SELECT COUNT(*) FROM ren_v")).toInt())
        } finally {
            drop()
        }
    }

    @Test
    fun reverseEngineersTheSchemaModel() {
        val model = session.reverseModel(schema, null, includeViews = true)
        val tables = model["tables"] as List<Map<String, Any?>>
        dump("reverseModel", tables.joinToString("\n") { t ->
            "${t["type"]} ${t["name"]} rows=${t["rows"]} pk=${(t["primaryKey"] as Map<*, *>?)?.get("columns")} " +
                "fks=${(t["foreignKeys"] as List<Map<*, *>>).map { "${it["columns"]}->${it["refTable"]}${it["refColumns"]}" }} " +
                "indexes=${(t["indexes"] as List<Map<*, *>>).map { it["name"] }}"
        })
        val byName = tables.associateBy { it["name"] }
        fun table(name: String) = byName[n(name)] ?: fail("${n(name)} is missing: ${byName.keys}")
        fun foreignKeys(name: String) = table(name)["foreignKeys"] as List<Map<String, Any?>>

        val emp = table("emp")
        assertEquals(listOf(n("emp_id")), (emp["primaryKey"] as Map<*, *>)["columns"])
        val empColumns = emp["columns"] as List<Map<String, Any?>>
        assertEquals(n("emp_id"), empColumns.first()["name"])
        assertEquals(true, empColumns.first()["primaryKey"])
        assertEquals("사원 이름", empColumns.first { it["name"] == n("emp_name") }["remarks"])
        assertEquals(true, empColumns.first { it["name"] == n("dept_id") }["foreignKey"])
        // 자기 참조와 다른 테이블 참조
        assertEquals(setOf(n("dept"), n("emp")), foreignKeys("emp").map { it["refTable"] }.toSet())
        // 두 컬럼 외래 키는 컬럼 순서를 지킨다
        val shipment = foreignKeys("shipment").single { it["refTable"] == n("order_item") }
        assertEquals(listOf(n("order_id"), n("line_no")), shipment["columns"])
        assertEquals(listOf(n("order_id"), n("line_no")), shipment["refColumns"])
        assertTrue((table("orders")["indexes"] as List<Map<String, Any?>>).any { it["name"] == n("orders_status_ix") })
        assertEquals("VIEW", table("emp_dept_v")["type"])
        assertTrue((table("orders")["rows"] as Long? ?: 0) >= 0)
        // PostgreSQL 파티션 자식은 부모 하나로
        if (type == "postgres") {
            assertEquals("PARTITIONED TABLE", table("sales_hist")["type"])
            assertFalse(byName.containsKey("sales_hist_2023"))
        }

        // 고른 테이블만
        val some = session.reverseModel(schema, setOf(n("dept"), n("emp")), includeViews = false)
        assertEquals(listOf(n("dept"), n("emp")), (some["tables"] as List<Map<String, Any?>>).map { it["name"] })
    }

    @Test
    fun schemaDdlPutsReferencedTablesFirst() {
        val result = session.schemaDdl(schema, null, includeViews = true, includeRoutines = true)
        val script = result["script"] as String
        dump("schemaDdl", script.take(3000) + "\n... (${script.length} chars, objects=${result["objects"]}, failed=${result["failed"]})")
        assertEquals(emptyList<Any>(), result["failed"])
        assertEquals(emptyList<Any>(), result["cycle"])
        fun at(name: String): Int {
            val i = Regex("CREATE TABLE [^\\n(]*\\b${Regex.escape(n(name))}\\b[`\"]?\\s*\\(", RegexOption.IGNORE_CASE).find(script)?.range?.first
            return i ?: fail("no CREATE TABLE $name")
        }
        assertTrue(at("dept") < at("emp"), "dept before emp")
        assertTrue(at("emp") < at("orders"), "emp before orders")
        assertTrue(at("orders") < at("order_item") && at("order_item") < at("shipment"), "orders → order_item → shipment")
        assertContains(script, n("emp_dept_v"))
        if (type != "mysql" && type != "mariadb") assertContains(script, n("order_seq"))
        if (catalogs) assertContains(script, "SET FOREIGN_KEY_CHECKS = 0;")
    }

    @Test
    fun schemaDdlMatchesObjectDdl() {
        // 스키마 DDL(Oracle은 여러 객체를 한꺼번에 만든다)의 객체마다 F4로 하나씩 만든 것과 같아야 한다
        val script = session.schemaDdl(schema, null, includeViews = true, includeRoutines = true)["script"] as String
        val header = Regex("\n(?=-- ${Regex.escape(schema)}\\.)")
        val blocks = script.split(header).drop(1)
            .map { it.substringBefore("\n-- =====").substringBefore("\n\nSET FOREIGN_KEY_CHECKS = 1;").trimEnd() }
        assertTrue(blocks.size >= 10, "objects: ${blocks.size}")
        for (block in blocks) {
            val name = block.lineSequence().first().removePrefix("-- $schema.").substringBefore(" (")
            val single = session.ddl(Ddl.Request(schema, name, schemaQuoted = true, nameQuoted = true))["script"] as String
            assertEquals(single.trimEnd(), block, "DDL of $name")
        }
    }

    @Test
    fun monitorsSessionsLocksAndKillsTheBlocker() {
        val admin = connect(autoCommit = true, admin = true)
        val blocker = connect(autoCommit = false)
        val waiter = connect(autoCommit = false)
        val worker = Executors.newSingleThreadExecutor()
        // 아래 실행 계획 확인에서 이 테스트가 실행한 문장만 보려고 (공유 풀에는 예전 문장도 남아 있다)
        val started = if (oracle) {
            (admin.execute("SELECT TO_CHAR(SYSDATE - 1/86400, 'YYYY-MM-DD HH24:MI:SS') FROM dual", 1, 0)["rows"] as List<List<Any?>>)[0][0]
        } else null
        try {
            val update = "UPDATE dept SET dept_name = dept_name WHERE dept_id = 10"
            blocker.execute(update, 10, 0)
            val blocked = worker.submit<Map<String, Any?>> { waiter.execute(update, 10, 0) }

            // 기다리는 세션이 보일 때까지 (최대 10초)
            var locks: Map<String, Any?> = emptyMap()
            for (attempt in 1..40) {
                locks = admin.monitorLocks()
                if ((locks["waits"] as List<*>).isNotEmpty()) break
                Thread.sleep(250)
            }
            dump("monitorLocks", locks)
            assertEquals(emptyMap<String, String>(), locks["errors"])
            val wait = (locks["waits"] as List<Map<String, Any?>>).firstOrNull() ?: fail("no lock wait: $locks")
            assertNotNull(wait["blockerId"])
            assertTrue((locks["held"] as List<*>).isNotEmpty(), "held locks: $locks")

            val sessions = admin.monitorSessions()
            dump("monitorSessions", sessions)
            val list = sessions["sessions"] as List<Map<String, Any?>>
            assertTrue(list.any { it["self"] == true }, "the monitor's own session")
            val waiterRow = list.first { it["id"] == wait["waiterId"] }
            assertEquals(listOf(wait["blockerId"]), waiterRow["blockedBy"])
            assertEquals(true, waiterRow["active"])
            assertTrue(list.any { it["id"] == wait["blockerId"] }, "the blocker is listed")
            if (oracle) {
                // 기다리는 세션은 지금 SQL, 막는 세션은 트랜잭션을 연 채 쉬고 있어 마지막 SQL(prev_sql_id)의 글.
                // 엔진은 문장 뒤에 DBMS_OUTPUT을 읽으므로 막는 세션의 마지막 SQL은 UPDATE가 아닐 수 있다.
                assertContains(waiterRow["sql"].toString(), "UPDATE dept")
                assertContains(wait["waiterSql"].toString(), "UPDATE dept")
                assertFalse(wait["blockerSql"]?.toString().isNullOrBlank(), "the blocker's last SQL: $wait")
                val blockerRow = list.first { it["id"] == wait["blockerId"] }
                assertEquals(wait["blockerSql"], blockerRow["sql"])
                assertEquals(true, blockerRow["sqlIsPrevious"])
                assertNotNull(blockerRow["transactionSeconds"], "the blocker's open transaction")

                // 세션·락 목록은 SQL 글을 SQL_ID 인덱스로 찾는다: 공유 풀 전체를 훑지 않는다.
                // (NVL(sql_id, prev_sql_id)로 찾으면 세션마다 FIXED TABLE FULL이라 세션이 많은 DB에서 몇십 초 걸렸다)
                val scans = admin.execute(
                    """
                    SELECT s.sql_id, p.object_name
                      FROM v${'$'}sql s
                      JOIN v${'$'}sql_plan p ON p.sql_id = s.sql_id AND p.child_number = s.child_number
                     WHERE s.last_active_time >= TO_DATE('$started', 'YYYY-MM-DD HH24:MI:SS')
                       AND s.sql_fulltext LIKE '%FROM v${'$'}session %'
                       AND s.sql_fulltext LIKE '%q.sql_text%'
                       AND s.sql_fulltext NOT LIKE '%v${'$'}sql_plan%'
                       AND p.object_name LIKE 'X${'$'}KGLCURSOR_CHILD%'
                       AND p.options = 'FULL'
                    """.trimIndent(), 100, 0,
                )["rows"] as List<List<Any?>>
                assertEquals(emptyList(), scans, "monitor queries that scan the whole shared pool")
            }

            // 막고 있는 세션을 끊으면 기다리던 문장이 이어서 끝난다
            val killed = admin.killSession(wait["blockerId"] as String, cancelQuery = false)
            dump("killSession", killed)
            blocked.get(20, TimeUnit.SECONDS)
            waiter.rollback()
            assertFailsWith<IllegalArgumentException> { admin.killSession("1; DROP TABLE dept", false) }
        } finally {
            worker.shutdownNow()
            runCatching { waiter.rollback() }
            for (s in listOf(waiter, blocker, admin)) runCatching { s.close() }
        }
    }

    @Test
    fun tellsWhetherATransactionIsOpenAfterPlSqlAndCommit() {
        val s = connect(autoCommit = false)
        try {
            fun open(sql: String, binds: List<Session.Bind> = emptyList()) = s.execute(sql, 10, 0, binds)["inTransaction"]
            if (!oracle) {
                // Oracle만 DB에 묻는다. 다른 DB는 앱이 전처럼 문장 글로 짐작한다
                assertEquals(null, s.execute("UPDATE dept SET dept_name = dept_name WHERE dept_id = 10", 10, 0)["inTransaction"])
                return
            }
            // 바인드 변수에 값만 넣는 PL/SQL (CLI의 VARIABLE + EXEC :v := ...): 트랜잭션이 열리지 않는다
            assertEquals(false, open("BEGIN NULL; END;"))
            assertEquals(false, open("BEGIN ? := UPPER(TRIM('20261202')); END;", listOf(Session.Bind(null, "VARCHAR", out = true))))
            // DML은 묻지 않는다 (앱이 켠다). 그 뒤의 PL/SQL은 열린 트랜잭션을 본다
            assertEquals(null, open("UPDATE dept SET dept_name = dept_name WHERE dept_id = 10"))
            assertEquals(true, open("BEGIN NULL; END;"))
            assertEquals(false, open("ROLLBACK"))
            // PL/SQL 안에서 바꾸면 열린다. COMMIT 문장은 닫는다
            assertEquals(true, open("BEGIN UPDATE dept SET dept_name = dept_name WHERE dept_id = 10; END;"))
            assertEquals(false, open("COMMIT"))
            // SELECT ... FOR UPDATE는 행을 잠가 트랜잭션을 연다. 그냥 SELECT는 묻지 않는다
            assertEquals(null, open("SELECT dept_name FROM dept WHERE dept_id = 10"))
            assertEquals(true, open("SELECT dept_name FROM dept WHERE dept_id = 10 FOR UPDATE NOWAIT"))
            assertEquals(false, open("ROLLBACK"))
            assertEquals(true, open("SELECT e.emp_name FROM emp e JOIN dept d ON d.dept_id = e.dept_id WHERE d.dept_id = 10 FOR UPDATE OF e.salary"))
            assertEquals(false, open("ROLLBACK"))
            assertEquals(true, open("SELECT dept_name FROM dept WHERE 1 = 0 FOR UPDATE")) // 잠긴 행이 없어도 연다
            assertEquals(false, open("ROLLBACK"))
            // 주석·문자열 안의 FOR UPDATE는 보지 않는다
            assertEquals(null, open("SELECT 'for update' AS x FROM dual -- for update"))
        } finally {
            runCatching { s.rollback() }
            s.close()
        }
    }

    @Test
    fun monitorsAsTheAppUser() {
        // 권한이 적은 사용자도 오류 없이 볼 수 있는 만큼 본다 (MySQL은 자기 세션만, 안내 글)
        val result = session.monitorSessions()
        dump("monitorSessions (app user)", result)
        assertTrue((result["sessions"] as List<Map<String, Any?>>).any { it["self"] == true })
    }

    @Test
    fun spaceUsage() {
        val admin = connect(autoCommit = true, admin = true)
        try {
            val space = admin.monitorSpace()
            dump("monitorSpace", space)
            assertEquals(emptyMap<String, String>(), space["errors"])
            val tablespaces = space["tablespaces"] as List<Map<String, Any?>>
            val databases = space["databases"] as List<Map<String, Any?>>
            val objects = space["objects"] as List<Map<String, Any?>>
            when (type) {
                "oracle" -> {
                    val system = tablespaces.first { it["name"] == "SYSTEM" }
                    assertTrue((system["allocatedBytes"] as Long) > 0 && (system["usedBytes"] as Long) > 0, "$system")
                    assertTrue(tablespaces.any { it["type"] == "TEMPORARY" && it["freeBytes"] != null }, "temp free")
                    assertTrue((databases.single()["bytes"] as Long) > 0)
                }
                "postgres" -> {
                    assertTrue(tablespaces.any { it["name"] == "pg_default" && (it["allocatedBytes"] as Long) > 0 })
                    assertTrue(databases.any { it["name"] == database && it["current"] == true && (it["bytes"] as Long) > 0 })
                    assertTrue(objects.any { it["name"] == "order_item" }, "order_item in the top tables")
                }
                else -> {
                    assertTrue(databases.any { it["name"] == database && (it["bytes"] as Long) > 0 })
                    assertTrue(objects.any { it["name"] == "order_item" }, "order_item in the top tables")
                    if (type == "mysql") assertTrue(tablespaces.any { it["name"] == "innodb_system" }, "$tablespaces")
                }
            }
            val sizes = objects.map { it["bytes"] as Long }
            assertTrue(sizes.isNotEmpty() && sizes == sizes.sortedDescending(), "largest first: $sizes")
        } finally {
            admin.close()
        }
    }

    @Test
    fun topSqlFindsAStatementWithItsPlanAndBinds() {
        // 알아볼 수 있는 문장을 바인드 변수로 몇 번 실행해 통계에 남긴다 (별칭은 MySQL 다이제스트에도 남는다)
        val marker = "topsql_${System.nanoTime() % 100_000_000}"
        val sql = "SELECT COUNT(*) AS $marker FROM dept WHERE dept_name <> ? AND dept_id > ?"
        repeat(3) { session.execute(sql, 10, 0, listOf(Session.Bind("X", "VARCHAR", false), Session.Bind(0, "NUMERIC", false))) }
        val admin = connect(autoCommit = true, admin = true)
        try {
            // PostgreSQL은 별칭만 다른 문장을 같은 문장으로 묶고 처음 본 글을 남긴다: 별칭 대신 조건으로 찾는다
            val look = if (type == "postgres") "dept_name <> " else marker
            val found = admin.monitorTopSql(TopSql.Request(orderBy = "executions", contains = look))
            dump("monitorTopSql contains $look", found)
            assertEquals(true, found["available"], "$found")
            val mine = (found["statements"] as List<Map<String, Any?>>)
                .firstOrNull { (it["sql"] as String?)?.contains(look, ignoreCase = true) == true } ?: fail("$look not found: $found")
            assertTrue((mine["executions"] as Long) >= 3, "$mine")
            assertTrue((mine["elapsedMs"] as Double) >= 0.0, "$mine")
            val sqlId = mine["sqlId"] as String

            // 전체 순위: 경과 시간 큰 것부터, 몫은 0..1
            val top = admin.monitorTopSql(TopSql.Request(limit = 20))
            dump("monitorTopSql", top)
            val list = top["statements"] as List<Map<String, Any?>>
            assertTrue(list.isNotEmpty() && list.size <= 20)
            val elapsed = list.map { it["elapsedMs"] as Double }
            assertEquals(elapsed.sortedDescending(), elapsed)
            assertTrue(list.all { (it["share"] as Double?)?.let { s -> s in 0.0..1.0 } ?: true }, "shares")

            // SQL_ID로 찾기 (Oracle은 자식 커서마다)
            val byId = admin.monitorTopSql(TopSql.Request(sqlId = sqlId))
            dump("monitorTopSql sqlId $sqlId", byId)
            val rows = byId["statements"] as List<Map<String, Any?>>
            assertTrue(rows.isNotEmpty() && rows.all { it["sqlId"] == sqlId }, "$byId")
            if (oracle) assertNotNull(rows.first()["child"])

            // 계획
            when (type) {
                "oracle" -> {
                    val plan = admin.monitorSqlPlan(sqlId, null, null, null, null)
                    dump("monitorSqlPlan", plan["text"])
                    assertContains(plan["text"] as String, "Plan hash value")
                    assertEquals(true, plan["found"])
                    val gone = admin.monitorSqlPlan("0000000000000", null, null, null, null)
                    assertEquals(false, gone["found"])
                    // 계획 비교용 트리: 쿼리 탭의 예상 계획과 같은 컬럼·단계
                    val first = (plan["plans"] as List<Map<String, Any?>>).first()
                    assertEquals("Operation", (first["columns"] as List<*>).first(), "$first")
                    assertTrue((first["nodes"] as List<Map<String, Any?>>).any { (it["cells"] as List<*>).first() == "SELECT STATEMENT" }, "$first")

                    // 같은 SQL_ID에 계획이 둘: 인덱스 비용을 아주 싸게·비싸게 두고 실행하면 자식 커서가 따로 생기고 계획이 다르다
                    val twoPlans = "SELECT MAX(qty) AS plans_$marker FROM order_item WHERE product_id = 7"
                    try {
                        for (adjust in listOf(1, 10000)) {
                            session.execute("ALTER SESSION SET optimizer_index_cost_adj = $adjust", 0, 0)
                            session.execute(twoPlans, 10, 0)
                        }
                    } finally {
                        session.execute("ALTER SESSION SET optimizer_index_cost_adj = 100", 0, 0)
                    }
                    val twoId = (admin.monitorTopSql(TopSql.Request(contains = "plans_$marker"))["statements"] as List<Map<String, Any?>>)
                        .first()["sqlId"] as String
                    val both = admin.monitorSqlPlan(twoId, null, null, null, null)
                    dump("monitorSqlPlan two plans", both)
                    val trees = (both["plans"] as List<Map<String, Any?>>).map { p ->
                        (p["nodes"] as List<Map<String, Any?>>).joinToString(" / ") { n -> (n["cells"] as List<*>).take(2).joinToString(" ") }
                    }
                    assertEquals(2, trees.size, "$both")
                    assertTrue(trees.any { it.contains("ORDER_ITEM_PRODUCT_IX") } && trees.any { it.contains("TABLE ACCESS FULL") }, "$trees")
                }
                "postgres" -> {
                    val plan = admin.monitorSqlPlan(null, null, mine["sql"] as String, null, mine["database"] as String)
                    dump("monitorSqlPlan", plan["text"])
                    assertContains(plan["text"] as String, "Generic plan")
                    assertContains(plan["text"] as String, "dept")
                }
                "mysql" -> {
                    val plan = admin.monitorSqlPlan(null, null, mine["sample"] as String, mine["schema"] as String, null)
                    dump("monitorSqlPlan", plan["text"])
                    assertContains(plan["text"] as String, "dept")
                }
                else -> assertFailsWith<IllegalArgumentException> { admin.monitorSqlPlan(null, null, null, database, null) }
            }
            if (!oracle) {
                // EXPLAIN은 읽기 전용 트랜잭션에서 하고 되돌린다. 문장 둘은 받지 않는다
                val before = scalar("SELECT COUNT(*) FROM dept")
                val delete = admin.monitorSqlPlan(null, null, "DELETE FROM dept WHERE dept_id > 0", database, null)
                dump("monitorSqlPlan DELETE", delete["text"])
                assertEquals(before, scalar("SELECT COUNT(*) FROM dept"))
                assertFailsWith<IllegalArgumentException> { admin.monitorSqlPlan(null, null, "SELECT 1; DROP TABLE dept", database, null) }
                // PostgreSQL 표준 문자열의 \ 는 이스케이프가 아니라 ; 가 문자열 밖에 있다 (MySQL은 한 문자열이라 계획을 본다)
                if (type == "postgres") {
                    assertFailsWith<IllegalArgumentException> { admin.monitorSqlPlan(null, null, "SELECT 'a\\'; DROP TABLE dept; --'", database, null) }
                }
                assertFailsWith<IllegalArgumentException> { admin.monitorSqlPlan(null, null, "DROP TABLE dept", database, null) }
            }

            // Oracle: 그 SQL의 글과 바인드 값 (쿼리 탭에 넣는다)
            if (oracle) {
                val binds = admin.monitorSqlBinds(sqlId, null)
                dump("monitorSqlBinds", binds)
                assertEquals(true, binds["found"])
                assertContains(binds["sql"] as String, ":1")
                assertEquals(schema, binds["schema"])
                val values = binds["binds"] as List<Map<String, Any?>>
                assertEquals(listOf(":1", ":2"), values.map { it["name"] })
                assertEquals(listOf("X", "0"), values.map { it["value"] })
                assertTrue(values.all { it["known"] == true }, "$values")
            }
        } finally {
            admin.close()
        }
    }

    /** dev/seed/compare 의 스크립트를 문장으로 나눈다 (Oracle은 / 줄, PostgreSQL은 $$ 본문, MySQL은 DELIMITER) */
    private fun splitScript(text: String): List<String> {
        val out = ArrayList<String>()
        val current = StringBuilder()
        var delimiter = ";"
        var plsql = false
        val plsqlStart = Regex("^(CREATE\\s+(OR\\s+REPLACE\\s+)?(PROCEDURE|FUNCTION|PACKAGE|TRIGGER|TYPE)\\b|BEGIN\\b|DECLARE\\b)", RegexOption.IGNORE_CASE)
        for (raw in text.lines()) {
            val line = raw.trimEnd()
            val trimmed = line.trim()
            if (current.isEmpty() && (trimmed.isEmpty() || trimmed.startsWith("--"))) continue
            if (catalogs && trimmed.startsWith("DELIMITER ", ignoreCase = true)) {
                delimiter = trimmed.substring(10).trim()
                continue
            }
            if (oracle && trimmed == "/") {
                if (current.isNotBlank()) out.add(current.toString().trim())
                current.clear()
                plsql = false
                continue
            }
            if (oracle && current.isEmpty() && plsqlStart.containsMatchIn(trimmed)) plsql = true
            current.append(line).append('\n')
            val inDollar = type == "postgres" && Regex("\\$\\$").findAll(current).count() % 2 == 1
            if (!plsql && !inDollar && line.endsWith(delimiter)) {
                out.add(current.toString().trim().removeSuffix(delimiter).trim())
                current.clear()
            }
        }
        if (current.isNotBlank()) out.add(current.toString().trim())
        return out
    }

    /** 맞추는 스크립트의 문장 하나를 JDBC로 실행할 글로 (DELIMITER·/ 를 떼고, 주석만 있으면 null) */
    private fun executable(sql: String): String? {
        val text = sql.trim()
        if (text.lines().all { it.isBlank() || it.trim().startsWith("--") }) return null
        return when {
            text.startsWith("DELIMITER \$\$") -> text.removePrefix("DELIMITER \$\$").substringBeforeLast("\$\$\nDELIMITER ;").trim()
            text.endsWith("\n/") -> text.removeSuffix("/").trimEnd()
            else -> text.removeSuffix(";")
        }
    }

    @Test
    fun schemaCompareRoundTrip() {
        val repo = generateSequence(Paths.get(System.getProperty("user.dir")).toAbsolutePath()) { it.parent }
            .first { Files.isDirectory(it.resolve("dev").resolve("seed")) }
        val family = if (catalogs) "mysql" else type
        val admin = connect(autoCommit = true, admin = true)
        val source = connect(autoCommit = true, admin = true)
        val target = connect(autoCommit = true, admin = true)
        try {
            for (sql in splitScript(Files.readString(repo.resolve("dev/seed/compare/$family.sql")))) admin.execute(sql, 10, 0)
            val params = mapOf("sessionId" to source.id, "schema" to n("dbaro_cmp_src"), "targetSchema" to n("dbaro_cmp_dst"))
            val first = SchemaCompare.run(source, target, params)
            val objects = first["objects"] as List<Map<String, Any?>>
            dump("schemaCompare", objects.map { "${it["status"]} ${it["kind"]} ${it["name"]}" })
            for (o in objects) {
                for (c in o["changes"] as List<Map<String, Any?>>) {
                    dump("${o["kind"]} ${o["name"]}: ${c["what"]} ${c["name"]} ${c["change"]}", (c["statements"] as List<Map<String, Any?>>).joinToString("\n") { "[${it["phase"]}] ${it["sql"]}" } + (c["warning"]?.let { "\n-- WARNING: $it" } ?: ""))
                }
            }
            fun status(kind: String, name: String) = objects.singleOrNull { it["kind"] == kind && it["name"] == n(name) }?.get("status")

            assertEquals("same", status("TABLE", "dept"))
            assertEquals("different", status("TABLE", "emp"))
            assertEquals("sourceOnly", status("TABLE", "bonus"))
            assertEquals("targetOnly", status("TABLE", "legacy"))
            assertEquals("same", status("VIEW", "dept_v"))
            assertEquals("different", status("VIEW", "emp_v"))
            assertEquals("targetOnly", status("VIEW", "old_v"))
            assertEquals("sourceOnly", status("TRIGGER", "emp_trg"))
            if (type == "postgres") {
                assertEquals("different", status("FUNCTION", "emp_count(p_dept integer)"))
                assertEquals("sourceOnly", status("PROCEDURE", "raise_sal(IN p_pct numeric)"))
                assertEquals("sourceOnly", status("FUNCTION", "emp_touch()"))
                assertEquals("targetOnly", status("FUNCTION", "old_fn()"))
            } else {
                assertEquals("different", status("FUNCTION", "emp_count"))
                assertEquals("sourceOnly", status("PROCEDURE", "raise_sal"))
                assertEquals("targetOnly", status("FUNCTION", "old_fn"))
            }
            if (!catalogs) {
                assertEquals("sourceOnly", status("SEQUENCE", "seq_a"))
                assertEquals("different", status("SEQUENCE", "seq_b"))
                assertEquals("targetOnly", status("SEQUENCE", "seq_old"))
            }
            if (oracle) assertEquals("different", status("PACKAGE", "emp_api"))

            val emp = objects.single { it["kind"] == "TABLE" && it["name"] == n("emp") }
            val changes = (emp["changes"] as List<Map<String, Any?>>).map { "${it["what"]} ${it["name"]} ${it["change"]}" }.toSet()
            val expected = mutableSetOf(
                "column ${n("email")} add", "column ${n("ename")} modify", "column ${n("sal")} modify", "column ${n("old_flag")} drop",
                "unique ${n("emp_email_uk")} add", "index ${n("emp_ename_ix")} modify",
            )
            if (!catalogs) expected.add("comment ${n("ename")} modify") // MySQL은 MODIFY에 코멘트가 들어 있다
            if (type == "postgres") expected.add("dependents null modify") // emp_v가 ename을 쓴다
            assertEquals(expected, changes)

            // 모든 변경(DROP 포함)을 대상에 실행하고 다시 비교하면 모두 같아야 한다
            val statements = objects.flatMapIndexed { index, o ->
                (o["changes"] as List<Map<String, Any?>>).flatMap { c ->
                    (c["statements"] as List<Map<String, Any?>>).map { Triple(it["phase"] as Int, index, it["sql"] as String) }
                }
            }.sortedWith(compareBy({ it.first }, { it.second })).map { it.third }
            val script = first["prologue"] as List<String> + statements + first["epilogue"] as List<String>
            dump("sync script", script.joinToString("\n\n"))
            for (sql in script) {
                val text = executable(sql) ?: continue
                try {
                    target.execute(text, 10, 0)
                } catch (e: Exception) {
                    fail("$type: $text\n→ ${e.message}")
                }
            }
            val again = SchemaCompare.run(source, target, params)
            val left = (again["objects"] as List<Map<String, Any?>>).filter { it["status"] != "same" }
            dump("schemaCompare after sync", left.map { o ->
                "${o["status"]} ${o["kind"]} ${o["name"]}\n" + (o["changes"] as List<Map<String, Any?>>).joinToString("\n") { c ->
                    "  ${c["what"]} ${c["name"]} ${c["change"]}: ${c["source"]} / ${c["target"]}"
                } + "\n--- source\n${o["sourceDdl"]}\n--- target\n${o["targetDdl"]}"
            })
            assertTrue(left.isEmpty(), "$type: " + left.joinToString("; ") { o ->
                "${o["kind"]} ${o["name"]} ${o["status"]} " + (o["changes"] as List<Map<String, Any?>>).map { "${it["what"]} ${it["name"]} ${it["change"]}" }
            })
        } finally {
            target.close()
            source.close()
            admin.close()
        }
    }

    /** 데이터 비교 결과로 맞추는 스크립트를 앱과 같은 순서로: INSERT·UPDATE는 부모 테이블부터, DELETE는 자식부터 */
    private fun dataSyncScript(result: Map<String, Any?>): List<String> {
        val tables = (result["tables"] as List<Map<String, Any?>>).filter { it["rows"] != null }.sortedBy { it["order"] as Int }
        fun rows(table: Map<String, Any?>, change: String) =
            (table["rows"] as List<Map<String, Any?>>).filter { it["change"] == change }.map { it["sql"] as String }
        return result["prologue"] as List<String> +
            tables.flatMap { rows(it, "insert") } +
            tables.flatMap { rows(it, "update") } +
            tables.reversed().flatMap { rows(it, "delete") } +
            tables.filter { rows(it, "insert").isNotEmpty() }.flatMap { it["after"] as List<String> } +
            result["epilogue"] as List<String>
    }

    @Test
    fun dataCompareRoundTrip() {
        val repo = generateSequence(Paths.get(System.getProperty("user.dir")).toAbsolutePath()) { it.parent }
            .first { Files.isDirectory(it.resolve("dev").resolve("seed")) }
        val family = if (catalogs) "mysql" else type
        val admin = connect(autoCommit = true, admin = true)
        val source = connect(autoCommit = true, admin = true)
        val target = connect(autoCommit = true, admin = true)
        try {
            for (sql in splitScript(Files.readString(repo.resolve("dev/seed/compare/data-$family.sql")))) admin.execute(sql, 10, 0)
            val names = listOf("emp_role", "emp", "dept", "codes", "lobs", "same_t", "nokey_log", "only_src").map { n(it) }
            val params = mapOf("sessionId" to source.id, "schema" to n("dbaro_dc_src"), "targetSchema" to n("dbaro_dc_dst"), "tables" to names)
            val first = DataCompare.run(source, target, params)
            val tables = first["tables"] as List<Map<String, Any?>>
            fun summary(t: Map<String, Any?>) =
                "${t["status"]} ${t["name"]} +${t["sourceOnly"]} -${t["targetOnly"]} ~${t["different"]} =${t["same"]} ${t["message"] ?: ""}"
            dump("dataCompare", tables.map { summary(it) })
            fun table(name: String) = tables.single { it["name"] == n(name) }
            fun counts(name: String) = table(name).let { listOf(it["sourceOnly"], it["targetOnly"], it["different"]) }

            assertEquals(listOf(1L, 1L, 1L), counts("dept"), summary(table("dept")))
            assertEquals(listOf(1L, 1L, 3L), counts("emp"), summary(table("emp")))
            assertEquals(listOf(2L, 1L, 0L), counts("emp_role"), summary(table("emp_role")))
            assertEquals(listOf(2L, 1L, 1L), counts("codes"), summary(table("codes")))
            assertEquals(listOf(1L, 0L, 1L), counts("lobs"), summary(table("lobs")))
            assertEquals("same", table("same_t")["status"])
            // 키가 없으면 모든 컬럼으로: 같은 행이 여럿(dup 3 ↔ 2, gone 0 ↔ 2)이고 NULL이 있어도
            assertEquals(listOf(2L, 3L, 0L), counts("nokey_log"), summary(table("nokey_log")))
            assertEquals(4L, table("nokey_log")["same"])
            assertEquals(true, table("nokey_log")["matchAll"])
            assertEquals("targetMissing", table("only_src")["status"])
            val emp = table("emp")
            assertEquals(listOf(n("email")), emp["sourceOnlyColumns"])
            assertEquals(listOf(n("legacy")), emp["targetOnlyColumns"])
            assertEquals(listOf(mapOf("name" to n("bonus"), "reason" to "generated")), emp["skippedColumns"])
            // 부모 테이블이 먼저
            assertTrue((table("dept")["order"] as Int) < (emp["order"] as Int))
            assertTrue((emp["order"] as Int) < (table("emp_role")["order"] as Int))

            // 뺀 컬럼은 비교하지 않는다: emp 3번은 note만 다르다
            val excluded = DataCompare.run(source, target, params + ("excludeColumns" to listOf("NOTE")))
            val empExcluded = (excluded["tables"] as List<Map<String, Any?>>).single { it["name"] == n("emp") }
            assertEquals(2L, empExcluded["different"])
            assertEquals(listOf(n("note")), empExcluded["excludedColumns"])
            // 조건을 주면 두 쪽 모두 그 행만 읽는다: emp는 id 3까지 (2·3번이 다르다). 행 id는 firstId부터
            val filtered = DataCompare.run(source, target, params + ("conditions" to mapOf(n("emp") to "id <= 3 -- 1~3")) + ("firstId" to 1000L))
            val empFiltered = (filtered["tables"] as List<Map<String, Any?>>).single { it["name"] == n("emp") }
            assertEquals(listOf(0L, 0L, 2L), listOf(empFiltered["sourceOnly"], empFiltered["targetOnly"], empFiltered["different"]), summary(empFiltered))
            assertEquals("id <= 3 -- 1~3", empFiltered["where"])
            assertTrue((empFiltered["rows"] as List<Map<String, Any?>>).all { (it["id"] as Long) >= 1000L })
            // 차이를 다 담지 않아도 개수는 정확하다
            val limited = DataCompare.run(source, target, params + ("maxRows" to 1))
            val codesLimited = (limited["tables"] as List<Map<String, Any?>>).single { it["name"] == n("codes") }
            assertEquals(true, codesLimited["truncated"])
            assertEquals(1, (codesLimited["rows"] as List<*>).size)
            assertEquals(2L, codesLimited["sourceOnly"])

            val script = dataSyncScript(first)
            dump("data sync script", script.joinToString("\n"))
            for (sql in script) {
                val text = executable(sql) ?: continue
                try {
                    target.execute(text, 10, 0)
                } catch (e: Exception) {
                    fail("$type: ${text.take(300)}\n→ ${e.message}")
                }
            }
            val again = DataCompare.run(source, target, params)
            val left = (again["tables"] as List<Map<String, Any?>>).filter { it["status"] == "different" || it["status"] == "error" }
            dump("dataCompare after sync", left.map { t ->
                summary(t) + "\n" + (t["rows"] as List<Map<String, Any?>>? ?: emptyList()).joinToString("\n") { r ->
                    "  ${r["change"]} ${r["changed"]} ${r["source"]} / ${r["target"]}"
                }
            })
            assertTrue(left.isEmpty(), "$type: " + left.joinToString("; ") { summary(it) })
            // identity·serial 시퀀스가 넣은 값 뒤로 갔는지: 키 없이 넣어도 겹치지 않아야 한다
            if (type == "postgres") target.execute("INSERT INTO dbaro_dc_dst.emp (dept_id, ename) VALUES (10, 'next')", 10, 0)
        } finally {
            target.close()
            source.close()
            admin.close()
        }
    }

    @Test
    fun testDataFillsTablesWithRowsThatFitTheirKeys() {
        val s = connect(autoCommit = false)
        try {
            fun plan(table: String) = s.testDataPlan(schema, n(table), "ko")
            fun columns(plan: Map<String, Any?>) = plan["columns"] as List<Map<String, Any?>>
            fun col(plan: Map<String, Any?>, name: String) = columns(plan).firstOrNull { it["name"] == n(name) } ?: fail("$name: ${columns(plan)}")
            fun run(table: String, plan: Map<String, Any?>, mode: String, count: Int, seed: Long = 7, offset: Long = 0, total: Int = count) =
                s.testData(
                    mapOf(
                        "schema" to schema, "table" to n(table), "locale" to "ko", "columns" to columns(plan), "seed" to seed,
                        "mode" to mode, "count" to count, "offset" to offset, "total" to total,
                    ),
                )
            fun count(table: String) = num(s.execute("SELECT COUNT(*) FROM ${n(table)}", 10, 0).let { (it["rows"] as List<List<Any?>>)[0][0] }).toLong()

            val emp = plan("emp")
            dump("testDataPlan emp", columns(emp).map { "${it["name"]} ${it["type"]} ${it["key"]} → ${it["generator"]} ${it["options"]}" })
            assertEquals("sequence", col(emp, "emp_id")["generator"])
            assertEquals("51", col(emp, "emp_id")["options"])
            assertEquals("email", col(emp, "email")["generator"])
            assertEquals(true, col(emp, "email")["unique"])
            assertEquals("foreign", col(emp, "dept_id")["generator"])
            assertEquals("foreign", col(emp, "mgr_id")["generator"])
            assertEquals("name", col(emp, "emp_name")["generator"])
            assertEquals("number", col(emp, "salary")["generator"])
            assertEquals("date", col(emp, "hired_on")["generator"])
            val orders = plan("orders")
            assertEquals("list", col(orders, "status")["generator"])
            assertEquals(setOf("NEW", "DONE", "CANCEL"), (col(orders, "status")["options"] as String).split(",").map { it.trim() }.toSet())
            val items = plan("order_item")
            assertEquals("sequence", col(items, "line_no")["generator"], "a composite key with a column that is not a foreign key")
            val shipment = plan("shipment")
            assertEquals("foreign", col(shipment, "order_id")["generator"])

            // 미리보기는 넣을 행의 앞부분과 같다
            val preview = run("emp", emp, "preview", 5, total = 300)
            assertEquals(emptyList<Any>(), preview["errors"], preview.toString())
            dump("testData preview emp", preview["rows"])
            val names = (preview["rows"] as List<List<Any?>>).map { it[(preview["columns"] as List<*>).indexOf(n("emp_name"))] }
            val empBefore = count("emp")
            for (offset in listOf(0L, 200L)) {
                val inserted = run("emp", emp, "insert", if (offset == 0L) 200 else 100, offset = offset, total = 300)
                assertEquals(null, inserted["error"], inserted.toString())
            }
            assertEquals(empBefore + 300, count("emp"))
            val stored = (s.execute("SELECT ${n("emp_name")} FROM ${n("emp")} WHERE ${n("emp_id")} BETWEEN 51 AND 55 ORDER BY ${n("emp_id")}", 10, 0)["rows"]
                as List<List<Any?>>).map { it[0] }
            assertEquals(names, stored)
            assertEquals(300L, num(s.execute("SELECT COUNT(DISTINCT ${n("email")}) FROM ${n("emp")} WHERE ${n("emp_id")} > 50", 10, 0)
                .let { (it["rows"] as List<List<Any?>>)[0][0] }).toLong())

            for ((table, rows) in listOf("orders" to 400, "order_item" to 1000, "shipment" to 200)) {
                val p = plan(table)
                val before = count(table)
                val result = run(table, p, "insert", rows)
                assertEquals(null, result["error"], "$table: $result")
                assertEquals(before + rows, count(table), table)
            }

            // 여러 자료형: 미리보기에 오류가 없고 넣을 수 있다
            val types = plan("data_types")
            dump("testDataPlan data_types", columns(types).map { "${it["name"]} ${it["type"]} → ${it["generator"]} ${it["options"]} ${it["note"] ?: ""}" })
            val typePreview = run("data_types", types, "preview", 3)
            dump("testData preview data_types", typePreview)
            assertEquals(emptyList<Any>(), typePreview["errors"], typePreview.toString())
            val typed = run("data_types", types, "insert", 50)
            assertEquals(null, typed["error"], typed.toString())

            // 스크립트: 그대로 실행된다
            val dept = plan("dept")
            val script = run("dept", dept, "script", 3, seed = 11)
            val statements = script["statements"] as List<String>
            dump("testData script dept", statements)
            assertEquals(3, statements.size)
            assertEquals(3, s.executeBatch(statements, true)["executed"], statements.joinToString("\n"))

            // 설정이 틀리면 컬럼마다 알린다
            val broken = columns(emp).map { if (it["name"] == n("salary")) it + ("options" to "1..9999999999") else it }
            val wrong = s.testData(
                mapOf("schema" to schema, "table" to n("emp"), "locale" to "en", "columns" to broken, "seed" to 1L, "mode" to "preview", "count" to 2, "total" to 2),
            )
            assertEquals(n("salary"), ((wrong["errors"] as List<Map<String, Any?>>).single())["column"], wrong.toString())
        } finally {
            runCatching { s.rollback() }
            s.close()
        }
    }

    @Test
    fun usersAndPrivilegesWithGrantAndRevokeStatements() {
        val admin = connect(autoCommit = true, admin = true)
        val mysql = type == "mysql"
        val maria = type == "mariadb"
        val user = n("dbaro_priv_t")
        val role = n("dbaro_priv_r")
        val password = "Pw" + System.nanoTime() % 1_000_000 + "x"
        val emp = if (catalogs) "`$database`.emp" else "$schema.${n("emp")}"
        val dept = if (catalogs) "`$database`.dept" else "$schema.${n("dept")}"
        val account = if (catalogs) "'$user'@'%'" else user
        val roleName = if (mysql) "'$role'@'%'" else role
        fun run(sql: String) = admin.execute(sql, 10, 0)
        fun cleanup() {
            when {
                oracle -> listOf("DROP USER $user CASCADE", "DROP ROLE $role")
                catalogs -> listOf("DROP USER IF EXISTS $account", "DROP ROLE IF EXISTS $roleName")
                else -> listOf("DROP OWNED BY $user, $role", "DROP ROLE IF EXISTS $user", "DROP ROLE IF EXISTS $role")
            }.forEach { runCatching { run(it) } }
        }
        cleanup()
        try {
            when {
                oracle -> {
                    run("CREATE USER $user IDENTIFIED BY \"$password\" DEFAULT TABLESPACE USERS QUOTA 10M ON USERS")
                    run("CREATE ROLE $role")
                    run("GRANT CREATE SESSION TO $user")
                }
                catalogs -> {
                    run("CREATE USER $account IDENTIFIED BY '$password'")
                    run("CREATE ROLE $roleName")
                    run("GRANT PROCESS ON *.* TO $account")
                }
                else -> {
                    run("CREATE ROLE $user LOGIN CREATEDB PASSWORD '$password'")
                    run("CREATE ROLE $role")
                    run("GRANT USAGE ON SCHEMA $schema TO $user")
                }
            }
            run("GRANT $roleName TO $account WITH ADMIN OPTION")
            run("GRANT SELECT ON $emp TO $roleName")
            run("GRANT UPDATE (${n("salary")}) ON $emp TO $account")
            run("GRANT SELECT ON $dept TO $account WITH GRANT OPTION")

            // MySQL·MariaDB 앱 사용자는 mysql.user를 못 읽는다: 자기만
            val viewer = if (catalogs) admin else session
            if (catalogs) {
                val mine = session.users()
                assertEquals(false, mine["full"], mine.toString())
                assertEquals(1, (mine["principals"] as List<*>).size, mine.toString())
            }
            val list = viewer.users()
            val principals = list["principals"] as List<Map<String, Any?>>
            dump("users", principals.filter { it["system"] != true }.map { "${it["kind"]} ${it["name"]} ${it["status"] ?: ""} ${it["attributes"] ?: ""}" })
            val u = principals.firstOrNull { (if (catalogs) it["user"] else it["name"]) == user } ?: fail("$user: $principals")
            assertEquals("user", u["kind"])
            val r = principals.firstOrNull { (if (catalogs) it["user"] else it["name"]) == role } ?: fail("$role: $principals")
            assertEquals("role", r["kind"])

            val details = viewer.userDetails(user, if (catalogs) "%" else null, "user")
            dump("userDetails", details)
            val system = details["systemPrivileges"] as List<Map<String, Any?>>
            val expectedSystem = when {
                oracle -> "CREATE SESSION"
                catalogs -> "PROCESS"
                else -> "CREATEDB"
            }
            assertTrue(system.any { it["privilege"] == expectedSystem }, system.toString())
            val roles = details["roles"] as List<Map<String, Any?>>
            assertTrue(roles.any { it["role"].toString().startsWith(role) && it["admin"] == true }, roles.toString())
            val objects = details["objectPrivileges"] as List<Map<String, Any?>>
            val update = objects.firstOrNull { it["privilege"] == "UPDATE" && it["column"] == n("salary") } ?: fail(objects.toString())
            assertEquals("COLUMN", update["objectType"])
            val select = objects.firstOrNull { it["privilege"] == "SELECT" && it["object"] == n("dept") } ?: fail(objects.toString())
            assertEquals(true, select["grantable"])
            val script = details["script"] as String
            assertTrue(script.contains("CREATE USER") || script.contains("CREATE ROLE"), script)
            assertTrue(!script.contains(password), "the script must not show the password")
            assertTrue(script.contains("change_me"), script)
            if (oracle) assertTrue(script.contains("QUOTA 10M ON USERS"), script)

            val roleDetails = viewer.userDetails(role, if (mysql) "%" else if (maria) "" else null, "role")
            dump("userDetails role", roleDetails)
            val members = roleDetails["members"] as List<Map<String, Any?>>
            assertTrue(members.any { it["grantee"].toString().startsWith(user) }, members.toString())
            assertTrue((roleDetails["objectPrivileges"] as List<Map<String, Any?>>).any { it["privilege"] == "SELECT" && it["object"] == n("emp") }, roleDetails.toString())

            val grants = viewer.objectGrants(if (catalogs) database else schema, n("emp"))
            dump("objectGrants emp", grants)
            val onEmp = grants["grants"] as List<Map<String, Any?>>
            assertTrue(onEmp.any { it["grantee"].toString().startsWith(role) && it["privilege"] == "SELECT" }, onEmp.toString())
            assertTrue(onEmp.any { it["grantee"].toString().startsWith(user) && it["column"] == n("salary") }, onEmp.toString())

            // 만든 REVOKE·GRANT는 그대로 실행된다
            run(select["revoke"] as String)
            val after = (viewer.userDetails(user, if (catalogs) "%" else null, "user")["objectPrivileges"] as List<Map<String, Any?>>)
            assertTrue(after.none { it["privilege"] == "SELECT" && it["object"] == n("dept") }, after.toString())
            run(select["grant"] as String)
            run(update["revoke"] as String)
            for (row in system.filter { it["privilege"] == expectedSystem }) run(row["revoke"] as String)
        } finally {
            cleanup()
            admin.close()
        }
    }

    @Test
    @Suppress("UNCHECKED_CAST")
    fun routineSourceCanBeRunAgain() {
        // 고칠 소스: 그대로 다시 실행하면 같은 루틴을 바꿔 만든다
        val owner = if (catalogs) database else schema
        val source = session.objectSource(owner, n("raise_salary"), "PROCEDURE")
        dump("objectSource raise_salary", source)
        val script = source["script"] as String
        when (type) {
            "oracle" -> {
                assertTrue(script.startsWith("CREATE OR REPLACE PROCEDURE $schema.raise_salary", ignoreCase = true), script)
                session.execute(script.trimEnd().removeSuffix("/").trimEnd(), 10, 0)
            }
            "postgres" -> {
                assertContains(script, "CREATE OR REPLACE PROCEDURE public.raise_salary")
                session.execute(script, 10, 0)
            }
            else -> {
                val body = script.substringAfter("DELIMITER $$\n").substringBefore("$$\nDELIMITER ;")
                assertContains(body, "PROCEDURE `$database`.`raise_salary`")
                if (type == "mariadb") {
                    assertTrue(body.startsWith("CREATE OR REPLACE "), body)
                } else {
                    assertTrue(script.startsWith("DROP PROCEDURE IF EXISTS `$database`.`raise_salary`;"), script)
                    session.execute(script.substringBefore(";"), 10, 0)
                }
                session.execute(body, 10, 0)
            }
        }
        val again = session.objectSource(owner, n("raise_salary"), null)
        assertEquals(script, again["script"])
    }

    @Test
    @Suppress("UNCHECKED_CAST")
    fun searchSourceFindsLinesInRoutinesAndViews() {
        val owner = if (catalogs) database else schema
        val marker = "dbaro_srch_marker"
        val procedure = n("dbaro_srch_p")
        val view = n("dbaro_srch_v")
        val longView = n("dbaro_srch_long_v")
        val pkg = n("dbaro_srch_pkg")
        val table = n("dbaro_srch_t")
        val trigger = n("dbaro_srch_trg")
        val mview = n("dbaro_srch_mv")
        fun run(sql: String) = session.execute(sql, 10, 0)
        fun cleanup() {
            val drops = when (type) {
                "oracle" -> listOf("DROP PROCEDURE $procedure", "DROP VIEW $view", "DROP VIEW $longView", "DROP PACKAGE $pkg")
                "postgres" -> listOf("DROP PROCEDURE IF EXISTS $procedure", "DROP VIEW IF EXISTS $view", "DROP MATERIALIZED VIEW IF EXISTS $mview")
                else -> listOf("DROP PROCEDURE IF EXISTS $procedure", "DROP VIEW IF EXISTS $view", "DROP TABLE IF EXISTS $table")
            }
            drops.forEach { runCatching { run(it) } }
        }
        fun search(text: String, matchCase: Boolean = false, wholeWord: Boolean = false, schema: String? = owner,
                   types: Set<String> = SourceSearch.TYPES.toSet()): List<Map<String, Any?>> {
            val result = session.searchSource(SourceSearch.Request(text, schema, matchCase, wholeWord, types))
            dump("searchSource $text case=$matchCase word=$wholeWord schema=$schema", result)
            assertEquals(false, result["truncated"])
            return result["matches"] as List<Map<String, Any?>>
        }
        fun hits(matches: List<Map<String, Any?>>, name: String) =
            matches.filter { it["name"] == name }.map { (it["line"] as Number).toInt() }
        cleanup()
        try {
            // 4번 줄은 낱말 그대로, 5번 줄은 대소문자가 다르고 낱말이 더 길다 (MySQL은 BEGIN부터라 한 줄씩 앞)
            when (type) {
                "oracle" -> run("CREATE OR REPLACE PROCEDURE $procedure IS\n  v NUMBER;\nBEGIN\n  -- $marker here\n  v := 1; -- Dbaro_Srch_Marker2\nEND;")
                "postgres" -> run("CREATE OR REPLACE PROCEDURE $procedure() LANGUAGE plpgsql AS \$\$\nDECLARE v int;\nBEGIN\n  -- $marker here\n  v := 1; -- Dbaro_Srch_Marker2\nEND;\n\$\$")
                else -> run("CREATE PROCEDURE $procedure()\nBEGIN\n  DECLARE v INT;\n  -- $marker here\n  SET v = 1; -- Dbaro_Srch_Marker2\nEND")
            }
            run("CREATE VIEW $view AS SELECT 1 AS ${marker}_col" + if (oracle) " FROM dual" else "")
            val first = if (catalogs) 3 else 4

            val all = search(marker)
            assertEquals(listOf(first, first + 1), hits(all, procedure))
            val procedureHit = all.first { it["name"] == procedure }
            assertEquals(owner, procedureHit["schema"])
            assertEquals("PROCEDURE", procedureHit["type"])
            assertEquals("  -- $marker here", procedureHit["text"])
            assertEquals(6, procedureHit["column"])
            assertEquals(listOf("VIEW"), all.filter { it["name"] == view }.map { it["type"] })

            assertEquals(listOf(first), hits(search(marker, wholeWord = true), procedure))
            assertTrue(hits(search(marker, wholeWord = true), view).isEmpty())
            assertEquals(listOf(first + 1), hits(search("Dbaro_Srch_Marker", matchCase = true), procedure))
            assertTrue(search("NO_SUCH_${marker}_TEXT").isEmpty())

            // 종류 거르기, 모든 스키마
            val onlyProcedures = search(marker, schema = null, types = setOf("PROCEDURE"))
            assertEquals(listOf(first, first + 1), hits(onlyProcedures, procedure))
            assertTrue(onlyProcedures.all { it["type"] == "PROCEDURE" }, onlyProcedures.toString())

            // 찾은 뷰를 연다 (DDL 스크립트)
            val viewSource = session.objectSource(owner, view, "VIEW")
            assertContains(viewSource["script"] as String, "${marker}_col", ignoreCase = true)

            when (type) {
                "oracle" -> {
                    // 패키지 본문의 줄은 본문 안의 줄 (ALL_SOURCE.LINE)
                    run("CREATE OR REPLACE PACKAGE $pkg IS\n  PROCEDURE a;\nEND;")
                    run("CREATE OR REPLACE PACKAGE BODY $pkg IS\n  PROCEDURE a IS\n  BEGIN\n    NULL; -- $marker body\n  END;\nEND;")
                    // 4000바이트를 넘는 뷰는 TEXT_VC가 잘려 TEXT(LONG)로 찾는다
                    run("CREATE VIEW $longView AS SELECT " + (1..400).joinToString(", ") { "1 AS col_$it" } + ", 1 AS $marker FROM dual")
                    val more = search(marker, wholeWord = true)
                    assertEquals(listOf("PACKAGE BODY" to 4), more.filter { it["name"] == pkg }.map { it["type"] to (it["line"] as Number).toInt() })
                    assertEquals(1, more.count { it["name"] == longView }, more.toString())
                }
                "postgres" -> {
                    run("CREATE MATERIALIZED VIEW $mview AS SELECT 2 AS ${marker}_mv")
                    assertEquals(listOf("MATERIALIZED VIEW"), search("${marker}_mv").filter { it["name"] == mview }.map { it["type"] })
                    assertTrue(search("${marker}_mv", types = setOf("VIEW")).isEmpty())
                }
                else -> {
                    run("CREATE TABLE $table (id INT)")
                    // MySQL은 바이너리 로그가 켜져 있어 트리거를 만들려면 SUPER가 필요하다 (root로 만든다)
                    val createTrigger = "CREATE TRIGGER $database.$trigger BEFORE INSERT ON $database.$table FOR EACH ROW\nBEGIN\n  -- $marker trg\n  SET NEW.id = NEW.id;\nEND"
                    if (type == "mysql") connect(autoCommit = true, admin = true).use { it.execute(createTrigger, 10, 0) } else run(createTrigger)
                    assertEquals(listOf("TRIGGER" to 2), search(marker, wholeWord = true).filter { it["name"] == trigger }
                        .map { it["type"] to (it["line"] as Number).toInt() })
                }
            }
        } finally {
            cleanup()
        }
    }

    @Test
    @Suppress("UNCHECKED_CAST")
    fun plsqlCompileErrorsInvalidObjectsAndRecompile() {
        assumeTrue(oracle, "Oracle only")
        val procedure = "DBARO_PLSQL_P"
        val pkg = "DBARO_PLSQL_PKG"
        val trigger = "DBARO_PLSQL_TRG"
        val table = "DBARO_PLSQL_T"
        val helper = "DBARO_PLSQL_NOPE"
        fun run(sql: String) = session.execute(sql, 10, 0)
        fun cleanup() = listOf(
            "DROP PROCEDURE $procedure", "DROP PACKAGE $pkg", "DROP TABLE $table PURGE", "DROP FUNCTION $helper",
        ).forEach { runCatching { run(it) } }
        fun compiled(result: Map<String, Any?>) = assertNotNull(result["compiled"] as Map<String, Any?>?, result.toString())
        fun errors(info: Map<String, Any?>) = info["errors"] as List<Map<String, Any?>>
        cleanup()
        try {
            // 컴파일 오류: 1번 줄은 PROCEDURE가 있는 줄, 오류마다 문장 안 위치
            val broken = "CREATE OR REPLACE\n  PROCEDURE $procedure(a NUMBER) IS\n  v NUMBER;\nBEGIN\n  v := no_such_thing;\nEND;"
            val result = run(broken)
            dump("create procedure with errors", result)
            val info = compiled(result)
            assertEquals("INVALID", info["status"])
            assertEquals(listOf(schema, procedure, "PROCEDURE"), listOf(info["schema"], info["name"], info["type"]))
            val pls201 = errors(info).first { (it["text"] as String).startsWith("PLS-00201") }
            assertEquals(4L, pls201["line"])
            assertTrue(broken.substring(pls201["offset"] as Int).startsWith("no_such_thing"), pls201.toString())

            val fixed = compiled(run(broken.replace("no_such_thing", "a")))
            assertEquals("VALID", fixed["status"])
            assertTrue(errors(fixed).isEmpty(), fixed.toString())
            assertNull(run("SELECT 1 FROM dual")["compiled"])

            // 트리거: 머리를 빼고 DECLARE가 1번 줄
            run("CREATE TABLE $table (id NUMBER)")
            val triggerSql = "CREATE OR REPLACE TRIGGER $trigger\nBEFORE INSERT ON $table\nFOR EACH ROW\nWHEN (NEW.id > 0)\n" +
                "DECLARE\n  v NUMBER;\nBEGIN\n  v := $helper;\nEND;"
            val triggerInfo = compiled(run(triggerSql))
            dump("create trigger with errors", triggerInfo)
            assertEquals("INVALID", triggerInfo["status"])
            val triggerError = errors(triggerInfo).first { (it["text"] as String).startsWith("PLS-00201") }
            assertTrue(triggerSql.substring(triggerError["offset"] as Int).startsWith(helper), triggerError.toString())

            // 패키지 본문만 오류
            assertEquals("VALID", compiled(run("CREATE OR REPLACE PACKAGE $pkg IS\n  PROCEDURE a;\nEND;"))["status"])
            val bodySql = "CREATE OR REPLACE PACKAGE BODY $pkg IS\n  PROCEDURE a IS\n  BEGIN\n    x := 1;\n  END;\nEND;"
            val bodyInfo = compiled(run(bodySql))
            assertEquals("PACKAGE BODY", bodyInfo["type"])
            val bodyError = errors(bodyInfo).first()
            assertTrue(bodySql.substring(bodyError["offset"] as Int).startsWith("x := 1"), bodyError.toString())

            // ALTER ... COMPILE도 오류를 준다 (문장 안 위치는 없다)
            val alter = compiled(run("ALTER PACKAGE $pkg COMPILE BODY"))
            assertEquals("INVALID", alter["status"])
            assertTrue(errors(alter).isNotEmpty() && errors(alter).none { it.containsKey("offset") }, alter.toString())

            // INVALID 객체 목록 (이 스키마, 모든 스키마)
            for (target in listOf(schema, null)) {
                val invalid = session.invalidObjects(target)["objects"] as List<Map<String, Any?>>
                dump("invalidObjects $target", invalid)
                assertTrue(invalid.any { it["name"] == pkg && it["type"] == "PACKAGE BODY" && (it["errors"] as Int) > 0 }, invalid.toString())
                assertTrue(invalid.any { it["name"] == trigger && it["type"] == "TRIGGER" }, invalid.toString())
                assertTrue(invalid.none { it["name"] == procedure }, invalid.toString())
            }
            assertTrue((session.compileErrors(schema, pkg, emptyList())["errors"] as List<*>).isNotEmpty())

            // 탐색기 목록: 패키지·트리거가 보이고 INVALID 표시
            val objects = session.objects(schema)["objects"] as List<Map<String, Any?>>
            assertTrue(objects.any { it["name"] == pkg && it["type"] == "PACKAGE" && it["invalid"] == true }, objects.toString())
            assertTrue(objects.any { it["name"] == trigger && it["type"] == "TRIGGER" && it["invalid"] == true })
            assertTrue(objects.any { it["name"] == procedure && it["type"] == "PROCEDURE" && it["invalid"] == null })

            // 기댄 함수를 만들고 다시 컴파일하면 VALID
            run("CREATE OR REPLACE FUNCTION $helper RETURN NUMBER IS BEGIN RETURN 1; END;")
            val recompiled = session.compileObject(schema, trigger, "TRIGGER")
            dump("compileObject trigger", recompiled)
            assertEquals("VALID", recompiled["status"])
            assertEquals("ALTER TRIGGER \"$schema\".\"$trigger\" COMPILE", recompiled["sql"])
            val stillBroken = session.compileObject(schema, pkg, "PACKAGE")
            assertEquals("INVALID", stillBroken["status"])
            assertTrue(errors(stillBroken).isNotEmpty())

            // 고칠 소스: 패키지는 명세와 본문, 꺼 둔 트리거는 다시 끄는 문장까지
            run("ALTER TRIGGER $trigger DISABLE")
            val pkgSource = session.objectSource(schema, pkg, "PACKAGE BODY")["script"] as String
            dump("objectSource package", pkgSource)
            assertTrue(pkgSource.startsWith("CREATE OR REPLACE PACKAGE $schema.$pkg"), pkgSource)
            assertContains(pkgSource, "\n/\n\nCREATE OR REPLACE PACKAGE BODY $schema.$pkg")
            val triggerSource = session.objectSource(schema, trigger, "TRIGGER")["script"] as String
            dump("objectSource trigger", triggerSource)
            assertTrue(triggerSource.startsWith("CREATE OR REPLACE TRIGGER $schema.$trigger"), triggerSource)
            assertTrue(triggerSource.trimEnd().endsWith("ALTER TRIGGER $schema.$trigger DISABLE;"), triggerSource)
            // 그 소스를 실행하면 그대로 다시 만들어진다
            val again = compiled(run(triggerSource.substringBefore("\n/\n")))
            assertEquals("VALID", again["status"])
        } finally {
            cleanup()
        }
    }

    @Test
    fun serverOutputAndErrors() {
        if (oracle) {
            val result = session.execute("BEGIN DBMS_OUTPUT.PUT_LINE('안녕 DBaro'); END;", 10, 0)
            assertEquals(listOf("안녕 DBaro"), result["output"])
        }
        val error = assertFailsWith<java.sql.SQLException> { session.execute("SELECT no_such_column FROM emp", 10, 0) }
        dump("error", error.toString())
    }

    // 파라미터: 서버 설정값, 기본값인지, 바꾸면 언제 적용되나
    @Test
    fun parametersShowServerSettings() {
        val result = session.parameters()
        dump("parameters (${(result["parameters"] as List<*>).size}) source=${result["source"]} notes=${result["notes"]}", (result["parameters"] as List<*>).take(5))
        val list = result["parameters"] as List<Map<String, Any?>>
        assertTrue(list.size > 100, "parameters: ${list.size}")
        assertEquals(list.size, list.map { it["name"] }.toSet().size, "names are unique")
        val byName = list.associateBy { it["name"] as String }
        when (type) {
            "oracle" -> {
                assertEquals("V\$SYSTEM_PARAMETER", result["source"])
                val cursors = byName.getValue("open_cursors")
                assertEquals("300", cursors["value"])
                assertEquals(false, cursors["isDefault"])
                assertEquals("immediate", cursors["changeable"])
                assertEquals("integer", cursors["kind"])
                assertEquals("50", cursors["defaultValue"])
                assertEquals("restart", byName.getValue("db_block_size")["changeable"])
                // 세션에서는 바꿀 수 있어도 서버 전체로는 SPFILE + 다시 시작
                assertEquals("restart", byName.getValue("nls_date_format")["changeable"])
                assertEquals("string", byName.getValue("db_name")["kind"])
            }
            "postgres" -> {
                val work = byName.getValue("work_mem")
                assertEquals("4MB", work["value"])
                assertEquals("4MB", work["defaultValue"])
                assertEquals(true, work["isDefault"])
                assertEquals("session", work["changeable"])
                assertEquals("kB", work["unit"])
                assertEquals("128MB", byName.getValue("shared_buffers")["value"])
                assertEquals("restart", byName.getValue("shared_buffers")["changeable"])
                assertEquals("reload", byName.getValue("autovacuum_naptime")["changeable"])
                assertTrue((work["description"] as String).isNotEmpty())
            }
            else -> {
                val connections = byName.getValue("max_connections")
                assertEquals("151", connections["value"])
                assertEquals(true, connections["isDefault"])
                assertEquals("integer", connections["kind"])
                assertEquals("boolean", byName.getValue("autocommit")["kind"])
                if (type == "mariadb") {
                    assertEquals("151", connections["defaultValue"])
                    assertEquals("restart", byName.getValue("innodb_page_size")["changeable"])
                    assertTrue((connections["description"] as String).isNotEmpty())
                }
            }
        }
    }

    // 통계 정보: 모은 때·행 수, 한 번도 모으지 않은 테이블은 오래됨, 인덱스·컬럼 통계
    @Test
    fun statisticsShowTablesIndexesAndColumns() {
        val owner = if (catalogs) database else schema
        val table = n("dbaro_stat_t")
        val fresh = n("dbaro_stat_new")
        fun run(sql: String) = session.execute(sql, 10, 0)
        fun cleanup() = listOf(table, fresh).forEach { runCatching { run(if (oracle) "DROP TABLE $it PURGE" else "DROP TABLE IF EXISTS $it") } }
        cleanup()
        try {
            val number = if (oracle) "NUMBER" else "INT"
            val text = if (oracle) "VARCHAR2(20)" else "VARCHAR(20)"
            run("CREATE TABLE $table (id $number NOT NULL, grp $number, name $text, CONSTRAINT ${n("dbaro_stat_pk")} PRIMARY KEY (id))")
            run("CREATE INDEX ${n("dbaro_stat_grp")} ON $table (grp)")
            run("CREATE TABLE $fresh (id $number)")
            val rows = when (type) {
                "oracle" -> "SELECT LEVEL, MOD(LEVEL, 10), 'n' || LEVEL FROM dual CONNECT BY LEVEL <= 100"
                "postgres" -> "SELECT g, g % 10, 'n' || g FROM generate_series(1, 100) g"
                else -> "WITH RECURSIVE s(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM s WHERE i < 100) SELECT i, i % 10, CONCAT('n', i) FROM s"
            }
            run("INSERT INTO $table (id, grp, name) $rows")
            run("INSERT INTO $fresh (id) VALUES (1)")
            when (type) {
                "oracle" -> run("BEGIN DBMS_STATS.GATHER_TABLE_STATS(ownname => '$owner', tabname => '$table', cascade => TRUE); END;")
                "postgres" -> run("ANALYZE $table")
                else -> query("ANALYZE TABLE $table")
            }

            val result = session.statsTables(owner)
            val tables = (result["tables"] as List<Map<String, Any?>>).associateBy { it["name"] }
            dump("statsTables notes=${result["notes"]}", listOf(tables[table], tables[fresh]))
            val t = tables.getValue(table)
            assertEquals(false, t["stale"], t.toString())
            if (type == "mysql" || type == "mariadb") {
                assertTrue((t["rows"] as Number).toLong() > 0, t.toString())
            } else {
                assertEquals(100L, (t["rows"] as Number).toLong())
                assertTrue(t["lastAnalyzed"] != null, t.toString())
                // 한 번도 모으지 않았다 (Oracle은 일반 INSERT로 통계를 만들지 않고, PostgreSQL autovacuum은 1분 뒤에야 본다)
                val f = tables.getValue(fresh)
                assertEquals(true, f["stale"], f.toString())
                assertEquals("never", f["staleReason"])
            }

            val details = session.statsDetails(owner, table)
            dump("statsDetails notes=${details["notes"]}", details)
            val indexes = (details["indexes"] as List<Map<String, Any?>>).associateBy { it["name"] }
            val pk = indexes[n("dbaro_stat_pk")] ?: indexes["PRIMARY"] ?: indexes["dbaro_stat_pk"]
            assertTrue(pk != null && pk["unique"] == true, indexes.keys.toString())
            val grp = indexes.getValue(n("dbaro_stat_grp"))
            if (oracle) assertEquals(10L, (grp["distinctKeys"] as Number).toLong())
            if (catalogs) assertEquals("grp", grp["columns"])
            val columns = (details["columns"] as List<Map<String, Any?>>).associateBy { it["name"] }
            assertEquals(listOf(n("id"), n("grp"), n("name")), columns.keys.toList())
            if (!catalogs) {
                assertEquals(100L, (columns.getValue(n("id"))["distinct"] as Number).toLong())
                assertEquals(10L, (columns.getValue(n("grp"))["distinct"] as Number).toLong())
            }
        } finally {
            cleanup()
        }
    }

    // 작업: 목록, 다음 실행, 마지막 결과와 실행 기록
    @Test
    fun jobsShowScheduleNextRunAndHistory() {
        fun run(sql: String) = session.execute(sql, 10, 0)
        when (type) {
            "oracle" -> {
                fun drop() = listOf("DBARO_JOB_OK", "DBARO_JOB_BAD").forEach {
                    runCatching { run("BEGIN DBMS_SCHEDULER.DROP_JOB('$it', force => TRUE); END;") }
                }
                drop()
                try {
                    run("BEGIN DBMS_SCHEDULER.CREATE_JOB(job_name => 'DBARO_JOB_OK', job_type => 'PLSQL_BLOCK', job_action => 'BEGIN NULL; END;', " +
                        "repeat_interval => 'FREQ=DAILY;BYHOUR=3;BYMINUTE=0;BYSECOND=0', enabled => TRUE, comments => 'dbaro test'); END;")
                    run("BEGIN DBMS_SCHEDULER.CREATE_JOB(job_name => 'DBARO_JOB_BAD', job_type => 'PLSQL_BLOCK', " +
                        "job_action => 'BEGIN RAISE_APPLICATION_ERROR(-20123, ''dbaro job failed''); END;', enabled => FALSE); END;")
                    run("BEGIN DBMS_SCHEDULER.RUN_JOB('DBARO_JOB_OK', use_current_session => TRUE); END;")
                    runCatching { run("BEGIN DBMS_SCHEDULER.RUN_JOB('DBARO_JOB_BAD', use_current_session => TRUE); END;") }
                    val result = session.jobs(false)
                    val jobs = (result["jobs"] as List<Map<String, Any?>>).filter { it["owner"] == schema }.associateBy { it["name"] }
                    dump("jobs notes=${result["notes"]}", jobs.values)
                    val ok = jobs.getValue("DBARO_JOB_OK")
                    assertEquals("scheduler", ok["kind"])
                    assertEquals(true, ok["enabled"])
                    assertEquals("SCHEDULED", ok["state"])
                    assertTrue((ok["nextRun"] as String).endsWith(":00:00"), ok.toString())
                    assertEquals("succeeded", ok["lastStatus"])
                    assertEquals("dbaro test", ok["comments"])
                    assertContains(ok["schedule"] as String, "FREQ=DAILY")
                    val bad = jobs.getValue("DBARO_JOB_BAD")
                    assertEquals(false, bad["enabled"])
                    assertEquals(null, bad["nextRun"])
                    assertEquals("failed", bad["lastStatus"])
                    assertContains(bad["lastError"] as String, "ORA-20123")
                    assertTrue((session.jobs(false)["jobs"] as List<Map<String, Any?>>).none { it["owner"] == "SYS" })
                    assertTrue((session.jobs(true)["jobs"] as List<Map<String, Any?>>).any { it["owner"] == "SYS" })

                    val runs = session.jobRuns("scheduler", "$schema.DBARO_JOB_BAD", 10)["runs"] as List<Map<String, Any?>>
                    dump("jobRuns", runs)
                    assertEquals("failed", runs.first()["status"])
                    assertEquals("ORA-20123", runs.first()["error"])
                    assertContains(runs.first()["message"] as String, "dbaro job failed")
                } finally {
                    drop()
                }
            }
            "postgres" -> {
                // pg_cron이 없는 개발 DB: 같은 모양의 표로 (cron.job, cron.job_run_details)
                run("DROP SCHEMA IF EXISTS cron CASCADE")
                try {
                    run("CREATE SCHEMA cron")
                    run("CREATE TABLE cron.job (jobid bigint PRIMARY KEY, schedule text, command text, nodename text, nodeport int, database text, username text, active boolean, jobname text)")
                    run("CREATE TABLE cron.job_run_details (jobid bigint, runid bigint, job_pid int, database text, username text, command text, status text, return_message text, start_time timestamptz, end_time timestamptz)")
                    run("INSERT INTO cron.job VALUES (1, '0 3 * * *', 'VACUUM', 'localhost', 5432, 'dbaro', 'dbaro', true, 'nightly'), (2, '*/5 * * * *', 'SELECT 1', 'localhost', 5432, 'dbaro', 'dbaro', false, NULL)")
                    run("INSERT INTO cron.job_run_details VALUES (1, 1, 10, 'dbaro', 'dbaro', 'VACUUM', 'succeeded', 'VACUUM', now() - interval '2 day', now() - interval '2 day' + interval '3 second'), " +
                        "(1, 2, 11, 'dbaro', 'dbaro', 'VACUUM', 'failed', 'ERROR: canceling statement', now() - interval '1 day', now() - interval '1 day' + interval '1 second')")
                    val result = session.jobs(false)
                    val jobs = (result["jobs"] as List<Map<String, Any?>>).associateBy { it["id"] }
                    dump("jobs notes=${result["notes"]}", jobs.values)
                    val nightly = jobs.getValue("1")
                    assertEquals("pg_cron", nightly["kind"])
                    assertEquals("nightly", nightly["name"])
                    assertEquals("failed", nightly["lastStatus"])
                    assertEquals("ERROR: canceling statement", nightly["lastError"])
                    assertEquals(2L, nightly["runs"])
                    assertEquals(1L, nightly["failures"])
                    assertEquals(1.0, nightly["lastDuration"])
                    assertTrue((nightly["nextRun"] as String).endsWith(":00:00"), nightly.toString())
                    val off = jobs.getValue("2")
                    assertEquals("2", off["name"])
                    assertEquals(false, off["enabled"])
                    assertEquals(null, off["nextRun"])
                    val runs = session.jobRuns("pg_cron", "1", 10)["runs"] as List<Map<String, Any?>>
                    assertEquals(listOf("failed", "succeeded"), runs.map { it["status"] })
                } finally {
                    run("DROP SCHEMA IF EXISTS cron CASCADE")
                }
                assertContains((session.jobs(false)["notes"] as List<*>).joinToString(), "pg_cron")
            }
            else -> {
                run("DROP EVENT IF EXISTS dbaro_job_ev")
                run("DROP EVENT IF EXISTS dbaro_job_ev2")
                try {
                    run("CREATE EVENT dbaro_job_ev ON SCHEDULE EVERY 1 DAY STARTS '2026-01-01 03:00:00' ON COMPLETION PRESERVE DO SELECT 1")
                    run("CREATE EVENT dbaro_job_ev2 ON SCHEDULE AT '2030-01-01 00:00:00' ON COMPLETION PRESERVE DISABLE COMMENT 'later' DO SELECT 2")
                    val result = session.jobs(false)
                    val jobs = (result["jobs"] as List<Map<String, Any?>>).filter { it["owner"] == database }.associateBy { it["name"] }
                    dump("jobs notes=${result["notes"]}", jobs.values)
                    val ev = jobs.getValue("dbaro_job_ev")
                    assertEquals("event", ev["kind"])
                    assertEquals(true, ev["enabled"])
                    assertEquals("EVERY 1 DAY STARTS 2026-01-01 03:00:00", ev["schedule"])
                    assertTrue((ev["nextRun"] as String).endsWith(" 03:00:00"), ev.toString())
                    assertEquals("SELECT 1", ev["action"])
                    val ev2 = jobs.getValue("dbaro_job_ev2")
                    assertEquals(false, ev2["enabled"])
                    assertEquals(null, ev2["nextRun"])
                    assertEquals("AT 2030-01-01 00:00:00", ev2["schedule"])
                    assertEquals("later", ev2["comments"])
                    val runs = session.jobRuns("event", "$database.dbaro_job_ev", 10)
                    assertTrue((runs["runs"] as List<*>).isEmpty())
                    assertContains((runs["notes"] as List<*>).joinToString(), "no run history")
                } finally {
                    run("DROP EVENT IF EXISTS dbaro_job_ev")
                    run("DROP EVENT IF EXISTS dbaro_job_ev2")
                }
            }
        }
    }

    // DB 점검: 일부러 만든 문제를 찾고, 고치는 문장을 실행하면 사라진다
    @Test
    fun healthCheckFindsProblemsAndTheFixesWork() {
        fun run(sql: String) = session.execute(sql, 10, 0)
        val number = if (oracle) "NUMBER" else "INT"
        val parent = n("dbaro_hc_parent")
        val child = n("dbaro_hc_child")
        val nopk = n("dbaro_hc_nopk")
        fun cleanup() {
            val drops = when (type) {
                "oracle" -> listOf(
                    "DROP TABLE DBARO_HC_CHILD PURGE", "DROP TABLE DBARO_HC_PARENT PURGE", "DROP TABLE DBARO_HC_NOPK PURGE",
                    "DROP SEQUENCE DBARO_HC_SEQ", "DROP PROCEDURE DBARO_HC_BAD",
                )
                "postgres" -> listOf(
                    "DROP TABLE IF EXISTS dbaro_hc_child", "DROP TABLE IF EXISTS dbaro_hc_parent", "DROP TABLE IF EXISTS dbaro_hc_nopk",
                    "DROP TABLE IF EXISTS dbaro_hc_ser", "DROP TABLE IF EXISTS dbaro_hc_dead", "DROP TABLE IF EXISTS dbaro_hc_dup",
                )
                else -> listOf(
                    "DROP TABLE IF EXISTS dbaro_hc_child", "DROP TABLE IF EXISTS dbaro_hc_parent", "DROP TABLE IF EXISTS dbaro_hc_nopk",
                    "DROP TABLE IF EXISTS dbaro_hc_ai",
                )
            }
            drops.forEach { runCatching { run(it) } }
            if (type == "postgres") runCatching { query("SELECT pg_drop_replication_slot('dbaro_hc_slot')") }
        }
        cleanup()
        try {
            run("CREATE TABLE $parent (id $number PRIMARY KEY)")
            run(
                "CREATE TABLE $child (id $number PRIMARY KEY, parent_id $number, grp $number, " +
                    "CONSTRAINT ${n("dbaro_hc_child_fk")} FOREIGN KEY (parent_id) REFERENCES $parent (id))",
            )
            run("CREATE INDEX ${n("dbaro_hc_grp")} ON $child (grp)")
            run("CREATE INDEX ${n("dbaro_hc_grp2")} ON $child (grp, id)")
            run("CREATE TABLE $nopk (a $number)")
            run("INSERT INTO $nopk (a) VALUES (1)")
            when (type) {
                "oracle" -> {
                    run("ALTER TABLE DBARO_HC_CHILD ADD CONSTRAINT DBARO_HC_CHK CHECK (grp >= 0) DISABLE")
                    run("CREATE SEQUENCE DBARO_HC_SEQ START WITH 96 MAXVALUE 100 NOCACHE")
                    runCatching { run("CREATE OR REPLACE PROCEDURE DBARO_HC_BAD IS BEGIN dbaro_no_such_proc; END;") }
                    run("CREATE INDEX DBARO_HC_NOPK_A ON DBARO_HC_NOPK (a)")
                    run("ALTER INDEX DBARO_HC_NOPK_A UNUSABLE")
                }
                "postgres" -> {
                    run("ALTER TABLE dbaro_hc_child ADD CONSTRAINT dbaro_hc_chk CHECK (grp >= 0) NOT VALID")
                    run("CREATE TABLE dbaro_hc_ser (id serial PRIMARY KEY)")
                    query("SELECT setval('dbaro_hc_ser_id_seq', 1800000000)")
                    // CONCURRENTLY로 만들다 실패한 유니크 인덱스는 INVALID로 남는다
                    run("CREATE TABLE dbaro_hc_dup (a int)")
                    run("INSERT INTO dbaro_hc_dup VALUES (1), (1)")
                    runCatching { run("CREATE UNIQUE INDEX CONCURRENTLY dbaro_hc_bad_ux ON dbaro_hc_dup (a)") }
                    run("CREATE TABLE dbaro_hc_dead (id int) WITH (autovacuum_enabled = false)")
                    run("INSERT INTO dbaro_hc_dead SELECT g FROM generate_series(1, 2000) g")
                    run("DELETE FROM dbaro_hc_dead WHERE id > 500")
                    // 쓰지 않는 복제 슬롯 (WAL을 붙잡는다)
                    query("SELECT pg_create_physical_replication_slot('dbaro_hc_slot', true)")
                    Thread.sleep(2500) // 지운 행 수는 세션이 쉬는 동안 1초쯤 뒤에 모인다
                }
                "mysql" -> run("ALTER TABLE dbaro_hc_child ADD CONSTRAINT dbaro_hc_chk CHECK (grp >= 0) NOT ENFORCED")
            }
            if (catalogs) run("CREATE TABLE dbaro_hc_ai (id SMALLINT AUTO_INCREMENT PRIMARY KEY) AUTO_INCREMENT = 32000")

            fun check(): Map<String, Map<String, Any?>> =
                (session.healthCheck(schema, null)["checks"] as List<Map<String, Any?>>).associateBy { it["id"] as String }
            fun items(checks: Map<String, Map<String, Any?>>, id: String) = checks.getValue(id)["items"] as List<Map<String, Any?>>
            fun find(checks: Map<String, Map<String, Any?>>, id: String, obj: String, name: String? = null) =
                items(checks, id).firstOrNull { it["object"] == obj && (name == null || it["name"] == name) }
            fun apply(item: Map<String, Any?>?) {
                val fix = item?.get("fix") as String? ?: error("no fix: $item")
                if (fix.startsWith("BEGIN")) run(fix.removeSuffix("/").trim())
                else fix.split(";").map { it.trim() }.filter { it.isNotEmpty() }.forEach { run(it) }
            }

            val checks = check()
            dump("healthCheck", checks.values.map { c -> c - "items" + ("count" to (c["items"] as List<*>).size) })
            checks.values.forEach { assertEquals(null, it["error"], "${it["id"]}: ${it["error"]}") }
            assertEquals(dbaro.engine.exec.HealthCheck.CHECKS, checks.keys.toList())

            // 인덱스 없는 외래 키 (InnoDB는 스스로 만든다)
            val fk = find(checks, "fk_without_index", child, n("dbaro_hc_child_fk"))
            if (catalogs) {
                assertEquals(false, checks.getValue("fk_without_index")["applicable"])
            } else {
                assertTrue(fk != null, items(checks, "fk_without_index").toString())
                assertEquals("warning", fk["severity"])
                assertEquals(n("parent_id"), fk["columns"])
                assertEquals(parent, fk["related"])
            }
            // 기본 키 없는 테이블
            val noKey = find(checks, "no_primary_key", nopk)
            assertTrue(noKey != null && noKey["reason"] == "no_key", items(checks, "no_primary_key").toString())
            // 다른 인덱스의 앞 컬럼과 같은 인덱스
            val dup = find(checks, "duplicate_index", child, n("dbaro_hc_grp"))
            assertTrue(dup != null, items(checks, "duplicate_index").toString())
            assertEquals(n("dbaro_hc_grp2"), dup["related"])
            assertEquals("prefix", dup["reason"])
            assertEquals(null, find(checks, "duplicate_index", child, n("dbaro_hc_grp2")))
            // 한도에 가까운 시퀀스·AUTO_INCREMENT
            val seq = when (type) {
                "oracle" -> find(checks, "sequence_limit", "DBARO_HC_SEQ")
                "postgres" -> find(checks, "sequence_limit", "dbaro_hc_ser_id_seq")
                else -> find(checks, "sequence_limit", "dbaro_hc_ai", "id")
            }
            assertTrue(seq != null, items(checks, "sequence_limit").toString())
            if (type == "postgres") {
                assertEquals("warning", seq["severity"])
                assertEquals("dbaro_hc_ser.id", seq["related"])
            } else {
                assertEquals("error", seq["severity"])
            }
            // 꺼 둔·검증하지 않은 제약 (MariaDB는 끌 수 없다)
            if (type == "mariadb") {
                assertEquals(false, checks.getValue("disabled")["applicable"])
            } else {
                val off = find(checks, "disabled", child, n("dbaro_hc_chk"))
                assertTrue(off != null, items(checks, "disabled").toString())
                assertEquals(
                    when (type) {
                        "oracle" -> "disabled"
                        "postgres" -> "not_validated"
                        else -> "not_enforced"
                    },
                    off["reason"],
                )
            }
            when (type) {
                "oracle" -> {
                    val bad = find(checks, "invalid_objects", "DBARO_HC_BAD")
                    assertTrue(bad != null && bad["severity"] == "error", items(checks, "invalid_objects").toString())
                    assertContains(bad["fix"] as String, "COMPILE")
                    assertTrue(find(checks, "unusable_indexes", nopk, "DBARO_HC_NOPK_A") != null, items(checks, "unusable_indexes").toString())
                    assertEquals(true, checks.getValue("tablespace_full")["applicable"])
                }
                "postgres" -> {
                    assertTrue(find(checks, "unusable_indexes", "dbaro_hc_dup", "dbaro_hc_bad_ux") != null, items(checks, "unusable_indexes").toString())
                    val dead = find(checks, "dead_rows", "dbaro_hc_dead")
                    assertTrue(dead != null && dead["severity"] == "warning", items(checks, "dead_rows").toString())
                    assertTrue(find(checks, "unused_index", child, "dbaro_hc_grp") != null, items(checks, "unused_index").toString())
                    assertEquals(false, checks.getValue("invalid_objects")["applicable"])
                }
                else -> assertEquals(false, checks.getValue("unusable_indexes")["applicable"])
            }
            // 백업·아카이브·복제: 개발용 DB는 아카이브를 하지 않고 복제도 없다
            fun applicable(id: String) = checks.getValue(id)["applicable"] as Boolean
            when (type) {
                "oracle" -> {
                    val logMode = query("SELECT log_mode FROM V${'$'}DATABASE")[0][0]
                    assertEquals(logMode == "NOARCHIVELOG", find(checks, "backups", "LOG_MODE")?.get("reason") == "noarchivelog")
                    if (query("SELECT COUNT(*) FROM V${'$'}RMAN_BACKUP_JOB_DETAILS")[0][0].toString() == "0") {
                        assertEquals("never", find(checks, "backups", "DB")?.get("reason"), items(checks, "backups").toString())
                    }
                    if (logMode == "NOARCHIVELOG") assertEquals(false, applicable("archive_space"))
                    assertEquals(false, applicable("xid_wraparound"))
                }
                "postgres" -> {
                    val archive = query("SELECT current_setting('archive_mode')")[0][0]
                    assertEquals(archive == "off", find(checks, "backups", "archive_mode")?.get("reason") == "archive_off")
                    val slot = find(checks, "archive_space", "dbaro_hc_slot")
                    assertTrue(slot != null && slot["reason"] == "slot_inactive", items(checks, "archive_space").toString())
                    assertEquals("physical", slot["type"])
                    assertEquals(true, applicable("xid_wraparound"))
                    assertTrue(items(checks, "xid_wraparound").none { it["object"] == child }, items(checks, "xid_wraparound").toString())
                }
                else -> {
                    val binlog = query("SELECT @@global.log_bin")[0][0].toString()
                    assertEquals(binlog == "0", find(checks, "backups", "log_bin")?.get("reason") == "binlog_off")
                    assertEquals(binlog != "0", applicable("archive_space"))
                    assertEquals(false, applicable("xid_wraparound"))
                }
            }
            if (query(
                    when (type) {
                        "oracle" -> "SELECT COUNT(*) FROM V${'$'}ARCHIVE_DEST WHERE target = 'STANDBY' AND destination IS NOT NULL"
                        "postgres" -> "SELECT COUNT(*) FROM pg_stat_replication"
                        else -> "SELECT 0"
                    },
                )[0][0].toString() == "0"
            ) {
                assertEquals(false, applicable("replication"), checks.getValue("replication").toString())
            }
            // 권한이 있는 계정은 복제 상태를 읽는다 (복제본이 아니므로 해당 없음, 오류 없이)
            if (catalogs) {
                val admin = connect(autoCommit = true, admin = true)
                try {
                    val r = (admin.healthCheck(schema, listOf("replication"))["checks"] as List<Map<String, Any?>>).single()
                    assertEquals(null, r["error"])
                    assertEquals(false, r["applicable"])
                    assertContains((r["notes"] as List<*>).joinToString(), "not a replica")
                } finally {
                    admin.close()
                }
            }

            if (!catalogs) {
                val stale = find(checks, "stale_statistics", nopk)
                assertTrue(stale != null && stale["reason"] == "never", items(checks, "stale_statistics").toString())
            }

            // 고치는 문장을 실행하면 사라진다
            if (!catalogs) apply(fk)
            apply(dup)
            apply(seq)
            if (type != "mariadb") apply(find(checks, "disabled", child, n("dbaro_hc_chk")))
            if (oracle) apply(find(checks, "unusable_indexes", nopk, "DBARO_HC_NOPK_A"))
            if (!catalogs) apply(find(checks, "stale_statistics", nopk))
            if (type == "postgres") apply(find(checks, "archive_space", "dbaro_hc_slot"))
            val after = check()
            if (type == "postgres") assertEquals(null, find(after, "archive_space", "dbaro_hc_slot"))
            if (!catalogs) assertEquals(null, find(after, "fk_without_index", child, n("dbaro_hc_child_fk")))
            assertEquals(null, find(after, "duplicate_index", child, n("dbaro_hc_grp")))
            assertTrue(items(after, "sequence_limit").none { it["object"] == seq["object"] }, items(after, "sequence_limit").toString())
            if (type != "mariadb") assertEquals(null, find(after, "disabled", child, n("dbaro_hc_chk")))
            if (oracle) assertEquals(null, find(after, "unusable_indexes", nopk, "DBARO_HC_NOPK_A"))
            if (!catalogs) assertEquals(null, find(after, "stale_statistics", nopk))
        } finally {
            cleanup()
        }
    }
}
