#pragma once

#include "core/SqlDialect.h"

#include <QCborMap>
#include <QPointer>
#include <QWidget>

class BusyOverlay;
class MetadataService;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;

// 테이블 상세 탭. 컬럼, 인덱스, 외래 키, 이 테이블을 가리키는 외래 키, DDL, 권한(누구에게 무엇을 주었나)을 탭으로 보여 준다.
// 권한 페이지의 REVOKE·GRANT는 새 쿼리 탭에 열 뿐 실행하지 않는다.
// 메타데이터 세션에서 읽으므로 쿼리 탭이 실행 중이어도 된다. Select Rows·Import Data로 이어 갈 수 있다.
class TableDetailTab : public QWidget
{
    Q_OBJECT

public:
    TableDetailTab(MetadataService *metadata, const QString &connectionId, const QString &schema, const QString &name,
                   bool schemaQuoted, bool nameQuoted, SqlDialect dialect, QWidget *parent = nullptr,
                   const QString &currentSchema = {}); // currentSchema: 스키마 없이 쓴 이름을 찾을 스키마 (탭에서 바꾼 것)

    QString connectionId() const { return m_connectionId; }
    QString schema() const { return m_schema; }
    QString name() const { return m_name; }
    bool isLoaded() const { return m_loaded; }
    QString errorText() const { return m_error; }
    QTabWidget *pages() const { return m_pages; }
    BusyOverlay *busyOverlay() const { return m_busy; }
    QTableWidget *grantsTable() const { return m_grants; }
    QString grantsNotes() const;
    bool grantsLoaded() const { return m_grantsLoaded; }
    void showGrants();                  // 권한 페이지를 보이고 읽는다
    QStringList revokeStatements() const; // 권한 페이지에서 고른 행
    void revokeSelectedGrants();        // openSqlRequested
    void openGrants();                  // 권한 전체를 GRANT 문장으로
    void refresh();

signals:
    void loaded(const QString &title); // 실제 이름(대소문자)을 알았을 때
    void selectRowsRequested(const QString &schema, const QString &name);
    void importRequested(const QString &schema, const QString &name);
    void openSqlRequested(const QString &sql, const QString &title);
    void grantsShown(int count); // 권한을 읽음 (테스트)

private:
    void showTable(const QCborMap &table);
    void loadDdl();
    void loadGrants();
    void updateGrantButtons();

    QPointer<MetadataService> m_metadata;
    QString m_connectionId;
    QString m_schema;
    QString m_name;
    QString m_currentSchema;
    bool m_schemaQuoted = false;
    bool m_nameQuoted = false;
    SqlDialect m_dialect;
    bool m_loaded = false;
    bool m_ddlLoaded = false;
    bool m_grantsLoaded = false;
    QString m_error;

    QLabel *m_title = nullptr;
    QLabel *m_summary = nullptr;
    QTabWidget *m_pages = nullptr;
    BusyOverlay *m_busy = nullptr;
    QTableWidget *m_columns = nullptr;
    QTableWidget *m_indexes = nullptr;
    QTableWidget *m_foreignKeys = nullptr;
    QTableWidget *m_referencedBy = nullptr;
    QPlainTextEdit *m_ddl = nullptr;
    QWidget *m_grantsPage = nullptr;
    QTableWidget *m_grants = nullptr;
    QLabel *m_grantsNotes = nullptr;
    QPushButton *m_revokeGrants = nullptr;
    QPushButton *m_openGrants = nullptr;
};
