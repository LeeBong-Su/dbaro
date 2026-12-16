#pragma once

#include "core/ConnectionProfile.h"

#include <QCborMap>
#include <QDialog>
#include <QMap>
#include <QPointer>

class MetadataService;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;
class QSpinBox;
class QTimer;

// 스키마 비교 대상 고르기: 원본·대상 (연결, PostgreSQL은 데이터베이스, 스키마), 비교할 종류, 옵션, 뺄 이름.
// 스키마 비교는 같은 DB 종류끼리만 (Oracle·Tibero, PostgreSQL, MySQL·MariaDB). 스키마 목록은 탐색기와 같은 메타데이터 캐시에서 읽는다.
// 원본 연결마다 마지막 대상을 기억한다.
// Data 모드(데이터 비교)는 종류·옵션 대신 원본 스키마의 테이블 목록(체크와 테이블마다 WHERE 조건), 뺄 컬럼, 테이블마다 담을 행 수를 고른다.
// 데이터 비교는 DB 종류가 달라도 된다. 조건은 원본 연결·스키마·테이블마다 기억한다.
class SchemaCompareDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Mode { Schema, Data };

    struct Side
    {
        QString connectionId;
        QString database; // PostgreSQL에서 접속 설정과 다른 DB를 골랐을 때만
        QString schema;
    };

    SchemaCompareDialog(const QList<ConnectionProfile> &profiles, MetadataService *metadata, const QString &metadataId,
                        const QString &schema, QWidget *parent = nullptr, Mode mode = Mode::Schema, const QStringList &tables = {});

    Side source() const { return side(m_source); }
    Side target() const { return side(m_target); }
    void setTarget(const QString &connectionId, const QString &database, const QString &schema);
    QStringList kinds() const;
    QCborMap options() const;
    QStringList exclude() const;
    // Data 모드
    QStringList tables() const;                // 체크한 테이블 (원본 이름)
    QMap<QString, QString> conditions() const; // 체크한 테이블 중 조건이 있는 것: 테이블 → WHERE 조건 (두 쪽에)
    QStringList excludeColumns() const;        // 비교하지 않을 컬럼 (LIKE 패턴)
    int maxRows() const;                       // 테이블마다 목록·스크립트에 담을 차이 행 수
    QTreeWidget *tableList() const { return m_tables; }
    QTreeWidgetItem *addTable(const QString &name, bool checked, const QString &condition = {}); // 목록에 한 줄
    // Compare를 누를 수 없는 이유 (없으면 빈 값)
    QString problem() const { return m_problem; }
    QString warning() const;
    QPushButton *compareButton() const { return m_ok; }

    void accept() override;

private:
    struct Picker
    {
        QComboBox *connection = nullptr;
        QLabel *databaseLabel = nullptr;
        QComboBox *database = nullptr;
        QComboBox *schema = nullptr;
        int databaseGeneration = 0; // 늦게 온 목록은 버린다
        int schemaGeneration = 0;
    };

    void buildPicker(Picker &picker, const QString &title, class QGridLayout *grid, int column);
    Side side(const Picker &picker) const;
    const ConnectionProfile *profileOf(const Picker &picker) const;
    QString metadataIdOf(const Picker &picker) const;
    void selectConnection(Picker &picker, const QString &connectionId, const QString &database, const QString &schema);
    void loadDatabases(Picker &picker, const QString &preferred, const QString &schema);
    void loadSchemas(Picker &picker, const QString &preferred);
    void swap();
    void validate();
    void loadTables();
    void applyTableFilter();
    void updateTableCount();

    QList<ConnectionProfile> m_profiles;
    QPointer<MetadataService> m_metadata;
    Picker m_source;
    Picker m_target;
    QList<QPair<QString, QCheckBox *>> m_kinds;
    QList<QPair<QString, QCheckBox *>> m_options;
    QLineEdit *m_exclude = nullptr;
    QLabel *m_message = nullptr;
    QPushButton *m_ok = nullptr;
    QString m_problem;

    Mode m_mode = Mode::Schema;
    QTreeWidget *m_tables = nullptr;
    QLineEdit *m_tableFilter = nullptr;
    QLabel *m_tableCount = nullptr;
    QLineEdit *m_excludeColumns = nullptr;
    QSpinBox *m_maxRows = nullptr;
    QTimer *m_tablesTimer = nullptr;
    QStringList m_wantedTables; // 목록이 오면 체크할 테이블
    QString m_tablesFor;        // 지금 목록의 (메타데이터 id, 스키마)
    int m_tablesGeneration = 0;
};
