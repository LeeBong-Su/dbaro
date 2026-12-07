#include "SqlLexer.h"

namespace {

bool isWordStart(QChar c)
{
    return c.isLetter() || c == u'_';
}

bool isWordChar(QChar c)
{
    return c.isLetterOrNumber() || c == u'_' || c == u'$' || c == u'#';
}

QChar closingDelimiter(QChar open)
{
    switch (open.unicode()) {
    case u'[': return u']';
    case u'(': return u')';
    case u'{': return u'}';
    case u'<': return u'>';
    default: return open;
    }
}

// '...' 문자열 (i는 여는 따옴표). backslash면 \' 도 문자열 안. 닫는 따옴표 다음 위치를 돌려준다
int scanString(const QString &s, int i, bool backslash, bool *closed)
{
    const int n = int(s.size());
    const QChar quote = s.at(i);
    ++i;
    *closed = false;
    while (i < n) {
        const QChar c = s.at(i);
        if (backslash && c == u'\\') {
            i += 2;
            continue;
        }
        if (c == quote) {
            if (i + 1 < n && s.at(i + 1) == quote) {
                i += 2;
                continue;
            }
            *closed = true;
            return i + 1;
        }
        ++i;
    }
    return n;
}

} // namespace

QList<SqlToken> SqlLexer::tokenize(const QString &s, SqlDialect dialect)
{
    QList<SqlToken> tokens;
    const int n = int(s.size());
    const bool mysql = dialect == SqlDialect::MySql;
    int i = 0;
    while (i < n) {
        const QChar c = s.at(i);
        if (c.isSpace()) {
            ++i;
            continue;
        }
        SqlToken t;
        t.start = i;
        const QChar next = i + 1 < n ? s.at(i + 1) : QChar();
        if ((c == u'-' && next == u'-') || (c == u'#' && mysql)) {
            t.type = SqlToken::Comment;
            const int stop = int(s.indexOf(u'\n', i));
            i = stop < 0 ? n : stop;
            t.closed = false; // 줄 끝까지는 주석이다
        } else if (c == u'/' && next == u'*') {
            t.type = SqlToken::Comment;
            const int stop = int(s.indexOf(QStringLiteral("*/"), i + 2));
            t.closed = stop >= 0;
            i = stop < 0 ? n : stop + 2;
        } else if (dialect == SqlDialect::Oracle && (c == u'q' || c == u'Q' || ((c == u'n' || c == u'N') && (next == u'q' || next == u'Q')))
                   && i + (c == u'n' || c == u'N' ? 3 : 2) < n
                   && s.at(i + (c == u'n' || c == u'N' ? 2 : 1)) == u'\'') {
            // q'[...]' : 여는 글자에 짝이 맞는 글자 + ' 로 닫는다
            const int open = i + (c == u'n' || c == u'N' ? 3 : 2);
            const QChar closer = closingDelimiter(s.at(open));
            t.type = SqlToken::String;
            t.closed = false;
            i = n;
            for (int j = open + 1; j + 1 < n; ++j) {
                if (s.at(j) == closer && s.at(j + 1) == u'\'') {
                    i = j + 2;
                    t.closed = true;
                    break;
                }
            }
        } else if (dialect == SqlDialect::PostgreSql && (c == u'e' || c == u'E') && next == u'\'') {
            t.type = SqlToken::String;
            i = scanString(s, i + 1, true, &t.closed);
        } else if (c == u'\'' || (c == u'"' && mysql)) {
            t.type = SqlToken::String;
            i = scanString(s, i, mysql, &t.closed);
        } else if (c == u'$' && dialect == SqlDialect::PostgreSql && (next == u'$' || isWordStart(next))) {
            // $$ 본문 $$ 또는 $tag$ 본문 $tag$. $ 다음이 이름인데 $로 닫히지 않으면 그냥 글자
            int j = i + 1;
            while (j < n && (s.at(j).isLetterOrNumber() || s.at(j) == u'_'))
                ++j;
            if (j < n && s.at(j) == u'$') {
                const QString tag = s.mid(i, j - i + 1);
                const int stop = int(s.indexOf(tag, j + 1));
                t.type = SqlToken::String;
                t.closed = stop >= 0;
                i = stop < 0 ? n : stop + int(tag.size());
            } else {
                t.type = SqlToken::Punct;
                t.value = c;
                ++i;
            }
        } else if (c == u'"' || (c == u'`' && mysql)) {
            t.type = SqlToken::Quoted;
            t.closed = false;
            ++i;
            while (i < n) {
                if (s.at(i) == c) {
                    if (i + 1 < n && s.at(i + 1) == c) {
                        t.value += c;
                        i += 2;
                        continue;
                    }
                    ++i;
                    t.closed = true;
                    break;
                }
                t.value += s.at(i++);
            }
        } else if (isWordStart(c)) {
            t.type = SqlToken::Word;
            while (i < n && isWordChar(s.at(i)))
                ++i;
            t.value = s.mid(t.start, i - t.start);
        } else if (c.isDigit()) {
            t.type = SqlToken::Number;
            while (i < n && (s.at(i).isLetterOrNumber() || s.at(i) == u'.'))
                ++i;
        } else {
            t.type = SqlToken::Punct;
            t.value = c;
            ++i;
        }
        t.end = i;
        tokens.append(t);
    }
    return tokens;
}
