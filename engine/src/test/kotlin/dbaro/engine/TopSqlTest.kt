package dbaro.engine

import dbaro.engine.exec.TopSql
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** Top SQL: 계획을 보기 전에 문장이 하나인지 보는 검사, Oracle 날짜 내부 형식 (서버 없이) */
class TopSqlTest {
    @Test
    fun findsSemicolonsOnlyOutsideLiterals() {
        assertFalse(';' in TopSql.withoutLiterals("SELECT ';' AS a, \"x;y\" FROM t -- ;\nWHERE b = 1 /* ; */"))
        assertTrue(';' in TopSql.withoutLiterals("SELECT 1; DROP TABLE t"))
        // PostgreSQL 표준 문자열에서 \ 는 이스케이프가 아니다: 'a\' 로 문자열이 끝나고 ; 가 밖에 있다
        assertTrue(';' in TopSql.withoutLiterals("SELECT 'a\\'; DROP TABLE t; --'"))
        // MySQL은 \ 가 이스케이프라 같은 글이 한 문자열이다
        assertFalse(';' in TopSql.withoutLiterals("SELECT 'a\\'; DROP TABLE t; --'", mysql = true))
        assertFalse(';' in TopSql.withoutLiterals("SELECT \$\$a;b\$\$, \$tag\$c;d\$tag\$"))
        assertTrue(';' in TopSql.withoutLiterals("SELECT \$1; DROP TABLE t"))
        assertTrue("\$1" in TopSql.withoutLiterals("SELECT * FROM t WHERE a = \$1 AND b = '\$2'"))
        assertFalse("\$2" in TopSql.withoutLiterals("SELECT * FROM t WHERE a = \$1 AND b = '\$2'"))
        assertTrue(';' in TopSql.withoutLiterals("SELECT 'it''s'; DELETE FROM t"))
        // a$b$는 PostgreSQL 식별자라 달러 인용이 아니다: 그 뒤의 ; 가 보여야 한다
        assertTrue(';' in TopSql.withoutLiterals("SELECT 1 AS a\$b\$; DROP TABLE t; SELECT \$b\$x\$b\$"))
        // PostgreSQL의 # 은 주석이 아니라 연산자, ` 는 인용이 아니다
        assertTrue(';' in TopSql.withoutLiterals("SELECT 1 # 2; DROP TABLE t"))
        assertTrue(';' in TopSql.withoutLiterals("SELECT `a; DROP TABLE t; `"))
        assertFalse(';' in TopSql.withoutLiterals("SELECT `a;b` FROM t # ;", mysql = true))
    }

    @Test
    fun decodesOracleDates() {
        // 2026-12-02 10:15:03 = 78 7E 0C 02 0B 10 04
        assertEquals("2026-12-02 10:15:03", TopSql.oracleDate("787E0C020B1004"))
        assertEquals("2026-12-02 10:15:03.5", TopSql.oracleDate("787E0C020B10041DCD6500"))
        assertEquals(null, TopSql.oracleDate("78"))
    }
}
