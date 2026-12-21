#pragma once

#include "DbToolTab.h"

#include <QCborArray>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QToolButton;

// 파라미터 탭: 서버 설정값(엔진 parameters)을 보고, 다른 연결의 값과 이름으로 맞춰 견준다.
// 바꾸는 문장(ALTER SYSTEM, SET PERSIST 등)은 만들어 쿼리 탭에 열 뿐 실행하지 않는다.
// 비교에서 만든 문장은 바꿀 쪽 연결의 창에 열린다 (openSqlRequested).
class ParametersTab : public DbToolTab
{
    Q_OBJECT

public:
    using SpecProvider = std::function<bool(const ConnectionProfile &, bool autoCommit, ConnectSpec *)>;

    enum class State { Same, Different, OnlyHere, OnlyThere };
    struct Row
    {
        QString name;
        QCborMap here;  // 이 연결 (없으면 빈 맵)
        QCborMap there; // 비교하는 연결
        State state = State::Same;
    };
    // 이름(대소문자 무시)으로 맞춘다. 값은 앞뒤 공백을 무시하고, boolean·enum은 대소문자도 무시한다
    static QList<Row> compare(const QCborArray &here, const QCborArray &there);
    static bool sameValue(const QCborMap &a, const QCborMap &b);
    // 파라미터를 value로 바꾸는 문장 (reset이면 기본값으로). 맨 끝에 다시 읽기(pg_reload_conf) 같은 마무리를 붙인다
    struct Change
    {
        QCborMap parameter; // name, kind, changeable (바꿀 쪽의 것)
        QString value;
        bool reset = false;
    };
    static QString changeScript(DbType type, const QList<Change> &changes);
    static QString changeLabel(const QString &changeable);

    ParametersTab(EngineClient *engine, const ConnectionProfile &profile, const QList<ConnectionProfile> &profiles,
                  SpecProvider provider, QWidget *parent = nullptr);
    ~ParametersTab() override;

    void start(const ConnectSpec &spec);
    void refresh();
    void setProfiles(const QList<ConnectionProfile> &profiles); // 비교할 수 있는 연결 (같은 계열의 DB)
    bool compareWith(const QString &connectionId);              // 빈 값이면 비교를 끈다
    QString comparedId() const { return m_otherProfile.id; }
    void setFilter(const QString &text);
    void setChangedOnly(bool on);
    void selectParameter(const QString &name);
    // 고른 행(없으면 비교에서 다른 것 모두)을 바꾸는 문장을 연다. toThere: 비교하는 연결을 이 연결처럼
    void openChangeScript(bool toThere = true);

    bool isLoaded() const { return m_loaded; }
    bool isCompareLoaded() const { return m_otherLoaded; }
    QCborArray parameters() const { return m_here; }
    QList<Row> rows() const { return m_rows; } // 보이는 순서가 아닌 이름순, 거르기 전
    QTableWidget *table() const { return m_table; }
    QLineEdit *filterEdit() const { return m_filter; }
    QCheckBox *changedOnlyBox() const { return m_changedOnly; }
    QComboBox *compareBox() const { return m_compareBox; }
    QPlainTextEdit *detailText() const { return m_detail; }
    int visibleRows() const;

signals:
    void loaded();
    void compareLoaded();
    void openSqlRequested(const QString &sql, const QString &title, const QString &connectionId, const QString &database);

private:
    void load();
    void loadOther();
    void rebuild();
    void applyFilter();
    void updateDetail();
    void updateStatus();
    QList<int> selectedRows() const; // m_rows의 번호

    QList<ConnectionProfile> m_profiles;
    SpecProvider m_provider;
    QCborArray m_here;
    QCborArray m_there;
    QList<Row> m_rows;
    bool m_loaded = false;
    bool m_otherLoaded = false;
    QString m_source;
    ConnectionProfile m_otherProfile;
    QuerySession *m_other = nullptr;
    int m_otherSerial = 0;

    QLineEdit *m_filter = nullptr;
    QCheckBox *m_changedOnly = nullptr;
    QComboBox *m_compareBox = nullptr;
    QPushButton *m_refresh = nullptr;
    QTableWidget *m_table = nullptr;
    QPlainTextEdit *m_detail = nullptr;
    QToolButton *m_script = nullptr;
};
