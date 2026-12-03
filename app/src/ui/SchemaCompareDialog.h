#pragma once

#include "core/ConnectionProfile.h"

#include <QCborMap>
#include <QDialog>
#include <QPointer>

class MetadataService;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

// 스키마 비교 대상 고르기: 원본·대상 (연결, PostgreSQL은 데이터베이스, 스키마), 비교할 종류, 옵션, 뺄 이름.
// 같은 DB 종류끼리만 비교한다 (Oracle·Tibero, PostgreSQL, MySQL·MariaDB). 스키마 목록은 탐색기와 같은 메타데이터 캐시에서 읽는다.
// 원본 연결마다 마지막 대상을 기억한다.
class SchemaCompareDialog : public QDialog
{
    Q_OBJECT

public:
    struct Side
    {
        QString connectionId;
        QString database; // PostgreSQL에서 접속 설정과 다른 DB를 골랐을 때만
        QString schema;
    };

    SchemaCompareDialog(const QList<ConnectionProfile> &profiles, MetadataService *metadata, const QString &metadataId,
                        const QString &schema, QWidget *parent = nullptr);

    Side source() const { return side(m_source); }
    Side target() const { return side(m_target); }
    void setTarget(const QString &connectionId, const QString &database, const QString &schema);
    QStringList kinds() const;
    QCborMap options() const;
    QStringList exclude() const;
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
};
