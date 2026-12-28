#include "AiEditBox.h"

#include "AiDbTools.h"
#include "Icons.h"
#include "SqlEditor.h"
#include "SqlHighlighter.h"
#include "Theme.h"
#include "ai/AiSettings.h"
#include "core/SqlDialect.h"
#include "core/TextDiff.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QTextBlock>
#include <QTextDocumentFragment>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

const QString kSelectionStart = QStringLiteral("<<<SELECTION");
const QString kSelectionEnd = QStringLiteral("SELECTION>>>");
const QString kCursor = QStringLiteral("<<<CURSOR>>>");
constexpr int kContextBefore = 8000; // 앞뒤로 보낼 에디터 글 (글자 수, 줄 단위로 자른다)
constexpr int kContextAfter = 4000;

QString dialectName(DbType type)
{
    switch (type) {
    case DbType::Oracle: return QStringLiteral("Oracle");
    case DbType::Tibero: return QStringLiteral("Tibero (Oracle-compatible SQL and PL/SQL)");
    case DbType::MariaDB: return QStringLiteral("MariaDB");
    case DbType::MySQL: return QStringLiteral("MySQL");
    case DbType::PostgreSQL: return QStringLiteral("PostgreSQL");
    }
    return QStringLiteral("SQL");
}

bool isCtrlEnter(const QKeyEvent *event)
{
    return (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && (event->modifiers() & Qt::ControlModifier);
}

} // namespace

AiEditBox::AiEditBox(SqlEditor *editor, const Setup &setup, int start, int end)
    : QFrame(editor->viewport())
    , m_editor(editor)
    , m_setup(setup)
{
    setObjectName(QStringLiteral("aiEditBox"));
    setAttribute(Qt::WA_DeleteOnClose);
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    setBackgroundRole(QPalette::Window);

    QTextDocument *document = editor->document();
    const int last = qMax(0, document->characterCount() - 1);
    start = qBound(0, start, last);
    end = qBound(start, end, last);
    m_range = QTextCursor(document);
    m_range.setPosition(start);
    m_range.setPosition(end, QTextCursor::KeepAnchor);
    m_insert = start == end;
    m_original = m_range.selection().toPlainText();

    auto *icon = new QLabel(this);
    icon->setPixmap(Icons::get(QStringLiteral("ai")).pixmap(16, 16));
    m_prompt = new QLineEdit(this);
    m_prompt->setObjectName(QStringLiteral("aiEditPrompt"));
    m_prompt->setPlaceholderText(m_insert ? tr("Describe the SQL to write here, then press Enter")
                                          : tr("Describe how to change the selected SQL, then press Enter"));
    m_close = new QToolButton(this);
    m_close->setAutoRaise(true);
    m_close->setText(QStringLiteral("✕"));
    m_close->setToolTip(tr("Close (Esc)"));
    connect(m_close, &QToolButton::clicked, this, &AiEditBox::reject);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("aiEditStatus"));
    m_status->setWordWrap(true);
    m_status->setForegroundRole(QPalette::PlaceholderText);
    m_status->hide();

    m_preview = new QPlainTextEdit(this);
    m_preview->setObjectName(QStringLiteral("aiEditPreview"));
    m_preview->setReadOnly(true);
    m_preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_preview->setFont(editor->font());
    m_preview->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    auto *highlighter = new SqlHighlighter(m_preview->document());
    highlighter->setDialect(sqlDialectFor(setup.type));
    highlighter->setDarkTheme(Theme::current() == Theme::Kind::Dark);
    m_preview->hide();

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("aiEditSummary"));
    m_summary->setWordWrap(true);
    m_summary->setTextFormat(Qt::PlainText);
    m_summary->hide();

    m_accept = new QPushButton(tr("Accept"), this);
    m_accept->setObjectName(QStringLiteral("aiEditAccept"));
    m_accept->setToolTip(tr("Put the suggestion into the editor (Ctrl+Enter). Undo takes it back."));
    m_reject = new QPushButton(tr("Reject"), this);
    m_reject->setObjectName(QStringLiteral("aiEditReject"));
    m_reject->setToolTip(tr("Leave the editor as it is (Esc)"));
    connect(m_accept, &QPushButton::clicked, this, &AiEditBox::accept);
    connect(m_reject, &QPushButton::clicked, this, &AiEditBox::reject);
    m_buttons = new QWidget(this);
    auto *buttons = new QHBoxLayout(m_buttons);
    buttons->setContentsMargins(0, 0, 0, 0);
    auto *keys = new QLabel(tr("Ctrl+Enter accepts, Esc rejects. Type above to change it."), m_buttons);
    keys->setForegroundRole(QPalette::PlaceholderText);
    buttons->addWidget(keys, 1);
    buttons->addWidget(m_accept);
    buttons->addWidget(m_reject);
    m_buttons->hide();

    auto *top = new QHBoxLayout;
    top->setContentsMargins(0, 0, 0, 0);
    top->addWidget(icon);
    top->addWidget(m_prompt, 1);
    top->addWidget(m_close);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(4);
    layout->addLayout(top);
    layout->addWidget(m_status);
    layout->addWidget(m_summary);
    layout->addWidget(m_preview);
    layout->addWidget(m_buttons);

    m_agent = new AiAgent(this);
    if (m_setup.tools) {
        const QJsonArray definitions = toolDefinitions();
        QSet<QString> names;
        for (const QJsonValue &tool : definitions)
            names.insert(tool.toObject().value(QStringLiteral("name")).toString());
        m_agent->setTools(definitions);
        // 준 도구만 실행한다: 여기서는 조회를 하지 않는다
        m_agent->setToolHandler([names, run = m_setup.tools](const QString &name, const QJsonObject &input, AiAgent::ToolDone done) {
            if (!names.contains(name))
                return done(QStringLiteral("%1 is not available here. Only the structure can be read.").arg(name), true);
            run(name, input, std::move(done));
        });
    }
    m_agent->setMaxToolRounds(8); // 사용자가 기다리는 중이다
    m_agent->setOutputFormat(outputSchema());
    connect(m_agent, &AiAgent::status, this, [this](const QString &text) {
        if (!text.isEmpty() && m_agent->isRunning())
            setStatus(text);
    });
    connect(m_agent, &AiAgent::toolStarted, this, [this](const QString &, const QString &name, const QJsonObject &input) {
        QString what = input.value(QStringLiteral("table")).toString();
        if (what.isEmpty())
            what = input.value(QStringLiteral("name")).toString();
        if (what.isEmpty())
            what = input.value(QStringLiteral("filter")).toString();
        if (what.isEmpty())
            what = input.value(QStringLiteral("text")).toString();
        setStatus(what.isEmpty() ? tr("Reading the database structure (%1)...").arg(name)
                                 : tr("Reading %1 (%2)...").arg(what, name));
    });
    connect(m_agent, &AiAgent::finished, this, &AiEditBox::onFinished);
    connect(m_agent, &AiAgent::failed, this, [this](const QString &message) {
        setRunning(false);
        setStatus(message, true);
    });

    // 키: Enter 보내기, Ctrl+Enter 받아들이기, Esc 멈추기·닫기. 창의 단축키(Ctrl+Enter 실행)보다 먼저 받는다
    for (QWidget *widget : {static_cast<QWidget *>(m_prompt), static_cast<QWidget *>(m_preview), static_cast<QWidget *>(m_accept),
                            static_cast<QWidget *>(m_reject), static_cast<QWidget *>(m_close)})
        widget->installEventFilter(this);
    m_editor->viewport()->installEventFilter(this);
    connect(m_editor->verticalScrollBar(), &QScrollBar::valueChanged, this, &AiEditBox::place);
    connect(m_editor, &QPlainTextEdit::blockCountChanged, this, &AiEditBox::place);

    if (!m_insert && m_original.size() > kMaxSelection) {
        setStatus(tr("The selection is too long for AI Edit (%L1 characters at most). Select less, or use the AI Assistant.")
                      .arg(kMaxSelection),
                  true);
        m_prompt->setEnabled(false);
    }
    show();
    place();
    m_prompt->setFocus();
}

AiEditBox *AiEditBox::find(SqlEditor *editor)
{
    for (AiEditBox *box : editor->viewport()->findChildren<AiEditBox *>(Qt::FindDirectChildrenOnly)) {
        if (!box->m_closing)
            return box;
    }
    return nullptr;
}

AiEditBox *AiEditBox::open(SqlEditor *editor, const Setup &setup)
{
    if (AiEditBox *box = find(editor)) {
        box->m_prompt->setFocus();
        return box;
    }
    const QTextCursor cursor = editor->textCursor();
    return new AiEditBox(editor, setup, cursor.selectionStart(), cursor.selectionEnd());
}

QJsonArray AiEditBox::toolDefinitions()
{
    static const QSet<QString> names{QStringLiteral("list_schemas"), QStringLiteral("list_tables"), QStringLiteral("describe_table"),
                                     QStringLiteral("get_ddl"), QStringLiteral("search_source")};
    QJsonArray tools;
    for (const QJsonValue &tool : AiDbTools::definitions()) {
        if (names.contains(tool.toObject().value(QStringLiteral("name")).toString()))
            tools.append(tool);
    }
    return tools;
}

QJsonObject AiEditBox::outputSchema()
{
    auto text = [](const QString &description) {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("description"), description}};
    };
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("object")},
        {QStringLiteral("properties"),
         QJsonObject{{QStringLiteral("sql"), text(QStringLiteral("The exact text that replaces the selection, or that goes in at the "
                                                                 "cursor. No markdown fences, no markers."))},
                     {QStringLiteral("explanation"),
                      text(QStringLiteral("One or two short sentences in the language of the instruction: what changed and what to "
                                          "check before running it."))}}},
        {QStringLiteral("required"), QJsonArray{QStringLiteral("sql"), QStringLiteral("explanation")}},
        {QStringLiteral("additionalProperties"), false},
    };
}

QString AiEditBox::systemPrompt(const Setup &setup)
{
    const bool oracle = setup.type == DbType::Oracle || setup.type == DbType::Tibero;
    QString prompt = QStringLiteral(
        "You edit SQL in the editor of DBaro, a SQL IDE. The database is %1%2. The current schema of the query tab is %3.\n"
        "You get an instruction and the editor text around the place to edit. Either the user selected text to rewrite "
        "(between %4 and %5) or there is a cursor (%6) where new text goes.\n\n"
        "- Before you use a table or column that does not appear in the editor, look it up with list_tables and describe_table "
        "(get_ddl for a view or routine). Do not guess names. Keep lookups few: the user is waiting.\n"
        "- Write SQL for %1 (its dialect and functions). Match the editor's style: keyword case, indentation, aliases, "
        "line breaks.\n"
        "- sql is exactly the text that replaces the selection, or that is inserted at the cursor. Change only what the "
        "instruction asks for and keep the rest of the selection as it was, including comments, statement terminators and "
        "indentation. Indent continuation lines to fit where the text goes. If the cursor is at the end of a line that "
        "already has SQL and you write a new statement, start sql with a line break.\n"
        "- A new statement inserted at the cursor ends with ;%7\n"
        "- If the instruction cannot be done with SQL here, return the selection unchanged (empty sql at a cursor) and say "
        "why in explanation.\n"
        "- Mention in explanation anything to check before running: an UPDATE or DELETE without WHERE, a lock or a long run "
        "on a big table.")
                         .arg(dialectName(setup.type),
                              setup.server.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(setup.server.section(u'\n', 0, 0)),
                              setup.schema.isEmpty() ? QStringLiteral("unknown") : setup.schema, kSelectionStart, kSelectionEnd,
                              kCursor,
                              oracle ? QStringLiteral(" (a PL/SQL block ends with END; and then a line with only /).")
                                     : QStringLiteral("."));
    if (setup.production)
        prompt += QStringLiteral("\n- This is a PRODUCTION database: say clearly in explanation when the SQL changes data or structure.");
    return prompt;
}

QString AiEditBox::firstMessage(const QString &instruction, const QString &text, int start, int end)
{
    start = qBound(0, start, int(text.size()));
    end = qBound(start, end, int(text.size()));
    // 앞뒤 글은 줄 단위로 자른다
    int from = qMax(0, start - kContextBefore);
    if (from > 0) {
        const int newline = int(text.indexOf(u'\n', from));
        from = newline < 0 || newline >= start ? from : newline + 1;
    }
    int to = qMin(int(text.size()), end + kContextAfter);
    if (to < text.size()) {
        const int newline = int(text.lastIndexOf(u'\n', to));
        to = newline <= end ? to : newline;
    }
    const bool insert = start == end;
    const QString marked = insert ? text.mid(from, start - from) + kCursor + text.mid(end, to - end)
                                  : text.mid(from, start - from) + kSelectionStart + u'\n' + text.mid(start, end - start) + u'\n'
                                        + kSelectionEnd + text.mid(end, to - end);
    const bool cut = from > 0 || to < text.size();
    return QStringLiteral("Instruction: %1\n\n%2\n\n<editor%3>\n%4\n</editor>")
        .arg(instruction.trimmed(),
             insert ? QStringLiteral("Write the text to insert at %1.").arg(kCursor)
                    : QStringLiteral("Rewrite the selected text (between %1 and %2; the line breaks right after %1 and right before "
                                     "%2 are not part of it).")
                          .arg(kSelectionStart, kSelectionEnd),
             cut ? QStringLiteral(" part=\"around the edit\"") : QString(), marked);
}

QString AiEditBox::followUpMessage(const QString &instruction, bool insert)
{
    return QStringLiteral("Change your suggestion: %1\n\nReturn the whole text again; it still %2.")
        .arg(instruction.trimmed(), insert ? QStringLiteral("goes in at the cursor") : QStringLiteral("replaces the same selection"));
}

QString AiEditBox::parseAnswer(const QString &text, QString *sql, QString *explanation)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return tr("The AI returned no answer.");
    auto fromJson = [sql, explanation](const QString &json) {
        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject() || !document.object().value(QStringLiteral("sql")).isString())
            return false;
        *sql = document.object().value(QStringLiteral("sql")).toString();
        *explanation = document.object().value(QStringLiteral("explanation")).toString().trimmed();
        return true;
    };
    bool ok = fromJson(trimmed);
    if (!ok) { // 앞뒤에 글이 붙은 JSON (게이트웨이가 구조화 출력을 빼고 보낸 경우)
        const qsizetype open = trimmed.indexOf(u'{');
        const qsizetype close = trimmed.lastIndexOf(u'}');
        ok = open >= 0 && close > open && fromJson(trimmed.mid(open, close - open + 1));
    }
    if (!ok) { // 코드 블록 하나로 답한 경우
        static const QRegularExpression fence(QStringLiteral("```(?:sql|SQL|plsql)?[ \\t]*\\n([\\s\\S]*?)\\n?```"));
        const QRegularExpressionMatch match = fence.match(trimmed);
        if (!match.hasMatch())
            return tr("The AI did not return SQL: %1").arg(trimmed.left(300));
        *sql = match.captured(1);
        *explanation = QString(trimmed).remove(match.capturedStart(), match.capturedLength()).trimmed();
    }
    sql->replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    // 실수로 붙인 표시와 코드 블록은 뗀다
    for (const QString &marker : {kSelectionStart, kSelectionEnd, kCursor})
        sql->remove(marker);
    static const QRegularExpression wrapped(QStringLiteral("^\\s*```(?:sql|SQL|plsql)?[ \\t]*\\n([\\s\\S]*?)\\n?```\\s*$"));
    const QRegularExpressionMatch match = wrapped.match(*sql);
    if (match.hasMatch())
        *sql = match.captured(1);
    return {};
}

bool AiEditBox::isRunning() const
{
    return m_agent->isRunning();
}

QString AiEditBox::statusText() const
{
    return m_status->isVisible() ? m_status->text() : QString();
}

void AiEditBox::ask(const QString &instruction)
{
    if (instruction.trimmed().isEmpty() || m_agent->isRunning() || !m_prompt->isEnabled())
        return;
    m_agent->setConfig(m_setup.config ? m_setup.config() : AiSettings::load().config());
    QString message;
    QString context;
    if (m_agent->messages().isEmpty()) { // 처음이거나, 거절된 차례가 지워져 대화가 비었다: 에디터 글을 함께 보낸다
        m_agent->setSystemPrompt(systemPrompt(m_setup));
        message = firstMessage(instruction, m_editor->toPlainText(), m_range.selectionStart(), m_range.selectionEnd());
        context = m_setup.notes;
    } else {
        message = followUpMessage(instruction, m_insert);
    }
    m_prompt->clear();
    m_prompt->setPlaceholderText(instruction.trimmed());
    setRunning(true);
    setStatus(tr("Asking %1...").arg(AiSettings::modelName(m_agent->config().model)));
    m_agent->ask(message, context);
}

void AiEditBox::send()
{
    ask(m_prompt->text());
}

void AiEditBox::onFinished(const QString &stopReason, const QString &note)
{
    setRunning(false);
    if (stopReason == u"stopped") {
        setStatus(tr("Stopped."));
        return;
    }
    if (stopReason == u"refusal" || stopReason == u"not_sent" || stopReason == u"cost_limit") {
        setStatus(note, true);
        return;
    }
    QString sql, explanation;
    const QString error = parseAnswer(m_agent->lastText(), &sql, &explanation);
    if (!error.isEmpty()) {
        setStatus(note.isEmpty() ? error : note, true);
        return;
    }
    m_sql = sql;
    m_explanation = explanation;
    m_hasProposal = true;
    showProposal();
}

QString AiEditBox::currentText() const
{
    return m_insert ? QString() : m_range.selection().toPlainText();
}

void AiEditBox::showProposal()
{
    m_status->hide();
    m_original = currentText(); // 기다리는 동안 고쳤으면 고친 글과 비교한다 (받아들이면 바뀌는 것이 그대로 보이게)
    const QStringList oldLines = m_insert || m_original.isEmpty() ? QStringList() : m_original.split(u'\n');
    const QStringList newLines = m_sql.isEmpty() ? QStringList() : m_sql.split(u'\n');
    const QList<TextDiff::Row> rows = TextDiff::align(oldLines, newLines);
    QStringList lines;
    QList<QPair<int, bool>> marks; // (줄, 넣은 줄인지)
    int added = 0, removed = 0;
    for (const TextDiff::Row &row : rows) {
        switch (row.kind) {
        case TextDiff::Kind::Same:
            lines << newLines.at(row.right);
            break;
        case TextDiff::Kind::Changed:
            marks.append({int(lines.size()), false});
            lines << oldLines.at(row.left);
            marks.append({int(lines.size()), true});
            lines << newLines.at(row.right);
            ++added;
            ++removed;
            break;
        case TextDiff::Kind::Removed:
            marks.append({int(lines.size()), false});
            lines << oldLines.at(row.left);
            ++removed;
            break;
        case TextDiff::Kind::Added:
            marks.append({int(lines.size()), true});
            lines << newLines.at(row.right);
            ++added;
            break;
        }
    }
    m_preview->setPlainText(lines.join(u'\n'));
    QList<QTextEdit::ExtraSelection> selections;
    int firstMark = -1;
    for (const auto &[line, isAdded] : std::as_const(marks)) {
        QTextEdit::ExtraSelection selection;
        selection.cursor = QTextCursor(m_preview->document()->findBlockByNumber(line));
        selection.format.setBackground(isAdded ? Theme::insertedRowColor() : Theme::deletedRowColor());
        selection.format.setProperty(QTextFormat::FullWidthSelection, true);
        selections << selection;
        if (firstMark < 0)
            firstMark = line;
    }
    m_preview->setExtraSelections(selections);
    const bool changed = m_insert ? !m_sql.trimmed().isEmpty() : m_sql != m_original;
    QString summary = m_explanation;
    if (changed) {
        const QString counts = removed == 0 ? tr("+%n line(s)", nullptr, added)
                                            : tr("+%1 -%2 lines").arg(added).arg(removed);
        summary = summary.isEmpty() ? counts : QStringLiteral("%1 (%2)").arg(summary, counts);
    } else if (summary.isEmpty()) {
        summary = tr("No change.");
    }
    if (const double dollars = m_agent->questionSpent().dollars; dollars > 0)
        summary += QStringLiteral(" · ") + AiCost::money(dollars);
    m_summary->setText(summary);
    m_summary->show();
    m_preview->setVisible(!lines.isEmpty() && !(lines.size() == 1 && lines.first().isEmpty()));
    const int lineHeight = m_preview->fontMetrics().lineSpacing();
    const int visible = qBound(2, int(lines.size()), 16);
    m_preview->setFixedHeight(visible * lineHeight + 2 * m_preview->frameWidth()
                              + int(m_preview->document()->documentMargin() * 2)
                              + (m_preview->horizontalScrollBar()->isVisible() ? m_preview->horizontalScrollBar()->height() : 0));
    if (firstMark > 0) // 첫 차이가 보이게
        m_preview->verticalScrollBar()->setValue(qMax(0, firstMark - 2));
    m_accept->setEnabled(changed);
    m_buttons->show();
    m_prompt->setPlaceholderText(tr("Type to change the suggestion, or press Ctrl+Enter to accept"));
    m_prompt->setFocus();
    place();
}

void AiEditBox::accept()
{
    if (!m_hasProposal || m_agent->isRunning() || !m_accept->isEnabled())
        return;
    if (currentText() != m_original) { // 미리 보기 뒤에 에디터를 고쳤다: 덮기 전에 다시 보인다
        showProposal();
        setStatus(tr("The selected text changed. Check the preview again, then accept."), true);
        return;
    }
    QTextCursor cursor = m_range;
    const int start = cursor.selectionStart();
    cursor.beginEditBlock();
    cursor.insertText(m_sql);
    cursor.endEditBlock();
    // 넣은 글을 고른 채로 둔다 (바로 실행하거나 다시 Ctrl+K)
    QTextCursor selection(m_editor->document());
    selection.setPosition(start);
    selection.setPosition(start + int(m_sql.size()), QTextCursor::KeepAnchor);
    m_editor->setTextCursor(selection);
    emit accepted(m_sql);
    finish();
}

void AiEditBox::reject()
{
    if (m_agent->isRunning()) {
        m_agent->stop();
        return;
    }
    finish();
}

void AiEditBox::finish()
{
    if (m_closing)
        return;
    m_closing = true;
    m_agent->stop();
    if (m_editor)
        m_editor->setFocus();
    emit closed();
    close(); // WA_DeleteOnClose
}

void AiEditBox::setStatus(const QString &text, bool error)
{
    m_status->setText(text);
    QPalette palette = m_status->palette();
    palette.setColor(QPalette::WindowText, error ? Theme::errorUnderlineColor() : this->palette().color(QPalette::PlaceholderText));
    m_status->setPalette(palette);
    m_status->setForegroundRole(QPalette::WindowText);
    m_status->setVisible(!text.isEmpty());
    place();
}

void AiEditBox::setRunning(bool running)
{
    m_reject->setText(running ? tr("Stop") : tr("Reject"));
    m_accept->setEnabled(!running && m_hasProposal);
    m_close->setToolTip(running ? tr("Stop (Esc)") : tr("Close (Esc)"));
}

void AiEditBox::place()
{
    if (!m_editor || m_closing)
        return;
    QWidget *viewport = m_editor->viewport();
    const int width = qBound(qMin(320, viewport->width()), viewport->width() - 16, 780);
    setFixedWidth(width);
    const int height = sizeHint().height();
    setFixedHeight(height);
    QTextCursor startCursor(m_editor->document());
    startCursor.setPosition(m_range.selectionStart());
    QTextCursor endCursor(m_editor->document());
    endCursor.setPosition(m_range.selectionEnd());
    const QRect startRect = m_editor->cursorRect(startCursor);
    const QRect endRect = m_editor->cursorRect(endCursor);
    int y = endRect.bottom() + 4;
    if (y + height > viewport->height() && startRect.top() - height - 4 >= 0)
        y = startRect.top() - height - 4; // 아래에 자리가 없으면 위에
    y = qBound(0, y, qMax(0, viewport->height() - height));
    move(8, y);
    raise();
}

bool AiEditBox::eventFilter(QObject *watched, QEvent *event)
{
    if (m_editor && watched == m_editor->viewport()) {
        if (event->type() == QEvent::Resize)
            place();
        return QFrame::eventFilter(watched, event);
    }
    if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (isCtrlEnter(key) || (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier)) {
            event->accept(); // 창의 Ctrl+Enter(실행)가 아니라 이 상자가 받는다
            return true;
        }
    } else if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (isCtrlEnter(key)) {
            accept();
            return true;
        }
        if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier) {
            reject();
            return true;
        }
        if (watched == m_prompt && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && key->modifiers() == Qt::NoModifier) {
            send();
            return true;
        }
    }
    return QFrame::eventFilter(watched, event);
}
