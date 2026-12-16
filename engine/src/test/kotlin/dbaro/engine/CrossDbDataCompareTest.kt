package dbaro.engine

import dbaro.engine.driver.DriverRegistry
import dbaro.engine.exec.Connector
import dbaro.engine.exec.DataCompare
import dbaro.engine.exec.Session
import org.junit.jupiter.api.Assumptions.assumeTrue
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.Paths
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue
import kotlin.test.fail

/*
 * 종류가 다른 두 DB 사이의 데이터 비교 (개발용 docker: Oracle 1521, PostgreSQL 5432, MariaDB 3306).
 * 같은 뜻의 테이블을 DB마다 그 DB의 형식으로 만들고(날짜만 ↔ DATE, boolean ↔ NUMBER(1)·tinyint(1), text ↔ CLOB, bytea ↔ BLOB)
 * 비교 → 대상에 스크립트 실행 → 다시 비교하면 모두 같아야 한다.
 * dev/.env가 없거나 두 DB 중 하나가 돌고 있지 않으면 건너뛴다 (DBARO_REAL_DB=off면 늘 건너뛴다).
 */
@Suppress("UNCHECKED_CAST")
class CrossDbDataCompareTest {
    private data class Db(val type: String, val port: Int, val database: String)

    private val oracle = Db("oracle", 1521, "FREEPDB1")
    private val postgres = Db("postgres", 5432, "dbaro")
    private val mariadb = Db("mariadb", 3306, "dbaro")

    private companion object {
        val env: Map<String, String>? by lazy {
            if (System.getenv("DBARO_REAL_DB").equals("off", ignoreCase = true)) return@lazy null
            var dir: Path? = Paths.get(System.getProperty("user.dir")).toAbsolutePath()
            while (dir != null) {
                val file = dir.resolve("dev").resolve(".env")
                if (Files.isRegularFile(file)) {
                    return@lazy Files.readAllLines(file).map { it.trim() }
                        .filter { it.isNotEmpty() && !it.startsWith("#") && it.contains('=') }
                        .associate { it.substringBefore('=').trim() to it.substringAfter('=').trim() }
                }
                dir = dir.parent
            }
            null
        }
        val drivers by lazy { DriverRegistry(Paths.get(System.getProperty("user.home"), ".dbaro", "drivers")) }

        fun reachable(port: Int): Boolean = runCatching { Socket().use { it.connect(InetSocketAddress("localhost", port), 500) } }.isSuccess
    }

    /** 모든 스키마를 만들고 읽을 수 있는 사용자 (Oracle SYSTEM, MariaDB root, PostgreSQL은 앱 사용자가 superuser) */
    private fun connect(db: Db): Session {
        val env = env!!
        val url = when (db.type) {
            "oracle" -> "jdbc:oracle:thin:@//localhost:${db.port}/${db.database}"
            "postgres" -> "jdbc:postgresql://localhost:${db.port}/${db.database}"
            else -> "jdbc:${db.type}://localhost:${db.port}/${db.database}"
        }
        val (user, password) = when (db.type) {
            "oracle" -> "system" to env["ORACLE_PASSWORD"]
            "postgres" -> env["DB_USER"] to env["DB_PASSWORD"]
            else -> "root" to env["ROOT_PASSWORD"]
        }
        return Connector.open(drivers, mapOf("type" to db.type, "url" to url, "user" to user, "password" to password, "autoCommit" to true),
            "cross-${db.type}-${System.nanoTime()}")
    }

    private fun schemaName(db: Db) = if (db.type == "oracle") "DBARO_DCX" else "dbaro_dcx"
    private fun name(db: Db, n: String) = if (db.type == "oracle") n.uppercase() else n

    /** 같은 뜻의 테이블을 그 DB의 형식으로. source면 원본 행, 아니면 대상 행 */
    private fun setup(db: Db, source: Boolean): List<String> {
        val drop = when (db.type) {
            "oracle" -> listOf(
                "BEGIN FOR u IN (SELECT username FROM dba_users WHERE username = 'DBARO_DCX') LOOP EXECUTE IMMEDIATE 'DROP USER DBARO_DCX CASCADE'; END LOOP; END;",
                "CREATE USER dbaro_dcx NO AUTHENTICATION DEFAULT TABLESPACE users QUOTA UNLIMITED ON users",
            )
            "postgres" -> listOf("DROP SCHEMA IF EXISTS dbaro_dcx CASCADE", "CREATE SCHEMA dbaro_dcx")
            else -> listOf("DROP DATABASE IF EXISTS dbaro_dcx", "CREATE DATABASE dbaro_dcx CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci")
        }
        val tables = when (db.type) {
            "oracle" -> listOf(
                "CREATE TABLE dbaro_dcx.items (id NUMBER(10) PRIMARY KEY, code VARCHAR2(20) NOT NULL, name VARCHAR2(100), price NUMBER(10,2), " +
                    "qty NUMBER(10), made DATE, updated TIMESTAMP(3), active NUMBER(1), note CLOB, data BLOB)",
                "CREATE TABLE dbaro_dcx.tags (item_id NUMBER(10), tag VARCHAR2(30))",
            )
            "postgres" -> listOf(
                "CREATE TABLE dbaro_dcx.items (id integer PRIMARY KEY, code varchar(20) NOT NULL, name varchar(100), price numeric(10,2), " +
                    "qty integer, made date, updated timestamp(3), active boolean, note text, data bytea)",
                "CREATE TABLE dbaro_dcx.tags (item_id integer, tag varchar(30))",
            )
            else -> listOf(
                "CREATE TABLE dbaro_dcx.items (id int PRIMARY KEY, code varchar(20) NOT NULL, name varchar(100), price decimal(10,2), " +
                    "qty int, made date, updated datetime(3), active tinyint(1), note text, data blob)",
                "CREATE TABLE dbaro_dcx.tags (item_id int, tag varchar(30))",
            )
        }
        fun date(v: String?) = if (v == null) "NULL" else if (db.type == "oracle") "DATE '$v'" else "'$v'"
        fun stamp(v: String?) = if (v == null) "NULL" else if (db.type == "oracle") "TIMESTAMP '$v'" else "'$v'"
        fun bool(v: Boolean?) = if (v == null) "NULL" else if (db.type == "postgres") v.toString() else if (v) "1" else "0"
        fun bytes(hex: String?) = when {
            hex == null -> "NULL"
            db.type == "oracle" -> "HEXTORAW('$hex')"
            db.type == "postgres" -> "decode('$hex', 'hex')"
            else -> "X'$hex'"
        }
        fun text(v: String?) = when {
            v == null -> "NULL"
            db.type == "oracle" -> "'" + v.replace("'", "''").replace("\n", "' || CHR(10) || '") + "'"
            db.type == "postgres" -> "E'" + v.replace("\\", "\\\\").replace("'", "''").replace("\n", "\\n") + "'"
            else -> "'" + v.replace("\\", "\\\\").replace("'", "''").replace("\n", "\\n") + "'"
        }
        fun item(id: Int, code: String, nm: String?, price: String?, qty: String?, made: String?, updated: String?, active: Boolean?, note: String?, data: String?) =
            "INSERT INTO dbaro_dcx.items (id, code, name, price, qty, made, updated, active, note, data) VALUES " +
                "($id, ${text(code)}, ${text(nm)}, ${price ?: "NULL"}, ${qty ?: "NULL"}, ${date(made)}, ${stamp(updated)}, ${bool(active)}, ${text(note)}, ${bytes(data)})"
        fun tag(id: Int, t: String?) = "INSERT INTO dbaro_dcx.tags (item_id, tag) VALUES ($id, ${text(t)})"

        val same1 = item(1, "A-1", "사과", "1000.50", "3", "2024-01-02", "2024-01-02 03:04:05.123", true, "note 1", "00FF")
        val same3 = item(3, "C-3", "O'Brien 😀", "0.5", "1", "2025-12-31", "2025-12-31 23:59:59", true, "줄바꿈\n두 줄", "DEADBEEF")
        val rows = if (source) listOf(
            same1,
            item(2, "B-2", "Banana", "20", null, null, null, false, null, null),
            same3,
            item(4, "D-4", "new", "1", "1", null, null, null, null, null),
            tag(1, "red"), tag(1, "red"), tag(2, "blue"), tag(3, null),
        ) else listOf(
            same1,
            item(2, "B-2", "Banana old", "25", "7", "2020-01-01", null, true, "x", "01"),
            same3,
            item(5, "E-5", "gone", "9", "9", null, null, false, null, null),
            tag(1, "red"), tag(2, "green"), tag(3, null), tag(9, "x"),
        )
        return drop + tables + rows
    }

    private fun roundTrip(sourceDb: Db, targetDb: Db) {
        assumeTrue(env != null, "dev/.env not found (or DBARO_REAL_DB=off)")
        assumeTrue(reachable(sourceDb.port), "${sourceDb.type} is not running on localhost:${sourceDb.port}")
        assumeTrue(reachable(targetDb.port), "${targetDb.type} is not running on localhost:${targetDb.port}")
        val source = connect(sourceDb)
        val target = connect(targetDb)
        try {
            for (sql in setup(sourceDb, true)) source.execute(sql, 10, 0)
            for (sql in setup(targetDb, false)) target.execute(sql, 10, 0)
            val params = mapOf(
                "schema" to schemaName(sourceDb), "targetSchema" to schemaName(targetDb),
                "tables" to listOf(name(sourceDb, "items"), name(sourceDb, "tags")),
            )
            val label = "${sourceDb.type} → ${targetDb.type}"
            val first = DataCompare.run(source, target, params)
            val tables = first["tables"] as List<Map<String, Any?>>
            fun summary(t: Map<String, Any?>) = "${t["status"]} ${t["name"]} +${t["sourceOnly"]} -${t["targetOnly"]} ~${t["different"]} =${t["same"]} " +
                "${t["message"] ?: ""} skipped=${t["skippedColumns"]} rows=" +
                (t["rows"] as List<Map<String, Any?>>? ?: emptyList()).joinToString(" | ") { "${it["change"]} ${it["changed"]} ${it["source"]} / ${it["target"]}" }
            fun table(n: String) = tables.single { (it["name"] as String).equals(n, ignoreCase = true) }
            fun counts(n: String) = table(n).let { listOf(it["same"], it["sourceOnly"], it["targetOnly"], it["different"]) }
            assertEquals(listOf(2L, 1L, 1L, 1L), counts("items"), "$label: " + summary(table("items")))
            assertEquals(emptyList<Any>(), table("items")["skippedColumns"], "$label: " + summary(table("items")))
            // 키 없는 tags: (1, red) 2 ↔ 1, (2, blue) ↔ (2, green), (9, x)는 대상에만, (3, NULL)은 같다
            assertEquals(listOf(2L, 2L, 2L, 0L), counts("tags"), "$label: " + summary(table("tags")))
            assertTrue((first["notes"] as List<String>).any { it.contains("different kinds") })

            // 대상 문법의 스크립트: INSERT·UPDATE는 부모부터, DELETE는 자식부터 (여기서는 외래 키가 없다)
            val script = first["prologue"] as List<String> +
                tables.flatMap { t -> (t["rows"] as List<Map<String, Any?>>).filter { it["change"] != "delete" }.map { it["sql"] as String } } +
                tables.flatMap { t -> (t["rows"] as List<Map<String, Any?>>).filter { it["change"] == "delete" }.map { it["sql"] as String } } +
                tables.flatMap { it["after"] as List<String> } +
                first["epilogue"] as List<String>
            for (sql in script) {
                try {
                    target.execute(sql.trim().removeSuffix(";"), 10, 0)
                } catch (e: Exception) {
                    fail("$label: ${sql.take(300)}\n→ ${e.message}")
                }
            }
            val again = DataCompare.run(source, target, params)
            val left = (again["tables"] as List<Map<String, Any?>>).filter { it["status"] != "same" }
            assertTrue(left.isEmpty(), "$label: " + left.joinToString("; ") { summary(it) } + "\nscript:\n" + script.joinToString("\n"))
        } finally {
            target.close()
            source.close()
        }
    }

    @Test
    fun postgresToOracle() = roundTrip(postgres, oracle)

    @Test
    fun oracleToMariaDb() = roundTrip(oracle, mariadb)

    @Test
    fun mariaDbToPostgres() = roundTrip(mariadb, postgres)
}
