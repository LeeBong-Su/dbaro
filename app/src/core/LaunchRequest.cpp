#include "LaunchRequest.h"

#include <QRegularExpression>
#include <QSet>

namespace {

// 실행하는 쪽이 인자를 공백으로만 나눠 따옴표가 남은 경우
QString unquote(QString text)
{
    text = text.trimmed();
    if (text.size() >= 2 && ((text.startsWith(u'"') && text.endsWith(u'"')) || (text.startsWith(u'\'') && text.endsWith(u'\''))))
        text = text.mid(1, text.size() - 2);
    return text;
}

// 바뀌지 않은 템플릿 자리(<%database%>)는 값이 없는 것
QString value(const QString &text)
{
    static const QRegularExpression placeholder(QStringLiteral(R"(^<%[A-Za-z_0-9]*%>$)"));
    const QString trimmed = text.trimmed();
    return placeholder.match(trimmed).hasMatch() ? QString() : text;
}

bool caseInsensitiveUser(DbType type)
{
    return type == DbType::Oracle || type == DbType::Tibero; // 따옴표 없는 Oracle 계정은 대문자로 바뀐다
}

bool sameUser(DbType type, const QString &a, const QString &b)
{
    return a.compare(b, caseInsensitiveUser(type) ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
}

bool sameDatabase(DbType type, const QString &a, const QString &b)
{
    // Oracle 서비스 이름, MySQL(Windows)·대부분의 DB 이름은 대소문자를 가리지 않는다. PostgreSQL은 가린다
    return a.compare(b, type == DbType::PostgreSQL ? Qt::CaseSensitive : Qt::CaseInsensitive) == 0;
}

} // namespace

namespace LaunchRequest {

bool isConnect(const QStringList &arguments)
{
    for (const QString &argument : arguments) {
        if (unquote(argument) == u"--connect")
            return true;
    }
    return false;
}

Request parse(const QStringList &arguments)
{
    Request request;
    for (const QString &raw : arguments) {
        const QString argument = unquote(raw);
        if (!argument.startsWith(QStringLiteral("--")))
            continue;
        const qsizetype equals = argument.indexOf(u'=');
        if (equals < 0)
            continue;
        const QString key = argument.mid(2, equals - 2).toLower();
        const QString text = value(argument.mid(equals + 1));
        if (key == u"type")
            request.typeText = text.trimmed();
        else if (key == u"host")
            request.host = text.trimmed();
        else if (key == u"port")
            request.port = text.trimmed().toInt();
        else if (key == u"db")
            request.database = text.trimmed();
        else if (key == u"user")
            request.user = text.trimmed();
        else if (key == u"password")
            request.password = text; // 앞뒤 공백도 비밀번호일 수 있다
        else if (key == u"role")
            request.role = text.trimmed().toLower();
        else if (key == u"name")
            request.name = text.trimmed();
    }
    request.type = typeFromText(request.typeText);
    return request;
}

std::optional<DbType> typeFromText(const QString &text)
{
    const QString t = text.toLower();
    if (t.contains(QStringLiteral("tibero")))
        return DbType::Tibero;
    if (t.contains(QStringLiteral("oracle")))
        return DbType::Oracle;
    if (t.contains(QStringLiteral("maria")))
        return DbType::MariaDB;
    if (t.contains(QStringLiteral("mysql")))
        return DbType::MySQL;
    if (t.contains(QStringLiteral("postgre")) || t == QStringLiteral("pg") || t == QStringLiteral("pgsql"))
        return DbType::PostgreSQL;
    return std::nullopt;
}

std::optional<DbType> typeFromPort(int port)
{
    switch (port) {
    case 1521: return DbType::Oracle;
    case 8629: return DbType::Tibero;
    case 3306: return DbType::MySQL;
    case 5432: return DbType::PostgreSQL;
    default: return std::nullopt;
    }
}

QString findProfile(const QList<ConnectionProfile> &profiles, const Request &request, const QStringList &recent)
{
    // MySQL로 넘어와도 MariaDB로 저장한 연결이면 같은 DB다 (반대도)
    const auto sameType = [&request](DbType type) {
        if (!request.type || type == *request.type)
            return true;
        const auto mysqlFamily = [](DbType t) { return t == DbType::MySQL || t == DbType::MariaDB; };
        return mysqlFamily(type) && mysqlFamily(*request.type);
    };
    QList<const ConnectionProfile *> matches;
    QList<const ConnectionProfile *> sameFamily; // MySQL ↔ MariaDB
    for (const ConnectionProfile &profile : profiles) {
        if (!sameType(profile.type))
            continue;
        if (profile.host.compare(request.host, Qt::CaseInsensitive) != 0 || profile.port != request.port)
            continue;
        if (!request.user.isEmpty() && !sameUser(profile.type, profile.user, request.user))
            continue;
        if (!request.database.isEmpty() && !sameDatabase(profile.type, profile.database, request.database))
            continue;
        (!request.type || profile.type == *request.type ? matches : sameFamily).append(&profile);
    }
    if (matches.isEmpty())
        matches = sameFamily; // 같은 종류로 저장한 연결이 먼저
    if (matches.isEmpty())
        return {};
    for (const QString &id : recent) {
        for (const ConnectionProfile *profile : std::as_const(matches)) {
            if (profile->id == id)
                return id;
        }
    }
    return matches.first()->id;
}

ConnectionProfile newProfile(const Request &request, const QList<ConnectionProfile> &profiles)
{
    const DbType type = request.type.value_or(typeFromPort(request.port).value_or(DbType::Oracle));
    ConnectionProfile profile = ConnectionProfile::create(type);
    profile.host = request.host;
    if (request.port > 0)
        profile.port = request.port;
    profile.database = request.database;
    profile.user = request.user;
    profile.savePassword = false; // 실행하는 쪽(접근 제어 솔루션)이 접속할 때마다 넘긴다

    QString base = request.name;
    if (base.isEmpty()) {
        base = request.user.isEmpty() ? request.host : request.user + u'@' + request.host;
        base += u':' + QString::number(profile.port);
        if (!request.database.isEmpty())
            base += u'/' + request.database;
    }
    QSet<QString> names;
    for (const ConnectionProfile &existing : profiles)
        names.insert(existing.name.toLower());
    profile.name = base;
    for (int n = 2; names.contains(profile.name.toLower()); ++n)
        profile.name = QStringLiteral("%1 (%2)").arg(base).arg(n);
    return profile;
}

bool needsDetails(const Request &request)
{
    const std::optional<DbType> type = request.type ? request.type : typeFromPort(request.port);
    if (!type)
        return true;
    return Db::databaseRequired(*type) && request.database.isEmpty();
}

} // namespace LaunchRequest
