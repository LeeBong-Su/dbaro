#include "QuerySession.h"

#include "core/SqlSafety.h"

#include <utility>

namespace {

QStringList toStringList(const QCborValue &value)
{
    QStringList lines;
    for (const QCborValue &item : value.toArray())
        lines << item.toString();
    return lines;
}

QCborMap params(std::initializer_list<std::pair<QString, QCborValue>> items)
{
    QCborMap map;
    for (const auto &[key, value] : items)
        map.insert(key, value);
    return map;
}

// 실행 로그에 남길 문장: "[1/2] SQL> SELECT ..." 이어지는 줄은 첫 줄의 SQL 위치에 맞춘다.
// 아주 긴 문장(큰 INSERT 스크립트 등)은 앞부분만 남긴다.
QString statementForLog(const QString &head, const QString &sql)
{
    constexpr int maxLines = 200;
    constexpr int maxChars = 20000;
    QString text = sql.trimmed();
    text.remove(u'\r');
    QStringList lines = text.split(u'\n');
    const qsizetype total = lines.size();
    if (total > maxLines)
        lines.resize(maxLines);
    for (QString &line : lines) {
        while (!line.isEmpty() && line.back().isSpace())
            line.chop(1);
    }
    QString body = lines.join(u'\n' + QString(head.size(), u' '));
    QString note;
    if (body.size() > maxChars) {
        body.truncate(maxChars);
        note = QuerySession::tr("(statement shortened: %n characters shown)", nullptr, maxChars);
    } else if (total > maxLines) {
        note = QuerySession::tr("(%n more line(s) not shown)", nullptr, int(total - maxLines));
    }
    if (!note.isEmpty())
        body += u'\n' + QString(head.size(), u' ') + note;
    return head + body;
}

} // namespace

QuerySession::QuerySession(EngineClient *engine, QObject *parent)
    : QObject(parent)
    , m_engine(engine)
{
    connect(engine, &EngineClient::engineStopped, this, [this](const QString &reason) {
        if (isConnected() || m_connecting)
            markDisconnected(reason);
    });
}

QuerySession::~QuerySession()
{
    disconnectFromServer();
}

void QuerySession::connectTo(const ConnectSpec &spec, const QString &profileId, std::function<void(bool)> done)
{
    if (!m_engine)
        return;
    if (isConnected())
        disconnectFromServer();

    m_connecting = true;
    m_spec = spec;
    m_autoCommit = spec.autoCommit;
    m_dialect = sqlDialectFor(Db::typeFromKey(spec.type));
    m_openTransaction = false;
    emit stateChanged();
    emit message(tr("Connecting to %1 ...").arg(spec.url), false);

    QPointer<QuerySession> self(this);
    const QString requestedSchema = spec.schema;
    m_engine->request(QStringLiteral("connect"), spec.toCbor(),
                      [self, profileId, done, requestedSchema](const QCborMap &result, const EngineError &error) {
                          if (!self)
                              return;
                          self->m_connecting = false;
                          const QList<std::function<void(bool)>> waiters = std::exchange(self->m_connectWaiters, {});
                          if (error.isError()) {
                              emit self->message(tr("Connection failed: %1").arg(error.message), true);
                              emit self->stateChanged();
                              if (done)
                                  done(false);
                              for (const auto &waiter : waiters)
                                  waiter(false);
                              return;
                          }
                          self->m_sessionId = result.value(QStringLiteral("sessionId")).toString();
                          self->m_profileId = profileId;
                          self->m_serverInfo = QStringLiteral("%1 %2").arg(
                              result.value(QStringLiteral("product")).toString(),
                              result.value(QStringLiteral("productVersion")).toString().section(u'\n', 0, 0));
                          emit self->message(tr("Connected: %1 (driver %2)")
                                                 .arg(self->m_serverInfo,
                                                      result.value(QStringLiteral("driverVersion")).toString()),
                                             false);
                          const QString schemaError = result.value(QStringLiteral("schemaError")).toString();
                          if (!schemaError.isEmpty())
                              emit self->message(tr("Could not switch to schema %1: %2").arg(requestedSchema, schemaError), true);
                          self->setCurrentSchemaValue(result.value(QStringLiteral("schema")).toString());
                          emit self->stateChanged();
                          if (done)
                              done(true);
                          for (const auto &waiter : waiters) {
                              if (!self)
                                  return;
                              waiter(self->isConnected());
                          }
                      });
}

void QuerySession::setSchema(const QString &schema, std::function<void(bool)> done)
{
    if (!isConnected() || m_busy || !m_engine || schema.isEmpty()) {
        if (done)
            done(false);
        return;
    }
    setActivity(tr("Switching the schema to %1").arg(schema));
    setBusy(true);
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("setSchema"),
                      params({{QStringLiteral("sessionId"), m_sessionId}, {QStringLiteral("schema"), schema}}),
                      [self, schema, done, sessionId](const QCborMap &result, const EngineError &error) {
                          if (!self)
                              return;
                          if (error.isError() && self->canRetryAfterLoss(sessionId, error)) {
                              // 쉬는 동안 끊긴 것을 실행하기 전에 알았다: 다시 접속해서 다시 바꾼다
                              self->reconnectAfterLoss(sessionId, [self, schema, done, error](bool ok) {
                                  if (!self)
                                      return;
                                  self->setBusy(false);
                                  if (ok) {
                                      self->setSchema(schema, done);
                                      return;
                                  }
                                  emit self->message(tr("Could not switch to schema %1: %2").arg(schema, error.message), true);
                                  if (done)
                                      done(false);
                              });
                              return;
                          }
                          self->setBusy(false);
                          if (error.isError()) {
                              emit self->message(tr("Could not switch to schema %1: %2").arg(schema, error.message), true);
                              self->recoverIfLost(sessionId, error);
                              if (done)
                                  done(false);
                              return;
                          }
                          // 실행한 문장도 로그에 남긴다 (ALTER SESSION SET CURRENT_SCHEMA = ...)
                          const QString sql = result.value(QStringLiteral("sql")).toString();
                          const QString current = result.value(QStringLiteral("schema")).toString();
                          emit self->message(sql.isEmpty() ? tr("Current schema: %1").arg(current)
                                                           : tr("%1\nCurrent schema: %2").arg(sql, current),
                                             false);
                          self->setCurrentSchemaValue(current);
                          if (done)
                              done(true);
                      });
}

void QuerySession::refreshCurrentSchema(std::function<void(const QString &)> done)
{
    if (!isConnected() || !m_engine)
        return;
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("currentSchema"), params({{QStringLiteral("sessionId"), m_sessionId}}),
                      [self, done, sessionId](const QCborMap &result, const EngineError &error) {
                          if (self && error.isError())
                              self->recoverIfLost(sessionId, error);
                          if (!self || error.isError() || !self->isConnected())
                              return;
                          const QString current = result.value(QStringLiteral("schema")).toString();
                          self->setCurrentSchemaValue(current);
                          if (done)
                              done(current);
                      });
}

void QuerySession::setCurrentSchemaValue(const QString &schema)
{
    if (m_currentSchema == schema)
        return;
    m_currentSchema = schema;
    emit schemaChanged(schema);
}

void QuerySession::whenConnected(std::function<void(bool)> callback)
{
    if (m_connecting)
        m_connectWaiters.append(std::move(callback));
    else
        callback(isConnected());
}

void QuerySession::call(const QString &method, QCborMap params,
                        std::function<void(const QCborMap &, const EngineError &)> done)
{
    if (!isConnected() || !m_engine) {
        if (done)
            done({}, EngineError::of(tr("Not connected.")));
        return;
    }
    const QString sessionId = m_sessionId;
    QCborMap request = params;
    request.insert(QStringLiteral("sessionId"), sessionId);
    QPointer<QuerySession> self(this);
    m_engine->request(method, request, [self, done, method, params, sessionId](const QCborMap &result, const EngineError &error) {
        if (!self)
            return;
        if (error.isError() && self->canRetryAfterLoss(sessionId, error)) {
            // 쉬는 동안 끊긴 것을 실행하기 전에 알았다: 다시 접속해서 다시 보낸다
            self->reconnectAfterLoss(sessionId, [self, done, method, params, error](bool ok) {
                if (!self)
                    return;
                if (ok)
                    self->call(method, params, done);
                else if (done)
                    done({}, error);
            });
            return;
        }
        if (error.isError())
            self->recoverIfLost(sessionId, error);
        if (done)
            done(result, error);
    });
}

void QuerySession::disconnectFromServer()
{
    if (!isConnected())
        return;
    closeCursor();
    if (m_engine)
        m_engine->request(QStringLiteral("disconnect"), params({{QStringLiteral("sessionId"), m_sessionId}}));
    m_sessionId.clear();
    m_profileId.clear();
    m_serverInfo.clear();
    m_queue.clear();
    m_busy = false;
    setPendingTransaction(false);
    setOpenTransaction(false);
    setCurrentSchemaValue({});
    emit message(tr("Disconnected."), false);
    emit stateChanged();
}

void QuerySession::run(const QList<SqlStatement> &statements, int pageSize, int queryTimeoutSec)
{
    if (!isConnected() || m_busy || statements.isEmpty())
        return;

    m_queue = statements;
    m_total = int(statements.size());
    m_done = 0;
    m_pageSize = pageSize;
    m_queryTimeoutSec = queryTimeoutSec;
    setActivity(m_total > 1 ? tr("Running statement 1 of %1").arg(m_total) : tr("Running the query"), statements.first().text);
    setBusy(true);
    runNext();
}

void QuerySession::runNext()
{
    if (m_queue.isEmpty() || !m_engine || !isConnected()) {
        finishRun();
        return;
    }

    const SqlStatement statement = m_queue.takeFirst();
    setActivity(m_total > 1 ? tr("Running statement %1 of %2").arg(m_done + 1).arg(m_total) : tr("Running the query"),
                statement.text);
    // 실행하는 문장을 먼저 로그에 남긴다 (오래 걸리는 문장도 무엇이 실행 중인지 보인다).
    emit message(statementForLog(QStringLiteral("[%1/%2] SQL> ").arg(m_done + 1).arg(m_total), statement.text), false);
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("execute"),
                      params({{QStringLiteral("sessionId"), m_sessionId},
                              {QStringLiteral("sql"), statement.text},
                              {QStringLiteral("pageSize"), m_pageSize},
                              {QStringLiteral("queryTimeoutSec"), m_queryTimeoutSec}}),
                      [self, sessionId, statement](const QCborMap &result, const EngineError &error) {
                          if (self)
                              self->onExecuted(sessionId, statement, result, error);
                      });
}

void QuerySession::onExecuted(const QString &sessionId, const SqlStatement &statement, const QCborMap &result,
                              const EngineError &error)
{
    ++m_done;
    if (error.isError()) {
        // 오래 쉬는 동안 끊긴 것을 실행하기 전에 알았다: 다시 접속해서 이 문장부터 이어 간다.
        // 커밋하지 않은 변경이 있었으면 DB가 이미 되돌렸으므로 이어 가지 않고 알린다
        if (canRetryAfterLoss(sessionId, error)) {
            --m_done;
            m_queue.prepend(statement);
            QPointer<QuerySession> self(this);
            reconnectAfterLoss(sessionId, [self, statement, error](bool ok) {
                if (!self)
                    return;
                if (ok) {
                    emit self->message(tr("Reconnected. Running the statement again."), false);
                    self->runNext();
                    return;
                }
                ++self->m_done;
                emit self->message(tr("%1 Error: %2").arg(self->progress(), error.message), true);
                emit self->statementFinished(statement, false, 0, -1, error.message);
                emit self->statementFailed(statement, error);
                self->finishRun();
            });
            return;
        }
        emit message(tr("%1 Error: %2").arg(progress(), error.message), true);
        emit statementFinished(statement, false, 0, -1, error.message);
        emit statementFailed(statement, error);
        applyTransactionEffect(statement.text, false); // PostgreSQL: 실패한 트랜잭션도 롤백할 때까지 열려 있다
        m_queue.clear(); // 스크립트는 오류가 난 곳에서 멈춘다
        finishRun();
        // 실행 중에 끊겼다: 문장이 실행됐는지 모르므로 다시 보내지 않고, 다음 실행을 위해 다시 접속해 둔다
        if (error.connectionLost && m_sessionId == sessionId) {
            const bool mayHaveRun = !error.notRun && SqlSafety::mayModify(statement.text);
            QPointer<QuerySession> self(this);
            reconnectAfterLoss(sessionId, [self, mayHaveRun](bool ok) {
                if (!self || !ok)
                    return;
                emit self->message(mayHaveRun ? tr("Reconnected. It is not known whether the statement ran: check before "
                                                   "running it again.")
                                              : tr("Reconnected. Run the statement again."),
                                   false);
            });
        }
        return;
    }

    const QStringList output = toStringList(result.value(QStringLiteral("output")))
                               + toStringList(result.value(QStringLiteral("warnings")));
    if (!output.isEmpty())
        emit serverOutput(output);

    const qint64 elapsed = result.value(QStringLiteral("elapsedMs")).toInteger();
    const qint64 executeMs = result.value(QStringLiteral("executeMs")).toInteger(elapsed);
    m_info = {};
    m_info.executeMs = executeMs;
    m_info.fetchMs = qMax<qint64>(0, elapsed - executeMs);
    if (result.value(QStringLiteral("kind")).toString() == QStringLiteral("resultSet")) {
        closeCursor();
        const QCborArray rows = result.value(QStringLiteral("rows")).toArray();
        const bool hasMore = result.value(QStringLiteral("hasMore")).toBool();
        m_cursorId = result.value(QStringLiteral("cursorId")).toString();
        emit resultStarted(result.value(QStringLiteral("columns")).toArray());
        emit rowsReceived(rows, hasMore);
        m_info.kind = ExecutionInfo::Kind::ResultSet;
        m_info.rows = rows.size();
        m_info.hasMore = hasMore;
        // 수동 커밋의 SELECT ... FOR UPDATE: 잠근 행은 커밋·롤백할 때까지 남는다.
        // Oracle은 엔진이 DB에 물어본 값(inTransaction)을 주고, 다른 DB는 문장 글로 본다
        if (!m_autoCommit) {
            const QCborValue open = result.value(QStringLiteral("inTransaction"));
            if (open.isBool())
                setPendingTransaction(open.toBool());
            else if (SqlSafety::locksRows(statement.text))
                setPendingTransaction(true);
        }
        emit message(tr("%1 %n row(s) fetched in %2 ms%3", nullptr, int(rows.size()))
                         .arg(progress())
                         .arg(elapsed)
                         .arg(hasMore ? tr(" (scroll to load more)") : QString()),
                     false);
    } else {
        const qint64 count = result.value(QStringLiteral("updateCount")).toInteger(-1);
        const bool dml = SqlSafety::isDml(statement.text);
        const QString what = dml && count >= 0 ? tr("%n row(s) affected", nullptr, int(count)) : tr("Done");
        emit message(tr("%1 %2 in %3 ms").arg(progress(), what).arg(elapsed), false);
        // Oracle은 PL/SQL 블록·DDL·COMMIT 뒤에 엔진이 DB에 물어본 값을 준다 (inTransaction).
        // 그 값이 있으면 그대로 따르고(DDL은 커밋하므로 꺼진다), 없으면 DML이면 켠다.
        const QCborValue open = result.value(QStringLiteral("inTransaction"));
        if (!m_autoCommit && open.isBool())
            setPendingTransaction(open.toBool());
        else if (dml && !m_autoCommit)
            setPendingTransaction(true);
        m_info.kind = dml && count >= 0 ? ExecutionInfo::Kind::Update : ExecutionInfo::Kind::Other;
        m_info.rows = qMax<qint64>(0, count);
    }
    applyTransactionEffect(statement.text, true);
    if (const QCborMap compiled = result.value(QStringLiteral("compiled")).toMap(); !compiled.isEmpty())
        emit compileFinished(statement, compiled);
    emit executionInfoChanged(m_info);
    emit statementFinished(statement, true, elapsed,
                           m_info.kind == ExecutionInfo::Kind::Other ? -1 : m_info.rows, QString());
    emit statementSucceeded(statement);
    runNext();
}

void QuerySession::finishRun()
{
    m_queue.clear();
    setBusy(false);
}

void QuerySession::fetchMore(int count)
{
    if (m_cursorId.isEmpty() || m_fetching || !m_engine)
        return;
    m_fetching = true;
    QPointer<QuerySession> self(this);
    const QString cursorId = m_cursorId;
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("fetch"),
                      params({{QStringLiteral("sessionId"), m_sessionId},
                              {QStringLiteral("cursorId"), cursorId},
                              {QStringLiteral("count"), count}}),
                      [self, cursorId, sessionId](const QCborMap &result, const EngineError &error) {
                          if (!self || self->m_cursorId != cursorId)
                              return;
                          self->m_fetching = false;
                          if (error.isError()) {
                              self->m_cursorId.clear();
                              emit self->message(tr("Could not load more rows: %1").arg(error.message), true);
                              emit self->rowsReceived({}, false);
                              self->recoverIfLost(sessionId, error); // 남은 행은 사라졌다. 다시 실행할 수 있게 다시 접속한다
                              return;
                          }
                          const bool hasMore = result.value(QStringLiteral("hasMore")).toBool();
                          if (!hasMore)
                              self->m_cursorId.clear();
                          const QCborArray rows = result.value(QStringLiteral("rows")).toArray();
                          emit self->rowsReceived(rows, hasMore);
                          self->m_info.rows += rows.size();
                          self->m_info.hasMore = hasMore;
                          self->m_info.fetchMs += result.value(QStringLiteral("elapsedMs")).toInteger();
                          emit self->executionInfoChanged(self->m_info);
                      });
}

void QuerySession::interrupt()
{
    if (isConnected() && m_engine)
        m_engine->request(QStringLiteral("cancel"), params({{QStringLiteral("sessionId"), m_sessionId}}));
}

void QuerySession::cancel()
{
    if (!m_busy || !m_engine)
        return;
    m_queue.clear();
    m_engine->request(QStringLiteral("cancel"), params({{QStringLiteral("sessionId"), m_sessionId}}));
    emit message(tr("Cancel requested."), false);
}

void QuerySession::commit()
{
    if (!isConnected() || m_busy || !m_engine)
        return;
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("commit"), params({{QStringLiteral("sessionId"), m_sessionId}}),
                      [self, sessionId](const QCborMap &, const EngineError &error) {
                          if (!self)
                              return;
                          if (error.isError()) {
                              emit self->message(tr("Commit failed: %1").arg(error.message), true);
                              self->recoverIfLost(sessionId, error);
                              return;
                          }
                          self->setPendingTransaction(false);
                          self->setOpenTransaction(false);
                          emit self->message(tr("Committed."), false);
                      });
}

void QuerySession::rollback()
{
    if (!isConnected() || m_busy || !m_engine)
        return;
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("rollback"), params({{QStringLiteral("sessionId"), m_sessionId}}),
                      [self, sessionId](const QCborMap &, const EngineError &error) {
                          if (!self)
                              return;
                          if (error.isError()) {
                              emit self->message(tr("Rollback failed: %1").arg(error.message), true);
                              self->recoverIfLost(sessionId, error); // 끊긴 연결의 변경은 DB가 이미 되돌렸다
                              return;
                          }
                          self->setPendingTransaction(false);
                          self->setOpenTransaction(false);
                          emit self->message(tr("Rolled back."), false);
                          self->refreshCurrentSchema(); // PostgreSQL은 트랜잭션 안의 SET search_path도 되돌린다
                      });
}

void QuerySession::setAutoCommit(bool autoCommit)
{
    if (m_autoCommit == autoCommit)
        return;
    m_autoCommit = autoCommit;
    if (!isConnected() || !m_engine) {
        emit stateChanged();
        return;
    }
    // JDBC는 자동 커밋으로 바꿀 때 진행 중인 트랜잭션을 커밋한다.
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("setAutoCommit"),
                      params({{QStringLiteral("sessionId"), m_sessionId}, {QStringLiteral("autoCommit"), autoCommit}}),
                      [self, autoCommit, sessionId](const QCborMap &, const EngineError &error) {
                          if (!self)
                              return;
                          if (error.isError()) {
                              // 끊겼으면 새 커밋 방식(m_autoCommit)으로 다시 접속한다
                              if (!error.connectionLost)
                                  emit self->message(tr("Could not change the commit mode: %1").arg(error.message), true);
                              self->recoverIfLost(sessionId, error);
                              return;
                          }
                          if (autoCommit && self->m_pendingTransaction) {
                              self->setPendingTransaction(false);
                              emit self->message(tr("Pending changes were committed (auto-commit on)."), false);
                          }
                          if (autoCommit)
                              self->setOpenTransaction(false); // 열린 트랜잭션도 커밋되어 잠금이 풀린다
                          emit self->stateChanged();
                      });
}

void QuerySession::executeBatch(const QStringList &statements, bool stopOnError,
                                std::function<void(const QCborMap &, const EngineError &)> done)
{
    if (!isConnected() || m_busy || !m_engine) {
        done({}, EngineError::of(tr("The tab is not connected or is busy.")));
        return;
    }
    setActivity(tr("Running %n statement(s)", nullptr, int(statements.size())), statements.value(0));
    setBusy(true);
    QCborArray list;
    for (const QString &sql : statements)
        list.append(sql);
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    m_engine->request(QStringLiteral("executeBatch"),
                      params({{QStringLiteral("sessionId"), m_sessionId},
                              {QStringLiteral("statements"), list},
                              {QStringLiteral("stopOnError"), stopOnError}}),
                      [self, done, sessionId, statements, stopOnError](const QCborMap &result, const EngineError &error) {
                          if (!self)
                              return;
                          // 쉬는 동안 끊긴 것을 실행하기 전에 알았다: 다시 접속해서 다시 보낸다 (아무것도 실행되지 않았다)
                          if (error.isError() && self->canRetryAfterLoss(sessionId, error)) {
                              self->reconnectAfterLoss(sessionId, [self, done, error, statements, stopOnError](bool ok) {
                                  if (!self)
                                      return;
                                  self->setBusy(false);
                                  if (ok)
                                      self->executeBatch(statements, stopOnError, done);
                                  else
                                      done({}, error);
                              });
                              return;
                          }
                          self->setBusy(false);
                          if (error.isError())
                              self->recoverIfLost(sessionId, error);
                          // 수동 커밋이면 커밋하기 전까지 남는다
                          if (!error.isError() && result.value(QStringLiteral("executed")).toInteger() > 0 && !self->m_autoCommit)
                              self->setPendingTransaction(true);
                          done(result, error);
                      });
}

void QuerySession::insertTestData(QCborMap params, std::function<void(const QCborMap &, const EngineError &)> done)
{
    if (!isConnected() || m_busy || !m_engine) {
        done({}, EngineError::of(tr("The tab is not connected or is busy.")));
        return;
    }
    setActivity(tr("Inserting test data"), params.value(QStringLiteral("table")).toString());
    setBusy(true);
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    params.insert(QStringLiteral("sessionId"), m_sessionId);
    params.insert(QStringLiteral("mode"), QStringLiteral("insert"));
    m_engine->request(QStringLiteral("testData"), params, [self, done, sessionId, params](const QCborMap &result, const EngineError &error) {
        if (!self)
            return;
        if (error.isError() && self->canRetryAfterLoss(sessionId, error)) {
            self->reconnectAfterLoss(sessionId, [self, done, error, params](bool ok) {
                if (!self)
                    return;
                self->setBusy(false);
                if (ok)
                    self->insertTestData(params, done);
                else
                    done({}, error);
            });
            return;
        }
        self->setBusy(false);
        if (error.isError())
            self->recoverIfLost(sessionId, error);
        if (!error.isError() && result.value(QStringLiteral("inserted")).toInteger() > 0 && !self->m_autoCommit)
            self->setPendingTransaction(true);
        done(result, error);
    });
}

void QuerySession::explain(const SqlStatement &statement, bool actual)
{
    if (!isConnected() || m_busy || !m_engine)
        return;
    setActivity(actual ? tr("Running the statement for its actual plan") : tr("Getting the estimated plan"), statement.text);
    setBusy(true);
    emit message(statementForLog(actual ? QStringLiteral("EXPLAIN ANALYZE> ") : QStringLiteral("EXPLAIN> "), statement.text), false);
    QPointer<QuerySession> self(this);
    const QString sessionId = m_sessionId;
    QCborMap request = params({{QStringLiteral("sessionId"), m_sessionId}, {QStringLiteral("sql"), statement.text}});
    if (actual)
        request.insert(QStringLiteral("actual"), true);
    m_engine->request(QStringLiteral("explain"), request,
                      [self, statement, actual, sessionId](const QCborMap &result, const EngineError &error) {
                          if (!self)
                              return;
                          const auto fail = [self, statement](const EngineError &error) {
                              emit self->message(tr("Explain failed: %1").arg(error.message), true);
                              // 오류 위치는 엔진이 앞에 붙인 EXPLAIN 구문 기준이라 에디터 위치와 맞지 않는다.
                              EngineError withoutPosition = error;
                              withoutPosition.position = -1;
                              withoutPosition.line = -1;
                              emit self->statementFailed(statement, withoutPosition);
                          };
                          // 쉬는 동안 끊긴 것을 실행하기 전에 알았다: 다시 접속해서 다시 묻는다
                          if (error.isError() && self->canRetryAfterLoss(sessionId, error)) {
                              self->reconnectAfterLoss(sessionId, [self, statement, actual, error, fail](bool ok) {
                                  if (!self)
                                      return;
                                  self->setBusy(false);
                                  if (ok)
                                      self->explain(statement, actual);
                                  else
                                      fail(error);
                              });
                              return;
                          }
                          self->setBusy(false);
                          if (error.isError()) {
                              fail(error);
                              self->recoverIfLost(sessionId, error);
                              return;
                          }
                          const qint64 elapsed = result.value(QStringLiteral("elapsedMs")).toInteger();
                          // EXPLAIN도 테이블을 열어 수동 커밋이면 잠금을 쥔다 (실제 계획도 세이브포인트까지만 되돌려
                          // 트랜잭션은 열려 있다. 자동 커밋이면 엔진이 모두 되돌리고, 이 함수는 아무것도 하지 않는다)
                          self->applyTransactionEffect(QStringLiteral("EXPLAIN ") + statement.text, true);
                          if (!actual)
                              emit self->message(tr("Estimated plan in %1 ms").arg(elapsed), false);
                          else if (result.value(QStringLiteral("rolledBack")).toBool())
                              emit self->message(tr("Actual plan in %1 ms. The statement ran and its changes were rolled back.").arg(elapsed), false);
                          else
                              emit self->message(tr("Actual plan in %1 ms. The statement ran.").arg(elapsed), false);
                          // 계획 비교에 쓰도록 문장을 함께 (계획 보기는 쓰지 않는다)
                          QCborMap plan = result;
                          plan.insert(QStringLiteral("sql"), statement.text);
                          emit self->planReceived(plan);
                          ExecutionInfo info;
                          info.kind = ExecutionInfo::Kind::Plan;
                          info.actualPlan = actual;
                          info.executeMs = elapsed;
                          emit self->executionInfoChanged(info);
                      });
}

void QuerySession::closeCursor()
{
    if (m_cursorId.isEmpty())
        return;
    if (m_engine && isConnected()) {
        m_engine->request(QStringLiteral("closeCursor"),
                          params({{QStringLiteral("sessionId"), m_sessionId}, {QStringLiteral("cursorId"), m_cursorId}}));
    }
    m_cursorId.clear();
    m_fetching = false;
}

void QuerySession::markDisconnected(const QString &reason)
{
    m_sessionId.clear();
    m_profileId.clear();
    m_serverInfo.clear();
    m_cursorId.clear();
    m_queue.clear();
    m_connecting = false;
    m_busy = false;
    m_fetching = false;
    m_pendingTransaction = false;
    m_openTransaction = false;
    setCurrentSchemaValue({});
    emit message(reason, true);
    emit stateChanged();
}

void QuerySession::reconnectAfterLoss(const QString &lostSessionId, std::function<void(bool)> done)
{
    if (m_sessionId != lostSessionId) {
        // 이미 다시 접속하는 중이거나 다시 접속했다
        if (m_connecting && done)
            m_connectWaiters.append(std::move(done));
        else if (done)
            done(isConnected());
        return;
    }
    const bool changesLost = m_pendingTransaction;
    m_lastLoss.start();
    if (m_engine) // 엔진의 끊긴 세션을 닫는다 (커서·스레드 정리)
        m_engine->request(QStringLiteral("disconnect"), params({{QStringLiteral("sessionId"), lostSessionId}}));
    m_sessionId.clear();
    m_cursorId.clear();
    m_fetching = false;
    m_pendingTransaction = false;
    m_openTransaction = false;
    emit message(changesLost ? tr("The connection to the database was lost. The database rolled back the uncommitted "
                                  "changes. Reconnecting ...")
                             : tr("The connection to the database was lost. Reconnecting ..."),
                 true);
    emit connectionLost(changesLost);
    if (!m_engine || m_spec.url.isEmpty()) {
        setCurrentSchemaValue({});
        emit stateChanged();
        if (done)
            done(false);
        return;
    }
    // 같은 설정으로 다시 접속한다: 지금 커밋 방식, 지금 스키마 (USE·SET search_path로 바꾼 것도)
    ConnectSpec spec = m_spec;
    spec.autoCommit = m_autoCommit;
    if (!m_currentSchema.isEmpty())
        spec.schema = m_currentSchema;
    QPointer<QuerySession> self(this);
    connectTo(spec, m_profileId, [self, done](bool ok) {
        if (self && !ok)
            self->setCurrentSchemaValue({});
        if (done)
            done(ok);
    });
}

void QuerySession::recoverIfLost(const QString &sessionId, const EngineError &error)
{
    if (error.connectionLost)
        reconnectAfterLoss(sessionId);
}

bool QuerySession::canRetryAfterLoss(const QString &sessionId, const EngineError &error) const
{
    if (!error.connectionLost || !error.notRun)
        return false;
    if (m_sessionId != sessionId)
        return true; // 다른 요청이 먼저 알고 다시 접속하는 중이다 (잃은 변경은 그쪽이 알렸다)
    // 커밋하지 않은 변경은 DB가 되돌렸다: 이어서 실행하지 않고 알린다. 다시 접속하자마자 또 끊겨도 되풀이하지 않는다
    return !m_pendingTransaction && !(m_lastLoss.isValid() && m_lastLoss.elapsed() < 10000);
}

void QuerySession::setActivity(const QString &title, const QString &detail)
{
    if (m_activityTitle == title && m_activityDetail == detail)
        return;
    m_activityTitle = title;
    m_activityDetail = detail;
    emit activityChanged(title, detail);
}

void QuerySession::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit stateChanged();
}

void QuerySession::setPendingTransaction(bool pending)
{
    if (m_pendingTransaction == pending)
        return;
    m_pendingTransaction = pending;
    emit stateChanged();
}

void QuerySession::setOpenTransaction(bool open)
{
    if (m_openTransaction == open)
        return;
    m_openTransaction = open;
    emit stateChanged();
}

// MySQL·MariaDB·PostgreSQL 수동 커밋: SELECT만 해도 트랜잭션이 열려 잠금을 쥔다 (Oracle은 엔진이 DB에 묻는다).
// 입력한 COMMIT·ROLLBACK과 MySQL이 스스로 커밋하는 DDL은 바꾼 데이터 표시도 끈다
void QuerySession::applyTransactionEffect(const QString &sql, bool succeeded)
{
    if (m_autoCommit)
        return;
    switch (SqlSafety::transactionEffect(sql, m_dialect, succeeded)) {
    case SqlSafety::TransactionEffect::Opens:
        setOpenTransaction(true);
        break;
    case SqlSafety::TransactionEffect::Ends:
        setPendingTransaction(false);
        setOpenTransaction(false);
        break;
    case SqlSafety::TransactionEffect::None:
        break;
    }
}

QString QuerySession::progress() const
{
    return QStringLiteral("[%1/%2]").arg(m_done).arg(m_total);
}
