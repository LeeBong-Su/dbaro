#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"

#include <QCborArray>
#include <QCborMap>
#include <QWidget>

#include <functional>

class EngineClient;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QuerySession;
struct EngineError;

// INVALID 객체 탭 (Oracle·Tibero): 한 스키마 또는 모든 스키마(Oracle이 관리하는 스키마 제외)의 INVALID 객체와
// 고른 객체의 컴파일 오류를 보이고, 고른 객체나 전부를 다시 컴파일한다 (엔진 invalidObjects·compileErrors·compileObject).
// 자기 세션을 따로 연다(자동 커밋). 전부 컴파일은 나아지는 동안(남은 개수가 줄면) 세 번까지 되풀이한다
// (기대는 객체가 먼저 VALID가 되어야 하는 것이 있다). 읽기 전용 연결은 컴파일하지 않고, 운영 연결은 먼저 묻는다.
class InvalidObjectsTab : public QWidget
{
    Q_OBJECT

public:
    InvalidObjectsTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent = nullptr);
    ~InvalidObjectsTab() override;

    void start(const ConnectSpec &spec); // 접속하고 스키마 목록과 INVALID 객체를 읽는다
    void refresh();
    void setSchema(const QString &schema); // 빈 값이면 모든 스키마
    QString schema() const { return m_schema; }

    void compileSelected();
    void compileAll();
    void editSelected(); // editSourceRequested

    QuerySession *session() const { return m_session; }
    QComboBox *schemaBox() const { return m_schemaBox; }
    QTableWidget *objectsTable() const { return m_objects; }
    QTableWidget *errorsTable() const { return m_errors; }
    QPushButton *compileButton() const { return m_compile; }
    QPushButton *compileAllButton() const { return m_compileAll; }
    QPushButton *editButton() const { return m_edit; }
    QString statusText() const;
    bool isLoaded() const { return m_loaded; }
    bool isCompiling() const { return m_compiling; }
    QCborArray objects() const { return m_list; }
    // 이름으로 고른다 (type이 비면 이름만 본다)
    bool selectObject(const QString &schema, const QString &name, const QString &type = {});

    // 운영 연결에서 컴파일하기 전에 묻는 대신 (테스트)
    void setConfirmHook(std::function<bool(const QString &question)> hook) { m_confirmHook = std::move(hook); }

signals:
    void loaded();
    void errorsLoaded(const QString &schema, const QString &name, const QString &type);
    void compileFinished(int valid, int invalid, int failed);
    void objectsChanged(); // 컴파일해서 객체 상태가 바뀌었을 수 있다 (탐색기 표시를 새로)
    void objectCompiled(const QString &schema, const QString &name, const QString &type, bool valid);
    void editSourceRequested(const QString &schema, const QString &name, const QString &type);

private:
    struct Target
    {
        QString schema;
        QString name;
        QString type;
    };

    void connectThen(std::function<void()> work);
    void loadSchemas();
    void loadList();
    void showList(const QCborMap &result);
    void loadErrors();
    void showErrors(const QCborArray &errors);
    void showError(const EngineError &error);
    void setStatus(const QString &text, bool error = false);
    void updateButtons();
    QList<Target> selectedTargets() const;
    bool confirmCompile(int count);
    void runCompile(QList<Target> targets, int pass, bool repeat);
    void compileNext();
    void finishPass(bool listed); // 컴파일 한 차례 뒤 목록을 다시 읽었다 (listed: 읽기에 성공)

    ConnectionProfile m_profile;
    ConnectSpec m_spec;
    QString m_schema;
    QuerySession *m_session = nullptr;
    bool m_started = false;
    bool m_loaded = false;
    bool m_listLoading = false;
    bool m_schemasLoaded = false;
    int m_errorSerial = 0;
    QCborArray m_list;
    QString m_keepSelection; // 다시 읽은 뒤 고를 객체 (schema|name|type)
    std::function<bool(const QString &)> m_confirmHook;

    // 컴파일 중
    bool m_compiling = false;
    bool m_repeat = false; // 전부 컴파일: 나아지면 다시
    int m_pass = 0;
    int m_before = 0; // 이번 차례를 시작할 때 INVALID 개수
    bool m_finishPass = false; // 목록을 다시 읽으면 finishPass
    QList<Target> m_queue;
    int m_total = 0;
    int m_valid = 0;
    int m_invalid = 0;
    int m_failed = 0;
    QStringList m_failures;

    QComboBox *m_schemaBox = nullptr;
    QPushButton *m_refresh = nullptr;
    QLabel *m_status = nullptr;
    QTableWidget *m_objects = nullptr;
    QLabel *m_errorsTitle = nullptr;
    QTableWidget *m_errors = nullptr;
    QPushButton *m_compile = nullptr;
    QPushButton *m_compileAll = nullptr;
    QPushButton *m_edit = nullptr;
};
