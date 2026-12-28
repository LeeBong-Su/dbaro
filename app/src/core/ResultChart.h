#pragma once

#include <QCborArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

// 결과 표를 차트로 그릴 데이터로 바꾼다 (화면과 상관없는 부분).
// - 컬럼마다 숫자·날짜·글자 중 무엇인지 값을 보고 정한다 (NULL은 보지 않는다)
// - X(가로축·항목)와 값 컬럼을 처음에 알아서 고른다: 날짜가 있으면 날짜별 선, 글자가 있으면 항목별 막대
// - 막대·가로 막대·원은 행마다 항목 하나, 선·영역·점은 X가 숫자·날짜면 그 값의 자리에 (X 순서로 이어서)
// - 그릴 행 수에는 한도가 있고, 원은 조각이 많으면 큰 것만 남기고 나머지를 "그 밖"으로 묶는다
namespace ResultChart {

enum class Kind { Text, Number, Date };
enum class Type { Bar, HorizontalBar, Line, Area, Pie, Scatter };

// 그릴 표: 화면에 보이는 순서(거르기·정렬 뒤)의 행
struct Table
{
    QStringList names;
    QList<bool> numeric; // 엔진이 숫자 컬럼이라고 알려 준 것
    QList<QCborArray> rows;
    int totalRows = -1; // rows보다 많으면 거르기 뒤 전체 행 수 (rows에는 앞부분만)
    bool more = false;  // DB에 아직 가져오지 않은 행이 있다
};

struct Spec
{
    Type type = Type::Bar;
    int x = -1;       // X 컬럼, -1이면 행 번호
    QList<int> y;     // 값 컬럼
    bool stacked = false; // 막대·가로 막대·영역에서 값을 쌓는다

    bool operator==(const Spec &) const = default;
};

struct Series
{
    QString name;
    QList<double> values; // 값이 없으면 NaN
};

struct Data
{
    Type type = Type::Bar;
    bool stacked = false;
    bool continuous = false; // X를 값의 자리에 놓는다 (선·영역·점에서 X가 숫자·날짜)
    Kind xKind = Kind::Text;
    QString xName;
    QStringList labels;  // 점마다 X 글 (항목 이름, 날짜, 숫자)
    QList<double> xs;    // continuous면 X 값 (날짜는 1970년부터의 밀리초), 아니면 0, 1, 2 ...
    QList<int> rows;     // 점마다 원래 표의 행 위치 (원의 "그 밖"은 -1)
    QList<Series> series;
    int totalRows = 0;   // 표의 행 수
    int usedRows = 0;    // 그린 행 수 (한도 안)
    int skippedRows = 0; // X가 비었거나 읽을 수 없어 뺀 행 (continuous일 때)
    int otherSlices = 0; // 원: "그 밖"으로 묶은 조각 수
    QString problem;     // 그릴 수 없을 때 그 이유

    bool isEmpty() const { return !problem.isEmpty() || labels.isEmpty(); }
};

std::optional<double> number(const QCborValue &value);
std::optional<qint64> dateMs(const QCborValue &value); // yyyy-MM-dd[ HH:mm[:ss[.f]]] (T도), UTC로 읽는다
QString text(const QCborValue &value);
// dept_id, empNo, seq 처럼 값이 아니라 번호인 컬럼. 다른 숫자 컬럼이 있으면 처음 값으로 고르지 않는다
bool looksLikeId(const QString &name);

QList<Kind> classify(const Table &table);
Spec suggest(const Table &table, const QList<Kind> &kinds);
// spec에서 이 표에 맞지 않는 것(없는 컬럼, 숫자가 아닌 값 컬럼)을 고친다
Spec fit(const Spec &spec, const Table &table, const QList<Kind> &kinds);
Data build(const Table &table, const QList<Kind> &kinds, const Spec &spec);

int rowLimit(Type type);
bool canStack(Type type);
QString typeName(Type type);
QList<Type> types();

// 축 눈금: min~max를 1·2·5×10^n 간격으로 maxCount개 안쪽
QList<double> niceTicks(double min, double max, int maxCount, double *step = nullptr);
QString formatNumber(double value, double step = 0); // 간격에 맞는 소수 자리, 큰 수는 K·M·B
// 날짜 축 눈금: 초·분·시·일·월·년 단위 중 maxCount개 안쪽, labelFormat은 QDateTime::toString 형식
QList<qint64> dateTicks(qint64 min, qint64 max, int maxCount, QString *labelFormat = nullptr);
QString formatDate(qint64 ms, const QString &format);

} // namespace ResultChart
