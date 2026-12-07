#pragma once

#include "SqlDialect.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

// 문장에 쓴 테이블 이름. 조각(스키마, 이름)마다 따옴표로 감쌌는지 함께 둔다.
struct SqlObjectName
{
    QStringList parts;
    QList<bool> quoted;
    QString text; // 문장에 쓴 그대로
};

// 테이블 이름을 DB에 물은 결과 (엔진 metaResolve)
struct SqlTableLookup
{
    enum class State {
        Pending, // 아직 묻는 중: 그 테이블에 걸린 검사는 미룬다
        Found,   // columns에 컬럼 이름
        Missing, // DB가 없다고 답함 (볼 권한이 없을 때도)
        Unknown, // 알 수 없음 (연결 없음, 권한, 깨진 뷰 등): 그 테이블에 걸린 검사는 하지 않는다
    };
    State state = State::Unknown;
    QStringList columns;
};

using SqlTableResolver = std::function<SqlTableLookup(const SqlObjectName &name)>;

// 문장 안의 고칠 곳 하나. 위치는 문장 글 기준이다.
struct SqlTextEdit
{
    int start = 0;
    int length = 0;
    QString text;
};

// 빠른 수정이나 리팩토링 하나. 편집들은 서로 겹치지 않는다.
struct SqlFix
{
    QString title;
    QList<SqlTextEdit> edits;
};

struct SqlIssue
{
    enum class Kind { UnknownTable, UnknownColumn, AmbiguousColumn, UnfilteredUpdate, UnfilteredDelete };
    enum class Severity { Error, Warning };

    Kind kind = Kind::UnknownColumn;
    Severity severity = Severity::Error;
    int start = 0; // 문장 글 기준
    int length = 0;
    QString message;
    QList<SqlFix> fixes;
};

// SQL 검사 (DataGrip의 inspection처럼 편집 중에 문제를 밑줄로 보인다).
// 완전한 파서가 아니라 SELECT·INSERT·UPDATE·DELETE·MERGE와 WITH, 하위 쿼리, JOIN, UNION을 읽고
// 모르는 문법을 만나면 그 부분은 검사하지 않는다 (틀린 경고보다 놓치는 편이 낫다).
// - 없는 테이블·뷰: resolver가 Missing이라고 답한 이름 (WITH 이름, 하위 쿼리 별칭, DUAL, DB 링크, 테이블 함수는 묻지 않는다)
// - 없는 컬럼: 별칭·테이블로 한정한 컬럼은 그 테이블에, 한정하지 않은 컬럼은 그 쿼리와 바깥 쿼리의 모든 테이블에 없을 때.
//   쓰인 테이블 중 하나라도 모르면(아직 묻는 중, 테이블 함수, PIVOT 등) 한정하지 않은 컬럼은 보지 않는다
// - 모호한 컬럼: 한정하지 않은 컬럼이 같은 쿼리의 두 테이블 이상에 있음 (JOIN USING·NATURAL JOIN의 컬럼은 제외)
// - WHERE 없는 UPDATE·DELETE (경고)
// 키워드·함수·의사 컬럼(ROWNUM, LEVEL, SYSDATE 등)·바인드 변수·SELECT 별칭은 컬럼으로 보지 않는다.
namespace SqlInspect {

QList<SqlIssue> inspect(const QString &statement, SqlDialect dialect, const SqlTableResolver &resolver);

// cursor 위치에서 쓸 수 있는 리팩토링:
// - SELECT * (또는 별칭.*)를 컬럼 목록으로 펼치기
// - 별칭 없는 테이블에 별칭 붙이기 (그 테이블로 한정한 컬럼도 별칭으로 바꾼다)
// - 테이블이 둘 이상인 쿼리에서 한정하지 않은 컬럼 앞에 테이블 별칭 붙이기
// firstLineColumn: 문장 첫 글자가 그 줄에서 몇 번째 칸인지 (펼친 컬럼 목록을 줄 바꿈할 때 들여쓰기)
QList<SqlFix> refactorings(const QString &statement, int cursor, SqlDialect dialect, const SqlTableResolver &resolver,
                           int firstLineColumn = 0);

// 편집을 글에 적용한다 (겹치지 않는 편집, 순서 상관없음)
QString apply(const QString &text, const QList<SqlTextEdit> &edits);

// 테이블 이름으로 짧은 별칭을 만든다 (order_items → oi). taken에 있는 이름(대소문자 무시)과 키워드는 피한다
QString aliasFor(const QString &tableName, const QStringList &taken);

} // namespace SqlInspect
