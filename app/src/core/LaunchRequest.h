#pragma once

#include "ConnectionProfile.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

// 다른 프로그램이 dbaro.exe를 실행하며 넘긴 접속 정보 (--connect).
// DB 접근 제어 솔루션의 "접속" 단추처럼, 접속할 DB와 계정·비밀번호를 넘겨 DBaro를 바로 그 DB에 붙게 한다.
//
//   dbaro.exe --connect --type=Oracle --host=10.0.0.5 --port=1521 --db=ORCL --user=scott --password=tiger
//
// - 값은 늘 --이름=값 꼴이다 (값이 비어도 다음 인자를 값으로 잘못 읽지 않게). 실행하는 쪽이 따옴표째 넘겨도 벗긴다.
// - 바뀌지 않은 자리 표시(<%database%> 같은 템플릿 글)는 빈 값으로 본다.
// - type: Oracle, Tibero, MySQL, MariaDB, PostgreSQL (대소문자·버전 글 무시). 없으면 저장된 연결이나 포트로 짐작한다.
// - db: Oracle·Tibero는 서비스 이름, MySQL·MariaDB·PostgreSQL은 데이터베이스
// - role: Oracle 접속 역할 (default, sysdba, sysoper). DBaro는 아직 default만 접속한다
// - name: 새로 저장할 때의 연결 이름 (없으면 user@host:port/db)
namespace LaunchRequest {

struct Request
{
    QString typeText;             // 넘어온 DB 종류 글 그대로
    std::optional<DbType> type;   // 알아본 DB 종류 (모르면 없음)
    QString host;
    int port = 0;
    QString database;
    QString user;
    QString password;
    QString role;
    QString name;
};

// 인자에 --connect가 있는가
bool isConnect(const QStringList &arguments);
Request parse(const QStringList &arguments);

// "Oracle", "ORACLE 19c", "MariaDB", "PostgreSQL", "postgres", "Tibero" ... 모르는 종류면 없음
std::optional<DbType> typeFromText(const QString &text);
// 잘 알려진 포트로 짐작 (1521 Oracle, 8629 Tibero, 3306 MySQL, 5432 PostgreSQL)
std::optional<DbType> typeFromPort(int port);

// 같은 DB·계정의 저장된 연결 id (종류·호스트·포트·계정, db가 있으면 db까지 같은 것). 여럿이면 recent 순서가 앞선 것
QString findProfile(const QList<ConnectionProfile> &profiles, const Request &request, const QStringList &recent);

// 새로 저장할 연결 (비밀번호는 저장하지 않는다: 실행하는 쪽이 매번 넘긴다). 이름이 겹치면 (2), (3)을 붙인다
ConnectionProfile newProfile(const Request &request, const QList<ConnectionProfile> &profiles);
// 사용자가 더 채워야 하는가 (종류를 모르거나, 그 종류에 꼭 필요한 DB·서비스 이름이 비었거나)
bool needsDetails(const Request &request);

} // namespace LaunchRequest
