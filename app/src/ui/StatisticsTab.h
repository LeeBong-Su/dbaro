#pragma once

#include "DbToolTab.h"

#include <QCborArray>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QToolButton;

// 통계 정보 탭: 한 스키마의 테이블 통계(엔진 statsTables: 행 수, 마지막으로 모은 때, 그 뒤 바뀐 행, 오래된 통계)와
// 고른 테이블의 인덱스·컬럼·파티션 통계(statsDetails). 통계를 모으는 문장(DBMS_STATS, ANALYZE)은 쿼리 탭에 열 뿐 실행하지 않는다.
class StatisticsTab : public DbToolTab
{
    Q_OBJECT

public:
    enum class Scope { Selected, Stale, Schema };
    // tables: statsTables의 행 (name, locked). wholeSchema면 Oracle은 GATHER_SCHEMA_STATS 한 번
    static QString gatherScript(DbType type, const QString &schema, const QList<QCborMap> &tables, bool wholeSchema);
    static QString staleText(const QCborMap &table, QString *tip = nullptr);

    StatisticsTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent = nullptr);

    void start(const ConnectSpec &spec);
    void refresh();
    void setSchema(const QString &schema);
    QString schema() const { return m_schema; }
    bool selectTable(const QString &name); // 다시 읽은 뒤에도 고르도록 기억한다
    void setFilter(const QString &text);
    void setStaleOnly(bool on);
    void openGatherScript(Scope scope);

    bool isLoaded() const { return m_loaded; }
    bool isDetailLoaded() const { return m_detailLoaded; }
    QString detailTable() const { return m_detailTable; }
    QCborArray tables() const { return m_tables; }
    QCborMap details() const { return m_details; }
    QComboBox *schemaBox() const { return m_schemaBox; }
    QTableWidget *tablesTable() const { return m_table; }
    QTableWidget *indexesTable() const { return m_indexes; }
    QTableWidget *columnsTable() const { return m_columns; }
    QTableWidget *partitionsTable() const { return m_partitions; }
    QTabWidget *detailTabs() const { return m_detailTabs; }
    QCheckBox *staleOnlyBox() const { return m_staleOnly; }
    int visibleRows() const;

signals:
    void loaded();
    void detailLoaded(const QString &table);
    void openSqlRequested(const QString &sql, const QString &title);

private:
    struct Spec
    {
        const char *key;
        QString header;
        enum Kind { Text, Number, Decimal, Percent, Bytes, Flag } kind;
        int decimals = 0;
    };
    void loadSchemas();
    void loadTables();
    void showTables();
    void loadDetails();
    void showDetails(QTableWidget *table, const QCborArray &rows, const QList<Spec> &specs);
    void applyFilter();
    void updateStatus();
    QList<QCborMap> selectedTables() const;
    QString selectedName() const;

    QString m_schema;
    QCborArray m_tables;
    QCborMap m_details;
    QString m_dictionary;
    QString m_keep;
    QString m_detailTable;
    int m_detailSerial = 0;
    bool m_loaded = false;
    bool m_detailLoaded = false;
    bool m_loading = false;

    QComboBox *m_schemaBox = nullptr;
    QLineEdit *m_filter = nullptr;
    QCheckBox *m_staleOnly = nullptr;
    QPushButton *m_refresh = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_detailTitle = nullptr;
    QTabWidget *m_detailTabs = nullptr;
    QTableWidget *m_indexes = nullptr;
    QTableWidget *m_columns = nullptr;
    QTableWidget *m_partitions = nullptr;
    QToolButton *m_script = nullptr;
    QList<Spec> m_indexSpecs;
    QList<Spec> m_columnSpecs;
    QList<Spec> m_partitionSpecs;
};
