#pragma once

#include "core/ConnectSpec.h"
#include "core/ConnectionProfile.h"

#include <QCborMap>
#include <QTableWidgetItem>
#include <QWidget>

#include <functional>

class EngineClient;
class QLabel;
class QTableWidget;
class QuerySession;
struct EngineError;

// 파라미터·통계·작업 탭이 함께 쓰는 바탕: 자기 세션(자동 커밋)을 따로 열어 엔진 메서드를 부르고,
// 상태 줄에 진행·오류를 보인다. 탭을 닫으면 세션을 먼저 지운다 (끊으면서 보내는 신호가 지워진 멤버에 닿지 않게).
class DbToolTab : public QWidget
{
    Q_OBJECT

public:
    DbToolTab(EngineClient *engine, const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~DbToolTab() override;

    QuerySession *session() const { return m_session; }
    const ConnectionProfile &profile() const { return m_profile; }
    QString statusText() const;
    bool isBusy() const { return m_busy > 0; }
    QStringList notes() const { return m_notes; } // 엔진이 알려 준 것 (권한이 모자라 덜 읽은 것 등)

    // 숫자 칸: 천 단위로 보이고 숫자로 정렬한다. 값이 없으면 빈 칸 (정렬은 맨 앞)
    static QTableWidgetItem *numberItem(const QCborValue &value, int decimals = 0);
    static QTableWidgetItem *bytesItem(const QCborValue &value);
    static QTableWidgetItem *textItem(const QString &text, const QString &tip = {});
    static QString formatBytes(qint64 bytes);
    static QTableWidget *makeTable(const QStringList &headers, const QString &objectName, QWidget *parent);
    // 표를 채우는 동안 정렬·신호를 멈춘다
    static void fill(QTableWidget *table, int rows, const std::function<void(int row)> &row);

signals:
    void busyChanged(bool busy);

protected:
    void startSession(const ConnectSpec &spec);
    bool isStarted() const { return m_started; }
    // 접속한 뒤 method를 부른다. 오류면 상태 줄에 알리고 failed를 부른다 (탭이 닫혔으면 아무것도 부르지 않는다)
    void call(const QString &method, const QCborMap &params, std::function<void(const QCborMap &)> done,
              std::function<void(const EngineError &)> failed = {});
    void setStatus(const QString &text, bool error = false);
    QLabel *statusLabel() const { return m_status; }
    // 엔진이 알린 메모 (권한이 없어 못 읽은 것 등)를 상태 줄 풍선 도움말과 옆 표시로
    void setNotes(const QStringList &notes);

private:
    void connectThen(std::function<void()> work, std::function<void()> failed);

    ConnectionProfile m_profile;
    ConnectSpec m_spec;
    QuerySession *m_session = nullptr;
    QLabel *m_status = nullptr;
    QStringList m_notes;
    bool m_started = false;
    int m_busy = 0;
};

// 숫자로 정렬하는 칸 (UserRole에 숫자, 없으면 맨 앞)
class NumberTableItem : public QTableWidgetItem
{
public:
    using QTableWidgetItem::QTableWidgetItem;
    bool operator<(const QTableWidgetItem &other) const override;
};
