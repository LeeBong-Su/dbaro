package dbaro.engine.exec

/**
 * 스키마 비교에서 SQL 글(뷰·루틴·트리거 본문, 기본값, 제약 조건·인덱스 식)을 다루는 도우미.
 * 글을 낱말 단위로 나눠 문자열·주석은 건드리지 않고, 코드 부분에서만
 * - 자기 스키마로 한정한 이름을 빼거나(비교) 다른 스키마로 바꾸고(맞추는 스크립트)
 * - 공백·대소문자 차이를 없앤다(비교).
 *
 * PostgreSQL의 `$tag$` 본문은 코드로 본다 (함수 본문 안의 스키마 이름도 바꿔야 하므로).
 */
internal object SqlText {
    enum class Family { ORACLE, POSTGRES, MYSQL }

    fun family(type: String): Family? = when (type) {
        "oracle", "tibero" -> Family.ORACLE
        "postgres" -> Family.POSTGRES
        "mysql", "mariadb" -> Family.MYSQL
        else -> null
    }

    enum class Kind { WORD, QUOTED, STRING, COMMENT, SPACE, OTHER }

    class Token(val kind: Kind, val text: String) {
        override fun toString() = text
    }

    private fun isWordStart(c: Char) = c.isLetter() || c == '_'
    private fun isWordPart(c: Char) = c.isLetterOrDigit() || c == '_' || c == '$' || c == '#'

    fun tokens(text: String, family: Family): List<Token> {
        val out = ArrayList<Token>()
        var i = 0
        val n = text.length
        while (i < n) {
            val c = text[i]
            val start = i
            when {
                c.isWhitespace() -> {
                    while (i < n && text[i].isWhitespace()) i++
                    out.add(Token(Kind.SPACE, text.substring(start, i)))
                }
                c == '-' && i + 1 < n && text[i + 1] == '-' || family == Family.MYSQL && c == '#' -> {
                    while (i < n && text[i] != '\n') i++
                    out.add(Token(Kind.COMMENT, text.substring(start, i)))
                }
                c == '/' && i + 1 < n && text[i + 1] == '*' -> {
                    val end = text.indexOf("*/", i + 2)
                    i = if (end < 0) n else end + 2
                    out.add(Token(Kind.COMMENT, text.substring(start, i)))
                }
                // Oracle q'[...]' 문자열
                family == Family.ORACLE && (c == 'q' || c == 'Q') && i + 2 < n && text[i + 1] == '\'' &&
                    (out.isEmpty() || out.last().kind != Kind.WORD) -> {
                    val open = text[i + 2]
                    val close = when (open) { '[' -> ']'; '(' -> ')'; '{' -> '}'; '<' -> '>'; else -> open }
                    val end = text.indexOf("$close'", i + 3)
                    i = if (end < 0) n else end + 2
                    out.add(Token(Kind.STRING, text.substring(start, i)))
                }
                c == '\'' -> {
                    i++
                    while (i < n) {
                        if (family == Family.MYSQL && text[i] == '\\' && i + 1 < n) {
                            i += 2
                            continue
                        }
                        if (text[i] == '\'') {
                            if (i + 1 < n && text[i + 1] == '\'') {
                                i += 2
                                continue
                            }
                            i++
                            break
                        }
                        i++
                    }
                    out.add(Token(Kind.STRING, text.substring(start, i)))
                }
                c == '"' || family == Family.MYSQL && c == '`' -> {
                    i++
                    while (i < n) {
                        if (text[i] == c) {
                            if (i + 1 < n && text[i + 1] == c) {
                                i += 2
                                continue
                            }
                            i++
                            break
                        }
                        i++
                    }
                    // MySQL의 "..."는 문자열 (ANSI_QUOTES가 아니면)
                    out.add(Token(if (family == Family.MYSQL && c == '"') Kind.STRING else Kind.QUOTED, text.substring(start, i)))
                }
                isWordStart(c) -> {
                    while (i < n && isWordPart(text[i])) i++
                    out.add(Token(Kind.WORD, text.substring(start, i)))
                }
                c.isDigit() -> {
                    while (i < n && (text[i].isLetterOrDigit() || text[i] == '.' || text[i] == '_')) i++
                    out.add(Token(Kind.WORD, text.substring(start, i)))
                }
                else -> {
                    // :: 와 비교 연산자는 한 낱말로 (공백을 없앨 때 붙어 있게)
                    i++
                    if (i < n && (c == ':' && text[i] == ':' || c in "<>!|=" && text[i] in "=>|")) i++
                    out.add(Token(Kind.OTHER, text.substring(start, i)))
                }
            }
        }
        return out
    }

    /** 따옴표 이름의 안쪽 */
    private fun unquote(token: Token): String {
        val t = token.text
        val q = t[0]
        return t.substring(1, if (t.length > 1 && t.last() == q) t.length - 1 else t.length).replace("$q$q", "$q")
    }

    /** 이 낱말이 [schema]를 가리키는가 (DB의 이름 규칙대로) */
    fun refersTo(token: Token, schema: String, family: Family): Boolean = when (token.kind) {
        Kind.WORD -> when (family) {
            Family.ORACLE -> token.text.uppercase() == schema
            Family.POSTGRES -> token.text.lowercase() == schema
            Family.MYSQL -> token.text.equals(schema, ignoreCase = true)
        }
        Kind.QUOTED -> if (family == Family.MYSQL) unquote(token).equals(schema, ignoreCase = true) else unquote(token) == schema
        else -> false
    }

    /**
     * [schema]로 한정한 이름(`SCHEMA.name`, `"SCHEMA".name`)의 한정자를 [replacement]로 바꾼다 (null이면 뺀다).
     * PostgreSQL의 `'schema.seq'::regclass`도 바꾼다.
     */
    fun requalify(text: String, schema: String, replacement: String?, family: Family): String {
        if (text.isEmpty()) return text
        val tokens = tokens(text, family)
        val out = StringBuilder(text.length)
        var i = 0
        while (i < tokens.size) {
            val token = tokens[i]
            if ((token.kind == Kind.WORD || token.kind == Kind.QUOTED) && refersTo(token, schema, family)) {
                // 이름 바로 앞에 점이 있으면 (다른 이름의 일부: a.SCHEMA.b 의 SCHEMA) 건드리지 않는다
                val previous = (i - 1 downTo 0).firstOrNull { tokens[it].kind != Kind.SPACE }?.let { tokens[it] }
                var j = i + 1
                while (j < tokens.size && tokens[j].kind == Kind.SPACE) j++
                if (j < tokens.size && tokens[j].text == "." && previous?.text != ".") {
                    var k = j + 1
                    while (k < tokens.size && tokens[k].kind == Kind.SPACE) k++
                    if (k < tokens.size && (tokens[k].kind == Kind.WORD || tokens[k].kind == Kind.QUOTED)) {
                        if (replacement != null) out.append(replacement).append('.')
                        i = k
                        continue
                    }
                }
            }
            if (token.kind == Kind.STRING && family == Family.POSTGRES) {
                var j = i + 1
                while (j < tokens.size && tokens[j].kind == Kind.SPACE) j++
                if (j + 1 < tokens.size && tokens[j].text == "::" && tokens[j + 1].text.equals("regclass", ignoreCase = true)) {
                    out.append(requalifyRegclass(token.text, schema, replacement))
                    i++
                    continue
                }
            }
            out.append(token.text)
            i++
        }
        return out.toString()
    }

    private fun requalifyRegclass(literal: String, schema: String, replacement: String?): String {
        val inner = literal.substring(1, literal.length - 1)
        val prefixes = listOf("$schema.", "\"${schema.replace("\"", "\"\"")}\".")
        val prefix = prefixes.firstOrNull { inner.startsWith(it) } ?: return literal
        val rest = inner.substring(prefix.length)
        return "'" + (if (replacement != null) replacement.replace("'", "''") + "." else "") + rest + "'"
    }

    /**
     * 비교용으로 고른 글: 끝의 `;`·`/`를 빼고, [ignoreWhitespace]면 낱말 사이에 꼭 필요한 공백 하나만 남기고(줄바꿈·들여쓰기·
     * 쉼표 옆 공백 차이 무시), [ignoreCase]면 문자열·따옴표 이름 밖을 대문자로.
     */
    fun normalized(text: String?, family: Family, ignoreWhitespace: Boolean, ignoreCase: Boolean): String {
        if (text == null) return ""
        var body = text.replace("\r\n", "\n").trim()
        while (body.endsWith(";") || body.endsWith("/")) body = body.dropLast(1).trimEnd()
        if (!ignoreWhitespace && !ignoreCase) return body.lines().joinToString("\n") { it.trimEnd() }
        val out = StringBuilder(body.length)
        var pendingSpace = false
        var last: Token? = null
        for (token in tokens(body, family)) {
            if (token.kind == Kind.SPACE) {
                if (ignoreWhitespace) pendingSpace = true else out.append(token.text)
                continue
            }
            if (ignoreWhitespace && pendingSpace && last != null && wordLike(last) && wordLike(token)) out.append(' ')
            pendingSpace = false
            out.append(if (ignoreCase && token.kind == Kind.WORD) token.text.uppercase() else token.text)
            last = token
        }
        return out.toString().trim()
    }

    private fun wordLike(token: Token) = token.kind == Kind.WORD || token.kind == Kind.QUOTED || token.kind == Kind.STRING ||
        token.kind == Kind.COMMENT

    /** 줄마다 끝 공백을 빼고 CRLF를 LF로 (나란히 보기용) */
    fun tidy(text: String?): String = text.orEmpty().replace("\r\n", "\n").lines().joinToString("\n") { it.trimEnd() }.trim()

    /** 식 바깥의 괄호 한 겹을 뗀다: ((a > 0)) → a > 0 */
    fun stripParens(text: String): String {
        var t = text.trim()
        while (t.length >= 2 && t.first() == '(' && t.last() == ')' && balancedInside(t)) t = t.substring(1, t.length - 1).trim()
        return t
    }

    private fun balancedInside(t: String): Boolean {
        var depth = 0
        for (i in 1 until t.length - 1) {
            when (t[i]) {
                '(' -> depth++
                ')' -> {
                    depth--
                    if (depth < 0) return false
                }
            }
        }
        return depth == 0
    }
}
