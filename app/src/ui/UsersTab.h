#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"

#include <QCborArray>
#include <QCborMap>
#include <QDialog>
#include <QWidget>

#include <functional>

class BusyOverlay;
class EngineClient;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QTabWidget;
class QTableWidget;
class QuerySession;
struct EngineError;

// 사용자·권한 탭: 왼쪽은 사용자와 롤, 오른쪽은 고른 것의 시스템 권한(PostgreSQL은 롤 속성, MySQL은 전역 권한),
// 받은 롤, 객체 권한, (롤이면) 멤버, 다시 만드는 스크립트 (엔진 users·userDetails: protocol/README.md).
// 자기 세션을 따로 열어(자동 커밋) 읽기만 한다. 권한을 주고 거두는 GRANT·REVOKE와 사용자 만들기·잠그기·지우기는
// 문장을 만들어 새 쿼리 탭에 열 뿐 실행하지 않는다 (사용자가 보고 실행한다).
class UsersTab : public QWidget
{
    Q_OBJECT

public:
    enum class Page { System, Roles, Objects, Members, Script };

    UsersTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~UsersTab() override;

    void start(const ConnectSpec &spec); // 접속하고 목록을 읽는다
    void refresh();                      // 목록과 고른 것의 권한을 다시 읽는다

    QuerySession *session() const { return m_session; }
    QTableWidget *principalsTable() const { return m_principals; }
    QLineEdit *filterEdit() const { return m_filter; }
    QCheckBox *systemToggle() const { return m_showSystem; }
    QTabWidget *detailPages() const { return m_pages; }
    QTableWidget *table(Page page) const;
    QPlainTextEdit *scriptView() const { return m_script; }
    QPushButton *revokeButton() const { return m_revoke; }
    QPushButton *grantButton() const { return m_grant; }
    QString statusText() const;
    QString notesText() const;
    QString detailTitle() const;
    bool isLoaded() const { return m_loaded; }
    bool isFull() const { return m_full; } // 모든 사용자를 읽었는지 (권한이 모자라면 자기만)
    QString selectedName() const;
    bool selectPrincipal(const QString &name); // 이름(MySQL은 user@host)으로 고른다. 대소문자 무시
    QCborArray principals() const { return m_list; }
    QCborMap details() const { return m_details; }
    void showPage(Page page);

    // 지금 페이지에서 고른 행의 REVOKE 문장 (스크립트 페이지는 없음)
    QStringList revokeStatements() const;
    void revokeSelected();                  // openSqlRequested
    void openScript();                      // 고른 것을 다시 만드는 스크립트
    void grant();                           // GrantDialog로 만든 GRANT
    QString newUserScript() const;          // 새 사용자 틀
    QString lockScript(bool lock) const;    // 고른 사용자 잠그기·풀기
    QString dropScript() const;             // 고른 사용자·롤 지우기

    // GrantDialog를 띄우기 전에 고칠 수 있게 (테스트가 창을 채워 바로 받는다)
    void setGrantDialogHook(std::function<void(class GrantDialog *)> hook) { m_grantHook = std::move(hook); }

signals:
    void openSqlRequested(const QString &sql, const QString &title);
    void loaded();                       // 목록을 읽음
    void detailsLoaded(const QString &name);

private:
    void connectThen(std::function<void()> work);
    void loadList();
    void loadDetails();
    void showList(const QCborMap &result);
    void fillList(bool reloadDetails = false); // 거르기만 바뀌면 고른 것이 그대로일 때 다시 읽지 않는다
    void showDetails(const QCborMap &result);
    void showError(const EngineError &error);
    void setStatus(const QString &text, bool error = false);
    void updateButtons();
    void showMenu(const QPoint &pos);
    QCborMap selectedPrincipal() const;
    QString grantee() const;

    ConnectionProfile m_profile;
    ConnectSpec m_spec;
    QuerySession *m_session = nullptr;
    bool m_started = false;
    bool m_loaded = false;
    bool m_full = true;
    bool m_listLoading = false;
    int m_detailSerial = 0;
    QCborArray m_list;
    QCborMap m_details;
    QString m_current;
    QString m_pendingSelection;
    std::function<void(GrantDialog *)> m_grantHook;

    QPushButton *m_refresh = nullptr;
    QLineEdit *m_filter = nullptr;
    QCheckBox *m_showSystem = nullptr;
    QLabel *m_status = nullptr;
    QTableWidget *m_principals = nullptr;
    QLabel *m_title = nullptr;
    QLabel *m_summary = nullptr;
    QTabWidget *m_pages = nullptr;
    QTableWidget *m_system = nullptr;
    QTableWidget *m_roles = nullptr;
    QTableWidget *m_objects = nullptr;
    QTableWidget *m_members = nullptr;
    QPlainTextEdit *m_script = nullptr;
    QLabel *m_notes = nullptr;
    QPushButton *m_grant = nullptr;
    QPushButton *m_revoke = nullptr;
    QPushButton *m_openScript = nullptr;
    BusyOverlay *m_busy = nullptr;
};

// 권한 주기: 객체 권한(객체 이름을 한 줄에 하나), 롤, 시스템 권한(PostgreSQL은 롤 속성, MySQL은 전역 권한)을 골라
// GRANT 문장을 만든다. 객체 이름은 쓴 그대로 넣는다 (schema.* 는 MySQL db.*, PostgreSQL ALL TABLES IN SCHEMA).
class GrantDialog : public QDialog
{
    Q_OBJECT

public:
    GrantDialog(DbType type, const QString &granteeDisplay, const QString &grantee, const QStringList &roles,
                QWidget *parent = nullptr);

    QPlainTextEdit *objectsEdit() const { return m_objects; }
    QListWidget *privilegeList() const { return m_privileges; }
    QListWidget *roleList() const { return m_roles; }
    QListWidget *systemList() const { return m_system; }
    QCheckBox *grantOption() const { return m_grantOption; }
    QCheckBox *adminOption() const { return m_adminOption; }
    void check(QListWidget *list, const QString &text, bool on = true); // 테스트용
    QStringList statements() const;

    struct Request
    {
        QStringList objects;
        QStringList privileges;
        bool grantOption = false;
        QStringList roles;      // 문장에 쓸 이름 (따옴표까지)
        bool adminOption = false;
        QStringList system;     // 시스템·전역 권한, PostgreSQL은 롤 속성
    };
    static QStringList build(DbType type, const QString &grantee, const Request &request);
    static QStringList objectPrivileges(DbType type);
    static QStringList systemPrivileges(DbType type);

private:
    void updatePreview();

    DbType m_type;
    QString m_grantee;
    QPlainTextEdit *m_objects = nullptr;
    QListWidget *m_privileges = nullptr;
    QCheckBox *m_grantOption = nullptr;
    QListWidget *m_roles = nullptr;
    QCheckBox *m_adminOption = nullptr;
    QListWidget *m_system = nullptr;
    QPlainTextEdit *m_preview = nullptr;
    QPushButton *m_ok = nullptr;
};
