#include "SourceSearchTab.h"
#include "QuerySession.h"
#include "Theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTextBlock>
#include <QVBoxLayout>

namespace {

enum Column { SchemaColumn, NameColumn, TypeColumn, LineColumn, TextColumn };

QTableWidgetItem *item(const QString &text)
{
    auto *cell = new QTableWidgetItem(text);
    cell->setToolTip(text);
    return cell;
}

} // namespace

// 찾은 글에 바탕색을 칠해 보이는 칸 (소스 줄)
class MatchDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QString term;
    bool matchCase = false;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QString text = opt.text;
        opt.text.clear();
        const QWidget *widget = opt.widget;
        QStyle *style = widget ? widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);

        const QRect rect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget).adjusted(3, 0, -3, 0);
        const QFontMetrics metrics(opt.font);
        const int baseline = rect.top() + (rect.height() + metrics.ascent() - metrics.descent()) / 2;
        const bool selected = opt.state & QStyle::State_Selected;
        const QColor normal = selected ? opt.palette.highlightedText().color() : opt.palette.text().color();

        painter->save();
        painter->setClipRect(rect);
        painter->setFont(opt.font);
        int x = rect.left();
        int from = 0;
        const Qt::CaseSensitivity cs = matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
        while (x < rect.right()) {
            const int at = term.isEmpty() ? -1 : int(text.indexOf(term, from, cs));
            const QString before = text.mid(from, at < 0 ? -1 : at - from);
            painter->setPen(normal);
            painter->drawText(x, baseline, before);
            x += metrics.horizontalAdvance(before);
            if (at < 0)
                break;
            const QString match = text.mid(at, term.size());
            const int width = metrics.horizontalAdvance(match);
            painter->fillRect(QRect(x, rect.top() + 2, width, rect.height() - 4), Theme::searchMatchColor());
            painter->setPen(opt.palette.text().color());
            painter->drawText(x, baseline, match);
            x += width;
            from = at + int(term.size());
        }
        painter->restore();
    }
};

SourceSearchTab::SourceSearchTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent)
    : QWidget(parent)
    , m_profile(profile)
    , m_schema(schema)
{
    setObjectName(QStringLiteral("sourceSearchTab"));
    m_session = new QuerySession(engine, this);
    connect(m_session, &QuerySession::message, this, [this](const QString &line, bool isError) {
        if (isError)
            setStatus(line, true);
    });

    m_text = new QLineEdit(this);
    m_text->setObjectName(QStringLiteral("sourceSearchText"));
    m_text->setPlaceholderText(tr("Text to find in procedures, functions, packages, triggers and views"));
    m_text->setClearButtonEnabled(true);
    connect(m_text, &QLineEdit::returnPressed, this, &SourceSearchTab::search);
    connect(m_text, &QLineEdit::textChanged, this, &SourceSearchTab::updateButtons);
    m_searchButton = new QPushButton(tr("Search"), this);
    m_searchButton->setObjectName(QStringLiteral("sourceSearchButton"));
    m_searchButton->setDefault(true);
    connect(m_searchButton, &QPushButton::clicked, this, &SourceSearchTab::search);
    m_cancelButton = new QPushButton(tr("Cancel"), this);
    m_cancelButton->setObjectName(QStringLiteral("sourceSearchCancel"));
    connect(m_cancelButton, &QPushButton::clicked, this, &SourceSearchTab::cancel);

    auto *findRow = new QHBoxLayout;
    findRow->addWidget(new QLabel(tr("Find:"), this));
    findRow->addWidget(m_text, 1);
    findRow->addWidget(m_searchButton);
    findRow->addWidget(m_cancelButton);

    m_schemaBox = new QComboBox(this);
    m_schemaBox->setObjectName(QStringLiteral("sourceSearchSchema"));
    m_schemaBox->setMinimumContentsLength(16);
    m_schemaBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_schemaBox->addItem(tr("(All schemas)"), QString());
    if (!m_schema.isEmpty())
        m_schemaBox->addItem(m_schema, m_schema);
    m_schemaBox->setCurrentIndex(m_schemaBox->findData(m_schema));
    connect(m_schemaBox, &QComboBox::activated, this, [this](int index) { m_schema = m_schemaBox->itemData(index).toString(); });
    m_matchCase = new QCheckBox(tr("Match case"), this);
    m_matchCase->setObjectName(QStringLiteral("sourceSearchMatchCase"));
    m_wholeWord = new QCheckBox(tr("Whole word"), this);
    m_wholeWord->setObjectName(QStringLiteral("sourceSearchWholeWord"));

    const bool oracle = profile.type == DbType::Oracle || profile.type == DbType::Tibero;
    const bool mysql = profile.type == DbType::MySQL || profile.type == DbType::MariaDB;
    m_groups.append({QStringLiteral("routines"), tr("Procedures, functions"), {QStringLiteral("PROCEDURE"), QStringLiteral("FUNCTION")}});
    if (oracle)
        m_groups.append({QStringLiteral("packages"), tr("Packages"), {QStringLiteral("PACKAGE"), QStringLiteral("PACKAGE BODY")}});
    if (oracle || mysql)
        m_groups.append({QStringLiteral("triggers"), tr("Triggers"), {QStringLiteral("TRIGGER")}});
    if (oracle)
        m_groups.append({QStringLiteral("types"), tr("Types"), {QStringLiteral("TYPE"), QStringLiteral("TYPE BODY")}});
    m_groups.append({QStringLiteral("views"), mysql ? tr("Views") : tr("Views, materialized views"),
                     mysql ? QStringList{QStringLiteral("VIEW")} : QStringList{QStringLiteral("VIEW"), QStringLiteral("MATERIALIZED VIEW")}});
    if (mysql)
        m_groups.append({QStringLiteral("events"), tr("Events"), {QStringLiteral("EVENT")}});

    auto *optionRow = new QHBoxLayout;
    optionRow->addWidget(new QLabel(tr("Schema:"), this));
    optionRow->addWidget(m_schemaBox);
    optionRow->addSpacing(8);
    optionRow->addWidget(m_matchCase);
    optionRow->addWidget(m_wholeWord);
    optionRow->addSpacing(12);
    optionRow->addWidget(new QLabel(tr("In:"), this));
    for (TypeGroup &group : m_groups) {
        group.box = new QCheckBox(group.label, this);
        group.box->setObjectName(QStringLiteral("sourceSearchType_") + group.key);
        group.box->setChecked(true);
        connect(group.box, &QCheckBox::toggled, this, &SourceSearchTab::updateButtons);
        optionRow->addWidget(group.box);
    }
    optionRow->addStretch(1);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("sourceSearchStatus"));
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_results = new QTableWidget(0, 5, this);
    m_results->setObjectName(QStringLiteral("sourceSearchResults"));
    m_results->setHorizontalHeaderLabels({tr("Schema"), tr("Object"), tr("Type"), tr("Line", "line number in the source"), tr("Text")});
    m_results->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_results->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_results->setSelectionMode(QAbstractItemView::SingleSelection);
    m_results->setWordWrap(false);
    m_results->verticalHeader()->hide();
    m_results->verticalHeader()->setDefaultSectionSize(m_results->fontMetrics().height() + 6);
    m_results->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_results->horizontalHeader()->setStretchLastSection(true);
    m_results->setSortingEnabled(true);
    m_delegate = new MatchDelegate(m_results);
    m_results->setItemDelegateForColumn(TextColumn, m_delegate);
    connect(m_results, &QTableWidget::itemSelectionChanged, this, &SourceSearchTab::updateButtons);
    connect(m_results, &QTableWidget::cellActivated, this, [this](int row) { openRow(row); });

    m_openButton = new QPushButton(tr("Open Source"), this);
    m_openButton->setObjectName(QStringLiteral("sourceSearchOpen"));
    m_openButton->setToolTip(tr("Open the source of the selected object in a query tab at this line (double-click, Enter)"));
    connect(m_openButton, &QPushButton::clicked, this, [this] { openRow(m_results->currentRow()); });
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_openButton);
    buttons->addStretch(1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addLayout(findRow);
    layout->addLayout(optionRow);
    layout->addWidget(m_status);
    layout->addWidget(m_results, 1);
    layout->addLayout(buttons);

    setStatus(tr("Lines of stored source that contain the text. Double-click a line to open the source there."));
    updateButtons();
}

SourceSearchTab::~SourceSearchTab()
{
    // 세션은 끊으면서 신호를 보낸다: 이 탭의 멤버가 없어지기 전에 먼저 지운다
    m_session->disconnect(this);
    delete m_session;
    m_session = nullptr;
}

void SourceSearchTab::start(const ConnectSpec &spec)
{
    m_spec = spec;
    m_started = true;
    loadSchemas();
    if (!m_text->text().trimmed().isEmpty())
        search();
}

void SourceSearchTab::setSearchText(const QString &text)
{
    m_text->setText(text);
}

QString SourceSearchTab::searchText() const
{
    return m_text->text();
}

void SourceSearchTab::setSchema(const QString &schema)
{
    m_schema = schema;
    int index = m_schemaBox->findData(schema);
    if (index < 0) {
        m_schemaBox->addItem(schema, schema);
        index = m_schemaBox->count() - 1;
    }
    m_schemaBox->setCurrentIndex(index);
}

QString SourceSearchTab::schema() const
{
    return m_schema;
}

void SourceSearchTab::focusSearchText()
{
    m_text->setFocus();
    m_text->selectAll();
}

QStringList SourceSearchTab::typeGroups() const
{
    QStringList keys;
    for (const TypeGroup &group : m_groups)
        keys << group.key;
    return keys;
}

void SourceSearchTab::setTypeGroupChecked(const QString &key, bool checked)
{
    for (const TypeGroup &group : std::as_const(m_groups)) {
        if (group.key == key)
            group.box->setChecked(checked);
    }
}

QString SourceSearchTab::statusText() const
{
    return m_status->text();
}

void SourceSearchTab::setStatus(const QString &text, bool error)
{
    m_status->setText(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
    m_status->setToolTip(error ? text : QString());
}

void SourceSearchTab::showError(const EngineError &error)
{
    setStatus(tr("Could not search: %1").arg(error.message.section(u'\n', 0, 0)), true);
    m_status->setToolTip(error.message);
}

void SourceSearchTab::updateButtons()
{
    bool anyType = false;
    for (const TypeGroup &group : std::as_const(m_groups))
        anyType = anyType || group.box->isChecked();
    m_searchButton->setEnabled(!m_searching && anyType && !m_text->text().trimmed().isEmpty());
    m_cancelButton->setVisible(m_searching);
    m_openButton->setEnabled(m_results->currentRow() >= 0 && !m_results->selectedItems().isEmpty());
}

void SourceSearchTab::connectThen(std::function<void()> work)
{
    if (m_session->isConnected()) {
        work();
        return;
    }
    if (m_session->isConnecting()) {
        m_session->whenConnected([work](bool ok) {
            if (ok)
                work();
        });
        return;
    }
    setStatus(tr("Connecting..."));
    QPointer<SourceSearchTab> self(this);
    m_session->connectTo(m_spec, m_profile.id, [self, work](bool ok) {
        if (!self)
            return;
        if (ok) {
            work();
        } else if (self->m_searching) {
            self->m_searching = false;
            self->updateButtons();
        }
    });
}

void SourceSearchTab::loadSchemas()
{
    QPointer<SourceSearchTab> self(this);
    connectThen([self] {
        if (!self)
            return;
        self->m_session->call(QStringLiteral("metaSchemas"), {}, [self](const QCborMap &result, const EngineError &error) {
            if (!self || error.isError())
                return;
            const QString current = self->m_schema;
            QSignalBlocker block(self->m_schemaBox);
            self->m_schemaBox->clear();
            self->m_schemaBox->addItem(tr("(All schemas)"), QString());
            for (const QCborValue &name : result.value(QStringLiteral("names")).toArray())
                self->m_schemaBox->addItem(name.toString(), name.toString());
            int index = self->m_schemaBox->findData(current);
            if (index < 0) {
                self->m_schemaBox->addItem(current, current);
                index = self->m_schemaBox->count() - 1;
            }
            self->m_schemaBox->setCurrentIndex(index);
        });
    });
}

void SourceSearchTab::search()
{
    if (!m_started || m_searching)
        return;
    const QString term = m_text->text();
    if (term.trimmed().isEmpty()) {
        setStatus(tr("Enter the text to search for."), true);
        return;
    }
    QCborArray types;
    for (const TypeGroup &group : std::as_const(m_groups)) {
        if (group.box->isChecked()) {
            for (const QString &type : group.types)
                types.append(type);
        }
    }
    if (types.isEmpty()) {
        setStatus(tr("Choose at least one kind of object to search."), true);
        return;
    }
    QCborMap params;
    params.insert(QStringLiteral("text"), term);
    if (!m_schema.isEmpty())
        params.insert(QStringLiteral("schema"), m_schema);
    params.insert(QStringLiteral("matchCase"), m_matchCase->isChecked());
    params.insert(QStringLiteral("wholeWord"), m_wholeWord->isChecked());
    params.insert(QStringLiteral("types"), types);
    m_searching = true;
    m_lastTerm = term;
    m_lastMatchCase = m_matchCase->isChecked();
    updateButtons();
    QPointer<SourceSearchTab> self(this);
    connectThen([self, params] {
        if (!self)
            return;
        self->setStatus(self->m_schema.isEmpty() ? tr("Searching all schemas...") : tr("Searching %1...").arg(self->m_schema));
        self->m_session->call(QStringLiteral("searchSource"), params, [self](const QCborMap &result, const EngineError &error) {
            if (!self)
                return;
            self->m_searching = false;
            if (error.isError()) {
                self->showError(error);
                self->updateButtons();
                emit self->searchFinished(-1);
                return;
            }
            self->showResults(result);
            self->updateButtons();
            emit self->searchFinished(int(self->m_hits.size()));
        });
    });
}

void SourceSearchTab::cancel()
{
    if (!m_searching)
        return;
    setStatus(tr("Cancelling..."));
    m_session->interrupt();
}

void SourceSearchTab::showResults(const QCborMap &result)
{
    m_hits.clear();
    for (const QCborValue &value : result.value(QStringLiteral("matches")).toArray()) {
        const QCborMap m = value.toMap();
        m_hits.append({m.value(QStringLiteral("schema")).toString(), m.value(QStringLiteral("name")).toString(),
                       m.value(QStringLiteral("type")).toString(), int(m.value(QStringLiteral("line")).toInteger()),
                       int(m.value(QStringLiteral("column")).toInteger()), m.value(QStringLiteral("text")).toString()});
    }
    m_delegate->term = m_lastTerm;
    m_delegate->matchCase = m_lastMatchCase;

    m_results->setSortingEnabled(false);
    {
        QSignalBlocker block(m_results);
        m_results->clearContents();
        m_results->setRowCount(int(m_hits.size()));
        for (int row = 0; row < m_hits.size(); ++row) {
            const Hit &hit = m_hits.at(row);
            auto *schemaItem = item(hit.schema);
            schemaItem->setData(Qt::UserRole, row);
            m_results->setItem(row, SchemaColumn, schemaItem);
            m_results->setItem(row, NameColumn, item(hit.name));
            m_results->setItem(row, TypeColumn, item(hit.type));
            auto *lineItem = new QTableWidgetItem;
            lineItem->setData(Qt::DisplayRole, hit.line);
            m_results->setItem(row, LineColumn, lineItem);
            QString shown = hit.text;
            shown.replace(u'\t', QStringLiteral("    "));
            auto *textItem = new QTableWidgetItem(shown.trimmed());
            textItem->setToolTip(shown.trimmed());
            m_results->setItem(row, TextColumn, textItem);
        }
    }
    m_results->setSortingEnabled(true);
    m_results->resizeColumnsToContents();
    for (int column = SchemaColumn; column < TextColumn; ++column)
        m_results->setColumnWidth(column, qMin(m_results->columnWidth(column) + 12, 320));
    if (!m_hits.isEmpty())
        m_results->selectRow(0);

    const int objects = int(result.value(QStringLiteral("objects")).toInteger());
    const qint64 elapsed = result.value(QStringLiteral("elapsedMs")).toInteger();
    QString text;
    if (m_hits.isEmpty())
        text = tr("No source contains \"%1\" (%2 ms).").arg(m_lastTerm).arg(elapsed);
    else
        //: %1 = "3 lines", %2 = "2 objects", %3 = milliseconds
        text = tr("%1 in %2 (%3 ms)")
                   .arg(tr("%n line(s)", nullptr, int(m_hits.size())), tr("%n object(s)", nullptr, objects))
                   .arg(elapsed);
    if (result.value(QStringLiteral("truncated")).toBool())
        text += u' ' + tr("Only the first %n lines are shown: narrow the search.", nullptr, int(m_hits.size()));
    if (result.value(QStringLiteral("cancelled")).toBool())
        text += u' ' + tr("Cancelled: the search stopped early.");
    setStatus(text);
}

void SourceSearchTab::openRow(int row)
{
    if (row < 0 || row >= m_results->rowCount())
        return;
    const QTableWidgetItem *first = m_results->item(row, SchemaColumn);
    if (!first)
        return;
    const int index = first->data(Qt::UserRole).toInt();
    if (index < 0 || index >= m_hits.size())
        return;
    const Hit &hit = m_hits.at(index);
    SourceLocation at;
    at.line = hit.line;
    at.column = hit.column;
    at.text = hit.text;
    at.term = m_lastTerm;
    at.matchCase = m_lastMatchCase;
    emit openRequested(hit.schema, hit.name, hit.type, at);
}

bool SourceSearchTab::goToLocation(QPlainTextEdit *editor, const QString &type, const SourceLocation &at)
{
    if (!editor || !at.isValid())
        return false;
    QTextDocument *document = editor->document();
    const int count = document->blockCount();
    const Qt::CaseSensitivity cs = at.matchCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
    QString core = at.text.trimmed();
    if (core.startsWith(u'…'))
        core.remove(0, 1);
    if (core.endsWith(u'…'))
        core.chop(1);
    core = core.trimmed();

    // 패키지·타입 본문의 줄은 본문 첫 줄부터 센다 (명세와 본문을 함께 연다)
    int base = 0;
    if (type.endsWith(QStringLiteral(" BODY"))) {
        static const QRegularExpression bodyStart(
            QStringLiteral("^\\s*CREATE\\s+(OR\\s+REPLACE\\s+)?((NON)?EDITIONABLE\\s+)?(PACKAGE|TYPE)\\s+BODY\\b"),
            QRegularExpression::CaseInsensitiveOption);
        for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
            if (bodyStart.match(block.text()).hasMatch()) {
                base = block.blockNumber();
                break;
            }
        }
    }
    const int target = at.line > 0 ? base + at.line - 1 : 0;
    const auto fits = [&](int number) {
        if (number < 0 || number >= count)
            return false;
        const QString text = document->findBlockByNumber(number).text();
        return (core.isEmpty() || text.contains(core)) && (at.term.isEmpty() || text.contains(at.term, cs));
    };
    int found = -1;
    if (fits(target)) {
        found = target;
    } else {
        // 머리(CREATE ..., DDL 주석)가 앞에 붙어 있어 저장된 줄보다 뒤에 있다: 그 줄 뒤에서 먼저 찾는다
        int before = -1;
        for (int number = 0; number < count; ++number) {
            if (!fits(number))
                continue;
            if (number >= target) {
                found = number;
                break;
            }
            before = number;
        }
        if (found < 0)
            found = before;
    }
    if (found < 0 && !at.term.isEmpty()) {
        for (int number = 0; number < count; ++number) {
            if (document->findBlockByNumber(number).text().contains(at.term, cs)) {
                found = number;
                break;
            }
        }
    }
    if (found < 0)
        return false;

    const QTextBlock block = document->findBlockByNumber(found);
    const QString text = block.text();
    int column = -1;
    if (!at.term.isEmpty()) {
        const int hint = at.column - 1;
        for (int from = int(text.indexOf(at.term, 0, cs)); from >= 0; from = int(text.indexOf(at.term, from + 1, cs))) {
            if (column < 0 || qAbs(from - hint) < qAbs(column - hint))
                column = from;
        }
    }
    QTextCursor cursor(block);
    if (column >= 0) {
        cursor.setPosition(block.position() + column);
        cursor.setPosition(block.position() + column + int(at.term.size()), QTextCursor::KeepAnchor);
    }
    editor->setTextCursor(cursor);
    editor->centerCursor();
    return true;
}
