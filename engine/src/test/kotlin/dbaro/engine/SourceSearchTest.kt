package dbaro.engine

import dbaro.engine.exec.SourceSearch
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** DB 서버 없이 확인할 수 있는 소스 검색 규칙 (대소문자, 낱말 단위, LIKE 패턴, 긴 줄 줄이기) */
class SourceSearchTest {
    @Test
    fun findsWithCaseAndWholeWord() {
        assertEquals(7, SourceSearch.find("  v := emp_id + 1;", "EMP_ID", matchCase = false, wholeWord = false))
        assertEquals(-1, SourceSearch.find("  v := emp_id + 1;", "EMP_ID", matchCase = true, wholeWord = false))
        // 낱말 단위: temp_id의 emp_id, emp_ids는 건너뛰고 뒤의 낱말을 찾는다
        assertEquals(18, SourceSearch.find("temp_id, emp_ids, emp_id", "emp_id", matchCase = false, wholeWord = true))
        assertEquals(-1, SourceSearch.find("SELECT emp_id_old FROM t", "emp_id", matchCase = false, wholeWord = true))
        // $, # 도 이름 글자 (Oracle)
        assertEquals(-1, SourceSearch.find("v_cnt\$x := 0;", "v_cnt", matchCase = false, wholeWord = true))
        // 찾는 글 끝이 기호면 그쪽은 경계를 보지 않는다
        assertEquals(0, SourceSearch.find("hr.emp", "hr.", matchCase = false, wholeWord = true))
        assertEquals(3, SourceSearch.find("-- 사원 테이블", "사원", matchCase = true, wholeWord = true))
    }

    @Test
    fun likePatternEscapesWildcards() {
        assertEquals("%EMP!_ID%", SourceSearch.likePattern("emp_id", upper = true))
        assertEquals("%100!%!!%", SourceSearch.likePattern("100%!", upper = false))
    }

    @Test
    fun longLinesAreCutAroundTheMatch() {
        val line = "x".repeat(1000) + "needle" + "y".repeat(1000)
        val text = SourceSearch.excerpt(line, 1000, 6)
        assertTrue(text.startsWith("…") && text.endsWith("…"), text)
        assertTrue(text.contains("needle"), text)
        assertTrue(text.length < 450, text.length.toString())
        assertEquals("short line", SourceSearch.excerpt("short line", 0, 5))
    }
}
