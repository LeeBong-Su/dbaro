#include "MetadataService.h"

#include "ipc/EngineClient.h"

MetadataService::MetadataService(EngineClient *engine, QObject *parent)
    : QObject(parent)
    , m_engine(engine)
{
    if (engine) {
        connect(engine, &EngineClient::engineStopped, this, [this] {
            // 엔진과 함께 세션도 사라졌다. 캐시는 그대로 두고 다음 요청 때 다시 접속한다.
            ++m_generation;
            const QStringList ids = m_sessions.keys();
            m_sessions.clear();
            m_waiting.clear();
            m_inflight.clear();
            for (const QString &id : ids)
                emit connectionChanged(id, false);
        });
    }
}

MetadataService::~MetadataService()
{
    disconnectAll();
}

void MetadataService::setSpecProvider(SpecProvider provider)
{
    m_specProvider = std::move(provider);
}

void MetadataService::setProfiles(const QList<ConnectionProfile> &profiles)
{
    disconnectAll();
    m_profiles = profiles;
    m_variants.clear();
    m_cache.clear();
}

const ConnectionProfile *MetadataService::profile(const QString &profileId) const
{
    for (const ConnectionProfile &profile : m_profiles) {
        if (profile.id == profileId)
            return &profile;
    }
    // 같은 연결의 다른 데이터베이스: DB만 바꾼 사본 (연결 설정이 바뀌면 다시 맞춘다)
    const QString baseId = Db::baseProfileId(profileId);
    if (baseId == profileId)
        return nullptr;
    const ConnectionProfile *base = profile(baseId);
    if (!base || !Db::canSwitchDatabase(base->type))
        return nullptr;
    ConnectionProfile &variant = m_variants[profileId];
    variant = *base;
    variant.id = profileId;
    variant.database = Db::databaseOf(profileId);
    return &variant;
}

QString MetadataService::cacheKey(const QString &profileId, const QString &method, const QCborMap &params)
{
    QStringList parts{profileId, method};
    QStringList keys;
    for (auto it = params.constBegin(); it != params.constEnd(); ++it)
        keys << it.key().toString();
    keys.sort();
    for (const QString &key : std::as_const(keys)) {
        const QCborValue value = params.value(key);
        // 목록·맵(metaResolve의 parts·quoted)은 toVariant().toString()이 빈 글이라 모든 이름이 한 캐시를 쓰게 된다
        const QString text = value.isArray() || value.isMap() ? value.toDiagnosticNotation() : value.toVariant().toString();
        parts << key + u'=' + text;
    }
    return parts.join(QChar(0x1f));
}

std::optional<QCborMap> MetadataService::cached(const QString &profileId, const QString &method,
                                                const QCborMap &params) const
{
    const auto it = m_cache.constFind(cacheKey(profileId, method, params));
    if (it == m_cache.constEnd())
        return std::nullopt;
    return it.value();
}

bool MetadataService::isLoading(const QString &profileId, const QString &method, const QCborMap &params) const
{
    return m_inflight.contains(cacheKey(profileId, method, params));
}

void MetadataService::invalidate(const QString &profileId)
{
    // 연결 id면 그 연결의 다른 DB 캐시도 (DB를 가리키는 id면 그 DB만)
    const bool wholeConnection = Db::baseProfileId(profileId) == profileId;
    for (auto it = m_cache.begin(); it != m_cache.end();) {
        const QString owner = it.key().section(QChar(0x1f), 0, 0);
        if (owner == profileId || (wholeConnection && Db::baseProfileId(owner) == profileId))
            it = m_cache.erase(it);
        else
            ++it;
    }
    emit invalidated(profileId);
}

void MetadataService::request(const QString &profileId, const QString &method, const QCborMap &params,
                              Callback callback, bool interactive, bool refresh)
{
    const QString key = cacheKey(profileId, method, params);
    if (!refresh) {
        const auto hit = m_cache.constFind(key);
        if (hit != m_cache.constEnd()) {
            callback(hit.value(), {});
            return;
        }
    }
    if (m_inflight.contains(key)) {
        m_inflight[key].append(callback);
        return;
    }
    m_inflight.insert(key, {callback});

    const int generation = m_generation;
    QPointer<MetadataService> self(this);
    auto finish = [self, key, generation, profileId](const QCborMap &result, const QString &error) {
        if (!self || generation != self->m_generation)
            return;
        const QList<Callback> callbacks = self->m_inflight.take(key);
        if (error.isEmpty()) {
            self->m_cache.insert(key, result);
            emit self->loaded(profileId);
        }
        for (const Callback &waiting : callbacks)
            waiting(result, error);
    };

    send(profileId, method, params, interactive, false, finish);
}

void MetadataService::send(const QString &profileId, const QString &method, const QCborMap &params, bool interactive,
                           bool retried, Callback finish)
{
    QPointer<MetadataService> self(this);
    withSession(profileId, interactive,
                [self, profileId, method, params, interactive, retried, finish](const QString &sessionId, const QString &error) {
        if (!self)
            return;
        if (!error.isEmpty() || !self->m_engine) {
            finish({}, error.isEmpty() ? tr("The engine is not available.") : error);
            return;
        }
        QCborMap withSessionId = params;
        withSessionId.insert(QStringLiteral("sessionId"), sessionId);
        const int generation = self->m_generation;
        self->m_engine->request(method, withSessionId,
                                [self, profileId, method, params, interactive, retried, finish, sessionId, generation](
                                    const QCborMap &result, const EngineError &engineError) {
            // 메타데이터 세션이 끊겼다 (세션 종료, DB 재시작, 유휴 시간 제한): 버리고 다시 접속해서 한 번 더 묻는다.
            // 메타데이터 조회는 읽기만 하므로 다시 보내도 된다
            if (self && engineError.connectionLost && generation == self->m_generation) {
                self->dropSession(profileId, sessionId);
                if (!retried) {
                    self->send(profileId, method, params, interactive, true, finish);
                    return;
                }
            }
            finish(result, engineError.message);
        });
    });
}

void MetadataService::dropSession(const QString &profileId, const QString &sessionId)
{
    if (m_sessions.value(profileId) != sessionId)
        return; // 그 사이에 이미 다시 접속했다
    m_sessions.remove(profileId);
    if (m_engine) {
        QCborMap params;
        params.insert(QStringLiteral("sessionId"), sessionId);
        m_engine->request(QStringLiteral("disconnect"), params);
    }
    emit connectionChanged(profileId, false);
}

void MetadataService::withSession(const QString &profileId, bool interactive, SessionCallback callback)
{
    if (m_sessions.contains(profileId)) {
        callback(m_sessions.value(profileId), {});
        return;
    }
    if (m_waiting.contains(profileId)) {
        m_waiting[profileId].append(callback);
        return;
    }

    const ConnectionProfile *connection = profile(profileId);
    if (!connection || !m_engine) {
        callback({}, tr("The connection is not available."));
        return;
    }
    // 다른 DB를 가리키는 id여도 비밀번호는 원래 연결 id로 찾는다
    ConnectionProfile target = *connection;
    target.id = Db::baseProfileId(profileId);
    ConnectSpec spec;
    if (!m_specProvider || !m_specProvider(target, &spec, interactive)) {
        callback({}, interactive ? tr("Connection cancelled.") : tr("Not connected yet."));
        return;
    }
    spec.autoCommit = true; // 메타데이터는 조회만 한다

    m_waiting.insert(profileId, {callback});
    const int generation = m_generation;
    QPointer<MetadataService> self(this);
    m_engine->request(QStringLiteral("connect"), spec.toCbor(),
                      [self, profileId, generation](const QCborMap &result, const EngineError &error) {
                          if (!self)
                              return;
                          const QString sessionId = result.value(QStringLiteral("sessionId")).toString();
                          if (generation != self->m_generation) {
                              // 그 사이에 연결 목록이 바뀌었다: 늦게 열린 연결은 바로 닫는다.
                              if (!sessionId.isEmpty() && self->m_engine) {
                                  QCborMap params;
                                  params.insert(QStringLiteral("sessionId"), sessionId);
                                  self->m_engine->request(QStringLiteral("disconnect"), params);
                              }
                              return;
                          }
                          const QList<SessionCallback> callbacks = self->m_waiting.take(profileId);
                          if (error.isError()) {
                              for (const SessionCallback &waiting : callbacks)
                                  waiting({}, tr("Connection failed: %1").arg(error.message));
                              return;
                          }
                          self->m_sessions.insert(profileId, sessionId);
                          emit self->connectionChanged(profileId, true);
                          for (const SessionCallback &waiting : callbacks)
                              waiting(sessionId, {});
                      });
}

void MetadataService::disconnectProfile(const QString &profileId)
{
    if (Db::baseProfileId(profileId) == profileId) {
        // 그 연결의 다른 DB 세션도 닫는다
        const QStringList ids = m_sessions.keys();
        for (const QString &id : ids) {
            if (id != profileId && Db::baseProfileId(id) == profileId)
                disconnectProfile(id);
        }
    }
    const QString sessionId = m_sessions.take(profileId);
    if (!sessionId.isEmpty() && m_engine) {
        QCborMap params;
        params.insert(QStringLiteral("sessionId"), sessionId);
        m_engine->request(QStringLiteral("disconnect"), params);
    }
    invalidate(profileId);
    if (!sessionId.isEmpty())
        emit connectionChanged(profileId, false);
}

void MetadataService::disconnectAll()
{
    ++m_generation;
    if (m_engine) {
        for (const QString &sessionId : std::as_const(m_sessions)) {
            QCborMap params;
            params.insert(QStringLiteral("sessionId"), sessionId);
            m_engine->request(QStringLiteral("disconnect"), params);
        }
    }
    const QStringList ids = m_sessions.keys();
    m_sessions.clear();
    m_waiting.clear();
    m_inflight.clear();
    for (const QString &id : ids)
        emit connectionChanged(id, false);
}
