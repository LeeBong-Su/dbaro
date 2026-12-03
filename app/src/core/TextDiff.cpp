#include "TextDiff.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <vector>

namespace TextDiff {

namespace {

QString normalized(const QString &line, bool ignoreWhitespace)
{
    if (!ignoreWhitespace)
        return line;
    static const QRegularExpression spaces(QStringLiteral("\\s+"));
    return line.trimmed().replace(spaces, QStringLiteral(" "));
}

enum class Op { Keep, Delete, Insert };

// 편집 거리가 이보다 크면 (아주 다른 긴 글) 가운데를 통째로 바뀜으로 본다: 기억 공간이 D²에 비례한다
constexpr int kMaxEdits = 4000;

// Myers O(ND): a를 b로 바꾸는 가장 짧은 편집 (줄은 미리 정수로 바꿔 둔다)
std::vector<Op> edits(const std::vector<int> &a, const std::vector<int> &b)
{
    const int n = int(a.size());
    const int m = int(b.size());
    const int max = std::min(n + m, kMaxEdits);
    const int offset = max + 1;
    std::vector<int> v(size_t(2 * max + 3), 0);
    // d번째 단계를 시작할 때의 v[-d..d] (거꾸로 따라갈 때 쓴다)
    std::vector<std::vector<int>> trace;
    int found = -1;
    for (int d = 0; d <= max && found < 0; ++d) {
        trace.emplace_back(v.begin() + (offset - d), v.begin() + (offset + d + 1));
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (k == -d || (k != d && v[size_t(offset + k - 1)] < v[size_t(offset + k + 1)]))
                x = v[size_t(offset + k + 1)]; // 아래로 (넣기)
            else
                x = v[size_t(offset + k - 1)] + 1; // 오른쪽으로 (지우기)
            int y = x - k;
            while (x < n && y < m && a[size_t(x)] == b[size_t(y)]) {
                ++x;
                ++y;
            }
            v[size_t(offset + k)] = x;
            if (x >= n && y >= m) {
                found = d;
                break;
            }
        }
    }

    std::vector<Op> ops;
    if (found < 0) {
        // 너무 다르다: 모두 지우고 모두 넣기
        ops.assign(size_t(n), Op::Delete);
        ops.insert(ops.end(), size_t(m), Op::Insert);
        return ops;
    }

    // 거꾸로 따라가며 편집을 모은다
    int x = n;
    int y = m;
    for (int d = found; d > 0; --d) {
        const std::vector<int> &pv = trace[size_t(d)];
        auto at = [&pv, d](int k) { return pv[size_t(k + d)]; };
        const int k = x - y;
        int prevK;
        if (k == -d || (k != d && at(k - 1) < at(k + 1)))
            prevK = k + 1;
        else
            prevK = k - 1;
        const int prevX = at(prevK);
        const int prevY = prevX - prevK;
        while (x > prevX && y > prevY) {
            ops.push_back(Op::Keep);
            --x;
            --y;
        }
        if (x == prevX)
            ops.push_back(Op::Insert);
        else
            ops.push_back(Op::Delete);
        x = prevX;
        y = prevY;
    }
    while (x > 0 && y > 0) {
        ops.push_back(Op::Keep);
        --x;
        --y;
    }
    std::reverse(ops.begin(), ops.end());
    return ops;
}

// 줄의 첫 낱말 (컬럼·제약 이름 등): 따옴표를 떼고 소문자로. 낱말이 없으면 빈 값
QString keyOf(const QString &line)
{
    static const QRegularExpression word(QStringLiteral("[\\w$#\"`]+"));
    const QRegularExpressionMatch m = word.match(line);
    if (!m.hasMatch())
        return {};
    QString key = m.captured();
    key.remove(u'"').remove(u'`');
    return key.toLower();
}

// 지우기·넣기 묶음의 짝: 첫 낱말이 같은 줄끼리 (가장 긴 공통 부분열) "바뀜"으로 짝짓고,
// 그 사이에 남은 줄은 앞에서부터 짝짓는다. 원본에만 있는 컬럼이 다음 컬럼과 짝지어지지 않게 한다.
void pairRun(const QStringList &left, const QStringList &right, const QList<int> &removed, const QList<int> &added, QList<Row> &rows)
{
    const int n = int(removed.size());
    const int m = int(added.size());
    QList<QPair<int, int>> anchors; // (removed 안 위치, added 안 위치)
    if (n > 0 && m > 0 && qint64(n) * m <= 250000) {
        QStringList a;
        QStringList b;
        for (int i : removed)
            a << keyOf(left.at(i));
        for (int j : added)
            b << keyOf(right.at(j));
        auto same = [&](int i, int j) { return !a.at(i).isEmpty() && a.at(i) == b.at(j); };
        // lcs[i][j]: a[i..], b[j..]의 공통 부분열 길이
        std::vector<std::vector<int>> lcs(size_t(n + 1), std::vector<int>(size_t(m + 1), 0));
        for (int i = n - 1; i >= 0; --i) {
            for (int j = m - 1; j >= 0; --j) {
                lcs[size_t(i)][size_t(j)] = same(i, j) ? lcs[size_t(i + 1)][size_t(j + 1)] + 1
                                                       : std::max(lcs[size_t(i + 1)][size_t(j)], lcs[size_t(i)][size_t(j + 1)]);
            }
        }
        int i = 0;
        int j = 0;
        while (i < n && j < m) {
            if (same(i, j) && lcs[size_t(i)][size_t(j)] == lcs[size_t(i + 1)][size_t(j + 1)] + 1) {
                anchors.append({i++, j++});
            } else if (lcs[size_t(i + 1)][size_t(j)] >= lcs[size_t(i)][size_t(j + 1)]) {
                ++i;
            } else {
                ++j;
            }
        }
    }
    anchors.append({n, m}); // 끝
    int i = 0;
    int j = 0;
    for (const auto &[ai, aj] : std::as_const(anchors)) {
        const int pairs = qMin(ai - i, aj - j);
        for (int p = 0; p < pairs; ++p)
            rows.append({Kind::Changed, removed[i + p], added[j + p]});
        for (int p = i + pairs; p < ai; ++p)
            rows.append({Kind::Removed, removed[p], -1});
        for (int p = j + pairs; p < aj; ++p)
            rows.append({Kind::Added, -1, added[p]});
        if (ai < n)
            rows.append({Kind::Changed, removed[ai], added[aj]});
        i = ai + 1;
        j = aj + 1;
    }
}

} // namespace

QList<Row> align(const QStringList &left, const QStringList &right, bool ignoreWhitespace)
{
    // 같은 줄은 같은 번호로
    QHash<QString, int> ids;
    auto encode = [&](const QStringList &lines) {
        std::vector<int> out;
        out.reserve(size_t(lines.size()));
        for (const QString &line : lines) {
            const QString key = normalized(line, ignoreWhitespace);
            auto it = ids.constFind(key);
            if (it == ids.cend())
                it = ids.insert(key, int(ids.size()));
            out.push_back(it.value());
        }
        return out;
    };
    const std::vector<int> a = encode(left);
    const std::vector<int> b = encode(right);

    // 앞뒤의 같은 줄은 빼고 가운데만 Myers로 (흔히 차이는 조금이다)
    int head = 0;
    while (head < int(a.size()) && head < int(b.size()) && a[size_t(head)] == b[size_t(head)])
        ++head;
    int tail = 0;
    while (tail < int(a.size()) - head && tail < int(b.size()) - head
           && a[a.size() - 1 - size_t(tail)] == b[b.size() - 1 - size_t(tail)])
        ++tail;
    const std::vector<int> midA(a.begin() + head, a.end() - tail);
    const std::vector<int> midB(b.begin() + head, b.end() - tail);
    const std::vector<Op> ops = edits(midA, midB);

    QList<Row> rows;
    rows.reserve(qMax(left.size(), right.size()) + 8);
    for (int i = 0; i < head; ++i)
        rows.append({Kind::Same, i, i});

    int x = head;
    int y = head;
    size_t i = 0;
    while (i < ops.size()) {
        if (ops[i] == Op::Keep) {
            rows.append({Kind::Same, x++, y++});
            ++i;
            continue;
        }
        // 지우기·넣기가 이어진 묶음: 앞에서부터 짝지어 "바뀜", 남는 것은 한쪽만
        QList<int> removed;
        QList<int> added;
        while (i < ops.size() && ops[i] != Op::Keep) {
            if (ops[i] == Op::Delete)
                removed.append(x++);
            else
                added.append(y++);
            ++i;
        }
        pairRun(left, right, removed, added, rows);
    }
    for (int t = 0; t < tail; ++t)
        rows.append({Kind::Same, x++, y++});
    return rows;
}

QList<int> hunkStarts(const QList<Row> &rows)
{
    QList<int> starts;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows[i].kind != Kind::Same && (i == 0 || rows[i - 1].kind == Kind::Same))
            starts.append(i);
    }
    return starts;
}

int changedRows(const QList<Row> &rows)
{
    return int(std::count_if(rows.cbegin(), rows.cend(), [](const Row &row) { return row.kind != Kind::Same; }));
}

} // namespace TextDiff
