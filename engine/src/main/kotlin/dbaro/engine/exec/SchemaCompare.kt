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
import dbaro.engine.string
import dbaro.engine.stringList
import java.sql.SQLException
import java.util.IdentityHashMap
import java.util.concurrent.ExecutionException
import java.util.concurrent.Future

/**
 * 스키마 비교: 두 스키마(같은 DB 종류)의 스냅샷([SchemaModel])을 짝지어 다른 점과, 대상을 원본에 맞추는 문장을 만든다.
 * 문장은 실행하지 않는다. 앱이 고른 변경의 문장을 단계(phase) 순서로 모아 쿼리 탭에 연다.
 *
 * 짝짓기: 테이블·뷰·시퀀스·루틴·트리거는 이름으로. 컬럼은 이름으로.
 * 제약 조건·인덱스는 ① 기본 키끼리 ② 이름으로 (시스템이 지은 이름은 빼고) ③ 남은 것을 정의로 짝짓는다.
 */
internal object SchemaCompare {
    val KINDS = setOf("TABLE", "VIEW", "SEQUENCE", "ROUTINE", "TRIGGER")

    class Options(
        val ignoreSystemNames: Boolean = true,
        val ignoreColumnOrder: Boolean = true,
        val compareComments: Boolean = true,
        val ignoreWhitespace: Boolean = true,
        val ignoreCase: Boolean = false,
        val includeStorage: Boolean = false,
        val ignoreDefiner: Boolean = true,
    ) {
        companion object {
            fun from(map: Map<*, *>?): Options {
                fun flag(key: String, default: Boolean) = map?.get(key) as? Boolean ?: default
                return Options(
                    ignoreSystemNames = flag("ignoreSystemNames", true),
                    ignoreColumnOrder = flag("ignoreColumnOrder", true),
                    compareComments = flag("compareComments", true),
                    ignoreWhitespace = flag("ignoreWhitespace", true),
                    ignoreCase = flag("ignoreCase", false),
                    includeStorage = flag("includeStorage", false),
                    ignoreDefiner = flag("ignoreDefiner", true),
                )
            }
        }
    }

    /** 문장 단계. 앱은 (단계, 객체 순서, 문장 순서)로 늘어놓는다 */
    object Phase {
        const val FK_DROP = 0
        const val VIEW_DROP = 1
        const val TRIGGER_DROP = 2
        const val SEQUENCE = 3
        const val TABLE = 4
        const val COLUMN = 5
        const val KEY = 6
        const val FK = 7
        const val ROUTINE = 8
        const val VIEW = 9
        const val TRIGGER = 10
        const val COMMENT = 11
        const val DROP_KEY = 12
        const val DROP_COLUMN = 13
        const val DROP_ROUTINE = 14
        const val DROP_TABLE = 15
        const val DROP_SEQUENCE = 16
    }

    class Stmt(val sql: String, val phase: Int)

    /**
     * 변경 하나. what: object, column, primaryKey, unique, foreignKey, check, exclusion, index, comment, definition, spec, body,
     * sequence, options, status, order, partition. change: add, drop, modify, rename.
     */
    class Change(val what: String, val name: String?, val change: String, val source: String? = null, val target: String? = null) {
        val statements = ArrayList<Stmt>()
        var destructive = false
        var warning: String? = null

        fun add(phase: Int, sql: String?) = apply { if (!sql.isNullOrBlank()) statements.add(Stmt(sql, phase)) }
        fun add(phase: Int, sql: List<String>) = apply { sql.forEach { add(phase, it) } }
        fun warn(text: String?) = apply {
            if (!text.isNullOrBlank()) warning = if (warning == null) text else "$warning $text"
        }
    }

    /** status: sourceOnly, targetOnly, different, same */
    class Item(val kind: String, val name: String, val status: String, val sourceDdl: String?, val targetDdl: String?) {
        var detail: String? = null
        val changes = ArrayList<Change>()
    }

    class Result(val items: List<Item>, val prologue: List<String>, val epilogue: List<String>, val notes: List<String>)

    // ---------------------------------------------------------------------

    /** 두 세션에서 스냅샷을 함께 읽고, 원본 세션 스레드에서 비교한다 (새 객체의 DDL을 원본에서 읽으므로) */
    fun run(source: Session, target: Session, params: Map<String, Any?>): Map<String, Any?> {
        val start = System.nanoTime()
        val sourceType = source.dbType
        val targetType = target.dbType
        val sourceFamily = SqlText.family(sourceType)
        val targetFamily = SqlText.family(targetType)
        if (sourceFamily == null || targetFamily == null) {
            throw SQLException("Schema compare supports Oracle, Tibero, PostgreSQL, MySQL and MariaDB.")
        }
        if (sourceFamily != targetFamily) {
            throw SQLException("Schema compare needs two databases of the same kind (Oracle/Tibero, PostgreSQL or MySQL/MariaDB).")
        }
        val schema = params.string("schema")
        val targetSchema = params.string("targetSchema")
        val kinds = params.stringList("kinds").map { it.uppercase() }.filter { it in KINDS }.toSet().ifEmpty { KINDS }
        val exclude = params.stringList("exclude")
        val options = Options.from(params["options"] as? Map<*, *>)

        source.resetCancel()
        target.resetCancel()
        val cancelled = { source.cancelled || target.cancelled }
        val sourceRead = source.call { c ->
            SchemaModel.read(sourceType, c, SchemaModel.Request(schema, kinds, exclude, cancelled) { source.track(it) })
        }
        val targetRead = target.call { c ->
            SchemaModel.read(targetType, c, SchemaModel.Request(targetSchema, kinds, exclude, cancelled) { target.track(it) })
        }
        return try {
            val src = sourceRead.await()
            val tgt = targetRead.await()
            val result = source.call { c ->
                val ddl = ConnectionDdl(sourceType, c, schema, options.includeStorage)
                try {
                    compare(src, tgt, options, ddl, cancelled)
                } finally {
                    ddl.close()
                }
            }.await()
            toMap(result, src, tgt) + ("elapsedMs" to (System.nanoTime() - start) / 1_000_000)
        } catch (e: SchemaModel.Cancelled) {
            mapOf("cancelled" to true, "objects" to emptyList<Any>(), "elapsedMs" to (System.nanoTime() - start) / 1_000_000)
        }
    }

    private fun <T> Future<T>.await(): T = try {
        get()
    } catch (e: ExecutionException) {
        throw e.cause ?: e
    }

    fun toMap(result: Result, src: Snapshot, tgt: Snapshot): Map<String, Any?> {
        var id = 0
        return mapOf(
            "objects" to result.items.map { item ->
                mapOf(
                    "kind" to item.kind,
                    "name" to item.name,
                    "detail" to item.detail,
                    "status" to item.status,
                    "sourceDdl" to item.sourceDdl,
                    "targetDdl" to item.targetDdl,
                    "changes" to item.changes.map { change ->
                        mapOf(
                            "id" to id++,
                            "what" to change.what,
                            "name" to change.name,
                            "change" to change.change,
                            "source" to change.source,
                            "target" to change.target,
                            "statements" to change.statements.map { mapOf("sql" to it.sql, "phase" to it.phase) },
                            "destructive" to change.destructive,
                            "warning" to change.warning,
                        )
                    },
                )
            },
            "prologue" to result.prologue,
            "epilogue" to result.epilogue,
            "notes" to result.notes,
            "truncated" to (src.truncated || tgt.truncated),
            "source" to info(src),
            "target" to info(tgt),
            "cancelled" to false,
        )
    }

    private fun info(s: Snapshot) = mapOf("type" to s.type, "product" to s.product, "version" to s.version, "schema" to s.schema)

    /** DB 없이 부를 수 있는 비교 (단위 테스트) */
    fun compare(
        src: Snapshot,
        tgt: Snapshot,
        options: Options = Options(),
        ddl: SourceDdl = object : SourceDdl {},
        cancelled: () -> Boolean = { false },
    ): Result {
        val dialect = SyncDialect.of(src, tgt, options, ddl)
        val items = Comparer(src, tgt, options, dialect, cancelled).run()
        val notes = ArrayList<String>()
        if (src.type == "tibero" || tgt.type == "tibero") notes.add("Tibero follows the Oracle rules and has not been verified on Tibero.")
        if (src.type != tgt.type && src.family == Family.MYSQL) {
            notes.add("MySQL and MariaDB differ in default values, collations and CHECK names. Review those differences before you run the script.")
        }
        if (src.truncated || tgt.truncated) notes.add("Only the first ${SchemaModel.MAX_OBJECTS} tables of a schema are compared.")
        src.notes.forEach { notes.add("Source: $it") }
        tgt.notes.forEach { notes.add("Target: $it") }
        return Result(items, dialect.prologue(), dialect.epilogue(), notes)
    }

    // ---------------------------------------------------------------------

    /** 짝짓기 결과 */
    private class Pairing<T>(val pairs: List<Pair<T, T>>, val added: List<T>, val dropped: List<T>)

    /**
     * ① [direct]끼리(기본 키) ② 이름으로 (시스템 이름은 [skipSystem]이면 빼고) ③ 정의로.
     * 같은 [group](제약 조건 종류)끼리만 짝짓는다.
     */
    private fun <T> pairUp(
        source: List<T>,
        target: List<T>,
        sameName: (T, T) -> Boolean,
        group: (T) -> Any,
        system: (T) -> Boolean,
        skipSystem: Boolean,
        sourceSignature: (T) -> String,
        targetSignature: (T) -> String,
        direct: (T) -> Boolean = { false },
    ): Pairing<T> {
        val pairs = ArrayList<Pair<T, T>>()
        val left = source.toMutableList()
        val right = target.toMutableList()
        val a = left.firstOrNull(direct)
        val b = right.firstOrNull(direct)
        if (a != null && b != null) {
            pairs.add(a to b)
            left.remove(a)
            right.remove(b)
        }
        for (s in left.toList()) {
            if (skipSystem && system(s)) continue
            val t = right.firstOrNull { group(it) == group(s) && sameName(s, it) && !(skipSystem && system(it)) } ?: continue
            pairs.add(s to t)
            left.remove(s)
            right.remove(t)
        }
        val targetSignatures = IdentityHashMap<T, String>()
        right.forEach { targetSignatures[it] = targetSignature(it) }
        for (s in left.toList()) {
            val signature = sourceSignature(s)
            val t = right.firstOrNull { group(it) == group(s) && targetSignatures[it] == signature } ?: continue
            pairs.add(s to t)
            left.remove(s)
            right.remove(t)
        }
        return Pairing(pairs, left, right)
    }

    private class Comparer(val src: Snapshot, val tgt: Snapshot, val o: Options, val d: SyncDialect, val cancelled: () -> Boolean) {
        val items = ArrayList<Item>()
        val family = src.family

        fun check() {
            if (cancelled()) throw SchemaModel.Cancelled()
        }

        /** 컬럼 이름 열쇠 (MySQL은 대소문자 무시) */
        fun key(name: String) = if (family == Family.MYSQL) name.lowercase() else name

        fun run(): List<Item> {
            tables()
            sequences()
            views()
            routines()
            triggers()
            return items
        }

        // =================================================================
        // 테이블

        fun sameSchema(side: Snapshot, schema: String?) =
            schema == null || (if (family == Family.MYSQL) schema.equals(side.schema, true) else schema == side.schema)

        /** 외래 키로 참조하는 테이블이 먼저 오게 (순환은 이름 순서대로 끊는다) */
        fun dependencyOrder(tables: Collection<Table>, side: Snapshot): List<Table> {
            val byKey = tables.associateBy { side.key(it.name) }
            val done = LinkedHashSet<String>()
            val visiting = HashSet<String>()
            fun visit(t: Table) {
                val k = side.key(t.name)
                if (k in done || !visiting.add(k)) return
                for (c in t.constraints) {
                    if (c.kind != 'R' || c.refTable == null || !sameSchema(side, c.refSchema)) continue
                    byKey[side.key(c.refTable)]?.takeIf { it !== t }?.let { visit(it) }
                }
                visiting.remove(k)
                done.add(k)
            }
            tables.sortedBy { it.name }.forEach { visit(it) }
            return done.map { byKey.getValue(it) }
        }

        fun tables() {
            for (s in dependencyOrder(src.tables.values, src)) {
                check()
                val t = tgt.tables[tgt.key(s.name)]
                items.add(if (t == null) newTable(s) else table(s, t))
            }
            val targetOnly = tgt.tables.values.filter { src.tables[src.key(it.name)] == null }
            for (t in dependencyOrder(targetOnly, tgt).asReversed()) items.add(droppedTable(t))
        }

        val constraintOrder = "PURCX"

        fun sortedConstraints(list: List<Constraint>) = list.sortedWith(compareBy({ constraintOrder.indexOf(it.kind) }, { it.name }))

        fun display(side: Snapshot, table: Table) = d.tableDisplay(
            side, table, table.columns, sortedConstraints(table.constraints).map { it to !d.hideName(it) }, table.indexes.sortedBy { it.name },
        )

        fun newTable(s: Table): Item {
            val item = Item("TABLE", s.name, "sourceOnly", display(src, s), null)
            val change = Change("object", null, "add")
            change.add(Phase.TABLE, d.createTable(s))
            if (!d.inlineForeignKeys) s.constraints.filter { it.kind == 'R' }.forEach { change.add(Phase.FK, d.addConstraint(s, it)) }
            if (family != Family.MYSQL) {
                s.indexes.sortedBy { it.name }.forEach { change.add(Phase.KEY, d.createIndex(s, it)) }
                change.add(Phase.COMMENT, d.createComments(s))
            }
            item.changes.add(change)
            return item
        }

        fun droppedTable(t: Table): Item {
            val item = Item("TABLE", t.name, "targetOnly", null, display(tgt, t))
            val change = Change("object", null, "drop").add(Phase.DROP_TABLE, d.dropTable(t))
            change.destructive = true
            val referencing = tgt.tables.values.filter { other ->
                other !== t && other.constraints.any { it.kind == 'R' && it.refTable == t.name && sameSchema(tgt, it.refSchema) }
            }.map { it.name }
            if (referencing.isNotEmpty()) change.warn("Foreign keys of ${referencing.joinToString(", ")} reference this table.")
            item.changes.add(change)
            return item
        }

        fun table(s: Table, t: Table): Item {
            val changes = ArrayList<Change>()
            columns(s, t, changes)
            if (typeChanged && family == Family.POSTGRES) dependentViews(t)?.let { changes.add(it) }
            val (constraintPairs, hidden) = constraints(s, t, changes)
            val indexPairs = indexes(s, t, changes)

            if (o.compareComments && (s.comment ?: "") != (t.comment ?: "")) {
                changes.add(Change("comment", null, "modify", s.comment, t.comment).add(Phase.COMMENT, d.tableComment(s)))
            }
            for (option in (s.options.keys + t.options.keys).distinct()) {
                val sv = s.options[option]
                val tv = t.options[option]
                if (sv == tv) continue
                val change = Change("options", option, "modify", sv, tv)
                val sql = d.alterOption(s, option, sv)
                if (sql != null) change.add(Phase.TABLE, sql)
                else change.add(Phase.TABLE, "-- ${s.name}: change ${sv ?: "(no $option)"} by hand").warn("This table option cannot be changed with ALTER TABLE.")
                changes.add(change)
            }
            if (d.expr(src, s.partition) != d.expr(tgt, t.partition)) {
                changes.add(
                    Change("partition", null, "modify", s.partition, t.partition)
                        .add(Phase.TABLE, "-- ${s.name}: change the partitioning by hand (${s.partition ?: "not partitioned"})")
                        .warn("Partitioning cannot be changed by this script."),
                )
            }

            // 나란히 보는 DDL: 대상은 원본과 짝지은 순서대로
            val targetColumns = if (o.ignoreColumnOrder) {
                val order = s.columns.mapIndexed { i, c -> key(c.name) to i.toDouble() }.toMap()
                var last = -1.0
                t.columns.map { c ->
                    val position = order[key(c.name)] ?: (last + 0.5)
                    if (order.containsKey(key(c.name))) last = position
                    c to position
                }.sortedBy { it.second }.map { it.first }
            } else t.columns
            val sourceConstraints = sortedConstraints(s.constraints)
            val partner = IdentityHashMap<Constraint, Constraint>()
            constraintPairs.forEach { (a, b) -> partner[b] = a }
            val targetConstraints = t.constraints.sortedWith(
                compareBy({ partner[it]?.let { p -> sourceConstraints.indexOf(p) } ?: Int.MAX_VALUE }, { constraintOrder.indexOf(it.kind) }, { it.name }),
            )
            val sourceIndexes = s.indexes.sortedBy { it.name }
            val indexPartner = IdentityHashMap<Index, Index>()
            indexPairs.forEach { (a, b) -> indexPartner[b] = a }
            val targetIndexes = t.indexes.sortedWith(compareBy({ indexPartner[it]?.let { p -> sourceIndexes.indexOf(p) } ?: Int.MAX_VALUE }, { it.name }))

            val item = Item(
                "TABLE", s.name, if (changes.isEmpty()) "same" else "different",
                d.tableDisplay(src, s, s.columns, sourceConstraints.map { it to !d.hideName(it) }, sourceIndexes),
                d.tableDisplay(tgt, t, targetColumns, targetConstraints.map { it to !(d.hideName(it) || hidden.containsKey(it)) }, targetIndexes),
            )
            item.changes.addAll(changes)
            return item
        }

        /** 지금 테이블에서 형식이 바뀌는 컬럼이 있는가 ([columns]가 정한다) */
        var typeChanged = false

        fun columns(s: Table, t: Table, changes: MutableList<Change>) {
            typeChanged = false
            val targetColumns = t.columns.associateBy { key(it.name) }
            val sourceKeys = s.columns.map { key(it.name) }.toSet()
            // 컬럼 순서를 맞출 때: 대상의 지금 순서 (원본에 있는 컬럼만)
            val current = t.columns.map { key(it.name) }.filter { it in sourceKeys }.toMutableList()
            var previous: String? = null
            var orderReported = false
            for ((i, c) in s.columns.withIndex()) {
                val old = targetColumns[key(c.name)]
                if (old == null) {
                    val change = Change("column", c.name, "add", d.columnSummary(src, s, c), null)
                        .add(Phase.COLUMN, d.addColumn(s, c, SyncDialect.Place(previous)))
                    if (!c.nullable && c.default == null && c.identity == null && c.generated == null && family != Family.MYSQL) {
                        change.warn("Adding a NOT NULL column without a default fails if the table has rows.")
                    }
                    changes.add(change)
                    current.add(minOf(i, current.size), key(c.name))
                } else {
                    val modified = d.columnSignature(src, c) != d.columnSignature(tgt, old)
                    if (modified) {
                        changes.add(
                            Change("column", c.name, "modify", d.columnSummary(src, s, c), d.columnSummary(tgt, t, old))
                                .add(Phase.COLUMN, d.modifyColumn(s, c, old))
                                .warn(columnWarning(c, old)),
                        )
                        if (!d.neutral(src, c.type).equals(d.neutral(tgt, old.type), true) || c.collation != old.collation) typeChanged = true
                    }
                    // MySQL은 MODIFY에 코멘트가 함께 들어간다
                    if ((!modified || !d.commentInColumn) && o.compareComments && (c.comment ?: "") != (old.comment ?: "")) {
                        changes.add(
                            Change("comment", c.name, "modify", c.comment, old.comment)
                                .add(Phase.COMMENT, if (d.commentInColumn) d.modifyColumn(s, c, old) else listOf(d.columnComment(s, c))),
                        )
                    }
                    if (!o.ignoreColumnOrder && current.getOrNull(i) != key(c.name)) {
                        val move = d.moveColumn(s, c, SyncDialect.Place(previous))
                        if (move != null) {
                            changes.add(
                                Change("order", c.name, "modify", previous?.let { "after $it" } ?: "first", null).add(Phase.COLUMN, move),
                            )
                            current.remove(key(c.name))
                            current.add(minOf(i, current.size), key(c.name))
                        } else if (!orderReported) {
                            orderReported = true
                            changes.add(
                                Change("order", null, "modify", s.columns.joinToString(", ") { it.name }, t.columns.joinToString(", ") { it.name })
                                    .add(Phase.COLUMN, "-- ${s.name}: the column order differs; recreate the table to change it")
                                    .warn("The column order cannot be changed with ALTER TABLE."),
                            )
                        }
                    }
                }
                previous = c.name
            }
            for (old in t.columns) {
                if (key(old.name) in sourceKeys) continue
                changes.add(
                    Change("column", old.name, "drop", null, d.columnSummary(tgt, t, old)).add(Phase.DROP_COLUMN, d.dropColumn(t, old))
                        .also { it.destructive = true },
                )
            }
        }

        /** 글에 이 이름들이 낱말로 나오는가 (대소문자 무시) */
        fun mentions(text: String, names: Set<String>): Boolean = SqlText.tokens(text, family).any { token ->
            when (token.kind) {
                SqlText.Kind.WORD -> token.text.uppercase() in names
                SqlText.Kind.QUOTED -> token.text.substring(1, token.text.length - 1).uppercase() in names
                else -> false
            }
        }

        /**
         * PostgreSQL은 뷰가 쓰는 컬럼의 형식을 바꿀 수 없다: 그 테이블을 쓰는 대상 뷰(그 뷰를 쓰는 뷰까지)를 지웠다가
         * 원본 정의로 다시 만든다. 원본에 없는 뷰는 다시 만들 수 없어 경고만 한다.
         */
        fun dependentViews(t: Table): Change? {
            val names = hashSetOf(t.name.uppercase())
            val dependents = LinkedHashSet<View>()
            var grew = true
            while (grew) {
                grew = false
                for (v in tgt.views.values) {
                    if (v !in dependents && mentions(v.definition, names)) {
                        dependents.add(v)
                        names.add(v.name.uppercase())
                        grew = true
                    }
                }
            }
            if (dependents.isEmpty()) return null
            val ordered = viewOrder(dependents)
            val recreated = ordered.filter { src.views[src.key(it.name)] != null }
            val change = Change("dependents", null, "modify", recreated.joinToString(", ") { it.name }, null)
            for (v in recreated.asReversed()) change.add(Phase.VIEW_DROP, d.dropView(v))
            for (v in recreated) {
                val source = src.views.getValue(src.key(v.name))
                change.add(Phase.VIEW, d.createView(source, null)).add(Phase.COMMENT, viewComments(source))
            }
            change.warn("Views that use this table are dropped and created again so that the column types can change.")
            val missing = ordered.filter { it !in recreated }
            if (missing.isNotEmpty()) change.warn("Drop ${missing.joinToString(", ") { it.name }} first: it is only in the target.")
            return change
        }

        fun columnWarning(new: Column, old: Column): String? {
            val warnings = ArrayList<String>()
            typeWarning(d.neutral(src, new.type), d.neutral(tgt, old.type))?.let { warnings.add(it) }
            val newNullable = new.nullable && new.identity == null
            val oldNullable = old.nullable && old.identity == null
            if (!newNullable && oldNullable && new.identity == null) warnings.add("Making the column NOT NULL fails if it has NULL values.")
            return warnings.joinToString(" ").ifEmpty { null }
        }

        fun constraintWhat(k: Constraint) = when (k.kind) {
            'P' -> "primaryKey"
            'U' -> "unique"
            'R' -> "foreignKey"
            'C' -> "check"
            else -> "exclusion"
        }

        /** 짝지은 제약 조건과, 대상 쪽에서 이름을 숨길 것 (원본이 시스템 이름이라 이름을 맞추지 않는 짝) */
        fun constraints(s: Table, t: Table, changes: MutableList<Change>): Pair<List<Pair<Constraint, Constraint>>, IdentityHashMap<Constraint, Boolean>> {
            val pairing = pairUp(
                s.constraints, t.constraints,
                sameName = { a, b -> d.sameName(a.name, b.name) },
                group = { it.kind },
                system = { it.systemName },
                skipSystem = o.ignoreSystemNames,
                sourceSignature = { d.constraintSignature(src, s, it) },
                targetSignature = { d.constraintSignature(tgt, t, it) },
                direct = { it.kind == 'P' },
            )
            val hidden = IdentityHashMap<Constraint, Boolean>()
            val show = { side: Snapshot, table: Table, k: Constraint -> d.constraintClause(side, table, k, false, true) }
            for ((a, b) in pairing.pairs) {
                val same = d.constraintSignature(src, s, a) == d.constraintSignature(tgt, t, b)
                if (same && d.sameName(a.name, b.name)) continue
                if (same && o.ignoreSystemNames && a.systemName) {
                    hidden[b] = true
                    continue
                }
                val change = Change(constraintWhat(a), a.name, if (same) "rename" else "modify", show(src, s, a), show(tgt, t, b))
                val rename = if (same) d.renameConstraint(t, b, a) else null
                when {
                    rename != null -> change.add(Phase.KEY, rename)
                    a.kind == 'R' -> change.add(Phase.FK_DROP, d.dropConstraint(t, b)).add(Phase.FK, d.addConstraint(s, a))
                    b.kind == 'R' -> change.add(Phase.FK_DROP, d.dropConstraint(t, b)).add(Phase.KEY, d.addConstraint(s, a))
                    else -> change.add(Phase.KEY, d.modifyConstraint(s, a, b))
                }
                if (rename == null && (a.kind == 'P' || a.kind == 'U')) {
                    change.warn("Rebuilding the key fails if foreign keys reference it or the data has duplicates.")
                }
                changes.add(change)
            }
            for (a in sortedConstraints(pairing.added)) {
                changes.add(
                    Change(constraintWhat(a), a.name, "add", show(src, s, a), null)
                        .add(if (a.kind == 'R') Phase.FK else Phase.KEY, d.addConstraint(s, a)),
                )
            }
            for (b in sortedConstraints(pairing.dropped)) {
                val change = Change(constraintWhat(b), b.name, "drop", null, show(tgt, t, b))
                    .add(if (b.kind == 'R') Phase.FK_DROP else Phase.DROP_KEY, d.dropConstraint(t, b))
                change.destructive = true
                if (b.kind == 'P' || b.kind == 'U') {
                    val referencing = tgt.tables.values.filter { other ->
                        other.constraints.any { it.kind == 'R' && it.refTable == t.name && sameSchema(tgt, it.refSchema) && it.refColumns == b.columns }
                    }
                    if (referencing.isNotEmpty()) change.warn("Foreign keys of ${referencing.joinToString(", ") { it.name }} reference this key.")
                }
                changes.add(change)
            }
            return pairing.pairs to hidden
        }

        fun indexes(s: Table, t: Table, changes: MutableList<Change>): List<Pair<Index, Index>> {
            val pairing = pairUp(
                s.indexes, t.indexes,
                sameName = { a, b -> d.sameName(a.name, b.name) },
                group = { 0 },
                system = { it.systemName },
                skipSystem = o.ignoreSystemNames,
                sourceSignature = { d.indexSignature(src, it) },
                targetSignature = { d.indexSignature(tgt, it) },
            )
            for ((a, b) in pairing.pairs) {
                val same = d.indexSignature(src, a) == d.indexSignature(tgt, b)
                if (same && (d.sameName(a.name, b.name) || o.ignoreSystemNames && a.systemName)) continue
                val change = Change("index", a.name, if (same) "rename" else "modify", d.indexDisplay(src, s, a), d.indexDisplay(tgt, t, b))
                val rename = if (same) d.renameIndex(t, b, a) else null
                if (rename != null) change.add(Phase.KEY, rename)
                else change.add(Phase.KEY, d.dropIndex(t, b)).add(Phase.KEY, d.createIndex(s, a))
                if (rename == null && a.unique) change.warn("Creating a unique index fails if the data has duplicates.")
                changes.add(change)
            }
            for (a in pairing.added.sortedBy { it.name }) {
                changes.add(Change("index", a.name, "add", d.indexDisplay(src, s, a), null).add(Phase.KEY, d.createIndex(s, a)))
            }
            for (b in pairing.dropped.sortedBy { it.name }) {
                changes.add(
                    Change("index", b.name, "drop", null, d.indexDisplay(tgt, t, b)).add(Phase.DROP_KEY, d.dropIndex(t, b))
                        .also { it.destructive = true },
                )
            }
            return pairing.pairs
        }

        // =================================================================
        // 시퀀스

        fun sequences() {
            for (s in src.sequences.values.sortedBy { it.name }) {
                check()
                val t = tgt.sequences[tgt.key(s.name)]
                if (t == null) {
                    items.add(
                        Item("SEQUENCE", s.name, "sourceOnly", d.sequenceDisplay(s), null)
                            .apply { changes.add(Change("object", null, "add").add(Phase.SEQUENCE, d.createSequence(s))) },
                    )
                    continue
                }
                val same = d.sequenceSignature(s) == d.sequenceSignature(t)
                val item = Item("SEQUENCE", s.name, if (same) "same" else "different", d.sequenceDisplay(s), d.sequenceDisplay(t))
                if (!same) item.changes.add(Change("sequence", null, "modify").add(Phase.SEQUENCE, d.alterSequence(s, t)))
                items.add(item)
            }
            for (t in tgt.sequences.values.sortedBy { it.name }) {
                if (src.sequences[src.key(t.name)] != null) continue
                items.add(
                    Item("SEQUENCE", t.name, "targetOnly", null, d.sequenceDisplay(t)).apply {
                        changes.add(Change("object", null, "drop").add(Phase.DROP_SEQUENCE, d.dropSequence(t)).also { it.destructive = true })
                    },
                )
            }
        }

        // =================================================================
        // 뷰

        /** 다른 뷰를 쓰는 뷰가 뒤에 오게 */
        fun viewOrder(views: Collection<View>): List<View> {
            val byName = views.associateBy { it.name.uppercase() }
            val done = LinkedHashSet<String>()
            val visiting = HashSet<String>()
            fun visit(v: View) {
                val k = v.name.uppercase()
                if (k in done || !visiting.add(k)) return
                for (token in SqlText.tokens(v.definition, family)) {
                    val word = when (token.kind) {
                        SqlText.Kind.WORD -> token.text
                        SqlText.Kind.QUOTED -> token.text.substring(1, token.text.length - 1)
                        else -> continue
                    }.uppercase()
                    if (word != k) byName[word]?.let { visit(it) }
                }
                visiting.remove(k)
                done.add(k)
            }
            views.sortedBy { it.name }.forEach { visit(it) }
            return done.map { byName.getValue(it) }
        }

        fun viewKind(v: View) = if (v.materialized) "MATERIALIZED VIEW" else "VIEW"

        /** 뷰의 코멘트를 모두 다시 단다 (다시 만든 뷰) */
        fun viewComments(v: View): List<String> = buildList {
            if (!d.viewComments) return@buildList
            v.comment?.let { add(d.viewComment(v)) }
            v.columnComments.forEach { (column, comment) -> add(d.viewColumnComment(v, column, comment)) }
        }

        fun views() {
            for (v in viewOrder(src.views.values)) {
                check()
                val t = tgt.views[tgt.key(v.name)]
                if (t == null) {
                    items.add(
                        Item(viewKind(v), v.name, "sourceOnly", d.viewDisplay(src, v), null).apply {
                            changes.add(Change("object", null, "add").add(Phase.VIEW, d.createView(v, null)).add(Phase.COMMENT, viewComments(v)))
                        },
                    )
                    continue
                }
                val changes = ArrayList<Change>()
                var recreated = false
                if (v.materialized != t.materialized) {
                    recreated = true
                    changes.add(
                        Change("definition", null, "modify", viewKind(v), viewKind(t))
                            .add(Phase.VIEW_DROP, d.dropView(t)).add(Phase.VIEW, d.createView(v, null))
                            .warn("The ${viewKind(t).lowercase()} is dropped and created again; objects that use it may need to be recreated."),
                    )
                } else if (d.viewSignature(src, v) != d.viewSignature(tgt, t)) {
                    val change = Change("definition", null, "modify")
                    val columnsKept = t.columns.size <= v.columns.size && t.columns.indices.all { t.columns[it] == v.columns[it] }
                    if (family == Family.POSTGRES && !v.materialized && !columnsKept) {
                        recreated = true
                        change.add(Phase.VIEW_DROP, d.dropView(t)).add(Phase.VIEW, d.createView(v, null))
                            .warn("PostgreSQL cannot replace a view whose columns change: it is dropped and created again (views that use it must be dropped first).")
                    } else {
                        if (v.materialized) recreated = true
                        change.add(Phase.VIEW, d.createView(v, t))
                    }
                    changes.add(change)
                }
                if (recreated || family == Family.ORACLE && changes.isNotEmpty()) {
                    // 다시 만든 뷰는 코멘트가 없어진다
                    changes.lastOrNull()?.add(Phase.COMMENT, viewComments(v))
                } else if (d.viewComments && o.compareComments) {
                    if ((v.comment ?: "") != (t.comment ?: "")) {
                        changes.add(Change("comment", null, "modify", v.comment, t.comment).add(Phase.COMMENT, d.viewComment(v)))
                    }
                    for (column in v.columns) {
                        val sc = v.columnComments[column]
                        val tc = t.columnComments[column]
                        if ((sc ?: "") != (tc ?: "")) {
                            changes.add(Change("comment", column, "modify", sc, tc).add(Phase.COMMENT, d.viewColumnComment(v, column, sc)))
                        }
                    }
                }
                items.add(
                    Item(viewKind(v), v.name, if (changes.isEmpty()) "same" else "different", d.viewDisplay(src, v), d.viewDisplay(tgt, t))
                        .apply { this.changes.addAll(changes) },
                )
            }
            for (t in viewOrder(tgt.views.values.filter { src.views[src.key(it.name)] == null }).asReversed()) {
                items.add(
                    Item(viewKind(t), t.name, "targetOnly", null, d.viewDisplay(tgt, t)).apply {
                        changes.add(Change("object", null, "drop").add(Phase.VIEW_DROP, d.dropView(t)).also { it.destructive = true })
                    },
                )
            }
        }

        // =================================================================
        // 루틴

        val routineOrder = listOf("TYPE", "PACKAGE", "FUNCTION", "PROCEDURE")

        fun routineSort(list: Collection<Routine>) =
            list.sortedWith(compareBy({ routineOrder.indexOf(it.kind).let { i -> if (i < 0) 99 else i } }, { it.key }))

        fun routineName(r: Routine) = if (family == Family.POSTGRES) r.key else r.name

        fun routines() {
            for (r in routineSort(src.routines.values)) {
                check()
                val t = tgt.routines[tgt.key(r.key)]
                if (t == null) {
                    items.add(
                        Item(r.kind, routineName(r), "sourceOnly", d.routineDisplay(src, r), null).apply {
                            changes.add(Change("object", null, "add").add(Phase.ROUTINE, d.createRoutine(r, null)).add(Phase.ROUTINE, d.createRoutineBody(r)))
                        },
                    )
                    continue
                }
                val changes = ArrayList<Change>()
                if (r.kind != t.kind) {
                    changes.add(
                        Change("definition", null, "modify", r.kind, t.kind)
                            .add(Phase.ROUTINE, d.dropRoutine(t)).add(Phase.ROUTINE, d.createRoutine(r, null)).add(Phase.ROUTINE, d.createRoutineBody(r)),
                    )
                } else {
                    val packaged = r.kind == "PACKAGE" || r.kind == "TYPE"
                    if (d.routineSignature(src, r) != d.routineSignature(tgt, t)) {
                        val change = Change(if (packaged) "spec" else "definition", null, "modify").add(Phase.ROUTINE, d.createRoutine(r, t))
                        if (r.kind == "TYPE") change.warn("A type that other objects depend on cannot be replaced.")
                        if (change.statements.size > 1 && family == Family.POSTGRES) {
                            change.warn("The function is dropped and created again because its result type changed.")
                        }
                        // 스펙을 다시 만들면 본문도 다시 컴파일되게
                        if (r.body != null) change.add(Phase.ROUTINE, d.createRoutineBody(r))
                        changes.add(change)
                    } else if (packaged && d.routineBodySignature(src, r) != d.routineBodySignature(tgt, t)) {
                        if (r.body == null) {
                            changes.add(Change("body", null, "drop").add(Phase.ROUTINE, "DROP ${r.kind} BODY ${d.target(r.name)};").also { it.destructive = true })
                        } else {
                            changes.add(Change("body", null, "modify").add(Phase.ROUTINE, d.createRoutineBody(r)))
                        }
                    }
                }
                items.add(
                    Item(r.kind, routineName(r), if (changes.isEmpty()) "same" else "different", d.routineDisplay(src, r), d.routineDisplay(tgt, t))
                        .apply { this.changes.addAll(changes) },
                )
            }
            for (t in routineSort(tgt.routines.values.filter { src.routines[src.key(it.key)] == null }).asReversed()) {
                items.add(
                    Item(t.kind, routineName(t), "targetOnly", null, d.routineDisplay(tgt, t)).apply {
                        changes.add(Change("object", null, "drop").add(Phase.DROP_ROUTINE, d.dropRoutine(t)).also { it.destructive = true })
                    },
                )
            }
        }

        // =================================================================
        // 트리거

        fun triggers() {
            for (r in src.triggers.values.sortedBy { it.key }) {
                check()
                val t = tgt.triggers[tgt.key(r.key)]
                if (t == null) {
                    items.add(
                        Item("TRIGGER", r.name, "sourceOnly", d.triggerDisplay(src, r), null).apply {
                            detail = r.table
                            changes.add(Change("object", null, "add").add(Phase.TRIGGER, d.createTrigger(r, null)))
                        },
                    )
                    continue
                }
                val changes = ArrayList<Change>()
                if (d.triggerSignature(src, r) != d.triggerSignature(tgt, t)) {
                    changes.add(Change("definition", null, "modify").add(Phase.TRIGGER, d.createTrigger(r, t)))
                } else if (r.enabled != t.enabled) {
                    val sql = d.setTriggerEnabled(r, r.enabled)
                    if (sql != null) {
                        changes.add(
                            Change("status", null, "modify", if (r.enabled) "ENABLED" else "DISABLED", if (t.enabled) "ENABLED" else "DISABLED")
                                .add(Phase.TRIGGER, sql),
                        )
                    }
                }
                items.add(
                    Item("TRIGGER", r.name, if (changes.isEmpty()) "same" else "different", d.triggerDisplay(src, r), d.triggerDisplay(tgt, t))
                        .apply {
                            detail = r.table
                            this.changes.addAll(changes)
                        },
                )
            }
            for (t in tgt.triggers.values.sortedBy { it.key }) {
                if (src.triggers[src.key(t.key)] != null) continue
                items.add(
                    Item("TRIGGER", t.name, "targetOnly", null, d.triggerDisplay(tgt, t)).apply {
                        detail = t.table
                        changes.add(Change("object", null, "drop").add(Phase.TRIGGER_DROP, d.dropTrigger(t)).also { it.destructive = true })
                    },
                )
            }
        }
    }

    // ---------------------------------------------------------------------

    /**
     * 자료형을 바꿀 때의 경고. 같은 형식에서 길이·정밀도를 늘리면 없다.
     * VARCHAR2(40 BYTE) → VARCHAR2(20 BYTE): 줄임, NUMBER(10,2) → NUMBER(10,3): 정수 자리 줄임
     */
    fun typeWarning(new: String, old: String): String? {
        if (new.equals(old, ignoreCase = true)) return null
        val newBase = new.substringBefore('(').trim().lowercase()
        val oldBase = old.substringBefore('(').trim().lowercase()
        val newTail = new.substringAfterLast(')', "").trim().lowercase()
        val oldTail = old.substringAfterLast(')', "").trim().lowercase()
        if (newBase != oldBase || newTail != oldTail) return "Changing the type from $old to $new can fail or lose data."
        val newArgs = arguments(new)
        val oldArgs = arguments(old)
        if (newArgs == null || oldArgs == null) return "Changing the type from $old to $new can fail or lose data."
        if (newArgs.isEmpty()) return null // 길이 제한을 없앤다
        if (oldArgs.isEmpty()) return "Shrinking $old to $new fails if longer values exist."
        val shrinks = if (newArgs.size >= 2 && oldArgs.size >= 2) {
            newArgs[0] - newArgs[1] < oldArgs[0] - oldArgs[1] || newArgs[1] < oldArgs[1]
        } else {
            newArgs[0] < oldArgs[0]
        }
        return if (shrinks) "Shrinking $old to $new fails if longer values exist." else null
    }

    /** 괄호 안의 숫자들 (없으면 빈 목록, 숫자가 아니면 null). * 는 가장 큰 정밀도 */
    private fun arguments(type: String): List<Long>? {
        val inside = Regex("\\(([^)]*)\\)").find(type)?.groupValues?.get(1) ?: return emptyList()
        return inside.split(',').map { part ->
            val text = part.trim().substringBefore(' ')
            if (text == "*") 38L else text.toLongOrNull() ?: return null
        }
    }
}
