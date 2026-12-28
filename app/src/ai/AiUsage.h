#pragma once

#include <QDate>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>

// AI 요청에 든 토큰과 금액. 금액은 Anthropic 공개 가격표(미국 달러, 100만 토큰당)로 어림한 것이다:
// 할인 계약이나 회사 게이트웨이의 값은 알 수 없다.
namespace AiCost {

// 100만 토큰당 달러
struct Rates
{
    double input = 0;
    double cacheWrite = 0;     // 5분 캐시 (DBaro가 쓰는 것)
    double cacheWriteLong = 0; // 1시간 캐시
    double cacheRead = 0;
    double output = 0;
};

struct Spent
{
    qint64 input = 0;     // 입력 전체 (캐시에서 읽은 것과 쓴 것 포함)
    qint64 cacheRead = 0; // 그중 캐시에서 읽은 것
    qint64 output = 0;    // 생각한 토큰 포함
    double dollars = 0;
    bool priced = true;   // 값을 모르는 모델이 섞였으면 false (dollars는 아는 것만 더한 값)

    bool isEmpty() const { return input == 0 && output == 0; }
    Spent &operator+=(const Spent &other);
    QJsonObject toJson() const;
    static Spent fromJson(const QJsonObject &json);
};

// promptTokens: 그 요청의 입력 전체 (Haiku 5.5는 10만 토큰을 넘으면 값이 다섯 배다). 모르는 모델이면 없음
std::optional<Rates> rates(const QString &model, qint64 promptTokens);
// 응답의 usage 하나. 대화 요약·거절 뒤 다른 모델로 다시 시도한 것은 usage.iterations에 따로 있어, 있으면 그것을 모두 더한다
Spent of(const QJsonObject &usage, const QString &model);
QString money(double dollars); // "$0.0123", "$1.25"

} // namespace AiCost

// 이 PC에서 DBaro가 쓴 AI 토큰과 금액을 날짜·모델마다 모은다 (앱 데이터 폴더의 ai-usage.json). 질문 내용은 담지 않는다.
// AiAgent가 응답을 받을 때마다 더한다: AI 도우미와 AI 편집(Ctrl+K), 모든 창. 대화를 지워도 여기는 남는다.
class AiUsageStore
{
public:
    struct Line
    {
        QString model;
        int requests = 0;
        AiCost::Spent spent;
    };

    AiUsageStore();
    explicit AiUsageStore(const QString &path);
    static void setDefaultPath(const QString &path); // 테스트용 (빈 값이면 앱 데이터 폴더)

    void add(const QString &model, const AiCost::Spent &spent, const QDate &day = QDate::currentDate()) const;
    QList<Line> month(const QDate &day = QDate::currentDate()) const; // 그달에 쓴 것, 금액이 큰 모델부터
    double monthDollars(const QDate &day = QDate::currentDate()) const;

private:
    QJsonObject read() const; // 날짜 → 모델 → 수

    QString m_path;
};
