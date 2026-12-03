package dbaro.engine

import dbaro.engine.exec.SchemaCompare
import dbaro.engine.exec.SchemaCompare.Phase
import dbaro.engine.exec.SchemaModel.Column
import dbaro.engine.exec.SchemaModel.Constraint
import dbaro.engine.exec.SchemaModel.Index
import dbaro.engine.exec.SchemaModel.Routine
import dbaro.engine.exec.SchemaModel.Snapshot
import dbaro.engine.exec.SchemaModel.Table
import dbaro.engine.exec.SchemaModel.View
import dbaro.engine.exec.SqlText
import dbaro.engine.exec.SqlText.Family
import kotlin.test.Test
import kotlin.test.assertContains
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

/** DB 없이 스키마 비교(짝짓기·정규화·맞추는 문장)를 확인한다 */
class SchemaCompareTest {
    private fun snapshot(type: String, schema: String, build: Snapshot.() -> Unit) =
        Snapshot(type, SqlText.family(type)!!, schema).apply(build)

    private fun Snapshot.table(name: String, comment: String? = null, build: Table.() -> Unit) {
        tables[key(name)] = Table(name, comment).apply(build)
    }

    private fun Table.column(name: String, type: String, nullable: Boolean = true, default: String? = null, identity: String? = null) {
        columns.add(Column(name, columns.size + 1, type, nullable, default, identity))
    }

    private fun SchemaCompare.Result.item(kind: String, name: String) = items.single { it.kind == kind && it.name == name }

    private fun SchemaCompare.Item.sql() = changes.flatMap { c -> c.statements.map { it.sql } }

    // ---------------------------------------------------------------------

    private fun postgres(schema: String, target: Boolean) = snapshot("postgres", schema) {
        table("dept") {
            column("id", "integer", nullable = false)
            column("name", "character varying(40)")
            constraints.add(Constraint("dept_pkey", 'P', listOf("id"), systemName = true, definition = "PRIMARY KEY (id)"))
        }
        table("emp") {
            column("id", "serial", nullable = false, identity = "SERIAL")
            column("dept_id", "integer")
            column("name", if (target) "character varying(50)" else "character varying(30)", nullable = false)
            if (!target) column("note", "text")
            if (target) column("old", "text")
            constraints.add(Constraint("emp_pkey", 'P', listOf("id"), systemName = true, definition = "PRIMARY KEY (id)"))
            // 시스템 이름이 달라도 정의가 같으면 같다
            constraints.add(
                Constraint(
                    if (target) "emp_dept_id_fkey1" else "emp_dept_id_fkey", 'R', listOf("dept_id"), schema, "dept", listOf("id"),
                    systemName = true, definition = "FOREIGN KEY (dept_id) REFERENCES $schema.dept(id)",
                ),
            )
            indexes.add(
                Index(
                    "emp_name_idx", false, if (target) "hash" else "btree", emptyList(),
                    definition = "CREATE INDEX emp_name_idx ON $schema.emp USING ${if (target) "hash" else "btree"} (name)",
                ),
            )
        }
        if (target) table("legacy") { column("id", "integer") }
        views[key("v_emp")] = View("v_emp", false, " SELECT e.id,\n    e.name\n   FROM $schema.emp e;", null).apply { columns.addAll(listOf("id", "name")) }
        val body = if (target) "a + 2" else "a + 1"
        routines[key("f(a integer)")] = Routine(
            "FUNCTION", "f", "f(a integer)",
            "CREATE OR REPLACE FUNCTION $schema.f(a integer)\n RETURNS integer\n LANGUAGE sql\nAS \$function\$ select $body \$function\$",
            result = "integer", arguments = "a integer",
        )
    }

    @Test
    fun postgresDifferencesAndStatements() {
        val result = SchemaCompare.compare(postgres("app", false), postgres("app_test", true))

        val dept = result.item("TABLE", "dept")
        assertEquals("same", dept.status)
        assertEquals(dept.sourceDdl, dept.targetDdl, "only the schema name differs")

        val emp = result.item("TABLE", "emp")
        assertEquals("different", emp.status)
        val note = emp.changes.single { it.name == "note" }
        assertEquals("add", note.change)
        assertEquals(listOf("ALTER TABLE app_test.emp ADD COLUMN note text;"), note.statements.map { it.sql })
        assertEquals(Phase.COLUMN, note.statements.single().phase)

        val name = emp.changes.single { it.name == "name" }
        assertEquals("modify", name.change)
        assertEquals("ALTER TABLE app_test.emp\n    ALTER COLUMN name TYPE character varying(30);", name.statements.single().sql)
        assertContains(name.warning.orEmpty(), "Shrinking")

        val old = emp.changes.single { it.name == "old" }
        assertEquals("drop", old.change)
        assertTrue(old.destructive)
        assertEquals(Phase.DROP_COLUMN, old.statements.single().phase)

        assertTrue(emp.changes.none { it.what == "foreignKey" || it.what == "primaryKey" }, emp.changes.map { it.what }.toString())
        val index = emp.changes.single { it.what == "index" }
        assertEquals("modify", index.change)
        assertEquals(
            listOf("DROP INDEX app_test.emp_name_idx;", "CREATE INDEX emp_name_idx ON app_test.emp USING btree (name);"),
            index.statements.map { it.sql },
        )

        val legacy = result.item("TABLE", "legacy")
        assertEquals("targetOnly", legacy.status)
        assertTrue(legacy.changes.single().destructive)
        assertEquals(listOf("DROP TABLE app_test.legacy;"), legacy.sql())

        assertEquals("same", result.item("VIEW", "v_emp").status)

        val f = result.item("FUNCTION", "f(a integer)")
        assertEquals("different", f.status)
        assertTrue(f.sql().single().startsWith("CREATE OR REPLACE FUNCTION app_test.f(a integer)"), f.sql().toString())

        assertEquals(listOf("SET search_path TO app_test, public;", "SET check_function_bodies = false;"), result.prologue)
    }

    @Test
    fun newPostgresTableComesWithForeignKeysIndexesAndComments() {
        val source = postgres("app", false)
        val target = snapshot("postgres", "app_test") {}
        source.tables.getValue("emp").columns[1] = Column("dept_id", 2, "integer", true, null, comment = "부서")
        val result = SchemaCompare.compare(source, target)
        val emp = result.item("TABLE", "emp")
        assertEquals("sourceOnly", emp.status)
        val statements = emp.changes.single().statements
        val create = statements.first()
        assertEquals(Phase.TABLE, create.phase)
        assertContains(create.sql, "CREATE TABLE app_test.emp (")
        assertContains(create.sql, "id serial NOT NULL")
        assertContains(create.sql, "PRIMARY KEY (id)")
        assertTrue("emp_pkey" !in create.sql, "a system name is left to the database")
        val fk = statements.single { it.phase == Phase.FK }
        assertEquals("ALTER TABLE app_test.emp ADD FOREIGN KEY (dept_id) REFERENCES app_test.dept(id);", fk.sql)
        assertEquals("COMMENT ON COLUMN app_test.emp.dept_id IS '부서';", statements.single { it.phase == Phase.COMMENT }.sql)
        // 참조하는 테이블보다 먼저
        assertTrue(result.items.indexOfFirst { it.name == "dept" } < result.items.indexOfFirst { it.name == "emp" })
    }

    // ---------------------------------------------------------------------

    private fun oracle(schema: String, target: Boolean) = snapshot("oracle", schema) {
        table("EMP") {
            column("EMPNO", "NUMBER(4)", nullable = false)
            column("ENAME", "VARCHAR2(10 BYTE)")
            column("SAL", if (target) "NUMBER(5,2)" else "NUMBER(7,2)", default = "0")
            constraints.add(Constraint(if (target) "SYS_C009" else "PK_EMP", 'P', listOf("EMPNO"), systemName = target))
            constraints.add(Constraint(if (target) "SYS_C010" else "SYS_C001", 'C', emptyList(), condition = if (target) "sal>=0" else "SAL >= 0", systemName = true))
        }
        routines[key("PACKAGE PKG")] = Routine(
            "PACKAGE", "PKG", "PACKAGE PKG", "PACKAGE pkg AS\n  PROCEDURE p;\nEND pkg;",
            "PACKAGE BODY pkg AS\n  PROCEDURE p IS BEGIN UPDATE ${schema.lowercase()}.emp SET sal = sal; END;\nEND pkg;",
        )
        if (!target) {
            routines[key("PROCEDURE RAISE_SAL")] = Routine(
                "PROCEDURE", "RAISE_SAL", "PROCEDURE RAISE_SAL",
                "PROCEDURE raise_sal(p NUMBER) IS\nBEGIN\n  UPDATE scott.emp SET sal = sal * p;\nEND;",
            )
        }
    }

    @Test
    fun oracleRenamesKeysAndQualifiesPlsql() {
        val result = SchemaCompare.compare(oracle("SCOTT", false), oracle("SCOTT_DEV", true))
        val emp = result.item("TABLE", "EMP")
        val pk = emp.changes.single { it.what == "primaryKey" }
        assertEquals("rename", pk.change)
        assertEquals(listOf("ALTER TABLE \"SCOTT_DEV\".\"EMP\" RENAME CONSTRAINT \"SYS_C009\" TO \"PK_EMP\";"), pk.statements.map { it.sql })
        assertTrue(emp.changes.none { it.what == "check" }, "whitespace and case in a CHECK do not count")
        val sal = emp.changes.single { it.name == "SAL" }
        assertEquals("ALTER TABLE \"SCOTT_DEV\".\"EMP\" MODIFY (\"SAL\" NUMBER(7,2));", sal.statements.single().sql)
        assertNull(sal.warning, "NUMBER(5,2) → NUMBER(7,2) only widens")

        assertEquals("same", result.item("PACKAGE", "PKG").status, "the package body only differs in the schema name")
        val raise = result.item("PROCEDURE", "RAISE_SAL")
        assertEquals("sourceOnly", raise.status)
        assertEquals(
            "CREATE OR REPLACE PROCEDURE \"SCOTT_DEV\".\"RAISE_SAL\"(p NUMBER) IS\nBEGIN\n  UPDATE \"SCOTT_DEV\".emp SET sal = sal * p;\nEND;\n/",
            raise.sql().single(),
        )
        assertEquals(listOf("ALTER SESSION SET CURRENT_SCHEMA = \"SCOTT_DEV\";"), result.prologue)

        // ALL_SOURCE는 "SCOTT." 자리를 공백으로 남긴다. 스펙·본문 머리 모두 대상 스키마로 한정한다
        val source = oracle("SCOTT", false)
        source.routines["PACKAGE PKG"] = Routine("PACKAGE", "PKG", "PACKAGE PKG", "PACKAGE       pkg AS\n  PROCEDURE p;\nEND pkg;", "PACKAGE BODY       pkg AS\nEND pkg;")
        val created = SchemaCompare.compare(source, snapshot("oracle", "SCOTT_DEV") {}).item("PACKAGE", "PKG").sql()
        assertEquals(listOf("CREATE OR REPLACE PACKAGE \"SCOTT_DEV\".\"PKG\" AS", "CREATE OR REPLACE PACKAGE BODY \"SCOTT_DEV\".\"PKG\" AS"), created.map { it.lines().first() })
    }

    // ---------------------------------------------------------------------

    private fun mysql(schema: String, target: Boolean) = snapshot("mysql", schema) {
        table(if (target) "Orders" else "orders") {
            column("id", "int", nullable = false, identity = "AUTO_INCREMENT")
            column("customer", "varchar(50)")
            if (!target) column("created", "datetime")
            constraints.add(Constraint("PRIMARY", 'P', listOf("id"), systemName = true))
        }
        val definer = if (target) "`app`@`localhost`" else "`root`@`%`"
        routines[key("PROCEDURE p")] = Routine("PROCEDURE", "p", "PROCEDURE p", "CREATE DEFINER=$definer PROCEDURE `p`()\nBEGIN\n  SELECT 1;\nEND")
        if (!target) {
            routines[key("PROCEDURE q")] = Routine("PROCEDURE", "q", "PROCEDURE q", "CREATE DEFINER=$definer PROCEDURE `q`()\nBEGIN\n  SELECT 2;\nEND")
        }
    }

    @Test
    fun mysqlPlacesColumnsAndIgnoresDefiner() {
        val result = SchemaCompare.compare(mysql("shop", false), mysql("shop_dev", true))
        val orders = result.item("TABLE", "orders")
        val created = orders.changes.single()
        assertEquals(listOf("ALTER TABLE `shop_dev`.`orders` ADD COLUMN `created` datetime NULL AFTER `customer`;"), created.statements.map { it.sql })

        assertEquals("same", result.item("PROCEDURE", "p").status)
        assertEquals(
            listOf("DELIMITER \$\$\nCREATE PROCEDURE `shop_dev`.`q`()\nBEGIN\n  SELECT 2;\nEND\$\$\nDELIMITER ;"),
            result.item("PROCEDURE", "q").sql(),
        )
        assertEquals(listOf("USE `shop_dev`;", "SET FOREIGN_KEY_CHECKS = 0;"), result.prologue)
        assertEquals(listOf("SET FOREIGN_KEY_CHECKS = 1;"), result.epilogue)

        val strict = SchemaCompare.compare(mysql("shop", false), mysql("shop_dev", true), SchemaCompare.Options(ignoreDefiner = false))
        assertEquals("different", strict.item("PROCEDURE", "p").status)
    }

    // ---------------------------------------------------------------------

    @Test
    fun typeWarnings() {
        assertNotNull(SchemaCompare.typeWarning("VARCHAR2(20 BYTE)", "VARCHAR2(40 BYTE)"))
        assertNull(SchemaCompare.typeWarning("VARCHAR2(80 BYTE)", "VARCHAR2(40 BYTE)"))
        assertNotNull(SchemaCompare.typeWarning("NUMBER(10,3)", "NUMBER(10,2)"))
        assertNull(SchemaCompare.typeWarning("NUMBER(12,2)", "NUMBER(10,2)"))
        assertNull(SchemaCompare.typeWarning("character varying", "character varying(40)"))
        assertNotNull(SchemaCompare.typeWarning("text", "character varying(40)"))
        assertNotNull(SchemaCompare.typeWarning("int unsigned", "int"))
    }

    @Test
    fun sqlTextRequalifiesOnlyCode() {
        assertEquals(
            "SELECT 'app.emp' FROM emp a JOIN other.t ON a.x = t.x",
            SqlText.requalify("SELECT 'app.emp' FROM app.emp a JOIN other.t ON a.x = t.x", "app", null, Family.POSTGRES),
        )
        assertEquals(
            "nextval('app_test.emp_id_seq'::regclass)",
            SqlText.requalify("nextval('app.emp_id_seq'::regclass)", "app", "app_test", Family.POSTGRES),
        )
        assertEquals("\"DEV\".EMP", SqlText.requalify("\"SCOTT\".EMP", "SCOTT", "\"DEV\"", Family.ORACLE))
        assertEquals("select `x` from `t`", SqlText.requalify("select `x` from `Shop`.`t`", "shop", null, Family.MYSQL))
        assertEquals("SELECT a,b FROM t WHERE x>=1", SqlText.normalized("SELECT  a ,b\n  FROM t\n WHERE x >= 1;", Family.ORACLE, true, false))
        assertEquals("a > 0", SqlText.stripParens("((a > 0))"))
        assertEquals("(a) + (b)", SqlText.stripParens("(a) + (b)"))
    }
}
