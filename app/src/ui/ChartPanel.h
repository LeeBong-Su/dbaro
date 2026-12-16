#pragma once

#include "core/ResultChart.h"

#include <QWidget>

class ChartView;
class QCheckBox;
class QComboBox;
class QLabel;
class QMenu;
class QToolButton;

// 결과 창의 차트 화면: 위에 차트 종류·X·값 컬럼·쌓기와 그림 복사·저장, 아래에 차트.
// 결과가 바뀌면 처음에는 알아서 고르고(ResultChart::suggest), 같은 컬럼의 결과를 다시 받으면 고른 것을 그대로 둔다.
class ChartPanel : public QWidget
{
    Q_OBJECT

public:
    explicit ChartPanel(QWidget *parent = nullptr);

    // 새 결과의 컬럼. 앞 결과와 같은 컬럼이면 고른 것을 그대로 쓴다
    void beginResult(const QStringList &names);
    void setTable(const ResultChart::Table &table);
    const ResultChart::Table &table() const { return m_table; }
    const QList<ResultChart::Kind> &kinds() const { return m_kinds; }

    ResultChart::Spec spec() const { return m_spec; }
    void setSpec(const ResultChart::Spec &spec);

    QImage image() const;
    void copyImage();
    void saveImage();

    ChartView *view() const { return m_view; }
    QComboBox *typeBox() const { return m_type; }
    QComboBox *xBox() const { return m_x; }
    QToolButton *valuesButton() const { return m_values; }
    QMenu *valuesMenu() const { return m_valuesMenu; }
    QCheckBox *stackedBox() const { return m_stacked; }
    QLabel *noteLabel() const { return m_note; }

signals:
    void rowActivated(int row); // 표에서의 행 위치 (화면 순서)

private:
    void updateControls();
    void redraw();
    void userChanged();

    ResultChart::Table m_table;
    QList<ResultChart::Kind> m_kinds;
    ResultChart::Spec m_spec;
    bool m_specChosen = false;
    QStringList m_names;
    bool m_updating = false;

    QComboBox *m_type = nullptr;
    QComboBox *m_x = nullptr;
    QToolButton *m_values = nullptr;
    QMenu *m_valuesMenu = nullptr;
    QCheckBox *m_stacked = nullptr;
    QLabel *m_note = nullptr;
    QToolButton *m_copy = nullptr;
    QToolButton *m_save = nullptr;
    ChartView *m_view = nullptr;
};
