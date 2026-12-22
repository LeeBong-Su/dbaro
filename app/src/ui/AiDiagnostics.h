#pragma once

#include "core/ConnectionProfile.h"

#include <QCborArray>
#include <QCborMap>
#include <QJsonArray>
#include <QJsonObject>

// AI 도우미의 진단 도구. 모두 읽기만 한다 (시스템 뷰를 읽는 엔진의 DBA 메서드):
// - health_check: DB 점검 리포트(healthCheck), 찾은 것마다 고치는 문장(실행하지 않음)
// - list_sessions, lock_waits: 지금 세션·대기·막는 세션(monitorSessions), 락 대기(monitorLocks)
// - top_sql, sql_plan: 누적 통계로 무거운 SQL(monitorTopSql), 그 SQL의 계획(monitorSqlPlan: Oracle 공유 풀, 그 밖은 EXPLAIN)
// - table_stats, list_parameters, space_usage, list_jobs: 옵티마이저 통계, 파라미터, 공간, 예약 작업
// AiDbTools가 자기 읽기 전용 세션에서 엔진을 부르고, 결과를 모델이 읽을 글로 줄인다.
// GUI의 AI 도우미와 MCP 서버(dbaro-cli mcp)가 함께 쓴다.
namespace AiDiagnostics {

struct Request
{
    QString method;
    QCborMap params;
};

QJsonArray definitions();
bool handles(const QString &tool);
// 도구 입력을 엔진 요청으로 바꾼다. schema는 입력에 없을 때 쓸 지금 스키마. 입력이 틀리면 까닭을 돌려준다
QString request(const QString &tool, const QJsonObject &input, DbType type, const QString &schema, Request *out);
// 엔진 결과를 글로. maskValues면 SQL 안의 문자열 값과 바인드 값을 가린다 (조회 결과 값을 보내지 않는 설정)
QString format(const QString &tool, const QJsonObject &input, const QCborMap &result, DbType type, bool maskValues);

// 엔진 오류를 글로: 권한이 모자란 오류면 어떤 권한이 필요한지 덧붙인다
QString errorText(DbType type, const QString &message);

// 점검 결과(healthCheck의 checks)를 글로: 점검마다 찾은 것 maxItems개까지와 고치는 문장. maxChars에서 자른다
QString formatHealthCheck(const QCborArray &checks, int maxItems, int maxChars);
// SQL의 '문자열' 값을 '?'로 바꾼다 (문장 모양은 그대로라 EXPLAIN할 수 있다)
QString maskLiterals(const QString &sql);
// 이름을 DB가 저장한 모양으로: 따옴표 없는 보통 이름은 Oracle·Tibero 대문자, PostgreSQL 소문자
QString storedName(const QString &name, DbType type);

} // namespace AiDiagnostics
