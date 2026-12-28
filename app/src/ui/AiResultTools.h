#pragma once

#include "AiDbTools.h"
#include "core/ResultChart.h"
#include "core/SqlDialect.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// 쿼리 탭의 결과 하나 (AI가 읽을 때 그때의 모습)
struct AiResult
{
    quint64 id = 0; // 결과마다 다른 번호 (0이면 결과가 없다)
    QString tab;    // 탭 이름
    QString sql;    // 결과를 만든 문장
    SqlDialect dialect = SqlDialect::Generic;
    QStringList types;        // 컬럼의 타입 이름
    ResultChart::Table table; // 화면에 보이는 순서 (거르기·정렬 뒤), AiResultTools::kMaxRows까지
    int loadedRows = 0;       // 거르기 전에 가져온 행
};

// AI가 사용자의 쿼리 탭에 있는 결과를 읽고(read_result) 차트로 그리는(show_chart) 도구.
// 행을 모두 보내지 않는다: 통계는 이 PC에서 내고(ResultProfile), 모델에는 그 글과 앞의 행만. 더 볼 행은 자리로 청한다.
// 결과 값을 보내지 않는 설정이면 컬럼 이름과 행 수만, 개인 정보는 조회 결과와 똑같이 가린다.
// AI 도우미(AiPanel)와 Claude Code(MCP, 실행 중인 DBaro에 물어서)가 함께 쓴다.
namespace AiResultTools {

constexpr int kMaxRows = 100000; // 통계를 내는 행 수
constexpr int kSampleRows = 30;  // 처음 읽을 때 함께 보내는 행

QJsonArray definitions();
// 결과 창의 Ask AI와 MCP 프롬프트가 보내는 질문: summarize, unusual, chart
QString question(const QString &kind);
// 모델이 읽을 글. result.id가 0이면 오류
QString read(const AiResult &result, const AiDbTools::Context::QueryPolicy &policy, const QJsonObject &input, bool *isError);
// 도구 입력을 차트 설정으로. 그릴 수 없으면 problem에 모델이 고칠 수 있는 까닭
ResultChart::Spec chart(const AiResult &result, const QJsonObject &input, QString *problem);
QString chartShown(const AiResult &result, const ResultChart::Spec &spec); // 그린 뒤 돌려줄 글

} // namespace AiResultTools
