#include "DdlDiffView.h"

#include "SqlHighlighter.h"
#include "Theme.h"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSplitter>
#include <QTextBlock>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QPlainTextEdit *makeEditor(QWidget *parent, const QString &name)
{
    auto *editor = new QPlainTextEdit(parent);
    editor->setObjectName(name);
    editor->setReadOnly(true);
    editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return editor;
}

// 줄 바꿈을 \n 하나로 맞추고 끝의 빈 줄을 뗀다
QStringList linesOf(const QString &text)
{
    QString t = text;
    t.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(u'\r', u'\n');
    while (t.endsWith(u'\n'))
        t.chop(1);
    return t.isEmpty() ? QStringList() : t.split(u'\n');
}

QColor fillerColor(const QWidget *widget)
{
    QColor color = widget->palette().color(QPalette::Mid);
    color.setAlpha(60);
    return color;
}

} // namespace

DdlDiffView::DdlDiffView(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("ddlDiffView"));
    m_leftTitle = new QLabel(tr("Source"), this);
    m_rightTitle = new QLabel(tr("Target"), this);
    for (QLabel *label : {m_leftTitle, m_rightTitle}) {
        QFont font = label->font();
        font.setBold(true);
        label->setFont(font);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    }
    m_info = new QLabel(this);
    m_info->setForegroundRole(QPalette::PlaceholderText);
    m_previous = new QToolButton(this);
    m_previous->setArrowType(Qt::UpArrow);
    m_previous->setAutoRaise(true);
    m_previous->setToolTip(tr("Previous difference"));
    m_next = new QToolButton(this);
    m_next->setArrowType(Qt::DownArrow);
    m_next->setAutoRaise(true);
    m_next->setToolTip(tr("Next difference"));
    connect(m_previous, &QToolButton::clicked, this, &DdlDiffView::previousHunk);
    connect(m_next, &QToolButton::clicked, this, &DdlDiffView::nextHunk);
    // 두 편집기의 줄이 같은 높이에 오도록 제목 줄 높이를 맞춘다 (오른쪽 제목 줄에는 버튼이 있다)
    const int titleHeight = qMax(m_previous->sizeHint().height(), m_leftTitle->sizeHint().height());
    m_leftTitle->setFixedHeight(titleHeight);
    m_rightTitle->setFixedHeight(titleHeight);

    m_left = makeEditor(this, QStringLiteral("ddlDiffLeft"));
    m_right = makeEditor(this, QStringLiteral("ddlDiffRight"));
    m_leftHighlighter = new SqlHighlighter(m_left->document());
    m_rightHighlighter = new SqlHighlighter(m_right->document());
    const bool dark = Theme::current() == Theme::Kind::Dark;
    m_leftHighlighter->setDarkTheme(dark);
    m_rightHighlighter->setDarkTheme(dark);

    // 함께 스크롤 (두 쪽 줄 수가 같다)
    auto sync = [](QScrollBar *from, QScrollBar *to) {
        connect(from, &QScrollBar::valueChanged, to, [to](int value) {
            if (to->value() != value)
                to->setValue(value);
        });
    };
    sync(m_left->verticalScrollBar(), m_right->verticalScrollBar());
    sync(m_right->verticalScrollBar(), m_left->verticalScrollBar());
    sync(m_left->horizontalScrollBar(), m_right->horizontalScrollBar());
    sync(m_right->horizontalScrollBar(), m_left->horizontalScrollBar());

    auto *leftPane = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(2);
    leftLayout->addWidget(m_leftTitle);
    leftLayout->addWidget(m_left, 1);
    auto *rightPane = new QWidget(this);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(2);
    auto *rightHeader = new QHBoxLayout;
    rightHeader->addWidget(m_rightTitle, 1);
    rightHeader->addWidget(m_info);
    rightHeader->addWidget(m_previous);
    rightHeader->addWidget(m_next);
    rightLayout->addLayout(rightHeader);
    rightLayout->addWidget(m_right, 1);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(leftPane);
    splitter->addWidget(rightPane);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(splitter);
    updateInfo();
}

void DdlDiffView::setDialect(SqlDialect dialect)
{
    m_leftHighlighter->setDialect(dialect);
    m_rightHighlighter->setDialect(dialect);
}

void DdlDiffView::setHighlighting(bool on)
{
    m_leftHighlighter->setDocument(on ? m_left->document() : nullptr);
    m_rightHighlighter->setDocument(on ? m_right->document() : nullptr);
}

void DdlDiffView::setTitles(const QString &left, const QString &right)
{
    m_leftTitle->setText(left);
    m_leftTitle->setToolTip(left);
    m_rightTitle->setText(right);
    m_rightTitle->setToolTip(right);
}

void DdlDiffView::setTexts(const QString &left, const QString &right, bool ignoreWhitespace)
{
    const QStringList a = linesOf(left);
    const QStringList b = linesOf(right);
    m_hasLeft = !a.isEmpty();
    m_hasRight = !b.isEmpty();
    m_rows = TextDiff::align(a, b, ignoreWhitespace);
    m_hunks = TextDiff::hunkStarts(m_rows);
    m_current = -1;

    // 두 쪽을 같은 줄 수로: 없는 줄은 빈 줄
    QStringList leftOut;
    QStringList rightOut;
    leftOut.reserve(m_rows.size());
    rightOut.reserve(m_rows.size());
    for (const TextDiff::Row &row : std::as_const(m_rows)) {
        leftOut << (row.left >= 0 ? a.at(row.left) : QString());
        rightOut << (row.right >= 0 ? b.at(row.right) : QString());
    }
    m_left->setPlainText(m_hasLeft ? leftOut.join(u'\n') : QString());
    m_right->setPlainText(m_hasRight ? rightOut.join(u'\n') : QString());
    m_left->setPlaceholderText(m_hasLeft ? QString() : tr("(not in the source)"));
    m_right->setPlaceholderText(m_hasRight ? QString() : tr("(not in the target)"));
    paint();
    updateInfo();
    if (!m_hunks.isEmpty() && m_hasLeft && m_hasRight)
        goToHunk(0);
}

void DdlDiffView::showMessage(const QString &message)
{
    m_rows.clear();
    m_hunks.clear();
    m_current = -1;
    m_hasLeft = m_hasRight = false;
    m_left->clear();
    m_right->clear();
    m_left->setPlaceholderText(message);
    m_right->setPlaceholderText(QString());
    m_left->setExtraSelections({});
    m_right->setExtraSelections({});
    updateInfo();
}

void DdlDiffView::paint()
{
    // 한쪽에만 있는 객체는 칠하지 않는다 (모두 칠하면 읽기 어렵다)
    if (!m_hasLeft || !m_hasRight) {
        m_left->setExtraSelections({});
        m_right->setExtraSelections({});
        return;
    }
    const QColor changed = Theme::editedCellColor();
    const QColor removed = Theme::deletedRowColor();
    const QColor added = Theme::insertedRowColor();
    const QColor filler = fillerColor(this);
    QList<QTextEdit::ExtraSelection> leftMarks;
    QList<QTextEdit::ExtraSelection> rightMarks;
    auto mark = [](QPlainTextEdit *editor, int line, const QColor &color) {
        QTextEdit::ExtraSelection selection;
        selection.cursor = QTextCursor(editor->document()->findBlockByNumber(line));
        selection.format.setBackground(color);
        selection.format.setProperty(QTextFormat::FullWidthSelection, true);
        return selection;
    };
    for (int i = 0; i < m_rows.size(); ++i) {
        switch (m_rows[i].kind) {
        case TextDiff::Kind::Same:
            break;
        case TextDiff::Kind::Changed:
            leftMarks << mark(m_left, i, changed);
            rightMarks << mark(m_right, i, changed);
            break;
        case TextDiff::Kind::Removed:
            leftMarks << mark(m_left, i, removed);
            rightMarks << mark(m_right, i, filler);
            break;
        case TextDiff::Kind::Added:
            leftMarks << mark(m_left, i, filler);
            rightMarks << mark(m_right, i, added);
            break;
        }
    }
    m_left->setExtraSelections(leftMarks);
    m_right->setExtraSelections(rightMarks);
}

int DdlDiffView::changedLines() const
{
    return m_hasLeft && m_hasRight ? TextDiff::changedRows(m_rows) : 0;
}

QString DdlDiffView::infoText() const
{
    return m_info->text();
}

void DdlDiffView::updateInfo()
{
    const bool both = m_hasLeft && m_hasRight;
    const int count = both ? int(m_hunks.size()) : 0;
    if (!both)
        m_info->clear();
    else if (count == 0)
        m_info->setText(tr("No differences"));
    else if (m_current >= 0)
        m_info->setText(tr("Difference %1 of %2 · %n line(s)", nullptr, changedLines()).arg(m_current + 1).arg(count));
    else
        m_info->setText(tr("%n difference(s)", nullptr, count) + QStringLiteral(" · ") + tr("%n line(s)", nullptr, changedLines()));
    m_previous->setEnabled(count > 0);
    m_next->setEnabled(count > 0);
}

void DdlDiffView::goToHunk(int index)
{
    if (m_hunks.isEmpty() || !m_hasLeft || !m_hasRight)
        return;
    m_current = (index % int(m_hunks.size()) + int(m_hunks.size())) % int(m_hunks.size());
    const int line = m_hunks.at(m_current);
    // 바뀐 곳 위로 두어 줄 남기고 보인다
    const int top = qMax(0, line - 3);
    m_left->verticalScrollBar()->setValue(top);
    QTextCursor cursor(m_left->document()->findBlockByNumber(line));
    m_left->setTextCursor(cursor);
    QTextCursor rightCursor(m_right->document()->findBlockByNumber(line));
    m_right->setTextCursor(rightCursor);
    m_left->verticalScrollBar()->setValue(top);
    updateInfo();
}

void DdlDiffView::nextHunk()
{
    goToHunk(m_current + 1);
}

void DdlDiffView::previousHunk()
{
    goToHunk(m_current < 0 ? int(m_hunks.size()) - 1 : m_current - 1);
}
