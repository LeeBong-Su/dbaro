#include "SqlInspect.h"

#include "SqlIdentifiers.h"
#include "SqlLexer.h"
#include "SqlSafety.h"

#include <QCoreApplication>
#include <QHash>
#include <QSet>

#include <algorithm>
#include <initializer_list>
#include <optional>

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("SqlInspect", text);
}

using Token = SqlToken;

QSet<QString> words(std::initializer_list<const char *> list)
{
    QSet<QString> set;
    for (const char *word : list)
        set.insert(QString::fromLatin1(word));
    return set;
}

// 컬럼으로 보지 않는 단어: 키워드, 타입, 날짜 단위, 괄호 없이 쓰는 함수, 의사 컬럼.
// 같은 이름의 컬럼이 있어도 검사하지 않을 뿐이다 (틀린 경고보다 놓치는 편이 낫다).
const QSet<QString> &notColumns()
{
    static const QSet<QString> set = words({
        // 문장·절
        "SELECT", "FROM", "WHERE", "AND", "OR", "NOT", "IN", "IS", "NULL", "LIKE", "BETWEEN", "EXISTS", "AS", "ON",
        "JOIN", "INNER", "LEFT", "RIGHT", "FULL", "OUTER", "CROSS", "NATURAL", "USING", "GROUP", "BY", "HAVING",
        "ORDER", "ASC", "DESC", "NULLS", "FIRST", "LAST", "UNION", "ALL", "ANY", "SOME", "INTERSECT", "EXCEPT",
        "MINUS", "DISTINCT", "DISTINCTROW", "UNIQUE", "CASE", "WHEN", "THEN", "ELSE", "END", "INSERT", "INTO",
        "VALUES", "VALUE", "UPDATE", "SET", "DELETE", "MERGE", "MATCHED", "CREATE", "ALTER", "DROP", "TRUNCATE",
        "TABLE", "VIEW", "INDEX", "PRIMARY", "KEY", "FOREIGN", "REFERENCES", "CONSTRAINT", "CHECK", "DEFAULT",
        "WITH", "RECURSIVE", "OVER", "PARTITION", "ROWS", "RANGE", "GROUPS", "UNBOUNDED", "PRECEDING",
        "FOLLOWING", "CURRENT", "ROW", "LIMIT", "OFFSET", "FETCH", "NEXT", "ONLY", "TIES", "PERCENT", "TRUE",
        "FALSE", "UNKNOWN", "OF", "TO", "AT", "ESCAPE", "COLLATE", "FOR", "SHARE", "NOWAIT", "SKIP", "LOCKED",
        "WAIT", "LOCK", "MODE", "WINDOW", "FILTER", "WITHIN", "KEEP", "IGNORE", "RESPECT", "OVERFLOW", "ERROR",
        "ERRORS", "EMPTY", "ABSENT", "PRESENT", "RETURNING", "RETURN", "EXCLUDE", "OTHERS", "NO", "ACTION",
        "LATERAL", "ORDINALITY", "SIBLINGS", "CONNECT", "PRIOR", "START", "NOCYCLE", "APPLY", "STRAIGHT_JOIN",
        "QUALIFY", "SETS", "ROLLUP", "CUBE", "DENSE_RANK", "RANK", "COUNT", "MEMBER", "SUBMULTISET", "MULTISET",
        "NAN", "INFINITE", "JSON", "FORMAT", "STRICT", "LAX", "MATCH", "AGAINST", "BOOLEAN", "LANGUAGE", "QUERY",
        "EXPANSION", "SOUNDS", "ARRAY", "SEPARATOR", "BOTH", "LEADING", "TRAILING", "PLACING", "DIV", "MOD", "XOR",
        "REGEXP", "RLIKE", "ILIKE", "SIMILAR", "BINARY", "EXCLUDED", "NEW", "OLD", "DUPLICATE", "CONFLICT",
        "NOTHING", "DO", "OVERRIDING", "SYSTEM", "PIVOT", "UNPIVOT", "MODEL", "SAMPLE", "SEED", "BLOCK",
        "TABLESAMPLE", "REPEATABLE", "VERSIONS", "SCN", "LOG", "REJECT", "UNLIMITED", "HIGH_PRIORITY",
        "LOW_PRIORITY", "DELAYED", "QUICK", "SQL_CALC_FOUND_ROWS", "SQL_NO_CACHE", "SQL_CACHE", "SQL_SMALL_RESULT",
        "SQL_BIG_RESULT", "SQL_BUFFER_RESULT", "BULK", "COLLECT", "OUTFILE", "DUMPFILE", "INTERVAL",
        // 타입
        "CHAR", "VARCHAR", "VARCHAR2", "NCHAR", "NVARCHAR2", "NVARCHAR", "NUMBER", "NUMERIC", "DECIMAL", "DEC",
        "INT", "INTEGER", "SMALLINT", "BIGINT", "TINYINT", "MEDIUMINT", "FLOAT", "REAL", "DOUBLE", "PRECISION",
        "BINARY_FLOAT", "BINARY_DOUBLE", "DATE", "TIME", "TIMESTAMP", "DATETIME", "ZONE", "LOCAL", "WITHOUT",
        "BOOL", "BIT", "CLOB", "NCLOB", "BLOB", "BFILE", "RAW", "LONG", "TEXT", "MEDIUMTEXT", "LONGTEXT",
        "TINYTEXT", "BYTEA", "JSONB", "UUID", "SERIAL", "BIGSERIAL", "XMLTYPE", "ENUM", "VARBINARY", "CHARACTER",
        "VARYING", "SIGNED", "UNSIGNED", "BYTE", "CHARSET",
        // 날짜 단위 (EXTRACT, INTERVAL, TIMESTAMPDIFF)
        "YEAR", "MONTH", "DAY", "HOUR", "MINUTE", "SECOND", "QUARTER", "WEEK", "EPOCH", "DOW", "DOY", "ISODOW",
        "ISOYEAR", "CENTURY", "DECADE", "MILLENNIUM", "MICROSECOND", "MICROSECONDS", "MILLISECOND", "MILLISECONDS",
        "TIMEZONE", "TIMEZONE_HOUR", "TIMEZONE_MINUTE", "TIMEZONE_REGION", "TIMEZONE_ABBR", "SECOND_MICROSECOND",
        "MINUTE_MICROSECOND", "MINUTE_SECOND", "HOUR_MICROSECOND", "HOUR_SECOND", "HOUR_MINUTE", "DAY_MICROSECOND",
        "DAY_SECOND", "DAY_MINUTE", "DAY_HOUR", "YEAR_MONTH",
        // 괄호 없이 쓰는 함수와 의사 컬럼
        "LEVEL", "ROWNUM", "ROWID", "SYSDATE", "SYSTIMESTAMP", "CURRENT_DATE", "CURRENT_TIME", "CURRENT_TIMESTAMP",
        "LOCALTIME", "LOCALTIMESTAMP", "CURRENT_USER", "SESSION_USER", "SYSTEM_USER", "USER", "UID",
        "CURRENT_SCHEMA", "CURRENT_CATALOG", "CURRENT_ROLE", "DBTIMEZONE", "SESSIONTIMEZONE", "ORA_ROWSCN",
        "CONNECT_BY_ISLEAF", "CONNECT_BY_ISCYCLE", "CONNECT_BY_ROOT", "COLUMN_VALUE", "OBJECT_VALUE", "OBJECT_ID",
        "DUAL", "CTID", "XMIN", "XMAX", "CMIN", "CMAX", "TABLEOID", "UTC_DATE", "UTC_TIME", "UTC_TIMESTAMP",
        "NEXTVAL", "CURRVAL", "_ROWID",
    });
    return set;
}

// 한정한 컬럼 자리에 와도 되는 의사 컬럼 (t.ROWID)
const QSet<QString> &pseudoColumns()
{
    static const QSet<QString> set = words({"ROWID", "ORA_ROWSCN", "OBJECT_VALUE", "OBJECT_ID", "COLUMN_VALUE",
                                            "CTID", "XMIN", "XMAX", "CMIN", "CMAX", "TABLEOID", "OID", "_ROWID",
                                            "NEXTVAL", "CURRVAL"});
    return set;
}

// 이 단어 다음의 이름은 값(피연산자)이다. 그 밖의 단어나 값 다음에 붙은 이름은 SELECT 목록에서 별칭이다
const QSet<QString> &operandBefore()
{
    static const QSet<QString> set = words({
        "SELECT", "DISTINCT", "ALL", "UNIQUE", "DISTINCTROW", "HIGH_PRIORITY", "STRAIGHT_JOIN", "SQL_CALC_FOUND_ROWS",
        "SQL_NO_CACHE", "SQL_CACHE", "SQL_SMALL_RESULT", "SQL_BIG_RESULT", "SQL_BUFFER_RESULT", "NOT", "AND", "OR",
        "XOR", "IS", "CASE", "WHEN", "THEN", "ELSE", "LIKE", "ILIKE", "RLIKE", "REGEXP", "SIMILAR", "TO", "IN",
        "BETWEEN", "ESCAPE", "PRIOR", "CONNECT_BY_ROOT", "INTERVAL", "EXISTS", "ANY", "SOME", "DIV", "MOD",
        "BINARY", "MEMBER", "OF", "SUBMULTISET", "AT", "SOUNDS",
    });
    return set;
}

// 테이블 이름 뒤에 와도 별칭이 아닌 단어
const QSet<QString> &notAliases()
{
    static const QSet<QString> set = words({
        "WHERE", "JOIN", "INNER", "LEFT", "RIGHT", "FULL", "OUTER", "CROSS", "NATURAL", "ON", "USING", "GROUP",
        "ORDER", "HAVING", "UNION", "INTERSECT", "EXCEPT", "MINUS", "LIMIT", "OFFSET", "FETCH", "FOR", "SET",
        "VALUES", "VALUE", "WINDOW", "START", "CONNECT", "PARTITION", "SUBPARTITION", "RETURNING", "RETURN",
        "SELECT", "WITH", "PIVOT", "UNPIVOT", "LATERAL", "STRAIGHT_JOIN", "USE", "FORCE", "IGNORE", "DEFAULT", "SAMPLE",
        "AS", "AND", "OR", "WHEN", "INTO", "LOCK", "LOG", "QUALIFY", "MODEL", "MATCH_RECOGNIZE", "TABLESAMPLE",
        "VERSIONS", "OVERRIDING", "APPLY", "KEEP", "NOT", "THEN", "ELSE", "END", "DO",
    });
    return set;
}

// FROM 목록이 끝나는 단어 (깊이 0)
const QSet<QString> &fromEnd()
{
    static const QSet<QString> set = words({
        "WHERE", "GROUP", "HAVING", "ORDER", "CONNECT", "START", "WINDOW", "QUALIFY", "LIMIT", "OFFSET", "FETCH",
        "FOR", "UNION", "INTERSECT", "EXCEPT", "MINUS", "RETURNING", "RETURN", "SET", "WHEN", "LOCK", "INTO",
        "MODEL", "LOG",
    });
    return set;
}

const QSet<QString> &setOperators()
{
    static const QSet<QString> set = words({"UNION", "INTERSECT", "EXCEPT", "MINUS"});
    return set;
}

// 인자가 보통의 식이 아닌 함수: 안은 보지 않는다
const QSet<QString> &opaqueFunctions()
{
    static const QSet<QString> set = words({
        "XMLELEMENT", "XMLFOREST", "XMLATTRIBUTES", "XMLTABLE", "XMLQUERY", "XMLEXISTS", "XMLSERIALIZE", "XMLPARSE",
        "XMLCAST", "XMLCOLATTVAL", "XMLROOT", "XMLPI", "XMLNAMESPACES", "JSON_OBJECT", "JSON_OBJECTAGG", "JSON_ARRAY",
        "JSON_ARRAYAGG", "JSON_VALUE", "JSON_QUERY", "JSON_EXISTS", "JSON_TABLE", "JSON_TRANSFORM", "JSON_MERGEPATCH",
        "JSON_SERIALIZE", "JSON_SCALAR", "TREAT", "NEXTVAL", "LASTVAL", "SETVAL", "CURRVAL", "PREVIOUS", "MULTISET",
        "CURSOR", "TABLE", "THE", "GET_FORMAT", "WEIGHT_STRING",
    });
    return set;
}

// SELECT 바로 뒤의 수식어
const QSet<QString> &selectModifiers()
{
    static const QSet<QString> set = words({
        "DISTINCT", "ALL", "UNIQUE", "DISTINCTROW", "HIGH_PRIORITY", "STRAIGHT_JOIN", "SQL_SMALL_RESULT",
        "SQL_BIG_RESULT", "SQL_BUFFER_RESULT", "SQL_NO_CACHE", "SQL_CACHE", "SQL_CALC_FOUND_ROWS",
    });
    return set;
}

int editDistance(const QString &a, const QString &b, int limit)
{
    if (qAbs(a.size() - b.size()) > limit)
        return limit + 1;
    QList<int> previous(b.size() + 1);
    QList<int> current(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j)
        previous[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        current[0] = i;
        int best = current[0];
        for (int j = 1; j <= b.size(); ++j) {
            const int cost = a.at(i - 1) == b.at(j - 1) ? 0 : 1;
            current[j] = std::min({previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost});
            best = std::min(best, current[j]);
        }
        if (best > limit)
            return limit + 1;
        std::swap(previous, current);
    }
    return previous[b.size()];
}

struct Source
{
    enum Kind { Table, Derived, Cte, Opaque, Dual };

    Kind kind = Opaque;
    int nameFirst = -1; // 이름 토큰 (Table·Cte·Dual)
    int nameLast = -1;
    SqlObjectName name;
    QString alias;
    bool aliasQuoted = false;
    int insertAfter = -1; // 별칭을 넣을 자리: 이 토큰 뒤
    int block = -1;       // Derived·Cte: 그 쿼리
    QStringList renamed;  // 별칭 뒤 (컬럼, ...) 목록
    bool hasRenamed = false;
    bool target = false; // UPDATE·DELETE·INSERT·MERGE 대상

    bool known = false;
    QStringList columns;
};

struct Ref
{
    int qualifierToken = -1; // 한정자 (없으면 -1)
    int nameToken = -1;      // 컬럼 이름, 또는 *
    bool star = false;
    bool insertColumn = false; // INSERT INTO t (컬럼 목록): 대상 테이블만 본다
    bool usingColumn = false;  // JOIN ... USING (컬럼)
};

struct Block
{
    int parent = -1; // 바깥 쿼리 (상관 하위 쿼리가 보는 범위)
    int begin = 0;
    int end = 0;
    QList<Source> sources;
    QList<Ref> refs;
    QList<QPair<int, int>> selectItems; // SELECT 목록 항목 [시작, 끝) 토큰
    int orderBy = -1;
    bool open = false; // 모르는 문법이 있다: 한정하지 않은 컬럼은 판단하지 않는다
    bool natural = false;
    QStringList usingColumns;
    bool select = false;
    int resolved = 0; // 0 아직, 1 하는 중, 2 끝
};

struct Cte
{
    QString name;
    bool quoted = false;
    int block = -1;
    QStringList columns;
    bool hasColumns = false;
};

struct SourceRef
{
    int block = -1;
    int index = -1;
    bool valid() const { return block >= 0; }
};

class Inspector
{
    Q_DECLARE_TR_FUNCTIONS(SqlInspect) // 번역 문맥을 SqlInspect 하나로 (lupdate도 이 이름으로 모은다)

public:
    Inspector(const QString &text, SqlDialect dialect, const SqlTableResolver &resolver)
        : m_text(text), m_dialect(dialect), m_resolver(resolver)
    {
        for (const Token &token : SqlLexer::tokenize(text, dialect)) {
            if (token.type != Token::Comment)
                t.append(token);
        }
        n = int(t.size());
        matchParens();
        parseStatement(0, n, -1);
        if (m_ok)
            resolve();
    }

    QList<SqlIssue> issues();
    QList<SqlFix> refactorings(int cursor, int firstLineColumn);

private:
    enum class Mode {
        SelectList, // SELECT 목록 (별칭 규칙)
        Clause,     // SELECT의 FROM 뒤
        DmlClause,  // UPDATE·DELETE의 나머지
        On,         // JOIN ... ON 조건
        Set,        // UPDATE ... SET
        InsertSet,  // INSERT ... SET (MySQL)
        Skip,       // 참조는 모으지 않고 하위 쿼리만 읽는다
    };

    // 토큰 도우미
    bool word(int i, const char *w) const { return i >= 0 && i < n && t[i].type == Token::Word && t[i].value.compare(QLatin1String(w), Qt::CaseInsensitive) == 0; }
    bool punct(int i, QChar c) const { return i >= 0 && i < n && t[i].is(c); }
    bool isName(int i) const { return i >= 0 && i < n && t[i].isName(); }
    QString up(int i) const { return i >= 0 && i < n ? t[i].upper() : QString(); }
    QString textOf(int first, int last) const { return m_text.mid(t[first].start, t[last].end - t[first].start); }
    int close(int i) const { return i >= 0 && i < n && m_match[i] >= 0 ? m_match[i] : n; }
    bool isQueryStart(int i) const
    {
        if (word(i, "SELECT") || word(i, "WITH"))
            return true;
        return punct(i, '(') && isQueryStart(i + 1);
    }

    void matchParens();
    void parseStatement(int i, int end, int parent);
    int parseQuery(int i, int end, int parent);
    int parseSelect(int i, int end, int parent, int *next);
    int parseWith(int i, int end, int parent);
    int parseFromList(int b, int i, int end, bool targets);
    int parseFromItem(int b, int i, int end, bool targets, bool lateral, bool insertTarget = false);
    int skipTableModifiers(int i, int end);
    int scan(int b, int i, int end, Mode mode);
    int takeRef(int b, int i, Mode mode, int depth);
    bool stops(Mode mode, int i) const;
    bool expressionEnd(int i) const;
    void parseInsert(int i, int end);
    void parseUpdate(int i, int end);
    void parseDelete(int i, int end);
    void parseMerge(int i, int end);
    int newBlock(int parent, int begin, bool select);
    const Cte *findCte(const Token &name) const;

    // 해석
    void resolve();
    void resolveBlock(int b);
    std::optional<QStringList> outputNames(int b);
    std::optional<QString> itemName(int first, int end, bool aliasOnly) const;
    QString folded(int i) const;
    bool sameName(const QString &stored, bool storedQuoted, const Token &token) const;
    bool hasColumn(const Source &source, const Token &name) const;
    SourceRef findQualified(int b, const Token &qualifier, bool parentsToo) const;
    QString qualifierText(const Source &source) const;
    QString label(const Source &source) const;
    QString columnText(const QString &column, const Token &like) const;

    void checkRef(int b, const Ref &ref, QList<SqlIssue> &issues);
    QList<SqlFix> suggestions(const Token &name, const QStringList &candidates) const;

    const QString &m_text;
    SqlDialect m_dialect;
    const SqlTableResolver &m_resolver;
    QList<Token> t;
    int n = 0;
    QList<int> m_match;
    QList<Block> m_blocks;
    QList<QList<Cte>> m_ctes; // 보이는 WITH 이름 (안쪽이 뒤)
    QList<SqlIssue> m_tableIssues;
    bool m_ok = true;
};

void Inspector::matchParens()
{
    m_match.fill(-1, n);
    QList<int> stack;
    for (int i = 0; i < n; ++i) {
        if (t[i].is('(')) {
            stack.append(i);
        } else if (t[i].is(')') && !stack.isEmpty()) {
            const int open = stack.takeLast();
            m_match[open] = i;
            m_match[i] = open;
        }
    }
}

int Inspector::newBlock(int parent, int begin, bool select)
{
    Block block;
    block.parent = parent;
    block.begin = begin;
    block.end = begin;
    block.select = select;
    m_blocks.append(block);
    return int(m_blocks.size()) - 1;
}

const Cte *Inspector::findCte(const Token &name) const
{
    for (int i = int(m_ctes.size()) - 1; i >= 0; --i) {
        for (const Cte &cte : m_ctes[i]) {
            if (sameName(cte.name, cte.quoted, name))
                return &cte;
        }
    }
    return nullptr;
}

void Inspector::parseStatement(int i, int end, int parent)
{
    if (i >= end) {
        m_ok = false;
        return;
    }
    if (word(i, "SELECT") || word(i, "WITH") || punct(i, '('))
        parseQuery(i, end, parent);
    else if (word(i, "INSERT"))
        parseInsert(i, end);
    else if (word(i, "UPDATE"))
        parseUpdate(i, end);
    else if (word(i, "DELETE"))
        parseDelete(i, end);
    else if (word(i, "MERGE"))
        parseMerge(i, end);
    else
        m_ok = false;
}

// [WITH ...] 쿼리 [UNION 쿼리 ...] [ORDER BY ...]. 첫 쿼리의 블록을 돌려준다 (출력 컬럼 이름은 첫 쿼리를 따른다)
int Inspector::parseQuery(int i, int end, int parent)
{
    bool pushed = false;
    if (word(i, "WITH")) {
        i = parseWith(i + 1, end, parent);
        pushed = true;
        if (!m_ok)
            return -1;
        if (word(i, "INSERT") || word(i, "UPDATE") || word(i, "DELETE") || word(i, "MERGE")) {
            parseStatement(i, end, parent); // PostgreSQL: WITH ... INSERT/UPDATE/DELETE
            m_ctes.removeLast();
            return -1;
        }
    }
    int first = -1;
    int last = -1;
    int branches = 0;
    while (i < end) {
        int block = -1;
        if (word(i, "SELECT")) {
            block = parseSelect(i, end, parent, &i);
        } else if (punct(i, '(')) {
            const int c = std::min(close(i), end);
            block = parseQuery(i + 1, c, parent);
            i = c + 1;
        } else if (word(i, "INSERT") || word(i, "UPDATE") || word(i, "DELETE")) {
            parseStatement(i, end, parent); // 하위 쿼리 자리의 DML (PostgreSQL WITH 본문)
            i = end;
            break;
        } else {
            // VALUES 목록 등: 하위 쿼리만 읽는다
            const int b = newBlock(parent, i, false);
            m_blocks[b].open = true;
            i = scan(b, i, end, Mode::Skip);
            block = -1;
        }
        if (first < 0)
            first = block;
        last = block;
        ++branches;
        if (i < end && t[i].type == Token::Word && setOperators().contains(up(i))) {
            ++i;
            if (word(i, "ALL") || word(i, "DISTINCT"))
                ++i;
            continue;
        }
        break;
    }
    // UNION의 ORDER BY는 첫 쿼리의 출력 이름을 쓴다: 마지막 쿼리의 범위로 보지 않는다
    if (branches > 1 && last >= 0 && m_blocks[last].orderBy >= 0) {
        const int from = m_blocks[last].orderBy;
        QList<Ref> &refs = m_blocks[last].refs;
        refs.erase(std::remove_if(refs.begin(), refs.end(), [from](const Ref &ref) { return ref.nameToken >= from; }), refs.end());
    }
    if (i < end) {
        const int b = newBlock(parent, i, false);
        m_blocks[b].open = true;
        scan(b, i, end, Mode::Skip);
    }
    if (pushed)
        m_ctes.removeLast();
    return first;
}

int Inspector::parseWith(int i, int end, int parent)
{
    if (word(i, "RECURSIVE"))
        ++i;
    if (word(i, "FUNCTION") || word(i, "PROCEDURE")) { // Oracle 12c WITH FUNCTION: 검사하지 않는다
        m_ok = false;
        return end;
    }
    m_ctes.append(QList<Cte>());
    while (i < end && isName(i)) {
        Cte cte;
        cte.name = t[i].value;
        cte.quoted = t[i].type == Token::Quoted;
        ++i;
        if (punct(i, '(')) {
            const int c = std::min(close(i), end);
            for (int k = i + 1; k < c; ++k) {
                if (isName(k))
                    cte.columns << folded(k);
            }
            cte.hasColumns = true;
            i = c + 1;
        }
        if (!word(i, "AS"))
            break;
        ++i;
        if (word(i, "NOT"))
            ++i;
        if (word(i, "MATERIALIZED"))
            ++i;
        if (!punct(i, '('))
            break;
        const int c = std::min(close(i), end);
        const int index = int(m_ctes.last().size());
        m_ctes.last().append(cte); // 재귀 WITH는 본문에서 자기 이름을 쓴다
        const int block = parseQuery(i + 1, c, parent);
        m_ctes.last()[index].block = block;
        i = c + 1;
        // Oracle SEARCH ... SET ..., CYCLE ... SET ... TO ... DEFAULT ...
        if (word(i, "SEARCH") || word(i, "CYCLE")) {
            while (i < end && !punct(i, ',') && !word(i, "SELECT") && !punct(i, '('))
                ++i;
        }
        if (!punct(i, ','))
            break;
        ++i;
    }
    return i;
}

int Inspector::parseSelect(int i, int end, int parent, int *next)
{
    const int b = newBlock(parent, i, true);
    ++i; // SELECT
    bool distinct = false;
    while (i < end && t[i].type == Token::Word && selectModifiers().contains(up(i))) {
        distinct = distinct || word(i, "DISTINCT");
        ++i;
    }
    if (distinct && word(i, "ON") && punct(i + 1, '(')) { // PostgreSQL DISTINCT ON (식, ...)
        const int c = std::min(close(i + 1), end);
        scan(b, i + 2, c, Mode::Clause);
        i = c + 1;
    }
    const int listStart = i;
    i = scan(b, i, end, Mode::SelectList);
    // SELECT 목록을 항목으로 나눈다
    {
        int depth = 0;
        int itemStart = listStart;
        for (int k = listStart; k < i; ++k) {
            if (t[k].is('('))
                ++depth;
            else if (t[k].is(')'))
                --depth;
            else if (depth == 0 && t[k].is(',')) {
                m_blocks[b].selectItems.append({itemStart, k});
                itemStart = k + 1;
            }
        }
        if (itemStart < i)
            m_blocks[b].selectItems.append({itemStart, i});
    }
    if (word(i, "BULK") && word(i + 1, "COLLECT"))
        i += 2;
    if (word(i, "INTO")) { // PL/SQL 변수, MySQL @변수, PostgreSQL 새 테이블: 컬럼이 아니다
        int depth = 0;
        ++i;
        while (i < end) {
            if (t[i].is('('))
                ++depth;
            else if (t[i].is(')'))
                --depth;
            else if (depth == 0 && t[i].type == Token::Word && (word(i, "FROM") || fromEnd().contains(up(i))))
                break;
            ++i;
        }
    }
    if (word(i, "FROM"))
        i = parseFromList(b, i + 1, end, false);
    i = scan(b, i, end, Mode::Clause);
    m_blocks[b].end = i;
    *next = i;
    return b;
}

int Inspector::parseFromList(int b, int i, int end, bool targets)
{
    while (i < end) {
        i = parseFromItem(b, i, end, targets, false);
        while (true) {
            if (i >= end)
                return i;
            if (punct(i, ',')) {
                ++i;
                break; // 다음 항목
            }
            if (word(i, "PIVOT") || word(i, "UNPIVOT") || word(i, "MATCH_RECOGNIZE")) {
                m_blocks[b].open = true;
                ++i;
                if (word(i, "XML"))
                    ++i;
                if (word(i, "INCLUDE") || word(i, "EXCLUDE")) {
                    ++i;
                    if (word(i, "NULLS"))
                        ++i;
                }
                if (punct(i, '('))
                    i = std::min(close(i), end) + 1;
                if (word(i, "AS"))
                    ++i;
                if (isName(i) && !(t[i].type == Token::Word && notAliases().contains(up(i))))
                    ++i;
                continue;
            }
            if (word(i, "MODEL") || (word(i, "PARTITION") && word(i + 1, "BY"))) {
                m_blocks[b].open = true;
                return i;
            }
            int j = i;
            bool natural = false;
            if (word(j, "NATURAL")) {
                natural = true;
                ++j;
            }
            while (word(j, "INNER") || word(j, "LEFT") || word(j, "RIGHT") || word(j, "FULL") || word(j, "OUTER")
                   || word(j, "CROSS") || word(j, "SEMI") || word(j, "ANTI"))
                ++j;
            bool lateral = false;
            if (word(j, "JOIN") || word(j, "STRAIGHT_JOIN")) {
                ++j;
            } else if (word(j, "APPLY")) { // CROSS APPLY, OUTER APPLY
                lateral = true;
                ++j;
            } else {
                return i; // FROM 목록 끝
            }
            if (natural)
                m_blocks[b].natural = true;
            i = parseFromItem(b, j, end, targets, lateral);
            if (word(i, "ON")) {
                i = scan(b, i + 1, end, Mode::On);
            } else if (word(i, "USING") && punct(i + 1, '(')) {
                const int c = std::min(close(i + 1), end);
                for (int k = i + 2; k < c; ++k) {
                    if (isName(k)) {
                        m_blocks[b].usingColumns << t[k].value;
                        Ref ref;
                        ref.nameToken = k;
                        ref.usingColumn = true;
                        m_blocks[b].refs.append(ref);
                    }
                }
                i = c + 1;
            }
        }
    }
    return i;
}

int Inspector::skipTableModifiers(int i, int end)
{
    while (i < end) {
        if ((word(i, "PARTITION") || word(i, "SUBPARTITION")) && punct(i + 1, '(')) {
            i = std::min(close(i + 1), end) + 1;
        } else if ((word(i, "PARTITION") || word(i, "SUBPARTITION")) && word(i + 1, "FOR") && punct(i + 2, '(')) {
            i = std::min(close(i + 2), end) + 1;
        } else if (word(i, "SAMPLE")) {
            ++i;
            if (word(i, "BLOCK"))
                ++i;
            if (punct(i, '('))
                i = std::min(close(i), end) + 1;
            if (word(i, "SEED") && punct(i + 1, '('))
                i = std::min(close(i + 1), end) + 1;
        } else if (word(i, "TABLESAMPLE")) {
            ++i;
            if (isName(i))
                ++i;
            if (punct(i, '('))
                i = std::min(close(i), end) + 1;
            if (word(i, "REPEATABLE") && punct(i + 1, '('))
                i = std::min(close(i + 1), end) + 1;
        } else if ((word(i, "USE") || word(i, "FORCE") || word(i, "IGNORE")) && (word(i + 1, "INDEX") || word(i + 1, "KEY"))) {
            i += 2;
            if (word(i, "FOR")) {
                ++i;
                if (word(i, "JOIN"))
                    ++i;
                else if ((word(i, "ORDER") || word(i, "GROUP")) && word(i + 1, "BY"))
                    i += 2;
            }
            if (punct(i, '('))
                i = std::min(close(i), end) + 1;
        } else {
            break;
        }
    }
    return i;
}

int Inspector::parseFromItem(int b, int i, int end, bool targets, bool lateral, bool insertTarget)
{
    Source source;
    source.target = targets;
    if (word(i, "LATERAL")) {
        lateral = true;
        ++i;
    }
    if (word(i, "ONLY")) // PostgreSQL FROM ONLY t
        ++i;
    if (i >= end) {
        m_blocks[b].open = true;
        return i;
    }
    if (punct(i, '(')) {
        const int c = std::min(close(i), end);
        if (isQueryStart(i + 1)) {
            source.kind = Source::Derived;
            source.block = parseQuery(i + 1, c, lateral ? b : m_blocks[b].parent);
            i = c + 1;
        } else {
            // (a JOIN b ON ...): 괄호 안도 FROM 목록
            const int stop = parseFromList(b, i + 1, c, targets);
            if (stop != c)
                m_blocks[b].open = true;
            i = c + 1;
            if (word(i, "AS") || (isName(i) && !(t[i].type == Token::Word && notAliases().contains(up(i))))) {
                m_blocks[b].open = true; // 괄호 묶음에 붙인 별칭: 어떤 컬럼이 보이는지 따지지 않는다
                if (word(i, "AS"))
                    ++i;
                if (isName(i))
                    ++i;
            }
            return i;
        }
    } else if (isName(i)) {
        QList<int> names{i};
        int j = i + 1;
        while (punct(j, '.') && isName(j + 1)) {
            names << j + 1;
            j += 2;
        }
        if (!insertTarget && punct(j, '(')) {
            // 테이블 함수: TABLE(...), UNNEST(...), generate_series(...), 사용자 함수
            source.kind = Source::Opaque;
            i = std::min(close(j), end) + 1;
        } else if (punct(j, '@')) {
            // DB 링크: 묻지 않는다
            source.kind = Source::Opaque;
            ++j;
            while (isName(j) || punct(j, '.'))
                ++j;
            i = j;
        } else if (names.size() > 3) {
            source.kind = Source::Opaque;
            i = j;
        } else {
            source.nameFirst = names.first();
            source.nameLast = names.last();
            source.name.text = textOf(names.first(), names.last());
            for (int k : std::as_const(names)) {
                source.name.parts << t[k].value;
                source.name.quoted << (t[k].type == Token::Quoted);
            }
            source.kind = Source::Table;
            if (names.size() == 1) {
                if (const Cte *cte = findCte(t[names.first()])) {
                    source.kind = Source::Cte;
                    source.block = cte->block;
                    if (cte->hasColumns) {
                        source.renamed = cte->columns;
                        source.hasRenamed = true;
                    }
                } else if (t[i].type == Token::Word && up(i) == u"DUAL"
                           && (m_dialect == SqlDialect::Oracle || m_dialect == SqlDialect::MySql)) {
                    source.kind = Source::Dual;
                }
            }
            i = skipTableModifiers(j, end);
            if (word(i, "AS") && (word(i + 1, "OF") || word(i + 1, "PERIOD"))) {
                // Oracle 플래시백 쿼리: 별칭이 어디서 시작하는지 따지지 않는다
                m_blocks[b].sources.append(source);
                m_blocks[b].open = true;
                int depth = 0;
                while (i < end) {
                    if (t[i].is('('))
                        ++depth;
                    else if (t[i].is(')'))
                        --depth;
                    else if (depth == 0 && (t[i].is(',') || word(i, "JOIN") || word(i, "LEFT") || word(i, "RIGHT")
                                            || word(i, "INNER") || word(i, "FULL") || word(i, "CROSS")
                                            || (t[i].type == Token::Word && fromEnd().contains(up(i)))))
                        break;
                    ++i;
                }
                return i;
            }
        }
    } else {
        m_blocks[b].open = true;
        return i;
    }

    // 별칭 [AS] 이름 [(컬럼, ...)]
    source.insertAfter = i - 1;
    int aliasAt = -1;
    if (word(i, "AS") && isName(i + 1))
        aliasAt = i + 1;
    else if (isName(i) && !(t[i].type == Token::Word && notAliases().contains(up(i))))
        aliasAt = i;
    if (aliasAt >= 0) {
        source.alias = t[aliasAt].value;
        source.aliasQuoted = t[aliasAt].type == Token::Quoted;
        i = aliasAt + 1;
        if (!insertTarget && punct(i, '(')) {
            const int c = std::min(close(i), end);
            // PostgreSQL은 함수 결과에 (이름 타입, ...)을 쓸 수 있다: 항목마다 첫 이름만
            bool expectName = true;
            int depth = 0;
            for (int k = i + 1; k < c; ++k) {
                if (t[k].is('('))
                    ++depth;
                else if (t[k].is(')'))
                    --depth;
                else if (depth == 0 && t[k].is(','))
                    expectName = true;
                else if (expectName && isName(k)) {
                    source.renamed << folded(k);
                    expectName = false;
                }
            }
            source.hasRenamed = true;
            i = c + 1;
        }
        i = skipTableModifiers(i, end); // MySQL: 별칭 뒤의 USE INDEX (...)
    }
    if (source.kind == Source::Opaque && !source.hasRenamed)
        m_blocks[b].open = true;
    m_blocks[b].sources.append(source);
    return i;
}

bool Inspector::stops(Mode mode, int i) const
{
    const QString w = up(i);
    switch (mode) {
    case Mode::SelectList:
        if (w == u"FROM") {
            // a IS [NOT] DISTINCT FROM b
            return !(word(i - 1, "DISTINCT") && (word(i - 2, "IS") || word(i - 2, "NOT")));
        }
        if (w == u"GROUP")
            return !word(i - 1, "WITHIN");
        return w == u"INTO" || w == u"WHERE" || w == u"HAVING" || w == u"ORDER" || w == u"LIMIT" || w == u"FETCH"
               || w == u"WINDOW" || w == u"QUALIFY" || w == u"BULK" || setOperators().contains(w)
               || (w == u"FOR" && (word(i + 1, "UPDATE") || word(i + 1, "SHARE")));
    case Mode::Clause:
        return setOperators().contains(w) || w == u"RETURNING"
               || (w == u"ON" && (word(i + 1, "DUPLICATE") || word(i + 1, "CONFLICT")));
    case Mode::DmlClause:
        return w == u"LOG" && word(i + 1, "ERRORS");
    case Mode::On:
        if ((w == u"LEFT" || w == u"RIGHT") && punct(i + 1, '('))
            return false; // LEFT(문자열, n) 함수
        return fromEnd().contains(w) || w == u"JOIN" || w == u"INNER" || w == u"LEFT" || w == u"RIGHT"
               || w == u"FULL" || w == u"CROSS" || w == u"NATURAL" || w == u"STRAIGHT_JOIN" || w == u"OUTER"
               || w == u"PIVOT" || w == u"UNPIVOT" || w == u"USING";
    case Mode::Set:
        return w == u"FROM" || w == u"WHERE" || w == u"RETURNING" || w == u"ORDER" || w == u"LIMIT"
               || (w == u"LOG" && word(i + 1, "ERRORS"));
    case Mode::InsertSet:
        return w == u"ON" || w == u"RETURNING";
    case Mode::Skip:
        return false;
    }
    return false;
}

// 이 토큰이 값(식)의 끝인지: 그 다음에 붙은 이름은 SELECT 목록에서 별칭이다
bool Inspector::expressionEnd(int i) const
{
    if (i < 0 || i >= n)
        return false;
    switch (t[i].type) {
    case Token::Quoted:
    case Token::Number:
    case Token::String:
        return true;
    case Token::Word:
        return !operandBefore().contains(up(i));
    case Token::Punct:
        return t[i].is(')');
    case Token::Comment:
        return false;
    }
    return false;
}

int Inspector::scan(int b, int i, int end, Mode mode)
{
    int depth = 0;
    while (i < end) {
        const Token &token = t[i];
        if (token.is('(')) {
            if (isQueryStart(i + 1)) {
                const int c = std::min(close(i), end);
                parseQuery(i + 1, c, b);
                i = c + 1;
                continue;
            }
            if (i > 0 && t[i - 1].type == Token::Word && opaqueFunctions().contains(up(i - 1))) {
                i = std::min(close(i), end) + 1;
                continue;
            }
            ++depth;
            ++i;
            continue;
        }
        if (token.is(')')) {
            if (depth == 0)
                break;
            --depth;
            ++i;
            continue;
        }
        if (depth == 0 && mode == Mode::On && token.is(','))
            break;
        if (depth == 0 && token.type == Token::Word && stops(mode, i))
            break;
        if (depth == 0 && mode == Mode::Clause && word(i, "ORDER") && m_blocks[b].orderBy < 0)
            m_blocks[b].orderBy = i;
        // PostgreSQL·MySQL의 FOR UPDATE|SHARE OF 뒤는 테이블(별칭) 이름이라 컬럼이 아니다 (Oracle은 컬럼)
        if (depth == 0 && mode == Mode::Clause && m_dialect != SqlDialect::Oracle && word(i, "OF")
            && (word(i - 1, "UPDATE") || word(i - 1, "SHARE"))) {
            ++i;
            while (i < end && (isName(i) || punct(i, '.') || punct(i, ',')))
                ++i;
            continue;
        }
        if (token.isName() && mode != Mode::Skip) {
            i = takeRef(b, i, mode, depth);
            continue;
        }
        if (token.is('*') && mode == Mode::SelectList && depth == 0
            && (i == 0 || t[i - 1].is(',') || word(i - 1, "SELECT")
                || (t[i - 1].type == Token::Word && selectModifiers().contains(up(i - 1))))) {
            Ref ref;
            ref.nameToken = i;
            ref.star = true;
            m_blocks[b].refs.append(ref);
        }
        ++i;
    }
    return i;
}

// 이름(점으로 이은 이름)을 읽고 컬럼 참조면 모은다. 다음 토큰 위치를 돌려준다
int Inspector::takeRef(int b, int i, Mode mode, int depth)
{
    QList<int> names{i};
    int j = i + 1;
    int starToken = -1;
    while (punct(j, '.')) {
        if (isName(j + 1)) {
            names << j + 1;
            j += 2;
        } else if (punct(j + 1, '*')) {
            starToken = j + 1;
            j += 2;
            break;
        } else {
            break;
        }
    }
    const int prev = i - 1;
    if (prev >= 0) {
        const Token &p = t[prev];
        if (p.is('.') || p.is(':') || p.is('@') || p.is('&') || p.is('?') || p.is('%'))
            return j; // 바인드 변수, :: 형 변환, MySQL @변수, 치환 변수, %TYPE
        if (p.type == Token::Word) {
            const QString w = up(prev);
            if (w == u"AS" || w == u"COLLATE" || w == u"OVER" || w == u"WINDOW" || w == u"CHARSET")
                return j; // 별칭, 타입, 콜레이션, 창 이름
            if (w == u"USING" && !punct(j, '('))
                return j; // CONVERT(x USING utf8mb4)
            if (w == u"SET" && (word(prev - 1, "CHARACTER") || word(prev - 1, "CHAR")))
                return j;
        }
    }
    if (punct(j, '(') || punct(j, '@'))
        return j; // 함수 호출
    if (punct(j, '=') && punct(j + 1, '>'))
        return j; // 이름 붙인 인자
    if (j < n && t[j].type == Token::String && t[j].start == t[j - 1].end)
        return j; // N'...', _utf8mb4'...' 같은 문자열 접두어
    if (word(j, "AS") && punct(j + 1, '('))
        return j; // WINDOW w AS (...)
    if (mode == Mode::SelectList && depth == 0 && starToken < 0 && names.size() == 1 && expressionEnd(prev))
        return j; // SELECT 목록의 별칭 (AS 없이)

    Ref ref;
    if (starToken >= 0) {
        if (names.size() != 1)
            return j;
        ref.qualifierToken = names.first();
        ref.nameToken = starToken;
        ref.star = true;
        m_blocks[b].refs.append(ref);
        return j;
    }
    if (names.size() >= 3)
        return j; // 스키마.테이블.컬럼, 객체 속성
    if (names.size() == 1) {
        if (t[i].type == Token::Word && notColumns().contains(up(i)))
            return j;
        ref.nameToken = i;
    } else {
        const int name = names.last();
        if (t[name].type == Token::Word && (up(name) == u"NEXTVAL" || up(name) == u"CURRVAL"))
            return j; // 시퀀스
        ref.qualifierToken = names.first();
        ref.nameToken = name;
    }
    m_blocks[b].refs.append(ref);
    return j;
}

void Inspector::parseInsert(int i, int end)
{
    ++i; // INSERT
    while (word(i, "LOW_PRIORITY") || word(i, "DELAYED") || word(i, "HIGH_PRIORITY") || word(i, "IGNORE"))
        ++i;
    if (word(i, "ALL") || word(i, "FIRST")) {
        // Oracle 다중 INSERT: INTO 뒤의 테이블 이름만 본다
        const int b = newBlock(-1, i, false);
        m_blocks[b].open = true;
        int depth = 0;
        while (i < end) {
            if (t[i].is('(')) {
                ++depth;
            } else if (t[i].is(')')) {
                --depth;
            } else if (depth == 0 && word(i, "INTO")) {
                i = parseFromItem(b, i + 1, end, true, false, true);
                continue;
            } else if (depth == 0 && (word(i, "SELECT") || word(i, "WITH"))) {
                parseQuery(i, end, -1);
                return;
            }
            ++i;
        }
        return;
    }
    if (word(i, "INTO"))
        ++i;
    const int b = newBlock(-1, i, false);
    i = parseFromItem(b, i, end, true, false, true);
    if (punct(i, '(') && !isQueryStart(i + 1)) {
        const int c = std::min(close(i), end);
        for (int k = i + 1; k < c; ++k) {
            if (isName(k) && (k == i + 1 || punct(k - 1, ',')) && !punct(k + 1, '.')) {
                Ref ref;
                ref.nameToken = k;
                ref.insertColumn = true;
                m_blocks[b].refs.append(ref);
            }
        }
        i = c + 1;
    }
    if (word(i, "OVERRIDING")) // PostgreSQL OVERRIDING SYSTEM VALUE
        i += 3;
    if (word(i, "VALUES") || word(i, "VALUE")) {
        scan(b, i + 1, end, Mode::Skip); // 값 안의 하위 쿼리만
    } else if (word(i, "SET")) {
        scan(b, i + 1, end, Mode::InsertSet);
    } else if (isQueryStart(i) || punct(i, '(')) {
        parseQuery(i, end, -1);
    }
    m_blocks[b].end = end;
}

void Inspector::parseUpdate(int i, int end)
{
    const int b = newBlock(-1, i, false);
    ++i;
    while (word(i, "LOW_PRIORITY") || word(i, "IGNORE") || word(i, "ONLY"))
        ++i;
    i = parseFromList(b, i, end, true);
    if (word(i, "SET"))
        i = scan(b, i + 1, end, Mode::Set);
    if (word(i, "FROM")) // PostgreSQL UPDATE ... FROM
        i = parseFromList(b, i + 1, end, false);
    i = scan(b, i, end, Mode::DmlClause);
    m_blocks[b].end = i;
}

void Inspector::parseDelete(int i, int end)
{
    const int b = newBlock(-1, i, false);
    ++i;
    while (word(i, "LOW_PRIORITY") || word(i, "QUICK") || word(i, "IGNORE"))
        ++i;
    if (word(i, "FROM")) {
        i = parseFromList(b, i + 1, end, true);
        if (word(i, "USING")) {
            if (m_dialect == SqlDialect::MySql) // DELETE FROM t1 USING t1 JOIN t2: FROM 쪽 이름은 USING의 테이블을 가리킨다
                m_blocks[b].sources.clear();
            i = parseFromList(b, i + 1, end, false);
        }
    } else {
        // MySQL DELETE t1 FROM t1 JOIN t2 ...: FROM 앞의 이름은 별칭
        int from = -1;
        if (m_dialect == SqlDialect::MySql) {
            for (int k = i; k < end && !word(k, "WHERE"); ++k) {
                if (word(k, "FROM")) {
                    from = k;
                    break;
                }
            }
        }
        i = from >= 0 ? parseFromList(b, from + 1, end, false) : parseFromList(b, i, end, true);
    }
    i = scan(b, i, end, Mode::DmlClause);
    m_blocks[b].end = i;
}

void Inspector::parseMerge(int i, int end)
{
    const int b = newBlock(-1, i, false);
    m_blocks[b].open = true; // 테이블 이름만 본다
    ++i;
    if (word(i, "INTO"))
        ++i;
    i = parseFromItem(b, i, end, true, false);
    if (word(i, "USING"))
        i = parseFromItem(b, i + 1, end, false, false);
    scan(b, i, end, Mode::Skip);
    m_blocks[b].end = end;
}

// ---------------------------------------------------------------------------
// 해석

bool Inspector::sameName(const QString &stored, bool storedQuoted, const Token &token) const
{
    const bool exact = (storedQuoted || token.type == Token::Quoted) && m_dialect != SqlDialect::MySql;
    return stored.compare(token.value, exact ? Qt::CaseSensitive : Qt::CaseInsensitive) == 0;
}

bool Inspector::hasColumn(const Source &source, const Token &name) const
{
    const bool exact = name.type == Token::Quoted && m_dialect != SqlDialect::MySql;
    for (const QString &column : source.columns) {
        if (column.compare(name.value, exact ? Qt::CaseSensitive : Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

void Inspector::resolve()
{
    QHash<QString, SqlTableLookup> lookups;
    for (Block &block : m_blocks) {
        for (Source &source : block.sources) {
            if (source.kind == Source::Dual) {
                source.known = true;
                if (m_dialect == SqlDialect::Oracle)
                    source.columns = {QStringLiteral("DUMMY")};
            } else if (source.kind == Source::Opaque) {
                source.known = source.hasRenamed;
                source.columns = source.renamed;
            } else if (source.kind == Source::Table) {
                QString key;
                for (int k = 0; k < source.name.parts.size(); ++k)
                    key += (source.name.quoted[k] ? u'"' : u'.') + source.name.parts[k];
                auto it = lookups.find(key);
                if (it == lookups.end())
                    it = lookups.insert(key, m_resolver ? m_resolver(source.name) : SqlTableLookup{});
                const SqlTableLookup &lookup = it.value();
                if (lookup.state == SqlTableLookup::State::Found) {
                    source.known = true;
                    source.columns = lookup.columns;
                } else if (lookup.state == SqlTableLookup::State::Missing) {
                    SqlIssue issue;
                    issue.kind = SqlIssue::Kind::UnknownTable;
                    issue.severity = SqlIssue::Severity::Error;
                    issue.start = t[source.nameFirst].start;
                    issue.length = t[source.nameLast].end - issue.start;
                    issue.message = tr("Table or view %1 does not exist, or you have no privilege to read it.")
                                        .arg(source.name.text);
                    m_tableIssues.append(issue);
                }
            }
        }
    }
    for (int b = 0; b < m_blocks.size(); ++b)
        resolveBlock(b);
}

void Inspector::resolveBlock(int b)
{
    if (b < 0 || m_blocks[b].resolved != 0)
        return;
    m_blocks[b].resolved = 1;
    for (int s = 0; s < m_blocks[b].sources.size(); ++s) {
        const Source source = m_blocks[b].sources[s];
        if (source.kind != Source::Derived && source.kind != Source::Cte)
            continue;
        std::optional<QStringList> names;
        if (source.hasRenamed)
            names = source.renamed;
        else if (source.block >= 0 && m_blocks[source.block].resolved != 1)
            names = outputNames(source.block);
        m_blocks[b].sources[s].known = names.has_value();
        if (names)
            m_blocks[b].sources[s].columns = *names;
    }
    m_blocks[b].resolved = 2;
}

// 쿼리 결과의 컬럼 이름. 이름 없는 식이나 모르는 테이블의 *가 있으면 nullopt
std::optional<QStringList> Inspector::outputNames(int b)
{
    resolveBlock(b);
    const Block &block = m_blocks[b];
    if (!block.select)
        return std::nullopt;
    QStringList names;
    for (const auto &item : block.selectItems) {
        const int first = item.first;
        const int end = item.second;
        if (end - first == 1 && t[first].is('*')) {
            for (const Source &source : block.sources) {
                if (!source.known)
                    return std::nullopt;
                names += source.columns;
            }
            continue;
        }
        if (end - first == 3 && isName(first) && punct(first + 1, '.') && punct(first + 2, '*')) {
            const SourceRef found = findQualified(b, t[first], false);
            if (!found.valid() || !m_blocks[found.block].sources[found.index].known)
                return std::nullopt;
            names += m_blocks[found.block].sources[found.index].columns;
            continue;
        }
        const std::optional<QString> name = itemName(first, end, false);
        if (!name)
            return std::nullopt;
        names << *name;
    }
    return names;
}

// SELECT 목록 항목 하나의 출력 이름: 별칭, 아니면 컬럼 이름 (aliasOnly면 별칭만)
std::optional<QString> Inspector::itemName(int first, int end, bool aliasOnly) const
{
    if (end <= first)
        return std::nullopt;
    const int last = end - 1;
    if (!isName(last))
        return std::nullopt;
    if (end - first >= 2 && !punct(last - 1, '.') && (word(last - 1, "AS") || expressionEnd(last - 1)))
        return folded(last);
    if (!aliasOnly && (end - first == 1 || (end - first == 3 && punct(first + 1, '.'))))
        return folded(last);
    return std::nullopt;
}

// 이름 토큰을 DB가 저장하는 글자로 (서브쿼리·CTE의 컬럼 이름): 따옴표 이름은 그대로,
// 아니면 Oracle은 대문자, PostgreSQL은 소문자, MySQL은 쓴 그대로 (대소문자를 가리지 않는다)
QString Inspector::folded(int i) const
{
    const Token &token = t[i];
    if (token.type == Token::Quoted)
        return token.value;
    switch (m_dialect) {
    case SqlDialect::Oracle:
        return token.value.toUpper();
    case SqlDialect::PostgreSql:
        return token.value.toLower();
    default:
        return token.value;
    }
}

SourceRef Inspector::findQualified(int b, const Token &qualifier, bool parentsToo) const
{
    for (int level = b; level >= 0; level = parentsToo ? m_blocks[level].parent : -1) {
        const QList<Source> &sources = m_blocks[level].sources;
        for (int s = 0; s < sources.size(); ++s) {
            const Source &source = sources[s];
            if (!source.alias.isEmpty()) {
                if (sameName(source.alias, source.aliasQuoted, qualifier))
                    return {level, s};
            } else if (source.kind == Source::Table || source.kind == Source::Cte || source.kind == Source::Dual) {
                if (sameName(source.name.parts.last(), source.name.quoted.last(), qualifier))
                    return {level, s};
            }
        }
    }
    return {};
}

QString Inspector::qualifierText(const Source &source) const
{
    if (!source.alias.isEmpty())
        return source.aliasQuoted ? SqlIdentifiers::quote(source.alias, m_dialect) : source.alias;
    if (source.nameLast >= 0)
        return textOf(source.nameLast, source.nameLast);
    return {};
}

QString Inspector::label(const Source &source) const
{
    QString what = source.kind == Source::Derived ? tr("subquery") : source.name.text;
    if (!source.alias.isEmpty() && source.alias != what)
        return QStringLiteral("%1 (%2)").arg(source.alias, what);
    return what;
}

// 컬럼 이름을 넣을 글. 따옴표가 필요 없고 사용자가 소문자로 쓰고 있으면 소문자로
QString Inspector::columnText(const QString &column, const Token &like) const
{
    const QString quoted = SqlIdentifiers::quote(column, m_dialect);
    if (quoted == column && like.type == Token::Word && like.value == like.value.toLower())
        return column.toLower();
    return quoted;
}

QList<SqlFix> Inspector::suggestions(const Token &name, const QStringList &candidates) const
{
    QList<QPair<int, QString>> scored;
    QSet<QString> seen;
    const QString wanted = name.value.toUpper();
    const int limit = wanted.size() <= 4 ? 1 : 2;
    for (const QString &candidate : candidates) {
        const QString upper = candidate.toUpper();
        if (seen.contains(upper))
            continue;
        seen.insert(upper);
        const int distance = editDistance(wanted, upper, limit);
        if (distance <= limit)
            scored.append({distance, candidate});
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    QList<SqlFix> fixes;
    for (int k = 0; k < scored.size() && k < 3; ++k) {
        const QString text = columnText(scored[k].second, name);
        fixes.append({tr("Change to %1").arg(text), {{name.start, name.end - name.start, text}}});
    }
    return fixes;
}

void Inspector::checkRef(int b, const Ref &ref, QList<SqlIssue> &issues)
{
    if (ref.star || ref.nameToken < 0)
        return;
    const Token &name = t[ref.nameToken];
    auto unknown = [&](const QString &message, const QStringList &candidates) {
        SqlIssue issue;
        issue.kind = SqlIssue::Kind::UnknownColumn;
        issue.severity = SqlIssue::Severity::Error;
        issue.start = name.start;
        issue.length = name.end - name.start;
        issue.message = message;
        issue.fixes = suggestions(name, candidates);
        issues.append(issue);
    };

    if (ref.insertColumn) {
        for (const Source &source : m_blocks[b].sources) {
            if (source.target && source.known && !hasColumn(source, name))
                unknown(tr("%1 has no column %2.").arg(label(source), name.value), source.columns);
        }
        return;
    }

    if (ref.qualifierToken >= 0) {
        const SourceRef found = findQualified(b, t[ref.qualifierToken], true);
        if (!found.valid())
            return; // 시퀀스·패키지 함수·다른 스키마 등일 수 있다
        const Source &source = m_blocks[found.block].sources[found.index];
        if (!source.known || hasColumn(source, name))
            return;
        if (name.type == Token::Word && pseudoColumns().contains(name.upper()))
            return;
        unknown(tr("%1 has no column %2.").arg(label(source), name.value), source.columns);
        return;
    }

    // 한정하지 않은 컬럼: 안쪽 쿼리부터 바깥으로
    QStringList checked;
    QStringList candidates;
    for (int level = b; level >= 0; level = m_blocks[level].parent) {
        const Block &block = m_blocks[level];
        if (block.open || block.sources.isEmpty())
            return;
        QList<int> matches;
        for (int s = 0; s < block.sources.size(); ++s) {
            const Source &source = block.sources[s];
            if (!source.known)
                return; // 모르는 테이블에 있을 수 있다
            if (hasColumn(source, name))
                matches << s;
            checked << label(source);
            candidates += source.columns;
        }
        if (matches.isEmpty())
            continue;
        if (matches.size() > 1 && !ref.usingColumn && !block.natural) {
            for (const QString &column : block.usingColumns) {
                if (column.compare(name.value, Qt::CaseInsensitive) == 0)
                    return;
            }
            SqlIssue issue;
            issue.kind = SqlIssue::Kind::AmbiguousColumn;
            issue.severity = SqlIssue::Severity::Error;
            issue.start = name.start;
            issue.length = name.end - name.start;
            QStringList tables;
            for (int s : std::as_const(matches)) {
                const Source &source = block.sources[s];
                tables << label(source);
                const QString qualifier = qualifierText(source);
                if (qualifier.isEmpty())
                    continue;
                const QString text = qualifier + u'.' + m_text.mid(name.start, name.end - name.start);
                issue.fixes.append({tr("Qualify as %1").arg(text), {{name.start, 0, qualifier + u'.'}}});
            }
            issue.message = tr("Column %1 is in more than one table: %2.").arg(name.value, tables.join(QStringLiteral(", ")));
            issues.append(issue);
        }
        return;
    }
    // 어느 테이블에도 없다: SELECT 별칭(ORDER BY 등)이면 괜찮다
    for (const auto &item : m_blocks[b].selectItems) {
        const std::optional<QString> alias = itemName(item.first, item.second, true);
        if (alias && alias->compare(name.value, Qt::CaseInsensitive) == 0)
            return;
    }
    unknown(tr("Column %1 is not in %2.").arg(name.value, checked.join(QStringLiteral(", "))), candidates);
}

QList<SqlIssue> Inspector::issues()
{
    QList<SqlIssue> issues;
    if (!m_ok)
        return issues;
    issues = m_tableIssues;
    for (int b = 0; b < m_blocks.size(); ++b) {
        for (const Ref &ref : std::as_const(m_blocks[b].refs))
            checkRef(b, ref, issues);
    }
    std::stable_sort(issues.begin(), issues.end(), [](const SqlIssue &a, const SqlIssue &b) { return a.start < b.start; });
    return issues;
}

QList<SqlFix> Inspector::refactorings(int cursor, int firstLineColumn)
{
    QList<SqlFix> fixes;
    if (!m_ok)
        return fixes;
    auto covers = [cursor](const Token &token) { return token.start <= cursor && cursor <= token.end; };
    // 테이블 이름이 없는 서브쿼리의 컬럼은 문장 첫 단어(SELECT·WITH)의 대소문자를 따른다
    int keyword = 0;
    while (keyword + 1 < t.size() && t[keyword].type != Token::Word)
        ++keyword;

    // SELECT * 펼치기
    for (int b = 0; b < m_blocks.size(); ++b) {
        for (const Ref &ref : std::as_const(m_blocks[b].refs)) {
            if (!ref.star)
                continue;
            const bool hit = covers(t[ref.nameToken]) || (ref.qualifierToken >= 0 && covers(t[ref.qualifierToken]));
            if (!hit)
                continue;
            QStringList items;
            const Token &like = ref.qualifierToken >= 0 ? t[ref.qualifierToken] : t[ref.nameToken];
            if (ref.qualifierToken >= 0) {
                const SourceRef found = findQualified(b, t[ref.qualifierToken], false);
                if (!found.valid() || !m_blocks[found.block].sources[found.index].known)
                    continue;
                const QString qualifier = textOf(ref.qualifierToken, ref.qualifierToken);
                for (const QString &column : m_blocks[found.block].sources[found.index].columns)
                    items << qualifier + u'.' + columnText(column, like);
            } else {
                const QList<Source> &sources = m_blocks[b].sources;
                bool known = !sources.isEmpty();
                for (const Source &source : sources)
                    known = known && source.known;
                if (!known)
                    continue;
                for (const Source &source : sources) {
                    const QString qualifier = sources.size() > 1 ? qualifierText(source) : QString();
                    for (const QString &column : source.columns) {
                        const QString text = columnText(column, t[source.nameLast >= 0 ? source.nameLast : keyword]);
                        items << (qualifier.isEmpty() ? text : qualifier + u'.' + text);
                    }
                }
            }
            if (items.isEmpty())
                continue;
            const int start = ref.qualifierToken >= 0 ? t[ref.qualifierToken].start : t[ref.nameToken].start;
            const int stop = t[ref.nameToken].end;
            const int newline = int(m_text.lastIndexOf(u'\n', start - 1));
            const int column = newline < 0 ? firstLineColumn + start : start - newline - 1;
            QString text;
            int lineLength = column;
            for (int k = 0; k < items.size(); ++k) {
                if (k > 0) {
                    if (lineLength + 2 + items[k].size() > 100) {
                        text += QStringLiteral(",\n") + QString(column, u' ');
                        lineLength = column;
                    } else {
                        text += QStringLiteral(", ");
                        lineLength += 2;
                    }
                }
                text += items[k];
                lineLength += int(items[k].size());
            }
            const QString title = ref.qualifierToken >= 0
                                      ? tr("Expand %1.* into column list").arg(textOf(ref.qualifierToken, ref.qualifierToken))
                                      : tr("Expand * into column list");
            fixes.append({title, {{start, stop - start, text}}});
        }
    }

    // 테이블에 별칭 붙이기
    QStringList taken;
    for (const Block &block : std::as_const(m_blocks)) {
        for (const Source &source : block.sources) {
            if (!source.alias.isEmpty())
                taken << source.alias;
            else if (!source.name.parts.isEmpty())
                taken << source.name.parts.last();
        }
    }
    for (int b = 0; b < m_blocks.size(); ++b) {
        for (int s = 0; s < m_blocks[b].sources.size(); ++s) {
            const Source &source = m_blocks[b].sources[s];
            if ((source.kind != Source::Table && source.kind != Source::Cte) || !source.alias.isEmpty() || source.target
                || !m_blocks[b].select || source.nameFirst < 0)
                continue;
            if (cursor < t[source.nameFirst].start || cursor > t[source.nameLast].end)
                continue;
            const QString alias = SqlInspect::aliasFor(source.name.parts.last(), taken);
            SqlFix fix;
            fix.title = tr("Add alias %1 to %2").arg(alias, source.name.text);
            fix.edits.append({t[source.insertAfter].end, 0, u' ' + alias});
            for (int bb = 0; bb < m_blocks.size(); ++bb) {
                for (const Ref &ref : std::as_const(m_blocks[bb].refs)) {
                    if (ref.qualifierToken < 0)
                        continue;
                    const SourceRef found = findQualified(bb, t[ref.qualifierToken], true);
                    if (found.block == b && found.index == s) {
                        const Token &q = t[ref.qualifierToken];
                        fix.edits.append({q.start, q.end - q.start, alias});
                    }
                }
            }
            fixes.append(fix);
        }
    }

    // 한정하지 않은 컬럼에 테이블 별칭 붙이기 (커서가 있는 가장 안쪽 쿼리)
    int inner = -1;
    for (int b = 0; b < m_blocks.size(); ++b) {
        const Block &block = m_blocks[b];
        if (block.begin >= n || block.end <= block.begin)
            continue;
        const int from = t[block.begin].start;
        const int to = t[std::min(block.end, n) - 1].end;
        if (cursor < from || cursor > to)
            continue;
        if (inner < 0 || (m_blocks[inner].end - m_blocks[inner].begin) > (block.end - block.begin))
            inner = b;
    }
    if (inner >= 0 && m_blocks[inner].sources.size() > 1 && !m_blocks[inner].open && !m_blocks[inner].natural) {
        const Block &block = m_blocks[inner];
        bool known = true;
        for (const Source &source : block.sources)
            known = known && source.known;
        if (known) {
            SqlFix fix;
            fix.title = tr("Qualify columns with table aliases");
            for (const Ref &ref : block.refs) {
                if (ref.star || ref.qualifierToken >= 0 || ref.usingColumn || ref.insertColumn)
                    continue;
                const Token &name = t[ref.nameToken];
                QList<int> matches;
                for (int s = 0; s < block.sources.size(); ++s) {
                    if (hasColumn(block.sources[s], name))
                        matches << s;
                }
                if (matches.size() != 1)
                    continue;
                const QString qualifier = qualifierText(block.sources[matches.first()]);
                if (!qualifier.isEmpty())
                    fix.edits.append({name.start, 0, qualifier + u'.'});
            }
            if (!fix.edits.isEmpty())
                fixes.append(fix);
        }
    }
    return fixes;
}

} // namespace

QList<SqlIssue> SqlInspect::inspect(const QString &statement, SqlDialect dialect, const SqlTableResolver &resolver)
{
    QList<SqlIssue> issues;
    if (dialect == SqlDialect::Generic)
        return issues;
    Inspector inspector(statement, dialect, resolver);
    issues = inspector.issues();

    if (SqlSafety::isUnfilteredUpdateOrDelete(statement)) {
        const QList<SqlToken> tokens = SqlLexer::tokenize(statement, dialect);
        for (const SqlToken &token : tokens) {
            const QString w = token.upper();
            if (w == u"UPDATE" || w == u"DELETE") {
                SqlIssue issue;
                const bool update = w == u"UPDATE";
                issue.kind = update ? SqlIssue::Kind::UnfilteredUpdate : SqlIssue::Kind::UnfilteredDelete;
                issue.severity = SqlIssue::Severity::Warning;
                issue.start = token.start;
                issue.length = token.end - token.start;
                issue.message = update ? tr("UPDATE without WHERE changes every row.")
                                       : tr("DELETE without WHERE deletes every row.");
                issues.prepend(issue);
                break;
            }
        }
    }
    return issues;
}

QList<SqlFix> SqlInspect::refactorings(const QString &statement, int cursor, SqlDialect dialect,
                                       const SqlTableResolver &resolver, int firstLineColumn)
{
    if (dialect == SqlDialect::Generic)
        return {};
    Inspector inspector(statement, dialect, resolver);
    return inspector.refactorings(cursor, firstLineColumn);
}

QString SqlInspect::apply(const QString &text, const QList<SqlTextEdit> &edits)
{
    QList<SqlTextEdit> sorted = edits;
    std::stable_sort(sorted.begin(), sorted.end(), [](const SqlTextEdit &a, const SqlTextEdit &b) { return a.start > b.start; });
    QString result = text;
    for (const SqlTextEdit &edit : std::as_const(sorted))
        result.replace(edit.start, edit.length, edit.text);
    return result;
}

QString SqlInspect::aliasFor(const QString &tableName, const QStringList &taken)
{
    QString base;
    const QStringList parts = tableName.split(u'_', Qt::SkipEmptyParts);
    if (parts.size() >= 2) {
        for (const QString &part : parts) {
            if (part.at(0).isLetter())
                base += part.at(0).toLower();
        }
    } else if (!tableName.isEmpty() && tableName.at(0).isLetter()) {
        base = tableName.at(0).toLower();
    }
    if (base.isEmpty())
        base = QStringLiteral("t");
    auto used = [&](const QString &name) {
        if (notColumns().contains(name.toUpper()) || notAliases().contains(name.toUpper()))
            return true;
        for (const QString &other : taken) {
            if (other.compare(name, Qt::CaseInsensitive) == 0)
                return true;
        }
        return false;
    };
    QString alias = base;
    for (int k = 2; used(alias); ++k)
        alias = base + QString::number(k);
    return alias;
}
