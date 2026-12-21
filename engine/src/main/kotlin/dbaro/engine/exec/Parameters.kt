package dbaro.engine.exec

import java.sql.Connection
import java.sql.SQLException

/**
 * 파라미터 보기: DB 서버(인스턴스)의 설정값. 두 DB의 비교는 앱이 두 목록을 이름으로 맞춘다.
 *
 * 파라미터마다 `name`, `value`(보이는 값), `defaultValue`, `isDefault`, `changeable`(바꾸면 언제 적용되나),
 * `kind`(boolean·integer·real·string·enum·list), `unit`, `category`, `source`(값이 어디서 왔나), `description`,
 * `pendingRestart`(바꿔 두었지만 다시 시작해야 적용), `spfileValue`(Oracle) 를 준다.
 *
 * - Oracle: V$SYSTEM_PARAMETER(인스턴스 값: 세션에서 바꾼 NLS 등은 빼고) → V$PARAMETER → Tibero V$PARAMETERS,
 *   다시 시작해야 적용되는 값은 V$SPPARAMETER와 견준다. 셋 다 못 읽으면 NLS_DATABASE_PARAMETERS만.
 * - PostgreSQL: pg_settings (값은 current_setting: 128MB처럼 단위를 붙인 글)
 * - MySQL: SHOW GLOBAL VARIABLES + performance_schema.variables_info(값의 출처, 8.0+)·persisted_variables
 * - MariaDB: information_schema.SYSTEM_VARIABLES (기본값, 출처, 설명, 읽기 전용)
 */
internal object Parameters {
    /** 바꾸면 적용되는 때 */
    const val SESSION = "session"     // 세션에서 바로 (시스템 전체도)
    const val IMMEDIATE = "immediate" // 시스템 전체에 바로
    const val DEFERRED = "deferred"   // 새 세션부터 (Oracle DEFERRED, PostgreSQL backend)
    const val RELOAD = "reload"       // 설정을 다시 읽으면 (PostgreSQL sighup)
    const val RESTART = "restart"     // 다시 시작해야
    const val READONLY = "readonly"   // 바꿀 수 없다 (PostgreSQL internal)

    fun list(type: String, c: Connection): Map<String, Any?> {
        val notes = ArrayList<String>()
        val (source, parameters) = when (type) {
            "oracle", "tibero" -> oracle(c, notes)
            "postgres" -> "pg_settings" to postgres(c)
            "mysql" -> mysql(c, notes)
            "mariadb" -> mariadb(c, notes)
            else -> throw SQLException("Parameters are not supported for $type.")
        }
        return mapOf(
            "parameters" to parameters.sortedBy { (it["name"] as String).lowercase() },
            "source" to source,
            "version" to runCatching { c.metaData.databaseProductVersion }.getOrNull(),
            "notes" to notes,
        )
    }

    // ---------------------------------------------------------------------
    // Oracle·Tibero

    private fun oracle(c: Connection, notes: MutableList<String>): Pair<String, List<Map<String, Any?>>> {
        for (view in listOf("v\$system_parameter", "v\$parameter", "v\$parameters")) {
            val rows = runCatching { Monitor.rows(c, "SELECT * FROM $view") }.getOrNull() ?: continue
            if (view != "v\$system_parameter") notes.add("Read from ${view.uppercase()}: session changes show as values.")
            val spfile = oracleSpfile(c)
            return view.uppercase() to rows.mapNotNull { r -> oracleParameter(r, spfile) }
        }
        // V$를 못 읽는 사용자: 누구나 읽을 수 있는 NLS 값만
        notes.add("Only the NLS parameters could be read: V\$SYSTEM_PARAMETER needs SELECT_CATALOG_ROLE or SELECT ANY DICTIONARY.")
        val rows = Monitor.rows(c, "SELECT parameter, value FROM nls_database_parameters")
        return "NLS_DATABASE_PARAMETERS" to rows.map { r ->
            parameter(name = r["parameter"].toString().lowercase(), value = r["value"]?.toString(), category = "NLS")
        }
    }

    // SPFILE에 적어 둔 값 (여러 값은 ORDINAL 순서로 이어 붙임). 못 읽거나 PFILE이면 빈 맵
    private fun oracleSpfile(c: Connection): Map<String, String> = runCatching {
        Monitor.rows(
            c,
            """
            SELECT name, value, ordinal FROM v${'$'}spparameter
            WHERE isspecified = 'TRUE' AND (sid = '*' OR sid = SYS_CONTEXT('USERENV', 'INSTANCE_NAME'))
            ORDER BY name, ordinal
            """,
        ).groupBy({ it["name"].toString().lowercase() }, { it["value"]?.toString().orEmpty() }).mapValues { it.value.joinToString(", ") }
    }.getOrDefault(emptyMap())

    private fun oracleParameter(r: Map<String, Any?>, spfile: Map<String, String>): Map<String, Any?>? {
        val name = r["name"]?.toString()?.lowercase() ?: return null
        val value = (r["display_value"] ?: r["value"])?.toString()
        val raw = r["value"]?.toString()
        val session = r["isses_modifiable"]?.toString().equals("TRUE", true)
        val system = r["issys_modifiable"]?.toString()?.uppercase()
        // 서버 전체에 바꿀 때 기준: 세션에서 바꿀 수 있어도 ISSYS_MODIFIABLE=FALSE면 (nls_date_format 등) SPFILE에 쓰고 다시 시작해야 한다
        val changeable = when (system) {
            "IMMEDIATE" -> if (session) SESSION else IMMEDIATE
            "DEFERRED" -> DEFERRED
            "FALSE" -> RESTART
            else -> if (session) SESSION else null
        }
        val kind = when (r["type"]?.toString()) {
            "1" -> "boolean"
            "3", "6" -> "integer"
            "2", "4" -> if (value?.contains(", ") == true) "list" else "string"
            else -> null
        }
        // Tibero V$PARAMETERS: DFLT_VALUE
        val defaultValue = (r["default_value"] ?: r["dflt_value"])?.toString()
        val isDefault = r["isdefault"]?.toString()?.let { it.equals("TRUE", true) }
            ?: defaultValue?.let { same(it, value) }
        val spfileValue = spfile[name]
        val pending = changeable == RESTART && spfileValue != null && !same(spfileValue, value) && !same(spfileValue, raw)
        return parameter(
            name = name,
            value = value,
            defaultValue = defaultValue?.takeUnless { it == "NONE" && value.isNullOrEmpty() },
            isDefault = isDefault,
            changeable = changeable,
            kind = kind,
            source = when {
                r["ismodified"]?.toString().equals("SYSTEM_MOD", true) || r["ismodified"]?.toString().equals("MODIFIED", true) -> "ALTER SYSTEM"
                spfileValue != null -> "spfile"
                isDefault == true -> "default"
                else -> null
            },
            description = r["description"]?.toString(),
            pendingRestart = pending,
            extra = mapOf(
                "spfileValue" to spfileValue,
                "deprecated" to r["isdeprecated"]?.toString().equals("TRUE", true),
                "pdbModifiable" to r["ispdb_modifiable"]?.toString()?.equals("TRUE", true),
            ),
        )
    }

    // 값 견주기: 대소문자, 따옴표, 공백을 무시한다 (SPFILE은 'a','b', V$는 a, b)
    private fun same(a: String?, b: String?): Boolean {
        fun norm(s: String?) = s.orEmpty().replace("'", "").replace("\"", "").replace(Regex("\\s+"), "").lowercase()
        return norm(a) == norm(b)
    }

    // ---------------------------------------------------------------------
    // PostgreSQL

    private fun postgres(c: Connection): List<Map<String, Any?>> =
        Monitor.rows(c, "SELECT s.*, current_setting(s.name) AS display_value FROM pg_settings s").map { r ->
            val unit = r["unit"]?.toString()
            val kind = when (r["vartype"]?.toString()) {
                "bool" -> "boolean"
                "integer" -> "integer"
                "real" -> "real"
                "enum" -> "enum"
                else -> if (r["display_value"]?.toString()?.contains(',') == true) "list" else "string"
            }
            val value = r["display_value"]?.toString() ?: r["setting"]?.toString()
            val boot = r["boot_val"]?.toString()
            val defaultValue = if (kind == "integer" || kind == "real") formatUnit(boot, unit) else boot
            val source = r["source"]?.toString()
            parameter(
                name = r["name"].toString(),
                value = value,
                defaultValue = defaultValue,
                isDefault = source == "default" || source == "override" || (defaultValue != null && defaultValue == value),
                changeable = when (r["context"]?.toString()) {
                    "user", "superuser" -> SESSION
                    "sighup" -> RELOAD
                    "backend", "superuser-backend" -> DEFERRED
                    "postmaster" -> RESTART
                    "internal" -> READONLY
                    else -> null
                },
                kind = kind,
                unit = unit,
                category = r["category"]?.toString(),
                source = listOfNotNull(source, r["sourcefile"]?.toString()?.let { f -> f + (r["sourceline"]?.let { ":$it" } ?: "") })
                    .joinToString(" "),
                description = listOfNotNull(r["short_desc"]?.toString(), r["extra_desc"]?.toString()).joinToString(" "),
                pendingRestart = r["pending_restart"] == true,
                extra = mapOf(
                    "context" to r["context"],
                    "min" to r["min_val"],
                    "max" to r["max_val"],
                    "values" to r["enumvals"],
                    "reset" to r["reset_val"],
                ),
            )
        }

    /** pg_settings의 숫자 값(단위 기준)을 PostgreSQL이 보이는 것처럼 (16384, 8kB → 128MB; 60, s → 1min) */
    internal fun formatUnit(raw: String?, unit: String?): String? {
        if (raw == null || unit.isNullOrEmpty()) return raw
        val number = raw.toLongOrNull() ?: return raw
        if (number < 0) return raw
        val memory = Regex("^(\\d*)(B|kB|MB|GB|TB)$").find(unit)
        if (memory != null) {
            val factor = memory.groupValues[1].ifEmpty { "1" }.toLong()
            val base = when (memory.groupValues[2]) {
                "B" -> 1L
                "kB" -> 1L shl 10
                "MB" -> 1L shl 20
                "GB" -> 1L shl 30
                else -> 1L shl 40
            }
            val bytes = number * factor * base
            if (bytes == 0L) return "0"
            for ((size, name) in listOf((1L shl 40) to "TB", (1L shl 30) to "GB", (1L shl 20) to "MB", (1L shl 10) to "kB")) {
                if (bytes % size == 0L) return "${bytes / size}$name"
            }
            return "${bytes}B"
        }
        val ms = when (unit) {
            "ms" -> number
            "s" -> number * 1000
            "min" -> number * 60_000
            else -> return raw
        }
        if (ms == 0L) return "0"
        for ((size, name) in listOf(86_400_000L to "d", 3_600_000L to "h", 60_000L to "min", 1000L to "s")) {
            if (ms % size == 0L) return "${ms / size}$name"
        }
        return "${ms}ms"
    }

    // ---------------------------------------------------------------------
    // MySQL·MariaDB

    private fun mysqlKind(value: String?): String = when {
        value == null -> "string"
        value.equals("ON", true) || value.equals("OFF", true) -> "boolean"
        Regex("^-?\\d+$").matches(value) -> "integer"
        Regex("^-?\\d+\\.\\d+$").matches(value) -> "real"
        else -> "string"
    }

    private fun mysql(c: Connection, notes: MutableList<String>): Pair<String, List<Map<String, Any?>>> {
        val values = Monitor.rows(c, "SHOW GLOBAL VARIABLES")
        // 8.0+: 값이 어디서 왔나 (COMPILED = 기본값)
        val info = runCatching {
            Monitor.rows(c, "SELECT variable_name, variable_source, variable_path, min_value, max_value, set_time, set_user FROM performance_schema.variables_info")
                .associateBy { it["variable_name"].toString().lowercase() }
        }.getOrNull()
        if (info == null) notes.add("Where each value came from is not known: performance_schema.variables_info could not be read (MySQL 8.0 or later).")
        // SET PERSIST로 남긴 값 (PERSIST_ONLY는 다시 시작해야 적용)
        val persisted = runCatching {
            Monitor.rows(c, "SELECT variable_name, variable_value FROM performance_schema.persisted_variables")
                .associate { it["variable_name"].toString().lowercase() to it["variable_value"]?.toString() }
        }.getOrDefault(emptyMap())
        // 8.0.32+: 범위·설명 (권한이 있어야)
        val meta = runCatching {
            Monitor.rows(c, "SELECT variable_name, variable_scope, data_type, documentation FROM performance_schema.variables_metadata")
                .associateBy { it["variable_name"].toString().lowercase() }
        }.getOrDefault(emptyMap())
        val list = values.map { r ->
            val name = r["variable_name"].toString().lowercase()
            val value = r["value"]?.toString()
            val i = info?.get(name)
            val m = meta[name]
            val from = i?.get("variable_source")?.toString()
            val persist = persisted[name]
            parameter(
                name = name,
                value = value,
                isDefault = from?.let { it == "COMPILED" },
                changeable = when (m?.get("variable_scope")?.toString()) {
                    "SESSION", "SESSION_ONLY" -> SESSION
                    "GLOBAL" -> IMMEDIATE
                    else -> null
                },
                kind = when (m?.get("data_type")?.toString()?.lowercase()) {
                    "boolean" -> "boolean"
                    "integer" -> "integer"
                    "numeric" -> "real"
                    "enumeration", "set" -> "enum"
                    null -> mysqlKind(value)
                    else -> "string"
                },
                source = when (from) {
                    null -> null
                    "EXPLICIT", "EXTRA" -> listOfNotNull(from, i["variable_path"]?.toString()?.takeIf { it.isNotEmpty() }).joinToString(" ")
                    "DYNAMIC" -> listOfNotNull("SET GLOBAL", i["set_user"]?.toString()?.takeIf { it.isNotEmpty() }?.let { "by $it" }).joinToString(" ")
                    else -> from
                },
                description = m?.get("documentation")?.toString(),
                pendingRestart = persist != null && persist != value && from != "PERSISTED",
                extra = mapOf("min" to i?.get("min_value"), "max" to i?.get("max_value"), "setTime" to i?.get("set_time"), "persisted" to persist),
            )
        }
        return "SHOW GLOBAL VARIABLES" to list
    }

    private fun mariadb(c: Connection, notes: MutableList<String>): Pair<String, List<Map<String, Any?>>> {
        val rows = runCatching { Monitor.rows(c, "SELECT * FROM information_schema.system_variables") }.getOrNull()
            ?: return mysql(c, notes)
        return "INFORMATION_SCHEMA.SYSTEM_VARIABLES" to rows.map { r ->
            val value = r["global_value"]?.toString() ?: r["session_value"]?.toString()
            val readOnly = r["read_only"]?.toString() == "YES"
            val origin = r["global_value_origin"]?.toString()
            val type = r["variable_type"]?.toString()?.uppercase().orEmpty()
            parameter(
                name = r["variable_name"].toString().lowercase(),
                value = value,
                defaultValue = r["default_value"]?.toString(),
                isDefault = origin == "COMPILE-TIME" || (r["default_value"] != null && r["default_value"]?.toString() == value),
                changeable = when {
                    readOnly -> RESTART
                    r["variable_scope"]?.toString()?.startsWith("SESSION") == true -> SESSION
                    else -> IMMEDIATE
                },
                kind = when {
                    type == "BOOLEAN" -> "boolean"
                    type.contains("INT") -> "integer"
                    type == "DOUBLE" -> "real"
                    type == "ENUM" || type == "SET" || type == "FLAGSET" -> "enum"
                    else -> "string"
                },
                source = when (origin) {
                    "COMPILE-TIME" -> "default"
                    "CONFIG" -> "config"
                    "COMMAND-LINE" -> "command line"
                    "AUTO" -> "auto"
                    "SQL" -> "SET GLOBAL"
                    else -> origin
                },
                description = r["variable_comment"]?.toString(),
                extra = mapOf("min" to r["numeric_min_value"], "max" to r["numeric_max_value"], "values" to r["enum_value_list"]),
            )
        }
    }

    // ---------------------------------------------------------------------

    private fun parameter(
        name: String,
        value: String?,
        defaultValue: String? = null,
        isDefault: Boolean? = null,
        changeable: String? = null,
        kind: String? = null,
        unit: String? = null,
        category: String? = null,
        source: String? = null,
        description: String? = null,
        pendingRestart: Boolean = false,
        extra: Map<String, Any?> = emptyMap(),
    ): Map<String, Any?> = linkedMapOf<String, Any?>(
        "name" to name,
        "value" to value,
        "defaultValue" to defaultValue,
        "isDefault" to isDefault,
        "changeable" to changeable,
        "kind" to kind,
        "unit" to unit,
        "category" to category,
        "source" to source?.takeIf { it.isNotEmpty() },
        "description" to description?.takeIf { it.isNotEmpty() },
        "pendingRestart" to pendingRestart,
    ).apply { extra.forEach { (k, v) -> if (v != null) put(k, v) } }
}
