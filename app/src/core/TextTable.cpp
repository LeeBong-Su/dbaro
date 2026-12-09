#include "TextTable.h"

#include <QChar>

namespace {

int charWidth(char32_t c)
{
    if (c == 0)
        return 0;
    const QChar::Category category = QChar::category(c);
    if (category == QChar::Mark_NonSpacing || category == QChar::Mark_Enclosing || category == QChar::Other_Format)
        return 0;
    // 동아시아 넓은 글자 (Unicode East Asian Width W·F의 주요 구간)
    if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0x303E) || (c >= 0x3041 && c <= 0x33FF)
        || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xA000 && c <= 0xA4CF)
        || (c >= 0xA960 && c <= 0xA97F) || (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF)
        || (c >= 0xFE10 && c <= 0xFE19) || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60)
        || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) || (c >= 0x1F900 && c <= 0x1F9FF)
        || (c >= 0x20000 && c <= 0x3FFFD))
        return 2;
    return 1;
}

QString pad(const QString &text, int width, bool right)
{
    const QString fill(qMax(0, width - TextTable::displayWidth(text)), u' ');
    return right ? fill + text : text + fill;
}

// 탭을 4칸 탭 자리까지 공백으로
QString expandTabs(const QString &line)
{
    if (!line.contains(u'\t'))
        return line;
    QString out;
    int width = 0;
    for (const char32_t c : line.toUcs4()) {
        if (c == u'\t') {
            const int spaces = 4 - width % 4;
            out += QString(spaces, u' ');
            width += spaces;
        } else {
            out += QString::fromUcs4(&c, 1);
            width += charWidth(c);
        }
    }
    return out;
}

} // namespace

int TextTable::displayWidth(const QString &text)
{
    int width = 0;
    for (const char32_t c : text.toUcs4())
        width += charWidth(c);
    return width;
}

QString TextTable::fitCell(const QString &text, int maxWidth)
{
    QString flat = text;
    for (QChar &ch : flat) {
        if (ch == u'\n' || ch == u'\r' || ch == u'\t')
            ch = u' ';
    }
    if (maxWidth <= 0 || displayWidth(flat) <= maxWidth)
        return flat;
    QString out;
    int width = 0;
    for (const char32_t c : flat.toUcs4()) {
        const int w = charWidth(c);
        if (width + w > maxWidth - 1)
            break;
        out += QString::fromUcs4(&c, 1);
        width += w;
    }
    return out + QStringLiteral("…");
}

QStringList TextTable::cellLines(const QString &text, int maxWidth)
{
    QStringList lines = text.split(u'\n');
    while (lines.size() > 1 && lines.last().trimmed().isEmpty())
        lines.removeLast(); // 값 끝의 줄바꿈
    for (QString &line : lines) {
        if (line.endsWith(u'\r'))
            line.chop(1);
        line = fitCell(expandTabs(line), maxWidth);
    }
    return lines;
}

QString TextTable::render(const QStringList &headers, const QList<QStringList> &rows, const QList<bool> &rightAlign,
                          int maxCellWidth, bool showHeader)
{
    const int columns = int(headers.size());
    QList<QList<QStringList>> cells; // 행 → 칸 → 줄
    cells.reserve(rows.size());
    QList<int> widths(columns, 0);
    QStringList head;
    for (int c = 0; c < columns; ++c) {
        head << fitCell(headers[c], maxCellWidth);
        widths[c] = showHeader ? displayWidth(head[c]) : 1;
    }
    for (const QStringList &row : rows) {
        QList<QStringList> fitted;
        for (int c = 0; c < columns; ++c) {
            fitted << cellLines(c < row.size() ? row[c] : QString(), maxCellWidth);
            for (const QString &line : std::as_const(fitted.last()))
                widths[c] = qMax(widths[c], displayWidth(line));
        }
        cells.append(fitted);
    }

    QString border = QStringLiteral("+");
    for (int c = 0; c < columns; ++c)
        border += QString(widths[c] + 2, u'-') + u'+';
    border += u'\n';

    const auto line = [&](const QStringList &values, bool header) {
        QString text = QStringLiteral("|");
        for (int c = 0; c < columns; ++c) {
            const bool right = !header && c < rightAlign.size() && rightAlign[c];
            text += u' ' + pad(values[c], widths[c], right) + QStringLiteral(" |");
        }
        return text + u'\n';
    };
    // 여러 줄 값은 줄마다 표의 한 줄로. 다음 줄이 이어지는 칸은 끝에 +를 붙인다 (psql처럼)
    const auto row = [&](const QList<QStringList> &values) {
        qsizetype height = 1;
        for (const QStringList &lines : values)
            height = qMax(height, lines.size());
        QString text;
        for (qsizetype i = 0; i < height; ++i) {
            text += u'|';
            for (int c = 0; c < columns; ++c) {
                const QStringList &lines = values[c];
                const bool right = c < rightAlign.size() && rightAlign[c];
                text += u' ' + pad(i < lines.size() ? lines[i] : QString(), widths[c], right)
                        + (i + 1 < lines.size() ? QStringLiteral("+|") : QStringLiteral(" |"));
            }
            text += u'\n';
        }
        return text;
    };

    if (!showHeader) {
        if (cells.isEmpty())
            return {};
        QString out = border;
        for (const QList<QStringList> &values : std::as_const(cells))
            out += row(values);
        return out + border;
    }
    QString out = border + line(head, true) + border;
    for (const QList<QStringList> &values : std::as_const(cells))
        out += row(values);
    if (!cells.isEmpty())
        out += border;
    return out;
}
