// 화면 언어: 기본 영어, 저장, 한국어 번역(DBaro·Qt 기본 창)이 리소스에서 걸리는지
#include "ui/Language.h"

#include <QCoreApplication>
#include <QSettings>
#include <QTest>

class LanguageTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DBaroLanguageTest"));
        QCoreApplication::setApplicationName(QStringLiteral("DBaroLanguageTest"));
        QSettings().clear();
    }

    void cleanupTestCase()
    {
        QSettings().clear();
    }

    void englishByDefault()
    {
        QCOMPARE(Language::saved(), QStringLiteral("en"));
        QCOMPARE(Language::current(), QStringLiteral("en"));
        QVERIFY(!Language::install(QStringLiteral("en")));
        QSettings().setValue(QStringLiteral("ui/language"), QStringLiteral("fr")); // 모르는 값
        QCOMPARE(Language::saved(), QStringLiteral("en"));
        Language::save(QStringLiteral("ko"));
        QCOMPARE(Language::saved(), QStringLiteral("ko"));
        QCOMPARE(Language::available().size(), 2);
        QCOMPARE(Language::available().last().name, QString::fromUtf8("\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4")); // 한국어
    }

    void koreanTranslationsLoad()
    {
        QCOMPARE(QCoreApplication::translate("MainWindow", "Close Tab"), QStringLiteral("Close Tab"));
        QVERIFY(Language::install(QStringLiteral("ko")));
        QCOMPARE(Language::current(), QStringLiteral("ko"));
        // DBaro 번역
        const QString closeTab = QCoreApplication::translate("MainWindow", "Close Tab");
        QVERIFY2(closeTab != QStringLiteral("Close Tab") && closeTab.contains(QChar(0xD0ED)), qPrintable(closeTab)); // 탭
        // 같은 원문이라도 구분 주석이 다르면 따로 (연결 선택 창의 열기 단추 / 창이 열려 있음)
        QVERIFY(QCoreApplication::translate("LauncherWindow", "Open")
                != QCoreApplication::translate("LauncherWindow", "Open", "window state: this connection's window is open"));
        // Qt 기본 창·메뉴 (QMessageBox 단추)
        QVERIFY(QCoreApplication::translate("QPlatformTheme", "Cancel") != QStringLiteral("Cancel"));
        // 영어로 두기로 한 글 (AI에게 돌려주는 도구 결과)
        QCOMPARE(QCoreApplication::translate("AiDbTools", "table is required."), QStringLiteral("table is required."));
    }
};

QTEST_MAIN(LanguageTest)
#include "LanguageTest.moc"
