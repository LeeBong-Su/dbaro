#pragma once

#include "core/ConnectionProfile.h"
#include "core/SqlBinds.h"
#include "core/SqlDialect.h"
#include "core/TextFile.h"

#include <QHash>
#include <QPointer>
#include <QTextCursor>
#include <QWidget>

#include <functional>

class BindPanel;
class BusyBadge;
class ConnectionBar;
class EngineClient;
class FindBar;
class MetadataService;
class QCborMap;
class QSplitter;
class QToolButton;
class QuerySession;
class ResultPanel;
class SqlEditor;
struct EngineError;
struct SqlStatement;

// 쿼리 탭 하나. 위는 SQL 에디터(오른쪽에 바인드 변수 패널), 아래는 결과 패널이다. 탭마다 DB 세션(연결)을 따로 가진다.
class QueryTab : public QWidget
{
    Q_OBJECT

public:
    explicit QueryTab(EngineClient *engine, QWidget *parent = nullptr);
    ~QueryTab() override;

    SqlEditor *editor() const { return m_editor; }
    FindBar *findBar() const { return m_findBar; }
    ResultPanel *resultPanel() const { return m_results; }
    QuerySession *session() const { return m_session; }

    // 이 탭이 쓰는 연결의 id. 비어 있으면 연결을 고르지 않은 상태다.
    QString connectionId() const { return m_connectionId; }
    void setConnectionId(const QString &id);

    // 이 탭이 접속하는 데이터베이스 (PostgreSQL에서 고른 것). 비어 있으면 접속 설정의 기본 DB.
    // 바꾸면 자동완성·스키마 목록이 그 DB를 따른다 (다시 접속은 MainWindow가 한다).
    QString database() const { return m_database; }
    void setDatabase(const QString &database);
    // 자동완성·탐색기·DDL이 쓰는 메타데이터 id (Db::metadataId: 연결 id + 고른 DB)
    QString metadataId() const;

    // 자동완성이 쓸 메타데이터 (Explorer와 같은 캐시)
    void setMetadataService(MetadataService *metadata);

    // 연결의 DB 종류에 맞춰 하이라이트와 문장 분리 규칙을 바꾼다.
    void setDialect(SqlDialect dialect);
    SqlDialect dialect() const { return m_dialect; }

    // 이 탭 세션의 지금 스키마 (Oracle·Tibero CURRENT_SCHEMA, PostgreSQL search_path 첫 스키마,
    // MySQL·MariaDB 데이터베이스). 접속 전이거나 모르면 빈 값
    QString currentSchema() const;
    // 사용자가 고른 스키마 (연결 정보 막대, 탐색기, 직접 실행한 ALTER SESSION·USE·SET search_path).
    // 다시 접속하거나 앱을 다시 켜면 이 스키마로 바꾼다. 비어 있으면 접속 설정의 기본값
    QString preferredSchema() const { return m_preferredSchema; }
    void setPreferredSchema(const QString &schema) { m_preferredSchema = schema; }

    // 마지막으로 실패한 문장과 오류 (AI 도우미의 Fix Error). 없으면 빈 값
    QString lastError() const { return m_lastError; }
    // 문장이 실패하면 오류가 난 줄 끝에 Fix with AI 단추를 보인다 (available이 참일 때: AI를 쓸 수 있을 때).
    // 글을 고치거나 다른 문장이 성공하면 사라진다
    void setAiFixAvailable(std::function<bool()> available) { m_aiFixAvailable = std::move(available); }
    QToolButton *aiFixButton() const { return m_aiFix; }

    // PL/SQL 객체를 만들거나 컴파일한 결과 (QuerySession::compileFinished): 로그, 컴파일 오류 탭, 에디터 밑줄.
    // 같은 객체를 다시 컴파일하면 그 객체의 표시만 바꾼다
    void showCompiled(const SqlStatement &statement, const QCborMap &compiled);
    void goToCompileError(int key); // 컴파일 오류 탭에서 고른 오류 자리로

    // "USE x" 문장이면 x를 돌려준다 (MySQL·MariaDB). 아니면 빈 문자열.
    static QString useTarget(const QString &sql);

    // 이 탭이 연 SQL 파일 (없으면 빈 값)과 그 파일의 인코딩·줄 끝 형식
    QString filePath() const { return m_filePath; }
    TextFileFormat fileFormat() const { return m_fileFormat; }
    void setFile(const QString &path, const TextFileFormat &format);
    // 파일 탭이고 저장하지 않은 변경이 있으면 true
    bool hasUnsavedFile() const;

    // SQL*Plus DEFINE: &&name으로 한 번 정한 치환 변수 값 (키는 BindVariable::key). 이 탭에서 다시 묻지 않는다.
    const QHash<QString, QString> &defines() const { return m_defines; }
    void setDefine(const QString &key, const QString &value) { m_defines.insert(key, value); }

    // 이 탭의 바인드 변수 값 (키는 BindVariable::key). 실행할 때 바인드 변수 패널에 앱 전체에서 마지막에 넣은 값보다 먼저 채운다.
    // 모니터의 SQL_ID에서 연 탭은 DB가 잡아 둔 바인드 값으로 시작하고, 그 탭에서 고쳐 넣은 값을 계속 기억한다.
    const QHash<QString, SqlBinds::Value> &bindValues() const { return m_bindValues; }
    void setBindValues(const QHash<QString, SqlBinds::Value> &values) { m_bindValues = values; }
    void setBindValue(const QString &key, const SqlBinds::Value &value) { m_bindValues.insert(key, value); }

    // 에디터 오른쪽의 바인드 변수 패널. 실행할 때 바인드 변수가 있으면 여기서 값을 받는다 (처음에는 숨어 있다)
    BindPanel *bindPanel() const { return m_bindPanel; }
    void showBindPanel(); // 지난번 너비로 연다

    // 탭 맨 위 연결 정보 표시줄에 보여 줄 연결 (없으면 nullptr)
    void setConnectionProfile(const ConnectionProfile *profile);
    ConnectionBar *connectionBar() const { return m_connectionBar; }


    // 이 탭에서 기다리는 일(F4 DDL 등)을 에디터 오른쪽 위에 보인다. begin이 돌려준 번호로 end
    int beginActivity(const QString &text);
    void endActivity(int ticket);
    BusyBadge *activityBadge() const { return m_badge; }
signals:
    void cursorPositionChanged(int line, int column);
    void schemaSwitchRequested(const QString &schema); // 연결 정보 막대에서 다른 스키마를 골랐다
    void databaseSwitchRequested(const QString &database); // 연결 정보 막대에서 다른 DB를 골랐다
    // PL/SQL 객체를 만들거나 컴파일했다 (valid: 오류 없이 VALID). 탐색기의 INVALID 표시를 맞춘다
    void objectCompiled(const QString &schema, const QString &name, const QString &type, bool valid);
    // Fix with AI를 눌렀다: 에디터에서 실패한 문장을 고른 채로 그 오류를 넘긴다
    void aiFixRequested(const QString &error);

private:
    void showError(const SqlStatement &statement, const EngineError &error);
    void showAiFix(int start, int end, int errorPosition, const QString &error);
    void placeAiFix();
    void prepareEditing();
    void applyEdits(const QStringList &statements);
    void onStatementSucceeded(const SqlStatement &statement);
    void onSchemaChanged(const QString &schema);
    void loadSchemaList();
    void loadDatabaseList();
    void updateConnectionBar();

    QString m_connectionId;
    QString m_database;
    bool m_canSwitchDatabase = false;
    QString m_filePath;
    QHash<QString, QString> m_defines;
    QHash<QString, SqlBinds::Value> m_bindValues;
    TextFileFormat m_fileFormat;
    QPointer<MetadataService> m_metadata;
    QString m_preferredSchema;
    QString m_lastError;
    QToolButton *m_aiFix = nullptr;
    QTextCursor m_aiFixAt;    // 단추를 붙인 자리 (글을 고치면 함께 움직인다)
    QTextCursor m_aiFixRange; // 실패한 문장
    QString m_aiFixError;
    std::function<bool()> m_aiFixAvailable;
    bool m_wasConnected = false;
    SqlDialect m_dialect = SqlDialect::Generic;
    ConnectionBar *m_connectionBar = nullptr;
    SqlEditor *m_editor = nullptr;
    FindBar *m_findBar = nullptr;
    ResultPanel *m_results = nullptr;
    QSplitter *m_splitter = nullptr;
    QSplitter *m_editorSplitter = nullptr; // 에디터 | 바인드 변수 패널
    BindPanel *m_bindPanel = nullptr;
    QuerySession *m_session = nullptr;
    BusyBadge *m_badge = nullptr;

    struct CompileMark
    {
        QString object; // "PACKAGE BODY HR.PKG"
        QTextCursor cursor;
        bool warning = false;
        QString message;
    };
    QHash<int, CompileMark> m_compileMarks; // 컴파일 오류 탭의 key → 에디터 자리
    int m_nextCompileKey = 1;
    bool m_showCompileErrors = false; // 방금 문장에 컴파일 오류가 있어 로그 대신 컴파일 오류 탭을 보인다
};
