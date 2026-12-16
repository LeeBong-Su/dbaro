#include "PlanDiff.h"

#include <QCborArray>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <cmath>
#include <limits>

namespace PlanDiff {

namespace {

constexpr QChar kSeparator = QChar(0x1f);

QString simplified(const QString &text)
{
    return text.simplified();
}

// 객체 이름에서 스키마를 빼고(SCOTT.EMP → EMP, public.emp e → emp e), 시스템이 지은 이름의 숫자를 지운다
// (SYS_C0012345, SYS_TEMP_0FD9D6603_..., VW_NSO_1, :TQ10000: DB마다·실행마다 다르다)
QString objectKey(const QString &cell)
{
    static const QRegularExpression schema(QStringLiteral(R"((^|\s)[^\s.()]+\.(?=[^\s.]))"));
    static const QRegularExpression system(QStringLiteral(R"(\b(SYS_|VW_|:TQ)\w*)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression digits(QStringLiteral(R"(\d+)"));
    QString key = simplified(cell);
    key.replace(schema, QStringLiteral("\\1"));
    QString out;
    qsizetype from = 0;
    auto it = system.globalMatch(key);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        out += key.mid(from, match.capturedStart() - from);
        out += match.captured().replace(digits, QStringLiteral("#"));
        from = match.capturedEnd();
    }
    out += key.mid(from);
    return out;
}

double scaled(double value, QChar suffix)
{
    switch (suffix.toUpper().unicode()) {
    case 'K':
        return value * 1024;
    case 'M':
        return value * 1024 * 1024;
    case 'G':
        return value * 1024 * 1024 * 1024;
    case 'T':
        return value * 1024 * 1024 * 1024 * 1024;
    default:
        return value;
    }
}

} // namespace

QList<int> identityColumns(const QStringList &columns)
{
    QList<int> result;
    for (const QString &name : {QStringLiteral("Operation"), QStringLiteral("Object")}) {
        const int index = int(columns.indexOf(name));
        if (index >= 0)
            result << index;
    }
    if (result.isEmpty()) {
        for (const QString &name : {QStringLiteral("select_type"), QStringLiteral("table")}) {
            const int index = int(columns.indexOf(name));
            if (index >= 0)
                result << index;
        }
    }
    if (result.isEmpty() && !columns.isEmpty())
        result << 0;
    return result;
}

QString stepKey(const QStringList &columns, const QStringList &cells)
{
    QStringList parts;
    for (int column : identityColumns(columns)) {
        const QString cell = column < cells.size() ? cells.at(column) : QString();
        const QString &name = columns.at(column);
        parts << (name == u"Object" || name == u"table" ? objectKey(cell) : simplified(cell)).toCaseFolded();
    }
    return parts.join(kSeparator);
}

double number(const QString &cell)
{
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    QString text = cell.trimmed();
    if (text.isEmpty())
        return nan;
    // PostgreSQL 비용: 시작..전체
    const qsizetype range = text.indexOf(QStringLiteral(".."));
    if (range > 0)
        return number(text.mid(range + 2));
    // Oracle 예상 시간: 00:00:01
    static const QRegularExpression clock(QStringLiteral(R"(^(\d+):(\d\d):(\d\d)$)"));
    if (const QRegularExpressionMatch match = clock.match(text); match.hasMatch())
        return match.captured(1).toDouble() * 3600 + match.captured(2).toDouble() * 60 + match.captured(3).toDouble();
    // PostgreSQL 버퍼: shared hit=10 read=2 temp written=3 → 합
    if (text.contains(u'=')) {
        static const QRegularExpression pair(QStringLiteral(R"(=(\d+(?:\.\d+)?))"));
        double sum = 0;
        bool any = false;
        for (auto it = pair.globalMatch(text); it.hasNext();) {
            sum += it.next().captured(1).toDouble();
            any = true;
        }
        return any ? sum : nan;
    }
    // 수 (+ K·M·G 크기, 뒤의 괄호는 무시: Oracle Used-Mem "1024K (0)")
    static const QRegularExpression value(QStringLiteral(R"(^(-?[\d,]*\.?\d+(?:[eE][-+]?\d+)?)\s*([KMGTkmgt])?\s*(\(.*\))?$)"));
    if (const QRegularExpressionMatch match = value.match(text); match.hasMatch()) {
        bool ok = false;
        const double parsed = match.captured(1).remove(u',').toDouble(&ok);
        if (!ok)
            return nan;
        const QString suffix = match.captured(2);
        return suffix.isEmpty() ? parsed : scaled(parsed, suffix.at(0));
    }
    return nan;
}

bool isMeasured(const QString &column)
{
    static const QSet<QString> measured{
        QStringLiteral("A-Time (ms)"), QStringLiteral("Time (ms)"), QStringLiteral("Buffers"),  QStringLiteral("Reads"),
        QStringLiteral("Writes"),      QStringLiteral("OMem"),      QStringLiteral("1Mem"),     QStringLiteral("Used-Mem"),
        QStringLiteral("Used-Tmp"),
    };
    return measured.contains(column);
}

bool valuesDiffer(const QString &column, const QString &left, const QString &right)
{
    const QString a = simplified(left);
    const QString b = simplified(right);
    if (a == b)
        return false;
    const double x = number(a);
    const double y = number(b);
    if (std::isnan(x) || std::isnan(y))
        return true;
    const double difference = std::abs(x - y);
    const double larger = std::max(std::abs(x), std::abs(y));
    if (isMeasured(column))
        return difference >= 1 && difference >= 0.1 * larger;
    return difference > 1e-9 * std::max(1.0, larger);
}

Plan flatten(const QCborMap &plan)
{
    Plan result;
    for (const QCborValue &column : plan.value(QStringLiteral("columns")).toArray())
        result.columns << column.toString();
    result.text = plan.value(QStringLiteral("text")).toString();
    result.actual = plan.value(QStringLiteral("actual")).toBool();
    result.operationColumn = qMax(0, int(result.columns.indexOf(QStringLiteral("Operation"))));

    struct Node
    {
        qint64 id = 0;
        qint64 parent = -1;
        QStringList cells;
    };
    QList<Node> nodes;
    for (const QCborValue &value : plan.value(QStringLiteral("nodes")).toArray()) {
        const QCborMap map = value.toMap();
        Node node;
        node.id = map.value(QStringLiteral("id")).toInteger();
        node.parent = map.value(QStringLiteral("parent")).toInteger(-1);
        for (const QCborValue &cell : map.value(QStringLiteral("cells")).toArray())
            node.cells << cell.toString();
        while (node.cells.size() < result.columns.size())
            node.cells << QString();
        nodes << node;
    }
    // 노드는 부모가 먼저 오지 않을 수도 있다: id로 자식 목록을 만들고 맨 위부터 깊이 우선으로 (같은 부모의 자식은 받은 순서)
    QHash<qint64, int> byId;
    for (int i = 0; i < nodes.size(); ++i)
        byId.insert(nodes[i].id, i);
    QHash<int, QList<int>> children;
    QList<int> roots;
    for (int i = 0; i < nodes.size(); ++i) {
        const auto parent = byId.constFind(nodes[i].parent);
        if (parent == byId.cend() || *parent == i)
            roots << i;
        else
            children[*parent] << i;
    }
    QList<bool> visited(nodes.size(), false);
    auto walk = [&](int start) {
        QList<QPair<int, int>> stack{{start, 0}};
        while (!stack.isEmpty()) {
            const auto [index, depth] = stack.takeLast();
            if (visited[index])
                continue; // 부모가 서로를 가리키는 잘못된 계획
            visited[index] = true;
            const Node &node = nodes[index];
            result.steps << Step{node.id, depth, node.cells, stepKey(result.columns, node.cells)};
            const QList<int> kids = children.value(index);
            for (auto it = kids.crbegin(); it != kids.crend(); ++it)
                stack.append({*it, depth + 1});
        }
    };
    for (int root : std::as_const(roots))
        walk(root);
    for (int i = 0; i < nodes.size(); ++i) {
        if (!visited[i])
            walk(i);
    }
    return result;
}

Result compare(const QCborMap &leftPlan, const QCborMap &rightPlan)
{
    Result result;
    result.left = flatten(leftPlan);
    result.right = flatten(rightPlan);
    const QList<Step> &a = result.left.steps;
    const QList<Step> &b = result.right.steps;
    const qsizetype n = a.size();
    const qsizetype m = b.size();

    // 가장 긴 공통 부분열 (계획은 많아야 몇백 단계라 표로 충분하다. 아주 크면 차례대로 맞댄다)
    enum class Op { Match, Delete, Insert };
    QList<QPair<Op, QPair<int, int>>> ops;
    if (n * m <= 16'000'000) {
        QList<int> table((n + 1) * (m + 1), 0);
        auto at = [&table, m](qsizetype i, qsizetype j) -> int & { return table[i * (m + 1) + j]; };
        for (qsizetype i = n - 1; i >= 0; --i) {
            for (qsizetype j = m - 1; j >= 0; --j)
                at(i, j) = a[i].key == b[j].key ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
        }
        qsizetype i = 0;
        qsizetype j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a[i].key == b[j].key) {
                ops.append({Op::Match, {int(i), int(j)}});
                ++i;
                ++j;
            } else if (j >= m || (i < n && at(i + 1, j) >= at(i, j + 1))) {
                ops.append({Op::Delete, {int(i), -1}});
                ++i;
            } else {
                ops.append({Op::Insert, {-1, int(j)}});
                ++j;
            }
        }
    } else {
        for (qsizetype i = 0; i < std::max(n, m); ++i) {
            if (i < n && i < m && a[i].key == b[i].key)
                ops.append({Op::Match, {int(i), int(i)}});
            else {
                if (i < n)
                    ops.append({Op::Delete, {int(i), -1}});
                if (i < m)
                    ops.append({Op::Insert, {-1, int(i)}});
            }
        }
    }

    // 짝지은 단계의 값 견주기: 이름이 같은 컬럼끼리 (단계를 정하는 컬럼은 빼고). 깊이가 바뀌었으면 오퍼레이션 칸을 바뀐 것으로
    const QList<int> identity = identityColumns(result.left.columns);
    auto matched = [&](int i, int j) {
        Row row;
        row.left = i;
        row.right = j;
        for (int column = 0; column < result.left.columns.size(); ++column) {
            if (identity.contains(column))
                continue;
            const QString &name = result.left.columns.at(column);
            const int other = int(result.right.columns.indexOf(name));
            if (other < 0)
                continue;
            if (valuesDiffer(name, a[i].cells.value(column), b[j].cells.value(other))) {
                row.leftColumns << column;
                row.rightColumns << other;
            }
        }
        if (a[i].depth != b[j].depth) {
            row.leftColumns.prepend(result.left.operationColumn);
            row.rightColumns.prepend(result.right.operationColumn);
        }
        row.kind = row.leftColumns.isEmpty() ? Kind::Same : Kind::Changed;
        return row;
    };
    // 짝 사이에 남은 단계: 왼쪽·오른쪽을 한 줄씩 나란히 (바뀐 단계), 남는 쪽은 한쪽에만
    QList<int> removed;
    QList<int> added;
    auto flush = [&] {
        const qsizetype pairs = std::min(removed.size(), added.size());
        for (qsizetype k = 0; k < std::max(removed.size(), added.size()); ++k) {
            Row row;
            row.left = k < removed.size() ? removed[k] : -1;
            row.right = k < added.size() ? added[k] : -1;
            row.kind = k < pairs ? Kind::Replaced : (row.left >= 0 ? Kind::Removed : Kind::Added);
            result.rows << row;
        }
        removed.clear();
        added.clear();
    };
    for (const auto &[op, pair] : std::as_const(ops)) {
        switch (op) {
        case Op::Match:
            flush();
            result.rows << matched(pair.first, pair.second);
            break;
        case Op::Delete:
            removed << pair.first;
            break;
        case Op::Insert:
            added << pair.second;
            break;
        }
    }
    flush();

    for (const Row &row : std::as_const(result.rows)) {
        switch (row.kind) {
        case Kind::Same:
            ++result.same;
            break;
        case Kind::Changed:
            ++result.changed;
            break;
        case Kind::Replaced:
            ++result.replaced;
            break;
        case Kind::Removed:
            ++result.removed;
            break;
        case Kind::Added:
            ++result.added;
            break;
        }
    }

    // 계획 전체: 맨 위 단계의 값 (Oracle·PostgreSQL은 아래 단계를 합친 값), 실제 계획의 실행 시간
    if (!a.isEmpty() && !b.isEmpty()) {
        for (const QString &name : {QStringLiteral("Cost"), QStringLiteral("Buffers"), QStringLiteral("Reads"), QStringLiteral("A-Time (ms)"),
                                    QStringLiteral("Time (ms)")}) {
            const int x = int(result.left.columns.indexOf(name));
            const int y = int(result.right.columns.indexOf(name));
            if (x < 0 || y < 0)
                continue;
            const double l = number(a.first().cells.value(x));
            const double r = number(b.first().cells.value(y));
            if (!std::isnan(l) && !std::isnan(r))
                result.totals << Total{name, l, r};
        }
    }
    const QCborValue leftMs = leftPlan.value(QStringLiteral("executionMs"));
    const QCborValue rightMs = rightPlan.value(QStringLiteral("executionMs"));
    if ((leftMs.isDouble() || leftMs.isInteger()) && (rightMs.isDouble() || rightMs.isInteger()))
        result.totals << Total{QStringLiteral("executionMs"), leftMs.toDouble(), rightMs.toDouble()};
    return result;
}

QList<int> differenceStarts(const Result &result)
{
    QList<int> starts;
    bool inside = false;
    for (int i = 0; i < result.rows.size(); ++i) {
        const bool different = result.rows[i].kind != Kind::Same;
        if (different && !inside)
            starts << i;
        inside = different;
    }
    return starts;
}

} // namespace PlanDiff
