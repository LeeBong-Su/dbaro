#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"

#include <QCborArray>
#include <QCborMap>
#include <QHash>
#include <QSet>
#include <QWidget>

#include <functional>

class BusyOverlay;
class DdlDiffView;
class EngineClient;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QuerySession;

// 비교하는 한쪽: 저장한 연결, (PostgreSQL) 고른 DB, 스키마, 그 DB로 접속할 설정
struct SchemaCompareSide
{
    ConnectionProfile profile; // database는 고른 DB로 바꿔 둔다
    QString connectionId;      // 저장한 연결 id
    QString database;          // 접속 설정과 다른 DB를 골랐을 때만 (PostgreSQL)
    QString schema;
    ConnectSpec spec;

    QString label() const; // "sales-prod · SCOTT", PostgreSQL에서 다른 DB면 "sales-prod/hr · public"
};

// 스키마 비교 탭: 원본·대상 스키마를 엔진 schemaCompare로 비교해
// 왼쪽에 객체 (원본에만 / 대상에만 / 다름 / 같음), 오른쪽에 고른 객체의 변경 목록과 DDL 나란히 보기를 보인다.
// 변경마다 체크해서 고르고 (지우는 변경은 처음에 빠져 있다) "Sync Script"를 누르면
// 대상을 원본에 맞추는 스크립트를 대상 연결의 새 쿼리 탭에 연다 (실행하지 않는다).
// 세션은 두 개를 따로 연다 (자동 커밋, 쿼리 탭과 상관없음).
class SchemaCompareTab : public QWidget
{
    Q_OBJECT

public:
    enum class DdlMode { Compare, Database };

    SchemaCompareTab(EngineClient *engine, const SchemaCompareSide &source, const SchemaCompareSide &target, const QStringList &kinds,
                     const QCborMap &options, const QStringList &exclude, QWidget *parent = nullptr);
    ~SchemaCompareTab() override;

    void start();   // 접속하고 비교
    void refresh(); // 다시 읽어 비교 (고른 것은 처음 상태로)
    void showResult(const QCborMap &result);

    const SchemaCompareSide &source() const { return m_sourceSide; }
    const SchemaCompareSide &target() const { return m_targetSide; }
    bool isLoaded() const { return m_loaded; }
    bool isLoading() const { return m_loading; }
    QCborMap result() const { return m_result; }
    QSet<qint64> selectedChanges() const { return m_selected; }
    void setChangeSelected(qint64 id, bool selected);
    void selectObject(const QString &kind, const QString &name); // 왼쪽 목록에서 고른다
    QString script() const; // 지금 고른 변경으로 만든 스크립트
    void openScript();      // openSqlRequested로 대상 연결의 새 쿼리 탭에
    void setDdlMode(DdlMode mode);
    QString summaryText() const;
    QString statusText() const;
    QString notesText() const;

    QTreeWidget *objectTree() const { return m_tree; }
    QTreeWidget *changeList() const { return m_changes; }
    DdlDiffView *diffView() const { return m_diff; }
    QPushButton *scriptButton() const { return m_scriptButton; }

signals:
    void openSqlRequested(const QString &sql, const QString &title, const QString &connectionId, const QString &database);

private:
    void connectBoth(std::function<void()> work, std::function<void()> failed);
    void compare();
    void setStatus(const QString &text, bool error = false);
    void rebuildTree();
    void applyFilter();
    void updateChecks();
    void updateSummary();
    void showObject(int index);
    void showChanges(int index);
    void showDdl(int index);
    void loadDatabaseDdl(int index);
    void onTreeItemChanged(QTreeWidgetItem *item, int column);
    void onChangeItemChanged(QTreeWidgetItem *item, int column);
    QList<qint64> changeIds(QTreeWidgetItem *item) const; // 객체·묶음 아래의 변경 id
    int objectIndex(QTreeWidgetItem *item) const;
    int currentObject() const;

    QuerySession *m_source = nullptr;
    QuerySession *m_target = nullptr;
    SchemaCompareSide m_sourceSide;
    SchemaCompareSide m_targetSide;
    QStringList m_kinds;
    QCborMap m_options;
    QStringList m_exclude;

    bool m_loaded = false;
    bool m_loading = false;
    bool m_updating = false;
    QCborMap m_result;
    QCborArray m_objects;
    QSet<qint64> m_selected;
    QHash<qint64, int> m_changeObject;                // 변경 id → 객체 위치
    QHash<int, QPair<QString, QString>> m_databaseDdl; // 객체 위치 → (원본, 대상) DB에서 읽은 DDL
    int m_ddlGeneration = 0;

    QLabel *m_title = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_status = nullptr;
    QLineEdit *m_filter = nullptr;
    QTreeWidget *m_tree = nullptr;
    QTreeWidget *m_changes = nullptr;
    QComboBox *m_ddlMode = nullptr;
    DdlDiffView *m_diff = nullptr;
    QLabel *m_notes = nullptr;
    QPushButton *m_refresh = nullptr;
    QPushButton *m_scriptButton = nullptr;
    BusyOverlay *m_busy = nullptr;
};
