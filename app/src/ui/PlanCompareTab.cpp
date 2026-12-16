#include "PlanCompareTab.h"

#include "DdlDiffView.h"
#include "PlanView.h"
#include "ScrollHelpers.h"
#include "Theme.h"
#include "core/PlanStore.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cmath>

namespace {

const QString kModeKey = QStringLiteral("planCompare/mode");

QTreeWidget *makeTree(QWidget *parent, const QString &name)
{
    auto *tree = new QTreeWidget(parent);
    tree->setObjectName(name);
    tree->setRootIsDecorated(false);
    tree->setUniformRowHeights(true);
    tree->setItemsExpandable(false);
    tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree->setTextElideMode(Qt::ElideRight);
    tree->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    tree->header()->setStretchLastSection(true);
    enableShiftWheelHorizontalScroll(tree);
    return tree;
}

QColor fillerColor(const QWidget *widget)
{
    QColor color = widget->palette().color(QPalette::Mid);
    color.setAlpha(60);
    return color;
}

} // namespace

PlanCompareTab::PlanCompareTab(PlanStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
{
    m_leftCombo = new QComboBox(this);
    m_leftCombo->setObjectName(QStringLiteral("planCompareLeft"));
    m_rightCombo = new QComboBox(this);
    m_rightCombo->setObjectName(QStringLiteral("planCompareRight"));
    for (QComboBox *combo : {m_leftCombo, m_rightCombo}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(30);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(combo, &QComboBox::currentIndexChanged, this, &PlanCompareTab::refresh);
    }
    m_leftCombo->setToolTip(tr("Plan A (before)"));
    m_rightCombo->setToolTip(tr("Plan B (after)"));
    m_swap = new QToolButton(this);
    m_swap->setObjectName(QStringLiteral("planCompareSwap"));
    m_swap->setText(QStringLiteral("⇄"));
    m_swap->setToolTip(tr("Swap A and B"));
    m_swap->setAutoRaise(true);
    connect(m_swap, &QToolButton::clicked, this, &PlanCompareTab::swap);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("planCompareSummary"));
    m_summary->setWordWrap(true);
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_totals = new QLabel(this);
    m_totals->setObjectName(QStringLiteral("planCompareTotals"));
    m_totals->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont bold = m_totals->font();
    bold.setBold(true);
    m_totals->setFont(bold);

    m_mode = new QComboBox(this);
    m_mode->setObjectName(QStringLiteral("planCompareMode"));
    m_mode->addItem(tr("Steps"), int(Mode::Steps));
    m_mode->addItem(tr("Text"), int(Mode::Text));
    m_mode->setItemData(0, tr("Steps side by side: the same step on the same line"), Qt::ToolTipRole);
    m_mode->setItemData(1, tr("The plan text of the database (DBMS_XPLAN, EXPLAIN) line by line"), Qt::ToolTipRole);
    m_mode->setCurrentIndex(QSettings().value(kModeKey).toInt() == int(Mode::Text) ? 1 : 0);
    connect(m_mode, &QComboBox::activated, this, [this] {
        QSettings().setValue(kModeKey, m_mode->currentData().toInt());
        updateModes();
    });
    m_position = new QLabel(this);
    m_position->setForegroundRole(QPalette::PlaceholderText);
    m_previous = new QToolButton(this);
    m_previous->setArrowType(Qt::UpArrow);
    m_previous->setAutoRaise(true);
    m_previous->setToolTip(tr("Previous difference"));
    m_next = new QToolButton(this);
    m_next->setArrowType(Qt::DownArrow);
    m_next->setAutoRaise(true);
    m_next->setToolTip(tr("Next difference"));
    connect(m_previous, &QToolButton::clicked, this, &PlanCompareTab::previousDifference);
    connect(m_next, &QToolButton::clicked, this, &PlanCompareTab::nextDifference);

    m_leftTitle = new QLabel(this);
    m_rightTitle = new QLabel(this);
    for (QLabel *title : {m_leftTitle, m_rightTitle}) {
        QFont font = title->font();
        font.setBold(true);
        title->setFont(font);
    }
    m_leftTree = makeTree(this, QStringLiteral("planCompareLeftTree"));
    m_rightTree = makeTree(this, QStringLiteral("planCompareRightTree"));
    // 함께 스크롤하고 같은 줄을 고른다 (두 쪽 줄 수가 같다)
    auto sync = [](QTreeWidget *from, QTreeWidget *to) {
        connect(from->verticalScrollBar(), &QScrollBar::valueChanged, to, [to](int value) {
            if (to->verticalScrollBar()->value() != value)
                to->verticalScrollBar()->setValue(value);
        });
        connect(from, &QTreeWidget::currentItemChanged, to, [from, to](QTreeWidgetItem *current) {
            const int row = current ? from->indexOfTopLevelItem(current) : -1;
            if (row < 0 || to->indexOfTopLevelItem(to->currentItem()) == row)
                return;
            const QSignalBlocker blocker(to);
            to->setCurrentItem(to->topLevelItem(row));
        });
    };
    sync(m_leftTree, m_rightTree);
    sync(m_rightTree, m_leftTree);

    auto pane = [this](QLabel *title, QTreeWidget *tree) {
        auto *widget = new QWidget(this);
        auto *layout = new QVBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        layout->addWidget(title);
        layout->addWidget(tree, 1);
        return widget;
    };
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(pane(m_leftTitle, m_leftTree));
    splitter->addWidget(pane(m_rightTitle, m_rightTree));
    m_steps = splitter;

    m_text = new DdlDiffView(this);
    m_text->setHighlighting(false);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(m_steps);
    m_stack->addWidget(m_text);

    auto *choose = new QHBoxLayout;
    choose->addWidget(new QLabel(tr("A:"), this));
    choose->addWidget(m_leftCombo, 1);
    choose->addWidget(m_swap);
    choose->addWidget(new QLabel(tr("B:"), this));
    choose->addWidget(m_rightCombo, 1);

    auto *info = new QHBoxLayout;
    auto *texts = new QVBoxLayout;
    texts->setSpacing(2);
    texts->addWidget(m_summary);
    texts->addWidget(m_totals);
    info->addLayout(texts, 1);
    info->addWidget(new QLabel(tr("Show:"), this), 0, Qt::AlignTop);
    info->addWidget(m_mode, 0, Qt::AlignTop);
    info->addWidget(m_position, 0, Qt::AlignTop);
    info->addWidget(m_previous, 0, Qt::AlignTop);
    info->addWidget(m_next, 0, Qt::AlignTop);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(choose);
    layout->addLayout(info);
    layout->addWidget(m_stack, 1);

    if (m_store)
        connect(m_store, &PlanStore::changed, this, &PlanCompareTab::fillCombos);
    fillCombos();
}

int PlanCompareTab::leftId() const
{
    return m_leftCombo->currentData().toInt();
}

int PlanCompareTab::rightId() const
{
    return m_rightCombo->currentData().toInt();
}

void PlanCompareTab::fillCombos()
{
    const int left = leftId();
    const int right = rightId();
    {
        const QSignalBlocker leftBlocker(m_leftCombo);
        const QSignalBlocker rightBlocker(m_rightCombo);
        for (QComboBox *combo : {m_leftCombo, m_rightCombo}) {
            combo->clear();
            combo->addItem(tr("Choose a plan"), 0);
            if (!m_store)
                continue;
            const QList<PlanEntry> &entries = m_store->entries();
            for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
                combo->addItem(it->label(), it->id);
                combo->setItemData(combo->count() - 1, it->details(), Qt::ToolTipRole);
            }
        }
        m_leftCombo->setCurrentIndex(qMax(0, m_leftCombo->findData(left)));
        m_rightCombo->setCurrentIndex(qMax(0, m_rightCombo->findData(right)));
    }
    refresh();
}

void PlanCompareTab::setPlans(int left, int right)
{
    {
        const QSignalBlocker leftBlocker(m_leftCombo);
        const QSignalBlocker rightBlocker(m_rightCombo);
        m_leftCombo->setCurrentIndex(qMax(0, m_leftCombo->findData(left)));
        m_rightCombo->setCurrentIndex(qMax(0, m_rightCombo->findData(right)));
    }
    refresh();
}

void PlanCompareTab::swap()
{
    setPlans(rightId(), leftId());
}

void PlanCompareTab::setMode(Mode mode)
{
    m_mode->setCurrentIndex(mode == Mode::Text ? 1 : 0);
    updateModes();
}

PlanCompareTab::Mode PlanCompareTab::mode() const
{
    return Mode(m_mode->currentData().toInt());
}

QString PlanCompareTab::formatNumber(double value)
{
    const QLocale locale;
    if (std::floor(value) == value && std::abs(value) < 1e15)
        return locale.toString(qint64(value));
    return locale.toString(value, 'f', std::abs(value) < 10 ? 2 : 1);
}

QString PlanCompareTab::change(double left, double right)
{
    QString text = formatNumber(left) + QStringLiteral(" → ") + formatNumber(right);
    if (left != 0 && left != right) {
        const double percent = (right - left) / std::abs(left) * 100;
        const QString number = QLocale().toString(std::abs(percent), 'f', std::abs(percent) < 10 ? 1 : 0);
        text += QStringLiteral(" (%1%2%)").arg(percent > 0 ? QStringLiteral("+") : QStringLiteral("−"), number);
    }
    return text;
}

QString PlanCompareTab::summaryText() const
{
    return m_summary->text();
}

QString PlanCompareTab::totalsText() const
{
    return m_totals->text();
}

void PlanCompareTab::refresh()
{
    const PlanEntry *left = m_store ? m_store->find(leftId()) : nullptr;
    const PlanEntry *right = m_store ? m_store->find(rightId()) : nullptr;
    m_hasPlans = left && right;
    m_result = m_hasPlans ? PlanDiff::compare(left->plan, right->plan) : PlanDiff::Result();

    auto title = [](const QString &side, const PlanEntry *entry) {
        if (!entry)
            return side;
        return QStringLiteral("%1: %2 · %3 · %4").arg(side, entry->kindText(),
                                                       entry->schema.isEmpty() ? entry->connection
                                                                               : entry->connection + QStringLiteral(" · ") + entry->schema,
                                                       entry->time.toString(QStringLiteral("HH:mm:ss")));
    };
    m_leftTitle->setText(title(QStringLiteral("A"), left));
    m_leftTitle->setToolTip(left ? left->details() : QString());
    m_rightTitle->setText(title(QStringLiteral("B"), right));
    m_rightTitle->setToolTip(right ? right->details() : QString());

    // 무엇이 몇 개 달라졌는지
    QString summary;
    const int stored = m_store ? int(m_store->entries().size()) : 0;
    if (stored == 0) {
        summary = tr("No plans yet. Get plans with Ctrl+E (estimated) or Alt+X (actual) in a query tab, or from Top SQL; "
                     "DBaro keeps the last %1 while it runs.")
                      .arg(PlanStore::kMaxEntries);
    } else if (!m_hasPlans) {
        summary = tr("Choose two plans to compare: A (before) and B (after).");
    } else if (left->id == right->id) {
        summary = tr("A and B are the same plan.");
    } else if (m_result.left.steps.isEmpty() || m_result.right.steps.isEmpty()) {
        summary = tr("These plans have no steps to line up: compare their text.");
    } else if (m_result.identical()) {
        summary = tr("The plans are the same: %n step(s), and their values match.", nullptr, int(m_result.left.steps.size()));
    } else {
        QStringList parts;
        if (m_result.changed)
            parts << tr("%n step(s) with different values", nullptr, m_result.changed);
        if (m_result.replaced)
            parts << tr("%n step(s) replaced by another", nullptr, m_result.replaced);
        if (m_result.removed)
            parts << tr("%n only in A", nullptr, m_result.removed);
        if (m_result.added)
            parts << tr("%n only in B", nullptr, m_result.added);
        summary = tr("A has %1 step(s), B %2: %3.")
                      .arg(m_result.left.steps.size())
                      .arg(m_result.right.steps.size())
                      .arg(parts.join(QStringLiteral(", ")));
    }
    if (m_hasPlans && left->id != right->id && !m_result.left.steps.isEmpty() && !m_result.right.steps.isEmpty()) {
        if (left->actual() != right->actual())
            summary += u'\n' + tr("One is an estimated plan and the other an actual plan: only the columns they share are compared.");
        else if (!m_result.sameColumns())
            summary += u'\n' + tr("The plans have different columns: only the columns they share are compared.");
    }
    m_summary->setText(summary);

    // 계획 전체의 비용·버퍼·시간
    QStringList totals;
    if (m_hasPlans && left->id != right->id) {
        for (const PlanDiff::Total &total : std::as_const(m_result.totals)) {
            if (total.column == u"executionMs")
                totals << tr("Execution %1 ms").arg(change(total.left, total.right));
            else
                totals << QStringLiteral("%1 %2").arg(total.column, change(total.left, total.right));
        }
    }
    m_totals->setText(totals.join(QStringLiteral("   ·   ")));
    m_totals->setVisible(!totals.isEmpty());

    fillTrees();

    if (!m_hasPlans) {
        m_text->showMessage(tr("Choose two plans to compare."));
    } else if (m_result.left.text.isEmpty() || m_result.right.text.isEmpty()) {
        m_text->showMessage(tr("One of the plans has no text form."));
    } else {
        m_text->setTitles(m_leftTitle->text(), m_rightTitle->text());
        m_text->setTexts(m_result.left.text, m_result.right.text, true);
    }

    m_differences = left && right && left->id != right->id ? PlanDiff::differenceStarts(m_result) : QList<int>();
    m_current = -1;
    updateModes();
}

void PlanCompareTab::fillTrees()
{
    m_leftTree->clear();
    m_rightTree->clear();
    fillTree(m_leftTree, m_result.left, true);
    fillTree(m_rightTree, m_result.right, false);
}

void PlanCompareTab::fillTree(QTreeWidget *tree, const PlanDiff::Plan &plan, bool left)
{
    QStringList headers{QStringLiteral("#")};
    headers << plan.columns;
    tree->setColumnCount(int(headers.size()));
    tree->setHeaderLabels(headers);
    if (!m_hasPlans)
        return;

    const QColor changed = Theme::editedCellColor();
    const QColor removed = Theme::deletedRowColor();
    const QColor added = Theme::insertedRowColor();
    const QColor filler = fillerColor(this);
    const PlanDiff::Plan &other = left ? m_result.right : m_result.left;
    QList<QTreeWidgetItem *> items;
    items.reserve(m_result.rows.size());
    for (const PlanDiff::Row &row : std::as_const(m_result.rows)) {
        auto *item = new QTreeWidgetItem;
        const int index = left ? row.left : row.right;
        auto paint = [item, &headers](const QColor &color) {
            for (int column = 0; column < headers.size(); ++column)
                item->setBackground(column, color);
        };
        if (index < 0) {
            paint(filler);
            items << item;
            continue;
        }
        const PlanDiff::Step &step = plan.steps[index];
        item->setText(0, QString::number(step.id));
        item->setTextAlignment(0, Qt::AlignRight | Qt::AlignVCenter);
        for (int column = 0; column < plan.columns.size(); ++column) {
            QString text = step.cells.value(column);
            item->setToolTip(column + 1, text);
            if (column == plan.operationColumn)
                text = QString(step.depth * 2, u' ') + text;
            item->setText(column + 1, text);
            if (PlanView::isNumericColumn(plan.columns.at(column)))
                item->setTextAlignment(column + 1, Qt::AlignRight | Qt::AlignVCenter);
        }
        switch (row.kind) {
        case PlanDiff::Kind::Same:
            break;
        case PlanDiff::Kind::Changed: {
            const QList<int> &mine = left ? row.leftColumns : row.rightColumns;
            const QList<int> &theirs = left ? row.rightColumns : row.leftColumns;
            const PlanDiff::Step &otherStep = other.steps[left ? row.right : row.left];
            for (int k = 0; k < mine.size(); ++k) {
                const int column = mine[k];
                item->setBackground(column + 1, changed);
                const QString a = left ? step.cells.value(column) : otherStep.cells.value(theirs[k]);
                const QString b = left ? otherStep.cells.value(theirs[k]) : step.cells.value(column);
                QString tip;
                if (column == plan.operationColumn && step.depth != otherStep.depth) {
                    tip = tr("The step moved to another level of the plan.");
                } else {
                    const double x = PlanDiff::number(a);
                    const double y = PlanDiff::number(b);
                    tip = !std::isnan(x) && !std::isnan(y) ? tr("A → B: %1").arg(change(x, y)) : tr("A: %1\nB: %2").arg(a, b);
                }
                item->setToolTip(column + 1, tip);
            }
            break;
        }
        case PlanDiff::Kind::Replaced:
            paint(left ? removed : added);
            item->setToolTip(plan.operationColumn + 1, tr("A different step in this place"));
            break;
        case PlanDiff::Kind::Removed:
            paint(removed);
            item->setToolTip(plan.operationColumn + 1, tr("Only in A"));
            break;
        case PlanDiff::Kind::Added:
            paint(added);
            item->setToolTip(plan.operationColumn + 1, tr("Only in B"));
            break;
        }
        items << item;
    }
    tree->addTopLevelItems(items);
    for (int column = 0; column < headers.size(); ++column) {
        tree->resizeColumnToContents(column);
        tree->setColumnWidth(column, qMin(tree->columnWidth(column) + 12, 520));
    }
}

void PlanCompareTab::updateModes()
{
    const bool steps = m_hasPlans && !m_result.left.steps.isEmpty() && !m_result.right.steps.isEmpty();
    const bool text = m_hasPlans && !m_result.left.text.isEmpty() && !m_result.right.text.isEmpty();
    if (auto *model = qobject_cast<QStandardItemModel *>(m_mode->model())) {
        model->item(0)->setEnabled(steps || !text);
        model->item(1)->setEnabled(text);
    }
    if (mode() == Mode::Steps && !steps && text) {
        const QSignalBlocker blocker(m_mode);
        m_mode->setCurrentIndex(1);
    } else if (mode() == Mode::Text && !text) {
        const QSignalBlocker blocker(m_mode);
        m_mode->setCurrentIndex(0);
    }
    const bool showSteps = mode() == Mode::Steps;
    m_stack->setCurrentWidget(showSteps ? m_steps : static_cast<QWidget *>(m_text));
    // 글 보기는 그 안에 이전·다음 차이 단추가 있다
    for (QWidget *widget : {static_cast<QWidget *>(m_position), static_cast<QWidget *>(m_previous), static_cast<QWidget *>(m_next)})
        widget->setVisible(showSteps && m_hasPlans);
    m_previous->setEnabled(!m_differences.isEmpty());
    m_next->setEnabled(!m_differences.isEmpty());
    if (m_differences.isEmpty())
        m_position->setText(m_hasPlans ? tr("No differences") : QString());
    else if (m_current < 0)
        m_position->setText(tr("%n difference(s)", nullptr, int(m_differences.size())));
    else
        m_position->setText(tr("Difference %1 of %2").arg(m_current + 1).arg(m_differences.size()));
}

void PlanCompareTab::goToDifference(int index)
{
    if (m_differences.isEmpty())
        return;
    m_current = (index + int(m_differences.size())) % int(m_differences.size());
    const int row = m_differences[m_current];
    if (QTreeWidgetItem *item = m_leftTree->topLevelItem(row)) {
        m_leftTree->setCurrentItem(item);
        m_leftTree->scrollToItem(item, QAbstractItemView::PositionAtCenter);
    }
    updateModes();
}

void PlanCompareTab::nextDifference()
{
    goToDifference(m_current + 1);
}

void PlanCompareTab::previousDifference()
{
    goToDifference(m_current < 0 ? int(m_differences.size()) - 1 : m_current - 1);
}
