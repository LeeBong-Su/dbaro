#pragma once

#include "SqlBinds.h"

#include <QCborMap>
#include <QHash>
#include <QString>

#include <optional>

// 모니터 Top SQL에서 Oracle SQL_ID를 쿼리 탭으로 열 때 쓰는 글과 바인드 값 (엔진 monitorSqlBinds 결과에서).
namespace CapturedSql {

// DB가 잡아 둔 바인드 값 하나를 쿼리 탭의 바인드 값으로. 잡지 못한 값(known이 아님)이면 없음.
// 숫자는 Auto(그대로), 문자열은 Text('...'), 날짜·시각은 Raw(TO_DATE·TO_TIMESTAMP), 값 없음은 NULL.
std::optional<SqlBinds::Value> oracleBindValue(const QCborMap &bind);

// 실행할 때 문장에 들어갈 글 (주석에 보인다)
QString literalText(const SqlBinds::Value &value);

// 새 쿼리 탭의 글: 맨 위 주석(SQL_ID, 자식 커서, 계획 해시, 파싱한 스키마, 바인드 값과 잡은 때) + 문장.
// binds에 그 탭이 실행할 때 바인드 변수 패널에 채울 값을 넣는다 (키는 BindVariable::key와 같은 :NAME).
// cursor_sharing이 만든 :"SYS_B_0"은 따옴표를 떼어 바인드 변수 패널이 알아보게 한다.
QString oracleTabText(const QString &sqlId, const QCborMap &result, QHash<QString, SqlBinds::Value> *binds);

} // namespace CapturedSql
