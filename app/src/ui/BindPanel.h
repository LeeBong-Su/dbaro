#pragma once

#include "core/SqlBinds.h"

#include <QHash>
#include <QPointer>
#include <QTextDocument>
#include <QWidget>

#include <functional>

class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;

// 쿼리 탭 에디터 오른쪽의 바인드 변수 패널. 실행·실행 계획 전에 따로 창을 띄우지 않고 여기서 값을 받는다.
// 값을 넣고 Execute(Enter)를 누르면 기다리던 실행이 이어지고, Cancel·Esc는 실행하지 않는다.
// 형식: Auto(숫자는 그대로, 나머지는 문자열), Text('...'), Raw SQL(그대로, 예: SYSDATE), NULL.
// SQL*Plus 치환 변수(&name)는 늘 입력한 그대로 넣으므로 형식을 고르지 않는다.
// 실행한 뒤에도 넣은 값을 보이고, 다음에 물을 때는 이 패널에 넣었던 값(고치다 만 값도)을 먼저 채운다.
class BindPanel : public QWidget
{
    Q_OBJECT

public:
    struct Request
    {
        QList<BindVariable> variables;
        QHash<QString, SqlBinds::Value> known; // 키는 BindVariable::key. 이 패널에 넣었던 값이 없을 때 채운다
        QString actionText;                    // Execute 버튼 글 (Execute, Explain)
        // 기다리는 동안 이 글이 바뀌면 실행하지 않는다 (찾은 문장 위치가 어긋나므로 다시 실행하게 한다)
        QPointer<QTextDocument> document;
        std::function<void(const QList<SqlBinds::Value> &values)> onExecute; // 값은 variables 순서
        std::function<void()> onCancel;
    };

    explicit BindPanel(QWidget *parent = nullptr);

    // 변수를 보이고 Execute를 기다린다. 이미 기다리던 요청은 알리지 않고 버린다 (새 실행 요청이 대신한다).
    void ask(const Request &request);
    // 실행 단축키(Ctrl+E, Alt+X, F5)로 다시 물을 때. 사용자가 이 패널에서 값을 넣던 중(포커스가 패널 안)이고
    // 같은 변수를 물으면 다시 기다리지 않고 넣던 값으로 바로 실행한다. 아니면 ask와 같다.
    // (Enter·Ctrl+Enter는 패널이 직접 받아 기다리던 요청을 실행한다)
    void askOrRun(const Request &request);
    // 기다리지 않고 변수와 값을 보인다 (모니터의 SQL_ID에서 연 탭: DB가 잡아 둔 값)
    void present(const QList<BindVariable> &variables, const QHash<QString, SqlBinds::Value> &known, const QString &note);

    bool isWaiting() const { return m_waiting; }
    void execute();                       // Execute 버튼
    void cancel(const QString &note = {}); // Cancel 버튼·Esc. 기다리던 요청의 onCancel을 부르고 note를 보인다
    void stopWaiting();                   // 알리지 않고 기다리기를 그만둔다

    QList<BindVariable> variables() const { return m_variables; }
    QList<SqlBinds::Value> values() const;
    void setValue(int index, const QString &text, SqlBinds::Value::Type type = SqlBinds::Value::Type::Auto);
    QString statusText() const;

signals:
    void finished(); // 사용자가 Execute·Cancel·닫기를 눌렀다 (에디터로 포커스를 돌린다)

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void build(const QList<BindVariable> &variables, const QHash<QString, SqlBinds::Value> &known);
    void rememberDrafts();
    void setWaiting(bool waiting, const QString &status);
    void closePanel();

    QList<BindVariable> m_variables;
    QList<QLineEdit *> m_fields;
    QList<QComboBox *> m_types;
    QHash<QString, SqlBinds::Value> m_drafts; // 이 패널에 넣었던 값 (키별)
    Request m_request;
    bool m_waiting = false;
    QString m_waitingText; // 기다리기 시작할 때의 에디터 글
    QMetaObject::Connection m_documentWatch;

    QLabel *m_status = nullptr;
    QWidget *m_rows = nullptr;
    QGridLayout *m_grid = nullptr;
    QWidget *m_buttons = nullptr;
    QPushButton *m_execute = nullptr;
};
