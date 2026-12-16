#pragma once

#include "SchemaCompareTab.h"

#include <QCborArray>
#include <QCborMap>
#include <QMap>
#include <QSet>
#include <QWidget>

#include <functional>

class BusyOverlay;
class EngineClient;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;
class QuerySession;

// 데이터 비교 탭: 원본·대상 스키마의 고른 테이블을 엔진 dataCompare로 키(기본 키)마다 맞대어
// 왼쪽에 테이블 (같음 / 다름 / 비교하지 못함과 행 수), 오른쪽에 고른 테이블의 다른 행(원본에만 / 값이 다름 / 대상에만)과
// 고른 행의 컬럼별 원본·대상 값을 보인다. 행마다 체크해서 고르고 (대상에만 있는 행을 지우는 DELETE는 처음에 빠져 있다)
// "Sync Script"를 누르면 대상을 원본에 맞추는 INSERT·UPDATE·DELETE 스크립트를 대상 연결의 새 쿼리 탭에 연다 (실행하지 않는다).
// 세션은 두 개를 따로 연다 (쿼리 탭과 상관없음). 두 DB의 종류가 달라도 된다 (스크립트는 대상 DB 문법).
// 테이블마다 WHERE 조건을 줄 수 있다: 고른 테이블의 조건을 바꿔 Apply를 누르면 그 테이블만 다시 비교한다.
// 키가 없는 테이블은 모든 컬럼으로 짝지어, 값이 바뀐 행은 Delete와 Insert로 보인다.
class DataCompareTab : public QWidget
{
    Q_OBJECT

public:
    enum class RowFilter { All, Insert, Update, Delete };

    DataCompareTab(EngineClient *engine, const SchemaCompareSide &source, const SchemaCompareSide &target, const QStringList &tables,
                   const QStringList &excludeColumns, int maxRows, const QMap<QString, QString> &conditions = {}, QWidget *parent = nullptr);
    ~DataCompareTab() override;

    void start();   // 접속하고 비교
    void refresh(); // 다시 읽어 비교 (고른 것은 처음 상태로)
    void showResult(const QCborMap &result);
    // 한 테이블만 조건을 바꿔 다시 비교한다 (빈 조건이면 모든 행). 다른 테이블의 결과와 고른 행은 그대로
    void compareTable(const QString &name, const QString &condition);
    QMap<QString, QString> conditions() const { return m_conditions; }

    const SchemaCompareSide &source() const { return m_sourceSide; }
    const SchemaCompareSide &target() const { return m_targetSide; }
    bool isLoaded() const { return m_loaded; }
    bool isLoading() const { return m_loading; }
    QCborMap result() const { return m_result; }
    QSet<qint64> selectedRows() const { return m_selected; }
    void setRowSelected(qint64 id, bool selected);
    void setTableSelected(const QString &name, bool selected);
    void selectTable(const QString &name); // 왼쪽 목록에서 고른다
    void setRowFilter(RowFilter filter);
    QString script() const; // 지금 고른 행으로 만든 스크립트
    void openScript();      // openSqlRequested로 대상 연결의 새 쿼리 탭에
    QString summaryText() const;
    QString statusText() const;
    QString notesText() const;
    QString tableText() const; // 고른 테이블의 키·뺀 컬럼·알릴 것

    QTreeWidget *tableTree() const { return m_tables; }
    QTreeWidget *rowList() const { return m_rows; }
    QTreeWidget *detailList() const { return m_detail; }
    QPushButton *scriptButton() const { return m_scriptButton; }
    QLineEdit *whereEdit() const { return m_where; }
    QPushButton *applyWhereButton() const { return m_applyWhere; }

signals:
    void openSqlRequested(const QString &sql, const QString &title, const QString &connectionId, const QString &database);

private:
    void connectBoth(std::function<void()> work, std::function<void()> failed);
    void compare();
    void compareOne(const QString &name, const QMap<QString, QString> &previous);
    void finishLoading();
    void setCondition(const QString &name, const QString &condition);
    QCborMap compareParams() const;
    void updateWhere();
    void setStatus(const QString &text, bool error = false);
    void rebuildTables(const QString &keep = {}); // keep: 다시 고를 테이블 (비면 처음 다른 테이블)
    void showTable(int index);
    void fillRows();
    void showRow(QTreeWidgetItem *item);
    void updateChecks();
    void updateSummary();
    void onTableItemChanged(QTreeWidgetItem *item, int column);
    void onRowItemChanged(QTreeWidgetItem *item, int column);
    QList<qint64> rowIds(int index) const; // 테이블 위치의 모든 행 id
    int currentTable() const;

    QuerySession *m_source = nullptr;
    QuerySession *m_target = nullptr;
    SchemaCompareSide m_sourceSide;
    SchemaCompareSide m_targetSide;
    QStringList m_tableNames;
    QStringList m_excludeColumns;
    int m_maxRows = 1000;
    QMap<QString, QString> m_conditions; // 테이블 → WHERE 조건
    qint64 m_nextId = 0;                 // 한 테이블만 다시 비교할 때 새 행 id의 시작

    bool m_loaded = false;
    bool m_loading = false;
    bool m_updating = false;
    QCborMap m_result;
    QCborArray m_tableResults;
    QSet<qint64> m_selected;
    int m_shownTable = -1;

    QLabel *m_title = nullptr;
    QLabel *m_summary = nullptr;
    QLabel *m_status = nullptr;
    QTreeWidget *m_tables = nullptr;
    QComboBox *m_filter = nullptr;
    QLabel *m_tableInfo = nullptr;
    QTreeWidget *m_rows = nullptr;
    QTreeWidget *m_detail = nullptr;
    QLabel *m_notes = nullptr;
    QPushButton *m_refresh = nullptr;
    QPushButton *m_scriptButton = nullptr;
    QLineEdit *m_where = nullptr;
    QPushButton *m_applyWhere = nullptr;
    BusyOverlay *m_busy = nullptr;
};
