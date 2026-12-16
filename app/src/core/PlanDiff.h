#pragma once

#include <QCborMap>
#include <QList>
#include <QStringList>

// 실행 계획 두 개를 단계별로 맞댄다 (계획 비교 탭).
// 계획(엔진 explain의 columns·nodes)을 화면에 보이는 순서(부모 먼저, 깊이 우선)로 펴고, 단계마다 무엇을 하는지
// (오퍼레이션 + 객체 이름. 스키마와 SYS_C0012345 같은 시스템 이름의 숫자는 빼서 개발·운영 DB끼리도 맞는다) 열쇠를 만들어
// 가장 긴 공통 부분열로 짝짓는다. 짝지은 단계는 이름이 같은 컬럼의 값을 견준다: 예상 값(Rows, Cost ...)은 조금만 달라도,
// 잴 때마다 조금씩 다른 값(시간·버퍼·메모리)은 10% 넘게 다를 때 바뀐 것으로 본다.
// 두 짝 사이에 남은 단계는 왼쪽·오른쪽을 한 줄씩 나란히 둔다 (다른 단계로 바뀜).
namespace PlanDiff {

struct Step
{
    qint64 id = 0;
    int depth = 0;
    QStringList cells; // 계획의 컬럼 순서
    QString key;       // 무엇을 하는 단계인지 (짝지을 때 쓴다)
};

struct Plan
{
    QStringList columns;
    QList<Step> steps; // 화면 순서
    QString text;      // DB 고유 형식의 계획 글 (없을 수 있음)
    bool actual = false;
    int operationColumn = 0; // 들여 쓸 컬럼 (Operation, 없으면 첫 칸)
};

enum class Kind {
    Same,     // 같은 단계, 값도 같음
    Changed,  // 같은 단계, 값이 다름
    Replaced, // 이 자리의 단계가 다른 단계로 바뀜 (왼쪽 단계와 오른쪽 단계가 나란히)
    Removed,  // 왼쪽에만
    Added,    // 오른쪽에만
};

struct Row
{
    Kind kind = Kind::Same;
    int left = -1;  // 왼쪽 단계 번호 (Plan::steps), 없으면 -1
    int right = -1; // 오른쪽 단계 번호
    QList<int> leftColumns;  // 값이 다른 왼쪽 컬럼 위치
    QList<int> rightColumns; // 그 컬럼의 오른쪽 위치
};

// 계획 전체를 나타내는 값 (맨 위 단계의 비용·버퍼·시간, 실제 계획의 실행 시간)
struct Total
{
    QString column; // 컬럼 이름, 실행 시간은 "executionMs"
    double left = 0;
    double right = 0;
};

struct Result
{
    Plan left;
    Plan right;
    QList<Row> rows;
    QList<Total> totals;
    int same = 0;
    int changed = 0;
    int replaced = 0;
    int removed = 0;
    int added = 0;
    bool identical() const { return changed + replaced + removed + added == 0; }
    bool sameColumns() const { return left.columns == right.columns; }
};

Plan flatten(const QCborMap &plan);
Result compare(const QCborMap &left, const QCborMap &right);

// 단계를 짝지을 열쇠를 만드는 컬럼: Operation·Object, MySQL·MariaDB EXPLAIN 표는 select_type·table, 그 밖에는 첫 칸
QList<int> identityColumns(const QStringList &columns);
QString stepKey(const QStringList &columns, const QStringList &cells);
// 칸의 값을 수로: 1234, 0.00..123.45(끝 값), 00:00:01(초), 12K·3M(1024배), shared hit=10 read=2(합). 아니면 NaN
double number(const QString &cell);
// 같은 단계의 같은 컬럼 값이 다르다고 볼지
bool valuesDiffer(const QString &column, const QString &left, const QString &right);
// 잴 때마다 조금씩 다른 컬럼 (시간·버퍼·메모리)
bool isMeasured(const QString &column);
// 차이 묶음이 시작하는 행 (이전·다음 차이로 옮겨 다닐 때)
QList<int> differenceStarts(const Result &result);

} // namespace PlanDiff
