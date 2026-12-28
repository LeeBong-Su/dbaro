#include "Language.h"

#include <QCoreApplication>
#include <QSettings>
#include <QTranslator>

namespace {

const char *const kSettingsKey = "ui/language";
QString g_current = QStringLiteral("en");

bool isKnown(const QString &code)
{
    for (const Language::Option &option : Language::available()) {
        if (option.code == code)
            return true;
    }
    return false;
}

} // namespace

namespace Language {

QList<Option> available()
{
    // 소스 인코딩에 기대지 않게 \u로 쓴다 (한국어)
    return {{QStringLiteral("en"), QStringLiteral("English")}, {QStringLiteral("ko"), QStringLiteral("한국어")}};
}

QString saved()
{
    const QString code = QSettings().value(QLatin1String(kSettingsKey)).toString().trimmed().toLower();
    return isKnown(code) ? code : QStringLiteral("en");
}

void save(const QString &code)
{
    QSettings().setValue(QLatin1String(kSettingsKey), isKnown(code) ? code : QStringLiteral("en"));
}

bool install(const QString &code)
{
    if (code == QStringLiteral("en") || !isKnown(code))
        return false;
    bool any = false;
    // Qt 기본 창·메뉴(확인·취소, 복사·붙여넣기 ...) 먼저, 그 위에 DBaro 번역
    for (const QString &file : {QStringLiteral(":/i18n/qtbase_%1.qm"), QStringLiteral(":/i18n/dbaro_%1.qm")}) {
        auto *translator = new QTranslator(QCoreApplication::instance());
        if (translator->load(file.arg(code)) && QCoreApplication::installTranslator(translator)) {
            any = true;
        } else {
            delete translator;
        }
    }
    if (any)
        g_current = code;
    return any;
}

QString current()
{
    return g_current;
}

QString englishName(const QString &code)
{
    return code == QStringLiteral("ko") ? QStringLiteral("Korean") : QString();
}

} // namespace Language
