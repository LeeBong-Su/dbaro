#include "SqlSafety.h"

#include <QList>
#include <QSet>

namespace {

struct Word
{
    QString text;  // 대문자
    int depth = 0; // 괄호 깊이
};

// 주석·문자열·인용 식별자를 건너뛰며 단어와 괄호 깊이를 모은다.
QList<Word> words(const QString &sql)
{
    QList<Word> result;
    const int n = sql.size();
    int depth = 0;
    int i = 0;
    while (i < n) {
        const QChar c = sql[i];
        const QChar next = i + 1 < n ? sql[i + 1] : QChar();
        if (c == u'-' && next == u'-') {
            const int end = sql.indexOf(u'\n', i);
            i = end < 0 ? n : end;
        } else if (c == u'/' && next == u'*') {
            const int end = sql.indexOf(QStringLiteral("*/"), i + 2);
            i = end < 0 ? n : end + 2;
        } else if (c == u'\'' || c == u'"' || c == u'`') {
            int j = i + 1;
            while (j < n) {
                if (sql[j] == c) {
                    if (j + 1 < n && sql[j + 1] == c) {
                        j += 2;
                        continue;
                    }
                    break;
                }
                ++j;
            }
            i = j + 1;
        } else if (c == u'(') {
            ++depth;
            ++i;
        } else if (c == u')') {
            depth = qMax(0, depth - 1);
            ++i;
        } else if (c.isLetter() || c == u'_') {
            int j = i + 1;
            while (j < n && (sql[j].isLetterOrNumber() || sql[j] == u'_' || sql[j] == u'$' || sql[j] == u'#'))
                ++j;
            result.append({sql.mid(i, j - i).toUpper(), depth});
            i = j;
        } else {
            ++i;
        }
    }
    return result;
}

QString leadingKeywordOf(const QList<Word> &list)
{
    if (list.isEmpty())
        return {};
    if (list.first().text != u"WITH")
        return list.first().text;
    // WITH a AS (...), b AS (...) <본문>: 괄호 밖에서 AS 다음이 아닌 첫 키워드
    static const QSet<QString> bodies{QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
                                      QStringLiteral("DELETE"), QStringLiteral("MERGE")};
    for (int k = 1; k < list.size(); ++k) {
        if (list[k].depth == 0 && bodies.contains(list[k].text))
            return list[k].text;
    }
    return list.first().text;
}

} // namespace

QString SqlSafety::leadingKeyword(const QString &sql)
{
    return leadingKeywordOf(words(sql));
}

bool SqlSafety::mayModify(const QString &sql)
{
    static const QSet<QString> modifying{
        QStringLiteral("INSERT"),   QStringLiteral("UPDATE"),  QStringLiteral("DELETE"), QStringLiteral("MERGE"),
        QStringLiteral("UPSERT"),   QStringLiteral("REPLACE"), QStringLiteral("CREATE"), QStringLiteral("ALTER"),
        QStringLiteral("DROP"),     QStringLiteral("TRUNCATE"), QStringLiteral("RENAME"), QStringLiteral("GRANT"),
        QStringLiteral("REVOKE"),   QStringLiteral("COMMENT"), QStringLiteral("BEGIN"),  QStringLiteral("DECLARE"),
        QStringLiteral("CALL"),     QStringLiteral("EXEC"),    QStringLiteral("EXECUTE"), QStringLiteral("DO"),
        QStringLiteral("LOCK"),     QStringLiteral("LOAD"),    QStringLiteral("COPY"),   QStringLiteral("VACUUM"),
    };
    return modifying.contains(leadingKeyword(sql));
}

bool SqlSafety::hasWriteKeyword(const QString &sql)
{
    static const QSet<QString> writes{
        QStringLiteral("INSERT"), QStringLiteral("UPDATE"),   QStringLiteral("DELETE"), QStringLiteral("MERGE"),
        QStringLiteral("UPSERT"), QStringLiteral("INTO"),     QStringLiteral("CREATE"), QStringLiteral("ALTER"),
        QStringLiteral("DROP"),   QStringLiteral("TRUNCATE"), QStringLiteral("GRANT"),  QStringLiteral("REVOKE"),
    };
    for (const Word &word : words(sql)) {
        if (writes.contains(word.text))
            return true;
    }
    return false;
}

bool SqlSafety::isDml(const QString &sql)
{
    static const QSet<QString> dml{QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
                                   QStringLiteral("MERGE"), QStringLiteral("UPSERT"), QStringLiteral("REPLACE")};
    return dml.contains(leadingKeyword(sql));
}

bool SqlSafety::locksRows(const QString &sql)
{
    const QList<Word> list = words(sql);
    if (leadingKeywordOf(list) != u"SELECT")
        return false;
    // 괄호 밖에서만 본다 (PIVOT (... FOR 컬럼 IN ...)의 FOR는 괄호 안)
    for (int k = 0; k + 1 < list.size(); ++k) {
        if (list[k].depth != 0 || list[k + 1].depth != 0)
            continue;
        const QString &w = list[k].text;
        const QString &next = list[k + 1].text;
        if (w == u"FOR" && (next == u"UPDATE" || next == u"SHARE" || next == u"NO" || next == u"KEY"))
            return true;
        if (w == u"LOCK" && next == u"IN")
            return true;
    }
    return false;
}

SqlSafety::TransactionEffect SqlSafety::transactionEffect(const QString &sql, SqlDialect dialect, bool succeeded)
{
    if (dialect != SqlDialect::MySql && dialect != SqlDialect::PostgreSql)
        return TransactionEffect::None;
    const bool postgres = dialect == SqlDialect::PostgreSql;
    const QList<Word> list = words(sql);
    if (list.isEmpty())
        return TransactionEffect::None;
    if (!succeeded) // PostgreSQL: 실패한 트랜잭션은 ROLLBACK할 때까지 열려 있다
        return postgres ? TransactionEffect::Opens : TransactionEffect::None;
    const QString keyword = leadingKeywordOf(list);
    auto at = [&list](int k) { return k < list.size() ? list[k].text : QString(); };
    if (keyword == u"COMMIT" || (postgres && (keyword == u"END" || keyword == u"ABORT")))
        return TransactionEffect::Ends;
    if (keyword == u"ROLLBACK") // ROLLBACK [WORK] TO SAVEPOINT는 트랜잭션을 끝내지 않는다
        return at(1) == u"TO" || (at(1) == u"WORK" && at(2) == u"TO") ? TransactionEffect::Opens : TransactionEffect::Ends;
    if (postgres)
        return TransactionEffect::Opens; // 드라이버가 첫 문장 앞에 BEGIN을 보낸다
    // MySQL·MariaDB
    static const QSet<QString> noTables{QStringLiteral("USE"), QStringLiteral("SHOW"), QStringLiteral("DESC"),
                                        QStringLiteral("DESCRIBE"), QStringLiteral("HELP")};
    if (noTables.contains(keyword))
        return TransactionEffect::None;
    // 스스로 커밋하는 문장 (임시 테이블 만들기·지우기는 커밋하지 않는다)
    static const QSet<QString> implicitCommit{QStringLiteral("CREATE"), QStringLiteral("ALTER"), QStringLiteral("DROP"),
                                              QStringLiteral("TRUNCATE"), QStringLiteral("RENAME"), QStringLiteral("GRANT"),
                                              QStringLiteral("REVOKE"), QStringLiteral("UNLOCK")};
    if (implicitCommit.contains(keyword))
        return at(1) == u"TEMPORARY" ? TransactionEffect::None : TransactionEffect::Ends;
    if (keyword == u"SELECT" || keyword == u"SET" || keyword == u"DO") {
        // 테이블을 읽지 않는 SELECT·SET·DO (SELECT 1, SELECT NOW(), FROM DUAL, SET @a = 1)는 잠금을 쥐지 않는다
        bool table = false;
        for (int k = 0; k < list.size() && !table; ++k)
            table = list[k].text == u"FROM" && at(k + 1) != u"DUAL";
        if (!table)
            return TransactionEffect::None;
    }
    return TransactionEffect::Opens;
}

bool SqlSafety::isUnfilteredUpdateOrDelete(const QString &sql)
{
    const QList<Word> list = words(sql);
    const QString keyword = leadingKeywordOf(list);
    if (keyword != u"UPDATE" && keyword != u"DELETE")
        return false;
    for (const Word &word : list) {
        if (word.depth == 0 && word.text == u"WHERE")
            return false;
    }
    return true;
}

bool SqlSafety::isDestructiveDdl(const QString &sql)
{
    const QString keyword = leadingKeyword(sql);
    return keyword == u"DROP" || keyword == u"TRUNCATE";
}
