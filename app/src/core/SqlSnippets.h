#pragma once

#include "SqlDialect.h"

#include <QList>
#include <QString>

// SQL 스니펫: 줄임말(sel, cnt …)을 치고 Tab을 누르면 펼쳐지는 SQL 틀과, 이름으로 저장해 두고 꺼내 쓰는 SQL.
//
// 본문에 쓰는 자리 표시:
//   ${1:table}  채울 자리 1 (기본 글자 table). Tab으로 1, 2, 3 … 순서로 옮겨 가고 마지막에 $0으로 간다
//   $1          기본 글자가 없는 자리 1
//   같은 번호를 다시 쓰면 첫 자리에 친 글자가 그곳에도 똑같이 들어간다
//   $0          다 채운 뒤 커서가 갈 곳 (없으면 끝)
//   \$          글자 $ (자리 표시가 아닌 $는 그대로라 V$SESSION, $$ 는 적은 대로 둔다)
// 여러 줄 본문은 둘째 줄부터 펼친 곳의 줄 들여쓰기를 앞에 붙인다.
//
// 기본 스니펫(defaults)은 코드에 있고, 사용자가 고치면 앱 데이터 폴더의 snippets.json에 모두 저장한다.
struct SqlSnippet
{
    QString trigger;     // 줄임말: 영문자·숫자·_ (숫자로 시작하지 않음), 대소문자 무시
    QString description; // 목록에 흐리게 보이는 설명
    QString body;
    QString dialect;     // 빈 값: 모든 DB, "oracle"(Oracle·Tibero), "postgresql", "mysql"(MySQL·MariaDB)

    bool appliesTo(SqlDialect dialect) const;
    bool operator==(const SqlSnippet &other) const = default;
};

namespace SqlSnippets {

// 펼친 결과. fields는 글 안의 순서대로, number 0은 커서가 갈 곳 (길이 0)
struct Field
{
    int number = 0;
    int start = 0;
    int length = 0;
};

struct Expansion
{
    QString text;
    QList<Field> fields;
};

Expansion expand(const QString &body, const QString &indent = {});

// 줄임말로 쓸 수 있는 글자인지
bool isValidTrigger(const QString &trigger);
QString dialectKey(SqlDialect dialect); // SqlDialect → SqlSnippet::dialect 값 (Generic은 빈 값)

// 이 DB에서 쓸 스니펫: 같은 줄임말이면 그 DB용이 모든 DB용보다 먼저. 줄임말 순
QList<SqlSnippet> available(const QList<SqlSnippet> &snippets, SqlDialect dialect);
// 줄임말(대소문자 무시)에 맞는 스니펫. 없으면 nullptr (돌려준 포인터는 snippets 안을 가리킨다)
const SqlSnippet *find(const QList<SqlSnippet> &snippets, const QString &trigger, SqlDialect dialect);

// 고칠 것이 있으면 그 설명 (빈 줄임말·잘못된 글자·같은 DB에서 겹치는 줄임말·빈 본문). 없으면 빈 값
QString problem(const QList<SqlSnippet> &snippets);

QList<SqlSnippet> defaults();
// 기본 스니펫을 처음 내용으로 되돌리고 없어진 것은 다시 넣는다. 사용자가 만든 것은 그대로
QList<SqlSnippet> restoreDefaults(const QList<SqlSnippet> &snippets);

// 파일 읽기·쓰기. 파일이 없거나 읽지 못하면 기본 스니펫
QList<SqlSnippet> load(const QString &path);
bool save(const QString &path, const QList<SqlSnippet> &snippets, QString *error = nullptr);

// 앱 전체가 함께 쓰는 목록 (처음 쓸 때 읽는다). setLibrary는 파일에 저장하고 목록을 바꾼다
QString defaultPath();
void setLibraryPath(const QString &path); // 테스트용: 다른 파일 (다음에 쓸 때 다시 읽는다)
const QList<SqlSnippet> &library();
bool setLibrary(const QList<SqlSnippet> &snippets, QString *error = nullptr);

} // namespace SqlSnippets
