package dbaro.engine.exec

import dbaro.engine.exec.SqlText.Family
import java.sql.Connection
import java.sql.SQLException

/**
 * 사용자·권한 보기: 사용자와 롤 목록, 한 사용자(롤)의 권한, 한 객체에 준 권한.
 *
 * 권한 행마다 그 권한을 주는 GRANT와 거두는 REVOKE 문장을 붙인다 (앱은 실행하지 않고 쿼리 탭에 연다).
 * 비밀번호 해시는 읽지 않는다 (MySQL SHOW GRANTS의 IDENTIFIED BY PASSWORD '...'도 지운다).
 *
 * - Oracle·Tibero: DBA_USERS·DBA_ROLES·DBA_SYS_PRIVS·DBA_ROLE_PRIVS·DBA_TAB_PRIVS·DBA_COL_PRIVS·DBA_TS_QUOTAS
 *   (SELECT_CATALOG_ROLE이 없으면 ALL_USERS, USER_*·ROLE_*·ALL_TAB_PRIVS로 내 것만)
 * - PostgreSQL: pg_roles(속성), pg_auth_members(롤 멤버), 지금 DB의 데이터베이스·스키마·테이블·컬럼·함수 ACL (aclexplode)
 * - MySQL·MariaDB: mysql.user, 롤(MySQL mysql.role_edges, MariaDB mysql.roles_mapping), information_schema의
 *   USER_·SCHEMA_·TABLE_·COLUMN_PRIVILEGES, SHOW GRANTS (mysql.user를 못 읽으면 지금 사용자만)
 */
internal object Users {
    private const val PASSWORD = "change_me"
    private val ORACLE_SYSTEM_ROLES = setOf(
        "CONNECT", "RESOURCE", "DBA", "SELECT_CATALOG_ROLE", "EXECUTE_CATALOG_ROLE", "EXP_FULL_DATABASE", "IMP_FULL_DATABASE",
    )
    private val TIBERO_SYSTEM_USERS = setOf("SYS", "SYSCAT", "SYSGIS", "OUTLN", "TIBERO", "TIBERO1", "PUBLIC")
    private val MYSQL_SYSTEM_USERS = setOf("mysql.sys", "mysql.session", "mysql.infoschema", "mariadb.sys")

    private fun oracleFamily(type: String) = type == "oracle" || type == "tibero"
    private fun mysqlFamily(type: String) = type == "mysql" || type == "mariadb"

    // ---------------------------------------------------------------------
    // 목록

    fun list(type: String, c: Connection): Map<String, Any?> {
        val notes = ArrayList<String>()
        return when {
            oracleFamily(type) -> oracleList(type, c, notes)
            type == "postgres" -> postgresList(c)
            mysqlFamily(type) -> mysqlList(type, c, notes)
            else -> throw SQLException("Users and privileges are not supported for $type.")
        } + ("notes" to notes)
    }

    private fun canRead(c: Connection, view: String) = runCatching { Monitor.rows(c, "SELECT 1 FROM $view WHERE 1 = 0") }.isSuccess

    private fun oracleList(type: String, c: Connection, notes: MutableList<String>): Map<String, Any?> {
        val current = Monitor.scalar(c, "SELECT USER FROM DUAL")
        val principals = ArrayList<Map<String, Any?>>()
        val users = runCatching { Monitor.rows(c, "SELECT * FROM dba_users ORDER BY username") }.getOrNull()
        val full = users != null
        for (r in users ?: Monitor.rows(c, "SELECT * FROM all_users ORDER BY username")) {
            val name = r["username"].toString()
            val status = r["account_status"]?.toString()
            principals.add(
                mapOf(
                    "name" to name,
                    "kind" to "user",
                    "status" to status,
                    "locked" to (status?.contains("LOCKED") == true),
                    "created" to r["created"],
                    "expires" to r["expiry_date"],
                    "lastLogin" to r["last_login"],
                    "defaultTablespace" to r["default_tablespace"],
                    "temporaryTablespace" to r["temporary_tablespace"],
                    "profile" to r["profile"],
                    "authentication" to r["authentication_type"],
                    "system" to (r["oracle_maintained"] == "Y" || (type == "tibero" && name in TIBERO_SYSTEM_USERS)),
                    "current" to (name == current),
                    "grantee" to oracleName(name),
                ),
            )
        }
        val roles = if (full) runCatching { Monitor.rows(c, "SELECT * FROM dba_roles ORDER BY role") }.getOrNull() else null
        for (r in roles ?: runCatching { Monitor.rows(c, "SELECT granted_role AS role FROM user_role_privs ORDER BY granted_role") }.getOrDefault(emptyList())) {
            val name = r["role"].toString()
            principals.add(
                mapOf(
                    "name" to name,
                    "kind" to "role",
                    "authentication" to (r["authentication_type"] ?: r["password_required"]),
                    "system" to (r["oracle_maintained"] == "Y" || name in ORACLE_SYSTEM_ROLES),
                    "grantee" to oracleName(name),
                ),
            )
        }
        principals.add(mapOf("name" to "PUBLIC", "kind" to "role", "system" to true, "grantee" to "PUBLIC"))
        if (!full) notes.add("Only your own account and roles are shown in full: reading DBA_USERS needs SELECT_CATALOG_ROLE or SELECT ANY DICTIONARY.")
        return mapOf("principals" to principals, "current" to current, "full" to full)
    }

    private fun postgresList(c: Connection): Map<String, Any?> {
        val current = Monitor.scalar(c, "SELECT current_user")
        val rows = Monitor.rows(
            c,
            """
            SELECT r.rolname, r.rolsuper, r.rolinherit, r.rolcreaterole, r.rolcreatedb, r.rolcanlogin, r.rolreplication,
                   r.rolbypassrls, r.rolconnlimit, r.rolvaliduntil::text AS validuntil,
                   pg_catalog.shobj_description(r.oid, 'pg_authid') AS comment
              FROM pg_catalog.pg_roles r
             ORDER BY r.rolname
            """,
        )
        val principals = rows.map { r ->
            val name = r["rolname"].toString()
            val login = r["rolcanlogin"] == true
            mapOf(
                "name" to name,
                "kind" to if (login) "user" else "role",
                "status" to if (login) "LOGIN" else null,
                "attributes" to pgAttributes(r),
                "expires" to r["validuntil"],
                "comment" to r["comment"],
                "connectionLimit" to r["rolconnlimit"],
                "system" to name.startsWith("pg_"),
                "current" to (name == current),
                "grantee" to pgName(name),
            )
        } + mapOf("name" to "PUBLIC", "kind" to "role", "system" to true, "grantee" to "PUBLIC")
        return mapOf("principals" to principals, "current" to current, "full" to true)
    }

    private fun pgAttributes(r: Map<String, Any?>): List<String> = buildList {
        if (r["rolsuper"] == true) add("SUPERUSER")
        if (r["rolcreatedb"] == true) add("CREATEDB")
        if (r["rolcreaterole"] == true) add("CREATEROLE")
        if (r["rolcanlogin"] == true) add("LOGIN")
        if (r["rolreplication"] == true) add("REPLICATION")
        if (r["rolbypassrls"] == true) add("BYPASSRLS")
        if (r["rolinherit"] == false) add("NOINHERIT")
    }

    private fun mysqlList(type: String, c: Connection, notes: MutableList<String>): Map<String, Any?> {
        val current = Monitor.scalar(c, "SELECT CURRENT_USER()")
        val users = runCatching { Monitor.rows(c, "SELECT * FROM mysql.user ORDER BY User, Host") }.getOrNull()
        val principals = ArrayList<Map<String, Any?>>()
        if (users == null) {
            val user = current?.substringBeforeLast('@') ?: ""
            val host = current?.substringAfterLast('@', "%") ?: "%"
            principals.add(mysqlPrincipal(user, host, "user", null, current))
            for (r in runCatching { Monitor.rows(c, "SELECT ROLE_NAME, ROLE_HOST FROM information_schema.APPLICABLE_ROLES") }.getOrDefault(emptyList())) {
                principals.add(mysqlPrincipal(r["role_name"].toString(), r["role_host"]?.toString() ?: "", "role", null, current))
            }
            notes.add("Only your own account is shown: reading mysql.user needs the SELECT privilege on the mysql database.")
            return mapOf("principals" to principals, "current" to current, "full" to false)
        }
        // MySQL 롤: 다른 계정에 준 적이 있거나, CREATE ROLE로 만든 계정 (잠기고 비밀번호가 만료되고 비어 있음)
        val granted = if (type == "mysql") runCatching {
            Monitor.rows(c, "SELECT DISTINCT FROM_USER, FROM_HOST FROM mysql.role_edges").map { it["from_user"].toString() + "@" + it["from_host"] }.toSet()
        }.getOrDefault(emptySet()) else emptySet()
        for (r in users) {
            val user = r["user"]?.toString() ?: ""
            val host = r["host"]?.toString() ?: ""
            val locked = r["account_locked"]?.toString() == "Y"
            val role = when (type) {
                "mariadb" -> r["is_role"]?.toString() == "Y"
                else -> "$user@$host" in granted || (locked && r["password_expired"]?.toString() == "Y" && r["authentication_string"]?.toString().isNullOrEmpty())
            }
            principals.add(
                mysqlPrincipal(user, host, if (role) "role" else "user", r, current) + mapOf(
                    "status" to when {
                        role -> null
                        locked -> "LOCKED"
                        r["password_expired"]?.toString() == "Y" -> "EXPIRED"
                        else -> "OPEN"
                    },
                    "locked" to locked,
                    "authentication" to r["plugin"],
                    "passwordChanged" to r["password_last_changed"],
                    "connectionLimit" to r["max_user_connections"],
                ),
            )
        }
        return mapOf("principals" to principals, "current" to current, "full" to true)
    }

    private fun mysqlPrincipal(user: String, host: String, kind: String, r: Map<String, Any?>?, current: String?): Map<String, Any?> =
        mapOf(
            "name" to if (kind == "role" && host.isEmpty()) user else "$user@$host",
            "user" to user,
            "host" to host,
            "kind" to kind,
            "system" to (user in MYSQL_SYSTEM_USERS || user.isEmpty()),
            "current" to ("$user@$host" == current),
            "grantee" to mysqlAccount(user, host),
        )

    // ---------------------------------------------------------------------
    // 한 사용자·롤의 권한

    fun details(type: String, c: Connection, name: String, host: String?, kind: String?): Map<String, Any?> = when {
        oracleFamily(type) -> oracleDetails(c, name, kind)
        type == "postgres" -> postgresDetails(c, name)
        mysqlFamily(type) -> mysqlDetails(type, c, name, host ?: "%", kind)
        else -> throw SQLException("Users and privileges are not supported for $type.")
    }

    private fun yes(v: Any?) = v == true || v?.toString().equals("YES", true) || v?.toString() == "Y"

    private fun oracleDetails(c: Connection, name: String, kind: String?): Map<String, Any?> {
        val notes = ArrayList<String>()
        val current = Monitor.scalar(c, "SELECT USER FROM DUAL")
        val full = canRead(c, "dba_sys_privs")
        val grantee = oracleName(name)
        val role = kind == "role" || name == "PUBLIC"
        val partial = !full && name != current && !role
        if (partial) notes.add("You can see only the privileges that were granted to you or by you: the rest needs SELECT_CATALOG_ROLE.")

        val system = when {
            full -> Monitor.rows(c, "SELECT privilege, admin_option FROM dba_sys_privs WHERE grantee = ? ORDER BY privilege", name)
            name == current -> Monitor.rows(c, "SELECT privilege, admin_option FROM user_sys_privs ORDER BY privilege")
            role -> runCatching { Monitor.rows(c, "SELECT privilege, admin_option FROM role_sys_privs WHERE role = ? ORDER BY privilege", name) }.getOrDefault(emptyList())
            else -> emptyList()
        }.map { r ->
            val p = r["privilege"].toString()
            val admin = yes(r["admin_option"])
            mapOf(
                "privilege" to p, "admin" to admin,
                "grant" to "GRANT $p TO $grantee" + (if (admin) " WITH ADMIN OPTION" else ""),
                "revoke" to "REVOKE $p FROM $grantee",
            )
        }
        val roles = when {
            full -> Monitor.rows(c, "SELECT granted_role, admin_option, default_role FROM dba_role_privs WHERE grantee = ? ORDER BY granted_role", name)
            name == current -> Monitor.rows(c, "SELECT granted_role, admin_option, default_role FROM user_role_privs ORDER BY granted_role")
            role -> runCatching { Monitor.rows(c, "SELECT granted_role, admin_option FROM role_role_privs WHERE role = ? ORDER BY granted_role", name) }.getOrDefault(emptyList())
            else -> emptyList()
        }.map { r ->
            val granted = oracleName(r["granted_role"].toString())
            val admin = yes(r["admin_option"])
            mapOf(
                "role" to r["granted_role"], "admin" to admin, "default" to r["default_role"]?.let { yes(it) },
                "grant" to "GRANT $granted TO $grantee" + (if (admin) " WITH ADMIN OPTION" else ""),
                "revoke" to "REVOKE $granted FROM $grantee",
            )
        }
        val members = if (role && full) {
            Monitor.rows(c, "SELECT grantee, admin_option FROM dba_role_privs WHERE granted_role = ? ORDER BY grantee", name).map { r ->
                val member = oracleName(r["grantee"].toString())
                val admin = yes(r["admin_option"])
                mapOf(
                    "grantee" to r["grantee"], "admin" to admin,
                    "grant" to "GRANT $grantee TO $member" + (if (admin) " WITH ADMIN OPTION" else ""),
                    "revoke" to "REVOKE $grantee FROM $member",
                )
            }
        } else emptyList()

        val objectRows = ArrayList<Map<String, Any?>>()
        if (full) {
            for (r in Monitor.rows(c, "SELECT * FROM dba_tab_privs WHERE grantee = ? ORDER BY owner, table_name, privilege", name)) {
                objectRows.add(oracleObject(r["owner"]?.toString(), r["table_name"].toString(), null, r, grantee))
            }
            for (r in Monitor.rows(c, "SELECT * FROM dba_col_privs WHERE grantee = ? ORDER BY owner, table_name, column_name, privilege", name)) {
                objectRows.add(oracleObject(r["owner"]?.toString(), r["table_name"].toString(), r["column_name"]?.toString(), r, grantee))
            }
        } else {
            for (r in runCatching { Monitor.rows(c, "SELECT * FROM all_tab_privs WHERE grantee = ? ORDER BY table_schema, table_name, privilege", name) }.getOrDefault(emptyList())) {
                objectRows.add(oracleObject(r["table_schema"]?.toString(), r["table_name"].toString(), null, r, grantee))
            }
            for (r in runCatching { Monitor.rows(c, "SELECT * FROM all_col_privs WHERE grantee = ? ORDER BY table_schema, table_name, column_name", name) }.getOrDefault(emptyList())) {
                objectRows.add(oracleObject(r["table_schema"]?.toString(), r["table_name"].toString(), r["column_name"]?.toString(), r, grantee))
            }
        }

        val user = if (!role) runCatching {
            Monitor.rows(c, if (full) "SELECT * FROM dba_users WHERE username = ?" else "SELECT * FROM all_users WHERE username = ?", name).firstOrNull()
        }.getOrNull() else null
        val quotas = if (!role) runCatching {
            if (full) Monitor.rows(c, "SELECT tablespace_name, bytes, max_bytes FROM dba_ts_quotas WHERE username = ? ORDER BY tablespace_name", name)
            else if (name == current) Monitor.rows(c, "SELECT tablespace_name, bytes, max_bytes FROM user_ts_quotas ORDER BY tablespace_name")
            else emptyList()
        }.getOrDefault(emptyList()) else emptyList()

        val script = StringBuilder()
        if (name != "PUBLIC") {
            if (role) script.append("CREATE ROLE $grantee;\n")
            else {
                val auth = user?.get("authentication_type")?.toString()
                script.append("CREATE USER $grantee ")
                script.append(
                    when (auth) {
                        "EXTERNAL" -> "IDENTIFIED EXTERNALLY"
                        "GLOBAL" -> "IDENTIFIED GLOBALLY"
                        "NONE" -> "NO AUTHENTICATION"
                        else -> "IDENTIFIED BY \"$PASSWORD\""
                    },
                )
                user?.get("default_tablespace")?.let { script.append("\n  DEFAULT TABLESPACE ${oracleName(it.toString())}") }
                user?.get("temporary_tablespace")?.let { script.append("\n  TEMPORARY TABLESPACE ${oracleName(it.toString())}") }
                user?.get("profile")?.let { if (it != "DEFAULT") script.append("\n  PROFILE ${oracleName(it.toString())}") }
                if (user?.get("account_status")?.toString()?.contains("LOCKED") == true) script.append("\n  ACCOUNT LOCK")
                script.append(";\n")
                for (q in quotas) {
                    val max = (q["max_bytes"] as? Number)?.toLong() ?: -1
                    val size = if (max < 0) "UNLIMITED" else if (max % (1024 * 1024) == 0L) "${max / (1024 * 1024)}M" else "${max}"
                    script.append("ALTER USER $grantee QUOTA $size ON ${oracleName(q["tablespace_name"].toString())};\n")
                }
            }
        }
        for (r in system + roles + objectRows) script.append(r["grant"]).append(";\n")
        if (!role) {
            val nonDefault = roles.filter { it["default"] == false }.map { oracleName(it["role"].toString()) }
            if (nonDefault.isNotEmpty() && roles.isNotEmpty()) {
                script.append("ALTER USER $grantee DEFAULT ROLE ALL EXCEPT ${nonDefault.joinToString(", ")};\n")
            }
        }
        if (objectRows.any { it["column"] != null }) {
            notes.add("Oracle revokes a column privilege only with the whole privilege on the table: REVOKE UPDATE ON table also takes back UPDATE (column).")
        }
        return mapOf(
            "name" to name, "kind" to if (role) "role" else "user", "grantee" to grantee,
            "systemPrivileges" to system, "roles" to roles, "members" to members, "objectPrivileges" to objectRows,
            "quotas" to quotas.map { mapOf("tablespace" to it["tablespace_name"], "bytes" to it["bytes"], "maxBytes" to it["max_bytes"]) },
            "script" to script.toString().trimEnd(), "notes" to notes, "full" to full,
        )
    }

    private fun oracleObject(owner: String?, table: String, column: String?, r: Map<String, Any?>, grantee: String): Map<String, Any?> {
        val privilege = r["privilege"].toString()
        val type = r["type"]?.toString()
        val grantable = yes(r["grantable"])
        val target = if (type == "DIRECTORY" || type == "EDITION") "$type ${oracleName(table)}"
        else (owner?.let { oracleName(it) + "." } ?: "") + oracleName(table)
        val col = column?.let { " (${oracleName(it)})" } ?: ""
        return mapOf(
            "objectType" to (if (column != null) "COLUMN" else type ?: "OBJECT"),
            "schema" to owner, "object" to table, "column" to column, "privilege" to privilege,
            "grantable" to grantable, "grantor" to r["grantor"],
            "grant" to "GRANT $privilege$col ON $target TO $grantee" + (if (grantable) " WITH GRANT OPTION" else ""),
            "revoke" to "REVOKE $privilege ON $target FROM $grantee",
        )
    }

    private fun postgresDetails(c: Connection, name: String): Map<String, Any?> {
        val notes = ArrayList<String>()
        val public = name == "PUBLIC"
        val grantee = pgName(name)
        val role = if (public) null else Monitor.rows(
            c,
            """
            SELECT r.oid, r.rolname, r.rolsuper, r.rolinherit, r.rolcreaterole, r.rolcreatedb, r.rolcanlogin, r.rolreplication,
                   r.rolbypassrls, r.rolconnlimit, r.rolvaliduntil::text AS validuntil,
                   pg_catalog.shobj_description(r.oid, 'pg_authid') AS comment
              FROM pg_catalog.pg_roles r WHERE r.rolname = ?
            """,
            name,
        ).firstOrNull() ?: throw SQLException("There is no role $name.")
        val oid = if (public) 0L else (role!!["oid"] as Number).toLong()

        val attributes = if (role == null) emptyList() else pgAttributes(role).map { a ->
            val off = if (a == "NOINHERIT") "INHERIT" else "NO$a"
            mapOf("privilege" to a, "admin" to false, "grant" to "ALTER ROLE $grantee $a", "revoke" to "ALTER ROLE $grantee $off")
        }
        val roles = if (public) emptyList() else Monitor.rows(
            c,
            """
            SELECT r.rolname AS role, m.admin_option FROM pg_catalog.pg_auth_members m
              JOIN pg_catalog.pg_roles r ON r.oid = m.roleid
             WHERE m.member = ? ORDER BY r.rolname
            """,
            oid,
        ).map { r ->
            val granted = pgName(r["role"].toString())
            val admin = yes(r["admin_option"])
            mapOf(
                "role" to r["role"], "admin" to admin,
                "grant" to "GRANT $granted TO $grantee" + (if (admin) " WITH ADMIN OPTION" else ""),
                "revoke" to "REVOKE $granted FROM $grantee",
            )
        }
        val members = if (public) emptyList() else Monitor.rows(
            c,
            """
            SELECT r.rolname AS grantee, m.admin_option FROM pg_catalog.pg_auth_members m
              JOIN pg_catalog.pg_roles r ON r.oid = m.member
             WHERE m.roleid = ? ORDER BY r.rolname
            """,
            oid,
        ).map { r ->
            val member = pgName(r["grantee"].toString())
            val admin = yes(r["admin_option"])
            mapOf(
                "grantee" to r["grantee"], "admin" to admin,
                "grant" to "GRANT $grantee TO $member" + (if (admin) " WITH ADMIN OPTION" else ""),
                "revoke" to "REVOKE $grantee FROM $member",
            )
        }

        val objects = pgObjectPrivileges(c, "a.grantee = ?", listOf(oid)) { _ -> grantee }
        val owns = if (public) emptyList() else runCatching {
            Monitor.rows(
                c,
                """
                SELECT 'DATABASE' AS kind, count(*) AS n FROM pg_catalog.pg_database WHERE datdba = ?
                UNION ALL
                SELECT 'SCHEMA', count(*) FROM pg_catalog.pg_namespace WHERE nspowner = ? AND nspname NOT LIKE 'pg\_%' AND nspname <> 'information_schema'
                UNION ALL
                SELECT 'TABLE', count(*) FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
                 WHERE c.relowner = ? AND c.relkind IN ('r', 'p', 'v', 'm', 'S', 'f') AND n.nspname NOT LIKE 'pg\_%' AND n.nspname <> 'information_schema'
                """,
                oid, oid, oid,
            ).filter { ((it["n"] as? Number)?.toLong() ?: 0L) > 0 }.map { mapOf("objectType" to it["kind"], "count" to it["n"]) }
        }.getOrDefault(emptyList())

        val script = StringBuilder()
        if (role != null) {
            val login = role["rolcanlogin"] == true
            script.append("CREATE ROLE $grantee")
            val options = pgAttributes(role).toMutableList()
            if (login) options.add("PASSWORD '$PASSWORD'")
            val limit = (role["rolconnlimit"] as? Number)?.toLong() ?: -1
            if (limit >= 0) options.add("CONNECTION LIMIT $limit")
            role["validuntil"]?.let { options.add("VALID UNTIL '$it'") }
            if (options.isNotEmpty()) script.append(" WITH ").append(options.joinToString(" "))
            script.append(";\n")
            role["comment"]?.let { script.append("COMMENT ON ROLE $grantee IS '${it.toString().replace("'", "''")}';\n") }
        }
        for (r in roles + objects) script.append(r["grant"]).append(";\n")
        notes.add("Privileges on schemas, tables, columns and functions are those of the database you are connected to.")
        if (owns.isNotEmpty()) notes.add("The owner of an object has every privilege on it without a GRANT.")
        return mapOf(
            "name" to name, "kind" to if (role?.get("rolcanlogin") == true) "user" else "role", "grantee" to grantee,
            "systemPrivileges" to attributes, "roles" to roles, "members" to members, "objectPrivileges" to objects,
            "owns" to owns, "script" to script.toString().trimEnd(), "notes" to notes, "full" to true,
        )
    }

    /**
     * 지금 DB의 데이터베이스·스키마·테이블(뷰·시퀀스)·컬럼·함수 ACL을 펼친다. where는 aclexplode 결과 a에 대한 조건.
     * granteeOf(행) → 문장에 쓸 받는 사람
     */
    private fun pgObjectPrivileges(
        c: Connection, where: String, binds: List<Any?>, extra: String = "", granteeOf: (Map<String, Any?>) -> String,
    ): List<Map<String, Any?>> {
        val system = "n.nspname NOT LIKE 'pg\\_%' AND n.nspname <> 'information_schema'"
        val sql = """
            SELECT 'DATABASE' AS object_type, NULL AS schema, d.datname AS object, NULL AS col, NULL AS args, a.privilege_type, a.is_grantable,
                   pg_catalog.pg_get_userbyid(a.grantor) AS grantor, a.grantee
              FROM pg_catalog.pg_database d CROSS JOIN LATERAL pg_catalog.aclexplode(d.datacl) a
             WHERE d.datname = pg_catalog.current_database() AND $where ${extra.replace("{schema}", "NULL").replace("{object}", "d.datname")}
            UNION ALL
            SELECT 'SCHEMA', NULL, n.nspname, NULL, NULL, a.privilege_type, a.is_grantable, pg_catalog.pg_get_userbyid(a.grantor), a.grantee
              FROM pg_catalog.pg_namespace n CROSS JOIN LATERAL pg_catalog.aclexplode(n.nspacl) a
             WHERE $system AND $where ${extra.replace("{schema}", "NULL").replace("{object}", "n.nspname")}
            UNION ALL
            SELECT CASE c.relkind WHEN 'v' THEN 'VIEW' WHEN 'm' THEN 'MATERIALIZED VIEW' WHEN 'S' THEN 'SEQUENCE' WHEN 'f' THEN 'FOREIGN TABLE' ELSE 'TABLE' END,
                   n.nspname, c.relname, NULL, NULL, a.privilege_type, a.is_grantable, pg_catalog.pg_get_userbyid(a.grantor), a.grantee
              FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
              CROSS JOIN LATERAL pg_catalog.aclexplode(c.relacl) a
             WHERE c.relkind IN ('r', 'p', 'v', 'm', 'S', 'f') AND $system AND $where ${extra.replace("{schema}", "n.nspname").replace("{object}", "c.relname")}
            UNION ALL
            SELECT 'COLUMN', n.nspname, c.relname, t.attname, NULL, a.privilege_type, a.is_grantable, pg_catalog.pg_get_userbyid(a.grantor), a.grantee
              FROM pg_catalog.pg_attribute t JOIN pg_catalog.pg_class c ON c.oid = t.attrelid
              JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace
              CROSS JOIN LATERAL pg_catalog.aclexplode(t.attacl) a
             WHERE t.attnum > 0 AND NOT t.attisdropped AND t.attacl IS NOT NULL AND $system AND $where ${extra.replace("{schema}", "n.nspname").replace("{object}", "c.relname")}
            UNION ALL
            SELECT CASE WHEN p.prokind = 'p' THEN 'PROCEDURE' ELSE 'FUNCTION' END, n.nspname, p.proname, NULL,
                   pg_catalog.pg_get_function_identity_arguments(p.oid), a.privilege_type, a.is_grantable, pg_catalog.pg_get_userbyid(a.grantor), a.grantee
              FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace
              CROSS JOIN LATERAL pg_catalog.aclexplode(p.proacl) a
             WHERE $system AND $where ${extra.replace("{schema}", "n.nspname").replace("{object}", "p.proname")}
            ORDER BY 1, 2, 3, 4, 6
        """
        // 조건마다 바인드를 되풀이한다 (UNION의 다섯 갈래)
        val all = (0 until 5).flatMap { binds }
        return Monitor.rows(c, sql, *all.toTypedArray()).map { r ->
            val type = r["object_type"].toString()
            val schema = r["schema"]?.toString()
            val obj = r["object"].toString()
            val column = r["col"]?.toString()
            val privilege = r["privilege_type"].toString()
            val grantable = yes(r["is_grantable"])
            val qualified = (schema?.let { pgName(it) + "." } ?: "") + pgName(obj)
            val target = when (type) {
                "DATABASE" -> "DATABASE ${pgName(obj)}"
                "SCHEMA" -> "SCHEMA ${pgName(obj)}"
                "SEQUENCE" -> "SEQUENCE $qualified"
                "FUNCTION", "PROCEDURE" -> "$type $qualified(${r["args"] ?: ""})"
                else -> "TABLE $qualified"
            }
            val to = granteeOf(r)
            val col = column?.let { " (${pgName(it)})" } ?: ""
            mapOf(
                "objectType" to type, "schema" to schema, "object" to if (type == "FUNCTION" || type == "PROCEDURE") "$obj(${r["args"] ?: ""})" else obj,
                "column" to column, "privilege" to privilege, "grantable" to grantable, "grantor" to r["grantor"],
                "granteeOid" to r["grantee"],
                "grant" to "GRANT $privilege$col ON $target TO $to" + (if (grantable) " WITH GRANT OPTION" else ""),
                "revoke" to "REVOKE $privilege$col ON $target FROM $to",
            )
        }
    }

    private fun mysqlDetails(type: String, c: Connection, user: String, host: String, kind: String?): Map<String, Any?> {
        val notes = ArrayList<String>()
        val mariaRole = type == "mariadb" && kind == "role"
        val grantee = if (mariaRole) mysqlString(user) else mysqlAccount(user, host)
        // information_schema의 GRANTEE: 'user'@'host' (MariaDB 롤은 'role'@'')
        val infoGrantee = "'${user.replace("'", "''")}'@'${(if (mariaRole) "" else host).replace("'", "''")}'"
        val global = Monitor.rows(
            c, "SELECT PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.USER_PRIVILEGES WHERE GRANTEE = ? ORDER BY PRIVILEGE_TYPE", infoGrantee,
        ).filter { it["privilege_type"] != "USAGE" }.map { r ->
            val p = r["privilege_type"].toString()
            val grantable = yes(r["is_grantable"])
            mapOf(
                "privilege" to p, "admin" to grantable,
                "grant" to "GRANT $p ON *.* TO $grantee" + (if (grantable) " WITH GRANT OPTION" else ""),
                "revoke" to "REVOKE $p ON *.* FROM $grantee",
            )
        }
        val objects = ArrayList<Map<String, Any?>>()
        fun add(type: String, schema: String?, obj: String?, column: String?, privilege: String, grantable: Boolean) {
            val target = when (type) {
                "DATABASE" -> "${mysqlName(schema!!)}.*"
                "PROCEDURE", "FUNCTION" -> "$type ${mysqlName(schema!!)}.${mysqlName(obj!!)}"
                else -> "${mysqlName(schema!!)}.${mysqlName(obj!!)}"
            }
            val col = column?.let { " (${mysqlName(it)})" } ?: ""
            objects.add(
                mapOf(
                    "objectType" to type, "schema" to schema, "object" to obj, "column" to column, "privilege" to privilege,
                    "grantable" to grantable, "grantor" to null,
                    "grant" to "GRANT $privilege$col ON $target TO $grantee" + (if (grantable) " WITH GRANT OPTION" else ""),
                    "revoke" to "REVOKE $privilege$col ON $target FROM $grantee",
                ),
            )
        }
        for (r in Monitor.rows(c, "SELECT TABLE_SCHEMA, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.SCHEMA_PRIVILEGES WHERE GRANTEE = ? ORDER BY 1, 2", infoGrantee)) {
            add("DATABASE", r["table_schema"].toString(), null, null, r["privilege_type"].toString(), yes(r["is_grantable"]))
        }
        for (r in Monitor.rows(c, "SELECT TABLE_SCHEMA, TABLE_NAME, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.TABLE_PRIVILEGES WHERE GRANTEE = ? ORDER BY 1, 2, 3", infoGrantee)) {
            add("TABLE", r["table_schema"].toString(), r["table_name"].toString(), null, r["privilege_type"].toString(), yes(r["is_grantable"]))
        }
        for (r in Monitor.rows(
            c, "SELECT TABLE_SCHEMA, TABLE_NAME, COLUMN_NAME, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.COLUMN_PRIVILEGES WHERE GRANTEE = ? ORDER BY 1, 2, 3, 4",
            infoGrantee,
        )) {
            add("COLUMN", r["table_schema"].toString(), r["table_name"].toString(), r["column_name"].toString(), r["privilege_type"].toString(), yes(r["is_grantable"]))
        }
        runCatching {
            for (r in Monitor.rows(c, "SELECT Db, Routine_name, Routine_type, Proc_priv FROM mysql.procs_priv WHERE User = ? AND Host = ? ORDER BY 1, 2", user, if (mariaRole) "" else host)) {
                for (p in r["proc_priv"].toString().split(',').map { it.trim() }.filter { it.isNotEmpty() && it != "Grant" }) {
                    add(r["routine_type"].toString(), r["db"].toString(), r["routine_name"].toString(), null, p.uppercase(), r["proc_priv"].toString().contains("Grant"))
                }
            }
        }

        val roles = ArrayList<Map<String, Any?>>()
        val members = ArrayList<Map<String, Any?>>()
        if (type == "mysql") {
            val defaults = runCatching {
                Monitor.rows(c, "SELECT DEFAULT_ROLE_USER, DEFAULT_ROLE_HOST FROM mysql.default_roles WHERE USER = ? AND HOST = ?", user, host)
                    .map { it["default_role_user"].toString() + "@" + it["default_role_host"] }.toSet()
            }.getOrDefault(emptySet())
            runCatching {
                for (r in Monitor.rows(c, "SELECT FROM_USER, FROM_HOST, WITH_ADMIN_OPTION FROM mysql.role_edges WHERE TO_USER = ? AND TO_HOST = ? ORDER BY 1", user, host)) {
                    val ru = r["from_user"].toString()
                    val rh = r["from_host"].toString()
                    val admin = yes(r["with_admin_option"])
                    roles.add(
                        mapOf(
                            "role" to "$ru@$rh", "admin" to admin, "default" to ("$ru@$rh" in defaults),
                            "grant" to "GRANT ${mysqlAccount(ru, rh)} TO $grantee" + (if (admin) " WITH ADMIN OPTION" else ""),
                            "revoke" to "REVOKE ${mysqlAccount(ru, rh)} FROM $grantee",
                        ),
                    )
                }
                for (r in Monitor.rows(c, "SELECT TO_USER, TO_HOST, WITH_ADMIN_OPTION FROM mysql.role_edges WHERE FROM_USER = ? AND FROM_HOST = ? ORDER BY 1", user, host)) {
                    val mu = r["to_user"].toString()
                    val mh = r["to_host"].toString()
                    val admin = yes(r["with_admin_option"])
                    members.add(
                        mapOf(
                            "grantee" to "$mu@$mh", "admin" to admin,
                            "grant" to "GRANT $grantee TO ${mysqlAccount(mu, mh)}" + (if (admin) " WITH ADMIN OPTION" else ""),
                            "revoke" to "REVOKE $grantee FROM ${mysqlAccount(mu, mh)}",
                        ),
                    )
                }
            }
        } else {
            runCatching {
                val defaultRole = runCatching {
                    Monitor.rows(c, "SELECT default_role FROM mysql.user WHERE User = ? AND Host = ?", user, host).firstOrNull()?.get("default_role")?.toString()
                }.getOrNull()
                for (r in Monitor.rows(c, "SELECT Role, Admin_option FROM mysql.roles_mapping WHERE User = ? AND Host = ? ORDER BY Role", user, if (mariaRole) "" else host)) {
                    val name = r["role"].toString()
                    val admin = yes(r["admin_option"])
                    roles.add(
                        mapOf(
                            "role" to name, "admin" to admin, "default" to (name == defaultRole),
                            "grant" to "GRANT ${mysqlString(name)} TO $grantee" + (if (admin) " WITH ADMIN OPTION" else ""),
                            "revoke" to "REVOKE ${mysqlString(name)} FROM $grantee",
                        ),
                    )
                }
                if (mariaRole) {
                    for (r in Monitor.rows(c, "SELECT User, Host, Admin_option FROM mysql.roles_mapping WHERE Role = ? ORDER BY User, Host", user)) {
                        val mu = r["user"].toString()
                        val mh = r["host"].toString()
                        val admin = yes(r["admin_option"])
                        val member = if (mh.isEmpty()) mysqlString(mu) else mysqlAccount(mu, mh)
                        members.add(
                            mapOf(
                                "grantee" to if (mh.isEmpty()) mu else "$mu@$mh", "admin" to admin,
                                "grant" to "GRANT $grantee TO $member" + (if (admin) " WITH ADMIN OPTION" else ""),
                                "revoke" to "REVOKE $grantee FROM $member",
                            ),
                        )
                    }
                }
            }
        }

        // SHOW GRANTS가 가장 정확하다 (비밀번호 해시는 지운다). 못 읽으면 모은 권한으로
        val shown = runCatching {
            c.createStatement().use { st ->
                st.executeQuery("SHOW GRANTS FOR " + (if (mariaRole) mysqlString(user) else mysqlAccount(user, host))).use { rs ->
                    buildList { while (rs.next()) add(stripPassword(rs.getString(1))) }
                }
            }
        }.getOrNull()
        val script = StringBuilder()
        script.append(if (kind == "role") "CREATE ROLE $grantee;\n" else "CREATE USER $grantee IDENTIFIED BY '$PASSWORD';\n")
        if (shown != null) {
            for (line in shown) {
                if (Regex("""^GRANT USAGE ON \*\.\* TO """, RegexOption.IGNORE_CASE).containsMatchIn(line) && !line.contains("WITH", true)) continue
                script.append(line).append(";\n")
            }
        } else {
            for (r in global + objects + roles) script.append(r["grant"]).append(";\n")
            notes.add("SHOW GRANTS for this account is not allowed: the script is made from information_schema.")
        }
        return mapOf(
            "name" to if (mariaRole) user else "$user@$host", "kind" to (kind ?: "user"), "grantee" to grantee,
            "systemPrivileges" to global, "roles" to roles, "members" to members, "objectPrivileges" to objects,
            "script" to script.toString().trimEnd(), "notes" to notes, "full" to true,
        )
    }

    private fun stripPassword(line: String): String = line
        .replace(Regex("""\s+IDENTIFIED\s+BY\s+PASSWORD\s+'[^']*'""", RegexOption.IGNORE_CASE), "")
        .replace(Regex("""\s+IDENTIFIED\s+(VIA|WITH)\s+\S+(\s+(USING|AS|BY)\s+'[^']*')?(\s+OR\s+\S+(\s+(USING|AS|BY)\s+'[^']*')?)*""", RegexOption.IGNORE_CASE), "")

    // ---------------------------------------------------------------------
    // 한 객체에 준 권한 (테이블 상세의 Grants)

    fun objectGrants(type: String, c: Connection, schema: String, name: String): Map<String, Any?> {
        val notes = ArrayList<String>()
        val grants = when {
            oracleFamily(type) -> {
                val full = canRead(c, "dba_tab_privs")
                val out = ArrayList<Map<String, Any?>>()
                val tab = if (full) "SELECT * FROM dba_tab_privs WHERE owner = ? AND table_name = ? ORDER BY grantee, privilege"
                else "SELECT * FROM all_tab_privs WHERE table_schema = ? AND table_name = ? ORDER BY grantee, privilege"
                val col = if (full) "SELECT * FROM dba_col_privs WHERE owner = ? AND table_name = ? ORDER BY grantee, column_name, privilege"
                else "SELECT * FROM all_col_privs WHERE table_schema = ? AND table_name = ? ORDER BY grantee, column_name, privilege"
                for (r in Monitor.rows(c, tab, schema, name)) out.add(oracleObject(schema, name, null, r, oracleName(r["grantee"].toString())) + ("grantee" to r["grantee"]))
                for (r in Monitor.rows(c, col, schema, name)) out.add(oracleObject(schema, name, r["column_name"]?.toString(), r, oracleName(r["grantee"].toString())) + ("grantee" to r["grantee"]))
                if (!full) notes.add("Only grants that involve you are shown: the rest needs SELECT_CATALOG_ROLE.")
                out
            }
            type == "postgres" -> {
                val names = HashMap<Long, String>()
                for (r in Monitor.rows(c, "SELECT oid, rolname FROM pg_catalog.pg_roles")) names[(r["oid"] as Number).toLong()] = r["rolname"].toString()
                val owner = Monitor.rows(
                    c,
                    "SELECT pg_catalog.pg_get_userbyid(c.relowner) AS owner FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace WHERE n.nspname = ? AND c.relname = ?",
                    schema, name,
                ).firstOrNull()?.get("owner")
                owner?.let { notes.add("The owner $it has every privilege on the table without a GRANT.") }
                pgObjectPrivileges(c, "TRUE", listOf(schema, name), "AND {schema} = ? AND {object} = ?") { r ->
                    val oid = (r["grantee"] as? Number)?.toLong() ?: 0L
                    if (oid == 0L) "PUBLIC" else pgName(names[oid] ?: oid.toString())
                }.filter { it["objectType"] != "DATABASE" && it["objectType"] != "SCHEMA" }.map { r ->
                    val oid = (r["granteeOid"] as? Number)?.toLong() ?: 0L
                    r + ("grantee" to if (oid == 0L) "PUBLIC" else names[oid])
                }
            }
            mysqlFamily(type) -> {
                val out = ArrayList<Map<String, Any?>>()
                fun account(g: String): Pair<String, String> {
                    val m = Regex("""^'(.*)'@'(.*)'$""").find(g) ?: return g.trim('\'') to ""
                    return m.groupValues[1] to m.groupValues[2]
                }
                fun add(level: String, r: Map<String, Any?>, target: String, column: String?) {
                    val (u, h) = account(r["grantee"].toString())
                    val to = if (h.isEmpty() && type == "mariadb") mysqlString(u) else mysqlAccount(u, h)
                    val p = r["privilege_type"].toString()
                    val grantable = yes(r["is_grantable"])
                    val col = column?.let { " (${mysqlName(it)})" } ?: ""
                    out.add(
                        mapOf(
                            "grantee" to if (h.isEmpty()) u else "$u@$h", "user" to u, "host" to h, "objectType" to level,
                            "schema" to schema, "object" to name, "column" to column, "privilege" to p, "grantable" to grantable,
                            "grant" to "GRANT $p$col ON $target TO $to" + (if (grantable) " WITH GRANT OPTION" else ""),
                            "revoke" to "REVOKE $p$col ON $target FROM $to",
                        ),
                    )
                }
                val table = "${mysqlName(schema)}.${mysqlName(name)}"
                for (r in Monitor.rows(c, "SELECT GRANTEE, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.TABLE_PRIVILEGES WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? ORDER BY 1, 2", schema, name)) {
                    add("TABLE", r, table, null)
                }
                for (r in Monitor.rows(
                    c, "SELECT GRANTEE, COLUMN_NAME, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.COLUMN_PRIVILEGES WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? ORDER BY 1, 2, 3",
                    schema, name,
                )) {
                    add("COLUMN", r, table, r["column_name"]?.toString())
                }
                for (r in Monitor.rows(c, "SELECT GRANTEE, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.SCHEMA_PRIVILEGES WHERE TABLE_SCHEMA = ? ORDER BY 1, 2", schema)) {
                    add("DATABASE", r, "${mysqlName(schema)}.*", null)
                }
                val tablePrivileges = setOf("SELECT", "INSERT", "UPDATE", "DELETE", "CREATE", "DROP", "ALTER", "INDEX", "REFERENCES", "TRIGGER", "CREATE VIEW", "SHOW VIEW")
                for (r in Monitor.rows(c, "SELECT GRANTEE, PRIVILEGE_TYPE, IS_GRANTABLE FROM information_schema.USER_PRIVILEGES ORDER BY 1, 2")) {
                    if (r["privilege_type"].toString() in tablePrivileges) add("GLOBAL", r, "*.*", null)
                }
                notes.add("DATABASE and GLOBAL rows are privileges on the whole database or server, which include this table.")
                out
            }
            else -> throw SQLException("Users and privileges are not supported for $type.")
        }
        return mapOf("schema" to schema, "name" to name, "grants" to grants, "notes" to notes)
    }

    // ---------------------------------------------------------------------
    // 이름

    private fun oracleName(name: String) = if (name == "PUBLIC") name else DataCompare.Statements.quote(Family.ORACLE, name)
    private fun pgName(name: String) = if (name == "PUBLIC") name else DataCompare.Statements.quote(Family.POSTGRES, name)
    private fun mysqlName(name: String) = "`" + name.replace("`", "``") + "`"
    private fun mysqlString(text: String) = "'" + text.replace("\\", "\\\\").replace("'", "''") + "'"
    private fun mysqlAccount(user: String, host: String) = mysqlString(user) + "@" + mysqlString(host)
}
