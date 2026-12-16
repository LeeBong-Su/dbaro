#include "MonitorTrendPanel.h"

#include "ChartView.h"

#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QSettings>
#include <QTimeZone>
#include <QToolButton>
#include <QVBoxLayout>

using namespace MonitorTrend;

namespace {
const auto kModeKey = QStringLiteral("monitor/trendMode");
const auto kWindowKey = QStringLiteral("monitor/trendMinutes");
} // namespace

MonitorTrendPanel::MonitorTrendPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("monitorTrend"));

    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("trendMode"));
    m_mode->addItem(tr("Sessions"), int(Mode::Sessions));
    m_mode->addItem(tr("Active Sessions by Wait"), int(Mode::Waits));
    m_mode->setToolTip(tr("Sessions: all, active and waiting for a lock. By wait: what the active sessions are doing, stacked"));

    m_window = new QComboBox(this);
    m_window->setObjectName(QStringLiteral("trendWindow"));
    for (int minutes : {5, 15, 30, 60})
        m_window->addItem(tr("Last %n min", nullptr, minutes), minutes);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("trendSummary"));
    m_summary->setForegroundRole(QPalette::PlaceholderText);

    m_copy = new QToolButton(this);
    m_copy->setText(tr("Copy Image"));
    m_copy->setToolTip(tr("Copy the chart to the clipboard as a picture"));
    m_clear = new QToolButton(this);
    m_clear->setText(tr("Clear"));
    m_clear->setToolTip(tr("Forget the samples collected so far"));

    auto *bar = new QHBoxLayout;
    bar->setContentsMargins(0, 2, 0, 2);
    bar->setSpacing(6);
    bar->addWidget(m_mode);
    bar->addWidget(m_window);
    bar->addSpacing(8);
    bar->addWidget(m_summary, 1);
    bar->addWidget(m_copy);
    bar->addWidget(m_clear);

    m_view = new ChartView(this);
    m_view->setMinimumHeight(140);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 4);
    layout->setSpacing(0);
    layout->addLayout(bar);
    layout->addWidget(m_view, 1);

    QSettings settings;
    m_mode->setCurrentIndex(std::max(0, m_mode->findData(settings.value(kModeKey, int(Mode::Sessions)).toInt())));
    m_window->setCurrentIndex(std::max(0, m_window->findData(settings.value(kWindowKey, 15).toInt())));
    connect(m_mode, &QComboBox::activated, this, [this] {
        QSettings().setValue(kModeKey, m_mode->currentData().toInt());
        redraw();
    });
    connect(m_window, &QComboBox::activated, this, [this] {
        QSettings().setValue(kWindowKey, m_window->currentData().toInt());
        redraw();
    });
    connect(m_copy, &QToolButton::clicked, this, [this] { QGuiApplication::clipboard()->setImage(m_view->image(2.0)); });
    connect(m_clear, &QToolButton::clicked, this, &MonitorTrendPanel::clear);
    redraw();
}

qint64 MonitorTrendPanel::gapFor(int intervalSeconds)
{
    // 자동 새로 고침 간격의 세 배(적어도 15초)보다 오래 비면 끊는다. 꺼져 있으면(직접 Refresh) 5분
    return intervalSeconds > 0 ? std::max<qint64>(15000, 3000LL * intervalSeconds) : 5LL * 60 * 1000;
}

void MonitorTrendPanel::addSessions(const QCborMap &result, int intervalSeconds)
{
    addSample(sample(result, localNow()), gapFor(intervalSeconds));
}

void MonitorTrendPanel::addSample(const Sample &sample, qint64 gapMs)
{
    m_history.add(sample, gapMs);
    redraw();
}

void MonitorTrendPanel::clear()
{
    m_history.clear();
    redraw();
}

Mode MonitorTrendPanel::mode() const
{
    return Mode(m_mode->currentData().toInt());
}

void MonitorTrendPanel::setMode(Mode mode)
{
    m_mode->setCurrentIndex(std::max(0, m_mode->findData(int(mode))));
    redraw();
}

int MonitorTrendPanel::windowMinutes() const
{
    return m_window->currentData().toInt();
}

void MonitorTrendPanel::setWindowMinutes(int minutes)
{
    m_window->setCurrentIndex(std::max(0, m_window->findData(minutes)));
    redraw();
}

void MonitorTrendPanel::redraw()
{
    m_view->setData(m_history.chart(mode(), qint64(windowMinutes()) * 60 * 1000));
    const int count = m_history.count();
    if (count == 0) {
        m_summary->clear();
    } else {
        const QString since = QDateTime::fromMSecsSinceEpoch(m_history.firstAt(), QTimeZone::UTC).toString(QStringLiteral("HH:mm:ss"));
        m_summary->setText(tr("%n sample(s) since %1", nullptr, count).arg(since));
    }
    m_copy->setEnabled(count > 0);
    m_clear->setEnabled(count > 0);
}
