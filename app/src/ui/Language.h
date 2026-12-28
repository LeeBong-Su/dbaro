#pragma once

#include <QList>
#include <QString>

// 화면 언어. 기본은 영어이고(Windows 언어와 상관없이), View → Language에서 바꾸면 다음 실행부터 쓴다.
// 고른 언어는 QSettings "ui/language"(en, ko)에 둔다. 설치 프로그램이 고른 언어도 같은 곳에 쓴다:
// 사용자별 설치는 HKCU, 전체 사용자 설치는 HKLM (QSettings는 사용자 값이 없으면 HKLM 값을 읽는다).
// 번역은 앱 리소스의 :/i18n/dbaro_<code>.qm 과 Qt 기본 창·메뉴(확인·취소, 복사·붙여넣기 등)의 qtbase_<code>.qm.
// dbaro-cli는 번역을 걸지 않는다 (Claude Code 등 다른 프로그램이 읽는 출력이라 영어 그대로).
namespace Language {

struct Option
{
    QString code; // en, ko
    QString name; // 그 언어로 쓴 이름 (English, 한국어): 모르는 언어로 바꿨을 때도 찾을 수 있게
};

QList<Option> available();
QString saved();                 // 저장된 언어. 없거나 모르는 값이면 en
void save(const QString &code);
// 그 언어의 번역을 앱에 건다 (en이면 아무것도 하지 않는다). 번역을 하나라도 걸었으면 true
bool install(const QString &code);
QString current();               // 이번 실행에 쓰는 언어 (install로 건 언어)

// AI에게 알릴 이름 (ko → Korean). 영어면 빈 값: 정해 둔 질문이 영어라 알릴 것이 없다
QString englishName(const QString &code);

} // namespace Language
