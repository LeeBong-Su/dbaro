#pragma once

#include <QCborMap>
#include <QSet>
#include <QString>
#include <QStringList>

// 데이터 비교 결과(엔진 dataCompare)에서 고른 행의 문장을 모아 대상을 원본에 맞추는 스크립트를 만든다.
// 실행하지 않는다: 스크립트는 대상 연결 창의 새 쿼리 탭에 열린다.
// - INSERT는 가리켜지는 테이블부터, UPDATE도 같은 순서, DELETE는 가리키는 테이블부터 (외래 키)
// - INSERT를 고른 테이블은 끝에 마무리 문장 (PostgreSQL identity·serial 시퀀스를 넣은 값 뒤로)
// - 테이블마다 한 줄 주석, 알릴 것은 "-- WARNING:" 주석. 커밋은 하지 않는다
namespace DataSync {

struct Header
{
    QString source;      // 원본 (연결 이름 · 스키마)
    QString target;      // 대상
    QString generatedAt; // 만든 때 (비우면 넣지 않는다)
};

// 처음에 고른 행: 원본에만 있는 행(INSERT)과 값이 다른 행(UPDATE). 대상에만 있는 행(DELETE)은 빼 둔다
QSet<qint64> defaultSelection(const QCborMap &result);

// 고른 행의 문장을 실행 순서대로 (앞뒤 문장 포함, 주석 없이)
QStringList statements(const QCborMap &result, const QSet<qint64> &selected);

// 스크립트 전체 (머리 주석 포함). 고른 행이 없으면 머리 주석만
QString script(const QCborMap &result, const QSet<qint64> &selected, const Header &header);

} // namespace DataSync
