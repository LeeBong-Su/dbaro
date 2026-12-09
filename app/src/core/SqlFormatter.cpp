#include "SqlFormatter.h"

#include "SqlCompletion.h"
#include "SqlSplitter.h"

#include <QList>
#include <QSet>
#include <QStringList>

namespace {

// ---------------------------------------------------------------- 토큰

enum class Kind { Word, Quoted, String, Number, LineComment, BlockComment, Comma, Open, Close, Dot, Semicolon, Operator };

struct Token
{
    Kind kind = Kind::Word;
    QString text;
    QString upper;            // Word의 대문자
    bool spaceBefore = false; // 원래 앞에 공백이 있었다
    bool lineBefore = false;  // 원래 앞에서 줄이 바뀌었다
};

bool isNameStart(QChar c)
{
    return c.isLetter() || c == u'_';
}

bool isNameChar(QChar c)
{
    return c.isLetterOrNumber() || c == u'_' || c == u'$' || c == u'#';
}

bool isOperatorChar(QChar c, SqlDialect dialect)
{
    static const QString chars = QStringLiteral("=<>!^~|&+-*/%@?:");
    return chars.contains(c) || (c == u'#' && dialect == SqlDialect::PostgreSql);
}

int skipQuoted(const QString &s, int open, QChar quote, bool backslash)
{
    int j = open + 1;
    while (j < s.size()) {
        if (backslash && s[j] == u'\\') {
            j += 2;
            continue;
        }
        if (s[j] == quote) {
            if (j + 1 < s.size() && s[j + 1] == quote) {
                j += 2;
                continue;
            }
            return j + 1;
        }
        ++j;
    }
    return int(s.size());
}

QChar closingFor(QChar open)
{
    switch (open.unicode()) {
    case u'[': return u']';
    case u'{': return u'}';
    case u'(': return u')';
    case u'<': return u'>';
    default: return open;
    }
}

QList<Token> tokenize(const QString &s, SqlDialect dialect)
{
    const bool mysql = dialect == SqlDialect::MySql;
    const bool postgres = dialect == SqlDialect::PostgreSql;
    const bool oracle = dialect == SqlDialect::Oracle;
    QList<Token> tokens;
    bool space = false;
    bool line = false;
    int i = 0;
    const int n = int(s.size());
    auto add = [&](Kind kind, int from, int to) {
        Token token;
        token.kind = kind;
        token.text = s.mid(from, to - from);
        if (kind == Kind::Word)
            token.upper = token.text.toUpper();
        token.spaceBefore = space;
        token.lineBefore = line;
        tokens.append(token);
        space = false;
        line = false;
    };
    while (i < n) {
        const QChar c = s[i];
        const QChar next = i + 1 < n ? s[i + 1] : QChar();
        if (c.isSpace()) {
            space = true;
            line = line || c == u'\n';
            ++i;
            continue;
        }
        if ((c == u'-' && next == u'-') || (mysql && c == u'#')) {
            int end = s.indexOf(u'\n', i);
            end = end < 0 ? n : end;
            int textEnd = end;
            while (textEnd > i && s[textEnd - 1].isSpace())
                --textEnd;
            add(Kind::LineComment, i, textEnd);
            i = end;
            continue;
        }
        if (c == u'/' && next == u'*') {
            const int end = s.indexOf(QStringLiteral("*/"), i + 2);
            const int stop = end < 0 ? n : end + 2;
            add(Kind::BlockComment, i, stop);
            i = stop;
            continue;
        }
        if (c == u'\'') {
            const bool backslash = mysql || (postgres && !tokens.isEmpty() && !space && tokens.last().kind == Kind::Word
                                             && tokens.last().upper == u"E");
            const int stop = skipQuoted(s, i, u'\'', backslash);
            add(Kind::String, i, stop);
            i = stop;
            continue;
        }
        if (c == u'"' || (mysql && c == u'`')) {
            const int stop = skipQuoted(s, i, c, false);
            add(Kind::Quoted, i, stop);
            i = stop;
            continue;
        }
        if (postgres && c == u'$') {
            int j = i + 1;
            while (j < n && (s[j].isLetterOrNumber() || s[j] == u'_'))
                ++j;
            if (j < n && s[j] == u'$' && !(j > i + 1 && s[i + 1].isDigit())) {
                const QString tag = s.mid(i, j - i + 1);
                const int end = s.indexOf(tag, j + 1);
                const int stop = end < 0 ? n : end + int(tag.size());
                add(Kind::String, i, stop);
                i = stop;
                continue;
            }
            add(Kind::Word, i, j); // $1 파라미터
            i = j;
            continue;
        }
        if (c.isDigit() || (c == u'.' && next.isDigit())) {
            int j = i;
            while (j < n && (s[j].isDigit() || s[j] == u'.'))
                ++j;
            if (j < n && (s[j] == u'e' || s[j] == u'E') && j + 1 < n
                && (s[j + 1].isDigit() || ((s[j + 1] == u'+' || s[j + 1] == u'-') && j + 2 < n && s[j + 2].isDigit()))) {
                j += 2;
                while (j < n && s[j].isDigit())
                    ++j;
            }
            while (j < n && isNameChar(s[j])) // 1d, 10f 같은 접미사
                ++j;
            add(Kind::Number, i, j);
            i = j;
            continue;
        }
        if (isNameStart(c) || ((c == u':' || c == u'@' || c == u'&') && i + 1 < n && isNameStart(next)
                               && (c != u'&' || oracle))) {
            int j = i + 1;
            while (j < n && isNameChar(s[j]))
                ++j;
            // Oracle q'[...]' / nq'[...]'
            const QStringView word = QStringView(s).mid(i, j - i);
            if (oracle && j + 1 < n && s[j] == u'\''
                && (word.compare(u"q", Qt::CaseInsensitive) == 0 || word.compare(u"nq", Qt::CaseInsensitive) == 0)) {
                const QString closer = QString(closingFor(s[j + 1])) + u'\'';
                const int end = s.indexOf(closer, j + 2);
                const int stop = end < 0 ? n : end + int(closer.size());
                add(Kind::String, i, stop);
                i = stop;
                continue;
            }
            add(Kind::Word, i, j);
            i = j;
            continue;
        }
        switch (c.unicode()) {
        case u',': add(Kind::Comma, i, i + 1); ++i; continue;
        case u'(': add(Kind::Open, i, i + 1); ++i; continue;
        case u')': add(Kind::Close, i, i + 1); ++i; continue;
        case u'.': add(Kind::Dot, i, i + 1); ++i; continue;
        case u';': add(Kind::Semicolon, i, i + 1); ++i; continue;
        default: break;
        }
        if (isOperatorChar(c, dialect)) {
            // 연산자 글자가 이어지면 한 덩어리로 둔다 (그 안에는 공백을 넣지 않는다: <=, ||, ::, ->> ...)
            int j = i + 1;
            while (j < n && isOperatorChar(s[j], dialect) && !(s[j] == u'-' && j + 1 < n && s[j + 1] == u'-'))
                ++j;
            // 비교 연산자 바로 뒤의 부호는 따로 둔다: x<>-1 → x <> -1
            static const QSet<QString> comparisons{QStringLiteral("="), QStringLiteral("<>"), QStringLiteral("!="),
                                                   QStringLiteral("^="), QStringLiteral("<"), QStringLiteral(">"),
                                                   QStringLiteral("<="), QStringLiteral(">=")};
            if (j - i > 1 && (s[j - 1] == u'-' || s[j - 1] == u'+') && comparisons.contains(s.mid(i, j - i - 1))) {
                add(Kind::Operator, i, j - 1);
                add(Kind::Operator, j - 1, j);
            } else {
                add(Kind::Operator, i, j);
            }
            i = j;
            continue;
        }
        add(Kind::Operator, i, i + 1); // 그 밖의 글자 ([, ], { 등)
        ++i;
    }
    return tokens;
}

// ---------------------------------------------------------------- 키워드

const QSet<QString> &keywordSet()
{
    static const QSet<QString> words{
        QStringLiteral("SELECT"), QStringLiteral("FROM"), QStringLiteral("WHERE"), QStringLiteral("AND"), QStringLiteral("OR"),
        QStringLiteral("NOT"), QStringLiteral("IN"), QStringLiteral("IS"), QStringLiteral("NULL"), QStringLiteral("LIKE"),
        QStringLiteral("ILIKE"), QStringLiteral("BETWEEN"), QStringLiteral("EXISTS"), QStringLiteral("AS"), QStringLiteral("ON"),
        QStringLiteral("JOIN"), QStringLiteral("INNER"), QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("FULL"),
        QStringLiteral("OUTER"), QStringLiteral("CROSS"), QStringLiteral("NATURAL"), QStringLiteral("APPLY"),
        QStringLiteral("LATERAL"), QStringLiteral("GROUP"), QStringLiteral("ORDER"), QStringLiteral("BY"),
        QStringLiteral("HAVING"), QStringLiteral("ASC"), QStringLiteral("DESC"), QStringLiteral("DISTINCT"),
        QStringLiteral("UNIQUE"), QStringLiteral("UNION"), QStringLiteral("ALL"), QStringLiteral("INTERSECT"),
        QStringLiteral("MINUS"), QStringLiteral("EXCEPT"), QStringLiteral("CASE"), QStringLiteral("WHEN"),
        QStringLiteral("THEN"), QStringLiteral("ELSE"), QStringLiteral("END"), QStringLiteral("INSERT"), QStringLiteral("INTO"),
        QStringLiteral("VALUES"), QStringLiteral("UPDATE"), QStringLiteral("SET"), QStringLiteral("DELETE"),
        QStringLiteral("MERGE"), QStringLiteral("USING"), QStringLiteral("MATCHED"), QStringLiteral("WITH"),
        QStringLiteral("RECURSIVE"), QStringLiteral("LIMIT"), QStringLiteral("OFFSET"), QStringLiteral("FETCH"),
        QStringLiteral("FIRST"), QStringLiteral("NEXT"), QStringLiteral("ROWS"), QStringLiteral("ROW"), QStringLiteral("ONLY"),
        QStringLiteral("TIES"), QStringLiteral("FOR"), QStringLiteral("OF"), QStringLiteral("NOWAIT"), QStringLiteral("SKIP"),
        QStringLiteral("LOCKED"), QStringLiteral("NULLS"), QStringLiteral("LAST"), QStringLiteral("CONNECT"),
        QStringLiteral("START"), QStringLiteral("PRIOR"), QStringLiteral("NOCYCLE"), QStringLiteral("SIBLINGS"),
        QStringLiteral("OVER"), QStringLiteral("PARTITION"), QStringLiteral("RANGE"), QStringLiteral("PRECEDING"),
        QStringLiteral("FOLLOWING"), QStringLiteral("UNBOUNDED"), QStringLiteral("CURRENT"), QStringLiteral("ESCAPE"),
        QStringLiteral("ANY"), QStringLiteral("SOME"), QStringLiteral("TRUE"), QStringLiteral("FALSE"),
        QStringLiteral("RETURNING"), QStringLiteral("WINDOW"), QStringLiteral("FILTER"), QStringLiteral("WITHIN"),
        QStringLiteral("INTERVAL"), QStringLiteral("DATE"), QStringLiteral("TIMESTAMP"), QStringLiteral("SHARE"),
        QStringLiteral("ROWNUM"), QStringLiteral("ROWID"), QStringLiteral("LEVEL"), QStringLiteral("SYSDATE"),
        QStringLiteral("SYSTIMESTAMP"), QStringLiteral("REGEXP"), QStringLiteral("RLIKE"), QStringLiteral("DUPLICATE"),
        QStringLiteral("KEY"), QStringLiteral("IGNORE"), QStringLiteral("CONFLICT"), QStringLiteral("DO"),
        QStringLiteral("NOTHING"), QStringLiteral("PIVOT"), QStringLiteral("UNPIVOT"), QStringLiteral("STRAIGHT_JOIN"),
        QStringLiteral("COLLATE"), QStringLiteral("TOP"), QStringLiteral("PERCENT"),
    };
    return words;
}

// 키워드지만 함수처럼 바로 괄호가 붙는 것
bool isFunction(const QString &upper, SqlDialect dialect)
{
    return SqlCompletion::functions(dialect).contains(upper);
}

// ---------------------------------------------------------------- 정렬

enum class Clause { None, Select, From, Where, GroupBy, OrderBy, Having, SetOp, Join, On, Into, Values, Set, Using, When, With,
                    Insert, Update, Delete, Merge, Other };

struct ClauseMatch
{
    Clause clause = Clause::None;
    int words = 0;
    int width = 0; // 첫 단어 길이 (오른쪽 맞춤)
};

constexpr int kRiver = 6; // SELECT 길이: 절 키워드의 끝을 여기에 맞춘다

bool isComment(const Token &t)
{
    return t.kind == Kind::LineComment || t.kind == Kind::BlockComment;
}

// CREATE TABLE·VIEW 문장의 모양
struct CreateShape
{
    enum class Object { None, Table, View };
    Object object = Object::None;
    int open = -1; // TABLE: 이름 바로 뒤 컬럼 목록의 여는 괄호
    int as = -1;   // 본문(SELECT·WITH) 앞의 AS (CREATE TABLE ... AS SELECT, VIEW)
};

CreateShape createShape(const QList<Token> &t)
{
    const int n = int(t.size());
    auto next = [&](int k) {
        while (k < n && isComment(t[k]))
            ++k;
        return k;
    };
    auto word = [&](int k, const char *text) { return k < n && t[k].kind == Kind::Word && t[k].upper == QLatin1String(text); };
    // AS 뒤가 SELECT·WITH나 (SELECT ...)
    auto bodyAfter = [&](int as) {
        const int b = next(as + 1);
        return word(b, "SELECT") || word(b, "WITH") || (b < n && t[b].kind == Kind::Open);
    };
    int k = next(0);
    if (!word(k, "CREATE"))
        return {};
    // CREATE [OR REPLACE] [GLOBAL TEMPORARY] TABLE, CREATE ALGORITHM=... DEFINER=`u`@`h` SQL SECURITY DEFINER VIEW
    static const QSet<QString> otherObjects{
        QStringLiteral("FUNCTION"), QStringLiteral("PROCEDURE"), QStringLiteral("TRIGGER"),  QStringLiteral("PACKAGE"),
        QStringLiteral("TYPE"),     QStringLiteral("INDEX"),     QStringLiteral("SEQUENCE"), QStringLiteral("SCHEMA"),
        QStringLiteral("DATABASE"), QStringLiteral("USER"),      QStringLiteral("ROLE"),     QStringLiteral("EVENT"),
        QStringLiteral("SYNONYM"),  QStringLiteral("TABLESPACE"), QStringLiteral("BODY"),    QStringLiteral("LIBRARY"),
    };
    int object = -1;
    for (k = next(k + 1); k < n; k = next(k + 1)) {
        if (t[k].kind == Kind::Open || t[k].kind == Kind::Semicolon)
            return {};
        if (t[k].kind != Kind::Word)
            continue;
        if (t[k].upper == u"TABLE" || t[k].upper == u"VIEW") {
            object = k;
            break;
        }
        if (otherObjects.contains(t[k].upper))
            return {};
    }
    if (object < 0)
        return {};

    CreateShape shape;
    if (t[object].upper == u"VIEW") {
        // 괄호 밖의 AS 뒤가 본문 (VIEW v (a, b) AS ...)
        int depth = 0;
        for (k = object + 1; k < n; ++k) {
            if (t[k].kind == Kind::Open)
                ++depth;
            else if (t[k].kind == Kind::Close)
                depth = qMax(0, depth - 1);
            else if (depth == 0 && word(k, "AS") && bodyAfter(k)) {
                shape.object = CreateShape::Object::View;
                shape.as = k;
                return shape;
            }
        }
        return {};
    }

    k = next(object + 1);
    if (word(k, "IF") && word(next(k + 1), "NOT") && word(next(next(k + 1) + 1), "EXISTS"))
        k = next(next(next(k + 1) + 1) + 1);
    // 이름: t, s.t, "s"."t", `s`.`t`
    bool named = false;
    while (k < n && (t[k].kind == Kind::Word || t[k].kind == Kind::Quoted)) {
        named = true;
        const int after = next(k + 1);
        if (after < n && t[after].kind == Kind::Dot) {
            k = next(after + 1);
            continue;
        }
        k = after;
        break;
    }
    if (!named)
        return {};
    if (k < n && t[k].kind == Kind::Open) {
        shape.open = k;
        // 컬럼 목록 뒤의 AS SELECT
        int depth = 0;
        int close = n;
        for (int j = k; j < n; ++j) {
            if (t[j].kind == Kind::Open)
                ++depth;
            else if (t[j].kind == Kind::Close && --depth == 0) {
                close = j;
                break;
            }
        }
        depth = 0;
        for (int j = close + 1; j < n; ++j) {
            if (t[j].kind == Kind::Open)
                ++depth;
            else if (t[j].kind == Kind::Close)
                depth = qMax(0, depth - 1);
            else if (depth == 0 && word(j, "AS") && bodyAfter(j)) {
                shape.as = j;
                break;
            }
        }
    } else if (word(k, "AS") && bodyAfter(k)) {
        shape.as = k;
    } else {
        return {}; // LIKE, PARTITION OF, OF type 등은 그대로
    }
    shape.object = CreateShape::Object::Table;
    return shape;
}

class Formatter
{
public:
    Formatter(const QList<Token> &tokens, SqlDialect dialect, int firstColumn)
        : m_t(tokens)
        , m_dialect(dialect)
        , m_column(firstColumn)
    {
    }

    QString run()
    {
        block(0, int(m_t.size()), m_column);
        return finished();
    }

    // CREATE TABLE: 컬럼·제약을 한 줄에 하나씩 (앞쪽 쉼표, 컬럼 이름 맞춤), 닫는 괄호 뒤의 옵션은 그 줄에.
    // CREATE VIEW와 CREATE TABLE ... AS: AS 뒤의 SELECT를 DML처럼 정렬한다.
    // DDL 부분은 이름·키워드의 대소문자를 바꾸지 않고 줄과 공백만 바꾼다.
    QString runCreate(const CreateShape &shape)
    {
        const int end = int(m_t.size());
        const int base = m_column;
        int k = nextSignificant(0, end);
        ddlRange(0, k, base); // CREATE 앞의 주석
        if (shape.open >= 0) {
            ddlRange(k, shape.open, base + kItem + 2);
            const int close = matching(shape.open, end);
            columnList(shape.open, close, base);
            k = qMin(close + 1, end);
            if (k < end && !isComment(m_t[k]) && m_t[k].kind != Kind::Semicolon && m_t[k].kind != Kind::Comma) {
                put(m_t[k].text, true); // ) ENGINE=InnoDB ...
                m_prev = &m_t[k];
                ++k;
            }
        }
        if (shape.as >= 0) {
            ddlRange(k, shape.as + 1, base + kItem + 2);
            newline(base);
            block(shape.as + 1, end, base);
        } else {
            ddlRange(k, end, base + kItem + 2);
        }
        return finished();
    }

private:
    static constexpr int kItem = 4; // 컬럼 목록의 들여쓰기 (쉼표는 두 칸 앞)

    QString finished() const
    {
        QString out = m_out;
        while (!out.isEmpty() && out.back().isSpace())
            out.chop(1);
        return out;
    }

    // DDL 토큰 하나: 원래 공백이 있던 자리에만 공백 하나
    void ddl(int k, int continuation)
    {
        const Token &t = m_t[k];
        if (m_pendingNewline)
            newline(continuation);
        put(t.text, t.spaceBefore || isComment(t));
        m_pendingNewline = t.kind == Kind::LineComment;
        m_prev = &t;
    }

    void ddlRange(int from, int to, int continuation)
    {
        for (int k = from; k < to; ++k)
            ddl(k, continuation);
    }

    // ( 컬럼, 제약, ... )
    void columnList(int open, int close, int base)
    {
        if (m_pendingNewline)
            newline(base);
        put(m_t[open].text, true);
        m_prev = &m_t[open];
        // 괄호 깊이 1의 쉼표로 나눈다
        QList<QList<int>> items(1);
        int depth = 0;
        for (int k = open + 1; k < close; ++k) {
            const Token &t = m_t[k];
            if (t.kind == Kind::Open)
                ++depth;
            else if (t.kind == Kind::Close)
                depth = qMax(0, depth - 1);
            else if (t.kind == Kind::Comma && depth == 0) {
                items.append(QList<int>());
                continue;
            }
            items.last().append(k);
        }
        // 항목 끝의 따로 줄에 있는 주석은 다음 항목 위의 주석 (앞쪽 쉼표로 정렬한 것을 다시 정렬할 때)
        for (int i = 0; i + 1 < items.size(); ++i) {
            while (!items[i].isEmpty() && isComment(m_t[items[i].last()]) && m_t[items[i].last()].lineBefore)
                items[i + 1].prepend(items[i].takeLast());
        }
        // 쉼표와 같은 줄의 줄 주석은 앞 항목의 설명 (a int, -- 설명)
        for (int i = 1; i < items.size(); ++i) {
            if (!items[i].isEmpty() && m_t[items[i].first()].kind == Kind::LineComment && !m_t[items[i].first()].lineBefore)
                items[i - 1].append(items[i].takeFirst());
        }
        if (items.size() == 1 && items.first().isEmpty()) {
            put(m_t[close].text, false); // ()
            m_prev = &m_t[close];
            return;
        }

        static const QSet<QString> constraints{
            QStringLiteral("CONSTRAINT"), QStringLiteral("PRIMARY"),  QStringLiteral("UNIQUE"),  QStringLiteral("KEY"),
            QStringLiteral("INDEX"),      QStringLiteral("FOREIGN"),  QStringLiteral("CHECK"),   QStringLiteral("FULLTEXT"),
            QStringLiteral("SPATIAL"),    QStringLiteral("EXCLUDE"),  QStringLiteral("LIKE"),    QStringLiteral("PERIOD"),
            QStringLiteral("SUPPLEMENTAL"),
        };
        // 컬럼 정의의 첫 토큰(이름)과 그 자리
        auto nameOf = [&](const QList<int> &item) {
            int j = 0;
            while (j < item.size() && isComment(m_t[item[j]]))
                ++j;
            if (j + 1 >= item.size())
                return -1;
            const Token &t = m_t[item[j]];
            if (t.kind == Kind::Quoted || (t.kind == Kind::Word && !constraints.contains(t.upper)))
                return j;
            return -1;
        };
        int nameWidth = 0;
        for (const QList<int> &item : std::as_const(items)) {
            const int j = nameOf(item);
            if (j >= 0)
                nameWidth = qMax(nameWidth, int(m_t[item[j]].text.size()));
        }

        for (int i = 0; i < items.size(); ++i) {
            const QList<int> &item = items[i];
            int j = 0;
            // 항목 앞의 주석은 그 위 줄에
            while (j < item.size() && isComment(m_t[item[j]])) {
                newline(base + kItem);
                put(m_t[item[j]].text, false);
                ++j;
            }
            if (i == 0) {
                newline(base + kItem);
            } else {
                newline(base + kItem - 2);
                put(QStringLiteral(","), false);
            }
            const int name = nameOf(item);
            for (bool first = true; j < item.size(); ++j) {
                const Token &t = m_t[item[j]];
                if (!first) {
                    ddl(item[j], base + kItem + 2);
                    continue;
                }
                first = false;
                put(t.text, true); // ", " 뒤 (줄 처음이면 공백 없이)
                m_prev = &t;
                if (j == name) {
                    const int fill = nameWidth - int(t.text.size());
                    m_out += QString(fill, u' ');
                    m_column += fill;
                }
            }
        }
        newline(base);
        put(m_t[close].text, false);
        m_prev = &m_t[close];
    }

    const Token &at(int k) const { return m_t[k]; }
    bool isWord(int k, int end, const char *word) const
    {
        return k < end && m_t[k].kind == Kind::Word && m_t[k].upper == QLatin1String(word);
    }
    int nextSignificant(int k, int end) const
    {
        while (k < end && (m_t[k].kind == Kind::LineComment || m_t[k].kind == Kind::BlockComment))
            ++k;
        return k;
    }
    int previousSignificant(int k) const
    {
        --k;
        while (k >= 0 && (m_t[k].kind == Kind::LineComment || m_t[k].kind == Kind::BlockComment))
            --k;
        return k;
    }
    int matching(int open, int end) const
    {
        int depth = 0;
        for (int k = open; k < end; ++k) {
            if (m_t[k].kind == Kind::Open)
                ++depth;
            else if (m_t[k].kind == Kind::Close && --depth == 0)
                return k;
        }
        return end;
    }

    void newline(int indent)
    {
        while (!m_out.isEmpty() && m_out.back() == u' ')
            m_out.chop(1);
        m_out += u'\n';
        m_out += QString(qMax(0, indent), u' ');
        m_column = indent;
        m_lineStart = true;
        m_pendingNewline = false;
        m_prev = nullptr;
    }

    void put(const QString &text, bool space)
    {
        if (space && !m_lineStart) {
            m_out += u' ';
            ++m_column;
        }
        m_out += text;
        const qsizetype newlineAt = text.lastIndexOf(u'\n');
        m_column = newlineAt < 0 ? m_column + int(text.size()) : int(text.size() - newlineAt - 1);
        m_lineStart = false;
    }

    bool spacedOperator(const Token &t) const
    {
        static const QSet<QString> ops{QStringLiteral("="), QStringLiteral("<>"), QStringLiteral("!="), QStringLiteral("^="),
                                       QStringLiteral("~="), QStringLiteral("<"), QStringLiteral(">"), QStringLiteral("<="),
                                       QStringLiteral(">="), QStringLiteral("<=>"), QStringLiteral("||"), QStringLiteral(":="),
                                       QStringLiteral("=>")};
        return t.kind == Kind::Operator && ops.contains(t.text);
    }

    bool needsSpace(const Token *p, const Token &t) const
    {
        if (!p)
            return false;
        if (p->kind == Kind::Open || p->kind == Kind::Dot)
            return false;
        if (t.kind == Kind::Close || t.kind == Kind::Comma || t.kind == Kind::Dot || t.kind == Kind::Semicolon)
            return false;
        if (p->kind == Kind::Comma)
            return true;
        if (t.kind == Kind::Open) {
            if (p->kind == Kind::Word && keywordSet().contains(p->upper) && !isFunction(p->upper, m_dialect))
                return true; // IN (, VALUES (, AS (, OVER (
            return t.spaceBefore; // 함수 호출 count(*)는 붙이고, INSERT INTO t (a) 처럼 띄운 것은 그대로
        }
        if (spacedOperator(t) || spacedOperator(*p))
            return true;
        const bool pWord = p->kind == Kind::Word || p->kind == Kind::Number;
        const bool tWord = t.kind == Kind::Word || t.kind == Kind::Number;
        if (pWord && tWord)
            return true; // 붙이면 한 단어가 된다
        return t.spaceBefore;
    }

    // 키워드·함수는 대문자로. 테이블 이름 자리와 schema.name 은 그대로.
    QString display(int k, int end) const
    {
        const Token &t = m_t[k];
        if (t.kind != Kind::Word || !t.text.front().isLetter())
            return t.text;
        const int prev = previousSignificant(k);
        const int next = nextSignificant(k + 1, end);
        if ((prev >= 0 && m_t[prev].kind == Kind::Dot) || (next < end && m_t[next].kind == Kind::Dot))
            return t.text;
        if (prev >= 0 && m_t[prev].kind == Kind::Word) {
            static const QSet<QString> tablePlaces{QStringLiteral("FROM"), QStringLiteral("JOIN"), QStringLiteral("INTO"),
                                                   QStringLiteral("UPDATE"), QStringLiteral("TABLE")};
            if (tablePlaces.contains(m_t[prev].upper) && !keywordSet().contains(t.upper))
                return t.text;
            if (tablePlaces.contains(m_t[prev].upper) && (next >= end || m_t[next].kind != Kind::Open)
                && t.upper != u"LATERAL" && t.upper != u"ONLY" && t.upper != u"SET")
                return t.text; // FROM dual, JOIN user 처럼 키워드와 같은 테이블 이름 (MERGE의 UPDATE SET은 제외)
        }
        if (next < end && m_t[next].kind == Kind::Open && isFunction(t.upper, m_dialect))
            return t.upper;
        if (keywordSet().contains(t.upper))
            return t.upper;
        return t.text;
    }

    void write(int k, int end, int continuation)
    {
        const Token &t = m_t[k];
        if (m_pendingNewline)
            newline(continuation);
        if (t.kind == Kind::LineComment) {
            put(t.text, !m_lineStart);
            m_pendingNewline = true; // 줄 주석 뒤에는 반드시 줄을 바꾼다
            m_prev = &t;
            return;
        }
        put(display(k, end), needsSpace(m_prev, t));
        m_prev = &t;
    }

    ClauseMatch clauseAt(int k, int end, Clause statement, Clause current, bool started) const
    {
        const Token &t = m_t[k];
        if (t.kind != Kind::Word)
            return {};
        const QString &w = t.upper;
        auto match = [&](Clause clause, int words) { return ClauseMatch{clause, words, int(t.text.size())}; };
        auto word = [&](int offset, const char *text) { return isWord(k + offset, end, text); };

        if (!started) {
            if (w == u"SELECT")
                return match(Clause::Select, 1);
            if (w == u"WITH")
                return match(Clause::With, word(1, "RECURSIVE") ? 2 : 1);
            if (w == u"INSERT")
                return match(Clause::Insert, word(1, "INTO") || word(1, "ALL") || word(1, "IGNORE") ? 2 : 1);
            if (w == u"UPDATE")
                return match(Clause::Update, 1);
            if (w == u"DELETE")
                return match(Clause::Delete, 1);
            if (w == u"MERGE")
                return match(Clause::Merge, word(1, "INTO") ? 2 : 1);
            return {};
        }
        if (w == u"SELECT")
            return match(Clause::Select, 1);
        if (w == u"FROM")
            return match(Clause::From, 1);
        if (w == u"WHERE")
            return match(Clause::Where, 1);
        if (w == u"GROUP" && word(1, "BY"))
            return match(Clause::GroupBy, 2);
        if (w == u"ORDER" && word(1, "BY"))
            return match(Clause::OrderBy, 2);
        if (w == u"ORDER" && word(1, "SIBLINGS") && word(2, "BY"))
            return match(Clause::OrderBy, 3);
        if (w == u"HAVING")
            return match(Clause::Having, 1);
        if (w == u"UNION" || w == u"INTERSECT" || w == u"EXCEPT")
            return match(Clause::SetOp, word(1, "ALL") || word(1, "DISTINCT") ? 2 : 1);
        if (w == u"MINUS")
            return match(Clause::SetOp, 1);
        // 조인
        if (w == u"JOIN" || w == u"STRAIGHT_JOIN")
            return match(Clause::Join, 1);
        if (w == u"INNER" && word(1, "JOIN"))
            return match(Clause::Join, 2);
        if ((w == u"LEFT" || w == u"RIGHT" || w == u"FULL") && word(1, "OUTER") && word(2, "JOIN"))
            return match(Clause::Join, 3);
        if ((w == u"LEFT" || w == u"RIGHT" || w == u"FULL") && word(1, "JOIN"))
            return match(Clause::Join, 2);
        if (w == u"CROSS" && (word(1, "JOIN") || word(1, "APPLY")))
            return match(Clause::Join, 2);
        if (w == u"OUTER" && word(1, "APPLY"))
            return match(Clause::Join, 2);
        if (w == u"NATURAL") {
            int words = 1;
            while (k + words < end && m_t[k + words].kind == Kind::Word && m_t[k + words].upper != u"JOIN" && words < 3)
                ++words;
            if (word(words, "JOIN"))
                return match(Clause::Join, words + 1);
        }
        if (w == u"ON" && (current == Clause::Join || (statement == Clause::Merge && current == Clause::Using)))
            return match(Clause::On, 1);
        if (w == u"INTO" && current == Clause::Select)
            return match(Clause::Into, 1);
        if (w == u"VALUES" && (statement == Clause::Insert || statement == Clause::Merge))
            return match(Clause::Values, 1);
        if (w == u"SET" && (statement == Clause::Update || statement == Clause::Merge))
            return match(Clause::Set, 1);
        if (w == u"USING" && statement == Clause::Merge && current == Clause::Merge)
            return match(Clause::Using, 1);
        if (w == u"WHEN" && statement == Clause::Merge)
            return match(Clause::When, 1);
        if (w == u"LIMIT" || w == u"OFFSET" || w == u"FETCH" || w == u"WINDOW" || w == u"RETURNING")
            return match(Clause::Other, 1);
        if (w == u"FOR" && (word(1, "UPDATE") || word(1, "SHARE")))
            return match(Clause::Other, 2);
        if ((w == u"CONNECT" && word(1, "BY")) || (w == u"START" && word(1, "WITH")))
            return match(Clause::Other, 2);
        return {};
    }

    void block(int from, int to, int base)
    {
        Clause statement = Clause::None;
        Clause clause = Clause::None;
        bool started = false;
        int depth = 0;
        int caseDepth = 0;
        bool betweenPending = false;

        for (int k = from; k < to; ++k) {
            const Token &t = m_t[k];
            const int continuation = started ? base + kRiver + 1 : base;

            if (t.kind == Kind::LineComment || t.kind == Kind::BlockComment) {
                write(k, to, continuation);
                continue;
            }

            // 괄호 안의 SELECT·WITH는 부질의: 여는 괄호 바로 뒤를 기준으로 같은 모양으로 정렬한다.
            if (t.kind == Kind::Open) {
                const int inner = nextSignificant(k + 1, to);
                if (inner < to && m_t[inner].kind == Kind::Word && (m_t[inner].upper == u"SELECT" || m_t[inner].upper == u"WITH")) {
                    const int close = matching(k, to);
                    write(k, to, continuation);
                    const int nestedBase = m_column;
                    block(k + 1, close, nestedBase);
                    if (close < to) {
                        if (m_pendingNewline) // 부질의가 줄 주석으로 끝났다: 닫는 괄호는 다음 줄에
                            newline(nestedBase);
                        put(m_t[close].text, false);
                        m_prev = &m_t[close];
                    }
                    k = close;
                    continue;
                }
                ++depth;
                write(k, to, continuation);
                continue;
            }
            if (t.kind == Kind::Close) {
                depth = qMax(0, depth - 1);
                write(k, to, continuation);
                continue;
            }

            if (t.kind == Kind::Word) {
                if (t.upper == u"CASE")
                    ++caseDepth;
                else if (t.upper == u"END" && caseDepth > 0)
                    --caseDepth;
            }

            if (depth == 0 && caseDepth == 0 && t.kind == Kind::Word) {
                const ClauseMatch match = clauseAt(k, to, statement, clause, started);
                if (match.clause != Clause::None) {
                    // DELETE FROM t 는 한 줄에 둔다.
                    const int before = previousSignificant(k);
                    const bool deleteFrom = clause == Clause::Delete && match.clause == Clause::From && before >= from
                                            && m_t[before].upper == u"DELETE";
                    if (started && !deleteFrom)
                        newline(base + qMax(0, kRiver - match.width));
                    else if (m_pendingNewline)
                        newline(base);
                    for (int w = 0; w < match.words; ++w)
                        write(k + w, to, continuation);
                    k += match.words - 1;
                    if (!started)
                        statement = match.clause;
                    clause = match.clause;
                    started = true;
                    betweenPending = false;
                    continue;
                }
                if (t.upper == u"BETWEEN")
                    betweenPending = true;
                const bool logical = t.upper == u"AND" || t.upper == u"OR";
                const bool breaksLogic = clause == Clause::Where || clause == Clause::Having || clause == Clause::On
                                         || clause == Clause::Other;
                if (logical && breaksLogic) {
                    if (t.upper == u"AND" && betweenPending) {
                        betweenPending = false;
                    } else {
                        newline(base + qMax(0, kRiver - int(t.text.size())));
                        write(k, to, continuation);
                        continue;
                    }
                }
            }

            if (t.kind == Kind::Comma && depth == 0 && caseDepth == 0) {
                const bool listClause = clause == Clause::Select || clause == Clause::From || clause == Clause::GroupBy
                                        || clause == Clause::OrderBy || clause == Clause::Set || clause == Clause::With
                                        || clause == Clause::Into;
                if (listClause) {
                    newline(base + kRiver - 1);
                    put(t.text, false);
                    m_prev = &t;
                    continue;
                }
            }
            write(k, to, continuation);
        }
    }

    const QList<Token> &m_t;
    SqlDialect m_dialect;
    QString m_out;
    int m_column = 0;
    bool m_lineStart = true;
    bool m_pendingNewline = false;
    const Token *m_prev = nullptr;
};

bool formattable(const QList<Token> &tokens)
{
    for (int k = 0; k < tokens.size(); ++k) {
        const Token &t = tokens[k];
        if (t.kind == Kind::LineComment || t.kind == Kind::BlockComment)
            continue;
        if (t.kind == Kind::Open)
            continue; // (SELECT ...) UNION (SELECT ...)
        if (t.kind != Kind::Word)
            return false;
        static const QSet<QString> starts{QStringLiteral("SELECT"), QStringLiteral("WITH"), QStringLiteral("INSERT"),
                                          QStringLiteral("UPDATE"), QStringLiteral("DELETE"), QStringLiteral("MERGE")};
        return starts.contains(t.upper);
    }
    return false;
}

} // namespace

bool SqlFormatter::canFormat(const QString &sql, SqlDialect dialect)
{
    const QList<Token> tokens = tokenize(sql, dialect);
    return formattable(tokens) || createShape(tokens).object != CreateShape::Object::None;
}

QString SqlFormatter::formatStatement(const QString &sql, SqlDialect dialect, int firstColumn)
{
    const QList<Token> tokens = tokenize(sql, dialect);
    // 맨 앞의 들여쓰기는 호출한 쪽에 이미 있으므로 결과의 첫 줄에는 넣지 않는다.
    if (formattable(tokens)) {
        Formatter formatter(tokens, dialect, firstColumn);
        return formatter.run();
    }
    const CreateShape shape = createShape(tokens);
    if (shape.object != CreateShape::Object::None) {
        Formatter formatter(tokens, dialect, firstColumn);
        return formatter.runCreate(shape);
    }
    return sql;
}

QString SqlFormatter::format(const QString &script, SqlDialect dialect, int firstColumn)
{
    const QList<SqlStatement> statements = SqlSplitter::split(script, dialect);
    QString out;
    int last = 0;
    for (const SqlStatement &statement : statements) {
        const QString between = script.mid(last, statement.start - last);
        out += between;
        // 문장이 시작하는 줄의 들여쓰기 (스크립트 맨 앞이면 호출한 쪽이 알려 준 값)
        int column = firstColumn;
        if (statement.start > 0 || !out.isEmpty()) {
            const qsizetype lineStart = out.lastIndexOf(u'\n') + 1;
            column = int(out.size() - lineStart) + (lineStart == 0 ? firstColumn : 0);
        }
        out += formatStatement(script.mid(statement.start, statement.end - statement.start), dialect, column);
        last = statement.end;
    }
    out += script.mid(last);
    return out;
}
