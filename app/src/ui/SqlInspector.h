#pragma once

#include "core/SqlInspect.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QSet>

class MetadataService;
class QAction;
class QTimer;
class SqlEditor;

// SQL 편집기의 검사 (SqlInspect를 돌리고 결과를 편집기 밑줄로 보인다).
// - 고친 뒤 잠시 쉬거나 스크롤하면 보이는 부분(앞뒤로 조금 더)의 문장을 검사한다.
// - 테이블이 있는지와 그 컬럼은 엔진 metaResolve(연결의 메타데이터 세션)로 묻고 MetadataService 캐시에 둔다.
//   묻는 동안은 그 테이블에 걸린 검사를 미루고, 답이 오면 다시 검사한다. 비밀번호를 묻지 않는다
//   (저장했거나 이미 입력한 연결만). 연결이 없으면 WHERE 없는 UPDATE·DELETE만 본다.
// - 지금 입력하고 있는 이름(커서가 닿은 곳)의 "없는 테이블·컬럼"은 입력을 멈추거나 커서가 떠날 때까지 보이지 않는다.
// - Alt+Enter 또는 오른쪽 클릭 메뉴: 커서 자리의 빠른 수정(비슷한 컬럼 이름, 별칭으로 한정)과
//   리팩토링(SELECT * 펼치기, 테이블 별칭 붙이기, 컬럼 한정). 한 번의 실행 취소로 되돌아간다.
// - 켜고 끄기: View → Inspect SQL (QSettings "editor/inspectSql", 기본 켬). 열린 모든 편집기에 바로 적용된다.
class SqlInspector : public QObject
{
    Q_OBJECT

public:
    explicit SqlInspector(SqlEditor *editor);

    // 메타데이터를 물을 연결 (자동완성과 같은 연결 id). 비어 있으면 DB에 묻지 않는다
    void setConnection(MetadataService *metadata, const QString &connectionId);
    // 쿼리 탭이 고른 스키마 (테이블 이름을 이 스키마 기준으로 묻는다)
    void setCurrentSchema(const QString &schema);
    // 비밀번호를 입력해 이제 접속할 수 있을 때: 실패했던 이름을 다시 묻는다
    void retryMetadata();

    void schedule(int delayMs = 600);
    void inspectNow();

    // position 자리에서 쓸 수 있는 빠른 수정·리팩토링 (parent가 액션을 가진다)
    QList<QAction *> actionsAt(int position, QObject *parent);
    // Alt+Enter: 커서 자리의 메뉴
    void showQuickFixes();

    static bool isEnabled();
    static void setEnabled(bool enabled);

private:
    void run();
    SqlTableLookup lookup(const SqlObjectName &name);
    void apply(int statementStart, const QString &statementText, const QList<SqlTextEdit> &edits);

    SqlEditor *m_editor = nullptr;
    QTimer *m_timer = nullptr;
    QPointer<MetadataService> m_metadata;
    QString m_connectionId;
    QString m_schema;
    QSet<QString> m_failed; // 묻다가 오류가 난 이름 (다시 묻지 않는다)
    bool m_deferred = false; // 입력 중이라 미룬 표시가 있다
    QElapsedTimer m_lastEdit;
};

// 켜고 끄기를 모든 편집기에 알린다
class SqlInspectorSettings : public QObject
{
    Q_OBJECT

public:
    static SqlInspectorSettings *instance();

signals:
    void enabledChanged(bool enabled);
};
