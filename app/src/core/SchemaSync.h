#pragma once

#include <QCborMap>
#include <QList>
#include <QSet>
#include <QString>

// 스키마 비교 결과(엔진 schemaCompare)에서 고른 변경의 문장을 모아 대상을 원본에 맞추는 스크립트를 만든다.
// 실행하지 않는다: 스크립트는 대상 연결 창의 새 쿼리 탭에 열린다.
// - 문장은 (단계, 객체 순서, 문장 순서)로 늘어놓는다: 외래 키·뷰 지우기 → 시퀀스·테이블·컬럼·키 → 루틴·뷰·트리거 →
//   코멘트 → 지우기(키, 컬럼, 루틴, 테이블, 시퀀스)
// - 변경마다 한 줄 주석, 위험한 변경은 "-- WARNING:" 주석
// - 고르지 않은 "대상에만 있는 객체"는 끝에 주석으로 남긴다
namespace SchemaSync {

struct Header
{
    QString source;      // 원본 (연결 이름 · 스키마)
    QString target;      // 대상
    QString generatedAt; // 만든 때 (비우면 넣지 않는다)
};

struct Statement
{
    QString sql;
    int phase = 0;
    int item = 0;     // 객체 순서 (결과의 objects 안 위치)
    int sequence = 0; // 객체 안 문장 순서
    qint64 change = -1;
};

// 처음에 고른 변경: 지우는 변경(destructive)만 빼고 모두
QSet<qint64> defaultSelection(const QCborMap &result);

// 고른 변경의 문장을 실행 순서대로
QList<Statement> statements(const QCborMap &result, const QSet<qint64> &selected);

// 스크립트 전체 (머리 주석, 앞뒤 문장 포함). 고른 변경이 없으면 머리 주석만
QString script(const QCborMap &result, const QSet<qint64> &selected, const Header &header);

// 변경 한 줄 설명: "column ENAME: modify"
QString describe(const QCborMap &change);

} // namespace SchemaSync
