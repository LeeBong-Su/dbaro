#pragma once

#include <QList>
#include <QStringList>

// 두 글을 줄 단위로 비교해 나란히 보기 좋게 줄을 맞춘다 (스키마 비교의 DDL 보기).
// Myers 알고리즘으로 가장 짧은 편집을 구하고, 연달아 지운 줄과 넣은 줄은 짝지어 "바뀜"으로 둔다:
// 첫 낱말(컬럼 이름 등)이 같은 줄끼리 먼저 짝짓고, 남은 줄은 앞에서부터 짝짓는다.
namespace TextDiff {

enum class Kind {
    Same,    // 양쪽 같음
    Changed, // 양쪽에 있지만 다름
    Removed, // 왼쪽에만 (오른쪽은 빈 줄)
    Added,   // 오른쪽에만 (왼쪽은 빈 줄)
};

struct Row
{
    Kind kind = Kind::Same;
    int left = -1;  // 왼쪽 줄 번호 (0부터), 없으면 -1
    int right = -1; // 오른쪽 줄 번호 (0부터), 없으면 -1
};

// ignoreWhitespace면 줄 앞뒤 공백과 연속 공백 차이를 무시하고 비교한다.
QList<Row> align(const QStringList &left, const QStringList &right, bool ignoreWhitespace = false);

// 다른 줄 묶음(hunk)이 시작하는 행 위치 (이전·다음 차이로 옮겨 다닐 때)
QList<int> hunkStarts(const QList<Row> &rows);

// 다른 행 수
int changedRows(const QList<Row> &rows);

} // namespace TextDiff
