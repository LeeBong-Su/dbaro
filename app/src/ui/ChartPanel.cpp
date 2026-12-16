#include "ChartPanel.h"

#include "ChartView.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QToolButton>
#include <QVBoxLayout>

using namespace ResultChart;

namespace {

const auto kLastDirKey = QStringLiteral("chart/lastDirectory");

// 값 컬럼 목록: 체크해도 닫히지 않아 여러 개를 이어서 고를 수 있다
class StayOpenMenu : public QMenu
{
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        QAction *action = actionAt(event->position().toPoint());
        if (action && action->isCheckable() && action->isEnabled()) {
            action->trigger();
            return;
        }
        QMenu::mouseReleaseEvent(event);
    }
};

} // namespace

ChartPanel::ChartPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("chartPanel"));

    auto *bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("chartBar"));
    auto *row = new QHBoxLayout(bar);
    row->setContentsMargins(8, 4, 8, 4);
    row->setSpacing(6);

    m_type = new QComboBox(bar);
    m_type->setObjectName(QStringLiteral("chartType"));
    for (Type type : types())
        m_type->addItem(typeName(type), int(type));
    m_type->setToolTip(tr("Kind of chart"));

    auto *xLabel = new QLabel(tr("X:"), bar);
    m_x = new QComboBox(bar);
    m_x->setObjectName(QStringLiteral("chartX"));
    m_x->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_x->setMinimumContentsLength(10);
    m_x->setMaximumWidth(260);
    m_x->setToolTip(tr("Column for the categories or the horizontal axis"));
    xLabel->setBuddy(m_x);

    m_values = new QToolButton(bar);
    m_values->setObjectName(QStringLiteral("chartValues"));
    m_values->setPopupMode(QToolButton::InstantPopup);
    m_values->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_valuesMenu = new StayOpenMenu(m_values);
    m_values->setMenu(m_valuesMenu);

    m_stacked = new QCheckBox(tr("Stacked"), bar);
    m_stacked->setObjectName(QStringLiteral("chartStacked"));
    m_stacked->setToolTip(tr("Stack the values of each category on top of each other"));

    m_note = new QLabel(bar);
    m_note->setObjectName(QStringLiteral("chartNote"));
    m_note->setForegroundRole(QPalette::PlaceholderText);

    m_copy = new QToolButton(bar);
    m_copy->setObjectName(QStringLiteral("chartCopy"));
    m_copy->setText(tr("Copy Image"));
    m_copy->setToolTip(tr("Copy the chart to the clipboard as a picture"));
    m_save = new QToolButton(bar);
    m_save->setObjectName(QStringLiteral("chartSave"));
    m_save->setText(tr("Save Image..."));
    m_save->setToolTip(tr("Save the chart as a PNG file"));

    row->addWidget(m_type);
    row->addSpacing(6);
    row->addWidget(xLabel);
    row->addWidget(m_x);
    row->addSpacing(6);
    row->addWidget(m_values);
    row->addWidget(m_stacked);
    row->addStretch(1);
    row->addWidget(m_note);
    row->addSpacing(6);
    row->addWidget(m_copy);
    row->addWidget(m_save);

    m_view = new ChartView(this);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(bar);
    layout->addWidget(m_view, 1);

    connect(m_type, &QComboBox::currentIndexChanged, this, [this] {
        if (m_updating)
            return;
        m_spec.type = Type(m_type->currentData().toInt());
        if (!canStack(m_spec.type))
            m_spec.stacked = false;
        userChanged();
    });
    connect(m_x, &QComboBox::currentIndexChanged, this, [this] {
        if (m_updating)
            return;
        m_spec.x = m_x->currentData().toInt();
        m_spec.y.removeAll(m_spec.x);
        userChanged();
    });
    connect(m_stacked, &QCheckBox::toggled, this, [this](bool on) {
        if (m_updating)
            return;
        m_spec.stacked = on;
        userChanged();
    });
    connect(m_copy, &QToolButton::clicked, this, &ChartPanel::copyImage);
    connect(m_save, &QToolButton::clicked, this, &ChartPanel::saveImage);
    connect(m_view, &ChartView::rowActivated, this, &ChartPanel::rowActivated);

    updateControls();
    redraw();
}

void ChartPanel::beginResult(const QStringList &names)
{
    if (names != m_names) {
        m_names = names;
        m_specChosen = false;
        m_spec = {};
    }
    m_table = {};
    m_kinds.clear();
    updateControls();
    redraw();
}

void ChartPanel::setTable(const Table &table)
{
    if (table.names != m_names) { // beginResult 없이 다른 컬럼의 표가 오면 새 결과로 본다
        m_names = table.names;
        m_specChosen = false;
        m_spec = {};
    }
    m_table = table;
    m_kinds = classify(table);
    if (!m_specChosen) {
        if (!table.rows.isEmpty()) {
            m_spec = suggest(table, m_kinds);
            m_specChosen = true;
        }
    } else {
        m_spec = fit(m_spec, table, m_kinds);
    }
    updateControls();
    redraw();
}

void ChartPanel::setSpec(const Spec &spec)
{
    m_spec = fit(spec, m_table, m_kinds);
    m_specChosen = true;
    updateControls();
    redraw();
}

void ChartPanel::userChanged()
{
    m_specChosen = true;
    m_spec = fit(m_spec, m_table, m_kinds);
    updateControls();
    redraw();
}

void ChartPanel::updateControls()
{
    m_updating = true;
    const bool hasColumns = !m_table.names.isEmpty();
    for (QWidget *w : {static_cast<QWidget *>(m_type), static_cast<QWidget *>(m_x), static_cast<QWidget *>(m_values)})
        w->setEnabled(hasColumns);

    m_type->setCurrentIndex(m_type->findData(int(m_spec.type)));

    m_x->clear();
    m_x->addItem(tr("(Row number)"), -1);
    for (int c = 0; c < m_table.names.size(); ++c)
        m_x->addItem(m_table.names[c], c);
    m_x->setCurrentIndex(std::max(0, m_x->findData(m_spec.x)));

    m_valuesMenu->clear();
    QStringList chosen;
    for (int c = 0; c < m_table.names.size(); ++c) {
        if (m_kinds.value(c) != Kind::Number || c == m_spec.x)
            continue;
        QAction *action = m_valuesMenu->addAction(m_table.names[c]);
        action->setCheckable(true);
        action->setChecked(m_spec.y.contains(c));
        connect(action, &QAction::toggled, this, [this, c](bool on) {
            if (m_updating)
                return;
            if (on && !m_spec.y.contains(c)) {
                m_spec.y.append(c);
                std::sort(m_spec.y.begin(), m_spec.y.end()); // 컬럼 순서대로
            } else if (!on) {
                m_spec.y.removeAll(c);
            }
            userChanged();
        });
    }
    if (m_valuesMenu->isEmpty()) {
        QAction *none = m_valuesMenu->addAction(tr("No column holds numbers"));
        none->setEnabled(false);
    }
    for (int c : std::as_const(m_spec.y))
        chosen.append(m_table.names.value(c));
    QString text = chosen.isEmpty() ? tr("Values: none") : tr("Values: %1").arg(chosen.join(QStringLiteral(", ")));
    m_values->setText(m_values->fontMetrics().elidedText(text, Qt::ElideRight, 260) + QStringLiteral("  ▾"));
    m_values->setToolTip(tr("Columns to draw as values (pick several to compare them)")
                         + (chosen.isEmpty() ? QString() : QStringLiteral("\n") + chosen.join(QStringLiteral(", "))));

    m_stacked->setEnabled(canStack(m_spec.type) && m_spec.y.size() >= 2);
    m_stacked->setChecked(m_spec.stacked);
    m_updating = false;
}

void ChartPanel::redraw()
{
    const Data data = build(m_table, m_kinds, m_spec);
    m_view->setData(data);

    QStringList notes;
    const QLocale locale;
    if (data.problem.isEmpty() && data.usedRows < data.totalRows)
        notes << tr("First %1 of %2 rows").arg(locale.toString(data.usedRows), locale.toString(data.totalRows));
    if (m_table.more)
        notes << tr("Loaded rows only (Fetch All for the rest)");
    if (data.skippedRows > 0)
        notes << tr("%n row(s) without an X value left out", nullptr, data.skippedRows);
    if (m_spec.type == Type::Pie && m_spec.y.size() > 1)
        notes << tr("A pie shows the first value column");
    m_note->setText(notes.join(QStringLiteral(" · ")));

    const bool canExport = !data.isEmpty();
    m_copy->setEnabled(canExport);
    m_save->setEnabled(canExport);
}

QImage ChartPanel::image() const
{
    return m_view->image(2.0);
}

void ChartPanel::copyImage()
{
    QGuiApplication::clipboard()->setImage(image());
}

void ChartPanel::saveImage()
{
    QSettings settings;
    QString dir = settings.value(kLastDirKey).toString();
    if (dir.isEmpty() || !QDir(dir).exists())
        dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Chart Image"), QDir(dir).filePath(QStringLiteral("chart.png")),
                                                      tr("PNG image (*.png)"));
    if (path.isEmpty())
        return;
    settings.setValue(kLastDirKey, QFileInfo(path).absolutePath());
    if (!image().save(path, "PNG"))
        QMessageBox::warning(this, tr("Save Chart Image"), tr("Could not save %1.").arg(QDir::toNativeSeparators(path)));
}
