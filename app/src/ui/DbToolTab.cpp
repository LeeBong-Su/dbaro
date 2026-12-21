#include "DbToolTab.h"
#include "QuerySession.h"
#include "Theme.h"

#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPointer>
#include <QTableWidget>

DbToolTab::DbToolTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent)
    , m_profile(profile)
{
    m_session = new QuerySession(engine, this);
    m_status = new QLabel(this);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_status->setWordWrap(false);
    connect(m_session, &QuerySession::message, this, [this](const QString &line, bool isError) {
        if (isError)
            setStatus(line, true);
    });
}

DbToolTab::~DbToolTab()
{
    m_session->disconnect(this);
    delete m_session;
    m_session = nullptr;
}

QString DbToolTab::statusText() const
{
    return m_status->text();
}

void DbToolTab::startSession(const ConnectSpec &spec)
{
    m_spec = spec;
    m_started = true;
}

void DbToolTab::setStatus(const QString &text, bool error)
{
    m_status->setText(text);
    m_status->setStyleSheet(error ? QStringLiteral("color: %1;").arg(Theme::warningTextColor().name()) : QString());
    QString tip = error ? text : QString();
    if (!m_notes.isEmpty())
        tip += (tip.isEmpty() ? QString() : QStringLiteral("\n\n")) + m_notes.join(u'\n');
    m_status->setToolTip(tip);
}

void DbToolTab::setNotes(const QStringList &notes)
{
    m_notes = notes;
}

void DbToolTab::connectThen(std::function<void()> work, std::function<void()> failed)
{
    if (m_session->isConnected()) {
        work();
        return;
    }
    if (m_session->isConnecting()) {
        m_session->whenConnected([work, failed](bool ok) {
            if (ok)
                work();
            else
                failed();
        });
        return;
    }
    setStatus(tr("Connecting..."));
    QPointer<DbToolTab> self(this);
    m_session->connectTo(m_spec, m_profile.id, [self, work, failed](bool ok) {
        if (!self)
            return;
        if (ok)
            work();
        else
            failed();
    });
}

void DbToolTab::call(const QString &method, const QCborMap &params, std::function<void(const QCborMap &)> done,
                     std::function<void(const EngineError &)> failed)
{
    if (!m_started)
        return;
    if (m_busy++ == 0)
        emit busyChanged(true);
    QPointer<DbToolTab> self(this);
    auto finish = [self] {
        if (self && --self->m_busy == 0)
            emit self->busyChanged(false);
    };
    connectThen(
        [self, method, params, done, failed, finish] {
            if (!self)
                return;
            self->m_session->call(method, params, [self, done, failed, finish](const QCborMap &result, const EngineError &error) {
                if (!self)
                    return;
                finish();
                if (error.isError()) {
                    self->setStatus(tr("Could not read: %1").arg(error.message.section(u'\n', 0, 0)), true);
                    self->m_status->setToolTip(error.message);
                    if (failed)
                        failed(error);
                    return;
                }
                done(result);
            });
        },
        finish);
}

QTableWidgetItem *DbToolTab::numberItem(const QCborValue &value, int decimals)
{
    auto *item = new NumberTableItem;
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    if (value.isNull() || value.isUndefined())
        return item;
    const double number = value.isInteger() ? double(value.toInteger()) : value.toDouble();
    item->setData(Qt::UserRole, number);
    item->setText(value.isInteger() && decimals == 0 ? QLocale().toString(value.toInteger()) : QLocale().toString(number, 'f', decimals));
    return item;
}

QString DbToolTab::formatBytes(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

QTableWidgetItem *DbToolTab::bytesItem(const QCborValue &value)
{
    auto *item = new NumberTableItem;
    item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    if (value.isNull() || value.isUndefined())
        return item;
    const qint64 bytes = value.toInteger();
    item->setData(Qt::UserRole, double(bytes));
    item->setText(formatBytes(bytes));
    item->setToolTip(QLocale().toString(bytes));
    return item;
}

QTableWidgetItem *DbToolTab::textItem(const QString &text, const QString &tip)
{
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(tip.isEmpty() ? text : tip);
    return item;
}

QTableWidget *DbToolTab::makeTable(const QStringList &headers, const QString &objectName, QWidget *parent)
{
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setObjectName(objectName);
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setWordWrap(false);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 8);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setSortingEnabled(true);
    return table;
}

void DbToolTab::fill(QTableWidget *table, int rows, const std::function<void(int row)> &row)
{
    const bool sorting = table->isSortingEnabled();
    const int column = table->horizontalHeader()->sortIndicatorSection();
    const Qt::SortOrder order = table->horizontalHeader()->sortIndicatorOrder();
    table->setSortingEnabled(false);
    {
        QSignalBlocker block(table);
        table->clearContents();
        table->setRowCount(rows);
        for (int r = 0; r < rows; ++r)
            row(r);
    }
    table->setSortingEnabled(sorting);
    if (sorting && column >= 0)
        table->sortItems(column, order);
}

bool NumberTableItem::operator<(const QTableWidgetItem &other) const
{
    const QVariant mine = data(Qt::UserRole);
    const QVariant theirs = other.data(Qt::UserRole);
    if (!mine.isValid() || !theirs.isValid())
        return !mine.isValid() && theirs.isValid();
    return mine.toDouble() < theirs.toDouble();
}
