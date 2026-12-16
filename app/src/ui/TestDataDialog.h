#pragma once

#include <QCborArray>
#include <QCborMap>
#include <QDialog>
#include <QMap>
#include <QPointer>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;
class QuerySession;

// 테스트 데이터 만들기: 테이블 하나에 그럴듯한 행을 만들어 넣는다.
// 열면 엔진 testDataPlan으로 컬럼마다 만드는 방법(이름 → 사람 이름, email → 이메일, 외래 키 → 부모 키 …)과 설정을 받아
// 위 표에 보인다. 방법·설정·NULL 비율을 고치면 잠시 뒤 아래에 앞쪽 20행을 다시 만들어 보인다 (같은 값으로 넣는다).
// Insert를 누르면 쿼리 탭의 세션에서 넣고 (MainWindow가 나눠 넣는다), Open as SQL이면 INSERT 스크립트를 새 쿼리 탭에 연다.
// 계획·미리보기도 넣을 탭의 세션으로 묻는다: 그 탭에서 커밋하지 않은 부모 행도 외래 키 값으로 보인다.
class TestDataDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Action { None, Insert, Script };
    enum Column { NameColumn, TypeColumn, KeyColumn, GeneratorColumn, OptionsColumn, NullColumn };

    TestDataDialog(QuerySession *session, const QString &schema, const QString &table, QWidget *parent = nullptr);

    void start(); // 컬럼을 읽고 방법을 고른다 (끝나면 loaded)

    Action action() const { return m_action; }
    int rowCount() const;
    qint64 seed() const { return m_seed; }
    QString locale() const;
    QString schema() const { return m_schema; }
    QString table() const { return m_table; }
    QString targetDisplay() const;
    QCborArray columnSpecs() const; // [{name, generator, options, nullPercent, unique}]
    // 엔진 testData에 보낼 것 (sessionId는 세션이 넣는다)
    QCborMap params(const QString &mode, qint64 offset, int count) const;
    int maxScriptRows() const { return m_maxScriptRows; }

    // 테스트·자동화용
    bool isLoaded() const { return m_loaded; }
    bool hasErrors() const { return !m_errors.isEmpty(); }
    QString statusText() const;
    QString errorText(const QString &column) const { return m_errors.value(column); }
    QString generatorOf(const QString &column) const;
    QString optionsOf(const QString &column) const;
    void setGenerator(const QString &column, const QString &generator, const QString &options = QString());
    void setOptions(const QString &column, const QString &options);
    void setNullPercent(const QString &column, int percent);
    void setRowCount(int rows);
    void setLocale(const QString &locale); // ko, en
    void newValues();                      // seed를 바꿔 다른 값으로
    void refreshPreview();                 // 기다리지 않고 바로 미리보기
    void chooseInsert();
    void chooseScript();
    QTableWidget *columnTable() const { return m_columns; }
    QTableWidget *previewTable() const { return m_preview; }
    QPushButton *insertButton() const { return m_insert; }
    QPushButton *scriptButton() const { return m_script; }

    static QString generatorLabel(const QString &generator);
    static QString optionsHint(const QString &generator);

signals:
    void loaded();
    void previewed();

private:
    void load();
    void showPlan(const QCborMap &plan);
    void schedulePreview();
    void showPreview(const QCborMap &result);
    void updateRowState(int row);
    void updateButtons();
    void setStatus(const QString &text, bool error = false);
    int rowOf(const QString &column) const;
    QComboBox *generatorBox(int row) const;
    QSpinBox *nullBox(int row) const;

    QPointer<QuerySession> m_session;
    QString m_schema;
    QString m_table;
    qint64 m_seed = 1;
    Action m_action = Action::None;
    bool m_loaded = false;
    bool m_filling = false;
    int m_previewSerial = 0;
    int m_maxScriptRows = 10000;
    QStringList m_notes;
    QMap<QString, QString> m_errors;
    QMap<QString, bool> m_unique;
    QString m_failure;

    QLabel *m_title = nullptr;
    QSpinBox *m_rows = nullptr;
    QComboBox *m_locale = nullptr;
    QPushButton *m_newValues = nullptr;
    QTableWidget *m_columns = nullptr;
    QTableWidget *m_preview = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_insert = nullptr;
    QPushButton *m_script = nullptr;
    QTimer *m_previewTimer = nullptr;
};
