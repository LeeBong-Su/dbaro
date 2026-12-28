#pragma once

#include "ResultChart.h"

#include <QDate>
#include <QList>
#include <QPair>

// 결과 표의 컬럼마다 통계를 낸다 (화면·AI와 상관없는 계산). AI에게 행을 모두 보내지 않고도 요약하고 이상한 값을 찾게 한다.
// - 숫자: 작은 값·큰 값·사분위·평균·합, 사분위 범위의 세 배를 벗어난 값
// - 날짜: 처음·끝, 거의 날마다 있는 날짜에서 빠진 날
// - 글: 많은 값, 빈 글, 앞뒤 공백, 대소문자·공백만 다른 값, 대부분 숫자·날짜인데 그렇지 않은 값
// 값 자체는 담지 않고 그 값이 있는 행의 위치만 돌려준다: 보일 때 가릴지는 부르는 쪽이 정한다
namespace ResultProfile {

struct Column
{
    ResultChart::Kind kind = ResultChart::Kind::Text;
    int values = 0; // NULL이 아닌 값
    int nulls = 0;
    int distinct = 0;
    int blanks = 0;  // 빈 글이나 공백뿐인 글
    int padded = 0;  // 앞뒤에 공백이 붙은 글
    int variants = 0; // 대소문자·공백만 다르게 적힌 값이 있는 것의 수 (SEOUL / Seoul / "Seoul ")
    QList<QPair<int, int>> top; // 많은 값부터 (그 값이 있는 첫 행, 횟수). 모두 다르면 비어 있다

    // 숫자·날짜: 정렬한 자리의 행 (값이 없으면 -1)
    int minRow = -1;
    int maxRow = -1;
    // 숫자
    int p25Row = -1;
    int medianRow = -1;
    int p75Row = -1;
    double mean = 0;
    double sum = 0;
    int outliers = 0;
    QList<int> outlierRows; // 가장 멀리 벗어난 것부터 kMaxRowsListed개
    // 날짜
    int missingDays = 0;
    QList<QDate> missing; // 앞에서부터 kMaxRowsListed개
    // 글인데 거의 모두 숫자나 날짜일 때, 그렇지 않은 값
    ResultChart::Kind mostly = ResultChart::Kind::Text;
    int misfits = 0;
    QList<int> misfitRows;
};

struct Profile
{
    int rows = 0;
    int duplicates = 0; // 앞의 행과 모든 값이 같은 행
    QList<Column> columns;
};

constexpr int kTopValues = 6;
constexpr int kMaxRowsListed = 10;

Profile of(const ResultChart::Table &table);

} // namespace ResultProfile
