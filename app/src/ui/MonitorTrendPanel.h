#pragma once

#include "core/MonitorTrend.h"

#include <QWidget>

class ChartView;
class QComboBox;
class QLabel;
class QToolButton;

// 모니터 세션 페이지 위의 추이 차트. 세션 목록을 읽을 때마다 표본을 하나 더한다 (탭이 열려 있는 동안만, 최대 1시간).
// 위에서 보기(세션 수 / 대기별 실행 중 세션)와 기간(5·15·30·60분)을 고른다.
class MonitorTrendPanel : public QWidget
{
    Q_OBJECT

public:
    explicit MonitorTrendPanel(QWidget *parent = nullptr);

    // 엔진 monitorSessions 결과 하나. intervalSeconds는 자동 새로 고침 간격 (0이면 꺼짐): 끊긴 자리를 알아보는 데 쓴다
    void addSessions(const QCborMap &result, int intervalSeconds);
    void addSample(const MonitorTrend::Sample &sample, qint64 gapMs);
    void clear();
    static qint64 gapFor(int intervalSeconds);

    const MonitorTrend::History &history() const { return m_history; }
    MonitorTrend::Mode mode() const;
    void setMode(MonitorTrend::Mode mode);
    int windowMinutes() const;
    void setWindowMinutes(int minutes);

    ChartView *view() const { return m_view; }
    QComboBox *modeBox() const { return m_mode; }
    QComboBox *windowBox() const { return m_window; }
    QLabel *summaryLabel() const { return m_summary; }

private:
    void redraw();

    MonitorTrend::History m_history;
    QComboBox *m_mode = nullptr;
    QComboBox *m_window = nullptr;
    QLabel *m_summary = nullptr;
    QToolButton *m_copy = nullptr;
    QToolButton *m_clear = nullptr;
    ChartView *m_view = nullptr;
};
