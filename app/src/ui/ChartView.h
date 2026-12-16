#pragma once

#include "core/ResultChart.h"

#include <QColor>
#include <QImage>
#include <QLineF>
#include <QPointF>
#include <QRectF>
#include <QWidget>

class QFontMetricsF;
class QPainter;

// 차트 그리기 (Qt Charts 없이 QPainter로). 막대·가로 막대·선·영역·원·점.
// 마우스를 올리면 그 항목의 값을 툴팁으로 보이고, 두 번 누르면 그 행을 알린다 (결과 표에서 그 행으로).
class ChartView : public QWidget
{
    Q_OBJECT

public:
    explicit ChartView(QWidget *parent = nullptr);

    void setData(const ResultChart::Data &data);
    const ResultChart::Data &data() const { return m_data; }

    // 내보내기용 그림 (배경 포함, scale배 해상도)
    QImage image(qreal scale = 2.0) const;

    struct Hit
    {
        int point = -1;
        int series = -1; // 선·영역은 -1 (그 X의 모든 값)
    };
    Hit hitAt(const QPointF &pos) const;
    QString toolTipAt(const QPointF &pos) const;
    QPointF pointPosition(int point, int series) const; // 테스트용: 항목의 화면 위치 (없으면 NaN)

    static QColor seriesColor(int index);

    QSize sizeHint() const override { return {640, 360}; }
    QSize minimumSizeHint() const override { return {240, 160}; }

signals:
    void rowActivated(int row);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    struct Text
    {
        QRectF rect;
        QString text;
        int flags = 0;
    };
    struct LegendItem
    {
        QRectF swatch;
        QRectF textRect;
        QString text;
        QColor color;
    };
    struct Bar
    {
        QRectF rect;
        int point = -1;
        int series = -1;
    };
    struct Slice
    {
        double start = 0; // 도, 반시계 방향이 +
        double span = 0;
        int point = -1;
    };
    struct Geometry
    {
        bool valid = false;
        QSizeF size;
        QString message;
        QRectF plot;
        QList<Text> texts;
        QList<QLineF> grid;
        QList<QLineF> axes;
        QList<LegendItem> legend;
        QList<Bar> bars;
        QList<QList<QPointF>> lines;  // 계열마다 점 (값이 없으면 y가 NaN)
        QList<QList<QPointF>> lowers; // 쌓은 영역: 아래 경계
        double baseline = 0;
        QPointF center;
        double radius = 0;
        QList<Slice> slices;
    };

    const Geometry &geometry() const;
    Geometry computeGeometry(const QRectF &rect, const QFontMetricsF &fm) const;
    Hit hitTest(const Geometry &g, const QPointF &pos) const;
    void paintChart(QPainter &painter, const Geometry &g, const Hit &hover) const;
    QString pointText(int point) const;

    ResultChart::Data m_data;
    mutable Geometry m_geometry;
    Hit m_hover;
};
