#pragma once

#include "core/PlanDiff.h"

#include <QWidget>

class DdlDiffView;
class PlanStore;
class QComboBox;
class QLabel;
class QStackedWidget;
class QToolButton;
class QTreeWidget;

// 실행 계획 비교 탭 (Query → Compare Plans, 계획 탭의 Compare, Top SQL의 Compare Plans).
// 위의 두 목록에서 앱이 받아 둔 계획(PlanStore) 두 개를 A·B로 고르면 단계를 맞대어 나란히 보인다:
// 같은 단계끼리 같은 줄에 두고(없는 쪽은 빈 줄), 값이 바뀐 칸, 다른 단계로 바뀐 줄, 한쪽에만 있는 단계를 칠한다.
// 위에는 무엇이 몇 개 달라졌는지와 계획 전체의 비용·버퍼·시간 변화. Text로 바꾸면 DB 고유 형식의 계획 글을 줄 단위로 견준다.
class PlanCompareTab : public QWidget
{
    Q_OBJECT

public:
    enum class Mode { Steps, Text };

    explicit PlanCompareTab(PlanStore *store, QWidget *parent = nullptr);

    void setPlans(int left, int right);
    int leftId() const;
    int rightId() const;
    void swap();
    void setMode(Mode mode);
    Mode mode() const;

    const PlanDiff::Result &result() const { return m_result; }
    QString summaryText() const;
    QString totalsText() const;
    int differenceCount() const { return int(m_differences.size()); }
    int currentDifference() const { return m_current; }
    void nextDifference();
    void previousDifference();

    QComboBox *leftCombo() const { return m_leftCombo; }
    QComboBox *rightCombo() const { return m_rightCombo; }
    QComboBox *modeCombo() const { return m_mode; }
    QToolButton *swapButton() const { return m_swap; }
    QTreeWidget *leftTree() const { return m_leftTree; }
    QTreeWidget *rightTree() const { return m_rightTree; }
    DdlDiffView *textView() const { return m_text; }

    // 바뀐 값 칸의 풍선 도움말: A 120 → B 15 (-87.5%)
    static QString change(double left, double right);
    static QString formatNumber(double value);

private:
    void fillCombos();
    void refresh();
    void fillTrees();
    void fillTree(QTreeWidget *tree, const PlanDiff::Plan &plan, bool left);
    void updateModes();
    void goToDifference(int index);

    PlanStore *m_store = nullptr;
    QComboBox *m_leftCombo = nullptr;
    QComboBox *m_rightCombo = nullptr;
    QToolButton *m_swap = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_totals = nullptr;
    QComboBox *m_mode = nullptr;
    QLabel *m_position = nullptr;
    QToolButton *m_previous = nullptr;
    QToolButton *m_next = nullptr;
    QStackedWidget *m_stack = nullptr;
    QWidget *m_steps = nullptr;
    QLabel *m_leftTitle = nullptr;
    QLabel *m_rightTitle = nullptr;
    QTreeWidget *m_leftTree = nullptr;
    QTreeWidget *m_rightTree = nullptr;
    DdlDiffView *m_text = nullptr;
    PlanDiff::Result m_result;
    QList<int> m_differences;
    int m_current = -1;
    bool m_hasPlans = false;
};
