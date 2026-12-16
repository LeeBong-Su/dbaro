#pragma once

#include "ResultChart.h"

#include <QCborMap>
#include <QList>
#include <QMap>
#include <QString>

// 모니터 추이: 세션 목록(엔진 monitorSessions)을 읽을 때마다 숫자 몇 개를 표본으로 모아 두고,
// 시간에 따른 차트 데이터(ResultChart::Data)로 만든다.
// - 세션: 전체·실행 중·락을 기다리는 세션 수 (DB 백그라운드 프로세스와 모니터 자신의 세션은 빼고)
// - 대기: 실행 중인 세션을 대기 이벤트별로 (Oracle ON CPU, 대기 없으면 CPU) 쌓은 영역. 많으면 위의 몇 개와 그 밖
namespace MonitorTrend {

enum class Mode { Sessions, Waits };

struct Sample
{
    qint64 at = 0;    // 현지 시각을 UTC처럼 둔 밀리초 (차트 눈금이 현지 시각으로 나오게)
    int total = -1;   // -1이면 끊긴 자리 (읽지 않은 동안)
    int active = 0;
    int waiting = 0;
    QMap<QString, int> waits;

    bool isGap() const { return total < 0; }
};

// 지금 시각 (현지 시각을 UTC처럼)
qint64 localNow();
Sample sample(const QCborMap &result, qint64 at);
QString cpuLabel();

class History
{
public:
    // gapMs보다 오래 비었으면 그 사이를 끊는다 (0이면 끊지 않는다). keepMs보다 오래된 표본은 버린다
    void add(const Sample &sample, qint64 gapMs);
    void clear() { m_samples.clear(); }
    void setKeepMs(qint64 ms) { m_keepMs = ms; }
    const QList<Sample> &samples() const { return m_samples; }
    int count() const; // 끊긴 자리 표시는 빼고
    qint64 firstAt() const;

    // 마지막 표본에서 windowMs 안의 표본으로
    ResultChart::Data chart(Mode mode, qint64 windowMs, int topWaits = 6) const;

private:
    QList<Sample> m_samples;
    qint64 m_keepMs = 60LL * 60 * 1000;
};

} // namespace MonitorTrend
