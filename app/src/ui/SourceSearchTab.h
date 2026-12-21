#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"

#include <QList>
#include <QWidget>

#include <functional>

class EngineClient;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QuerySession;
class MatchDelegate;
struct EngineError;

// 소스 검색에서 찾은 줄을 연 소스에서 찾아갈 자리. line은 DB가 저장한 소스의 줄 (Oracle 패키지 본문은 본문 안의 줄),
// text는 그 줄의 글 (긴 줄은 … 로 줄인 일부), term은 찾은 글
struct SourceLocation
{
    int line = 0;
    int column = 0;
    QString text;
    QString term;
    bool matchCase = false;

    bool isValid() const { return line > 0 || !term.isEmpty(); }
};

// DB 안 소스 검색 탭: 프로시저·함수·패키지·트리거·타입·뷰의 저장된 소스에서 글을 찾아 줄마다 보인다 (엔진 searchSource).
// 자기 세션을 따로 열고(자동 커밋, 읽기만), Cancel로 멈춘다. 줄을 두 번 누르면 그 객체의 소스를 쿼리 탭에 열고
// 그 줄로 간다 (openRequested → MainWindow::editSource).
class SourceSearchTab : public QWidget
{
    Q_OBJECT

public:
    struct Hit
    {
        QString schema;
        QString name;
        QString type;
        int line = 0;
        int column = 0;
        QString text;
    };

    SourceSearchTab(EngineClient *engine, const ConnectionProfile &profile, const QString &schema, QWidget *parent = nullptr);
    ~SourceSearchTab() override;

    void start(const ConnectSpec &spec); // 접속하고 스키마 목록을 읽는다. 찾을 글이 있으면 바로 찾는다
    void search();
    void cancel();
    void setSearchText(const QString &text);
    QString searchText() const;
    void setSchema(const QString &schema); // 빈 값이면 모든 스키마
    QString schema() const;
    void focusSearchText();
    // 종류 묶음 (routines, packages, triggers, types, views, events 중 이 DB에 있는 것)
    QStringList typeGroups() const;
    void setTypeGroupChecked(const QString &key, bool checked);

    QuerySession *session() const { return m_session; }
    QLineEdit *textEdit() const { return m_text; }
    QComboBox *schemaBox() const { return m_schemaBox; }
    QCheckBox *matchCaseBox() const { return m_matchCase; }
    QCheckBox *wholeWordBox() const { return m_wholeWord; }
    QTableWidget *resultsTable() const { return m_results; }
    QPushButton *searchButton() const { return m_searchButton; }
    QPushButton *openButton() const { return m_openButton; }
    QString statusText() const;
    bool isSearching() const { return m_searching; }
    QList<Hit> hits() const { return m_hits; }
    // 마지막으로 찾은 글과 대소문자 구분 (찾은 뒤 입력란을 고쳐도 그대로)
    QString lastTerm() const { return m_lastTerm; }
    bool lastMatchCase() const { return m_lastMatchCase; }
    void openRow(int row); // 표의 줄 (정렬한 차례)

    // 연 소스에서 찾은 줄로 커서를 옮기고 찾은 글을 고른다. 못 찾으면 false.
    // 패키지·타입 본문은 본문(CREATE OR REPLACE ... BODY)부터 센 줄, 줄 글이 맞지 않으면(소스가 바뀌었다)
    // 그 글이 있는 줄, 그것도 없으면 찾은 글이 처음 나오는 줄
    static bool goToLocation(QPlainTextEdit *editor, const QString &type, const SourceLocation &at);

signals:
    void searchFinished(int matches);
    void openRequested(const QString &schema, const QString &name, const QString &type, const SourceLocation &at);

private:
    struct TypeGroup
    {
        QString key;
        QString label;
        QStringList types;
        QCheckBox *box = nullptr;
    };

    void connectThen(std::function<void()> work);
    void loadSchemas();
    void showResults(const QCborMap &result);
    void showError(const EngineError &error);
    void setStatus(const QString &text, bool error = false);
    void updateButtons();

    ConnectionProfile m_profile;
    ConnectSpec m_spec;
    QString m_schema;
    QuerySession *m_session = nullptr;
    bool m_started = false;
    bool m_searching = false;
    QList<TypeGroup> m_groups;
    QList<Hit> m_hits;
    QString m_lastTerm;
    bool m_lastMatchCase = false;

    QLineEdit *m_text = nullptr;
    QPushButton *m_searchButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QComboBox *m_schemaBox = nullptr;
    QCheckBox *m_matchCase = nullptr;
    QCheckBox *m_wholeWord = nullptr;
    QLabel *m_status = nullptr;
    QTableWidget *m_results = nullptr;
    MatchDelegate *m_delegate = nullptr;
    QPushButton *m_openButton = nullptr;
};
