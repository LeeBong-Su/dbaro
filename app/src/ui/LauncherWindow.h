#pragma once

#include <QWidget>

class AppController;
class QAction;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

class QTimer;

// 연결 선택 창 (시작 화면). 저장된 연결을 최근에 연 순서로 보여 주고, 고른 연결을 그 연결의 창으로 연다.
// 새 연결 만들기(Ctrl+N)·편집(목록 오른쪽 클릭 Edit...)도 여기서 한다.
// 컬럼 머리글을 누르면 그 컬럼으로 정렬(오름 → 내림 → 최근 순), 끌어서 순서·너비를 바꾼다. 컬럼 상태는 기억한다.
// Esc: 검색어가 있으면 지우고, 없으면 창을 닫는다 (닫기 단추와 같다: 연결 창이 없으면 DBaro가 끝난다).
class LauncherWindow : public QWidget
{
    Q_OBJECT

public:
    explicit LauncherWindow(AppController *app, QWidget *parent = nullptr);

    void refresh();
    void openSelected();
    void setFilterText(const QString &text);
    QTreeWidget *list() const { return m_list; }

signals:
    void closedByUser();

protected:
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void escape();
    void editSelected();
    void showListMenu(const QPoint &pos);
    void applyFilter();
    void updateButtons();
    QString selectedId() const;
    void setUpColumns();
    void resetColumns();     // 처음 너비·순서, 최근 순 정렬
    void onSortChanged(int column);
    void saveColumns();

    AppController *m_app = nullptr;
    QTimer *m_saveColumnsTimer = nullptr;
    QLineEdit *m_filter = nullptr;
    QTreeWidget *m_list = nullptr;
    QLabel *m_empty = nullptr;
    QPushButton *m_open = nullptr;
    QPushButton *m_edit = nullptr;
    QAction *m_newConnectionAction = nullptr;
    QCheckBox *m_reopen = nullptr;
};
