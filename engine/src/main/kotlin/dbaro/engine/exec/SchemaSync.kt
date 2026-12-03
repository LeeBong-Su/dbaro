package dbaro.engine.exec

import dbaro.engine.exec.SchemaModel.Column
import dbaro.engine.exec.SchemaModel.Constraint
import dbaro.engine.exec.SchemaModel.Index
import dbaro.engine.exec.SchemaModel.Routine
import dbaro.engine.exec.SchemaModel.Sequence
import dbaro.engine.exec.SchemaModel.Snapshot
import dbaro.engine.exec.SchemaModel.Table
import dbaro.engine.exec.SchemaModel.Trigger
import dbaro.engine.exec.SchemaModel.View
import dbaro.engine.exec.SqlText.Family
import java.sql.Connection

/**
 * 원본의 실제 DDL (F4 DDL과 같은 경로). 새로 만드는 객체에 쓴다.
 * 없으면(권한, Tibero, 단위 테스트) null이고 그때는 비교 모델로 만든다.
 */
internal interface SourceDdl {
    /** Oracle DBMS_METADATA.GET_DDL('TABLE'): 외래 키 빼고, 저장소 절은 옵션대로 */
    fun oracleTable(name: String): String? = null
    fun oracleIndex(name: String): String? = null
    fun oracleMview(name: String): String? = null
    /** PostgreSQL 분할 테이블의 파티션: (이름, FOR VALUES …, 하위 PARTITION BY …) */
    fun postgresPartitions(table: String): List<Triple<String, String, String?>> = emptyList()
    /** MySQL SHOW CREATE TABLE / VIEW */
    fun mysqlTable(name: String): String? = null
    fun mysqlView(name: String): String? = null
    fun close() {}
}

/** 원본 연결에서 읽는 [SourceDdl]. 원본 세션 스레드에서만 부른다. */
internal class ConnectionDdl(private val type: String, private val c: Connection, private val schema: String, includeStorage: Boolean) : SourceDdl {
    private val oracleReady: Boolean = type == "oracle" && runCatching {
        val storage = if (includeStorage) "TRUE" else "FALSE"
        c.prepareCall(
            "BEGIN " +
                "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SQLTERMINATOR', TRUE); " +
                "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'PRETTY', TRUE); " +
                "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SEGMENT_ATTRIBUTES', $storage); " +
                "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'STORAGE', $storage); " +
                "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'TABLESPACE', $storage); " +
                "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'REF_CONSTRAINTS', FALSE); " +
                "END;",
        ).use { it.execute() }
    }.isSuccess

    private fun string(sql: String, vararg params: String): String? = runCatching {
        c.prepareStatement(sql).use { st ->
            params.forEachIndexed { i, p -> st.setString(i + 1, p) }
            st.executeQuery().use { rs -> if (rs.next()) rs.getString(1) else null }
        }
    }.getOrNull()

    /** DBMS_METADATA 글: 두 번째 문장부터 붙는 앞 공백을 뗀다 ([Ddl]과 같다) */
    private fun metadata(kind: String, name: String): String? =
        if (!oracleReady) null
        else string("SELECT DBMS_METADATA.GET_DDL(?, ?, ?) FROM DUAL", kind, name, schema)
            ?.replace(Regex("\n[ \t]+(?=(CREATE|COMMENT|ALTER|GRANT) )"), "\n")
            ?.let { SqlText.tidy(it).replace(Regex("\\s+;$"), ";") }?.takeIf { it.isNotEmpty() }

    override fun oracleTable(name: String) = metadata("TABLE", name)
    override fun oracleIndex(name: String) = metadata("INDEX", name)
    override fun oracleMview(name: String) = metadata("MATERIALIZED_VIEW", name)

    override fun postgresPartitions(table: String): List<Triple<String, String, String?>> = runCatching {
        c.prepareStatement(
            "SELECT c.relname, pg_get_expr(c.relpartbound, c.oid), CASE WHEN c.relkind = 'p' THEN pg_get_partkeydef(c.oid) END " +
                "FROM pg_inherits h JOIN pg_class c ON c.oid = h.inhrelid JOIN pg_class p ON p.oid = h.inhparent " +
                "JOIN pg_namespace n ON n.oid = p.relnamespace WHERE n.nspname = ? AND p.relname = ? ORDER BY c.relname",
        ).use { st ->
            st.setString(1, schema)
            st.setString(2, table)
            st.executeQuery().use { rs ->
                buildList { while (rs.next()) add(Triple(rs.getString(1), rs.getString(2), rs.getString(3))) }
            }
        }
    }.getOrDefault(emptyList())

    private fun showCreate(kind: String, name: String): String? = runCatching {
        c.createStatement().use { st ->
            st.executeQuery("SHOW CREATE $kind ${SchemaModel.quote(schema)}.${SchemaModel.quote(name)}").use { rs ->
                if (rs.next()) rs.getString(2) else null
            }
        }
    }.getOrNull()

    override fun mysqlTable(name: String) = showCreate("TABLE", name)
    override fun mysqlView(name: String) = showCreate("VIEW", name)

    override fun close() {
        if (oracleReady) runCatching {
            c.prepareCall("BEGIN DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'DEFAULT', TRUE); END;").use { it.execute() }
        }
    }
}

/**
 * 맞추는 문장과 나란히 볼 DDL을 DB 문법으로 만든다. 대상(tgt)을 원본(src)에 맞춘다.
 * - 문장(statement): 원본 스키마로 한정한 이름은 대상 스키마로 바꾸고, 객체 이름은 늘 대상 스키마로 한정한다
 * - 보기(display): 자기 스키마 한정자를 뺀 글 (두 스키마 이름이 달라도 같은 글이 되게)
 */
internal abstract class SyncDialect(val src: Snapshot, val tgt: Snapshot, val o: SchemaCompare.Options, val ddl: SourceDdl) {
    abstract val family: Family

    /** 문장에 쓰는 이름 (늘 올바른 따옴표) */
    abstract fun quote(name: String): String

    /** 보기용 이름 (필요할 때만 따옴표) */
    open fun show(name: String): String = quote(name)

    fun target(name: String) = quote(tgt.schema) + "." + quote(name)

    fun neutral(side: Snapshot, text: String?): String = SqlText.requalify(text.orEmpty(), side.schema, null, family)
    fun remap(text: String?): String = SqlText.requalify(text.orEmpty(), src.schema, quote(tgt.schema), family)

    /** 기본값·CHECK·인덱스 식: 공백·대소문자·바깥 괄호 차이는 늘 무시 */
    fun expr(side: Snapshot, text: String?): String =
        if (text == null) "" else SqlText.normalized(SqlText.stripParens(neutral(side, text)), family, ignoreWhitespace = true, ignoreCase = true)

    /** 뷰·루틴·트리거 본문: 옵션대로 */
    fun body(side: Snapshot, text: String?): String = SqlText.normalized(neutral(side, text), family, o.ignoreWhitespace, o.ignoreCase)

    fun literal(text: String?): String = if (text == null) "NULL" else "'" + text.replace("'", "''") + "'"

    open fun sameName(a: String, b: String) = a == b

    // ---------------------------------------------------------------------
    // 컬럼

    /** 이름·코멘트·위치를 뺀 컬럼 정의 (비교용) */
    open fun columnSignature(side: Snapshot, c: Column): String = listOf(
        c.type.lowercase(), c.nullable, expr(side, c.default), c.identity, expr(side, c.generated), c.generatedKind,
        c.collation, c.onUpdate?.lowercase(),
    ).joinToString("|")

    /** 변경 목록에 보이는 컬럼 정의 (이름 없이) */
    open fun columnSummary(side: Snapshot, table: Table, c: Column): String = columnDefinition(side, table, c, statement = false)
        .removePrefix(show(c.name)).trim()

    /** 컬럼 정의. statement면 원본 글을 대상 스키마로 바꾼다 */
    abstract fun columnDefinition(side: Snapshot, table: Table, c: Column, statement: Boolean): String

    /** 새 컬럼의 자리 (MySQL만 쓴다): after가 null이면 맨 앞 */
    class Place(val after: String?)

    abstract fun addColumn(table: Table, c: Column, place: Place): List<String>
    /** 대상 컬럼(old)을 원본(new)처럼. 할 수 없는 부분은 주석 */
    abstract fun modifyColumn(table: Table, new: Column, old: Column): List<String>
    abstract fun dropColumn(table: Table, c: Column): String

    /** 컬럼 코멘트가 컬럼 정의에 들어 있는 DB (MySQL): 코멘트도 MODIFY로 */
    open val commentInColumn = false
    open fun columnComment(table: Table, c: Column): String =
        "COMMENT ON COLUMN ${target(table.name)}.${quote(c.name)} IS ${literal(c.comment ?: "")};"

    open fun tableComment(table: Table): String = "COMMENT ON TABLE ${target(table.name)} IS ${literal(table.comment ?: "")};"

    /** 컬럼 순서 (MySQL만 바꿀 수 있다). 다른 DB는 null */
    open fun moveColumn(table: Table, c: Column, place: Place): String? = null

    // ---------------------------------------------------------------------
    // 제약 조건·인덱스

    /** 이름을 뺀 제약 조건 (비교용) */
    open fun constraintSignature(side: Snapshot, table: Table, k: Constraint): String {
        val ref = if (k.kind == 'R') refName(side, k, statement = false) else ""
        return listOf(
            k.kind, k.columns.joinToString(",") { it.lowercase() }, ref, k.refColumns.joinToString(",") { it.lowercase() },
            k.onDelete, k.onUpdate, k.deferrable, expr(side, k.condition), k.enabled,
        ).joinToString("|")
    }

    fun hideName(k: Constraint) = o.ignoreSystemNames && k.systemName

    /** 참조하는 테이블: 같은 스키마면 statement일 때 대상 스키마로, 보기일 때는 이름만 */
    fun refName(side: Snapshot, k: Constraint, statement: Boolean): String {
        val table = k.refTable ?: "?"
        val same = k.refSchema == null || (if (family == Family.MYSQL) k.refSchema.equals(side.schema, true) else k.refSchema == side.schema)
        return when {
            same && statement -> target(table)
            same -> show(table)
            else -> quote(k.refSchema!!) + "." + quote(table)
        }
    }

    /** CONSTRAINT 절 (테이블 정의 안, ALTER TABLE ADD 뒤) */
    abstract fun constraintClause(side: Snapshot, table: Table, k: Constraint, statement: Boolean, named: Boolean = !hideName(k)): String
    open fun addConstraint(table: Table, k: Constraint): String = "ALTER TABLE ${target(table.name)} ADD ${constraintClause(src, table, k, true)};"
    open fun dropConstraint(table: Table, k: Constraint): String = "ALTER TABLE ${target(table.name)} DROP CONSTRAINT ${quote(k.name)};"
    open fun modifyConstraint(table: Table, new: Constraint, old: Constraint): List<String> = listOf(dropConstraint(table, old), addConstraint(table, new))
    /** 이름만 바꾸기. 할 수 없으면 null (지우고 다시 만든다) */
    open fun renameConstraint(table: Table, old: Constraint, new: Constraint): String? =
        "ALTER TABLE ${target(table.name)} RENAME CONSTRAINT ${quote(old.name)} TO ${quote(new.name)};"

    open fun indexSignature(side: Snapshot, i: Index): String =
        listOf(i.unique, i.kind?.lowercase(), i.columns.joinToString(",") { expr(side, it) }, i.extra).joinToString("|")

    abstract fun indexDisplay(side: Snapshot, table: Table, i: Index): String
    abstract fun createIndex(table: Table, i: Index): String
    abstract fun dropIndex(table: Table, i: Index): String
    abstract fun renameIndex(table: Table, old: Index, new: Index): String?

    // ---------------------------------------------------------------------
    // 테이블

    /** 새 테이블 본문 (외래 키는 [inlineForeignKeys]가 아니면 따로) */
    abstract fun createTable(table: Table): List<String>
    open val inlineForeignKeys = false
    /** 새 테이블에 따로 붙이는 코멘트 (MySQL은 본문에 들어 있다) */
    open fun createComments(table: Table): List<String> = buildList {
        table.comment?.let { add(tableComment(table)) }
        table.columns.filter { it.comment != null }.forEach { add(columnComment(table, it)) }
    }
    open fun dropTable(table: Table): String = "DROP TABLE ${target(table.name)};"
    /** 테이블 옵션을 맞추는 문장. 할 수 없으면 null */
    open fun alterOption(table: Table, key: String, value: String?): String? = null

    /** 나란히 보는 테이블 DDL. 순서는 짝지은 순서대로 받는다 */
    fun tableDisplay(side: Snapshot, table: Table, columns: List<Column>, constraints: List<Pair<Constraint, Boolean>>, indexes: List<Index>): String {
        val lines = ArrayList<String>()
        columns.forEach { lines.add("    " + columnDefinition(side, table, it, statement = false)) }
        constraints.forEach { (k, named) -> lines.add("    " + constraintClause(side, table, k, statement = false, named = named)) }
        val out = StringBuilder(tableHead(table) + " (\n" + lines.joinToString(",\n") + "\n)" + tableTail(table) + ";")
        indexes.forEach { out.append("\n").append(indexDisplay(side, table, it)).append(";") }
        val comments = displayComments(table, columns)
        if (comments.isNotEmpty()) out.append("\n\n").append(comments.joinToString("\n"))
        return out.toString()
    }

    open fun tableHead(table: Table) = "CREATE TABLE ${show(table.name)}"
    open fun tableTail(table: Table): String = buildString {
        table.options.values.forEach { append("\n").append(it) }
        table.partition?.let { append("\n").append(it) }
    }

    open fun displayComments(table: Table, columns: List<Column>): List<String> = buildList {
        if (!o.compareComments) return@buildList
        table.comment?.let { add("COMMENT ON TABLE ${show(table.name)} IS ${literal(it)};") }
        columns.filter { it.comment != null }.forEach { add("COMMENT ON COLUMN ${show(table.name)}.${show(it.name)} IS ${literal(it.comment)};") }
    }

    // ---------------------------------------------------------------------
    // 뷰

    open fun viewSignature(side: Snapshot, v: View): String =
        listOf(body(side, v.definition), v.materialized, v.options.values.joinToString(" ")).joinToString("|")

    abstract fun viewDisplay(side: Snapshot, v: View): String
    abstract fun createView(v: View, existing: View?): List<String>
    open fun dropView(v: View): String = "DROP ${if (v.materialized) "MATERIALIZED VIEW" else "VIEW"} ${target(v.name)};"
    open fun viewComment(v: View): String =
        "COMMENT ON ${if (v.materialized) "MATERIALIZED VIEW" else "TABLE"} ${target(v.name)} IS ${literal(v.comment ?: "")};"
    open fun viewColumnComment(v: View, column: String, comment: String?): String =
        "COMMENT ON COLUMN ${target(v.name)}.${quote(column)} IS ${literal(comment ?: "")};"
    open val viewComments = true

    // ---------------------------------------------------------------------
    // 시퀀스

    open fun sequenceSignature(s: Sequence) = listOf(s.type, s.increment, s.min, s.max, s.cache, s.cycle, s.order).joinToString("|")
    abstract fun sequenceDisplay(s: Sequence): String
    abstract fun createSequence(s: Sequence): String
    abstract fun alterSequence(new: Sequence, old: Sequence): String
    open fun dropSequence(s: Sequence): String = "DROP SEQUENCE ${target(s.name)};"

    // ---------------------------------------------------------------------
    // 루틴·트리거

    open fun routineSource(side: Snapshot, r: Routine): String = r.source
    open fun routineBodySource(side: Snapshot, r: Routine): String? = r.body
    fun routineSignature(side: Snapshot, r: Routine) = body(side, routineSource(side, r))
    fun routineBodySignature(side: Snapshot, r: Routine) = body(side, routineBodySource(side, r))
    abstract fun routineDisplay(side: Snapshot, r: Routine): String
    /** 루틴을 만들거나 바꾸는 문장. Oracle 패키지는 스펙만 (본문은 [createRoutineBody]) */
    abstract fun createRoutine(r: Routine, existing: Routine?): List<String>
    open fun createRoutineBody(r: Routine): String? = null
    abstract fun dropRoutine(r: Routine): String

    fun triggerSignature(side: Snapshot, t: Trigger) = body(side, triggerSource(side, t)) + "|" + t.table?.lowercase()
    open fun triggerSource(side: Snapshot, t: Trigger) = t.source
    abstract fun triggerDisplay(side: Snapshot, t: Trigger): String
    abstract fun createTrigger(t: Trigger, existing: Trigger?): List<String>
    abstract fun setTriggerEnabled(t: Trigger, enabled: Boolean): String?
    abstract fun dropTrigger(t: Trigger): String

    // ---------------------------------------------------------------------

    abstract fun prologue(): List<String>
    open fun epilogue(): List<String> = emptyList()

    companion object {
        /** 처음 맞는 곳만 바꾼다 (바꿀 글을 그대로 넣는다) */
        fun replaceFirst(regex: Regex, text: String, transform: (MatchResult) -> String): String {
            val m = regex.find(text) ?: return text
            return text.substring(0, m.range.first) + transform(m) + text.substring(m.range.last + 1)
        }

        fun of(src: Snapshot, tgt: Snapshot, o: SchemaCompare.Options, ddl: SourceDdl): SyncDialect = when (src.family) {
            Family.ORACLE -> OracleSync(src, tgt, o, ddl)
            Family.POSTGRES -> PostgresSync(src, tgt, o, ddl)
            Family.MYSQL -> MySqlSync(src, tgt, o, ddl)
        }
    }
}

// =========================================================================
// Oracle·Tibero

internal class OracleSync(src: Snapshot, tgt: Snapshot, o: SchemaCompare.Options, ddl: SourceDdl) : SyncDialect(src, tgt, o, ddl) {
    override val family = Family.ORACLE

    override fun quote(name: String) = Ddl.doubleQuoted(name)
    override fun show(name: String) = if (Regex("^[A-Z][A-Z0-9_$#]*$").matches(name)) name else quote(name)

    override fun columnDefinition(side: Snapshot, table: Table, c: Column, statement: Boolean): String = buildString {
        append(if (statement) quote(c.name) else show(c.name)).append(' ').append(c.type)
        val text = { t: String? -> if (statement) remap(t) else neutral(side, t) }
        when {
            c.identity != null -> append(" GENERATED ${c.identity} AS IDENTITY")
            c.generated != null -> append(" GENERATED ALWAYS AS (${SqlText.stripParens(text(c.generated))}) VIRTUAL")
            c.default != null -> append(" DEFAULT ").append(text(c.default))
        }
        if (!c.nullable) append(" NOT NULL")
    }

    override fun addColumn(table: Table, c: Column, place: Place) =
        listOf("ALTER TABLE ${target(table.name)} ADD (${columnDefinition(src, table, c, true)});")

    override fun modifyColumn(table: Table, new: Column, old: Column): List<String> {
        val out = ArrayList<String>()
        if (new.identity != old.identity || expr(src, new.generated) != expr(tgt, old.generated)) {
            out.add("-- ${quote(new.name)}: change the identity or virtual column definition by hand (recreate the column)")
        }
        val parts = ArrayList<String>()
        if (!new.type.equals(old.type, true)) parts.add(new.type)
        if (new.identity == null && new.generated == null && expr(src, new.default) != expr(tgt, old.default)) {
            parts.add("DEFAULT " + (new.default?.let { remap(it) } ?: "NULL"))
        }
        if (new.nullable != old.nullable) parts.add(if (new.nullable) "NULL" else "NOT NULL")
        if (parts.isNotEmpty()) out.add("ALTER TABLE ${target(table.name)} MODIFY (${quote(new.name)} ${parts.joinToString(" ")});")
        return out
    }

    override fun dropColumn(table: Table, c: Column) = "ALTER TABLE ${target(table.name)} DROP COLUMN ${quote(c.name)};"

    override fun constraintClause(side: Snapshot, table: Table, k: Constraint, statement: Boolean, named: Boolean): String = buildString {
        if (named) append("CONSTRAINT ").append(if (statement) quote(k.name) else show(k.name)).append(' ')
        val cols = { list: List<String> -> list.joinToString(", ") { if (statement) quote(it) else show(it) } }
        when (k.kind) {
            'P' -> append("PRIMARY KEY (${cols(k.columns)})")
            'U' -> append("UNIQUE (${cols(k.columns)})")
            'C' -> append("CHECK (${if (statement) remap(k.condition) else neutral(side, k.condition)})")
            'R' -> {
                append("FOREIGN KEY (${cols(k.columns)}) REFERENCES ${refName(side, k, statement)} (${cols(k.refColumns)})")
                k.onDelete?.let { append(" ON DELETE ").append(it) }
            }
        }
        k.deferrable?.let { append(' ').append(it) }
        if (!k.enabled) append(" DISABLE")
    }

    override fun indexDisplay(side: Snapshot, table: Table, i: Index): String = indexText(i, show(i.name), show(table.name)) { neutral(side, it) }

    private fun indexText(i: Index, name: String, table: String, text: (String) -> String): String = buildString {
        append("CREATE ")
        if (i.unique) append("UNIQUE ")
        if (i.kind == "BITMAP") append("BITMAP ")
        append("INDEX ").append(name).append(" ON ").append(table)
        append(" (").append(i.columns.joinToString(", ") { text(it) }).append(")")
        if (i.kind == "DOMAIN") append(" -- domain index: see the database DDL")
        i.extra?.let { append(' ').append(it) }
    }

    override fun createIndex(table: Table, i: Index): String =
        ddl.oracleIndex(i.name)?.let { remap(it) } ?: (indexText(i, target(i.name), target(table.name)) { remap(it) } + ";")

    override fun dropIndex(table: Table, i: Index) = "DROP INDEX ${target(i.name)};"
    override fun renameIndex(table: Table, old: Index, new: Index) = "ALTER INDEX ${target(old.name)} RENAME TO ${quote(new.name)};"

    override fun dropTable(table: Table) = "DROP TABLE ${target(table.name)} CASCADE CONSTRAINTS;"

    override fun createTable(table: Table): List<String> {
        ddl.oracleTable(table.name)?.let { return listOf(remap(it)) }
        val lines = table.columns.map { "    " + columnDefinition(src, table, it, true) } +
            table.constraints.filter { it.kind != 'R' }.map { "    " + constraintClause(src, table, it, true) }
        val temporary = table.options["temporary"]
        val head = if (temporary != null) "CREATE GLOBAL TEMPORARY TABLE" else "CREATE TABLE"
        val tail = buildString {
            if (temporary != null) append("\n").append(temporary.removePrefix("GLOBAL TEMPORARY "))
            table.options["organization"]?.let { append("\n").append(it) }
        }
        val out = mutableListOf("$head ${target(table.name)} (\n${lines.joinToString(",\n")}\n)$tail;")
        table.partition?.let { out.add("-- ${table.name} is partitioned in the source (${it}): add the partitions by hand") }
        return out
    }

    override fun tableHead(table: Table) =
        if (table.options["temporary"] != null) "CREATE GLOBAL TEMPORARY TABLE ${show(table.name)}" else "CREATE TABLE ${show(table.name)}"

    override fun tableTail(table: Table): String = buildString {
        table.options["temporary"]?.let { append("\n").append(it.removePrefix("GLOBAL TEMPORARY ")) }
        table.options["organization"]?.let { append("\n").append(it) }
        table.partition?.let { append("\n").append(it) }
    }

    override fun viewDisplay(side: Snapshot, v: View): String = buildString {
        if (v.materialized) {
            append("CREATE MATERIALIZED VIEW ${show(v.name)}")
            v.options["refresh"]?.let { append("\n").append(it) }
            append(" AS\n").append(SqlText.tidy(neutral(side, v.definition)))
        } else {
            append("CREATE OR REPLACE VIEW ${show(v.name)} (${v.columns.joinToString(", ") { show(it) }}) AS\n")
            append(SqlText.tidy(neutral(side, v.definition)))
        }
        append(";")
    }

    override fun viewSignature(side: Snapshot, v: View) = super.viewSignature(side, v) + "|" + v.columns.joinToString(",")

    override fun createView(v: View, existing: View?): List<String> {
        if (v.materialized) {
            val create = ddl.oracleMview(v.name)?.let { remap(it) }
                ?: ("CREATE MATERIALIZED VIEW ${target(v.name)}" + (v.options["refresh"]?.let { "\n$it" } ?: "") +
                    " AS\n" + remap(v.definition).trim().removeSuffix(";") + ";")
            return listOfNotNull(existing?.let { dropView(it) }, create)
        }
        return listOf(
            "CREATE OR REPLACE VIEW ${target(v.name)} (${v.columns.joinToString(", ") { quote(it) }}) AS\n" +
                remap(v.definition).trim().removeSuffix(";") + ";",
        )
    }

    override fun sequenceDisplay(s: Sequence) = "CREATE SEQUENCE ${show(s.name)}${sequenceOptions(s)};"

    private fun sequenceOptions(s: Sequence, old: Sequence? = null): String = buildString {
        if (old == null || s.increment != old.increment) append(" INCREMENT BY ${s.increment}")
        if (old == null || s.min != old.min) s.min?.let { append(" MINVALUE $it") }
        if (old == null || s.max != old.max) s.max?.let { append(" MAXVALUE $it") }
        if (old == null || s.cache != old.cache) append(if (s.cache == null || s.cache == "0") " NOCACHE" else " CACHE ${s.cache}")
        if (old == null || s.cycle != old.cycle) append(if (s.cycle) " CYCLE" else " NOCYCLE")
        if (old == null || s.order != old.order) append(if (s.order == true) " ORDER" else " NOORDER")
    }

    override fun createSequence(s: Sequence) =
        "CREATE SEQUENCE ${target(s.name)}${sequenceOptions(s)}" + (s.start?.let { " START WITH $it" } ?: "") + ";"

    override fun alterSequence(new: Sequence, old: Sequence) = "ALTER SEQUENCE ${target(new.name)}${sequenceOptions(new, old)};"

    private fun header(kind: String) = Regex(
        "^(\\s*(?:(?:NON)?EDITIONABLE\\s+)?" + kind.split(' ').joinToString("\\s+") { Regex.escape(it) } +
            "\\s+)((?:\"[^\"]+\"|[A-Za-z][\\w$#]*)\\s*\\.\\s*)?(\"[^\"]+\"|[A-Za-z][\\w$#]*)",
        RegexOption.IGNORE_CASE,
    )

    /** 머리의 공백을 하나로 (ALL_SOURCE는 만들 때 쓴 "스키마."를 공백으로 바꿔 둔다) */
    private fun head(m: MatchResult) = m.groupValues[1].trim().replace(Regex("\\s+"), " ") + " "

    /** PL/SQL 머리의 이름을 대상 스키마로 한정한다: PROCEDURE x → PROCEDURE "S"."X" */
    private fun qualified(source: String, kind: String, name: String): String =
        replaceFirst(header(kind), source) { m -> head(m) + target(name) }

    /** 비교·보기용 머리: 스키마 없이 이름만 (scott.p, "SCOTT"."P", p 모두 P) */
    private fun plain(source: String, kind: String, name: String): String =
        replaceFirst(header(kind), source) { m -> head(m) + show(name) }

    override fun routineSource(side: Snapshot, r: Routine) = plain(r.source, r.kind, r.name)
    override fun routineBodySource(side: Snapshot, r: Routine) = r.body?.let { plain(it, "${r.kind} BODY", r.name) }
    override fun triggerSource(side: Snapshot, t: Trigger) = plain(t.source, "TRIGGER", t.name)

    private fun plsql(text: String) = "CREATE OR REPLACE " + text.trim().removeSuffix("/").trimEnd() + "\n/"

    override fun routineDisplay(side: Snapshot, r: Routine): String = buildString {
        append("CREATE OR REPLACE ").append(SqlText.tidy(neutral(side, routineSource(side, r))))
        routineBodySource(side, r)?.let { append("\n/\n\nCREATE OR REPLACE ").append(SqlText.tidy(neutral(side, it))) }
        append("\n/")
    }

    override fun createRoutine(r: Routine, existing: Routine?) = listOf(plsql(qualified(remap(r.source), r.kind, r.name)))

    override fun createRoutineBody(r: Routine): String? = r.body?.let { plsql(qualified(remap(it), "${r.kind} BODY", r.name)) }

    override fun dropRoutine(r: Routine) = "DROP ${r.kind} ${target(r.name)};"

    override fun triggerDisplay(side: Snapshot, t: Trigger): String =
        "CREATE OR REPLACE " + SqlText.tidy(neutral(side, triggerSource(side, t))) + "\n/" +
            (if (!t.enabled) "\nALTER TRIGGER ${show(t.name)} DISABLE;" else "")

    override fun createTrigger(t: Trigger, existing: Trigger?): List<String> = listOfNotNull(
        plsql(qualified(remap(t.source), "TRIGGER", t.name)),
        if (!t.enabled) setTriggerEnabled(t, false) else null,
    )

    override fun setTriggerEnabled(t: Trigger, enabled: Boolean) = "ALTER TRIGGER ${target(t.name)} ${if (enabled) "ENABLE" else "DISABLE"};"
    override fun dropTrigger(t: Trigger) = "DROP TRIGGER ${target(t.name)};"

    // 스키마 이름 없이 쓴 이름(뷰 본문, 트리거의 ON 테이블)이 대상 스키마를 가리키게
    override fun prologue() = listOf("ALTER SESSION SET CURRENT_SCHEMA = ${quote(tgt.schema)};")
}

// =========================================================================
// PostgreSQL

internal class PostgresSync(src: Snapshot, tgt: Snapshot, o: SchemaCompare.Options, ddl: SourceDdl) : SyncDialect(src, tgt, o, ddl) {
    override val family = Family.POSTGRES

    override fun quote(name: String) =
        if (Regex("^[a-z_][a-z0-9_$]*$").matches(name) && name !in reserved) name else Ddl.doubleQuoted(name)

    override fun columnDefinition(side: Snapshot, table: Table, c: Column, statement: Boolean): String = buildString {
        append(quote(c.name)).append(' ').append(if (statement) remap(c.type) else neutral(side, c.type))
        c.collation?.let { append(" COLLATE ").append(it) }
        val text = { t: String? -> if (statement) remap(t) else neutral(side, t) }
        when {
            c.identity == "ALWAYS" || c.identity == "BY DEFAULT" -> append(" GENERATED ${c.identity} AS IDENTITY")
            c.generated != null -> append(" GENERATED ALWAYS AS (${SqlText.stripParens(text(c.generated))}) STORED")
            c.default != null -> append(" DEFAULT ").append(text(c.default))
        }
        if (!c.nullable && c.identity != "ALWAYS" && c.identity != "BY DEFAULT") append(" NOT NULL")
    }

    override fun columnSignature(side: Snapshot, c: Column): String =
        listOf(neutral(side, c.type).lowercase(), c.nullable || c.identity in listOf("ALWAYS", "BY DEFAULT"), expr(side, c.default), c.identity,
            expr(side, c.generated), c.collation).joinToString("|")

    override fun addColumn(table: Table, c: Column, place: Place) =
        listOf("ALTER TABLE ${target(table.name)} ADD COLUMN ${columnDefinition(src, table, c, true)};")

    override fun modifyColumn(table: Table, new: Column, old: Column): List<String> {
        val actions = ArrayList<String>()
        val out = ArrayList<String>()
        val column = quote(new.name)
        val newType = remap(new.type)
        if (new.identity == "SERIAL" || old.identity == "SERIAL") {
            if (new.identity != old.identity) out.add("-- $column: change serial to or from another kind of column by hand")
        }
        if (!neutral(src, new.type).equals(neutral(tgt, old.type), true) || new.collation != old.collation) {
            val baseChanged = baseType(neutral(src, new.type)) != baseType(neutral(tgt, old.type))
            val type = when (new.type) {
                "serial" -> "integer"
                "bigserial" -> "bigint"
                "smallserial" -> "smallint"
                else -> newType
            }
            actions.add("ALTER COLUMN $column TYPE $type" + (new.collation?.let { " COLLATE $it" } ?: "") +
                if (baseChanged) " USING $column::$type" else "")
        }
        if (new.generated != null || old.generated != null) {
            if (expr(src, new.generated) != expr(tgt, old.generated)) out.add("-- $column: change the generated column expression by hand")
        } else if (new.identity != "SERIAL" && old.identity != "SERIAL") {
            val identities = listOf("ALWAYS", "BY DEFAULT")
            when {
                new.identity in identities && old.identity !in identities -> {
                    if (old.default != null) actions.add("ALTER COLUMN $column DROP DEFAULT")
                    actions.add("ALTER COLUMN $column ADD GENERATED ${new.identity} AS IDENTITY")
                }
                new.identity !in identities && old.identity in identities -> actions.add("ALTER COLUMN $column DROP IDENTITY IF EXISTS")
                new.identity in identities && new.identity != old.identity -> actions.add("ALTER COLUMN $column SET GENERATED ${new.identity}")
            }
            if (new.identity !in identities && expr(src, new.default) != expr(tgt, old.default)) {
                actions.add(if (new.default != null) "ALTER COLUMN $column SET DEFAULT ${remap(new.default)}" else "ALTER COLUMN $column DROP DEFAULT")
            }
        }
        val newNullable = new.nullable && new.identity !in listOf("ALWAYS", "BY DEFAULT")
        val oldNullable = old.nullable && old.identity !in listOf("ALWAYS", "BY DEFAULT")
        if (newNullable != oldNullable && new.identity !in listOf("ALWAYS", "BY DEFAULT")) {
            actions.add(if (newNullable) "ALTER COLUMN $column DROP NOT NULL" else "ALTER COLUMN $column SET NOT NULL")
        }
        if (actions.isNotEmpty()) out.add("ALTER TABLE ${target(table.name)}\n    " + actions.joinToString(",\n    ") + ";")
        return out
    }

    private fun baseType(type: String) = type.substringBefore('(').trim().lowercase()

    override fun dropColumn(table: Table, c: Column) = "ALTER TABLE ${target(table.name)} DROP COLUMN ${quote(c.name)};"

    override fun constraintSignature(side: Snapshot, table: Table, k: Constraint) = expr(side, k.definition)

    override fun constraintClause(side: Snapshot, table: Table, k: Constraint, statement: Boolean, named: Boolean): String =
        (if (named) "CONSTRAINT ${quote(k.name)} " else "") + (if (statement) remap(k.definition) else neutral(side, k.definition))

    override fun indexSignature(side: Snapshot, i: Index) = expr(side, indexName.replace(i.definition.orEmpty(), "$1 ? ON "))

    private val indexName = Regex("^(CREATE (?:UNIQUE )?INDEX) \\S+ ON ", RegexOption.IGNORE_CASE)

    override fun indexDisplay(side: Snapshot, table: Table, i: Index) = neutral(side, i.definition)
    override fun createIndex(table: Table, i: Index) = remap(i.definition) + ";"
    override fun dropIndex(table: Table, i: Index) = "DROP INDEX ${target(i.name)};"
    override fun renameIndex(table: Table, old: Index, new: Index) = "ALTER INDEX ${target(old.name)} RENAME TO ${quote(new.name)};"

    override fun tableHead(table: Table) = (if (table.options["unlogged"] != null) "CREATE UNLOGGED TABLE " else "CREATE TABLE ") + show(table.name)
    override fun tableTail(table: Table) = table.partition?.let { "\n$it" } ?: ""

    override fun createTable(table: Table): List<String> {
        val lines = table.columns.map { "    " + columnDefinition(src, table, it, true) } +
            table.constraints.filter { it.kind != 'R' }.map { "    " + constraintClause(src, table, it, true) }
        val head = if (table.options["unlogged"] != null) "CREATE UNLOGGED TABLE" else "CREATE TABLE"
        val out = mutableListOf("$head ${target(table.name)} (\n${lines.joinToString(",\n")}\n)${table.partition?.let { "\n" + remap(it) } ?: ""};")
        if (table.partition != null) partitions(table.name, out)
        return out
    }

    private fun partitions(parent: String, out: MutableList<String>, depth: Int = 0) {
        if (depth > 3) return
        for ((name, bound, key) in ddl.postgresPartitions(parent)) {
            out.add("CREATE TABLE ${target(name)} PARTITION OF ${target(parent)}\n    $bound" + (key?.let { "\n    PARTITION BY ${remap(it)}" } ?: "") + ";")
            if (key != null) partitions(name, out, depth + 1)
        }
    }

    override fun viewSignature(side: Snapshot, v: View) = super.viewSignature(side, v)

    override fun viewDisplay(side: Snapshot, v: View): String =
        (if (v.materialized) "CREATE MATERIALIZED VIEW ${show(v.name)} AS\n" else "CREATE OR REPLACE VIEW ${show(v.name)} AS\n") +
            SqlText.tidy(neutral(side, v.definition)).removeSuffix(";") + ";"

    override fun createView(v: View, existing: View?): List<String> {
        val query = remap(v.definition).trim().removeSuffix(";")
        if (v.materialized) {
            return listOfNotNull(existing?.let { dropView(it) }, "CREATE MATERIALIZED VIEW IF NOT EXISTS ${target(v.name)} AS\n$query\nWITH DATA;")
        }
        return listOf("CREATE OR REPLACE VIEW ${target(v.name)} AS\n$query;")
    }

    // 컬럼 형식을 바꾸려고 뷰를 지웠다 다시 만들 때 같은 뷰가 두 번 나와도 되게
    override fun dropView(v: View) = "DROP ${if (v.materialized) "MATERIALIZED VIEW" else "VIEW"} IF EXISTS ${target(v.name)};"

    override fun viewComment(v: View) =
        "COMMENT ON ${if (v.materialized) "MATERIALIZED VIEW" else "VIEW"} ${target(v.name)} IS ${if (v.comment == null) "NULL" else literal(v.comment)};"

    override fun viewColumnComment(v: View, column: String, comment: String?) =
        "COMMENT ON COLUMN ${target(v.name)}.${quote(column)} IS ${if (comment == null) "NULL" else literal(comment)};"

    override fun columnComment(table: Table, c: Column) =
        "COMMENT ON COLUMN ${target(table.name)}.${quote(c.name)} IS ${if (c.comment == null) "NULL" else literal(c.comment)};"

    override fun tableComment(table: Table) =
        "COMMENT ON TABLE ${target(table.name)} IS ${if (table.comment == null) "NULL" else literal(table.comment)};"

    override fun sequenceDisplay(s: Sequence) = "CREATE SEQUENCE ${show(s.name)}${sequenceOptions(s)};"

    private fun sequenceOptions(s: Sequence, old: Sequence? = null): String = buildString {
        if (old == null || s.type != old.type) s.type?.let { append(" AS $it") }
        if (old == null || s.increment != old.increment) append(" INCREMENT BY ${s.increment}")
        if (old == null || s.min != old.min) s.min?.let { append(" MINVALUE $it") }
        if (old == null || s.max != old.max) s.max?.let { append(" MAXVALUE $it") }
        if (old == null || s.cache != old.cache) s.cache?.let { append(" CACHE $it") }
        if (old == null || s.cycle != old.cycle) append(if (s.cycle) " CYCLE" else " NO CYCLE")
    }

    override fun createSequence(s: Sequence) = "CREATE SEQUENCE ${target(s.name)}${sequenceOptions(s)}" + (s.start?.let { " START WITH $it" } ?: "") + ";"
    override fun alterSequence(new: Sequence, old: Sequence) = "ALTER SEQUENCE ${target(new.name)}${sequenceOptions(new, old)};"

    override fun routineDisplay(side: Snapshot, r: Routine) = SqlText.tidy(neutral(side, r.source)).removeSuffix(";") + ";"

    override fun createRoutine(r: Routine, existing: Routine?): List<String> {
        val create = remap(r.source).trim().removeSuffix(";") + ";"
        // 반환 형식이 바뀌면 OR REPLACE가 안 된다
        if (existing != null && existing.result != null && r.result != null &&
            SqlText.normalized(neutral(tgt, existing.result), family, true, true) != SqlText.normalized(neutral(src, r.result), family, true, true)
        ) {
            return listOf(dropRoutine(existing), create)
        }
        return listOf(create)
    }

    override fun dropRoutine(r: Routine) = "DROP ${r.kind} ${target(r.name)}(${remapOwn(r.arguments.orEmpty())});"

    /** 대상 쪽 인자 형식은 대상 스키마로 이미 한정돼 있다 */
    private fun remapOwn(text: String) = text

    override fun triggerDisplay(side: Snapshot, t: Trigger) =
        SqlText.tidy(neutral(side, t.source)) + ";" + (if (!t.enabled) "\nALTER TABLE ${show(t.table ?: "?")} DISABLE TRIGGER ${quote(t.name)};" else "")

    override fun createTrigger(t: Trigger, existing: Trigger?): List<String> = listOfNotNull(
        existing?.let { dropTrigger(it) },
        remap(t.source) + ";",
        if (!t.enabled) setTriggerEnabled(t, false) else null,
    )

    override fun setTriggerEnabled(t: Trigger, enabled: Boolean) =
        "ALTER TABLE ${target(t.table ?: "?")} ${if (enabled) "ENABLE" else "DISABLE"} TRIGGER ${quote(t.name)};"

    override fun dropTrigger(t: Trigger) = "DROP TRIGGER ${quote(t.name)} ON ${target(t.table ?: "?")};"

    // 함수 본문은 만들 때 검사하지 않는다 (뷰보다 먼저 만드는 함수가 그 뷰를 써도 되게, pg_dump처럼)
    override fun prologue() = listOf("SET search_path TO ${quote(tgt.schema)}, public;", "SET check_function_bodies = false;")

    override fun alterOption(table: Table, key: String, value: String?): String? =
        if (key == "unlogged") "ALTER TABLE ${target(table.name)} SET ${if (value != null) "UNLOGGED" else "LOGGED"};" else null

    companion object {
        val reserved = setOf(
            "all", "analyse", "analyze", "and", "any", "array", "as", "asc", "asymmetric", "authorization", "binary", "both", "case", "cast",
            "check", "collate", "collation", "column", "concurrently", "constraint", "create", "cross", "current_catalog", "current_date",
            "current_role", "current_schema", "current_time", "current_timestamp", "current_user", "default", "deferrable", "desc",
            "distinct", "do", "else", "end", "except", "false", "fetch", "for", "foreign", "freeze", "from", "full", "grant", "group",
            "having", "ilike", "in", "initially", "inner", "intersect", "into", "is", "isnull", "join", "lateral", "leading", "left",
            "like", "limit", "localtime", "localtimestamp", "natural", "not", "notnull", "null", "offset", "on", "only", "or", "order",
            "outer", "overlaps", "placing", "primary", "references", "returning", "right", "select", "session_user", "similar", "some",
            "symmetric", "system_user", "table", "tablesample", "then", "to", "trailing", "true", "union", "unique", "user", "using",
            "variadic", "verbose", "when", "where", "window", "with",
        )
    }
}

// =========================================================================
// MySQL·MariaDB

internal class MySqlSync(src: Snapshot, tgt: Snapshot, o: SchemaCompare.Options, ddl: SourceDdl) : SyncDialect(src, tgt, o, ddl) {
    override val family = Family.MYSQL
    private val mariadb = tgt.type == "mariadb"

    override fun quote(name: String) = SchemaModel.quote(name)
    override fun sameName(a: String, b: String) = a.equals(b, ignoreCase = true)

    private fun tableCollation(table: Table) = table.options["collation"]?.removePrefix("COLLATE=")

    override fun columnDefinition(side: Snapshot, table: Table, c: Column, statement: Boolean): String = buildString {
        append(quote(c.name)).append(' ').append(c.type)
        c.collation?.let { full ->
            val (charset, collation) = full.split(' ', limit = 2).let { it[0] to it.getOrElse(1) { "" } }
            if (statement) append(" CHARACTER SET $charset COLLATE $collation")
            else if (collation != tableCollation(table)) append(" COLLATE $collation")
        }
        val text = { t: String? -> if (statement) remap(t) else neutral(side, t) }
        c.generated?.let { append(" GENERATED ALWAYS AS (${SqlText.stripParens(text(it))}) ${c.generatedKind ?: "VIRTUAL"}") }
        if (!c.nullable) append(" NOT NULL") else if (statement && c.generated == null) append(" NULL")
        c.default?.let { append(" DEFAULT ").append(text(it)) }
        c.onUpdate?.let { append(" ON UPDATE ").append(it) }
        if (c.identity == "AUTO_INCREMENT") append(" AUTO_INCREMENT")
        if (o.compareComments || statement) c.comment?.let { append(" COMMENT ").append(literal(it)) }
    }

    override fun columnSignature(side: Snapshot, c: Column) = super.columnSignature(side, c)

    override val commentInColumn = true

    private fun placed(place: Place) = place.after?.let { " AFTER ${quote(it)}" } ?: " FIRST"

    override fun addColumn(table: Table, c: Column, place: Place) =
        listOf("ALTER TABLE ${target(table.name)} ADD COLUMN ${columnDefinition(src, table, c, true)}${placed(place)};")

    /** MODIFY COLUMN 정의. MariaDB는 MODIFY가 컬럼의 CHECK(이름이 컬럼 이름)를 지우므로 정의에 다시 넣는다 */
    private fun modified(table: Table, c: Column): String {
        val check = if (mariadb) table.constraints.firstOrNull { it.kind == 'C' && it.name.equals(c.name, true) } else null
        return columnDefinition(src, table, c, true) + (check?.let { " CHECK (${SqlText.stripParens(remap(it.condition))})" } ?: "")
    }

    override fun modifyColumn(table: Table, new: Column, old: Column) =
        listOf("ALTER TABLE ${target(table.name)} MODIFY COLUMN ${modified(table, new)};")

    override fun moveColumn(table: Table, c: Column, place: Place) =
        "ALTER TABLE ${target(table.name)} MODIFY COLUMN ${modified(table, c)}${placed(place)};"

    override fun dropColumn(table: Table, c: Column) = "ALTER TABLE ${target(table.name)} DROP COLUMN ${quote(c.name)};"

    override fun tableComment(table: Table) = "ALTER TABLE ${target(table.name)} COMMENT = ${literal(table.comment ?: "")};"

    override fun createComments(table: Table) = emptyList<String>()

    override fun constraintSignature(side: Snapshot, table: Table, k: Constraint): String =
        // MySQL CHECK의 이름 붙은 식은 `컬럼`처럼 따옴표가 붙는다
        super.constraintSignature(side, table, k)

    override fun constraintClause(side: Snapshot, table: Table, k: Constraint, statement: Boolean, named: Boolean): String = buildString {
        val cols = { list: List<String> -> list.joinToString(", ") { quote(it) } }
        when (k.kind) {
            'P' -> append("PRIMARY KEY (${cols(k.columns)})")
            'U' -> append("UNIQUE KEY ").append(if (named) quote(k.name) + " " else "").append("(${cols(k.columns)})")
            'R' -> {
                if (named) append("CONSTRAINT ${quote(k.name)} ")
                append("FOREIGN KEY (${cols(k.columns)}) REFERENCES ${refName(side, k, statement)} (${cols(k.refColumns)})")
                k.onDelete?.let { append(" ON DELETE $it") }
                k.onUpdate?.let { append(" ON UPDATE $it") }
            }
            'C' -> {
                if (named) append("CONSTRAINT ${quote(k.name)} ")
                append("CHECK (${SqlText.stripParens(if (statement) remap(k.condition) else neutral(side, k.condition))})")
                if (!k.enabled) append(" NOT ENFORCED")
            }
        }
    }

    override fun dropConstraint(table: Table, k: Constraint) = "ALTER TABLE ${target(table.name)} " + when (k.kind) {
        'P' -> "DROP PRIMARY KEY;"
        'U' -> "DROP INDEX ${quote(k.name)};"
        'R' -> "DROP FOREIGN KEY ${quote(k.name)};"
        else -> if (mariadb) "DROP CONSTRAINT ${quote(k.name)};" else "DROP CHECK ${quote(k.name)};"
    }

    override fun modifyConstraint(table: Table, new: Constraint, old: Constraint): List<String> =
        // AUTO_INCREMENT 컬럼은 키가 있어야 해서 기본 키는 한 문장에서 바꾼다
        if (new.kind == 'P' && old.kind == 'P') listOf("ALTER TABLE ${target(table.name)} DROP PRIMARY KEY, ADD ${constraintClause(src, table, new, true)};")
        else super.modifyConstraint(table, new, old)

    override fun renameConstraint(table: Table, old: Constraint, new: Constraint): String? =
        if (old.kind == 'U') "ALTER TABLE ${target(table.name)} RENAME INDEX ${quote(old.name)} TO ${quote(new.name)};" else null

    override fun indexDisplay(side: Snapshot, table: Table, i: Index) = indexText(i, quote(i.name), show(table.name)) { neutral(side, it) }

    private fun indexText(i: Index, name: String, table: String, text: (String) -> String): String = buildString {
        append("CREATE ")
        if (i.unique) append("UNIQUE ")
        if (i.kind == "FULLTEXT" || i.kind == "SPATIAL") append(i.kind).append(' ')
        append("INDEX ").append(name).append(" ON ").append(table).append(" (").append(i.columns.joinToString(", ") { text(it) }).append(")")
        if (i.kind == "HASH") append(" USING HASH")
        i.extra?.let { append(' ').append(it) }
    }

    override fun createIndex(table: Table, i: Index) = indexText(i, quote(i.name), target(table.name)) { remap(it) } + ";"
    override fun dropIndex(table: Table, i: Index) = "ALTER TABLE ${target(table.name)} DROP INDEX ${quote(i.name)};"
    override fun renameIndex(table: Table, old: Index, new: Index) = "ALTER TABLE ${target(table.name)} RENAME INDEX ${quote(old.name)} TO ${quote(new.name)};"

    override val inlineForeignKeys = true

    override fun createTable(table: Table): List<String> {
        ddl.mysqlTable(table.name)?.let { text ->
            val body = text.trim().replace(Regex("\\s+AUTO_INCREMENT=\\d+"), "")
                .replaceFirst(Regex("^CREATE TABLE\\s+`(?:[^`]|``)+`", RegexOption.IGNORE_CASE), "CREATE TABLE ${target(table.name).replace("$", "\\$")}")
            return listOf(remap(body) + ";")
        }
        val lines = table.columns.map { "    " + columnDefinition(src, table, it, true) } +
            table.constraints.map { "    " + constraintClause(src, table, it, true) } +
            table.indexes.map { i -> "    " + (if (i.kind == "FULLTEXT" || i.kind == "SPATIAL") i.kind + " " else "") + "KEY ${quote(i.name)} (${i.columns.joinToString(", ") { remap(it) }})" }
        val options = table.options.values.joinToString(" ") + (table.comment?.let { " COMMENT=${literal(it)}" } ?: "")
        return listOf("CREATE TABLE ${target(table.name)} (\n${lines.joinToString(",\n")}\n) ${options.trim()};")
    }

    override fun tableTail(table: Table): String = buildString {
        if (table.options.isNotEmpty()) append(" ").append(table.options.values.joinToString(" "))
        if (o.compareComments) table.comment?.let { append(" COMMENT=").append(literal(it)) }
        table.partition?.let { append("\n").append(it) }
    }

    override fun displayComments(table: Table, columns: List<Column>) = emptyList<String>()

    override fun alterOption(table: Table, key: String, value: String?): String? = when {
        value == null -> null
        key == "engine" -> "ALTER TABLE ${target(table.name)} $value;"
        key == "collation" -> {
            val collation = value.removePrefix("COLLATE=")
            "ALTER TABLE ${target(table.name)} DEFAULT CHARACTER SET ${collation.substringBefore('_')} COLLATE $collation;"
        }
        else -> null
    }

    override fun viewDisplay(side: Snapshot, v: View): String =
        "CREATE VIEW ${show(v.name)} AS\n" + SqlText.tidy(neutral(side, v.definition)) + (v.options["check"]?.let { "\n$it" } ?: "") + ";"

    override val viewComments = false

    override fun createView(v: View, existing: View?): List<String> {
        val shown = ddl.mysqlView(v.name)
        val text = if (shown != null) {
            var t = shown.trim()
            if (o.ignoreDefiner) t = stripDefiner(t)
            t = t.replaceFirst(Regex("^CREATE\\s+(OR\\s+REPLACE\\s+)?", RegexOption.IGNORE_CASE), "CREATE OR REPLACE ")
            t = t.replaceFirst(Regex("VIEW\\s+`(?:[^`]|``)+`(\\s*\\.\\s*`(?:[^`]|``)+`)?", RegexOption.IGNORE_CASE), "VIEW ${target(v.name).replace("$", "\\$")}")
            remap(t)
        } else {
            "CREATE OR REPLACE VIEW ${target(v.name)} AS ${remap(v.definition)}" + (v.options["check"]?.let { " $it" } ?: "")
        }
        return listOf(text.trim().removeSuffix(";") + ";")
    }

    override fun sequenceDisplay(s: Sequence) = "CREATE SEQUENCE ${show(s.name)}${sequenceOptions(s)};"

    private fun sequenceOptions(s: Sequence, old: Sequence? = null): String = buildString {
        if (old == null || s.increment != old.increment) append(" INCREMENT BY ${s.increment}")
        if (old == null || s.min != old.min) s.min?.let { append(" MINVALUE $it") }
        if (old == null || s.max != old.max) s.max?.let { append(" MAXVALUE $it") }
        if (old == null || s.cache != old.cache) append(if (s.cache == null || s.cache == "0") " NOCACHE" else " CACHE ${s.cache}")
        if (old == null || s.cycle != old.cycle) append(if (s.cycle) " CYCLE" else " NOCYCLE")
    }

    override fun createSequence(s: Sequence) = "CREATE SEQUENCE ${target(s.name)}" + (s.start?.let { " START WITH $it" } ?: "") + "${sequenceOptions(s)};"
    override fun alterSequence(new: Sequence, old: Sequence) = "ALTER SEQUENCE ${target(new.name)}${sequenceOptions(new, old)};"

    private val definer = Regex("""DEFINER\s*=\s*(`(?:[^`]|``)*`|'(?:[^']|'')*'|[^\s@]+)@(`(?:[^`]|``)*`|'(?:[^']|'')*'|\S+)\s+""", RegexOption.IGNORE_CASE)
    fun stripDefiner(text: String) = definer.replaceFirst(text, "")

    override fun routineSource(side: Snapshot, r: Routine) = if (o.ignoreDefiner) stripDefiner(r.source) else r.source

    override fun routineDisplay(side: Snapshot, r: Routine) = SqlText.tidy(neutral(side, routineSource(side, r)))

    private fun delimited(text: String) = "DELIMITER \$\$\n" + text.trim().removeSuffix(";") + "\$\$\nDELIMITER ;"

    override fun createRoutine(r: Routine, existing: Routine?): List<String> {
        var text = remap(routineSource(src, r)).trim()
        text = replaceFirst(Regex("(${r.kind})\\s+`(?:[^`]|``)+`(\\s*\\.\\s*`(?:[^`]|``)+`)?", RegexOption.IGNORE_CASE), text) {
            it.groupValues[1] + " " + target(r.name)
        }
        if (mariadb) {
            text = text.replaceFirst(Regex("^CREATE\\s+(OR\\s+REPLACE\\s+)?", RegexOption.IGNORE_CASE), "CREATE OR REPLACE ")
            return listOf(delimited(text))
        }
        // MySQL은 루틴에 CREATE OR REPLACE가 없다
        return listOfNotNull(existing?.let { "DROP ${it.kind} IF EXISTS ${target(it.name)};" }, delimited(text))
    }

    override fun dropRoutine(r: Routine) = "DROP ${r.kind} ${target(r.name)};"

    override fun triggerDisplay(side: Snapshot, t: Trigger) = SqlText.tidy(neutral(side, t.source)) + ";"

    override fun createTrigger(t: Trigger, existing: Trigger?): List<String> {
        val text = remap(t.source)
            .replaceFirst(Regex("^CREATE TRIGGER\\s+`(?:[^`]|``)+`"), "CREATE TRIGGER ${target(t.name).replace("$", "\\$")}")
            .replaceFirst(Regex(" ON `(?:[^`]|``)+` FOR EACH "), " ON ${target(t.table ?: "?").replace("$", "\\$")} FOR EACH ")
        return listOfNotNull(existing?.let { "DROP TRIGGER IF EXISTS ${target(it.name)};" }, delimited(text))
    }

    override fun setTriggerEnabled(t: Trigger, enabled: Boolean): String? = null
    override fun dropTrigger(t: Trigger) = "DROP TRIGGER ${target(t.name)};"

    override fun prologue() = listOf("USE ${quote(tgt.schema)};", "SET FOREIGN_KEY_CHECKS = 0;")
    override fun epilogue() = listOf("SET FOREIGN_KEY_CHECKS = 1;")
}
