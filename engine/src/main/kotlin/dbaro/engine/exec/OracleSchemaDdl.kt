package dbaro.engine.exec

import java.sql.CallableStatement
import java.sql.Connection
import java.sql.Statement
import java.sql.Types

/**
 * Oracle 스키마 DDL을 객체 여럿 한꺼번에 만든다 (리버스 엔지니어링의 스키마 DDL).
 *
 * 객체마다 [Ddl.script]를 부르면 DBMS_METADATA 호출과 딕셔너리 조회가 객체당 열 번 가까이 DB를 오간다.
 * 특히 GET_DEPENDENT_DDL('OBJECT_GRANT')는 권한이 없어도 한 번에 0.1초쯤 걸려서 테이블이 수백 개면 몇 분이 된다.
 * 여기서는
 * - 본문: PL/SQL 블록 하나에서 [CHUNK]개씩 GET_DDL (사이마다 취소를 확인)
 * - 코멘트·인덱스·트리거·권한: 종류마다 OPEN/FETCH_DDL로 스키마 전체(고른 객체만이면 그 객체들)를 한 번에
 * - 객체 종류·인덱스 목록·시노님: 조회 한 번씩
 * 으로 줄인다. 스키마 전체 TABLE을 OPEN/FETCH_DDL로 받는 것은 GET_DDL을 하나씩 부르는 것보다 훨씬 느려서 쓰지 않는다.
 *
 * 만든 글은 [Ddl.script]와 같은 모양이다. 만들지 못한 객체(권한, 지원하지 않는 종류 등)는 결과에 넣지 않으므로
 * 부르는 쪽이 [Ddl.script]로 하나씩 만든다 (딕셔너리로 직접 만드는 대체 경로도 거기에 있다).
 */
internal object OracleSchemaDdl {
    private const val CHUNK = 25
    private const val RS = '\u001e'
    private const val US = '\u001f'

    /** 이름이 이보다 많거나 길면 고른 객체만 거르지 않고 스키마 전체를 받아 여기서 거른다 */
    private const val MAX_FILTER_CHARS = 8000

    /**
     * [names]의 DDL 글 (이름 → 글). [filtered]면 사용자가 고른 객체만이라 종속 객체도 그 이름들로만 받는다.
     * 취소되면 그때까지 만든 것만 돌려준다.
     */
    fun scripts(
        c: Connection, owner: String, names: List<String>, filtered: Boolean,
        cancelled: () -> Boolean, track: (Statement?) -> Unit,
    ): Map<String, String> {
        val types = objectTypes(c, owner)
        val wanted = names.distinct().filter { it in types }
        if (wanted.isEmpty() || cancelled()) return emptyMap()

        val relations = wanted.filter { types[it] in RELATIONS }
        val kinds = buildList {
            if (relations.isNotEmpty()) addAll(listOf("COMMENT", "INDEX", "TRIGGER"))
            add("OBJECT_GRANT")
        }
        val expr = if (filtered) nameFilter(wanted) else null
        val dependents = dependents(c, owner, kinds, expr, track) ?: return emptyMap()
        val indexNames = if (relations.isNotEmpty()) indexNames(c, owner) ?: return emptyMap() else emptyMap()
        val synonyms = synonyms(c, owner)

        // 종속 객체를 기준 객체 이름으로 모은다
        val comments = HashMap<String, MutableList<String>>()
        val indexes = HashMap<Pair<String?, String?>, String>()
        val triggers = HashMap<String, MutableList<String>>()
        val triggerBase = HashMap<Pair<String?, String?>, String>()
        val grants = HashMap<String, MutableList<String>>()
        for (d in dependents) {
            when (d.kind) {
                "COMMENT" -> commentTarget.find(d.text)?.takeIf { it.groupValues[1] == owner }
                    ?.let { comments.getOrPut(it.groupValues[2]) { ArrayList() }.add(d.text) }
                "INDEX" -> indexes[d.schema to d.name] = d.text
                "TRIGGER" -> {
                    // CREATE TRIGGER에만 기준 객체가 오고, 이어지는 ALTER TRIGGER ... ENABLE에는 이름만 온다
                    val base = d.base ?: triggerBase[d.schema to d.name] ?: continue
                    triggerBase[d.schema to d.name] = base
                    triggers.getOrPut(base) { ArrayList() }.add(d.text)
                }
                "OBJECT_GRANT" -> d.base?.let { grants.getOrPut(it) { ArrayList() }.add(d.text) }
            }
        }

        val result = LinkedHashMap<String, String>()
        for (chunk in wanted.chunked(CHUNK)) {
            if (cancelled()) break
            val mains = mainDdl(c, owner, chunk.map { it to types.getValue(it) }, track) ?: break
            if (mains.isEmpty()) break // 하나도 못 만들었다 (다른 스키마를 볼 권한이 없는 등) → 남은 것은 하나씩
            for ((name, main) in mains) {
                val type = types.getValue(name)
                val qualified = "${Ddl.doubleQuoted(owner)}.${Ddl.doubleQuoted(name)}"
                val builder = Ddl.Builder("$owner.$name ($type)")
                builder.main(main)
                // 객체 하나씩 받을 때(GET_DEPENDENT_DDL)처럼 컬럼 코멘트 다음에 테이블 코멘트
                if (type in RELATIONS) builder.section("Comments", comments[name].orEmpty().sortedBy { if (it.startsWith("COMMENT ON COLUMN")) 0 else 1 })
                if (type == "TABLE" || type == "MATERIALIZED VIEW") {
                    val list = indexNames[name].orEmpty().map { indexes[it] }
                    if (list.any { it == null }) continue // 받지 못한 인덱스가 있다 → 이 객체는 하나씩
                    builder.section("Indexes", list.filterNotNull())
                }
                if (type == "TABLE" || type == "VIEW") builder.section("Triggers", triggers[name].orEmpty())
                builder.section("Synonyms", synonyms[name].orEmpty().map { Ddl.oracleSynonym(it.first, it.second, qualified) })
                builder.section("Grants", grants[name].orEmpty())
                result[name] = builder.toString()
            }
        }
        return result
    }

    private val RELATIONS = setOf("TABLE", "VIEW", "MATERIALIZED VIEW")

    /** COMMENT ON TABLE|COLUMN|MATERIALIZED VIEW "스키마"."객체"[."컬럼"] */
    private val commentTarget = Regex("""COMMENT ON [A-Z ]*?"([^"]+)"\s*\.\s*"([^"]+)"""")

    private class Dependent(val kind: String, val schema: String?, val name: String?, val base: String?, val text: String)

    /** 이름마다 [Ddl.oracleTypeOrder]로 고른 종류 */
    private fun objectTypes(c: Connection, owner: String): Map<String, String> {
        val all = HashMap<String, MutableSet<String>>()
        c.prepareStatement(
            "SELECT OBJECT_NAME, OBJECT_TYPE FROM ALL_OBJECTS WHERE OWNER = ? AND OBJECT_TYPE IN " +
                Ddl.oracleTypeOrder.joinToString(", ", "(", ")") { "'$it'" },
        ).use { statement ->
            statement.setString(1, owner)
            statement.executeQuery().use { rs -> while (rs.next()) all.getOrPut(rs.getString(1)) { HashSet() }.add(rs.getString(2)) }
        }
        return all.mapValues { (_, types) -> Ddl.oracleTypeOrder.first { it in types } }
    }

    /** BASE_OBJECT_NAME_EXPR 값: IN ('A', 'B'). 너무 길면 null (스키마 전체를 받는다) */
    private fun nameFilter(names: List<String>): String? {
        val expr = names.joinToString(", ", "IN (", ")") { Ddl.sqlString(it) }
        return expr.takeIf { it.length <= MAX_FILTER_CHARS }
    }

    /**
     * 테이블마다 따로 만들 인덱스 (owner, 이름). 기본 키·고유 키 제약이 쓰는 인덱스는 테이블 DDL에 들어 있어서 뺀다 ([Ddl]과 같다).
     * 스키마 전체에서 ALL_CONSTRAINTS를 NOT EXISTS로 엮으면 테이블 150개에 십수 초가 걸려서, 한 번만 읽는 NOT IN으로 쓴다 (0.2초).
     */
    private fun indexNames(c: Connection, owner: String): Map<String, List<Pair<String?, String?>>>? = runCatching {
        val map = LinkedHashMap<String, MutableList<Pair<String?, String?>>>()
        c.prepareStatement(
            "SELECT i.TABLE_NAME, i.OWNER, i.INDEX_NAME FROM ALL_INDEXES i WHERE i.TABLE_OWNER = ? AND i.INDEX_TYPE <> 'LOB' " +
                "AND (i.OWNER, i.INDEX_NAME) NOT IN (SELECT k.INDEX_OWNER, k.INDEX_NAME FROM ALL_CONSTRAINTS k " +
                "WHERE k.OWNER = ? AND k.CONSTRAINT_TYPE IN ('P', 'U') AND k.INDEX_OWNER IS NOT NULL AND k.INDEX_NAME IS NOT NULL) " +
                "ORDER BY i.TABLE_NAME, i.INDEX_NAME",
        ).use { statement ->
            statement.setString(1, owner)
            statement.setString(2, owner)
            statement.executeQuery().use { rs ->
                while (rs.next()) map.getOrPut(rs.getString(1)) { ArrayList() }.add(rs.getString(2) to rs.getString(3))
            }
        }
        map
    }.getOrNull()

    /** 객체를 가리키는 시노님 (시노님 owner, 이름). PUBLIC이 먼저 ([Ddl]과 같다) */
    private fun synonyms(c: Connection, owner: String): Map<String, List<Pair<String, String>>> = runCatching {
        val map = HashMap<String, MutableList<Pair<String, String>>>()
        c.prepareStatement(
            "SELECT TABLE_NAME, OWNER, SYNONYM_NAME FROM ALL_SYNONYMS WHERE TABLE_OWNER = ? AND DB_LINK IS NULL " +
                "ORDER BY CASE WHEN OWNER = 'PUBLIC' THEN 0 ELSE 1 END, OWNER, SYNONYM_NAME",
        ).use { statement ->
            statement.setString(1, owner)
            statement.executeQuery().use { rs ->
                while (rs.next()) map.getOrPut(rs.getString(1)) { ArrayList() }.add(rs.getString(2) to rs.getString(3))
            }
        }
        map
    }.getOrDefault(emptyMap())

    /** 본문 DDL (이름 → 글). 만들지 못한 객체는 빠진다. 블록 자체가 실패하면 null */
    private fun mainDdl(c: Connection, owner: String, items: List<Pair<String, String>>, track: (Statement?) -> Unit): Map<String, String>? {
        val list = items.joinToString(RS.toString()) { (name, type) -> name + US + type.replace(' ', '_') }
        val text = runCatching { call(c, MAIN_BLOCK, track, list, owner) }.getOrElse { return null }
        val result = LinkedHashMap<String, String>()
        for (record in text.split(RS)) {
            val fields = record.split(US, limit = 3)
            if (fields.size == 3 && fields[0] == "M" && fields[2].isNotBlank()) result[fields[1]] = fields[2]
        }
        return result
    }

    /** 종속 객체 DDL. 어느 종류든 실패하면 null (그러면 모두 하나씩 만든다) */
    private fun dependents(c: Connection, owner: String, kinds: List<String>, expr: String?, track: (Statement?) -> Unit): List<Dependent>? {
        val text = runCatching { call(c, DEPENDENT_BLOCK, track, kinds.joinToString(","), owner, expr) }.getOrElse { return null }
        return text.split(RS).mapNotNull { record ->
            val fields = record.split(US, limit = 5)
            if (fields.size < 5) return@mapNotNull null
            Dependent(fields[0], fields[1].ifEmpty { null }, fields[2].ifEmpty { null }, fields[3].ifEmpty { null }, fields[4].trim())
                .takeIf { it.text.isNotEmpty() }
        }
    }

    /** IN 값들 다음의 마지막 자리가 CLOB 결과인 PL/SQL 블록을 실행한다. 실행 중에는 취소할 수 있게 알린다. */
    private fun call(c: Connection, block: String, track: (Statement?) -> Unit, vararg values: String?): String =
        c.prepareCall(block).use { call: CallableStatement ->
            values.forEachIndexed { index, value -> call.setString(index + 1, value) }
            val out = values.size + 1
            call.registerOutParameter(out, Types.CLOB)
            track(call)
            try {
                call.execute()
            } finally {
                track(null)
            }
            val clob = call.getClob(out) ?: return ""
            try {
                clob.getSubString(1, clob.length().toInt())
            } finally {
                runCatching { clob.free() }
            }
        }

    // 기록: RS 종류 US 이름 US 글  (M = DDL, E = 오류 메시지)
    private val MAIN_BLOCK = """
        DECLARE
            v_items VARCHAR2(32767) := ?;
            v_owner VARCHAR2(128) := ?;
            v_out   CLOB;
            v_pos   PLS_INTEGER := 1;
            v_stop  PLS_INTEGER;
            v_item  VARCHAR2(400);
            v_sep   PLS_INTEGER;
            v_name  VARCHAR2(128);
            v_ddl   CLOB;
            PROCEDURE put(s VARCHAR2) IS
            BEGIN
                IF s IS NOT NULL THEN DBMS_LOB.WRITEAPPEND(v_out, LENGTH(s), s); END IF;
            END;
        BEGIN
            DBMS_LOB.CREATETEMPORARY(v_out, TRUE);
            DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SQLTERMINATOR', TRUE);
            DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'PRETTY', TRUE);
            WHILE v_pos <= NVL(LENGTH(v_items), 0) LOOP
                v_stop := INSTR(v_items, CHR(30), v_pos);
                IF v_stop = 0 THEN v_stop := LENGTH(v_items) + 1; END IF;
                v_item := SUBSTR(v_items, v_pos, v_stop - v_pos);
                v_pos := v_stop + 1;
                v_sep := INSTR(v_item, CHR(31));
                v_name := SUBSTR(v_item, 1, v_sep - 1);
                BEGIN
                    v_ddl := DBMS_METADATA.GET_DDL(SUBSTR(v_item, v_sep + 1), v_name, v_owner);
                    put(CHR(30) || 'M' || CHR(31) || v_name || CHR(31));
                    IF v_ddl IS NOT NULL AND DBMS_LOB.GETLENGTH(v_ddl) > 0 THEN DBMS_LOB.APPEND(v_out, v_ddl); END IF;
                EXCEPTION WHEN OTHERS THEN
                    IF SQLCODE = -1013 THEN RAISE; END IF; -- 취소
                    put(CHR(30) || 'E' || CHR(31) || v_name || CHR(31) || SUBSTR(SQLERRM, 1, 2000));
                END;
            END LOOP;
            ? := v_out;
        END;
    """.trimIndent()

    // 기록: RS 종류 US 스키마 US 이름 US 기준 객체 US 글. 종류마다 OPEN/FETCH_DDL 한 번 (BASE_OBJECT_SCHEMA, 고른 객체면 BASE_OBJECT_NAME_EXPR)
    private val DEPENDENT_BLOCK = """
        DECLARE
            v_kinds VARCHAR2(200) := ?;
            v_owner VARCHAR2(128) := ?;
            v_expr  VARCHAR2(32767) := ?;
            v_out   CLOB;
            v_kind  VARCHAR2(30);
            v_pos   PLS_INTEGER := 1;
            v_stop  PLS_INTEGER;
            h       NUMBER;
            th      NUMBER;
            d       SYS.KU${'$'}_DDLS;
            PROCEDURE put(s VARCHAR2) IS
            BEGIN
                IF s IS NOT NULL THEN DBMS_LOB.WRITEAPPEND(v_out, LENGTH(s), s); END IF;
            END;
            FUNCTION parsed(items SYS.KU${'$'}_PARSED_ITEMS, name VARCHAR2) RETURN VARCHAR2 IS
            BEGIN
                IF items IS NOT NULL THEN
                    FOR j IN 1 .. items.COUNT LOOP
                        IF items(j).item = name THEN RETURN items(j).value; END IF;
                    END LOOP;
                END IF;
                RETURN NULL;
            END;
        BEGIN
            DBMS_LOB.CREATETEMPORARY(v_out, TRUE);
            WHILE v_pos <= LENGTH(v_kinds) LOOP
                v_stop := INSTR(v_kinds, ',', v_pos);
                IF v_stop = 0 THEN v_stop := LENGTH(v_kinds) + 1; END IF;
                v_kind := SUBSTR(v_kinds, v_pos, v_stop - v_pos);
                v_pos := v_stop + 1;
                h := DBMS_METADATA.OPEN(v_kind);
                BEGIN
                    DBMS_METADATA.SET_FILTER(h, 'BASE_OBJECT_SCHEMA', v_owner);
                    IF v_expr IS NOT NULL THEN DBMS_METADATA.SET_FILTER(h, 'BASE_OBJECT_NAME_EXPR', v_expr); END IF;
                    DBMS_METADATA.SET_PARSE_ITEM(h, 'SCHEMA');
                    DBMS_METADATA.SET_PARSE_ITEM(h, 'NAME');
                    DBMS_METADATA.SET_PARSE_ITEM(h, 'BASE_OBJECT_NAME');
                    th := DBMS_METADATA.ADD_TRANSFORM(h, 'DDL');
                    DBMS_METADATA.SET_TRANSFORM_PARAM(th, 'SQLTERMINATOR', TRUE);
                    DBMS_METADATA.SET_TRANSFORM_PARAM(th, 'PRETTY', TRUE);
                    LOOP
                        d := DBMS_METADATA.FETCH_DDL(h);
                        EXIT WHEN d IS NULL;
                        FOR i IN 1 .. d.COUNT LOOP
                            put(CHR(30) || v_kind || CHR(31) || parsed(d(i).parsedItems, 'SCHEMA') || CHR(31)
                                || parsed(d(i).parsedItems, 'NAME') || CHR(31) || parsed(d(i).parsedItems, 'BASE_OBJECT_NAME') || CHR(31));
                            IF d(i).ddlText IS NOT NULL AND DBMS_LOB.GETLENGTH(d(i).ddlText) > 0 THEN
                                DBMS_LOB.APPEND(v_out, d(i).ddlText);
                            END IF;
                        END LOOP;
                    END LOOP;
                    DBMS_METADATA.CLOSE(h);
                EXCEPTION WHEN OTHERS THEN
                    BEGIN DBMS_METADATA.CLOSE(h); EXCEPTION WHEN OTHERS THEN NULL; END;
                    RAISE;
                END;
            END LOOP;
            ? := v_out;
        END;
    """.trimIndent()
}
