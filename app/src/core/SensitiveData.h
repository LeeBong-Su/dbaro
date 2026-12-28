#pragma once

#include "SqlDialect.h"

#include <QCborArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

// AI에 보내기 전에 조회 결과에서 개인 정보를 가린다.
// - 컬럼 이름: 목록(사용자가 고친다)과 견준다. 이름을 낱말로 나눠 보므로 TEL은 CUST_TEL·telNo에 맞고 HOTEL에는 맞지 않는다.
//   뒤에 YN·CNT·DT처럼 값이 개인 정보가 아닌 낱말이 붙은 이름(EMAIL_YN)은 뺀다. *는 아무 글자나, !로 시작하면 예외
// - SQL: SUBSTR(jumin, 1, 6) AS x처럼 이름을 바꾸거나 식에 넣어도, 하위 조회·WITH·UNION을 거쳐도 따라간다.
//   COUNT·LENGTH의 인자와 CASE의 조건은 값이 나오지 않으므로 보지 않는다
// - 값: 컬럼이 무엇이든 주민등록번호·휴대폰·이메일·카드 번호 모양은 가린다
// 완벽하지는 않다: 이름도 모양도 드러나지 않는 값(사람 이름, 뜻 모를 이름의 컬럼)은 사용자가 목록에 넣어야 한다.
class SensitiveData
{
public:
    explicit SensitiveData(const QStringList &patterns = defaultPatterns());

    static QStringList defaultPatterns();

    bool matchesColumn(const QString &name) const;
    // 이 SQL의 결과 컬럼마다 가려야 하는지
    QList<bool> columns(const QString &sql, const QStringList &resultColumns, SqlDialect dialect) const;

    // 글 속의 주민등록번호·휴대폰·이메일·카드 번호 모양을 [masked]로
    static QString maskText(const QString &text);
    // 숫자만 13자리로 적은 주민등록번호 (생년월일과 검증 번호가 맞는 것)
    static bool isResidentNumber(const QString &digits);
    static bool isCardNumber(const QString &digits);

private:
    struct Pattern
    {
        QString text; // 대문자, 구분 글자를 뺀 것. wildcard면 원래 모양
        bool wildcard = false;
        bool contains = false; // 한글처럼 낱말로 나눌 수 없는 이름
    };
    static bool matches(const QList<Pattern> &patterns, const QString &name, bool allowSuffix);

    QList<Pattern> m_patterns;
    QList<Pattern> m_exceptions;
};

// 결과 하나를 가린다. 가린 값에는 번호를 붙여, 값이 무엇인지 몰라도 같은 값인지는 알 수 있게 한다 (NULL과 빈 글은 그대로)
class ResultMasker
{
public:
    // enabled가 거짓이면 아무것도 가리지 않는다
    ResultMasker(bool enabled, const QStringList &patterns, const QString &sql, const QStringList &columns, SqlDialect dialect);

    bool isMasked(int column) const { return m_masked.value(column); }
    QStringList maskedColumns() const; // 가린 컬럼 이름
    // text: 그 칸을 글로 쓴 것 (NULL은 부르기 전에 거른다)
    QString cell(int column, const QString &text);
    int hiddenValues() const { return m_hidden; }

private:
    QString maskJson(const QString &text, bool *isJson);

    bool m_enabled;
    SensitiveData m_rules;
    QStringList m_columns;
    QList<bool> m_masked;
    QHash<QString, int> m_numbers;
    int m_hidden = 0;
};
