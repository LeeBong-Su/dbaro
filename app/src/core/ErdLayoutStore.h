#pragma once

#include <QHash>
#include <QPointF>
#include <QString>
#include <QStringList>

// 리버스 엔지니어링 ERD에서 사용자가 옮긴 테이블 자리 (앱 데이터 폴더의 erd-layouts.json).
// 연결·스키마·보기(모든 컬럼, 키만, 이름만)마다 따로 둔다. 보기마다 상자 높이가 달라서 한 배치를 같이 쓰면 겹친다.
// 일부 테이블만 고른 ERD는 그 테이블 목록마다 따로 둔다.
// 가장 오래전에 저장한 것부터 지워 [kMaxLayouts]개까지만 남긴다. 쓰는 중에 앱이 꺼져도 깨지지 않게 임시 파일로 바꿔치기한다.
class ErdLayoutStore
{
public:
    static constexpr int kMaxLayouts = 300;

    ErdLayoutStore();
    explicit ErdLayoutStore(const QString &filePath);

    static QString key(const QString &connectionId, const QString &schema, int detail, const QStringList &onlyTables);

    QHash<QString, QPointF> load(const QString &key) const; // 없으면 빈 것
    bool save(const QString &key, const QHash<QString, QPointF> &positions) const;
    bool remove(const QString &key) const;
    bool removeConnection(const QString &connectionId) const; // 지운 연결

    QString filePath() const { return m_filePath; }

private:
    QString m_filePath;
};
