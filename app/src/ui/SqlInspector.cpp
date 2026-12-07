#include "SqlInspector.h"

#include "MetadataService.h"
#include "SqlEditor.h"

#include <QAction>
#include <QCborArray>
#include <QCborMap>
#include <QMenu>
#include <QScrollBar>
#include <QSettings>
#include <QTextBlock>
#include <QTimer>
#include <QToolTip>

#include <algorithm>

namespace {

const QString kEnabledKey = QStringLiteral("editor/inspectSql");
constexpr int kMargin = 5000;        // 보이는 부분 앞뒤로 더 검사할 글자 수
constexpr int kMaxStatements = 200;  // 한 번에 검사할 문장 수
constexpr int kMaxLength = 100'000;  // 이보다 긴 문장은 검사하지 않는다
constexpr qint64 kTypingMs = 2000;   // 마지막 입력 뒤 이 시간 안이면 입력 중으로 본다

} // namespace

SqlInspectorSettings *SqlInspectorSettings::instance()
{
    static SqlInspectorSettings settings;
    return &settings;
}

bool SqlInspector::isEnabled()
{
    return QSettings().value(kEnabledKey, true).toBool();
}

void SqlInspector::setEnabled(bool enabled)
{
    if (isEnabled() == enabled)
        return;
    QSettings().setValue(kEnabledKey, enabled);
    emit SqlInspectorSettings::instance()->enabledChanged(enabled);
}

SqlInspector::SqlInspector(SqlEditor *editor)
    : QObject(editor), m_editor(editor)
{
    m_timer = new QTimer(this);
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, &SqlInspector::run);
    connect(editor, &QPlainTextEdit::textChanged, this, [this] {
        m_lastEdit.restart();
        schedule(700);
    });
    connect(editor->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { schedule(250); });
    connect(editor, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (m_deferred && !m_timer->isActive())
            schedule(300); // 입력하던 이름에서 떠났으면 미룬 표시를 보인다
    });
    connect(SqlInspectorSettings::instance(), &SqlInspectorSettings::enabledChanged, this, [this] { schedule(0); });
}

void SqlInspector::setConnection(MetadataService *metadata, const QString &connectionId)
{
    if (m_metadata == metadata && m_connectionId == connectionId)
        return;
    if (m_metadata)
        disconnect(m_metadata, nullptr, this, nullptr);
    m_metadata = metadata;
    m_connectionId = connectionId;
    m_failed.clear();
    if (metadata) {
        // DDL을 실행해 캐시를 비웠으면 (새 테이블) 다시 묻는다
        connect(metadata, &MetadataService::invalidated, this, [this] { schedule(200); });
    }
    schedule(0);
}

void SqlInspector::setCurrentSchema(const QString &schema)
{
    if (m_schema == schema)
        return;
    m_schema = schema;
    m_failed.clear();
    schedule(0);
}

void SqlInspector::retryMetadata()
{
    m_failed.clear();
    schedule(0);
}

void SqlInspector::schedule(int delayMs)
{
    m_timer->start(delayMs);
}

void SqlInspector::inspectNow()
{
    run();
}

void SqlInspector::run()
{
    m_timer->stop();
    m_deferred = false;
    const SqlDialect dialect = m_editor->dialect();
    if (!isEnabled() || dialect == SqlDialect::Generic || m_editor->isReadOnly()) {
        m_editor->setInspectionMarks({});
        return;
    }
    QTextDocument *document = m_editor->document();
    const QWidget *viewport = m_editor->viewport();
    const int top = m_editor->cursorForPosition(QPoint(0, 0)).position();
    const int bottom = m_editor->cursorForPosition(QPoint(viewport->width(), viewport->height())).position();
    const int from = std::max(0, top - kMargin);
    const int to = bottom + kMargin;
    const int caret = m_editor->textCursor().position();
    const bool typing = m_lastEdit.isValid() && m_lastEdit.elapsed() < kTypingMs;
    const SqlTableResolver resolver = [this](const SqlObjectName &name) { return lookup(name); };

    QList<SqlEditor::InspectionMark> marks;
    int inspected = 0;
    for (const SqlStatement &statement : m_editor->statements()) {
        if (statement.end < from || statement.start > to || statement.text.size() > kMaxLength)
            continue;
        if (++inspected > kMaxStatements)
            break;
        for (const SqlIssue &issue : SqlInspect::inspect(statement.text, dialect, resolver)) {
            const int start = statement.start + issue.start;
            const int end = start + issue.length;
            const bool name = issue.kind == SqlIssue::Kind::UnknownTable || issue.kind == SqlIssue::Kind::UnknownColumn;
            if (typing && name && caret >= start && caret <= end) {
                m_deferred = true;
                continue;
            }
            QTextCursor range(document);
            range.setPosition(start);
            range.setPosition(end, QTextCursor::KeepAnchor);
            marks.append({range, issue.severity == SqlIssue::Severity::Warning, issue.message});
        }
    }
    m_editor->setInspectionMarks(marks);
    if (m_deferred && typing)
        schedule(int(kTypingMs - m_lastEdit.elapsed()) + 50); // 입력을 멈추면 보인다
}

SqlTableLookup SqlInspector::lookup(const SqlObjectName &name)
{
    SqlTableLookup result; // Unknown
    if (!m_metadata || m_connectionId.isEmpty())
        return result;
    QCborArray parts;
    QCborArray quoted;
    for (int i = 0; i < name.parts.size(); ++i) {
        parts.append(name.parts[i]);
        quoted.append(name.quoted.value(i));
    }
    QCborMap params;
    params.insert(QStringLiteral("parts"), parts);
    params.insert(QStringLiteral("quoted"), quoted);
    if (!m_schema.isEmpty())
        params.insert(QStringLiteral("schema"), m_schema);
    const QString method = QStringLiteral("metaResolve");
    const QString key = name.text + QChar(0x1f) + m_schema;
    if (m_failed.contains(key))
        return result;

    std::optional<QCborMap> hit = m_metadata->cached(m_connectionId, method, params);
    if (!hit && !m_metadata->isLoading(m_connectionId, method, params)) {
        QPointer<SqlInspector> self(this);
        m_metadata->request(
            m_connectionId, method, params,
            [self, key](const QCborMap &, const QString &error) {
                if (!self)
                    return;
                if (!error.isEmpty())
                    self->m_failed.insert(key); // 접속할 수 없거나 엔진이 거절: 그 이름은 보지 않는다
                self->schedule(150);
            },
            false);
        hit = m_metadata->cached(m_connectionId, method, params); // 캐시에서 바로 끝났을 수도 있다
    }
    if (!hit) {
        result.state = SqlTableLookup::State::Pending;
        return result;
    }
    const QString status = hit->value(QStringLiteral("status")).toString();
    if (status == u"found") {
        result.state = SqlTableLookup::State::Found;
        for (const QCborValue &column : hit->value(QStringLiteral("columns")).toArray())
            result.columns << column.toString();
    } else if (status == u"missing") {
        result.state = SqlTableLookup::State::Missing;
    }
    return result;
}

QList<QAction *> SqlInspector::actionsAt(int position, QObject *parent)
{
    QList<QAction *> actions;
    const SqlDialect dialect = m_editor->dialect();
    if (dialect == SqlDialect::Generic || m_editor->isReadOnly())
        return actions;
    const QList<SqlStatement> statements = m_editor->statements();
    const int index = SqlSplitter::statementIndexAt(statements, position);
    if (index < 0)
        return actions;
    const SqlStatement statement = statements[index];
    const int relative = position - statement.start;
    if (relative < 0 || relative > statement.text.size() || statement.text.size() > kMaxLength)
        return actions;
    const SqlTableResolver resolver = [this](const SqlObjectName &name) { return lookup(name); };

    auto add = [&](const SqlFix &fix) {
        auto *action = new QAction(fix.title, parent);
        const QList<SqlTextEdit> edits = fix.edits;
        connect(action, &QAction::triggered, this, [this, statement, edits] { apply(statement.start, statement.text, edits); });
        actions.append(action);
    };
    for (const SqlIssue &issue : SqlInspect::inspect(statement.text, dialect, resolver)) {
        if (relative < issue.start || relative > issue.start + issue.length)
            continue;
        for (const SqlFix &fix : issue.fixes)
            add(fix);
    }
    const QTextBlock block = m_editor->document()->findBlock(statement.start);
    const int column = block.isValid() ? statement.start - block.position() : 0;
    for (const SqlFix &fix : SqlInspect::refactorings(statement.text, relative, dialect, resolver, column))
        add(fix);
    return actions;
}

void SqlInspector::showQuickFixes()
{
    const QPoint at = m_editor->viewport()->mapToGlobal(m_editor->cursorRect().bottomLeft());
    QMenu menu(m_editor);
    const QList<QAction *> actions = actionsAt(m_editor->textCursor().position(), &menu);
    if (actions.isEmpty()) {
        QToolTip::showText(at, tr("No quick fixes here."), m_editor);
        return;
    }
    menu.addActions(actions);
    menu.setActiveAction(actions.first());
    menu.exec(at);
}

void SqlInspector::apply(int statementStart, const QString &statementText, const QList<SqlTextEdit> &edits)
{
    QTextDocument *document = m_editor->document();
    // 메뉴를 연 뒤 글이 바뀌었으면 고치지 않는다
    if (document->toPlainText().mid(statementStart, statementText.size()) != statementText)
        return;
    QList<SqlTextEdit> sorted = edits;
    std::stable_sort(sorted.begin(), sorted.end(), [](const SqlTextEdit &a, const SqlTextEdit &b) { return a.start > b.start; });
    QTextCursor cursor(document);
    cursor.beginEditBlock();
    for (const SqlTextEdit &edit : std::as_const(sorted)) {
        cursor.setPosition(statementStart + edit.start);
        cursor.setPosition(statementStart + edit.start + edit.length, QTextCursor::KeepAnchor);
        cursor.insertText(edit.text);
    }
    cursor.endEditBlock();
    schedule(0);
}
