package dbaro.engine

import dbaro.engine.exec.DataCompare
import dbaro.engine.exec.DataCompare.Kind
import dbaro.engine.exec.DataCompare.Statements
import dbaro.engine.exec.SchemaModel.Column
import dbaro.engine.exec.SchemaModel.Constraint
import dbaro.engine.exec.SchemaModel.Snapshot
import dbaro.engine.exec.SchemaModel.Table
import dbaro.engine.exec.SchemaModel
import dbaro.engine.exec.SqlText
import dbaro.engine.exec.SqlText.Family
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNull
import kotlin.test.assertTrue

/** DB 없이 데이터 비교(형식 나누기·맞대기·리터럴·문장)를 확인한다 */
class DataCompareTest {
    private fun Table.column(name: String, type: String, nullable: Boolean = true, identity: String? = null, generated: String? = null) {
        columns.add(Column(name, columns.size + 1, type, nullable, null, identity, generated, if (generated != null) "VIRTUAL" else null))
    }

    private fun table(name: String, build: Table.() -> Unit) = Table(name, null).apply(build)

    private fun plan(family: Family, keyType: String, maxRows: Int = 100, identity: Map<String, String> = emptyMap()): DataCompare.Plan {
        val s = table("emp") {
            column("id", keyType, nullable = false)
            column("name", if (family == Family.ORACLE) "VARCHAR2(40)" else "varchar(40)")
            column("sal", if (family == Family.ORACLE) "NUMBER(9,2)" else "numeric(9,2)")
            constraints.add(Constraint("emp_pk", 'P', listOf("id")))
        }
        val layout = DataCompare.layout(family, s, s, emptyList())
        return DataCompare.Plan(family, "emp", "dst", "emp", layout.columns, layout.keyCount, maxRows, identity)
    }

    private fun rows(vararg rows: Array<String?>): () -> Array<String?>? {
        val iterator = rows.iterator()
        return { if (iterator.hasNext()) iterator.next() else null }
    }

    private fun row(vararg values: String?) = arrayOf(*values)

    // ---------------------------------------------------------------------

    @Test
    fun classifiesColumnTypes() {
        assertEquals(Kind.NUMBER, DataCompare.classify(Family.ORACLE, "NUMBER(9,2)").kind)
        assertEquals(Kind.TEXT, DataCompare.classify(Family.ORACLE, "VARCHAR2(40 CHAR)").kind)
        assertTrue(DataCompare.classify(Family.ORACLE, "NCHAR(2)").let { it.national && it.fixed })
        assertEquals(Kind.DATETIME, DataCompare.classify(Family.ORACLE, "DATE").kind)
        assertEquals(Kind.TSTZ, DataCompare.classify(Family.ORACLE, "TIMESTAMP(6) WITH TIME ZONE").kind)
        assertEquals(Kind.TIMESTAMP, DataCompare.classify(Family.ORACLE, "TIMESTAMP(6) WITH LOCAL TIME ZONE").kind)
        assertEquals(Kind.UNSUPPORTED, DataCompare.classify(Family.ORACLE, "XMLTYPE").kind)
        assertEquals(Kind.UNSUPPORTED, DataCompare.classify(Family.ORACLE, "LONG").kind)

        assertEquals(Kind.TEXT, DataCompare.classify(Family.POSTGRES, "character varying(40)").kind)
        assertTrue(DataCompare.classify(Family.POSTGRES, "character(3)").fixed)
        assertEquals(Kind.NUMBER, DataCompare.classify(Family.POSTGRES, "bigserial").kind)
        assertEquals(Kind.TSTZ, DataCompare.classify(Family.POSTGRES, "timestamp(3) with time zone").kind)
        assertEquals(Kind.TIME, DataCompare.classify(Family.POSTGRES, "time without time zone").kind)
        assertEquals(Kind.OTHER, DataCompare.classify(Family.POSTGRES, "integer[]").kind)
        assertEquals(Kind.OTHER, DataCompare.classify(Family.POSTGRES, "jsonb").kind)

        assertEquals(Kind.NUMBER, DataCompare.classify(Family.MYSQL, "int unsigned").kind)
        assertEquals(Kind.TEXT, DataCompare.classify(Family.MYSQL, "enum('a','b')").kind)
        assertEquals(Kind.BLOB, DataCompare.classify(Family.MYSQL, "longblob").kind)
        assertEquals(Kind.BIT, DataCompare.classify(Family.MYSQL, "bit(3)").kind)
        assertEquals(Kind.UNSUPPORTED, DataCompare.classify(Family.MYSQL, "geometry").kind)
    }

    @Test
    fun canonicalValues() {
        assertEquals("1.5", DataCompare.number("1.50"))
        assertEquals("0", DataCompare.number("0.000"))
        assertEquals("100000000000000000000", DataCompare.number("1E+20"))
        assertEquals("0.1", DataCompare.floating(0.1))
        assertEquals("NaN", DataCompare.floating(Double.NaN))
        assertEquals("00FF10", DataCompare.hex(byteArrayOf(0, -1, 16)))
        assertEquals("2024-01-02 03:04:05.12", DataCompare.dateTime(java.time.LocalDateTime.of(2024, 1, 2, 3, 4, 5, 120_000_000)))
    }

    @Test
    fun literals() {
        assertEquals("'O''Brien'", Statements.literal(Family.ORACLE, Kind.TEXT, false, "O'Brien"))
        assertEquals("N'한글'", Statements.literal(Family.ORACLE, Kind.TEXT, true, "한글"))
        assertEquals("TO_DATE('2024-01-02 03:04:05', 'YYYY-MM-DD HH24:MI:SS')", Statements.literal(Family.ORACLE, Kind.DATETIME, false, "2024-01-02 03:04:05"))
        assertEquals("TIMESTAMP '2024-01-02 03:04:05 +00:00'", Statements.literal(Family.ORACLE, Kind.TSTZ, false, "2024-01-02 03:04:05 +00:00"))
        assertEquals("HEXTORAW('00FF')", Statements.literal(Family.ORACLE, Kind.BINARY, false, "00FF"))
        assertEquals("NULL", Statements.literal(Family.ORACLE, Kind.TEXT, false, null))
        // 4000바이트가 넘으면 1000글자씩 CLOB으로 잇는다
        val long = Statements.literal(Family.ORACLE, Kind.LOB, false, "가".repeat(2500))
        assertEquals(3, Regex("TO_CLOB\\(").findAll(long).count())
        assertContains(long, " || ")

        assertEquals("'a\\b''c'", Statements.literal(Family.POSTGRES, Kind.TEXT, false, "a\\b'c"))
        assertEquals("decode('00ff', 'hex')", Statements.literal(Family.POSTGRES, Kind.BINARY, false, "00FF"))
        assertEquals("true", Statements.literal(Family.POSTGRES, Kind.BOOL, false, "true"))

        // MySQL: 역슬래시가 있으면 16진수 (sql_mode와 상관없이 같은 값)
        assertEquals("_utf8mb4 X'615C62'", Statements.literal(Family.MYSQL, Kind.TEXT, false, "a\\b"))
        assertEquals("'it''s'", Statements.literal(Family.MYSQL, Kind.TEXT, false, "it's"))
        assertEquals("X'00FF'", Statements.literal(Family.MYSQL, Kind.BLOB, false, "00FF"))
        assertEquals("b'101'", Statements.literal(Family.MYSQL, Kind.BIT, false, "101"))
        assertEquals("'2024-01-02'", Statements.literal(Family.MYSQL, Kind.DAY, false, "2024-01-02"))
    }

    @Test
    fun quotesNamesOnlyWhenNeeded() {
        assertEquals("EMP", Statements.quote(Family.ORACLE, "EMP"))
        assertEquals("\"emp\"", Statements.quote(Family.ORACLE, "emp"))
        assertEquals("\"LEVEL\"", Statements.quote(Family.ORACLE, "LEVEL"))
        assertEquals("emp", Statements.quote(Family.POSTGRES, "emp"))
        assertEquals("\"Emp\"", Statements.quote(Family.POSTGRES, "Emp"))
        assertEquals("\"user\"", Statements.quote(Family.POSTGRES, "user"))
        assertEquals("`emp`", Statements.quote(Family.MYSQL, "emp"))
    }

    @Test
    fun mergesRowsInKeyOrder() {
        val plan = plan(Family.POSTGRES, "integer")
        var id = 0L
        val outcome = DataCompare.merge(
            plan,
            rows(row("1", "a", "10"), row("2", "b", "20"), row("4", "d", "40"), row("10", "j", null)),
            rows(row("1", "a", "10"), row("2", "x", "20"), row("3", "c", "30"), row("10", "j", "0")),
            { id++ },
        )
        assertEquals(4, outcome.sourceRows)
        assertEquals(4, outcome.targetRows)
        assertEquals(1, outcome.same)
        assertEquals(1, outcome.sourceOnly)
        assertEquals(1, outcome.targetOnly)
        assertEquals(2, outcome.different)
        val sql = outcome.rows.map { it.sql }
        assertEquals(
            listOf(
                "UPDATE dst.emp SET name = 'b' WHERE id = 2;",
                "DELETE FROM dst.emp WHERE id = 3;",
                "INSERT INTO dst.emp (id, name, sal) VALUES (4, 'd', 40);",
                "UPDATE dst.emp SET sal = NULL WHERE id = 10;",
            ),
            sql,
        )
        assertEquals(listOf(1), outcome.rows[0].changed)
        assertEquals(listOf(0L, 1L, 2L, 3L), outcome.rows.map { it.id })
    }

    @Test
    fun keepsOnlyMaxRowsButCountsAll() {
        val plan = plan(Family.MYSQL, "int", maxRows = 2)
        val source = (1..5).map { row(it.toString(), "n$it", "1") }.toTypedArray()
        val outcome = DataCompare.merge(plan, rows(*source), rows(), { 0L })
        assertEquals(5, outcome.sourceOnly)
        assertEquals(2, outcome.rows.size)
        assertTrue(outcome.truncated)
    }

    @Test
    fun textKeysFollowTheOrderTheDatabaseSends() {
        // U+FF01(전각 !)과 U+1F600(이모지): 코드 포인트 순서는 FF01이 먼저, UTF-16 순서는 이모지(D83D)가 먼저
        val fullwidth = "！"
        val emoji = "😀"
        val postgres = plan(Family.POSTGRES, "text")
        val ok = DataCompare.merge(postgres, rows(row("A", null, null), row("a", null, null), row(fullwidth, null, null), row(emoji, null, null)), rows(), { 0L })
        assertEquals(4, ok.sourceOnly)
        assertFailsWith<DataCompare.OrderBroken> {
            DataCompare.merge(postgres, rows(row(emoji, null, null), row(fullwidth, null, null)), rows(), { 0L })
        }

        val oracle = plan(Family.ORACLE, "VARCHAR2(10)")
        assertEquals(2, DataCompare.merge(oracle, rows(row(emoji, null, null), row(fullwidth, null, null)), rows(), { 0L }).sourceOnly)
        assertFailsWith<DataCompare.OrderBroken> {
            DataCompare.merge(oracle, rows(row(fullwidth, null, null), row(emoji, null, null)), rows(), { 0L })
        }
        // 같은 키가 두 번 와도 순서를 어긴 것
        assertFailsWith<DataCompare.OrderBroken> {
            DataCompare.merge(postgres, rows(row("a", null, null), row("a", null, null)), rows(), { 0L })
        }
    }

    @Test
    fun numberKeysCompareAsNumbers() {
        val plan = plan(Family.ORACLE, "NUMBER")
        val outcome = DataCompare.merge(plan, rows(row("2", "x", null), row("10", "y", null)), rows(row("2", "x", null), row("10", "y", null)), { 0L })
        assertEquals(2, outcome.same)
    }

    @Test
    fun layoutFindsKeysAndSkipsColumns() {
        val s = table("t") {
            column("code", "varchar(10)", nullable = false)
            column("label", "varchar(40)")
            column("doubled", "integer", generated = "label || label")
            column("shape", "geometry")
            column("updated_at", "timestamp")
            column("only_src", "integer")
            constraints.add(Constraint("t_uk", 'U', listOf("code")))
        }
        val t = table("t") {
            column("code", "varchar(10)", nullable = false)
            column("label", "varchar(40)")
            column("doubled", "integer", generated = "label || label")
            column("shape", "geometry")
            column("updated_at", "timestamp")
            column("must", "integer", nullable = false)
        }
        val layout = DataCompare.layout(Family.MYSQL, s, t, SchemaModel.likePatterns(listOf("%_at")))
        assertNull(layout.problem)
        assertEquals(listOf("code", "label"), layout.columns.map { it.name })
        assertEquals(1, layout.keyCount)
        assertEquals(listOf("doubled" to "generated", "shape" to "type"), layout.skipped)
        assertEquals(listOf("updated_at"), layout.excluded)
        assertEquals(listOf("only_src"), layout.sourceOnly)
        assertEquals(listOf("must"), layout.targetOnly)
        assertTrue(layout.insertWarnings.any { it.contains("must") })

        val noKey = table("log") { column("line", "text") }
        assertEquals("noKey", DataCompare.layout(Family.POSTGRES, noKey, noKey, emptyList()).status)
        // NULL을 받는 고유 키는 키가 아니다
        val nullableUk = table("u") {
            column("code", "text")
            constraints.add(Constraint("u_uk", 'U', listOf("code")))
        }
        assertEquals("noKey", DataCompare.layout(Family.POSTGRES, nullableUk, nullableUk, emptyList()).status)
    }

    @Test
    fun identityColumns() {
        val plan = plan(Family.POSTGRES, "integer", identity = mapOf("id" to "ALWAYS"))
        val (insert, _) = Statements.insert(plan, row("1", "a", "1"))
        assertEquals("INSERT INTO dst.emp (id, name, sal) OVERRIDING SYSTEM VALUE VALUES (1, 'a', 1);", insert)
        assertEquals(
            listOf("SELECT setval(pg_get_serial_sequence('dst.emp', 'id'), COALESCE((SELECT MAX(id) FROM dst.emp), 0) + 1, false);"),
            Statements.after(plan),
        )

        val s = table("EMP") {
            column("ID", "NUMBER", nullable = false, identity = "ALWAYS")
            column("NAME", "VARCHAR2(10)")
            constraints.add(Constraint("EMP_PK", 'P', listOf("ID")))
        }
        val layout = DataCompare.layout(Family.ORACLE, s, s, emptyList())
        assertTrue(layout.insertWarnings.single().contains("GENERATED ALWAYS"))
    }

    @Test
    fun tooLongOracleBinaryBecomesAWarning() {
        val s = table("F") {
            column("ID", "NUMBER", nullable = false)
            column("DATA", "BLOB")
            constraints.add(Constraint("F_PK", 'P', listOf("ID")))
        }
        val layout = DataCompare.layout(Family.ORACLE, s, s, emptyList())
        val plan = DataCompare.Plan(Family.ORACLE, "F", "DST", "F", layout.columns, layout.keyCount, 10)
        val (sql, warning) = Statements.insert(plan, row("1", "AB".repeat(2001)))
        assertTrue(sql.startsWith("-- WARNING: ID=1"))
        assertContains(warning!!, "2000 bytes")
    }

    @Test
    fun parentTablesComeFirst() {
        val src = Snapshot("postgres", SqlText.family("postgres")!!, "src")
        src.tables["dept"] = table("dept") { column("id", "integer", nullable = false) }
        src.tables["emp"] = table("emp") {
            column("id", "integer", nullable = false)
            column("dept_id", "integer")
            constraints.add(Constraint("emp_dept_fk", 'R', listOf("dept_id"), refTable = "dept"))
        }
        src.tables["bonus"] = table("bonus") {
            column("emp_id", "integer")
            constraints.add(Constraint("bonus_emp_fk", 'R', listOf("emp_id"), refSchema = "src", refTable = "emp"))
        }
        assertEquals(listOf("dept", "emp", "bonus"), DataCompare.dependencyOrder(listOf("bonus", "emp", "dept"), src))
        // 고르지 않은 테이블을 거친 참조는 따지지 않는다
        assertEquals(listOf("bonus", "dept"), DataCompare.dependencyOrder(listOf("bonus", "dept"), src))
    }
}
