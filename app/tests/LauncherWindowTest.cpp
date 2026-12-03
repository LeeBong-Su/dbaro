// 연결 선택 창: 목록 오른쪽 클릭 메뉴(Open·Edit...·New Connection...), Ctrl+N으로 새 연결 창
// 사용자의 연결 목록·설정을 건드리지 않게 QStandardPaths 테스트 모드와 따로 정한 조직 이름을 쓴다.
#include "core/ConnectionStore.h"
#include "ui/AppController.h"
#include "ui/ConnectionDialog.h"
#include "ui/LauncherWindow.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QListWidget>
#include <QMenu>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

#include <functional>

class LauncherWindowTest : public QObject
{
    Q_OBJECT

private:
    QString m_alphaId;
    QString m_betaId;

    static ConnectionProfile profile(const QString &name)
    {
        ConnectionProfile p = ConnectionProfile::create(DbType::PostgreSQL);
        p.name = name;
        p.host = QStringLiteral("db.example.test");
        p.database = QStringLiteral("app");
        p.user = QStringLiteral("tester");
        p.savePassword = false;
        return p;
    }

    static QTreeWidgetItem *itemNamed(LauncherWindow &launcher, const QString &name)
    {
        QTreeWidget *list = launcher.list();
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            if (list->topLevelItem(i)->text(0) == name)
                return list->topLevelItem(i);
        }
        return nullptr;
    }

    static QAction *actionNamed(QMenu *menu, const QString &text)
    {
        for (QAction *action : menu->actions()) {
            if (action->text() == text)
                return action;
        }
        return nullptr;
    }

    // 다음에 뜨는 모달 창(연결 창)을 읽고 닫는다
    static void catchDialog(std::function<void(ConnectionDialog *)> look)
    {
        QTimer::singleShot(0, [look] {
            if (auto *dialog = qobject_cast<ConnectionDialog *>(QApplication::activeModalWidget())) {
                look(dialog);
                dialog->reject();
            }
        });
    }

    static QString currentRowText(ConnectionDialog *dialog)
    {
        const QListWidgetItem *item = dialog->findChild<QListWidget *>()->currentItem();
        return item ? item->text() : QString();
    }

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroLauncherTest"));
        QCoreApplication::setApplicationName(QStringLiteral("DBaroLauncherTest"));
        QSettings().clear();

        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY(dir.contains(QStringLiteral("qttest"), Qt::CaseInsensitive)); // 사용자의 연결 파일이 아니다
        QVERIFY(QDir().mkpath(dir));
        const ConnectionProfile alpha = profile(QStringLiteral("alpha"));
        const ConnectionProfile beta = profile(QStringLiteral("beta"));
        m_alphaId = alpha.id;
        m_betaId = beta.id;
        ConnectionStore store;
        store.setProfiles({alpha, beta});
        QString error;
        QVERIFY2(store.save(&error), qPrintable(error));
    }

    void cleanupTestCase()
    {
        QSettings().clear();
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
    }

    // 연결 위에서 오른쪽 클릭: Open, Edit..., New Connection... (Ctrl+N). Edit...은 그 연결을 골라 연결 창을 연다
    void rightClickEditOpensThatConnection()
    {
        AppController app;
        LauncherWindow launcher(&app);
        launcher.show();
        QVERIFY(QTest::qWaitForWindowExposed(&launcher));

        QTreeWidget *list = launcher.list();
        QTreeWidgetItem *beta = itemNamed(launcher, QStringLiteral("beta"));
        QVERIFY(beta);
        list->setCurrentItem(itemNamed(launcher, QStringLiteral("alpha"))); // 오른쪽 클릭한 행을 고르는지 보려고

        QStringList texts;
        QString shortcut;
        QString editing;
        QTimer::singleShot(0, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            for (QAction *action : menu->actions())
                texts << (action->isSeparator() ? QStringLiteral("-") : action->text());
            if (QAction *add = actionNamed(menu, QStringLiteral("New Connection...")))
                shortcut = add->shortcut().toString(QKeySequence::PortableText);
            QAction *edit = actionNamed(menu, QStringLiteral("Edit..."));
            if (!edit) {
                menu->close();
                return;
            }
            catchDialog([&editing](ConnectionDialog *dialog) { editing = dialog->selectedId(); });
            QTest::mouseClick(menu, Qt::LeftButton, {}, menu->actionGeometry(edit).center());
        });
        emit list->customContextMenuRequested(list->visualItemRect(beta).center());

        QCOMPARE(texts, QStringList({QStringLiteral("Open"), QStringLiteral("Edit..."), QStringLiteral("-"),
                                     QStringLiteral("New Connection...")}));
        QCOMPARE(shortcut, QStringLiteral("Ctrl+N"));
        QCOMPARE(list->currentItem(), beta);
        QCOMPARE(editing, m_betaId);
    }

    // 빈 곳에서 오른쪽 클릭: New Connection...만
    void rightClickEmptySpaceOffersNewConnection()
    {
        AppController app;
        LauncherWindow launcher(&app);
        launcher.show();
        QVERIFY(QTest::qWaitForWindowExposed(&launcher));

        QTreeWidget *list = launcher.list();
        const QPoint below(10, list->viewport()->height() - 5); // 행 두 개 아래 빈 곳
        QVERIFY(!list->itemAt(below));

        QStringList texts;
        QTimer::singleShot(0, [&texts] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                for (QAction *action : menu->actions())
                    texts << action->text();
                menu->close();
            }
        });
        emit list->customContextMenuRequested(below);

        QCOMPARE(texts, QStringList({QStringLiteral("New Connection...")}));
    }

    // Ctrl+N: 빈 새 연결을 고른 연결 창이 뜬다
    void ctrlNOpensNewConnection()
    {
        AppController app;
        LauncherWindow launcher(&app);
        launcher.show();
        launcher.activateWindow();
        if (!QTest::qWaitForWindowActive(&launcher))
            QSKIP("The test window could not become the active window (another app is in front)");

        QString row;
        QString selected;
        catchDialog([&row, &selected](ConnectionDialog *dialog) {
            row = currentRowText(dialog);
            selected = dialog->selectedId();
        });
        QTest::keyClick(launcher.list(), Qt::Key_N, Qt::ControlModifier);

        QCOMPARE(row, QStringLiteral("New connection"));
        QVERIFY(!selected.isEmpty());
        QVERIFY(selected != m_alphaId && selected != m_betaId);
    }
};

QTEST_MAIN(LauncherWindowTest)
#include "LauncherWindowTest.moc"
