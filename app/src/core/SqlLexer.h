#pragma once

#include "SqlDialect.h"

#include <QList>
#include <QString>

// SQL 글의 토큰 하나. 위치는 글 전체 기준이다.
struct SqlToken
{
    enum Type { Word, Quoted, String, Number, Punct, Comment };

    Type type = Punct;
    int start = 0;
    int end = 0;        // 끝 다음 위치
    QString value;      // Word: 원문, Quoted: 따옴표를 뺀 이름, Punct: 그 글자
    bool closed = true; // 따옴표·문자열·블록 주석이 닫혔는지 (줄 주석은 늘 false)

    bool isName() const { return type == Word || type == Quoted; }
    bool is(QChar c) const { return type == Punct && value.size() == 1 && value.at(0) == c; }
    QString upper() const { return type == Word ? value.toUpper() : QString(); }
};

// 자동완성과 SQL 검사가 쓰는 토큰 나누기. 문법이 아직 맞지 않는(입력 중인) SQL에도 쓴다.
// - 주석(--, /* */, MySQL #), 문자열('...'), 인용 식별자("...", MySQL `...`), 단어, 숫자, 그 밖의 글자 하나
// - Oracle: q'[...]' 문자열 (N 접두어 포함)
// - MySQL: "..."도 문자열, 문자열 안 백슬래시 이스케이프
// - PostgreSQL: E'...' 안 백슬래시 이스케이프, $$ 또는 $태그$ 로 감싼 본문은 문자열 하나
namespace SqlLexer {
QList<SqlToken> tokenize(const QString &text, SqlDialect dialect);
} // namespace SqlLexer
