#include "SensitiveData.h"

#include "SqlLexer.h"

#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <functional>
#include <optional>

namespace {

const auto kMasked = QStringLiteral("[masked]");

bool isAscii(const QString &text)
{
    return std::all_of(text.cbegin(), text.cend(), [](QChar c) { return c.unicode() < 128; });
}

// CUST_TEL_NO1 → CUST, TEL, NO / telNo → TEL, NO. 끝의 번호는 뺀다 (TEL1, ADDR2)
QStringList words(const QString &name)
{
    QStringList list;
    QString word;
    auto flush = [&] {
        while (!word.isEmpty() && word.back().isDigit())
            word.chop(1);
        if (!word.isEmpty())
            list << word.toUpper();
        word.clear();
    };
    for (qsizetype i = 0; i < name.size(); ++i) {
        const QChar c = name.at(i);
        if (!c.isLetterOrNumber()) {
            flush();
            continue;
        }
        const bool camel = c.isUpper() && i > 0 && name.at(i - 1).isLower();
        if (camel)
            flush();
        word += c;
    }
    flush();
    return list;
}

// 뒤에 붙으면 값이 개인 정보가 아닌 낱말 (EMAIL_YN, PHONE_CNT, PWD_CHG_DT)
bool isHarmlessSuffix(const QString &word)
{
    static const QSet<QString> suffixes{
        QStringLiteral("YN"),     QStringLiteral("FLAG"),   QStringLiteral("FLG"),  QStringLiteral("CNT"),    QStringLiteral("COUNT"),
        QStringLiteral("TYPE"),   QStringLiteral("TP"),     QStringLiteral("CD"),   QStringLiteral("CODE"),   QStringLiteral("KIND"),
        QStringLiteral("GB"),     QStringLiteral("DIV"),    QStringLiteral("STATUS"), QStringLiteral("STAT"), QStringLiteral("DT"),
        QStringLiteral("DATE"),   QStringLiteral("DTTM"),   QStringLiteral("TIME"), QStringLiteral("AT"),     QStringLiteral("LEN"),
        QStringLiteral("LENGTH"), QStringLiteral("VERIFIED"), QStringLiteral("ENABLED"), QStringLiteral("EXPIRED"),
    };
    return suffixes.contains(word);
}

// 값이 아니라 수가 나오는 함수
bool isHarmlessFunction(const QString &name)
{
    static const QSet<QString> functions{
        QStringLiteral("COUNT"), QStringLiteral("APPROX_COUNT_DISTINCT"), QStringLiteral("LENGTH"), QStringLiteral("LENGTHB"),
        QStringLiteral("LEN"),   QStringLiteral("CHAR_LENGTH"),           QStringLiteral("CHARACTER_LENGTH"), QStringLiteral("OCTET_LENGTH"),
    };
    return functions.contains(name);
}

struct Item
{
    int start = 0; // 토큰 위치 [start, end)
    int end = 0;
    QString name;         // 결과 이름: 별칭, 컬럼 이름, 함수 이름
    bool explicitName = false; // 별칭이거나 컬럼 그대로
    bool star = false;
};

struct Select
{
    int paren = -1; // 이 SELECT를 감싼 여는 괄호의 토큰 위치 (-1이면 바깥)
    QList<Item> items;
};

bool isKeyword(const SqlToken &token, QLatin1String word)
{
    return token.type == SqlToken::Word && token.value.compare(word, Qt::CaseInsensitive) == 0;
}

class Tracer
{
public:
    using Matcher = std::function<bool(const QString &)>;

    Tracer(const QString &sql, SqlDialect dialect, Matcher matcher)
        : m_matcher(std::move(matcher))
    {
        for (const SqlToken &token : SqlLexer::tokenize(sql, dialect)) {
            if (token.type != SqlToken::Comment)
                m_tokens.append(token);
        }
        pairParens();
        findSelects();
        // 별칭이 다른 조회로 넘어가므로 더 늘지 않을 때까지
        for (bool changed = true; changed;) {
            changed = false;
            for (const Select &select : std::as_const(m_selects)) {
                const Select &first = *std::find_if(m_selects.cbegin(), m_selects.cend(), [&](const Select &s) { return s.paren == select.paren; });
                for (qsizetype i = 0; i < select.items.size(); ++i) {
                    if (!sensitive(select.items.at(i)))
                        continue;
                    // UNION: 결과 이름은 첫 조회의 것
                    for (const QString &name : {select.items.at(i).name, first.items.value(i).name}) {
                        if (!name.isEmpty() && !m_tainted.contains(name.toUpper())) {
                            m_tainted.insert(name.toUpper());
                            changed = true;
                        }
                    }
                }
            }
            changed = taintColumnLists() || changed;
        }
    }

    bool isTainted(const QString &name) const { return m_tainted.contains(name.toUpper()); }

    // 결과 컬럼 하나. 자리로 짝지을 수 있으면(바깥 SELECT에 *가 없고 수가 같다) 그 식으로, 아니면 없음
    std::optional<bool> outer(int column, int count) const
    {
        std::optional<bool> result;
        for (const Select &select : m_selects) {
            if (select.paren != -1)
                continue;
            const bool star = std::any_of(select.items.cbegin(), select.items.cend(), [](const Item &item) { return item.star; });
            if (star || select.items.size() != count)
                return {};
            const Item &item = select.items.at(column);
            result = result.value_or(false) || sensitive(item) || (item.explicitName && (m_matcher(item.name) || isTainted(item.name)));
        }
        return result;
    }

    // 토큰 [start, end)의 값에 가려야 할 이름이 쓰였는지
    bool sensitive(const Item &item) const
    {
        struct Case
        {
            bool skipping;
            int depth;
        };
        QList<Case> cases;
        for (int i = item.start; i < item.end; ++i) {
            const SqlToken &token = m_tokens.at(i);
            if (isKeyword(token, QLatin1String("CASE"))) {
                cases.append({true, 0}); // 단순 CASE의 비교 대상도 조건이다
                continue;
            }
            if (!cases.isEmpty()) {
                if (isKeyword(token, QLatin1String("WHEN"))) {
                    cases.last().skipping = true;
                    continue;
                }
                if (isKeyword(token, QLatin1String("THEN")) || isKeyword(token, QLatin1String("ELSE"))) {
                    cases.last().skipping = false;
                    continue;
                }
                if (isKeyword(token, QLatin1String("END"))) {
                    cases.removeLast();
                    continue;
                }
                if (std::any_of(cases.cbegin(), cases.cend(), [](const Case &c) { return c.skipping; }))
                    continue;
            }
            if (!token.isName())
                continue;
            const bool call = i + 1 < item.end && m_tokens.at(i + 1).is(u'(');
            if (call) {
                if (token.type == SqlToken::Word && isHarmlessFunction(token.value.toUpper()))
                    i = qMin(m_close.value(i + 1, i + 1), item.end - 1);
                continue;
            }
            // 식 안의 하위 조회는 SELECT 목록만: FROM부터 그 괄호 끝까지는 값이 나오지 않는다
            if (isKeyword(token, QLatin1String("FROM"))) {
                const int open = m_enclosing.at(i);
                if (open >= item.start && open + 1 < m_tokens.size()
                    && (isKeyword(m_tokens.at(open + 1), QLatin1String("SELECT")) || isKeyword(m_tokens.at(open + 1), QLatin1String("WITH")))) {
                    i = qMin(m_close.value(open, item.end) - 1, item.end - 1);
                }
                continue;
            }
            if (i + 1 < item.end && m_tokens.at(i + 1).is(u'.'))
                continue; // 테이블 별칭·스키마 (addr.city의 addr)
            if (m_matcher(token.value) || isTainted(token.value))
                return true;
        }
        return false;
    }

private:
    void pairParens()
    {
        QList<int> open;
        for (int i = 0; i < m_tokens.size(); ++i) {
            m_enclosing.append(open.isEmpty() ? -1 : open.last());
            if (m_tokens.at(i).is(u'(')) {
                open.append(i);
            } else if (m_tokens.at(i).is(u')') && !open.isEmpty()) {
                m_close.insert(open.takeLast(), i);
            }
        }
    }

    void findSelects()
    {
        for (int i = 0; i < m_tokens.size(); ++i) {
            if (!isKeyword(m_tokens.at(i), QLatin1String("SELECT")))
                continue;
            Select select;
            select.paren = m_enclosing.at(i);
            int start = i + 1;
            if (start < m_tokens.size() && (isKeyword(m_tokens.at(start), QLatin1String("DISTINCT")) || isKeyword(m_tokens.at(start), QLatin1String("ALL"))
                                            || isKeyword(m_tokens.at(start), QLatin1String("UNIQUE"))))
                ++start;
            int at = start;
            for (; at < m_tokens.size(); ++at) {
                if (m_enclosing.at(at) != select.paren)
                    continue; // 더 깊은 괄호 안
                const SqlToken &token = m_tokens.at(at);
                if (token.is(u',')) {
                    addItem(&select, start, at);
                    start = at + 1;
                } else if (isEndOfList(at)) {
                    break;
                }
            }
            addItem(&select, start, qMin(at, int(m_tokens.size())));
            m_selects.append(select);
        }
    }

    bool isEndOfList(int at) const
    {
        const SqlToken &token = m_tokens.at(at);
        if (token.is(u')') || token.is(u';'))
            return true;
        static const QSet<QString> ends{QStringLiteral("FROM"), QStringLiteral("INTO"),  QStringLiteral("WHERE"),     QStringLiteral("UNION"),
                                        QStringLiteral("MINUS"), QStringLiteral("EXCEPT"), QStringLiteral("INTERSECT"), QStringLiteral("ORDER"),
                                        QStringLiteral("LIMIT"), QStringLiteral("FETCH"), QStringLiteral("OFFSET"),    QStringLiteral("BULK")};
        return token.type == SqlToken::Word && ends.contains(token.value.toUpper());
    }

    void addItem(Select *select, int start, int end)
    {
        if (start >= end)
            return;
        Item item;
        item.start = start;
        item.end = end;
        const SqlToken &last = m_tokens.at(end - 1);
        if (last.is(u'*')) {
            item.star = true;
        } else if (last.isName() || last.type == SqlToken::String) {
            // 마지막 이름: 별칭(expr AS a, expr a)이거나 컬럼(a.b)이다. END는 CASE의 끝
            const bool end_ = isKeyword(last, QLatin1String("END"));
            const bool afterOperator = end - 2 >= start && m_tokens.at(end - 2).type == SqlToken::Punct && !m_tokens.at(end - 2).is(u')')
                                       && !m_tokens.at(end - 2).is(u'.') && !m_tokens.at(end - 2).is(u']');
            if (!end_ && !afterOperator && (last.isName() || end - 1 > start)) {
                item.name = last.value;
                item.explicitName = true;
                const bool alias = end - 2 >= start && !m_tokens.at(end - 2).is(u'.');
                if (alias)
                    item.end = end - 1 - (isKeyword(m_tokens.at(end - 2), QLatin1String("AS")) ? 1 : 0);
            }
        }
        if (item.name.isEmpty() && !item.star && m_tokens.at(start).isName())
            item.name = m_tokens.at(start).value; // PostgreSQL: 별칭 없는 식의 이름은 함수 이름 (substr, case)
        select->items.append(item);
    }

    // WITH t (a, b) AS (SELECT ...), (SELECT ...) t (a, b): 그 조회에서 가릴 자리의 이름
    bool taintColumnLists()
    {
        bool changed = false;
        auto apply = [&](int listOpen, int queryOpen) {
            const auto query = std::find_if(m_selects.cbegin(), m_selects.cend(), [&](const Select &s) { return s.paren == queryOpen; });
            if (query == m_selects.cend())
                return;
            QStringList names;
            for (int i = listOpen + 1; i < m_close.value(listOpen, 0); ++i) {
                const SqlToken &token = m_tokens.at(i);
                if (token.isName())
                    names << token.value;
                else if (!token.is(u','))
                    return; // 컬럼 목록이 아니다
            }
            const bool star = std::any_of(query->items.cbegin(), query->items.cend(), [](const Item &item) { return item.star; });
            for (qsizetype i = 0; i < names.size(); ++i) {
                // *가 섞여 자리를 모르면 하나라도 가릴 것이 있을 때 모두
                const bool hide = star || names.size() != query->items.size()
                                      ? true
                                      : sensitive(query->items.at(i)) || isTainted(query->items.at(i).name) || m_matcher(query->items.at(i).name);
                if (hide && !m_tainted.contains(names.at(i).toUpper())) {
                    m_tainted.insert(names.at(i).toUpper());
                    changed = true;
                }
            }
        };
        for (int i = 0; i + 1 < m_tokens.size(); ++i) {
            if (!m_tokens.at(i).is(u'(') || !m_close.contains(i))
                continue;
            const int close = m_close.value(i);
            // t ( a, b ) AS [NOT MATERIALIZED] (
            if (close + 2 < m_tokens.size() && i > 0 && m_tokens.at(i - 1).isName() && isKeyword(m_tokens.at(close + 1), QLatin1String("AS"))) {
                int query = close + 2;
                while (query < m_tokens.size() && (isKeyword(m_tokens.at(query), QLatin1String("NOT")) || isKeyword(m_tokens.at(query), QLatin1String("MATERIALIZED"))))
                    ++query;
                if (query < m_tokens.size() && m_tokens.at(query).is(u'('))
                    apply(i, query);
            }
            // ( SELECT ... ) [AS] t ( a, b )
            if (i + 1 < m_tokens.size() && (isKeyword(m_tokens.at(i + 1), QLatin1String("SELECT")) || isKeyword(m_tokens.at(i + 1), QLatin1String("WITH")))) {
                int name = close + 1;
                if (name < m_tokens.size() && isKeyword(m_tokens.at(name), QLatin1String("AS")))
                    ++name;
                if (name + 1 < m_tokens.size() && m_tokens.at(name).isName() && m_tokens.at(name + 1).is(u'('))
                    apply(name + 1, i);
            }
        }
        return changed;
    }

    Matcher m_matcher;
    QList<SqlToken> m_tokens;
    QList<int> m_enclosing;  // 토큰마다 그것을 감싼 여는 괄호의 위치
    QHash<int, int> m_close; // 여는 괄호 → 닫는 괄호
    QList<Select> m_selects; // 나온 순서대로
    QSet<QString> m_tainted; // 가릴 값을 담은 별칭 (대문자)
};

} // namespace

QStringList SensitiveData::defaultPatterns()
{
    return {
        // 주민등록번호 등 신분 번호
        QStringLiteral("JUMIN"), QStringLiteral("JUMIN_NO"), QStringLiteral("JUMIN_NUM"), QStringLiteral("RRN"), QStringLiteral("SSN"),
        QStringLiteral("RESIDENT_NO"), QStringLiteral("RESIDENT_REG_NO"), QStringLiteral("PASSPORT"), QStringLiteral("PASSPORT_NO"),
        QStringLiteral("DRIVER_LICENSE"), QStringLiteral("주민번호"), QStringLiteral("주민등록번호"), QStringLiteral("여권번호"),
        // 전화
        QStringLiteral("TEL"), QStringLiteral("TEL_NO"), QStringLiteral("PHONE"), QStringLiteral("PHONE_NO"), QStringLiteral("PHONE_NUMBER"),
        QStringLiteral("MOBILE"), QStringLiteral("CELLPHONE"), QStringLiteral("CELL_NO"), QStringLiteral("HP"), QStringLiteral("HP_NO"),
        QStringLiteral("전화번호"), QStringLiteral("휴대폰"), QStringLiteral("휴대전화"), QStringLiteral("핸드폰"),
        // 이메일
        QStringLiteral("EMAIL"), QStringLiteral("E_MAIL"), QStringLiteral("MAIL_ADDR"), QStringLiteral("이메일"),
        // 주소, 생일
        QStringLiteral("ADDR"), QStringLiteral("ADDRESS"), QStringLiteral("!IP_ADDR"), QStringLiteral("!IP_ADDRESS"), QStringLiteral("!MAC_ADDR"),
        QStringLiteral("!MAC_ADDRESS"), QStringLiteral("BIRTH"), QStringLiteral("BIRTH_DT"), QStringLiteral("BIRTH_DATE"), QStringLiteral("BIRTHDAY"),
        QStringLiteral("BIRTHDATE"), QStringLiteral("주소"), QStringLiteral("생년월일"),
        // 카드·계좌
        QStringLiteral("CARD_NO"), QStringLiteral("CARD_NUM"), QStringLiteral("CARD_NUMBER"), QStringLiteral("CVC"), QStringLiteral("CVV"),
        QStringLiteral("ACCT_NO"), QStringLiteral("ACCOUNT_NO"), QStringLiteral("ACCOUNT_NUMBER"), QStringLiteral("BANK_ACCOUNT"), QStringLiteral("IBAN"),
        QStringLiteral("카드번호"), QStringLiteral("계좌번호"),
        // 비밀번호·키
        QStringLiteral("PASSWORD"), QStringLiteral("PASSWD"), QStringLiteral("PWD"), QStringLiteral("SECRET"), QStringLiteral("TOKEN"),
        QStringLiteral("API_KEY"), QStringLiteral("PIN_NO"), QStringLiteral("비밀번호"),
    };
}

SensitiveData::SensitiveData(const QStringList &patterns)
{
    for (const QString &line : patterns) {
        QString text = line.trimmed();
        const bool exception = text.startsWith(u'!');
        if (exception)
            text = text.mid(1).trimmed();
        if (text.isEmpty())
            continue;
        Pattern pattern;
        if (text.contains(u'*')) {
            pattern.wildcard = true;
            pattern.text = text;
        } else if (!isAscii(text)) {
            pattern.contains = true;
            pattern.text = text;
        } else {
            pattern.text = words(text).join(QString());
            if (pattern.text.isEmpty())
                continue;
        }
        (exception ? m_exceptions : m_patterns).append(pattern);
    }
}

bool SensitiveData::matches(const QList<Pattern> &patterns, const QString &name, bool allowSuffix)
{
    const QStringList parts = words(name);
    for (const Pattern &pattern : patterns) {
        if (pattern.wildcard) {
            if (QRegularExpression(QRegularExpression::wildcardToRegularExpression(pattern.text), QRegularExpression::CaseInsensitiveOption).match(name).hasMatch())
                return true;
        } else if (pattern.contains) {
            if (name.contains(pattern.text, Qt::CaseInsensitive))
                return true;
        } else {
            for (qsizetype from = 0; from < parts.size(); ++from) {
                QString joined;
                for (qsizetype to = from; to < parts.size() && joined.size() < pattern.text.size(); ++to) {
                    joined += parts.at(to);
                    if (joined == pattern.text && (allowSuffix || to == parts.size() - 1 || !isHarmlessSuffix(parts.last())))
                        return true;
                }
            }
        }
    }
    return false;
}

bool SensitiveData::matchesColumn(const QString &name) const
{
    return matches(m_patterns, name, false) && !matches(m_exceptions, name, true);
}

QList<bool> SensitiveData::columns(const QString &sql, const QStringList &resultColumns, SqlDialect dialect) const
{
    const Tracer tracer(sql, dialect, [this](const QString &name) { return matchesColumn(name); });
    QList<bool> hidden;
    for (int i = 0; i < resultColumns.size(); ++i) {
        const QString &name = resultColumns.at(i);
        if (const std::optional<bool> byPosition = tracer.outer(i, int(resultColumns.size()))) {
            hidden << *byPosition;
        } else if (name.contains(u'(')) { // 식이 그대로 이름이 된 컬럼 (Oracle, MySQL): 식으로 본다
            const Tracer expression(QStringLiteral("SELECT %1 FROM x").arg(name), dialect, [this](const QString &n) { return matchesColumn(n); });
            hidden << expression.outer(0, 1).value_or(matchesColumn(name));
        } else {
            hidden << (matchesColumn(name) || tracer.isTainted(name));
        }
    }
    return hidden;
}

bool SensitiveData::isResidentNumber(const QString &digits)
{
    if (digits.size() != 13 || !std::all_of(digits.cbegin(), digits.cend(), [](QChar c) { return c >= u'0' && c <= u'9'; }))
        return false;
    const int kind = digits.at(6).digitValue(); // 1·2·5·6: 1900년대, 3·4·7·8: 2000년대
    if (kind < 1 || kind > 8)
        return false;
    const int century = kind == 1 || kind == 2 || kind == 5 || kind == 6 ? 1900 : 2000;
    if (!QDate::isValid(century + digits.left(2).toInt(), digits.mid(2, 2).toInt(), digits.mid(4, 2).toInt()))
        return false;
    static constexpr int weights[]{2, 3, 4, 5, 6, 7, 8, 9, 2, 3, 4, 5};
    int sum = 0;
    for (int i = 0; i < 12; ++i)
        sum += digits.at(i).digitValue() * weights[i];
    return (11 - sum % 11) % 10 == digits.at(12).digitValue();
}

bool SensitiveData::isCardNumber(const QString &digits)
{
    if (digits.size() != 16 || !QStringLiteral("34569").contains(digits.at(0)))
        return false;
    int sum = 0;
    for (int i = 0; i < 16; ++i) {
        int d = digits.at(i).digitValue();
        if (d < 0)
            return false;
        if (i % 2 == 0)
            d = d * 2 > 9 ? d * 2 - 9 : d * 2;
        sum += d;
    }
    return sum % 10 == 0;
}

QString SensitiveData::maskText(const QString &text)
{
    // 앞뒤에 다른 숫자가 이어지면 다른 번호의 일부다
    static const QRegularExpression shapes(QStringLiteral(
        "(?<![\\w.+-])[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\\.[A-Za-z0-9-]+)*\\.[A-Za-z]{2,}"  // 이메일
        "|(?<![\\d-])\\d{2}(?:0[1-9]|1[0-2])(?:0[1-9]|[12]\\d|3[01])-[1-8]\\d{6}(?![\\d-])"  // 주민등록번호
        "|(?<![\\w-])(?<!\\d\\.)(?:\\+82[- ]?|0)1[016789][-. ]?\\d{3,4}[-. ]?\\d{4}(?![\\w-])"          // 휴대폰
        "|(?<![\\w-])0(?:2|[3-6][1-5])-\\d{3,4}-\\d{4}(?![\\w-])"));                        // 유선 전화
    static const QRegularExpression resident(QStringLiteral("(?<!\\d)\\d{13}(?!\\d)"));
    static const QRegularExpression card(QStringLiteral("(?<![\\d-])\\d{4}([- ]?)\\d{4}\\1\\d{4}\\1\\d{4}(?![\\d-])"));
    auto replaceIf = [](QString in, const QRegularExpression &expression, bool (*check)(const QString &)) {
        QString out;
        qsizetype last = 0;
        auto it = expression.globalMatch(in);
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            QString digits = match.captured(0);
            digits.remove(u'-').remove(u' ');
            if (!check(digits))
                continue;
            out += in.mid(last, match.capturedStart() - last) + kMasked;
            last = match.capturedEnd();
        }
        return last == 0 ? in : out + in.mid(last);
    };
    QString masked = replaceIf(text, card, &SensitiveData::isCardNumber);
    masked = replaceIf(masked, resident, &SensitiveData::isResidentNumber);
    masked.replace(shapes, kMasked);
    return masked;
}

ResultMasker::ResultMasker(bool enabled, const QStringList &patterns, const QString &sql, const QStringList &columns, SqlDialect dialect)
    : m_enabled(enabled)
    , m_rules(patterns)
    , m_columns(columns)
{
    if (enabled)
        m_masked = m_rules.columns(sql, columns, dialect);
}

QStringList ResultMasker::maskedColumns() const
{
    QStringList names;
    for (int i = 0; i < m_columns.size(); ++i) {
        if (isMasked(i))
            names << m_columns.at(i);
    }
    return names;
}

QString ResultMasker::cell(int column, const QString &text)
{
    if (!m_enabled || text.isEmpty())
        return text;
    if (isMasked(column)) {
        ++m_hidden;
        const int number = m_numbers.value(text, int(m_numbers.size()) + 1);
        m_numbers.insert(text, number);
        return QStringLiteral("[masked %1]").arg(number);
    }
    bool isJson = false;
    const QString json = maskJson(text, &isJson);
    const QString masked = SensitiveData::maskText(isJson ? json : text);
    m_hidden += masked != text;
    return masked;
}

QString ResultMasker::maskJson(const QString &text, bool *isJson)
{
    // JSON 컬럼, row_to_json(...): 안의 이름으로도 본다
    *isJson = false;
    const QString trimmed = text.trimmed();
    if (!trimmed.startsWith(u'{') && !trimmed.startsWith(u'['))
        return text;
    const QJsonDocument document = QJsonDocument::fromJson(trimmed.toUtf8());
    if (document.isNull())
        return text;
    bool changed = false;
    std::function<QJsonValue(const QJsonValue &)> hide = [&](const QJsonValue &value) -> QJsonValue {
        if (value.isObject()) {
            QJsonObject object = value.toObject();
            for (auto it = object.begin(); it != object.end(); ++it) {
                if (!it.value().isNull() && m_rules.matchesColumn(it.key())) {
                    it.value() = kMasked;
                    changed = true;
                } else {
                    it.value() = hide(it.value());
                }
            }
            return object;
        }
        if (value.isArray()) {
            QJsonArray array;
            for (const QJsonValue &item : value.toArray())
                array.append(hide(item));
            return array;
        }
        return value;
    };
    const QJsonValue hidden = document.isObject() ? hide(document.object()) : hide(document.array());
    if (!changed)
        return text;
    *isJson = true;
    return QString::fromUtf8((hidden.isObject() ? QJsonDocument(hidden.toObject()) : QJsonDocument(hidden.toArray())).toJson(QJsonDocument::Compact));
}
