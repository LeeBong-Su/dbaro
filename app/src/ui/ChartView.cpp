#include "ChartView.h"

#include "Theme.h"

#include <QEvent>
#include <QFontMetricsF>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace ResultChart;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPi = 3.14159265358979323846;

bool isVertical(Type type)
{
    return type != Type::HorizontalBar && type != Type::Pie;
}

double valueAt(const Data &data, int series, int point)
{
    return data.series.value(series).values.value(point, kNaN);
}

QColor dimText(const QPalette &palette)
{
    QColor c = palette.color(QPalette::Text);
    c.setAlpha(170);
    return c;
}

QColor gridColor(const QPalette &palette)
{
    QColor c = palette.color(QPalette::Text);
    c.setAlpha(Theme::current() == Theme::Kind::Dark ? 34 : 40);
    return c;
}

QColor axisColor(const QPalette &palette)
{
    QColor c = palette.color(QPalette::Text);
    c.setAlpha(90);
    return c;
}

// 글자를 놓을 상자: 가운데 맞춤 (cx 중심), 오른쪽 맞춤 (right 끝)
QRectF centeredBox(double cx, double top, double width, double height)
{
    return {cx - width / 2, top, width, height};
}

} // namespace

ChartView::ChartView(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("chartView"));
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

void ChartView::setData(const Data &data)
{
    m_data = data;
    m_geometry.valid = false;
    m_hover = {};
    update();
}

QColor ChartView::seriesColor(int index)
{
    static const QColor dark[] = {QColor(0x4e, 0x9c, 0xff), QColor(0xf0, 0xa3, 0x3a), QColor(0x4c, 0xc3, 0x8a),
                                  QColor(0xe8, 0x61, 0x5a), QColor(0xa8, 0x7e, 0xe6), QColor(0x3e, 0xc7, 0xc7),
                                  QColor(0xe5, 0x7a, 0xb8), QColor(0xb5, 0xb8, 0x4a), QColor(0x8c, 0x9d, 0xb5),
                                  QColor(0xd9, 0x8e, 0x5f)};
    static const QColor light[] = {QColor(0x2f, 0x7d, 0xe1), QColor(0xe0, 0x8a, 0x14), QColor(0x2e, 0xa5, 0x6d),
                                   QColor(0xd9, 0x48, 0x41), QColor(0x8b, 0x5c, 0xd6), QColor(0x1a, 0xa3, 0xa3),
                                   QColor(0xd0, 0x55, 0x9c), QColor(0x9a, 0x9d, 0x2e), QColor(0x6b, 0x7c, 0x96),
                                   QColor(0xb8, 0x69, 0x3a)};
    const QColor *colors = Theme::current() == Theme::Kind::Dark ? dark : light;
    const QColor base = colors[index % 10];
    return index < 10 ? base : base.lighter(100 + 18 * (index / 10));
}

const ChartView::Geometry &ChartView::geometry() const
{
    if (!m_geometry.valid || m_geometry.size != QSizeF(size()))
        m_geometry = computeGeometry(QRectF(rect()), QFontMetricsF(font()));
    return m_geometry;
}

ChartView::Geometry ChartView::computeGeometry(const QRectF &rect, const QFontMetricsF &fm) const
{
    Geometry g;
    g.valid = true;
    g.size = rect.size();
    const Data &d = m_data;
    if (d.isEmpty()) {
        g.message = d.problem.isEmpty() ? tr("No data to draw.") : d.problem;
        return g;
    }
    const QRectF r = rect.adjusted(14, 10, -16, -10);
    const double lineH = fm.height();
    const int n = int(d.labels.size());

    // 원: 왼쪽에 원, 오른쪽에 조각 목록 (이름과 비율)
    if (d.type == Type::Pie) {
        double total = 0;
        for (double v : d.series[0].values)
            total += std::max(0.0, v);
        QList<QString> texts;
        double textW = 0;
        for (int i = 0; i < n; ++i) {
            const double v = d.series[0].values[i];
            const QString t = QStringLiteral("%1   %2%").arg(d.labels[i], QLocale().toString(100.0 * v / total, 'f', 1));
            texts.append(t);
            textW = std::max(textW, fm.horizontalAdvance(t));
        }
        const double legendW = std::min(r.width() * 0.45, textW + 22);
        const double rowH = lineH + 6;
        const QRectF pieArea(r.left(), r.top(), r.width() - legendW - 16, r.height());
        g.radius = std::max(10.0, std::min(pieArea.width(), pieArea.height()) / 2 - 8);
        g.center = pieArea.center();
        double top = r.center().y() - rowH * n / 2;
        top = std::max(top, r.top());
        const double left = r.right() - legendW;
        for (int i = 0; i < n; ++i) {
            const double y = top + i * rowH;
            if (y + lineH > r.bottom())
                break;
            LegendItem item;
            item.swatch = QRectF(left, y + (lineH - 10) / 2, 10, 10);
            item.textRect = QRectF(left + 18, y, legendW - 18, lineH);
            item.text = fm.elidedText(texts[i], Qt::ElideMiddle, item.textRect.width());
            item.color = seriesColor(i);
            g.legend.append(item);
        }
        double start = 90;
        for (int i = 0; i < n; ++i) {
            const double span = -360.0 * std::max(0.0, d.series[0].values[i]) / total;
            g.slices.append({start, span, i});
            start += span;
        }
        return g;
    }

    // 범례 (위): 계열마다 색과 이름, 넘치면 다음 줄
    double top = r.top();
    {
        double x = r.left();
        const double itemH = lineH;
        for (int s = 0; s < d.series.size(); ++s) {
            const QString name = fm.elidedText(d.series[s].name, Qt::ElideRight, 220);
            const double w = 18 + fm.horizontalAdvance(name) + 18;
            if (x + w > r.right() && x > r.left()) {
                x = r.left();
                top += itemH + 4;
            }
            LegendItem item;
            item.swatch = QRectF(x, top + (itemH - 10) / 2, 10, 10);
            item.textRect = QRectF(x + 16, top, w - 18, itemH);
            item.text = name;
            item.color = seriesColor(s);
            g.legend.append(item);
            x += w;
        }
        top += itemH + 10;
    }

    // 값의 범위 (막대·영역은 0을 넣는다, 쌓으면 양수·음수를 따로 더한다)
    double lo = std::numeric_limits<double>::infinity(), hi = -lo;
    for (int i = 0; i < n; ++i) {
        if (d.stacked) {
            double pos = 0, neg = 0;
            for (int s = 0; s < d.series.size(); ++s) {
                const double v = valueAt(d, s, i);
                if (std::isnan(v))
                    continue;
                (v >= 0 ? pos : neg) += v;
            }
            lo = std::min(lo, neg);
            hi = std::max(hi, pos);
        } else {
            for (int s = 0; s < d.series.size(); ++s) {
                const double v = valueAt(d, s, i);
                if (!std::isnan(v)) {
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            }
        }
    }
    if (!std::isfinite(lo)) {
        lo = 0;
        hi = 1;
    }
    if (d.type == Type::Bar || d.type == Type::HorizontalBar || d.type == Type::Area) {
        lo = std::min(lo, 0.0);
        hi = std::max(hi, 0.0);
    }

    const bool vertical = isVertical(d.type);
    const double estimate = vertical ? (r.bottom() - top) : r.width() * 0.75;
    double valueStep = 0;
    const QList<double> valueTicks = niceTicks(lo, hi, std::max(2, int(estimate / (vertical ? 44 : 80))), &valueStep);
    const double vLo = valueTicks.isEmpty() ? lo : valueTicks.first();
    const double vHi = valueTicks.isEmpty() ? hi : valueTicks.last();
    const auto valueFraction = [&](double v) { return vHi == vLo ? 0.5 : (v - vLo) / (vHi - vLo); };
    QStringList valueLabels;
    double valueLabelW = 0;
    for (double t : valueTicks) {
        valueLabels.append(formatNumber(t, valueStep));
        valueLabelW = std::max(valueLabelW, fm.horizontalAdvance(valueLabels.last()));
    }

    double labelW = 0; // 가장 긴 항목 이름
    if (!d.continuous) {
        for (const QString &label : d.labels)
            labelW = std::max(labelW, fm.horizontalAdvance(label));
    }

    if (vertical) {
        const double left = r.left() + valueLabelW + 10;
        const double bottom = r.bottom() - (lineH + 6) - (lineH + 4);
        g.plot = QRectF(left, top, std::max(10.0, r.right() - left), std::max(10.0, bottom - top));
        const QRectF &p = g.plot;
        const auto valueY = [&](double v) { return p.bottom() - valueFraction(v) * p.height(); };
        g.baseline = valueY(std::clamp(0.0, vLo, vHi));
        for (int t = 0; t < valueTicks.size(); ++t) {
            const double y = valueY(valueTicks[t]);
            g.grid.append(QLineF(p.left(), y, p.right(), y));
            g.texts.append({QRectF(r.left(), y - lineH / 2, valueLabelW, lineH), valueLabels[t],
                            int(Qt::AlignRight | Qt::AlignVCenter)});
        }
        g.axes.append(QLineF(p.left(), g.baseline, p.right(), g.baseline));
        // X 이름 (아래 가운데)
        g.texts.append({QRectF(p.left(), r.bottom() - lineH, p.width(), lineH),
                        fm.elidedText(d.xName, Qt::ElideRight, p.width()), int(Qt::AlignHCenter | Qt::AlignVCenter)});
        const double labelTop = p.bottom() + 5;

        // X 자리
        QList<double> xs(n);
        if (d.continuous) {
            double xMin = d.xs.first(), xMax = d.xs.first();
            for (double x : d.xs) {
                xMin = std::min(xMin, x);
                xMax = std::max(xMax, x);
            }
            double xLo = xMin, xHi = xMax;
            QList<double> ticks;
            QStringList tickLabels;
            const int maxTicks = std::max(2, int(p.width() / 110));
            if (d.xKind == Kind::Date) {
                QString format;
                const QList<qint64> t = dateTicks(qint64(xMin), qint64(xMax), maxTicks, &format);
                for (qint64 v : t) {
                    ticks.append(double(v));
                    tickLabels.append(formatDate(v, format));
                }
            } else {
                double step = 0;
                ticks = niceTicks(xMin, xMax, maxTicks, &step);
                for (double v : ticks)
                    tickLabels.append(formatNumber(v, step));
                if (d.type == Type::Scatter && !ticks.isEmpty()) {
                    xLo = ticks.first();
                    xHi = ticks.last();
                }
            }
            const auto xPos = [&](double x) {
                if (xHi == xLo)
                    return p.center().x();
                const double pad = (d.type == Type::Scatter) ? 0 : 0.01 * p.width();
                return p.left() + pad + (x - xLo) / (xHi - xLo) * (p.width() - 2 * pad);
            };
            for (int i = 0; i < n; ++i)
                xs[i] = xPos(d.xs[i]);
            double lastRight = -1e9;
            for (int t = 0; t < ticks.size(); ++t) {
                if (ticks[t] < xLo || ticks[t] > xHi)
                    continue;
                const double x = xPos(ticks[t]);
                const double w = fm.horizontalAdvance(tickLabels[t]) + 4;
                QRectF box = centeredBox(x, labelTop, w, lineH);
                if (box.right() > r.right() + 12)
                    box.moveRight(r.right() + 12);
                if (box.left() < lastRight + 8)
                    continue;
                g.texts.append({box, tickLabels[t], int(Qt::AlignCenter)});
                g.grid.append(QLineF(x, p.top(), x, p.bottom()));
                lastRight = box.right();
            }
        } else {
            const double band = p.width() / n;
            for (int i = 0; i < n; ++i)
                xs[i] = p.left() + band * (i + 0.5);
            const double want = std::min(140.0, labelW) + 10;
            const int every = std::max(1, int(std::ceil(want / band)));
            for (int i = 0; i < n; i += every) {
                const double w = band * every - 6;
                g.texts.append({centeredBox(xs[i], labelTop, w, lineH), fm.elidedText(d.labels[i], Qt::ElideRight, w),
                                int(Qt::AlignCenter)});
            }
            if (d.type == Type::Bar) {
                const int count = d.stacked ? 1 : int(d.series.size());
                const double group = band * (band > 12 ? 0.72 : 0.9);
                const double barW = group / count;
                for (int i = 0; i < n; ++i) {
                    double pos = 0, neg = 0;
                    for (int s = 0; s < d.series.size(); ++s) {
                        const double v = valueAt(d, s, i);
                        if (std::isnan(v))
                            continue;
                        double from = 0, to = v;
                        double x = xs[i] - group / 2 + s * barW;
                        if (d.stacked) {
                            double &acc = v >= 0 ? pos : neg;
                            from = acc;
                            to = acc + v;
                            acc = to;
                            x = xs[i] - group / 2;
                        }
                        const double y1 = valueY(std::clamp(from, vLo, vHi));
                        const double y2 = valueY(std::clamp(to, vLo, vHi));
                        QRectF bar(QPointF(x, std::min(y1, y2)), QPointF(x + barW, std::max(y1, y2)));
                        if (bar.height() < 1 && v != 0)
                            bar.setTop(bar.bottom() - 1);
                        g.bars.append({bar, i, s});
                    }
                }
                return g;
            }
        }

        // 선·영역·점
        QList<double> cumulative(n, 0.0);
        // 쌓을 때 값 하나가 없으면 0으로 두지만, 모든 계열에 값이 없는 점(모니터 추이의 끊긴 자리)에서는 끊는다
        QList<bool> gap(n, false);
        if (d.stacked) {
            for (int i = 0; i < n; ++i) {
                gap[i] = true;
                for (int s = 0; s < d.series.size() && gap[i]; ++s)
                    gap[i] = std::isnan(valueAt(d, s, i));
            }
        }
        for (int s = 0; s < d.series.size(); ++s) {
            QList<QPointF> points, lowers;
            for (int i = 0; i < n; ++i) {
                double v = valueAt(d, s, i);
                if (d.stacked && gap[i]) {
                    points.append(QPointF(xs[i], kNaN));
                    lowers.append(QPointF(xs[i], kNaN));
                } else if (d.stacked) {
                    const double from = cumulative[i];
                    const double to = from + (std::isnan(v) ? 0 : v);
                    cumulative[i] = to;
                    points.append(QPointF(xs[i], valueY(to)));
                    lowers.append(QPointF(xs[i], valueY(from)));
                } else {
                    points.append(QPointF(xs[i], std::isnan(v) ? kNaN : valueY(v)));
                }
            }
            g.lines.append(points);
            if (d.stacked)
                g.lowers.append(lowers);
        }
        return g;
    }

    // 가로 막대: 왼쪽에 항목 이름, 아래에 값
    const double nameW = std::min(r.width() * 0.35, labelW) + 10;
    const double bottom = r.bottom() - (lineH + 6);
    g.plot = QRectF(r.left() + nameW, top, std::max(10.0, r.width() - nameW), std::max(10.0, bottom - top));
    const QRectF &p = g.plot;
    const auto valueX = [&](double v) { return p.left() + valueFraction(v) * p.width(); };
    g.baseline = valueX(std::clamp(0.0, vLo, vHi));
    double lastRight = -1e9;
    for (int t = 0; t < valueTicks.size(); ++t) {
        const double x = valueX(valueTicks[t]);
        g.grid.append(QLineF(x, p.top(), x, p.bottom()));
        const double w = fm.horizontalAdvance(valueLabels[t]) + 4;
        QRectF box = centeredBox(x, p.bottom() + 5, w, lineH);
        if (box.right() > r.right() + 12)
            box.moveRight(r.right() + 12);
        if (box.left() < lastRight + 8)
            continue;
        g.texts.append({box, valueLabels[t], int(Qt::AlignCenter)});
        lastRight = box.right();
    }
    g.axes.append(QLineF(g.baseline, p.top(), g.baseline, p.bottom()));
    const double band = p.height() / n;
    const int every = std::max(1, int(std::ceil((lineH + 2) / band)));
    for (int i = 0; i < n; i += every) {
        const double y = p.top() + band * (i + 0.5);
        g.texts.append({QRectF(r.left(), y - lineH / 2, nameW - 8, lineH),
                        fm.elidedText(d.labels[i], Qt::ElideRight, nameW - 8), int(Qt::AlignRight | Qt::AlignVCenter)});
    }
    const int count = d.stacked ? 1 : int(d.series.size());
    const double group = band * (band > 12 ? 0.72 : 0.9);
    const double barH = group / count;
    for (int i = 0; i < n; ++i) {
        const double cy = p.top() + band * (i + 0.5);
        double pos = 0, neg = 0;
        for (int s = 0; s < d.series.size(); ++s) {
            const double v = valueAt(d, s, i);
            if (std::isnan(v))
                continue;
            double from = 0, to = v;
            double y = cy - group / 2 + s * barH;
            if (d.stacked) {
                double &acc = v >= 0 ? pos : neg;
                from = acc;
                to = acc + v;
                acc = to;
                y = cy - group / 2;
            }
            const double x1 = valueX(std::clamp(from, vLo, vHi));
            const double x2 = valueX(std::clamp(to, vLo, vHi));
            QRectF bar(QPointF(std::min(x1, x2), y), QPointF(std::max(x1, x2), y + barH));
            if (bar.width() < 1 && v != 0)
                bar.setRight(bar.left() + 1);
            g.bars.append({bar, i, s});
        }
    }
    return g;
}

ChartView::Hit ChartView::hitTest(const Geometry &g, const QPointF &pos) const
{
    if (!g.message.isEmpty())
        return {};
    if (m_data.type == Type::Pie) {
        const QPointF v = pos - g.center;
        const double dist = std::hypot(v.x(), v.y());
        if (dist > g.radius + 6)
            return {};
        double angle = std::atan2(-v.y(), v.x()) * 180 / kPi; // 반시계 방향, 0도는 오른쪽
        for (const Slice &slice : g.slices) {
            // 조각은 start에서 시계 방향(span < 0)으로
            double a = angle;
            while (a > slice.start)
                a -= 360;
            while (a <= slice.start - 360)
                a += 360;
            if (a >= slice.start + slice.span)
                return {slice.point, 0};
        }
        return {};
    }
    for (int i = int(g.bars.size()) - 1; i >= 0; --i) {
        if (g.bars[i].rect.adjusted(-1, -1, 1, 1).contains(pos))
            return {g.bars[i].point, g.bars[i].series};
    }
    if (g.lines.isEmpty() || !g.plot.adjusted(-10, -10, 10, 10).contains(pos))
        return {};
    if (m_data.type == Type::Scatter) {
        Hit best;
        double bestDist = 10;
        for (int s = 0; s < g.lines.size(); ++s) {
            for (int i = 0; i < g.lines[s].size(); ++i) {
                const QPointF &pt = g.lines[s][i];
                if (std::isnan(pt.y()))
                    continue;
                const double dist = std::hypot(pt.x() - pos.x(), pt.y() - pos.y());
                if (dist < bestDist) {
                    bestDist = dist;
                    best = {i, s};
                }
            }
        }
        return best;
    }
    // 선·영역: X가 가장 가까운 점 (값이 하나라도 있는 것)
    int best = -1;
    double bestDist = std::numeric_limits<double>::infinity();
    const QList<QPointF> &first = g.lines.first();
    for (int i = 0; i < first.size(); ++i) {
        bool any = false;
        for (int s = 0; s < g.lines.size() && !any; ++s)
            any = !std::isnan(g.lines[s][i].y());
        if (!any)
            continue;
        const double dist = std::abs(first[i].x() - pos.x());
        if (dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    return {best, -1};
}

ChartView::Hit ChartView::hitAt(const QPointF &pos) const
{
    return hitTest(geometry(), pos);
}

QPointF ChartView::pointPosition(int point, int series) const
{
    const Geometry &g = geometry();
    for (const Bar &bar : g.bars) {
        if (bar.point == point && bar.series == series)
            return bar.rect.center();
    }
    if (series >= 0 && series < g.lines.size() && point >= 0 && point < g.lines[series].size())
        return g.lines[series][point];
    for (const Slice &slice : g.slices) {
        if (slice.point == point) {
            const double mid = (slice.start + slice.span / 2) * kPi / 180;
            return g.center + QPointF(std::cos(mid), -std::sin(mid)) * g.radius * 0.6;
        }
    }
    return {kNaN, kNaN};
}

QString ChartView::pointText(int point) const
{
    const Data &d = m_data;
    if (point < 0 || point >= d.labels.size())
        return {};
    QStringList lines;
    if (d.type == Type::Pie) {
        double total = 0;
        for (double v : d.series[0].values)
            total += std::max(0.0, v);
        const double v = d.series[0].values[point];
        lines << d.labels[point]
              << QStringLiteral("%1: %2 (%3%)").arg(d.series[0].name, formatNumber(v),
                                                    QLocale().toString(100.0 * v / total, 'f', 1));
        return lines.join(u'\n');
    }
    lines << QStringLiteral("%1: %2").arg(d.xName, d.labels[point]);
    double total = 0;
    for (const Series &series : d.series) {
        const double v = series.values.value(point, kNaN);
        lines << QStringLiteral("%1: %2").arg(series.name, formatNumber(v));
        if (!std::isnan(v))
            total += v;
    }
    if (d.stacked)
        lines << tr("Total: %1").arg(formatNumber(total));
    return lines.join(u'\n');
}

QString ChartView::toolTipAt(const QPointF &pos) const
{
    const Hit hit = hitAt(pos);
    return pointText(hit.point);
}

void ChartView::paintChart(QPainter &painter, const Geometry &g, const Hit &hover) const
{
    const QPalette pal = palette();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    if (!g.message.isEmpty()) {
        painter.setPen(dimText(pal));
        painter.drawText(QRectF(QPointF(0, 0), g.size).adjusted(20, 20, -20, -20), Qt::AlignCenter | Qt::TextWordWrap,
                         g.message);
        return;
    }
    const Data &d = m_data;
    const bool dark = Theme::current() == Theme::Kind::Dark;
    const auto highlight = [dark](const QColor &c) { return dark ? c.lighter(125) : c.darker(112); };

    // 눈금선과 축
    painter.setPen(QPen(gridColor(pal), 1));
    for (const QLineF &line : g.grid)
        painter.drawLine(line);
    painter.setPen(QPen(axisColor(pal), 1));
    for (const QLineF &line : g.axes)
        painter.drawLine(line);
    painter.setPen(dimText(pal));
    for (const Text &text : g.texts)
        painter.drawText(text.rect, text.flags, text.text);

    // 막대
    for (const Bar &bar : g.bars) {
        QColor c = seriesColor(bar.series);
        const bool hot = hover.point == bar.point && (hover.series == bar.series || d.stacked);
        painter.setPen(Qt::NoPen);
        painter.setBrush(hot ? highlight(c) : c);
        painter.drawRect(bar.rect);
    }

    // 영역
    if (d.type == Type::Area) {
        for (int s = 0; s < g.lines.size(); ++s) {
            QColor fill = seriesColor(s);
            fill.setAlpha(d.stacked ? 150 : 70);
            const QList<QPointF> &pts = g.lines[s];
            // 값이 없는 점에서 끊어 조각마다 칠한다
            int i = 0;
            while (i < pts.size()) {
                while (i < pts.size() && std::isnan(pts[i].y()))
                    ++i;
                int j = i;
                while (j < pts.size() && !std::isnan(pts[j].y()))
                    ++j;
                if (j > i) {
                    QPolygonF poly;
                    for (int k = i; k < j; ++k)
                        poly << pts[k];
                    if (d.stacked) {
                        for (int k = j - 1; k >= i; --k)
                            poly << g.lowers[s][k];
                    } else {
                        poly << QPointF(pts[j - 1].x(), g.baseline) << QPointF(pts[i].x(), g.baseline);
                    }
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(fill);
                    painter.drawPolygon(poly);
                }
                i = j;
            }
        }
    }

    // 선 (영역의 윗선 포함)과 점
    if (d.type == Type::Line || d.type == Type::Area) {
        for (int s = 0; s < g.lines.size(); ++s) {
            const QColor c = seriesColor(s);
            painter.setPen(QPen(c, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            QPainterPath path;
            bool open = false;
            int visible = 0;
            for (const QPointF &pt : g.lines[s]) {
                if (std::isnan(pt.y())) {
                    open = false;
                    continue;
                }
                ++visible;
                if (open)
                    path.lineTo(pt);
                else
                    path.moveTo(pt);
                open = true;
            }
            painter.drawPath(path);
            // 점이 적으면 자리마다 동그라미, 하나뿐이면 꼭
            if (visible <= 60 || visible == 1) {
                painter.setBrush(c);
                painter.setPen(Qt::NoPen);
                for (const QPointF &pt : g.lines[s]) {
                    if (!std::isnan(pt.y()))
                        painter.drawEllipse(pt, 2.6, 2.6);
                }
            }
        }
        if (hover.point >= 0) {
            const double x = g.lines.first().value(hover.point).x();
            painter.setPen(QPen(axisColor(pal), 1, Qt::DashLine));
            painter.drawLine(QPointF(x, g.plot.top()), QPointF(x, g.plot.bottom()));
            for (int s = 0; s < g.lines.size(); ++s) {
                const QPointF pt = g.lines[s].value(hover.point);
                if (std::isnan(pt.y()))
                    continue;
                painter.setPen(QPen(pal.color(QPalette::Base), 2));
                painter.setBrush(seriesColor(s));
                painter.drawEllipse(pt, 4.5, 4.5);
            }
        }
    }
    if (d.type == Type::Scatter) {
        for (int s = 0; s < g.lines.size(); ++s) {
            QColor c = seriesColor(s);
            c.setAlpha(200);
            painter.setPen(Qt::NoPen);
            painter.setBrush(c);
            for (int i = 0; i < g.lines[s].size(); ++i) {
                const QPointF &pt = g.lines[s][i];
                if (std::isnan(pt.y()))
                    continue;
                const bool hot = hover.point == i && hover.series == s;
                if (hot) {
                    painter.setPen(QPen(pal.color(QPalette::Text), 1.5));
                    painter.drawEllipse(pt, 5.5, 5.5);
                    painter.setPen(Qt::NoPen);
                } else {
                    painter.drawEllipse(pt, 3.5, 3.5);
                }
            }
        }
    }

    // 원
    if (d.type == Type::Pie) {
        const QFontMetricsF fm(painter.font());
        for (const Slice &slice : g.slices) {
            const QColor c = seriesColor(slice.point);
            const bool hot = hover.point == slice.point;
            const double mid = (slice.start + slice.span / 2) * kPi / 180;
            const QPointF offset = hot ? QPointF(std::cos(mid), -std::sin(mid)) * 6 : QPointF();
            const QRectF box(g.center.x() - g.radius + offset.x(), g.center.y() - g.radius + offset.y(), 2 * g.radius,
                             2 * g.radius);
            painter.setPen(QPen(pal.color(QPalette::Base), 1.5));
            painter.setBrush(hot ? highlight(c) : c);
            if (std::abs(slice.span) >= 359.99)
                painter.drawEllipse(box);
            else
                painter.drawPie(box, int(std::lround(slice.start * 16)), int(std::lround(slice.span * 16)));
            // 넉넉한 조각에는 비율을 적는다
            if (std::abs(slice.span) >= 18 && g.radius > 40) {
                const QString pct = QLocale().toString(std::abs(slice.span) / 3.6, 'f', 0) + u'%';
                const QPointF at = g.center + offset + QPointF(std::cos(mid), -std::sin(mid)) * g.radius * 0.64;
                const double lum = 0.299 * c.redF() + 0.587 * c.greenF() + 0.114 * c.blueF();
                painter.setPen(lum > 0.6 ? QColor(0x1e, 0x1e, 0x1e) : QColor(Qt::white));
                const double w = fm.horizontalAdvance(pct) + 4;
                painter.drawText(QRectF(at.x() - w / 2, at.y() - fm.height() / 2, w, fm.height()), Qt::AlignCenter, pct);
            }
        }
    }

    // 범례
    for (const LegendItem &item : g.legend) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(item.color);
        painter.drawRoundedRect(item.swatch, 2, 2);
        painter.setPen(pal.color(QPalette::Text));
        painter.drawText(item.textRect, Qt::AlignLeft | Qt::AlignVCenter, item.text);
    }
}

void ChartView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), palette().color(QPalette::Base));
    paintChart(painter, geometry(), m_hover);
}

QImage ChartView::image(qreal scale) const
{
    const QSize logical = size().isEmpty() ? sizeHint() : size();
    QImage image(logical * scale, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(scale);
    image.fill(palette().color(QPalette::Base));
    QPainter painter(&image);
    painter.setFont(font());
    const Geometry g = computeGeometry(QRectF(QPointF(0, 0), QSizeF(logical)), QFontMetricsF(font()));
    paintChart(painter, g, {});
    return image;
}

void ChartView::resizeEvent(QResizeEvent *event)
{
    m_geometry.valid = false;
    QWidget::resizeEvent(event);
}

void ChartView::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::FontChange || event->type() == QEvent::PaletteChange
        || event->type() == QEvent::StyleChange)
        m_geometry.valid = false;
    QWidget::changeEvent(event);
}

void ChartView::mouseMoveEvent(QMouseEvent *event)
{
    const Hit hit = hitAt(event->position());
    if (hit.point != m_hover.point || hit.series != m_hover.series) {
        m_hover = hit;
        update();
    }
    const QString text = pointText(hit.point);
    if (text.isEmpty())
        QToolTip::hideText();
    else
        QToolTip::showText(event->globalPosition().toPoint() + QPoint(12, 12), text, this);
    QWidget::mouseMoveEvent(event);
}

void ChartView::mouseDoubleClickEvent(QMouseEvent *event)
{
    const Hit hit = hitAt(event->position());
    const int row = m_data.rows.value(hit.point, -1);
    if (row >= 0)
        emit rowActivated(row);
    QWidget::mouseDoubleClickEvent(event);
}

void ChartView::leaveEvent(QEvent *event)
{
    if (m_hover.point >= 0) {
        m_hover = {};
        update();
    }
    QToolTip::hideText();
    QWidget::leaveEvent(event);
}
