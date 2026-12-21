package dbaro.engine

import dbaro.engine.exec.PlSql
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull

/** DB 서버 없이 확인할 수 있는 PL/SQL 문장 읽기 (만드는 객체, 오류 위치, 스키마 붙이기) */
class PlSqlTest {
    @Test
    fun createStatementsName() {
        val unit = assertNotNull(PlSql.parse("/* 주석 */\n-- 한 줄\ncreate or replace editionable package body hr.order_api is"))
        assertEquals("PACKAGE BODY", unit.type)
        assertEquals("HR", unit.schema)
        assertEquals("ORDER_API", unit.name)

        val quoted = assertNotNull(PlSql.parse("CREATE PROCEDURE \"Mixed\".\"p_Case\" IS BEGIN NULL; END;"))
        assertEquals("Mixed", quoted.schema)
        assertEquals("p_Case", quoted.name)

        val view = assertNotNull(PlSql.parse("CREATE OR REPLACE NO FORCE VIEW v_emp AS SELECT 1 FROM dual"))
        assertEquals("VIEW", view.type)
        assertNull(view.schema)

        assertEquals("TYPE BODY", PlSql.parse("CREATE OR REPLACE TYPE BODY t_point AS END;")?.type)
        assertNull(PlSql.parse("CREATE TABLE t (id NUMBER)"))
        assertNull(PlSql.parse("CREATE OR REPLACE SYNONYM s FOR t"))
        assertNull(PlSql.parse("SELECT 1 FROM dual"))
    }

    @Test
    fun alterCompileStatements() {
        assertEquals(listOf("PACKAGE BODY"), PlSql.parse("ALTER PACKAGE pkg COMPILE BODY")?.errorTypes)
        assertEquals(listOf("PACKAGE", "PACKAGE BODY"), PlSql.parse("alter package hr.pkg compile")?.errorTypes)
        assertEquals(listOf("TRIGGER"), PlSql.parse("ALTER TRIGGER trg COMPILE")?.errorTypes)
        assertNull(PlSql.parse("ALTER TRIGGER trg DISABLE"))
        assertNull(PlSql.parse("ALTER TABLE emp ADD x NUMBER"))
        assertEquals("ALTER PACKAGE \"HR\".\"PKG\" COMPILE BODY", PlSql.compileStatement("HR", "PKG", "PACKAGE BODY"))
        assertEquals("ALTER PUBLIC SYNONYM \"EMP\" COMPILE", PlSql.compileStatement("PUBLIC", "EMP", "SYNONYM"))
    }

    @Test
    fun errorLinesStartAtTheObjectKeywordOrTheTriggerBody() {
        // 저장된 소스의 1번 줄 = PROCEDURE가 있는 줄
        val procedure = "CREATE OR REPLACE\n  PROCEDURE p IS\n  v NUMBER;\nBEGIN\n  v := nope;\nEND;"
        val unit = assertNotNull(PlSql.parse(procedure))
        val offset = assertNotNull(PlSql.offsetOf(procedure, unit.keywordAt!!, 4, 8))
        assertEquals("nope;", procedure.substring(offset, offset + 5))
        // 줄 끝을 넘는 자리는 줄 끝
        assertEquals(procedure.indexOf(" IS") + 3, PlSql.offsetOf(procedure, unit.keywordAt!!, 1, 999))
        assertNull(PlSql.offsetOf(procedure, unit.keywordAt!!, 99, 1))

        // 트리거는 머리(WHEN 괄호 포함)를 빼고 DECLARE가 1번 줄
        val trigger = "CREATE OR REPLACE TRIGGER trg\nBEFORE INSERT ON t\nFOR EACH ROW\nWHEN (NEW.id > 0)\nDECLARE\n  v NUMBER;\nBEGIN\n  v := nope;\nEND;"
        val triggerUnit = assertNotNull(PlSql.parse(trigger))
        assertEquals(trigger.indexOf("DECLARE"), triggerUnit.keywordAt)
        val triggerOffset = assertNotNull(PlSql.offsetOf(trigger, triggerUnit.keywordAt!!, 4, 8))
        assertEquals("nope;", trigger.substring(triggerOffset, triggerOffset + 5))
    }

    @Test
    fun storedSourceGetsTheSchema() {
        assertEquals("PROCEDURE HR.raise(p NUMBER) IS", PlSql.qualify("PROCEDURE raise(p NUMBER) IS", "HR"))
        assertEquals("package body \"App\".order_api is", PlSql.qualify("package body order_api is", "App"))
        assertEquals("TRIGGER HR.\"trg\"\nBEFORE", PlSql.qualify("TRIGGER \"trg\"\nBEFORE", "HR"))
        // 이미 스키마가 있으면 그대로
        assertEquals("PROCEDURE x.p IS", PlSql.qualify("PROCEDURE x.p IS", "HR"))
        // 스키마를 붙여 만든 객체는 Oracle이 그 자리를 공백으로 저장한다: 한 칸으로, 필요 없는 따옴표는 빼고
        assertEquals("PROCEDURE HR.RAISE_SALARY (p NUMBER) IS", PlSql.qualify("PROCEDURE         \"RAISE_SALARY\" (p NUMBER) IS", "HR"))
    }
}
