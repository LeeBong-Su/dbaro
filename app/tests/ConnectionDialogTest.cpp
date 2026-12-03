// 연결 관리 창: Add로 만든 빈 연결을 두고 다른 연결을 복제·편집한 뒤 저장하기
#include "ui/ConnectionDialog.h"

#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTest>

class ConnectionDialogTest : public QObject
{
    Q_OBJECT

private:
    static ConnectionProfile saved(const QString &name)
    {
        ConnectionProfile profile = ConnectionProfile::create(DbType::Oracle);
        profile.name = name;
        profile.host = QStringLiteral("db.example.test");
        profile.database = QStringLiteral("ORCLPDB1");
        profile.user = QStringLiteral("scott");
        profile.savePassword = false; // OS 보안 저장소를 건드리지 않는다
        return profile;
    }

    static QPushButton *button(ConnectionDialog &dialog, const QString &text)
    {
        for (QPushButton *b : dialog.findChildren<QPushButton *>()) {
            if (b->text() == text)
                return b;
        }
        return nullptr;
    }

    static QStringList names(const ConnectionDialog &dialog)
    {
        QStringList result;
        for (const ConnectionProfile &profile : dialog.profiles())
            result.append(profile.name);
        return result;
    }

private slots:
    // 화면의 순서 그대로: New Connection → 다른 연결 선택 → Duplicate → Save
    void blankNewConnectionLeftBehindIsDropped()
    {
        ConnectionDialog dialog({saved(QStringLiteral("alpha")), saved(QStringLiteral("beta"))});
        dialog.startNewConnection();
        dialog.findChild<QListWidget *>()->setCurrentRow(1);
        button(dialog, QStringLiteral("Duplicate"))->click();

        dialog.accept();

        QCOMPARE(dialog.result(), int(QDialog::Accepted));
        QCOMPARE(names(dialog), QStringList({QStringLiteral("alpha"), QStringLiteral("beta"), QStringLiteral("beta (copy)")}));
        QCOMPARE(dialog.selectedId(), dialog.profiles().last().id);
        QCOMPARE(dialog.findChild<QListWidget *>()->count(), 3);
    }

    // 빈 연결을 보고 있는 채로 저장하면 버리지 않고 무엇이 빠졌는지 알려 준다
    void blankNewConnectionOnScreenStillReportsError()
    {
        ConnectionDialog dialog({saved(QStringLiteral("alpha"))});
        dialog.startNewConnection();

        dialog.accept();

        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        QCOMPARE(dialog.profiles().size(), 2);
        QCOMPARE(dialog.findChild<QListWidget *>()->currentRow(), 1);
    }

    // 새 연결에 무엇이든 넣었으면 다른 연결로 옮겨 가도 검사한다
    void editedNewConnectionIsStillChecked()
    {
        ConnectionDialog dialog({saved(QStringLiteral("alpha"))});
        dialog.startNewConnection();
        QTest::keyClicks(dialog.findChild<QLineEdit *>(QStringLiteral("connectionName")), QStringLiteral("x"));
        dialog.findChild<QListWidget *>()->setCurrentRow(0);

        dialog.accept();

        QCOMPARE(dialog.result(), int(QDialog::Rejected));
        QCOMPARE(dialog.profiles().size(), 2);
        QCOMPARE(dialog.findChild<QListWidget *>()->currentRow(), 1); // 빠진 것이 있는 연결로 돌아간다
    }
};

QTEST_MAIN(ConnectionDialogTest)
#include "ConnectionDialogTest.moc"
