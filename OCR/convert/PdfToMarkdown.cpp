#include "PdfToMarkdown.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QSizeF>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QVector>

#include "OcrOptions.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <tuple>

#if defined(_MSC_VER)
// MuPDF 头文件里的 setjmp / 未用参数告警与 /W4 冲突。
#pragma warning(push)
#pragma warning(disable : 4100 4611)
#endif
#include "mupdf/fitz.h"
#include "mupdf/pdf.h"
#include "PdfTableGrid.h"
#include "PdfOcrPage.h"
#if defined(_MSC_VER)
#pragma warning(pop)
// fz_try/fz_catch 基于 setjmp/longjmp。本文件在 try 块内只放 C 指针，
// 不构造需要析构的 C++ 对象，因此这里的长跳转是安全的。
#pragma warning(disable : 4611)
#endif

namespace Reader {
namespace {

// ---------------------------------------------------------------------------
// 数据模型
// ---------------------------------------------------------------------------

// 一段同样式的文字（粗体 / 斜体 / 等宽 / 上标）。
struct Run
{
    QString text;
    bool bold = false;
    bool italic = false;
    bool mono = false;
    bool superscript = false;
};

// 结构化文本里的一行。
struct Line
{
    QVector<Run> runs;
    float size = 0;
    float x0 = 0;
    float x1 = 0;
    float y0 = 0;
    float y1 = 0;
    bool listStart = false;
    bool numbered = false;
    int indentLevel = 0; // 列表缩进层级（0 = 顶层）
    QString listMarker;
    QString plainText; // 去掉列表符号后的文本
    // 行内链接目标（URI 或 "#page-N"）；整行落在链接注释矩形内时才有值。
    QString linkTarget;
};

struct Paragraph
{
    QVector<Line> lines;
    bool formula = false;
};

// 一行里按大间距切出来的一段（表格单元格候选）。
struct TableCellSegment
{
    QString text;
    float x0 = 0;
    float x1 = 0;
};

struct TableRowSegments
{
    float y0 = 0;
    float y1 = 0;
    float size = 0;
    QVector<TableCellSegment> cells;
};

// OCR 页的一行：结构化文本行 + 行内按大间距切出的单元格候选。
// 坐标都已从 OCR 位图空间换算回页面坐标。
struct OcrLine
{
    Line line;
    QVector<TableCellSegment> cells;
};

struct OcrPageModel
{
    QVector<OcrLine> lines;
    float width = 0;
    float height = 0;
};

// OCR 页的版面度量（都在页面坐标里）。
struct OcrMetrics
{
    float medianLineHeight = 0;
    float pitch = 0;
    float pageWidth = 0;
    float pageHeight = 0;
};

// OCR 表格行：由同一高度带上的若干 OCR 行合成。
struct OcrTableRow
{
    TableRowSegments row;
    QVector<int> lineIndices;
};

// OCR 几何表格：markdown 已生成，lineIndices 是在 OcrPageModel::lines 里的下标。
struct OcrTable
{
    QString markdown;
    QVector<int> lineIndices;
    float x0 = 0;
    float y0 = 0;
    float x1 = 0;
    float y1 = 0;
};

// 阅读顺序里的一个原子项：普通文本行或整张表格。
struct FlowItem
{
    bool table = false;
    int index = -1; // 文本行下标或 OcrTable 下标
    float x0 = 0;
    float y0 = 0;
    float x1 = 0;
    float y1 = 0;
};

QString charToQString(int c)
{
    if (c <= 0 || c > 0x10FFFF)
        return QString();

    char buf[8];
    const int n = fz_runetochar(buf, c);
    return QString::fromUtf8(buf, n);
}

bool isCjkChar(QChar ch)
{
    const ushort u = ch.unicode();

    return (u >= 0x1100 && u <= 0x11FF)     // 谚文字母
           || (u >= 0x2E80 && u <= 0x2EFF)  // CJK 部首补充
           || (u >= 0x3000 && u <= 0x303F)  // CJK 标点
           || (u >= 0x3040 && u <= 0x30FF)  // 假名
           || (u >= 0x3130 && u <= 0x318F)  // 谚文兼容字母
           || (u >= 0x3400 && u <= 0x4DBF)  // 扩展 A
           || (u >= 0x4E00 && u <= 0x9FFF)  // 基本区
           || (u >= 0xAC00 && u <= 0xD7AF)  // 谚文音节
           || (u >= 0xF900 && u <= 0xFAFF)  // 兼容汉字
           || (u >= 0xFF00 && u <= 0xFFEF); // 全角
}

bool isCjkText(const QString& text)
{
    return !text.isEmpty() && isCjkChar(text.at(0));
}

QString normalizeEdgeLine(const QString& text)
{
    QString result;
    result.reserve(text.size());

    bool pendingSpace = false;

    for (const QChar ch : text) {
        if (ch.isSpace()) {
            pendingSpace = !result.isEmpty();
            continue;
        }

        if (pendingSpace) {
            result.append(QLatin1Char(' '));
            pendingSpace = false;
        }

        // 页码这类数字每页都不同，归一成 # 才能识别为重复行。
        result.append(ch.isDigit() ? QLatin1Char('#') : ch);
    }

    result = result.trimmed();

    if (result.size() > 80)
        result.truncate(80);

    return result;
}

// ---------------------------------------------------------------------------
// Markdown 转义
// ---------------------------------------------------------------------------

QString escapeInline(const QString& text)
{
    QString out;
    out.reserve(text.size() + 8);

    for (const QChar ch : text) {
        switch (ch.unicode()) {
        // 对齐 QtNotePad 的 Markdown 转义集合：除常见的强调/链接字符外，
        // | 保护表格、$ 防止误触发 KaTeX、~ 防止删除线、{} 防止属性语法。
        case '\\':
        case '`':
        case '*':
        case '_':
        case '{':
        case '}':
        case '[':
        case ']':
        case '<':
        case '>':
        case '|':
        case '$':
        case '~':
            out.append(QLatin1Char('\\'));
            break;
        default:
            break;
        }
        out.append(ch);
    }

    return out;
}

// ---------------------------------------------------------------------------
// 文本清理（对齐 QtNotePad qtnp_pdf2md.py 的 cleanup_text / join_lines）
// ---------------------------------------------------------------------------

int leadingSpaceCount(const QString& text)
{
    int i = 0;
    while (i < text.size() && text.at(i).isSpace())
        ++i;
    return i;
}

int trailingSpaceCount(const QString& text)
{
    int i = static_cast<int>(text.size());
    while (i > 0 && text.at(i - 1).isSpace())
        --i;
    return text.size() - i;
}

// CJK 字符类，与 qtnp_pdf2md.py 的 CJK 常量一致（另含谚文音节）。
QString cjkCharacterClass()
{
    static const QString pattern = QStringLiteral(
        "\\x{1100}-\\x{11FF}\\x{2E80}-\\x{303F}\\x{3040}-\\x{30FF}"
        "\\x{3130}-\\x{318F}\\x{3400}-\\x{4DBF}\\x{4E00}-\\x{9FFF}"
        "\\x{AC00}-\\x{D7AF}\\x{F900}-\\x{FAFF}\\x{FF00}-\\x{FFEF}");
    return pattern;
}

// 折叠多余空格：2 个以上空白并成 1 个，去掉中日韩文字之间、中文标点前后
// 的多余空格。PDF 的字距调整常在这些位置留下空格，直接输出会显得松散。
QString cleanupText(const QString& text)
{
    if (text.isEmpty())
        return text;

    static const QString cjk = cjkCharacterClass();
    // 除了普通空格和制表符，也把不换行空格（U+00A0）当作可折叠空白；
    // 部分中文字体（例如微软雅黑子集）提取出来的空格就是 NBSP。
    static const QRegularExpression multiSpace(QStringLiteral("[ \\t\\x{00A0}]{2,}"));
    static const QRegularExpression cjkSpace(
        QStringLiteral("(?<=[%1])[ \\t\\x{00A0}]+(?=[%1])").arg(cjk));
    static const QRegularExpression spaceBeforePunctuation(
        QStringLiteral("[ \\t\\x{00A0}]+(?=[，。；：！？、）】》」』〉〕｝”’·…—])"));
    static const QRegularExpression spaceAfterOpening(
        QStringLiteral("(?<=[（【《「『〈〔｛“‘])[ \\t\\x{00A0}]+"));

    QString result = text;
    result.replace(multiSpace, QStringLiteral(" "));
    result.replace(cjkSpace, QString());
    result.replace(spaceBeforePunctuation, QString());
    result.replace(spaceAfterOpening, QString());
    return result.trimmed();
}

// 行内代码片段：围栏比正文里最长的反引号串多一个，首尾是反引号时补空格。
QString codeSpan(const QString& text)
{
    int longest = 0;
    int run = 0;
    for (const QChar ch : text) {
        if (ch == QLatin1Char('`')) {
            ++run;
            longest = std::max(longest, run);
        } else {
            run = 0;
        }
    }

    const QString fence(longest + 1, QLatin1Char('`'));
    if (text.startsWith(QLatin1Char('`')) || text.endsWith(QLatin1Char('`')))
        return fence + QLatin1Char(' ') + text + QLatin1Char(' ') + fence;
    return fence + text + fence;
}

// 按 PDF 断行规则拼接多行：行尾连字符（后接小写字母）合并断词，中日韩直接
// 相接，西文补空格。
QString joinLineText(const QStringList& lines, bool reference = false)
{
    QString out;
    const auto isCjk = [reference](QChar ch) {
        if (!reference)
            return isCjkChar(ch);
        const auto value = ch.unicode();
        return (value >= 0x2F00 && value <= 0x2FFF) ||
               (isCjkChar(ch) && (value < 0xAC00 || value > 0xD7AF));
    };

    for (const QString& raw : lines) {
        const QString piece = raw.trimmed();
        if (piece.isEmpty())
            continue;

        if (out.isEmpty()) {
            out = piece;
            continue;
        }

        const QChar previous = out.at(out.size() - 1);
        const QChar next = piece.at(0);
        const bool lowerNext = next >= QLatin1Char('a') && next <= QLatin1Char('z');

        if (previous == QLatin1Char('-') && lowerNext) {
            out.chop(1);
            out += piece;
        } else if (isCjk(previous) || isCjk(next)) {
            out += piece;
        } else {
            out += QLatin1Char(' ') + piece;
        }
    }

    return out;
}

// 把整行文字包成 Markdown 链接，保留行首/行尾空白；URL 里的空格转义成 %20。
QString applyLinkMarkup(const QString& text, const QString& target)
{
    const QString body = text.trimmed();
    if (body.isEmpty() || target.isEmpty())
        return text;

    QString url = target;
    url.replace(QLatin1Char(' '), QStringLiteral("%20"));

    const int lead = leadingSpaceCount(text);
    const int trail = trailingSpaceCount(text);
    return text.left(lead) + QLatin1Char('[') + body + QStringLiteral("](") + url +
           QLatin1Char(')') + text.right(trail);
}

// 段落 / 标题开头的字符如果会被当成 Markdown 语法，就转义掉。
// 与 qtnp_pdf2md.py 的 guard_block_start 一致。
QString guardBlockStart(const QString& text)
{
    if (text.isEmpty())
        return text;

    static const QRegularExpression horizontalRule(
        QStringLiteral("^\\s*(?:-{3,}|\\*{3,}|_{3,})\\s*$"));
    if (horizontalRule.match(text).hasMatch())
        return QLatin1Char('\\') + text.trimmed();

    static const QRegularExpression atxOrBullet(QStringLiteral("^(\\s*)(#{1,6}|[-+])(\\s)"));
    QRegularExpressionMatch match = atxOrBullet.match(text);
    if (match.hasMatch()) {
        return match.captured(1) + QLatin1Char('\\') + match.captured(2) + match.captured(3) +
               text.mid(match.capturedLength());
    }

    static const QRegularExpression ordered(QStringLiteral("^(\\s*)(\\d+)([.)])(\\s)"));
    match = ordered.match(text);
    if (match.hasMatch()) {
        return match.captured(1) + match.captured(2) + QLatin1Char('\\') + match.captured(3) +
               match.captured(4) + text.mid(match.capturedLength());
    }

    return text;
}

// ---------------------------------------------------------------------------
// 行与段落
// ---------------------------------------------------------------------------

struct FontStyle
{
    bool bold = false;
    bool italic = false;
    bool mono = false;
};

using FontStyleCache = QHash<const fz_font*, FontStyle>;

// 与 qtnp_pdf2md.py 的 BOLD_RE / ITALIC_RE / MONO_RE 对齐。
QRegularExpression styleNamePattern(const char* pattern)
{
    return QRegularExpression(QString::fromLatin1(pattern), QRegularExpression::CaseInsensitiveOption);
}

FontStyle fontStyleOf(fz_context* ctx, fz_font* font, FontStyleCache& cache, bool reference = false)
{
    if (!font)
        return FontStyle();

    const auto cached = cache.constFind(font);
    if (cached != cache.constEnd())
        return cached.value();

    FontStyle style;

    if (const fz_font_flags_t* flags = fz_font_flags(font)) {
        style.bold = flags->is_bold || (!reference && flags->fake_bold);
        style.italic = flags->is_italic || (!reference && flags->fake_italic);
    }
    style.mono = fz_font_is_monospaced(ctx, font) != 0;

    // 有些 PDF（尤其是 HTML 渲染生成的）只改了字体的样式名，
    // is_bold / is_italic 标记并不可靠，这里再看一眼字体名。
    QString name = QString::fromUtf8(fz_font_name(ctx, font)).toLower();
    if (reference && name.indexOf(QLatin1Char('+')) == 6)
        name.remove(0, 7);

    static const QRegularExpression boldName(styleNamePattern(
        "bold|demi|semib|black|heavy|ultra|[-_]bd\\b"));
    static const QRegularExpression italicName(styleNamePattern("italic|oblique|[-_]it\\b"));
    static const QRegularExpression monoName(styleNamePattern(
        "courier|mono|consolas|menlo|inconsolata|source\\s*code|dejavu\\s*sans\\s*mono|code"));

    if (boldName.match(name).hasMatch())
        style.bold = true;
    if (italicName.match(name).hasMatch())
        style.italic = true;
    if (!style.mono && monoName.match(name).hasMatch())
        style.mono = true;

    cache.insert(font, style);
    return style;
}

void appendRun(QVector<Run>& runs, const Run& run)
{
    if (run.text.isEmpty())
        return;

    if (!runs.isEmpty() && runs.last().bold == run.bold && runs.last().italic == run.italic &&
        runs.last().mono == run.mono && runs.last().superscript == run.superscript) {
        runs.last().text += run.text;
        return;
    }

    runs.append(run);
}

void trimRuns(QVector<Run>& runs)
{
    while (!runs.isEmpty()) {
        Run& first = runs.first();
        const int spaces = leadingSpaceCount(first.text);
        if (spaces == 0)
            break;
        first.text.remove(0, spaces);
        if (first.text.isEmpty())
            runs.removeFirst();
    }

    while (!runs.isEmpty()) {
        Run& last = runs.last();
        const int spaces = trailingSpaceCount(last.text);
        if (spaces == 0)
            break;
        last.text.chop(spaces);
        if (last.text.isEmpty())
            runs.removeLast();
    }
}

bool isPunctuationChar(QChar ch)
{
    static const QString punctuation = QStringLiteral(
        "。，、；：！？…—·．,.;:!?()（）[]{}\"'“”‘’《》〈〉「」『』");
    return punctuation.contains(ch);
}

// 是否只有标点（用于把 OCR 单独识别出来的「。」等并入上一行）。
bool isPunctuationOnly(const QString& text)
{
    bool sawChar = false;
    for (const QChar ch : text) {
        if (ch.isSpace())
            continue;
        if (!isPunctuationChar(ch))
            return false;
        sawChar = true;
    }
    return sawChar;
}

QString plainTextOf(const QVector<Run>& runs)
{
    QString text;
    for (const Run& run : runs)
        text += run.text;
    return text;
}

QString renderRuns(const QVector<Run>& runs)
{
    QString out;

    for (const Run& run : runs) {
        const int leading = leadingSpaceCount(run.text);
        const int trailing = trailingSpaceCount(run.text);
        const int coreLength = static_cast<int>(run.text.size()) - leading - trailing;

        out += run.text.left(leading);

        if (coreLength <= 0) {
            out += run.text.mid(leading);
            continue;
        }

        const QString core = run.text.mid(leading, coreLength);

        if (run.mono) {
            // 代码片段按原文输出，不转义（内容在代码围栏里是字面量）。
            out += codeSpan(core);
        } else {
            QString piece = escapeInline(core);
            if (run.bold)
                piece = QStringLiteral("**") + piece + QStringLiteral("**");
            if (run.italic)
                piece = QLatin1Char('*') + piece + QLatin1Char('*');
            if (run.superscript)
                piece = QStringLiteral("<sup>") + piece + QStringLiteral("</sup>");
            out += piece;
        }

        out += run.text.mid(leading + coreLength);
    }

    return out;
}

// 去掉行首的列表符号（项目符号或编号），返回是否为列表项。
bool detectListMarker(QString& text, QString* marker, bool* numbered)
{
    // 「¢」是 Tesseract 识别项目符号「•」时的常见结果。
    static const QString bulletChars = QStringLiteral("•·▪▫◦‣∙●○■□◆◇❖➢➤➣¢");

    int i = 0;
    while (i < text.size() && text.at(i).isSpace())
        ++i;

    if (i >= text.size())
        return false;

    const QChar first = text.at(i);

    auto skipSeparator = [&text](int end) {
        while (end < text.size() && text.at(end).isSpace())
            ++end;
        return end;
    };

    // 项目符号后必须有空白（与 qtnp_pdf2md.py 的 BULLET_RE 一致）。
    // U+F0B7 / U+F0A7：Word/WPS 用 Symbol 字体画的项目符号。
    const bool dashBullet = first == QLatin1Char('-') || first == QChar(0x2013) ||
                            first == QChar(0x2014) || first == QChar(0x2212);
    if ((bulletChars.contains(first) || first.unicode() == 0xF0B7 ||
         first.unicode() == 0xF0A7 || dashBullet) &&
        i + 1 < text.size() && text.at(i + 1).isSpace()) {
        const int end = skipSeparator(i + 1);
        text.remove(0, end);
        *marker = QStringLiteral("-");
        *numbered = false;
        return true;
    }

    // 1. / 1) / 1、
    int j = i;
    while (j < text.size() && text.at(j).isDigit())
        ++j;

    if (j > i && j < text.size() &&
        (text.at(j) == QLatin1Char('.') || text.at(j) == QLatin1Char(')') ||
         text.at(j) == QChar(0x3001)) &&
        j + 1 < text.size() && text.at(j + 1).isSpace()) {
        int end = skipSeparator(j + 1);
        // 「3. 11 给出了…」「3. 5 术语」这类是章节号，不是有序列表。
        if (end < text.size() && text.at(end).isDigit())
            return false;
        const QString number = text.mid(i, j - i);
        text.remove(0, end);
        // Python 侧用 int() 归一化，去掉前导零。
        *marker = QString::number(number.toInt()) + QLatin1Char('.');
        *numbered = true;
        return true;
    }

    // A. / A)
    if (first.isLetter() && first.unicode() < 0x80 && i + 2 < text.size() &&
        (text.at(i + 1) == QLatin1Char('.') || text.at(i + 1) == QLatin1Char(')')) &&
        text.at(i + 2).isSpace()) {
        const int end = skipSeparator(i + 2);
        const QString markerText = text.mid(i, 2);
        text.remove(0, end);
        *marker = markerText;
        *numbered = true;
        return true;
    }

    // 一、/ 十一.
    static const QString cnNumerals =
        QStringLiteral("一二三四五六七八九十百");
    int k = i;
    while (k < text.size() && k - i < 4 && cnNumerals.contains(text.at(k)))
        ++k;
    if (k > i && k < text.size() &&
        (text.at(k) == QChar(0x3001) || text.at(k) == QLatin1Char('.') ||
         text.at(k) == QLatin1Char(')')) &&
        k + 1 < text.size() && text.at(k + 1).isSpace()) {
        const int end = skipSeparator(k + 1);
        const QString markerText = text.mid(i, k - i + 1);
        text.remove(0, end);
        *marker = markerText;
        *numbered = true;
        return true;
    }

    return false;
}

// 把一行结构化文本转成 Line。返回 false 表示空行。
// cells 非空时，同时按字符 quad 的大间距把这一行切成单元格候选；
// cellGapMin 是切分阈值下限（与字号取大），单位与调用方坐标空间一致。
bool buildLine(fz_context* ctx, const fz_stext_line* line, FontStyleCache& cache, Line* out,
               QVector<TableCellSegment>* cells = nullptr, float cellGapMin = 0.0f,
               bool detectMono = true)
{
    QVector<Run> runs;
    Run current;
    float maxSize = 0;

    // 上标判定与 PyMuPDF 的 detect_super_script 一致：水平左到右的行里，
    // 字符原点明显高于行首字符原点即视为上标。
    const bool horizontal = line->wmode == 0 && std::abs(line->dir.x - 1.0f) < 0.01f &&
                            std::abs(line->dir.y) < 0.01f;
    const fz_point baselineOrigin =
        line->first_char ? line->first_char->origin : fz_make_point(0, 0);

    // 填充加描边（Tr 2）= 合成粗体（SimSun 没有真粗体时 Word/WPS 就是这样画的）。
    for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
        const QString text = charToQString(ch->c);
        if (text.isEmpty())
            continue;

        const FontStyle style = fontStyleOf(ctx, ch->font, cache);
        // OCR 的输出字体是 Tesseract 的无字形字体（等宽），不能当成代码片段。
        const bool mono = detectMono && style.mono;
        const bool bold = !mono && ((ch->flags & FZ_STEXT_BOLD) != 0 ||
                                    (ch->flags & FZ_STEXT_STROKED) != 0 || style.bold);
        const bool italic = !mono && style.italic;
        const bool superscript =
            horizontal && ch->origin.y < baselineOrigin.y - ch->size * 0.1f;

        maxSize = std::max(maxSize, ch->size);

        if (current.text.isEmpty() || (current.bold == bold && current.italic == italic &&
                                       current.mono == mono &&
                                       current.superscript == superscript)) {
            // 合并同样式字符。
            if (current.text.isEmpty()) {
                current.bold = bold;
                current.italic = italic;
                current.mono = mono;
                current.superscript = superscript;
            }
            current.text += text;
            continue;
        }

        appendRun(runs, current);
        current = Run{text, bold, italic, mono, superscript};
    }

    appendRun(runs, current);
    trimRuns(runs);

    if (runs.isEmpty())
        return false;

    out->runs = runs;
    out->size = maxSize;
    out->x0 = line->bbox.x0;
    out->x1 = line->bbox.x1;
    out->y0 = line->bbox.y0;
    out->y1 = line->bbox.y1;
    out->plainText = plainTextOf(runs);

    if (cells) {
        // 与正文词间距相比，表格列之间的间距大得多；只有超过阈值才切单元格。
        const float gapThreshold = std::max(2.0f * maxSize, cellGapMin);
        cells->clear();

        TableCellSegment cell;
        bool hasChar = false;
        float lastX1 = 0;

        for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
            const QString text = charToQString(ch->c);
            if (text.isEmpty())
                continue;

            const float chX0 = std::min(ch->quad.ul.x, ch->quad.ll.x);
            const float chX1 = std::max(ch->quad.ur.x, ch->quad.lr.x);

            if (hasChar && chX0 - lastX1 > gapThreshold && !cell.text.trimmed().isEmpty()) {
                cell.text = cell.text.trimmed();
                cells->append(cell);
                cell = TableCellSegment();
            }

            if (!hasChar || cell.text.isEmpty()) {
                cell.x0 = chX0;
                cell.x1 = chX1;
            } else {
                cell.x0 = std::min(cell.x0, chX0);
                cell.x1 = std::max(cell.x1, chX1);
            }
            cell.text += text;
            lastX1 = chX1;
            hasChar = true;
        }

        if (hasChar) {
            cell.text = cell.text.trimmed();
            cells->append(cell);
        }
    }

    QString marker;
    bool numbered = false;

    QString stripped = out->plainText;
    if (detectListMarker(stripped, &marker, &numbered)) {
        // 从 runs 里移除与标记等长的前缀。
        int remaining = static_cast<int>(out->plainText.size() - stripped.size());
        while (remaining > 0 && !out->runs.isEmpty()) {
            Run& first = out->runs.first();
            const int take = std::min(remaining, static_cast<int>(first.text.size()));
            first.text.remove(0, take);
            remaining -= take;
            if (first.text.isEmpty())
                out->runs.removeFirst();
        }
        trimRuns(out->runs);
        out->plainText = plainTextOf(out->runs);
        out->listStart = true;
        out->numbered = numbered;
        out->listMarker = marker;
    }

    return !out->plainText.isEmpty();
}

void mergeLineIntoParagraph(QVector<Run>& target, const Line& line)
{
    const QString lastText = target.isEmpty() ? QString() : target.last().text;
    const QString nextText = line.runs.isEmpty() ? QString() : line.runs.first().text;

    bool separator = true;

    if (lastText.endsWith(QChar(0x00AD))) {
        // 软连字符（PDF 断词），直接拼接。
        target.last().text.chop(1);
        separator = false;
    } else if (isCjkText(lastText.right(1)) && isCjkText(nextText)) {
        separator = false;
    } else if (lastText.endsWith(QLatin1Char(' ')) || nextText.startsWith(QLatin1Char(' '))) {
        separator = false;
    }

    // 标点前不留空格（例如并入的「。」前面是 ASCII 冒号时）。
    if (separator && !nextText.isEmpty() && isPunctuationChar(nextText.at(0)))
        separator = false;

    if (separator) {
        Run space;
        space.text = QStringLiteral(" ");
        if (!target.isEmpty()) {
            space.bold = target.last().bold;
            space.italic = target.last().italic;
        }
        appendRun(target, space);
    }

    for (const Run& run : line.runs)
        appendRun(target, run);
}

// ---------------------------------------------------------------------------
// OCR 辅助
// ---------------------------------------------------------------------------

#ifdef PDFER_HAVE_MUPDF_OCR
QString normalizedOcrLanguage(const QString& language, QString* error)
{
    if (language.trimmed().isEmpty())
        return QStringLiteral("eng");

    QStringList languages = language.split(QLatin1Char('+'));
    static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9_-]+(?:/[A-Za-z0-9_-]+)*$"));
    for (QString& name : languages) {
        name = name.trimmed();
        if (!valid.match(name).hasMatch()) {
            *error = QCoreApplication::translate("PdfToMarkdown", "OCR 语言配置无效：%1").arg(language);
            return {};
        }
    }
    return languages.join(QLatin1Char('+'));
}

bool tessdataCoversLanguages(const QString& dir, const QString& language, QString* missing)
{
    const QStringList languages = language.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    for (const QString& rawLanguage : languages) {
        const QString name = rawLanguage.trimmed();
        if (name.isEmpty())
            continue;
        const QFileInfo model(QDir(dir).filePath(name + QStringLiteral(".traineddata")));
        if (!model.isFile() || !model.isReadable()) {
            if (missing)
                *missing = name;
            return false;
        }
    }
    return true;
}

QStringList tessdataCandidates()
{
    QStringList dirs;

    const QString envDir = qEnvironmentVariable("PDFER_TESSDATA");
    if (!envDir.isEmpty())
        dirs << envDir;

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        dirs << appDir + QStringLiteral("/tessdata");
#ifdef Q_OS_MACOS
        dirs << appDir + QStringLiteral("/../Resources/tessdata");
        dirs << appDir + QStringLiteral("/PDFer.app/Contents/Resources/tessdata");
#endif
        dirs << appDir + QStringLiteral("/../share/pdfer/tessdata");
    }

#ifdef PDFER_DEFAULT_TESSDATA_DIR
    dirs << QString::fromUtf8(PDFER_DEFAULT_TESSDATA_DIR);
#endif

    const QStringList generic =
        QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    for (const QString& base : generic)
        dirs << base + QStringLiteral("/tessdata");

    dirs << QStringLiteral("/usr/share/tesseract-ocr/5/tessdata")
         << QStringLiteral("/usr/share/tesseract-ocr/4.00/tessdata")
         << QStringLiteral("/usr/share/tesseract-ocr/tessdata")
         << QStringLiteral("/usr/share/tessdata");
    return dirs;
}

// 返回可用的 tessdata 目录；失败时 error 给出中文说明。
QString resolveTessdataDir(const OcrOptions& ocr, QString* error)
{
    const QString& language = ocr.language;

    if (!ocr.tessdataPath.trimmed().isEmpty()) {
        QString missing;
        if (tessdataCoversLanguages(ocr.tessdataPath.trimmed(), language, &missing)) {
            return QDir(ocr.tessdataPath.trimmed()).absolutePath();
        }
        *error = QCoreApplication::translate("PdfToMarkdown", "指定的 tessdata 目录缺少 %1.traineddata：%2")
                     .arg(missing, ocr.tessdataPath);
        return {};
    }

    for (const QString& dir : tessdataCandidates()) {
        if (dir.isEmpty() || !QFileInfo(dir).isDir())
            continue;
        if (tessdataCoversLanguages(dir, language, nullptr))
            return QDir(dir).absolutePath();
    }

    *error = QCoreApplication::translate("PdfToMarkdown", "未找到 Tesseract 语言数据（需要 %1 对应的 .traineddata 文件）。\n"
                            "请安装 tesseract 语言包，或设置环境变量 PDFER_TESSDATA 指向 tessdata 目录。")
                 .arg(language);
    return {};
}
#endif

// ---------------------------------------------------------------------------
// 表格与公式（MuPDF stext 结构）
// ---------------------------------------------------------------------------

// 递归收集结构块里的文字（表格单元格、嵌套 DIV 都适用）。
void collectStructText(fz_context* ctx, const fz_stext_block* block, QString* out)
{
    for (; block; block = block->next) {
        if (block->type == FZ_STEXT_BLOCK_STRUCT) {
            if (block->u.s.down)
                collectStructText(ctx, block->u.s.down->first_block, out);
            continue;
        }
        if (block->type != FZ_STEXT_BLOCK_TEXT)
            continue;

        for (const fz_stext_line* line = block->u.t.first_line; line; line = line->next) {
            QString text;
            for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next)
                text += charToQString(ch->c);
            text = text.trimmed();
            if (text.isEmpty())
                continue;
            if (!out->isEmpty() && !isCjkText(out->right(1)) && !isCjkText(text.at(0)))
                out->append(QLatin1Char(' '));
            out->append(text);
        }
    }
}

bool isFillerText(const QString& text);

// 单元格是否是数字（允许货币符号、正负号、千分位、小数点和百分号）。
bool isNumericCell(const QString& text)
{
    const QString value = text.simplified();
    if (value.isEmpty())
        return false;

    static const QString currency = QStringLiteral("¥￥$€£");
    int i = 0;
    if (currency.contains(value.at(0)))
        ++i;
    if (i < value.size() &&
        (value.at(i) == QLatin1Char('+') || value.at(i) == QLatin1Char('-') ||
         value.at(i) == QChar(0x2212)))
        ++i;

    bool sawDigit = false;
    for (; i < value.size(); ++i) {
        const QChar ch = value.at(i);
        if (ch.isDigit()) {
            sawDigit = true;
            continue;
        }
        if (ch == QLatin1Char('.') || ch == QLatin1Char(',') || ch == QLatin1Char('%') ||
            ch.isSpace())
            continue;
        return false;
    }
    return sawDigit;
}

// 按列内容推断 GFM 对齐标记：正文（表头之外的行）里至少一半非空单元格是数字，
// 该列右对齐；否则保持默认。表头不参与推断。
QStringList columnAlignments(const QVector<QStringList>& rows, int columns)
{
    QStringList markers;
    markers.reserve(columns);

    for (int column = 0; column < columns; ++column) {
        int nonEmpty = 0;
        int numeric = 0;

        for (int row = 1; row < rows.size(); ++row) {
            if (column >= rows.at(row).size())
                continue;
            const QString text = rows.at(row).at(column).trimmed();
            if (text.isEmpty() || isFillerText(text))
                continue;
            ++nonEmpty;
            if (isNumericCell(text))
                ++numeric;
        }

        markers.append(nonEmpty > 0 && numeric * 2 >= nonEmpty ? QStringLiteral("---:")
                                                               : QStringLiteral("---"));
    }

    return markers;
}

// 只有项目符号/私用区字形（Word/WPS 的 Symbol 项目符号）的单元格按空处理。
bool isFillerText(const QString& text)
{
    static const QString bulletChars = QStringLiteral("•·▪▫◦‣∙●○■□◆◇❖➢➤➣¢");

    bool sawChar = false;
    for (const QChar ch : text) {
        if (ch.isSpace())
            continue;
        const ushort u = ch.unicode();
        if ((u >= 0xE000 && u <= 0xF8FF) || bulletChars.contains(ch)) {
            sawChar = true;
            continue;
        }
        return false;
    }
    return sawChar;
}

// 把 MuPDF 的表格结构（TABLE → TR → TD）转成 GFM 表格。
QString tableToMarkdown(fz_context* ctx, const fz_stext_struct* table)
{
    QVector<QStringList> rows;

    for (const fz_stext_block* rowBlock = table->first_block; rowBlock;
         rowBlock = rowBlock->next) {
        if (rowBlock->type != FZ_STEXT_BLOCK_STRUCT || !rowBlock->u.s.down ||
            rowBlock->u.s.down->standard != FZ_STRUCTURE_TR) {
            continue;
        }

        QStringList cells;
        for (const fz_stext_block* cellBlock = rowBlock->u.s.down->first_block; cellBlock;
             cellBlock = cellBlock->next) {
            if (cellBlock->type != FZ_STEXT_BLOCK_STRUCT || !cellBlock->u.s.down ||
                cellBlock->u.s.down->standard != FZ_STRUCTURE_TD) {
                continue;
            }
            QString text;
            collectStructText(ctx, cellBlock->u.s.down->first_block, &text);
            // 先保留原始文本，输出时再转义；否则列对齐推断会被反斜杠干扰。
            cells.append(cleanupText(text));
        }

        if (!cells.isEmpty())
            rows.append(cells);
    }

    if (rows.size() < 2)
        return QString();

    int columns = 0;
    int emptyCells = 0;
    QVector<QList<bool>> isEmpty;
    for (const QStringList& row : rows) {
        columns = std::max(columns, static_cast<int>(row.size()));
        QList<bool> rowEmpty;
        for (const QString& cell : row) {
            const bool empty = cell.trimmed().isEmpty() || isFillerText(cell);
            rowEmpty.append(empty);
            if (empty)
                ++emptyCells;
        }
        isEmpty.append(rowEmpty);
    }
    if (columns < 2)
        return QString();

    // 有一整列都是空的（典型情况是把带项目符号的列表误判成表格），或者空单元格
    // 超过一半时，宁可退回普通段落，也不要生成一张空表。
    for (int column = 0; column < columns; ++column) {
        bool allEmpty = true;
        for (int row = 0; row < rows.size(); ++row) {
            if (column < isEmpty.at(row).size() && !isEmpty.at(row).at(column)) {
                allEmpty = false;
                break;
            }
        }
        if (allEmpty)
            return QString();
    }
    if (emptyCells * 2 > rows.size() * columns)
        return QString();

    QString markdown;
    auto appendRow = [&markdown, columns](const QStringList& row) {
        QStringList padded = row;
        while (padded.size() < columns)
            padded.append(QString());
        for (QString& cell : padded) {
            cell = escapeInline(cell.trimmed());
            cell.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
        }
        markdown += QStringLiteral("| ") + padded.join(QStringLiteral(" | ")) +
                    QStringLiteral(" |\n");
    };

    appendRow(rows.constFirst());
    const QStringList separator = columnAlignments(rows, columns);
    markdown += QStringLiteral("| ") + separator.join(QStringLiteral(" | ")) +
                QStringLiteral(" |\n");
    for (int i = 1; i < rows.size(); ++i)
        appendRow(rows.at(i));

    return markdown;
}

// 表格识别兜底：MuPDF 的 table hunt 对部分排版（例如 Word/WPS 生成的密集表格）
// 不生效，这里按「一行内的大间距切出单元格 + 多行对齐 + 附近有表格线」识别。
// OCR 页没有矢量线，用 TableDetectOptions 放宽表格线要求并收紧几何约束。
// 表格识别参数。文字层保持原有行为；OCR 页没有矢量线，改用更严格的几何约束。
struct TableDetectOptions
{
    bool requireVectors = true;
    float alignmentScale = 3.0f;
    float alignmentMin = 12.0f;
    float vGapScale = 2.5f;
    float vGapMin = 12.0f;
    int minRows = 2;
    int maxCellChars = 0;    // 0 = 不限制；OCR 用 40 字限制图注/正文误判
    float minWidthRatio = 0.0f;
    float pageWidth = 0.0f;
    float minCellGap = 0.0f; // >0 时要求每行内部单元格之间至少留出这么大的空隙
    bool requireNumericForTwoRows = false;
};

// 把从 start 开始的一组对齐行转成 GFM 表格；不满足条件返回空字符串。
QString detectTableAt(const QVector<TableRowSegments>& rows, const QVector<fz_rect>& vectors,
                      int start, int* end, const TableDetectOptions& options = TableDetectOptions())
{
    if (start >= rows.size())
        return QString();

    const int columns = rows.at(start).cells.size();
    if (columns < 2 || rows.at(start).size <= 0)
        return QString();

    int last = start + 1;
    while (last < rows.size()) {
        const TableRowSegments& row = rows.at(last);
        const TableRowSegments& previous = rows.at(last - 1);
        if (row.cells.size() != columns)
            break;
        if (row.y0 - previous.y1 > std::max(previous.size * options.vGapScale, options.vGapMin))
            break;
        ++last;
    }
    if (last - start < options.minRows)
        return QString();

    // 各行的同一列必须水平对齐。
    const float tolerance =
        std::max(rows.at(start).size * options.alignmentScale, options.alignmentMin);
    for (int column = 0; column < columns; ++column) {
        float minX = std::numeric_limits<float>::max();
        float maxX = -std::numeric_limits<float>::max();
        for (int row = start; row < last; ++row) {
            minX = std::min(minX, rows.at(row).cells.at(column).x0);
            maxX = std::max(maxX, rows.at(row).cells.at(column).x0);
        }
        if (maxX - minX > tolerance)
            return QString();
    }

    // OCR 页没有矢量线：改要求行内单元格之间的空隙足够大，避免把正文碎片当单元格。
    if (options.minCellGap > 0) {
        for (int row = start; row < last; ++row) {
            const QVector<TableCellSegment>& cells = rows.at(row).cells;
            for (int column = 0; column + 1 < cells.size(); ++column) {
                if (cells.at(column + 1).x0 - cells.at(column).x1 < options.minCellGap)
                    return QString();
            }
        }
    }

    fz_rect bounds = fz_empty_rect;
    for (int row = start; row < last; ++row) {
        bounds.x0 = row == start ? rows.at(row).cells.constFirst().x0
                                 : std::min(bounds.x0, rows.at(row).cells.constFirst().x0);
        bounds.x1 = row == start ? rows.at(row).cells.constLast().x1
                                 : std::max(bounds.x1, rows.at(row).cells.constLast().x1);
        bounds.y0 = row == start ? rows.at(row).y0 : std::min(bounds.y0, rows.at(row).y0);
        bounds.y1 = row == start ? rows.at(row).y1 : std::max(bounds.y1, rows.at(row).y1);
    }

    if (options.pageWidth > 0 && options.minWidthRatio > 0 &&
        bounds.x1 - bounds.x0 < options.pageWidth * options.minWidthRatio)
        return QString();

    // 附近必须有表格线（至少两条矢量），否则容易把双栏排版误判成表格。
    if (options.requireVectors) {
        int lineHits = 0;
        for (const fz_rect& vector : vectors) {
            if (!fz_is_empty_rect(fz_intersect_rect(vector, bounds)))
                ++lineHits;
        }
        if (lineHits < 2)
            return QString();
    }

    QVector<QStringList> rawRows;
    int emptyCells = 0;
    int nonEmptyCells = 0;
    bool sawNumeric = false;

    for (int row = start; row < last; ++row) {
        QStringList cells;
        for (const TableCellSegment& cell : rows.at(row).cells) {
            const QString text = cleanupText(cell.text);
            if (text.isEmpty()) {
                ++emptyCells;
            } else {
                ++nonEmptyCells;
                if (isNumericCell(text))
                    sawNumeric = true;
                if (options.maxCellChars > 0 &&
                    static_cast<int>(text.size()) > options.maxCellChars) {
                    return QString();
                }
            }
            cells.append(text);
        }
        rawRows.append(cells);
    }

    if (emptyCells * 2 > (last - start) * columns)
        return QString();
    if (options.requireNumericForTwoRows && nonEmptyCells > 0 && !sawNumeric &&
        last - start < 3)
        return QString();

    QStringList markdownRows;
    for (const QStringList& raw : rawRows) {
        QStringList cells;
        for (const QString& text : raw) {
            QString escaped = escapeInline(text);
            escaped.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
            cells.append(escaped);
        }
        markdownRows.append(QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) +
                            QStringLiteral(" |"));
    }

    const QStringList separator = columnAlignments(rawRows, columns);

    QString markdown = markdownRows.constFirst() + QLatin1Char('\n') +
                       QStringLiteral("| ") + separator.join(QStringLiteral(" | ")) +
                       QStringLiteral(" |") + QLatin1Char('\n');
    for (int i = 1; i < markdownRows.size(); ++i)
        markdown += markdownRows.at(i) + QLatin1Char('\n');

    *end = last;
    return markdown;
}

// ---------------------------------------------------------------------------
// OCR 版面分析（表格 / 阅读顺序 / 分段 / 公式）
// ---------------------------------------------------------------------------

float medianValue(QVector<float> values)
{
    if (values.isEmpty())
        return 0;

    std::sort(values.begin(), values.end());
    const int middle = static_cast<int>(values.size()) / 2;
    if (values.size() % 2 == 0)
        return (values.at(middle - 1) + values.at(middle)) * 0.5f;
    return values.at(middle);
}

float percentileValue(QVector<float> values, float fraction)
{
    if (values.isEmpty())
        return 0;

    std::sort(values.begin(), values.end());
    const int index = std::clamp(static_cast<int>(values.size() * fraction), 0,
                                 static_cast<int>(values.size()) - 1);
    return values.at(index);
}

float lineCenterY(const Line& line)
{
    return (line.y0 + line.y1) * 0.5f;
}

float lineCenterX(const Line& line)
{
    return (line.x0 + line.x1) * 0.5f;
}

// 把一段文本拼到已有文本后面，复用中文/标点/空白规则决定是否插入空格。
void appendTextWithSpacing(QString* out, const QString& text)
{
    if (text.isEmpty())
        return;

    if (!out->isEmpty()) {
        const QChar last = out->at(out->size() - 1);
        const QChar next = text.at(0);

        bool separator = true;
        if (last.isSpace() || next.isSpace())
            separator = false;
        else if (isCjkChar(last) && isCjkChar(next))
            separator = false;
        else if (isPunctuationChar(next))
            separator = false;

        if (separator)
            out->append(QLatin1Char(' '));
    }

    out->append(text);
}

OcrMetrics computeOcrMetrics(const OcrPageModel& model)
{
    OcrMetrics metrics;
    metrics.pageWidth = model.width;
    metrics.pageHeight = model.height;

    QVector<float> heights;
    heights.reserve(model.lines.size());
    for (const OcrLine& line : model.lines) {
        const float height = line.line.y1 - line.line.y0;
        if (height > 0.5f)
            heights.append(height);
    }

    metrics.medianLineHeight = std::clamp(medianValue(heights), 4.0f, 40.0f);
    if (metrics.medianLineHeight <= 0)
        metrics.medianLineHeight = 12.0f;

    QVector<float> centers;
    centers.reserve(model.lines.size());
    for (const OcrLine& line : model.lines)
        centers.append(lineCenterY(line.line));
    std::sort(centers.begin(), centers.end());

    QVector<float> deltas;
    const float minDelta = metrics.medianLineHeight * 0.7f;
    const float maxDelta = metrics.medianLineHeight * 3.0f;
    for (int i = 1; i < centers.size(); ++i) {
        const float delta = centers.at(i) - centers.at(i - 1);
        if (delta >= minDelta && delta <= maxDelta)
            deltas.append(delta);
    }

    // 段内行距通常明显小于段间距，取 25 百分位当作「行距」，用它区分两种间距。
    metrics.pitch = deltas.isEmpty() ? metrics.medianLineHeight * 1.5f
                                     : percentileValue(deltas, 0.25f);
    return metrics;
}

// 把同一高度带上的 OCR 行聚成表格行，行内再按大间距合并成单元格。
QVector<OcrTableRow> buildOcrTableRows(const OcrPageModel& model, const OcrMetrics& metrics)
{
    QVector<OcrTableRow> rows;
    if (model.lines.isEmpty())
        return rows;

    QVector<int> order;
    order.reserve(model.lines.size());
    for (int i = 0; i < model.lines.size(); ++i)
        order.append(i);
    std::sort(order.begin(), order.end(), [&model](int a, int b) {
        const Line& left = model.lines.at(a).line;
        const Line& right = model.lines.at(b).line;
        if (std::abs(lineCenterY(left) - lineCenterY(right)) > 0.5f)
            return lineCenterY(left) < lineCenterY(right);
        return left.x0 < right.x0;
    });

    const float mergeGap = std::max(1.2f * metrics.medianLineHeight, 12.0f);

    int i = 0;
    while (i < order.size()) {
        const int seedIndex = order.at(i);
        const float seedCenter = lineCenterY(model.lines.at(seedIndex).line);
        const float seedHeight = model.lines.at(seedIndex).line.y1 -
                                 model.lines.at(seedIndex).line.y0;

        QVector<int> members;
        int j = i;
        while (j < order.size()) {
            const Line& candidate = model.lines.at(order.at(j)).line;
            const float candidateHeight = candidate.y1 - candidate.y0;
            const float tolerance =
                std::max(0.45f * std::min(seedHeight, candidateHeight), 2.5f);
            if (!members.isEmpty() &&
                std::abs(lineCenterY(candidate) - seedCenter) > tolerance)
                break;
            members.append(order.at(j));
            ++j;
        }

        TableRowSegments row;
        bool first = true;
        QVector<float> sizes;

        for (const int index : members) {
            const OcrLine& ocrLine = model.lines.at(index);
            sizes.append(ocrLine.line.size);

            for (const TableCellSegment& cell : ocrLine.cells) {
                const QString text = cell.text.trimmed();
                if (text.isEmpty())
                    continue;

                if (first) {
                    row.y0 = ocrLine.line.y0;
                    row.y1 = ocrLine.line.y1;
                    first = false;
                } else {
                    row.y0 = std::min(row.y0, ocrLine.line.y0);
                    row.y1 = std::max(row.y1, ocrLine.line.y1);
                }

                TableCellSegment mergedCell;
                mergedCell.text = text;
                mergedCell.x0 = cell.x0;
                mergedCell.x1 = cell.x1;
                row.cells.append(mergedCell);
            }
        }

        if (!row.cells.isEmpty()) {
            row.size = std::clamp(medianValue(sizes), 6.0f, 30.0f);

            std::sort(row.cells.begin(), row.cells.end(),
                      [](const TableCellSegment& a, const TableCellSegment& b) {
                          return a.x0 < b.x0;
                      });

            QVector<TableCellSegment> merged;
            for (const TableCellSegment& cell : row.cells) {
                if (!merged.isEmpty() && cell.x0 - merged.last().x1 < mergeGap) {
                    appendTextWithSpacing(&merged.last().text, cell.text);
                    merged.last().x1 = std::max(merged.last().x1, cell.x1);
                } else {
                    merged.append(cell);
                }
            }
            row.cells = merged;

            OcrTableRow tableRow;
            tableRow.row = row;
            tableRow.lineIndices = members;
            rows.append(tableRow);
        }

        i = j;
    }

    return rows;
}

// OCR 页没有矢量线：用更严格的几何约束识别表格，否则宁可退回普通段落。
QVector<OcrTable> detectOcrTables(const OcrPageModel& model, const OcrMetrics& metrics)
{
    QVector<OcrTable> tables;

    const QVector<OcrTableRow> ocrRows = buildOcrTableRows(model, metrics);
    if (ocrRows.size() < 2)
        return tables;

    QVector<TableRowSegments> rows;
    rows.reserve(ocrRows.size());
    for (const OcrTableRow& row : ocrRows)
        rows.append(row.row);

    QVector<fz_rect> noVectors;

    TableDetectOptions options;
    options.requireVectors = false;
    options.alignmentScale = 0.75f;
    options.alignmentMin = 8.0f;
    options.vGapScale = 2.5f;
    options.vGapMin = 12.0f;
    options.minRows = 2;
    options.maxCellChars = 40;
    options.minWidthRatio = 0.20f;
    options.pageWidth = metrics.pageWidth;
    options.minCellGap = std::max(0.75f * metrics.medianLineHeight, 8.0f);
    options.requireNumericForTwoRows = true;

    const QByteArray layoutDump = qgetenv("PDFER_OCR_LAYOUT_DUMP");
    if (!layoutDump.isEmpty()) {
        QFile dump(QString::fromLocal8Bit(layoutDump));
        if (dump.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QString text;
            for (int r = 0; r < rows.size(); ++r) {
                text += QStringLiteral("  table-row %1 y=[%2,%3] size=%4 cells=%5")
                            .arg(r)
                            .arg(rows.at(r).y0)
                            .arg(rows.at(r).y1)
                            .arg(rows.at(r).size)
                            .arg(rows.at(r).cells.size());
                for (const TableCellSegment& cell : rows.at(r).cells)
                    text += QStringLiteral(" [%1,%2]%3").arg(cell.x0).arg(cell.x1).arg(cell.text);
                text += QLatin1Char('\n');
            }
            dump.write(text.toUtf8());
        }
    }

    int rowIndex = 0;
    while (rowIndex < rows.size()) {
        int tableEnd = rowIndex;
        const QString markdown = detectTableAt(rows, noVectors, rowIndex, &tableEnd, options);
        if (markdown.isEmpty()) {
            ++rowIndex;
            continue;
        }

        OcrTable table;
        table.markdown = markdown;
        table.x0 = std::numeric_limits<float>::max();
        table.y0 = std::numeric_limits<float>::max();
        table.x1 = -std::numeric_limits<float>::max();
        table.y1 = -std::numeric_limits<float>::max();

        for (int row = rowIndex; row < tableEnd; ++row) {
            table.lineIndices += ocrRows.at(row).lineIndices;
            table.y0 = std::min(table.y0, rows.at(row).y0);
            table.y1 = std::max(table.y1, rows.at(row).y1);
            table.x0 = std::min(table.x0, rows.at(row).cells.constFirst().x0);
            table.x1 = std::max(table.x1, rows.at(row).cells.constLast().x1);
        }

        tables.append(table);
        rowIndex = tableEnd;
    }

    return tables;
}

// 递归 XY-cut：优先按纵向空隙分栏（左栏先、右栏后），否则按横向空隙分块。
QVector<FlowItem> orderFlowItems(QVector<FlowItem> items, const OcrMetrics& metrics)
{
    if (items.size() <= 1)
        return items;

    // 纵向切分：x 投影上的最大空隙。
    {
        std::sort(items.begin(), items.end(), [](const FlowItem& a, const FlowItem& b) {
            return a.x0 < b.x0;
        });

        float maxRight = items.constFirst().x1;
        float bestGap = 0;
        float cutX = 0;
        for (int i = 1; i < items.size(); ++i) {
            const float gap = items.at(i).x0 - maxRight;
            if (gap > bestGap) {
                bestGap = gap;
                cutX = (maxRight + items.at(i).x0) * 0.5f;
            }
            maxRight = std::max(maxRight, items.at(i).x1);
        }

        if (bestGap > std::max(0.06f * metrics.pageWidth,
                               1.5f * metrics.medianLineHeight)) {
            QVector<FlowItem> left;
            QVector<FlowItem> right;
            for (const FlowItem& item : items) {
                if (item.x0 < cutX)
                    left.append(item);
                else
                    right.append(item);
            }

            if (!left.isEmpty() && !right.isEmpty()) {
                float leftY0 = left.constFirst().y0;
                float leftY1 = left.constFirst().y1;
                for (const FlowItem& item : left) {
                    leftY0 = std::min(leftY0, item.y0);
                    leftY1 = std::max(leftY1, item.y1);
                }
                float rightY0 = right.constFirst().y0;
                float rightY1 = right.constFirst().y1;
                for (const FlowItem& item : right) {
                    rightY0 = std::min(rightY0, item.y0);
                    rightY1 = std::max(rightY1, item.y1);
                }

                const bool overlap = leftY0 < rightY1 && rightY0 < leftY1;
                if (overlap || (left.size() >= 2 && right.size() >= 2)) {
                    QVector<FlowItem> ordered = orderFlowItems(left, metrics);
                    ordered += orderFlowItems(right, metrics);
                    return ordered;
                }
            }
        }
    }

    // 横向切分：y 投影上的最大空隙。
    {
        std::sort(items.begin(), items.end(), [](const FlowItem& a, const FlowItem& b) {
            return a.y0 < b.y0;
        });

        float maxBottom = items.constFirst().y1;
        float bestGap = 0;
        float cutY = 0;
        for (int i = 1; i < items.size(); ++i) {
            const float gap = items.at(i).y0 - maxBottom;
            if (gap > bestGap) {
                bestGap = gap;
                cutY = (maxBottom + items.at(i).y0) * 0.5f;
            }
            maxBottom = std::max(maxBottom, items.at(i).y1);
        }

        if (bestGap > std::max(1.2f * metrics.pitch, 0.6f * metrics.medianLineHeight)) {
            QVector<FlowItem> top;
            QVector<FlowItem> bottom;
            for (const FlowItem& item : items) {
                if (item.y0 < cutY)
                    top.append(item);
                else
                    bottom.append(item);
            }

            if (!top.isEmpty() && !bottom.isEmpty()) {
                QVector<FlowItem> ordered = orderFlowItems(top, metrics);
                ordered += orderFlowItems(bottom, metrics);
                return ordered;
            }
        }
    }

    std::sort(items.begin(), items.end(), [](const FlowItem& a, const FlowItem& b) {
        const float centerA = (a.y0 + a.y1) * 0.5f;
        const float centerB = (b.y0 + b.y1) * 0.5f;
        if (std::abs(centerA - centerB) > 0.5f)
            return centerA < centerB;
        return a.x0 < b.x0;
    });
    return items;
}

bool isOcrFormulaLike(const QString& text)
{
    const QString value = text.trimmed();
    if (value.size() < 3 || value.size() > 200)
        return false;
    if (value.contains(QLatin1Char('$')))
        return false;

    bool hasCjk = false;
    bool hasLatin = false;
    bool hasStrongSymbol = false;

    static const QString strongSymbols = QStringLiteral("=≠≈≤≥∑∏∫√±×÷∈€|<>{}+−^");
    for (const QChar ch : value) {
        if (isCjkChar(ch))
            hasCjk = true;
        else if (ch.isLetter())
            hasLatin = true;
        if (strongSymbols.contains(ch))
            hasStrongSymbol = true;
    }

    const QChar last = value.at(value.size() - 1);
    if (last == QChar(0xFF1F) || last == QChar(0xFF01) || last == QLatin1Char('?') ||
        last == QLatin1Char('!'))
        return false;

    // 居中行里混有少量中文时（Tesseract 把公式符号识别成汉字），只要够短且含
    // 明确的关系符，仍按公式处理；否则会退化成普通段落。
    if (hasCjk)
        return hasStrongSymbol && value.size() <= 60;

    // 纯数字（如图号「3.11」）不算公式；含字母或数学符号的居中行才算。
    return hasStrongSymbol || hasLatin;
}

bool endsWithTerminalPunctuation(const QString& text)
{
    const QString value = text.trimmed();
    if (value.isEmpty())
        return false;

    static const QString terminals = QStringLiteral("。！？；：.!?;:");
    return terminals.contains(value.at(value.size() - 1));
}

bool isCaptionStart(const QString& text)
{
    const QString value = text.trimmed();
    if (value.isEmpty() || value.size() > 40)
        return false;

    return value.startsWith(QStringLiteral("图")) || value.startsWith(QStringLiteral("表")) ||
           value.startsWith(QStringLiteral("Figure"), Qt::CaseInsensitive) ||
           value.startsWith(QStringLiteral("Fig."), Qt::CaseInsensitive);
}

// OCR 专用分段：先合并同一视觉行被 Tesseract 拆出的碎片，再按视觉行间距分段。
// 不使用 Line.size——Tesseract 的字号估计噪声很大，正是它把「该」拆成了单独一段。
void buildOcrParagraphs(const QVector<Line>& lines, const OcrMetrics& metrics,
                        float pageWidth, QVector<Paragraph>* paragraphs)
{
    if (lines.isEmpty())
        return;

    const float medianHeight = metrics.medianLineHeight;
    const float pitch = metrics.pitch > 0 ? metrics.pitch : medianHeight * 1.5f;
    const float mergeGap = std::max(2.0f * medianHeight, 12.0f);

    QVector<Line> merged;
    merged.reserve(lines.size());

    for (const Line& line : lines) {
        if (!merged.isEmpty()) {
            Line& last = merged.last();
            const float lastHeight = last.y1 - last.y0;
            const float lineHeight = line.y1 - line.y0;
            const float dy = std::abs(lineCenterY(line) - lineCenterY(last));
            const float gap = line.x0 - last.x1;

            if (dy <= std::max(0.4f * std::min(lastHeight, lineHeight), 3.0f) &&
                gap <= mergeGap) {
                mergeLineIntoParagraph(last.runs, line);
                last.plainText = plainTextOf(last.runs);
                last.x0 = std::min(last.x0, line.x0);
                last.x1 = std::max(last.x1, line.x1);
                last.y0 = std::min(last.y0, line.y0);
                last.y1 = std::max(last.y1, line.y1);
                if (line.listStart && !last.listStart) {
                    last.listStart = true;
                    last.numbered = line.numbered;
                    last.listMarker = line.listMarker;
                }
                continue;
            }
        }
        merged.append(line);
    }

    // 段落左边界：取 x0 的第 10 百分位，避免公式、图注等缩进行拉偏。
    QVector<float> starts;
    starts.reserve(merged.size());
    for (const Line& line : merged)
        starts.append(line.x0);
    const float columnLeft = percentileValue(starts, 0.10f);

    auto isSelected = [&](const Line& line) {
        if (pageWidth <= 0)
            return false;
        const float center = lineCenterX(line);
        if (std::abs(center - pageWidth * 0.5f) > 0.08f * pageWidth)
            return false;
        return line.x0 - columnLeft > 1.5f * medianHeight &&
               line.x1 - line.x0 < pageWidth * 0.8f;
    };

    QVector<bool> isFormula;
    isFormula.resize(merged.size());
    for (int i = 0; i < merged.size(); ++i) {
        Line& line = merged[i];

        // OCR 常把列表的项目符号「•」识别成单独一行「。」，与正文合并后表现为
        // 「。15 个斜率参数…」。只有明显缩进、且后面还有正文时才当作列表符号。
        if (!line.listStart && line.indentLevel == 0) {
            const QString stripped = line.plainText.trimmed();
            if ((stripped.startsWith(QChar(0x3002)) || stripped.startsWith(QChar(0x00A2))) &&
                line.x0 - columnLeft > 0.5f * medianHeight) {
                const QString remainder = stripped.mid(1).trimmed();
                if (!remainder.isEmpty() && !isPunctuationOnly(remainder)) {
                    line.listStart = true;
                    line.numbered = false;
                    line.listMarker = QStringLiteral("-");

                    // 同步从 runs 里去掉这个符号。
                    int remaining = line.plainText.size() - stripped.size() + 1;
                    while (remaining > 0 && !line.runs.isEmpty()) {
                        Run& first = line.runs.first();
                        const int take = std::min(remaining, static_cast<int>(first.text.size()));
                        first.text.remove(0, take);
                        remaining -= take;
                        if (first.text.isEmpty())
                            line.runs.removeFirst();
                    }
                    trimRuns(line.runs);
                    line.plainText = plainTextOf(line.runs);
                }
            }
        }

        isFormula[i] = isSelected(line) && isOcrFormulaLike(line.plainText);
    }

    // 列表缩进：按 x0 聚类，簇的顺序就是层级。
    QVector<float> listStarts;
    for (const Line& line : merged) {
        if (line.listStart)
            listStarts.append(line.x0);
    }
    std::sort(listStarts.begin(), listStarts.end());
    QVector<float> clusters;
    for (const float x : listStarts) {
        if (clusters.isEmpty() ||
            x - clusters.last() > std::max(0.5f * medianHeight, 2.0f))
            clusters.append(x);
    }
    for (Line& line : merged) {
        if (!line.listStart || clusters.isEmpty())
            continue;
        int level = 0;
        for (int i = 1; i < clusters.size(); ++i) {
            if (line.x0 >= clusters.at(i) - 0.5f * medianHeight)
                level = i;
        }
        line.indentLevel = std::clamp(level, 0, 4);
    }

    Paragraph current;
    auto flush = [paragraphs, &current]() {
        if (!current.lines.isEmpty()) {
            paragraphs->append(current);
            current = Paragraph();
        }
    };

    for (int i = 0; i < merged.size(); ++i) {
        const Line& line = merged.at(i);

        if (isFormula.at(i)) {
            if (!current.lines.isEmpty() && !current.formula)
                flush();

            if (!current.formula) {
                current = Paragraph();
                current.formula = true;
            } else {
                const float dy = std::abs(lineCenterY(line) -
                                          lineCenterY(current.lines.last()));
                if (dy > pitch * 1.5f)
                    flush();
            }

            current.formula = true;
            current.lines.append(line);
            continue;
        }

        if (current.formula)
            flush();

        const bool punctuationOnly =
            !current.lines.isEmpty() && isPunctuationOnly(line.plainText);

        bool startNew = current.lines.isEmpty() || line.listStart || isCaptionStart(line.plainText);

        if (!startNew && !punctuationOnly) {
            const Line& previous = current.lines.last();

            const bool captionParagraph =
                isCaptionStart(current.lines.first().plainText) && current.lines.size() >= 2;
            if (captionParagraph)
                startNew = true;

            // 列表项结束后，紧随的正文另起一段。
            if (current.lines.first().listStart && !line.listStart)
                startNew = true;

            if (!startNew) {
                const float dy = lineCenterY(line) - lineCenterY(previous);
                if (dy > pitch * 1.05f ||
                    line.y0 - previous.y1 >
                        std::max(0.55f * pitch, 0.5f * medianHeight))
                    startNew = true;
            }

            if (!startNew && line.x0 > columnLeft + 1.2f * medianHeight &&
                endsWithTerminalPunctuation(previous.plainText))
                startNew = true;

            // 「习题 5.5」这类独立短行（不以句末标点结尾）后面另起一段。
            if (!startNew && previous.plainText.size() < 12 &&
                !endsWithTerminalPunctuation(previous.plainText))
                startNew = true;
        }

        if (startNew)
            flush();

        current.lines.append(line);
    }

    flush();
}

void collectVectorBoxes(const fz_stext_block* block, QVector<fz_rect>* boxes)
{
    for (; block; block = block->next) {
        if (block->type == FZ_STEXT_BLOCK_VECTOR)
            boxes->append(block->bbox);
        else if (block->type == FZ_STEXT_BLOCK_STRUCT && block->u.s.down)
            collectVectorBoxes(block->u.s.down->first_block, boxes);
    }
}

// ---------------------------------------------------------------------------
// 链接（对齐 qtnp_pdf2md.py 的 _apply_links）
// ---------------------------------------------------------------------------

struct PageLinkTarget
{
    fz_rect rect;
    QString target;
};

float rectArea(fz_rect rect)
{
    return std::max(0.0f, rect.x1 - rect.x0) * std::max(0.0f, rect.y1 - rect.y0);
}

// inner 有多大比例落在 outer 内（0..1）。
float rectOverlapRatio(fz_rect inner, fz_rect outer)
{
    const fz_rect intersection = fz_intersect_rect(inner, outer);
    if (fz_is_empty_rect(intersection))
        return 0.0f;

    const float base = rectArea(inner);
    if (base <= 0)
        return 0.0f;
    return rectArea(intersection) / base;
}

// MuPDF 把内部链接编码成 "#page=N" 形式的 URI，转成导出用的页锚点。
QString linkTargetFromUri(const char* uri)
{
    if (!uri || !uri[0])
        return QString();

    const QString text = QString::fromUtf8(uri);
    static const QRegularExpression internalPage(QStringLiteral("^#page=(\\d+)"));
    const QRegularExpressionMatch match = internalPage.match(text);
    if (match.hasMatch())
        return QStringLiteral("#page-%1").arg(match.captured(1));
    return text;
}

// 标题归一化：去掉空白，用于把正文行与 PDF 大纲条目标题对上。
QString normalizeHeadingKey(const QString& text)
{
    QString key = text.simplified();
    key.remove(QLatin1Char(' '));
    return key;
}

// PDF 大纲 → Markdown 目录条目（缩进表示层级，链接指向页锚点）。
// 同时记录「标题 → 大纲层级」，导出正文时用大纲校正标题层级。
void appendOutlineEntries(fz_context* ctx, fz_document* doc, const fz_outline* item, int depth,
                          QStringList* lines, QHash<QString, int>* levels)
{
    for (; item; item = item->next) {
        const QString title = cleanupText(QString::fromUtf8(item->title ? item->title : ""));
        const int pageNo = fz_page_number_from_location(ctx, doc, item->page);
        if (!title.isEmpty() && pageNo >= 0) {
            lines->append(QString(depth * 2, QLatin1Char(' ')) + QStringLiteral("- [") +
                          escapeInline(title) + QStringLiteral("](#page-%1)").arg(pageNo + 1));

            const QString key = normalizeHeadingKey(title);
            if (!key.isEmpty() && !levels->contains(key))
                (*levels)[key] = std::min(depth + 1, 6);
        }
        if (item->down && depth < 5)
            appendOutlineEntries(ctx, doc, item->down, depth + 1, lines, levels);
    }
}

// 整行看起来像数学公式：没有中文、含明确的数学关系符，且不是句子。
bool isFormulaLike(const QString& text)
{
    if (text.isEmpty() || text.contains(QLatin1Char('$')))
        return false;

    static const QString mathSymbols =
        QStringLiteral("=≠≈≤≥∑∏∫√±×÷∂∇∞≡∝∈∪∩⊂⊆→←↔");

    bool hasSymbol = false;
    for (const QChar ch : text) {
        if (isCjkChar(ch))
            return false;
        if (mathSymbols.contains(ch))
            hasSymbol = true;
    }

    if (!hasSymbol)
        return false;

    // 句子（以句号/问号等结尾）不当作公式，避免把普通英文误包裹。
    const QChar last = text.trimmed().at(text.trimmed().size() - 1);
    return last != QLatin1Char('.') && last != QLatin1Char('?') && last != QLatin1Char('!');
}

// ---------------------------------------------------------------------------
// 转换器
// ---------------------------------------------------------------------------

class MarkdownExporter
{
public:
    MarkdownExporter(QString pdfPath, QString markdownPath, QString password,
                     OcrOptions ocr, MarkdownExportOptions options, MarkdownProgressFn progress)
        : m_pdfPath(std::move(pdfPath)), m_markdownPath(std::move(markdownPath)),
          m_password(std::move(password)), m_ocr(std::move(ocr)), m_options(options),
          m_progress(std::move(progress))
    {
    }

    ~MarkdownExporter()
    {
        closeContext();
        if (!m_committed)
            cleanupAssets();
    }

    bool run(MarkdownExportResult* result, QString* error);

private:
    bool runWithoutOcr(MarkdownExportResult* result, QString* error);
    bool saveReferenceAsset(const QString& name, const QByteArray& bytes, const QString& kind,
                            QJsonArray& assets, QString* error);
    QString referenceAssetUrl(const QString& name) const;
    bool openContext(fz_context** ctx, fz_document** doc, QString* error);
    void closeContext();
    bool saveVectorSnapshot(QString* error);
    QByteArray renderReferencePreview(int index, int dpi, QString* error);

    bool loadStructuredPage(fz_context* ctx, fz_document* doc, int pageNo, int flags,
                            fz_page** page, fz_stext_page** stext, QString* error);
    bool buildOcrPageModel(fz_context* ctx, fz_document* doc, int pageNo,
                           OcrPageModel* model, QString* error);

    bool analyzePage(fz_context* ctx, fz_document* doc, int pageNo, QString* error);
    bool renderPage(fz_context* ctx, fz_document* doc, int pageNo, QString* pageMarkdown,
                    QString* error);

    void buildParagraphs(const QVector<Line>& lines, float height,
                         QVector<Paragraph>* paragraphs) const;
    void appendParagraphMarkdown(const Paragraph& paragraph, QString* markdown, bool* lastWasList,
                                 bool digitalPage) const;
    bool lineIsFiltered(const Line& line, float height) const;

    static int ocrProgressThunk(fz_context* ctx, void* arg, int percent);
    int onOcrProgress(int percent);

    float bodySize() const;
    int headingLevel(float size) const;
    bool isRepeatedEdgeLine(const QString& text) const;

    bool emitProgress(int done, int total, QString* error);
    bool exportImage(fz_context* ctx, fz_image* image, QString* markdown, QString* error);
    bool createAssetsDirectory(QString* error);
    void cleanupAssets();
    QString tableOfContents();

    QString m_pdfPath;
    QString m_markdownPath;
    QString m_password;
    OcrOptions m_ocr;
    MarkdownExportOptions m_options;
    MarkdownProgressFn m_progress;

    fz_context* m_ctx = nullptr;
    fz_document* m_doc = nullptr;
    fz_context* m_previewCtx = nullptr;
    fz_document* m_previewDoc = nullptr;
    QString m_vectorPath;
    QJsonObject m_vectorRecord;
    bool m_committed = false;

    QMap<int, int> m_sizeHistogram;
    QHash<QString, int> m_edgeLineCounts;
    QSet<QString> m_repeatedEdgeLines;
    // 每页的页面尺寸（点），用于输出 <!-- page:N size=WxH --> 页注释。
    QHash<int, QSizeF> m_pageSizes;
    // PDF 大纲标题 → 标题层级，用于校正正文标题（例如 DOCX 往返后字号比例变化）。
    QHash<QString, int> m_outlineLevels;
    int m_pageCount = 0;

    int m_textLayerPages = 0;
    QSet<int> m_ocrPages;
    int m_ocrPageCount = 0;
    QByteArray m_ocrLanguage;
    QByteArray m_ocrDatadir;
    QStringList m_ocrWarnings;
    int m_ocrProgressDone = 0;
    int m_ocrProgressTotal = 1;

    QString m_assetsDir;
    QString m_assetsRelative;
    int m_imageIndex = 0;
    QVector<QString> m_createdAssets;
    bool m_cancelled = false;
};

bool MarkdownExporter::openContext(fz_context** ctx, fz_document** doc, QString* error)
{
    fz_context* context = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!context) {
        *error = QCoreApplication::translate("PdfToMarkdown", "无法创建 MuPDF 上下文");
        return false;
    }

    fz_document* document = nullptr;
    *ctx = context;

    const QByteArray filename = (m_vectorPath.isEmpty() ? m_pdfPath : m_vectorPath).toUtf8();
    const QByteArray password = m_password.toUtf8();
    fz_var(document);
    fz_try(context)
    {
        fz_register_document_handlers(context);
        document = fz_open_document(context, filename.constData());
        if (!m_ocr.enabled && !pdf_specifics(context, document))
            fz_throw(context, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfToMarkdown", "输入必须是现有 PDF 文件"));
        if ((!password.isEmpty() || fz_needs_password(context, document)) &&
            !fz_authenticate_password(context, document, password.constData())) {
            fz_throw(context, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfToMarkdown", "PDF 已加密，需要正确的密码才能导出"));
        }
        if (!fz_has_permission(context, document, FZ_PERMISSION_COPY))
            fz_throw(context, FZ_ERROR_ARGUMENT, QT_TRANSLATE_NOOP("PdfToMarkdown", "文档限制了文本复制，无法导出"));
    }
    fz_catch(context)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(context));
        fz_drop_document(context, document);
        fz_drop_context(context);
        *ctx = nullptr;
        return false;
    }

    *doc = document;
    return true;
}

void MarkdownExporter::closeContext()
{
    if (m_previewCtx) {
        fz_drop_document(m_previewCtx, m_previewDoc);
        fz_drop_context(m_previewCtx);
        m_previewDoc = nullptr;
        m_previewCtx = nullptr;
    }

    if (m_doc) {
        fz_drop_document(m_ctx, m_doc);
        m_doc = nullptr;
    }

    if (m_ctx) {
        fz_drop_context(m_ctx);
        m_ctx = nullptr;
    }
}

bool MarkdownExporter::loadStructuredPage(fz_context* ctx, fz_document* doc, int pageNo, int flags,
                                          fz_page** page, fz_stext_page** stext, QString* error)
{
    fz_stext_options options{};
    options.flags = flags;

    fz_page* pg = nullptr;
    fz_stext_page* st = nullptr;

    fz_var(pg);
    fz_var(st);

    fz_try(ctx)
    {
        pg = fz_load_page(ctx, doc, pageNo);
        st = fz_new_stext_page_from_page(ctx, pg, &options);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", "第 %1 页解析失败：%2")
                     .arg(pageNo + 1)
                     .arg(QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx)));
        fz_drop_stext_page(ctx, st);
        fz_drop_page(ctx, pg);
        return false;
    }

    *page = pg;
    *stext = st;
    return true;
}

bool MarkdownExporter::buildOcrPageModel(fz_context* ctx, fz_document* doc, int pageNo,
                                           OcrPageModel* model, QString* error)
{
#ifdef PDFER_HAVE_MUPDF_OCR
    // 只有实际需要识别的文档才加载语言模型。
    if (m_ocrDatadir.isEmpty()) {
        const QString directory = resolveTessdataDir(m_ocr, error);
        if (directory.isEmpty()) {
            *error = QCoreApplication::translate("PdfToMarkdown", "第 %1 页 OCR 无法开始：%2").arg(pageNo + 1).arg(*error);
            return false;
        }
        // UTF-8 on Unix and in the Windows UTF-8 manifested executables.
        m_ocrDatadir = directory.toUtf8();
    }

    fz_page* page = nullptr;
    fz_var(page);
    fz_try(ctx)
    {
        page = fz_load_page(ctx, doc, pageNo);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", "第 %1 页载入失败：%2")
            .arg(pageNo + 1).arg(QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx)));
        return false;
    }
    const auto dropPage = qScopeGuard([&] { fz_drop_page(ctx, page); });
    PdfOcrPageResult recognized;
    const auto status = recognizePdfPage(ctx, page, m_ocr.dpi, m_ocrLanguage.constData(),
                                        m_ocrDatadir.constData(),
                                        &MarkdownExporter::ocrProgressThunk, this, recognized);
    if (status == PdfOcrStatus::Cancelled) {
        *error = QCoreApplication::translate("PdfToMarkdown", "已取消导出");
        return false;
    }
    if (status == PdfOcrStatus::Failed) {
        *error = QCoreApplication::translate("PdfToMarkdown", "第 %1 页 OCR 失败：%2")
            .arg(pageNo + 1).arg(QString::fromUtf8(recognized.error));
        return false;
    }

    const auto dropText = qScopeGuard([&] { fz_drop_stext_page(ctx, recognized.text); });
    model->width = recognized.bounds.x1 - recognized.bounds.x0;
    model->height = recognized.bounds.y1 - recognized.bounds.y0;
    if (model->width > 0 && model->height > 0)
        m_pageSizes.insert(pageNo, QSizeF(model->width, model->height));

    FontStyleCache styleCache;
    const float zoom = recognized.zoom;
    const float cellGap = model->width * 0.06f * zoom;
    for (auto* block = recognized.text->first_block; block; block = block->next) {
        if (block->type != FZ_STEXT_BLOCK_TEXT)
            continue;
        for (auto* line = block->u.t.first_line; line; line = line->next) {
            OcrLine found;
            if (!buildLine(ctx, line, styleCache, &found.line, &found.cells, cellGap, false))
                continue;
            found.line.size /= zoom;
            found.line.x0 /= zoom;
            found.line.x1 /= zoom;
            found.line.y0 /= zoom;
            found.line.y1 /= zoom;
            for (auto& cell : found.cells) {
                cell.x0 /= zoom;
                cell.x1 /= zoom;
            }
            if (found.cells.isEmpty()) {
                found.cells.append(TableCellSegment{
                    found.line.plainText, found.line.x0, found.line.x1});
            }
            model->lines.append(std::move(found));
        }
    }
    ++m_ocrPageCount;
    return true;
#else
    Q_UNUSED(ctx);
    Q_UNUSED(doc);
    Q_UNUSED(pageNo);
    Q_UNUSED(model);
    *error = QCoreApplication::translate("PdfToMarkdown", "当前版本没有启用 OCR（MuPDF 构建时未包含 Tesseract）。");
    return false;
#endif
}

int MarkdownExporter::ocrProgressThunk(fz_context* ctx, void* arg, int percent)
{
    Q_UNUSED(ctx);
    return static_cast<MarkdownExporter*>(arg)->onOcrProgress(percent);
}

int MarkdownExporter::onOcrProgress(int percent)
{
    Q_UNUSED(percent);
    QString ignored;
    return emitProgress(m_ocrProgressDone, m_ocrProgressTotal, &ignored) ? 0 : 1;
}

bool MarkdownExporter::analyzePage(fz_context* ctx, fz_document* doc, int pageNo, QString* error)
{
    if (m_ocr.force)
        return true;

    fz_page* page = nullptr;
    fz_stext_page* stext = nullptr;
    constexpr int flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_CLIP |
                          FZ_STEXT_PRESERVE_IMAGES | FZ_STEXT_COLLECT_VECTORS;
    if (!loadStructuredPage(ctx, doc, pageNo, flags, &page, &stext, error))
        return false;
    const auto release = qScopeGuard([&] {
        fz_drop_stext_page(ctx, stext);
        fz_drop_page(ctx, page);
    });
    const auto content = inspectPdfOcrPage(stext);
    if (content.needsOcr()) {
        m_ocrPages.insert(pageNo);
        return true;
    }

    const float height = stext->mediabox.y1 - stext->mediabox.y0;
    const float width = stext->mediabox.x1 - stext->mediabox.x0;
    if (width > 0 && height > 0)
        m_pageSizes.insert(pageNo, QSizeF(width, height));
    if (content.usableCharacters == 0)
        return true;

    // OCR 字框估算出的字号不能参与文字层标题判断。
    ++m_textLayerPages;
    FontStyleCache styleCache;
    QSet<QString> edgeLines;
    for (auto* block = stext->first_block; block; block = block->next) {
        if (block->type != FZ_STEXT_BLOCK_TEXT)
            continue;
        for (auto* line = block->u.t.first_line; line; line = line->next) {
            Line built;
            if (!buildLine(ctx, line, styleCache, &built))
                continue;
            const int bin = static_cast<int>(std::lround(built.size * 4.0f));
            m_sizeHistogram[bin] += built.plainText.size();

            const float center = (built.y0 + built.y1) * 0.5f;
            if (height > 0 && (center <= height * 0.08f || center >= height * 0.92f)) {
                const QString key = normalizeEdgeLine(built.plainText);
                if (!key.isEmpty() && key.size() <= 60)
                    edgeLines.insert(key);
            }
        }
    }
    for (const QString& key : edgeLines)
        ++m_edgeLineCounts[key];
    return true;
}

bool MarkdownExporter::isRepeatedEdgeLine(const QString& text) const
{
    if (m_repeatedEdgeLines.isEmpty())
        return false;

    return m_repeatedEdgeLines.contains(normalizeEdgeLine(text));
}

float MarkdownExporter::bodySize() const
{
    int bestBin = 0;
    int bestCount = 0;

    for (auto it = m_sizeHistogram.cbegin(); it != m_sizeHistogram.cend(); ++it) {
        if (it.value() > bestCount) {
            bestCount = it.value();
            bestBin = it.key();
        }
    }

    return bestBin > 0 ? bestBin / 4.0f : 0.0f;
}

int MarkdownExporter::headingLevel(float size) const
{
    const float body = bodySize();

    if (body <= 0)
        return 0;

    const float ratio = size / body;

    // 与 QtNotePad PDF→Markdown 的标题判定一致。
    if (ratio >= 1.60f)
        return 1;
    if (ratio >= 1.34f)
        return 2;
    if (ratio >= 1.17f)
        return 3;

    return 0;
}

bool MarkdownExporter::emitProgress(int done, int total, QString* error)
{
    if (m_cancelled)
        return false;

    if (m_progress && !m_progress(done, total)) {
        m_cancelled = true;
        *error = QCoreApplication::translate("PdfToMarkdown", "已取消导出");
        return false;
    }

    return true;
}

bool MarkdownExporter::createAssetsDirectory(QString* error)
{
    const QFileInfo output(m_markdownPath);
    const QDir parent = output.absoluteDir();
    const QString base = output.completeBaseName() + (m_ocr.enabled ? QStringLiteral("_assets")
                                                    : QStringLiteral("_images"));
    const QString preferred = parent.filePath(base);
    if (parent.mkdir(base)) {
        m_assetsDir = preferred;
        m_assetsRelative = base;
        return true;
    }

    const QFileInfo occupied(preferred);
    if (occupied.exists() || occupied.isSymLink()) {
        // Another export or an earlier Markdown file may own the preferred
        // directory. Never write into it, even when the user replaces the .md.
        QTemporaryDir fresh(parent.filePath(base + QStringLiteral("-XXXXXX")));
        if (fresh.isValid()) {
            fresh.setAutoRemove(false);
            m_assetsDir = fresh.path();
            m_assetsRelative = QFileInfo(m_assetsDir).fileName();
            return true;
        }
    }
    *error = QCoreApplication::translate("PdfToMarkdown", "无法在输出位置创建图片目录：%1").arg(parent.absolutePath());
    return false;
}

bool MarkdownExporter::exportImage(fz_context* ctx, fz_image* image, QString* markdown,
                                   QString* error)
{
    fz_pixmap* pixmap = nullptr;
    int width = 0;
    int height = 0;

    fz_var(pixmap);

    fz_try(ctx)
    {
        pixmap = fz_get_pixmap_from_image(ctx, image, nullptr, nullptr, &width, &height);
    }
    fz_catch(ctx)
    {
        // 单个图片解不出来时不影响整体导出。
        fz_drop_pixmap(ctx, pixmap);
        return true;
    }

    // 跳过装饰性的小图标。
    if (!pixmap || width < 24 || height < 24) {
        fz_drop_pixmap(ctx, pixmap);
        return true;
    }

    if (m_assetsDir.isEmpty() && !createAssetsDirectory(error)) {
        fz_drop_pixmap(ctx, pixmap);
        return false;
    }
    const QString actualName =
        QStringLiteral("image-%1.png").arg(m_imageIndex + 1, 4, 10, QLatin1Char('0'));
    const QString absolutePath = QDir(m_assetsDir).filePath(actualName);

    const QByteArray utf8Path = absolutePath.toUtf8();

    fz_try(ctx)
    {
        fz_save_pixmap_as_png(ctx, pixmap, utf8Path.constData());
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", "图片写入失败：%1").arg(absolutePath);
        QFile::remove(absolutePath);
        fz_drop_pixmap(ctx, pixmap);
        return false;
    }

    fz_drop_pixmap(ctx, pixmap);

    ++m_imageIndex;
    m_createdAssets.append(absolutePath);

    QString relative = m_assetsRelative + QStringLiteral("/") + actualName;
    relative.replace(QLatin1Char('\\'), QLatin1Char('/'));

    *markdown = QStringLiteral("![](") + QLatin1Char('<') + relative + QLatin1Char('>') +
                QStringLiteral(")\n\n");
    return true;
}

void MarkdownExporter::cleanupAssets()
{
    if (m_assetsDir.isEmpty())
        return;

    for (const QString& path : m_createdAssets)
        QFile::remove(path);

    QDir().rmdir(m_assetsDir);
}

bool MarkdownExporter::lineIsFiltered(const Line& line, float height) const
{
    if (m_repeatedEdgeLines.isEmpty() || height <= 0)
        return false;
    const float center = (line.y0 + line.y1) * 0.5f;
    const bool inEdge = center <= height * 0.08f || center >= height * 0.92f;
    return inEdge && isRepeatedEdgeLine(line.plainText);
}

void MarkdownExporter::buildParagraphs(const QVector<Line>& lines, float height,
                                       QVector<Paragraph>* paragraphs) const
{
    Paragraph current;

    auto flushParagraph = [paragraphs, &current]() {
        if (!current.lines.isEmpty()) {
            paragraphs->append(current);
            current = Paragraph();
        }
    };

    for (const Line& built : lines) {
        if (lineIsFiltered(built, height))
            continue;

        // OCR 常把句末的「。」识别成单独一行（字框比正文低），这类只有标点的行
        // 直接并入上一段，否则导出结果会每隔一句就多出一个空行。
        const bool punctuationOnly = !current.lines.isEmpty() && isPunctuationOnly(built.plainText);

        const bool startNew = current.lines.isEmpty() || built.listStart ||
                              (!punctuationOnly &&
                               (built.y0 - current.lines.last().y1 >
                                    std::max(current.lines.last().size * 0.8f, 3.0f) ||
                                std::abs(built.size - current.lines.last().size) >
                                    current.lines.last().size * 0.25f));

        if (startNew)
            flushParagraph();

        current.lines.append(built);
    }

    flushParagraph();
}

void MarkdownExporter::appendParagraphMarkdown(const Paragraph& paragraph, QString* markdown,
                                               bool* lastWasList, bool digitalPage) const
{
    auto startNonListBlock = [markdown, lastWasList]() {
        if (*lastWasList) {
            *markdown += QLatin1Char('\n');
            *lastWasList = false;
        }
    };

    // OCR 页识别出的独立公式：原样放进 $$，不做 Markdown 转义（转义会破坏 | { } 等）。
    if (paragraph.formula) {
        QStringList formulaLines;
        for (const Line& line : paragraph.lines) {
            const QString text = line.plainText.trimmed();
            if (!text.isEmpty())
                formulaLines.append(text);
        }
        if (formulaLines.isEmpty())
            return;

        startNonListBlock();
        *markdown += QStringLiteral("$$\n") + formulaLines.join(QLatin1Char('\n')) +
                     QStringLiteral("\n$$\n\n");
        return;
    }

    // 逐行渲染再拼接（与 qtnp_pdf2md.py 一致）：行内链接按行包裹，
    // 行尾连字符断词和 CJK 空格清理在拼接阶段处理。
    QStringList renderedLines;
    QStringList plainLines;
    float maxSize = 0;

    for (const Line& line : paragraph.lines) {
        maxSize = std::max(maxSize, line.size);

        QString text = renderRuns(line.runs);
        if (text.trimmed().isEmpty())
            continue;
        if (!line.linkTarget.isEmpty())
            text = applyLinkMarkup(text, line.linkTarget);
        renderedLines.append(text);
        plainLines.append(plainTextOf(line.runs));
    }

    const QString body = cleanupText(joinLineText(renderedLines));
    if (body.isEmpty())
        return;

    const QString plain = cleanupText(joinLineText(plainLines));
    const Line& firstLine = paragraph.lines.first();

    // 优先采用 PDF 大纲给出的层级：同样是「标题」，不同排版软件的字号比例
    // 差别很大，靠字号只能猜出层级，大纲才是作者的真实结构。
    int level = headingLevel(maxSize);
    if (digitalPage && !m_outlineLevels.isEmpty()) {
        const auto it = m_outlineLevels.constFind(normalizeHeadingKey(plain));
        if (it != m_outlineLevels.constEnd())
            level = it.value();
    }

    // 字号明显大于正文的「1. 简介」是标题，不是列表项；只有普通字号的
    // 编号行才按有序列表输出（比 qtnp_pdf2md.py 的「列表优先」更忠实于原文）。
    if (digitalPage && level > 0) {
        // 标题文字里的编号已被剥离，这里补回去，避免标题丢失章节号。
        QString headingBody = body;
        if (firstLine.listStart && firstLine.numbered && !firstLine.listMarker.isEmpty())
            headingBody = firstLine.listMarker + QLatin1Char(' ') + headingBody;

        startNonListBlock();
        *markdown += QString(level, QLatin1Char('#')) + QLatin1Char(' ') + headingBody +
                     QStringLiteral("\n\n");
        return;
    }

    if (firstLine.listStart) {
        const QString indent(firstLine.indentLevel * 2, QLatin1Char(' '));
        if (firstLine.numbered && !firstLine.listMarker.isEmpty())
            *markdown += indent + firstLine.listMarker + QLatin1Char(' ') + body +
                         QLatin1Char('\n');
        else
            *markdown += indent + QStringLiteral("- ") + body + QLatin1Char('\n');
        *lastWasList = true;
        return;
    }

    // 带上标的行（如 E = mc²）是正文里的行内记号，不按独立公式处理，
    // 否则上标会被 $$ 块吞掉。
    bool hasSuperscript = false;
    for (const Line& line : paragraph.lines) {
        for (const Run& run : line.runs) {
            if (run.superscript) {
                hasSuperscript = true;
                break;
            }
        }
    }

    // 只有文字层的独立公式才转成 KaTeX 块；OCR 出来的公式本身就是识别文本，
    // 再包 $$ 只会把乱码当公式渲染。
    if (digitalPage && !hasSuperscript && isFormulaLike(plain)) {
        startNonListBlock();
        *markdown += QStringLiteral("$$\n") + plain + QStringLiteral("\n$$\n\n");
        return;
    }

    startNonListBlock();
    *markdown += guardBlockStart(body) + QStringLiteral("\n\n");
}

bool MarkdownExporter::renderPage(fz_context* ctx, fz_document* doc, int pageNo,
                                  QString* pageMarkdown, QString* error)
{
    QString fallbackNotice;
    OcrPageModel model;
    if (m_ocr.force || m_ocrPages.contains(pageNo)) {
        if (!buildOcrPageModel(ctx, doc, pageNo, &model, error))
            return false;
        if (model.lines.isEmpty()) {
            m_ocrWarnings.append(QCoreApplication::translate("PdfToMarkdown", "第 %1 页 OCR 未识别到文字，已尝试保留原页内容。").arg(pageNo + 1));
            fallbackNotice = QCoreApplication::translate("PdfToMarkdown", "> **OCR 未识别到文字。**\n\n");
        }
    }
    if (!model.lines.isEmpty()) {
        const OcrMetrics metrics = computeOcrMetrics(model);
        const QVector<OcrTable> tables = detectOcrTables(model, metrics);

        QSet<int> consumedLines;
        for (const OcrTable& table : tables) {
            for (const int index : table.lineIndices)
                consumedLines.insert(index);
        }

        // 阅读顺序以表格为原子项：表格不会被分栏切分，其余文本行再按 XY-cut 排序。
        QVector<FlowItem> items;
        for (int i = 0; i < model.lines.size(); ++i) {
            if (consumedLines.contains(i))
                continue;
            const Line& line = model.lines.at(i).line;
            FlowItem item;
            item.table = false;
            item.index = i;
            item.x0 = line.x0;
            item.y0 = line.y0;
            item.x1 = line.x1;
            item.y1 = line.y1;
            items.append(item);
        }
        for (int i = 0; i < tables.size(); ++i) {
            FlowItem item;
            item.table = true;
            item.index = i;
            item.x0 = tables.at(i).x0;
            item.y0 = tables.at(i).y0;
            item.x1 = tables.at(i).x1;
            item.y1 = tables.at(i).y1;
            items.append(item);
        }
        items = orderFlowItems(items, metrics);

        // 调试用：PDFER_OCR_LAYOUT_DUMP 指向文件时，把版面几何与阅读顺序写进去，
        // 便于标定分段/表格阈值；正常导出不写任何文件。
        const QByteArray layoutDump = qgetenv("PDFER_OCR_LAYOUT_DUMP");
        if (!layoutDump.isEmpty()) {
            QFile dump(QString::fromLocal8Bit(layoutDump));
            if (dump.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
                QString text;
                text += QStringLiteral("OCR page %1: %2 lines, %3 tables, medianH=%4 pitch=%5\n")
                            .arg(pageNo + 1)
                            .arg(model.lines.size())
                            .arg(tables.size())
                            .arg(metrics.medianLineHeight)
                            .arg(metrics.pitch);
                for (const OcrLine& ocrLine : model.lines) {
                    const Line& line = ocrLine.line;
                    text += QStringLiteral("  line x=[%1,%2] y=[%3,%4] size=%5 cells=%6 text=%7\n")
                                .arg(line.x0)
                                .arg(line.x1)
                                .arg(line.y0)
                                .arg(line.y1)
                                .arg(line.size)
                                .arg(ocrLine.cells.size())
                                .arg(line.plainText.left(60));
                }
                for (const FlowItem& item : items) {
                    text += QStringLiteral("  flow %1 #%2\n")
                                .arg(item.table ? QStringLiteral("table")
                                                : QStringLiteral("text"))
                                .arg(item.index);
                }
                dump.write(text.toUtf8());
            }
        }

        QString markdown;
        bool lastWasList = false;

        auto startNonListBlock = [&markdown, &lastWasList]() {
            if (lastWasList) {
                markdown += QLatin1Char('\n');
                lastWasList = false;
            }
        };

        QVector<Line> pendingLines;

        auto flushText = [&]() {
            if (pendingLines.isEmpty())
                return;

            QVector<Paragraph> paragraphs;
            buildOcrParagraphs(pendingLines, metrics, model.width, &paragraphs);
            for (const Paragraph& paragraph : paragraphs) {
                // OCR 得到的字号来自 Tesseract 的字框估算（统一按 Courier 计算），
                // 用来自动判标题会得到「# ESQ」之类的噪声，OCR 页一律按正文导出。
                appendParagraphMarkdown(paragraph, &markdown, &lastWasList, false);
            }
            pendingLines.clear();
        };

        for (const FlowItem& item : items) {
            if (item.table) {
                flushText();
                startNonListBlock();
                markdown += tables.at(item.index).markdown + QLatin1Char('\n');
                lastWasList = false;
                continue;
            }
            pendingLines.append(model.lines.at(item.index).line);
        }

        flushText();

        *pageMarkdown = markdown;
        return true;
    }

    fz_page* page = nullptr;
    fz_stext_page* stext = nullptr;

    // FZ_STEXT_TABLE_HUNT 让 MuPDF 找出表格并把内容整理成 TABLE/TR/TD 结构树，
    // 导出时转成 GFM 表格；表格识别依赖分割和矢量（表格线）信息。
    if (!loadStructuredPage(ctx, doc, pageNo,
                            FZ_STEXT_DEHYPHENATE | FZ_STEXT_CLIP | FZ_STEXT_PRESERVE_IMAGES |
                                FZ_STEXT_SEGMENT | FZ_STEXT_COLLECT_VECTORS |
                                FZ_STEXT_TABLE_HUNT | FZ_STEXT_COLLECT_STYLES,
                            &page, &stext, error)) {
        return false;
    }

    const float height = stext->mediabox.y1 - stext->mediabox.y0;

    QString markdown = fallbackNotice;
    FontStyleCache styleCache;
    bool lastWasList = false;

    auto startNonListBlock = [&markdown, &lastWasList]() {
        if (lastWasList) {
            markdown += QLatin1Char('\n');
            lastWasList = false;
        }
    };

    bool ok = true;

    QVector<fz_rect> vectorBoxes;
    collectVectorBoxes(stext->first_block, &vectorBoxes);

    // 页内链接注释：行文字落在链接矩形内时输出 Markdown 链接。
    QVector<PageLinkTarget> pageLinks;
    fz_link* rawLinks = nullptr;
    fz_var(rawLinks);
    fz_try(ctx)
    {
        rawLinks = fz_load_links(ctx, page);
    }
    fz_catch(ctx)
    {
        fz_drop_link(ctx, rawLinks);
        rawLinks = nullptr;
    }
    for (const fz_link* link = rawLinks; link; link = link->next) {
        const QString target = linkTargetFromUri(link->uri);
        if (!target.isEmpty())
            pageLinks.append(PageLinkTarget{link->rect, target});
    }
    fz_drop_link(ctx, rawLinks);

    // 保留空白页状态。OCR 没有输出时由 fallbackNotice 说明。
    int textChars = 0;
    bool sawTable = false;

    // Word/WPS 的项目符号常常单独成一个块，因此挂在页面级，跨块传给下一行。
    bool pendingBullet = false;

    auto attachLink = [&pageLinks](Line* line, fz_rect bbox) {
        if (pageLinks.isEmpty())
            return;
        for (const PageLinkTarget& link : pageLinks) {
            if (rectOverlapRatio(link.rect, bbox) >= 0.5f) {
                line->linkTarget = link.target;
                return;
            }
        }
    };

    auto appendBlockLines = [&](const QVector<const fz_stext_line*>& lines, int from, int to) {
        QVector<Line> blockLines;

        for (int i = from; i < to; ++i) {
            const fz_stext_line* line = lines.at(i);

            // Word/WPS 用 Symbol 字体单独画项目符号（与正文同一基线但另一条
            // stext 行）。这样的行本身没有文字，记下来并给下一行加列表标记。
            QString raw;
            for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next)
                raw += charToQString(ch->c);
            if (isFillerText(raw)) {
                pendingBullet = true;
                continue;
            }

            Line built;
            if (!buildLine(ctx, line, styleCache, &built))
                continue;

            if (pendingBullet) {
                built.listStart = true;
                built.numbered = false;
                built.listMarker = QStringLiteral("-");
                pendingBullet = false;
            }

            attachLink(&built, line->bbox);
            for (const QChar ch : built.plainText) {
                if (!ch.isSpace())
                    ++textChars;
            }
            blockLines.append(built);
        }

        QVector<Paragraph> paragraphs;
        buildParagraphs(blockLines, height, &paragraphs);
        for (const Paragraph& paragraph : paragraphs)
            appendParagraphMarkdown(paragraph, &markdown, &lastWasList, true);
    };

    // 文本块内先尝试识别表格：命中时表格前后的行仍按原来的段落逻辑导出。
    // MuPDF 有时会把同一行的多个单元格拆成多条 stext 行，因此先按基线把行
    // 聚成「表格行」，再把每条 stext 行当作一个单元格。
    auto processTextBlock = [&](const fz_stext_block* block) {
        QVector<const fz_stext_line*> lines;
        for (const fz_stext_line* line = block->u.t.first_line; line; line = line->next)
            lines.append(line);

        QVector<TableRowSegments> rows;
        QVector<int> rowFirstLine;
        QVector<int> rowEndLine;

        int i = 0;
        while (i < lines.size()) {
            const fz_stext_line* first = lines.at(i);
            const float center = (first->bbox.y0 + first->bbox.y1) * 0.5f;
            float size = 0;
            QVector<int> members;
            int j = i;
            while (j < lines.size()) {
                const fz_stext_line* line = lines.at(j);
                const float lineCenter = (line->bbox.y0 + line->bbox.y1) * 0.5f;
                const float lineSize = std::max(1.0f, line->bbox.y1 - line->bbox.y0);
                if (!members.isEmpty() &&
                    std::abs(lineCenter - center) > std::max(size * 0.6f, 2.0f)) {
                    break;
                }
                members.append(j);
                size = std::max(size, lineSize);
                ++j;
            }

            TableRowSegments row;
            row.y0 = first->bbox.y0;
            row.y1 = first->bbox.y1;
            row.size = size;
            for (const int index : members) {
                const fz_stext_line* line = lines.at(index);
                QString text;
                float x0 = std::numeric_limits<float>::max();
                float x1 = -std::numeric_limits<float>::max();
                for (const fz_stext_char* ch = line->first_char; ch; ch = ch->next) {
                    text += charToQString(ch->c);
                    x0 = std::min({x0, ch->quad.ul.x, ch->quad.ll.x});
                    x1 = std::max({x1, ch->quad.ur.x, ch->quad.lr.x});
                    row.y0 = std::min(row.y0, line->bbox.y0);
                    row.y1 = std::max(row.y1, line->bbox.y1);
                }
                TableCellSegment cell;
                cell.text = text;
                cell.x0 = x0;
                cell.x1 = x1;
                row.cells.append(cell);
            }

            std::sort(row.cells.begin(), row.cells.end(),
                      [](const TableCellSegment& a, const TableCellSegment& b) {
                          return a.x0 < b.x0;
                      });
            rows.append(row);
            rowFirstLine.append(i);
            rowEndLine.append(j);
            i = j;
        }

        int rowIndex = 0;
        int pendingStart = 0;
        while (rowIndex < rows.size()) {
            int tableEnd = rowIndex;
            const QString table = detectTableAt(rows, vectorBoxes, rowIndex, &tableEnd);
            if (table.isEmpty()) {
                ++rowIndex;
                continue;
            }

            const int lineStart = rowFirstLine.at(rowIndex);
            appendBlockLines(lines, pendingStart, lineStart);
            startNonListBlock();
            markdown += table + QLatin1Char('\n');
            sawTable = true;
            pendingStart = rowEndLine.at(tableEnd - 1);
            rowIndex = tableEnd;
        }
        appendBlockLines(lines, pendingStart, lines.size());
    };

    // 页面分割后文字可能挂在 STRUCT（DIV/段落）节点下，表格则挂在 TABLE 节点下，
    // 因此按结构树递归处理。
    std::function<void(const fz_stext_block*)> processBlocks =
        [&](const fz_stext_block* blocks) {
        for (const fz_stext_block* block = blocks; block && ok; block = block->next) {
            if (block->type == FZ_STEXT_BLOCK_IMAGE) {
                QString imageMarkdown;
                if (!exportImage(ctx, block->u.i.image, &imageMarkdown, error)) {
                    ok = false;
                    return;
                }
                startNonListBlock();
                markdown += imageMarkdown;
                continue;
            }

            if (block->type == FZ_STEXT_BLOCK_STRUCT) {
                if (!block->u.s.down)
                    continue;
                if (block->u.s.down->standard == FZ_STRUCTURE_TABLE) {
                    const QString table = tableToMarkdown(ctx, block->u.s.down);
                    if (!table.isEmpty()) {
                        startNonListBlock();
                        markdown += table + QLatin1Char('\n');
                        sawTable = true;
                    } else {
                        // 表格判定不可靠时按普通段落导出，避免丢内容。
                        processBlocks(block->u.s.down->first_block);
                    }
                } else {
                    processBlocks(block->u.s.down->first_block);
                }
                continue;
            }

            if (block->type != FZ_STEXT_BLOCK_TEXT)
                continue;

            processTextBlock(block);
        }
    };

    processBlocks(stext->first_block);

    if (!ok) {
        fz_drop_stext_page(ctx, stext);
        fz_drop_page(ctx, page);
        return false;
    }

    if (fallbackNotice.isEmpty() && textChars == 0 && !sawTable) {
        startNonListBlock();
        markdown += QCoreApplication::translate("PdfToMarkdown", "> **空白/无文本页：** 未提取到可搜索文字。\n\n");
    }

    fz_drop_stext_page(ctx, stext);
    fz_drop_page(ctx, page);

    *pageMarkdown = markdown;
    return true;
}

QString MarkdownExporter::tableOfContents()
{
    fz_outline* outline = nullptr;
    fz_var(outline);

    fz_try(m_ctx)
    {
        outline = fz_load_outline(m_ctx, m_doc);
    }
    fz_catch(m_ctx)
    {
        fz_drop_outline(m_ctx, outline);
        outline = nullptr;
    }

    QStringList lines;
    if (outline) {
        appendOutlineEntries(m_ctx, m_doc, outline, 0, &lines, &m_outlineLevels);
        fz_drop_outline(m_ctx, outline);
    }

    if (lines.isEmpty())
        return QString();

    return QCoreApplication::translate("PdfToMarkdown", "## 目录\n\n") + lines.join(QLatin1Char('\n'));
}

// 未启用 OCR 时，按 PyMuPDF 的 dict 块顺序保留版面与清单记录。
struct ReferencePage
{
    explicit ReferencePage(fz_context* context) : ctx(context) {}
    ReferencePage(const ReferencePage&) = delete;
    ReferencePage& operator=(const ReferencePage&) = delete;

    fz_context* ctx;
    fz_page* page = nullptr;
    fz_stext_page* text = nullptr;
    fz_rect bounds = fz_empty_rect;
    fz_rect textBounds = fz_empty_rect;
    fz_matrix unrotate = fz_identity;
    int rotation = 0;
    bool clippedImage = false;
    QString textError;
    QVector<const fz_stext_block*> blocks;

    ~ReferencePage()
    {
        fz_drop_stext_page(ctx, text);
        fz_drop_page(ctx, page);
    }
};

fz_stext_page* extractReferenceText(const ReferencePage& data, int flags, QString* error)
{
    fz_context* ctx = data.ctx;
    fz_stext_page* text = nullptr;
    fz_var(text);
    fz_device* device = nullptr;
    fz_var(device);
    fz_try(ctx)
    {
        fz_stext_options options{};
        options.flags = flags;
        text = fz_new_stext_page(ctx, data.textBounds);
        device = fz_new_stext_device(ctx, text, &options);
        fz_run_page(ctx, data.page, device, data.unrotate, nullptr);
        fz_close_device(ctx, device);
    }
    fz_always(ctx)
    {
        fz_drop_device(ctx, device);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx));
        fz_drop_stext_page(ctx, text);
        return nullptr;
    }
    return text;
}

bool readReferencePage(fz_document* doc, int index, ReferencePage& data, QString* error)
{
    fz_context* ctx = data.ctx;
    fz_try(ctx)
    {
        data.page = fz_load_page(ctx, doc, index);
        data.bounds = fz_bound_page(ctx, data.page);
        pdf_obj* obj = pdf_lookup_page_obj(ctx, pdf_specifics(ctx, doc), index);
        const int angle = pdf_dict_get_inheritable_int(ctx, obj, PDF_NAME(Rotate));
        const int normalized = (angle % 360 + 360) % 360;
        data.rotation = ((normalized + 45) / 90 * 90) % 360;
        const fz_matrix rotate = fz_rotate(-data.rotation);
        const fz_rect shifted = fz_transform_rect(data.bounds, rotate);
        data.unrotate = fz_concat(rotate, fz_translate(-shifted.x0, -shifted.y0));
        data.textBounds = fz_transform_rect(data.bounds, data.unrotate);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx));
        return false;
    }

    constexpr int flags = FZ_STEXT_PRESERVE_LIGATURES | FZ_STEXT_PRESERVE_WHITESPACE |
                          FZ_STEXT_PRESERVE_IMAGES | FZ_STEXT_CLIP |
                          FZ_STEXT_USE_CID_FOR_UNKNOWN_UNICODE;
    data.text = extractReferenceText(data, flags, &data.textError);
    if (!data.text)
        return true;
    for (auto* block = data.text->first_block; block; block = block->next) {
        if (block->type == FZ_STEXT_BLOCK_IMAGE) {
            const fz_rect visible = fz_intersect_rect(data.textBounds, block->bbox);
            if (fz_is_empty_rect(visible))
                continue;
            // FZ_STEXT_CLIP already trims bbox, so inspect the original placement
            // before exporting raw bytes that may contain hidden pixels.
            const fz_rect placement = fz_transform_rect(fz_unit_rect, block->u.i.transform);
            constexpr float tolerance = 0.01f;
            const fz_rect expanded{visible.x0 - tolerance, visible.y0 - tolerance,
                                   visible.x1 + tolerance, visible.y1 + tolerance};
            data.clippedImage |= !fz_contains_rect(expanded, placement);
        }
        if (block->type == FZ_STEXT_BLOCK_TEXT || block->type == FZ_STEXT_BLOCK_IMAGE)
            data.blocks.append(block);
    }
    std::stable_sort(data.blocks.begin(), data.blocks.end(), [](const auto* a, const auto* b) {
        return std::tie(a->bbox.y1, a->bbox.x0) < std::tie(b->bbox.y1, b->bbox.x0);
    });
    return true;
}

double rounded(double value, int decimals)
{
    return QString::number(value, 'f', decimals).toDouble();
}

QJsonArray bboxJson(fz_rect box)
{
    return {rounded(box.x0, 3), rounded(box.y0, 3), rounded(box.x1, 3), rounded(box.y1, 3)};
}

bool inChromeBand(fz_rect bbox, double height)
{
    return bbox.y1 <= height * 0.09 || bbox.y0 >= height * 0.91;
}

QString referenceChromeKey(QString text)
{
    static const auto options = QRegularExpression::UseUnicodePropertiesOption;
    static const QRegularExpression digits(QStringLiteral("\\d+"), options);
    static const QRegularExpression space(QStringLiteral("\\s+"), options);
    text.replace(digits, QStringLiteral("#"));
    text.remove(space);
    return text.toLower().left(80);
}

QString referenceCleanup(QString text)
{
    static const QString cjk = QString(cjkCharacterClass())
        .remove(QStringLiteral("\\x{AC00}-\\x{D7AF}"));
    static const QRegularExpression multiple(QStringLiteral("[ \\t]{2,}"));
    static const QRegularExpression between(
        QStringLiteral("(?<=[%1])[ \\t]+(?=[%1])").arg(cjk));
    static const QRegularExpression before(QStringLiteral("[ \\t]+(?=[，。；：！？、）】》」』〉〕｝”’·…—])"));
    static const QRegularExpression after(QStringLiteral("(?<=[（【《「『〈〔｛“‘])[ \\t]+"));
    text.replace(multiple, QStringLiteral(" "));
    text.remove(between).remove(before).remove(after);
    return text.trimmed();
}

QString joinReferenceLines(const QStringList& lines)
{
    return joinLineText(lines, /* reference */ true);
}

bool isReferenceSuperscript(const fz_stext_line* line, const fz_stext_char* ch)
{
    return line->wmode == 0 && line->dir.x == 1.0f && line->dir.y == 0.0f &&
           ch->origin.y < line->first_char->origin.y - ch->size * 0.1;
}

struct ReferenceSpan
{
    QString text;
    QString fontName;
    float size;
    FontStyle style;
    bool superscript;
    unsigned int color;
    int flags;
    int bidi;
};

QVector<ReferenceSpan> referenceSpans(fz_context* ctx, const fz_stext_line* line, FontStyleCache& fonts)
{
    QVector<ReferenceSpan> spans;
    for (auto* ch = line->first_char; ch; ch = ch->next) {
        const QString text = charToQString(ch->c);
        if (text.isEmpty())
            continue;
        const bool sup = isReferenceSuperscript(line, ch);
        QString fontName = ch->font ? QString::fromUtf8(fz_font_name(ctx, ch->font)) : QString();
        if (fontName.indexOf(QLatin1Char('+')) == 6)
            fontName.remove(0, 7);
        const int flags = ch->flags & ~FZ_STEXT_SYNTHETIC;
        if (!spans.isEmpty()) {
            auto& span = spans.last();
            if (span.fontName == fontName && span.size == ch->size && span.superscript == sup &&
                span.color == ch->argb && span.flags == flags && span.bidi == ch->bidi) {
                span.text += text;
                continue;
            }
        }
        spans.append(ReferenceSpan{text, fontName, ch->size, fontStyleOf(ctx, ch->font, fonts, true),
                                   sup, ch->argb, flags, ch->bidi});
    }
    return spans;
}

struct ReferenceLink
{
    fz_rect bbox;
    QString target;
    QJsonObject record;
};

int resolveReferenceDestination(fz_context* ctx, fz_document* doc, const char* uri)
{
    int destination = 0;
    fz_var(destination);
    fz_try(ctx)
    {
        const fz_location location = fz_resolve_link(ctx, doc, uri, nullptr, nullptr);
        if (location.page >= 0)
            destination = fz_page_number_from_location(ctx, doc, location) + 1;
    }
    fz_catch(ctx)
    {
        destination = 0;
    }
    return destination;
}

QVector<ReferenceLink> referenceLinks(fz_document* doc, const ReferencePage& page, QString* error)
{
    fz_context* ctx = page.ctx;
    fz_link* links = nullptr;
    fz_var(links);
    fz_try(ctx)
    {
        links = fz_load_links(ctx, page.page);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx));
        return {};
    }
    QVector<ReferenceLink> out;
    static const QRegularExpression pageNumber(QStringLiteral("^page=(\\d+)(?:&|$)"));
    for (const fz_link* link = links; link; link = link->next) {
        const QString uri = QString::fromUtf8(link->uri ? link->uri : "");
        int kind = 0;
        int destination = 0;
        QString target;
        QJsonObject record{{QStringLiteral("bbox"), bboxJson(link->rect)}};
        if (uri.startsWith(QStringLiteral("file:"))) {
            QString path = uri.mid(5);
            if (path.startsWith(QStringLiteral("//")))
                path.remove(0, 2);
            kind = 3;
            const auto hash = path.indexOf(QLatin1Char('#'));
            if (hash >= 0) {
                const auto match = pageNumber.match(path.mid(hash + 1));
                if (match.hasMatch()) {
                    kind = 5;
                    destination = match.captured(1).toInt();
                    path.truncate(hash);
                }
            }
            path.replace(QLatin1Char('\\'), QLatin1Char('/'));
            record.insert(QStringLiteral("file"), path);
        } else if (uri.startsWith(QLatin1Char('#'))) {
            const QString fragment = uri.mid(1);
            const auto match = pageNumber.match(fragment);
            if (match.hasMatch()) {
                kind = 1;
                destination = match.captured(1).toInt();
            } else {
                kind = 4;
                if (fragment.startsWith(QStringLiteral("nameddest="))) {
                    record.insert(QStringLiteral("nameddest"), QUrl::fromPercentEncoding(fragment.mid(10).toUtf8()));
                    destination = resolveReferenceDestination(ctx, doc, link->uri);
                }
            }
        } else if (!uri.isEmpty() && fz_is_external_link(ctx, link->uri)) {
            kind = 2;
            target = uri;
            record.insert(QStringLiteral("uri"), uri);
        } else if (!uri.isEmpty()) {
            kind = 4;
        }
        if (destination > 0) {
            record.insert(QStringLiteral("page"), destination);
            target = QStringLiteral("#page-%1").arg(destination);
        }
        record.insert(QStringLiteral("kind"), kind);
        // 保持清单的链接坐标与参考脚本一致，匹配文字时使用未旋转坐标。
        out.append(ReferenceLink{fz_transform_rect(link->rect, page.unrotate), target, record});
    }
    fz_drop_link(ctx, links);
    return out;
}

QString renderReferenceRuns(const QVector<Run>& runs)
{
    QString out;
    for (const Run& run : runs) {
        const int leading = leadingSpaceCount(run.text);
        const int trailing = trailingSpaceCount(run.text);
        const int length = static_cast<int>(run.text.size()) - leading - trailing;
        if (length <= 0) {
            out += run.text;
        } else if (run.mono) {
            out += codeSpan(run.text);
        } else {
            QString piece = escapeInline(run.text.mid(leading, length));
            if (run.bold)
                piece = QStringLiteral("**") + piece + QStringLiteral("**");
            if (run.italic)
                piece = QLatin1Char('*') + piece + QLatin1Char('*');
            out += run.superscript ? QStringLiteral("<sup>") + piece + QStringLiteral("</sup>")
                                   : run.text.left(leading) + piece + run.text.right(trailing);
        }
    }
    return out;
}

struct ReferenceText
{
    QString markdown;
    QString plain;
    QJsonObject record;
};

ReferenceText renderReferenceText(fz_context* ctx, const fz_stext_block* block,
                                  FontStyleCache& fonts, double bodySize,
                                  const QVector<ReferenceLink>& links)
{
    static const auto unicode = QRegularExpression::UseUnicodePropertiesOption;
    static const QRegularExpression bullet(QStringLiteral("^\\s*([-–—•▪▫◦‣·※■o])\\s+"), unicode);
    static const QRegularExpression ordered(QStringLiteral("^\\s*(\\d{1,3})\\s*([.)、])\\s+"), unicode);
    static const QRegularExpression other(
        QStringLiteral("^\\s*([一二三四五六七八九十百]{1,4}|[A-Za-z])\\s*([.)、])\\s+"), unicode);
    ReferenceText out{{}, {}, {{QStringLiteral("bbox"), bboxJson(block->bbox)},
                              {QStringLiteral("type"), QStringLiteral("text")}}};
    double maxSize = 0;
    QString prefix;
    QStringList rendered;
    QStringList plain;
    bool first = true;
    for (auto* line = block->u.t.first_line; line; line = line->next) {
        QVector<Run> runs;
        for (const ReferenceSpan& span : referenceSpans(ctx, line, fonts)) {
            maxSize = std::max(maxSize, static_cast<double>(span.size));
            const FontStyle& style = span.style;
            appendRun(runs, Run{span.text, !style.mono && style.bold, !style.mono && style.italic,
                               style.mono, span.superscript});
        }
        if (runs.isEmpty())
            continue;
        if (first) {
            first = false;
            const QString raw = plainTextOf(runs);
            auto match = bullet.match(raw);
            if (match.hasMatch()) {
                prefix = QStringLiteral("- ");
            } else if ((match = ordered.match(raw)).hasMatch()) {
                int number = 0;
                for (const QChar digit : match.captured(1))
                    number = number * 10 + digit.digitValue();
                prefix = QString::number(number) + QStringLiteral(". ");
            } else if ((match = other.match(raw)).hasMatch() &&
                       !(match.captured(1).at(0).unicode() < 128 && match.captured(2) == QStringLiteral("、"))) {
                prefix = match.captured(1) + match.captured(2) + QLatin1Char(' ');
            }
            if (!prefix.isEmpty()) {
                qsizetype remaining = match.capturedLength();
                while (remaining > 0 && !runs.isEmpty()) {
                    const qsizetype take = std::min(remaining, runs.first().text.size());
                    runs.first().text.remove(0, take);
                    remaining -= take;
                    if (runs.first().text.isEmpty())
                        runs.removeFirst();
                }
            }
        }
        plain.append(plainTextOf(runs));
        QString text = renderReferenceRuns(runs);
        if (text.trimmed().isEmpty())
            continue;
        for (const ReferenceLink& link : links) {
            if (!link.target.isEmpty() && rectOverlapRatio(link.bbox, line->bbox) >= 0.5f) {
                text = applyLinkMarkup(text, link.target);
                break;
            }
        }
        rendered.append(text);
    }
    const QString body = referenceCleanup(joinReferenceLines(rendered));
    out.plain = referenceCleanup(joinReferenceLines(plain));
    if (body.isEmpty())
        return out;
    out.record.insert(QStringLiteral("max_font_size"), rounded(maxSize, 2));
    if (!prefix.isEmpty()) {
        out.markdown = prefix + body;
        out.record.insert(QStringLiteral("list"), true);
    } else {
        const int heading = maxSize >= bodySize * 1.60 ? 1 :
                            maxSize >= bodySize * 1.34 ? 2 :
                            maxSize >= bodySize * 1.17 ? 3 : 0;
        if (heading) {
            out.markdown = QString(heading, QLatin1Char('#')) + QLatin1Char(' ') + body;
            out.record.insert(QStringLiteral("heading"), heading);
        } else {
            out.markdown = guardBlockStart(body);
        }
    }
    return out;
}


struct ReferenceTable
{
    fz_rect bbox;
    QString markdown;
    QJsonObject record;
};

struct TableGlyph
{
    fz_rect box;
    QString text;
    float centerY;
    float baseline;
    qsizetype order;
};

QString referenceCellText(fz_rect cell, const QVector<TableGlyph>& glyphs)
{
    if (fz_is_empty_rect(cell))
        return {};
    QVector<const TableGlyph*> selected;
    const auto firstInCell = std::lower_bound(glyphs.cbegin(), glyphs.cend(), cell.y0,
        [](const TableGlyph& glyph, float y) { return glyph.centerY < y; });
    for (auto it = firstInCell; it != glyphs.cend() && it->centerY < cell.y1; ++it) {
        const float x = (it->box.x0 + it->box.x1) / 2;
        if (x >= cell.x0 && x < cell.x1)
            selected.append(&*it);
    }
    std::sort(selected.begin(), selected.end(), [](const auto* a, const auto* b) {
        return std::tie(a->baseline, a->order) < std::tie(b->baseline, b->order);
    });
    QStringList lines;
    for (auto first = selected.begin(); first != selected.end();) {
        auto end = first + 1;
        // The ink box of a period sits below those of adjacent digits.
        // Use the line baseline to keep punctuation and digits on one row.
        while (end != selected.end() && (*end)->baseline - (*first)->baseline <= 3.0f)
            ++end;
        std::stable_sort(first, end, [](const auto* a, const auto* b) { return a->box.x0 < b->box.x0; });
        QString line;
        float previousRight = (*first)->box.x0;
        for (auto it = first; it != end; ++it) {
            const TableGlyph& glyph = **it;
            if (glyph.box.x0 > previousRight + 3.0f && !line.isEmpty() && !line.back().isSpace())
                line += QLatin1Char(' ');
            line += glyph.text;
            previousRight = glyph.box.x1;
        }
        if (!line.trimmed().isEmpty())
            lines.append(line.trimmed());
        first = end;
    }
    return lines.join(QChar(0x000B));
}

QVector<ReferenceTable> referenceTables(const ReferencePage& page, QString* error)
{
    const char* message = nullptr;
    const auto grids = findPdfTableGrids(page.ctx, page.page, page.unrotate, page.textBounds, page.text, &message);
    if (message) {
        *error = QString::fromUtf8(message);
        return {};
    }
    if (grids.empty())
        return {};
    constexpr int flags = FZ_STEXT_PRESERVE_LIGATURES | FZ_STEXT_PRESERVE_WHITESPACE |
                          FZ_STEXT_CLIP | FZ_STEXT_USE_CID_FOR_UNKNOWN_UNICODE |
                          FZ_STEXT_COLLECT_STYLES | FZ_STEXT_ACCURATE_BBOXES;
    const auto release = [ctx = page.ctx](fz_stext_page* text) { fz_drop_stext_page(ctx, text); };
    std::unique_ptr<fz_stext_page, decltype(release)> text(extractReferenceText(page, flags, error), release);
    if (!text)
        return {};
    QVector<TableGlyph> glyphs;
    for (auto* block = text->first_block; block; block = block->next) {
        if (block->type != FZ_STEXT_BLOCK_TEXT)
            continue;
        for (auto* line = block->u.t.first_line; line; line = line->next) {
            for (auto* ch = line->first_char; ch; ch = ch->next) {
                const auto box = fz_rect_from_quad(ch->quad);
                const float baseline = std::abs(line->dir.y) < 0.1f ? line->first_char->origin.y : box.y0;
                glyphs.append(TableGlyph{
                    box, charToQString(ch->c), (box.y0 + box.y1) / 2, baseline, glyphs.size()});
            }
        }
    }
    std::sort(glyphs.begin(), glyphs.end(), [](const TableGlyph& a, const TableGlyph& b) {
        return a.centerY < b.centerY;
    });
    QVector<ReferenceTable> tables;
    for (const PdfTableGrid& grid : grids) {
        QStringList lines;
        bool hasText = false;
        for (const auto& row : grid.rows) {
            QStringList cells;
            for (const fz_rect cell : row) {
                const QString cellText = referenceCellText(cell, glyphs);
                hasText |= !cellText.isEmpty();
                QString escaped = escapeInline(referenceCleanup(cellText));
                cells.append(escaped.replace(QChar(0x000B), QStringLiteral("<br>")));
            }
            lines.append(QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
        }
        if (!hasText)
            continue;
        const int rows = static_cast<int>(grid.rows.size());
        const int columns = static_cast<int>(grid.rows.front().size());
        lines.insert(1, QStringLiteral("|") + QStringLiteral(" --- |").repeated(columns));
        tables.append(ReferenceTable{
            grid.bounds, lines.join(QLatin1Char('\n')),
            {{QStringLiteral("bbox"), bboxJson(grid.bounds)},
             {QStringLiteral("rows"), rows}, {QStringLiteral("cols"), columns}}});
    }
    return tables;
}

QByteArray referenceImageBytes(fz_context* ctx, fz_image* image, QString* extension, QString* error)
{
    fz_buffer* buffer = nullptr;
    int type = FZ_IMAGE_PNG;
    fz_var(buffer);
    fz_var(type);
    fz_try(ctx)
    {
        const int compressed = fz_compressed_image_type(ctx, image);
        const fz_compressed_buffer* original = fz_compressed_image_buffer(ctx, image);
        if (!original || compressed < FZ_IMAGE_BMP || compressed == FZ_IMAGE_JBIG2) {
            buffer = fz_new_buffer_from_image_as_png(ctx, image, fz_default_color_params);
        } else {
            type = compressed;
            if (type == FZ_IMAGE_JPEG && image->n == 4)
                buffer = fz_new_buffer_from_image_as_jpeg(ctx, image, fz_default_color_params, 95, 1);
            else
                buffer = fz_keep_buffer(ctx, original->buffer);
        }
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx));
        return {};
    }
    unsigned char* raw = nullptr;
    const auto size = fz_buffer_storage(ctx, buffer, &raw);
    const QByteArray bytes(reinterpret_cast<const char*>(raw), static_cast<qsizetype>(size));
    fz_drop_buffer(ctx, buffer);
    switch (type) {
    case FZ_IMAGE_JPEG: *extension = QStringLiteral("jpeg"); break;
    case FZ_IMAGE_JPX: *extension = QStringLiteral("jp2"); break;
    case FZ_IMAGE_JXR: *extension = QStringLiteral("jxr"); break;
    default: *extension = QString::fromLatin1(fz_image_type_name(type)); break;
    }
    return bytes;
}

QByteArray referencePreview(const ReferencePage& page, QString* error, int dpi)
{
    const float zoom = dpi / 72.0f;
    const fz_matrix transform = fz_scale(zoom, zoom);
    const fz_rect raster = fz_transform_rect(page.bounds, transform);
    const double width = std::ceil(raster.x1) - std::floor(raster.x0);
    const double height = std::ceil(raster.y1) - std::floor(raster.y0);
    // 逐页限制解码内存，避免超大纸面或 DPI 使进程无法完成原子写入。
    if (!(width > 0 && height > 0 && width * height <= 64000000.0)) {
        *error = QCoreApplication::translate("PdfToMarkdown", "页面栅格超过 6400 万像素，请降低 DPI");
        return {};
    }
    fz_context* ctx = page.ctx;
    fz_display_list* display = nullptr;
    fz_pixmap* pixmap = nullptr;
    fz_buffer* buffer = nullptr;
    fz_var(display);
    fz_var(pixmap);
    fz_var(buffer);
    fz_try(ctx)
    {
        display = fz_new_display_list_from_page(ctx, page.page);
        pixmap = fz_new_pixmap_from_display_list(ctx, display, transform, fz_device_rgb(ctx), 0);
        fz_set_pixmap_resolution(ctx, pixmap, dpi, dpi);
        buffer = fz_new_buffer_from_pixmap_as_png(ctx, pixmap, fz_default_color_params);
    }
    fz_always(ctx)
    {
        fz_drop_pixmap(ctx, pixmap);
        fz_drop_display_list(ctx, display);
    }
    fz_catch(ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx));
        return {};
    }
    unsigned char* raw = nullptr;
    const auto size = fz_buffer_storage(ctx, buffer, &raw);
    const QByteArray bytes(reinterpret_cast<const char*>(raw), static_cast<qsizetype>(size));
    fz_drop_buffer(ctx, buffer);
    return bytes;
}

QByteArray MarkdownExporter::renderReferencePreview(int index, int dpi, QString* error)
{
    // Image extraction can seed MuPDF's decoded-image cache at a different
    // resolution (notably for JPEG2000). Render in a separate document/store.
    if (!m_previewDoc && !openContext(&m_previewCtx, &m_previewDoc, error))
        return {};
    ReferencePage page(m_previewCtx);
    fz_try(m_previewCtx)
    {
        page.page = fz_load_page(m_previewCtx, m_previewDoc, index);
        page.bounds = fz_bound_page(m_previewCtx, page.page);
    }
    fz_catch(m_previewCtx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(m_previewCtx));
        return {};
    }
    return referencePreview(page, error, dpi);
}

QJsonObject referenceMetadata(fz_context* ctx, fz_document* doc, QJsonArray* warnings)
{
    struct Field { const char* name; const char* key; };
    static const Field fields[] = {
        {"format", FZ_META_FORMAT}, {"title", FZ_META_INFO_TITLE}, {"author", FZ_META_INFO_AUTHOR},
        {"subject", FZ_META_INFO_SUBJECT}, {"keywords", FZ_META_INFO_KEYWORDS},
        {"creator", FZ_META_INFO_CREATOR}, {"producer", FZ_META_INFO_PRODUCER},
        {"creationDate", FZ_META_INFO_CREATIONDATE}, {"modDate", FZ_META_INFO_MODIFICATIONDATE},
        {"trapped", "info:Trapped"}, {"encryption", FZ_META_ENCRYPTION}
    };
    QJsonObject metadata;
    for (const Field& field : fields) {
        int length = 0;
        fz_var(length);
        fz_try(ctx)
        {
            length = fz_lookup_metadata(ctx, doc, field.key, nullptr, 0);
        }
        fz_catch(ctx)
        {
            warnings->append(QCoreApplication::translate("PdfToMarkdown", "PDF 元数据读取失败：%1").arg(QCoreApplication::translate("PdfToMarkdown", fz_caught_message(ctx))));
        }
        if (length <= 1)
            continue;
        QByteArray value(length, '\0');
        fz_try(ctx)
        {
            fz_lookup_metadata(ctx, doc, field.key, value.data(), static_cast<size_t>(length));
        }
        fz_catch(ctx)
        {
            continue;
        }
        const QString text = QString::fromUtf8(value.constData());
        if (QString::fromLatin1(field.key) != QStringLiteral(FZ_META_ENCRYPTION) || text != QStringLiteral("None"))
            metadata.insert(QString::fromLatin1(field.name), text);
    }
    return metadata;
}

void referenceOutlineEntries(fz_context* ctx, fz_document* doc, const fz_outline* root,
                             int level, QStringList& items, QJsonArray& records)
{
    for (const fz_outline* item = root; item; item = item->next) {
        const QString title = referenceCleanup(QString::fromUtf8(item->title ? item->title : ""));
        if (!title.isEmpty()) {
            const int page = fz_page_number_from_location(ctx, doc, item->page);
            const int target = page >= 0 ? page + 1 : -1;
            records.append(QJsonObject{{QStringLiteral("level"), level},
                                       {QStringLiteral("title"), title},
                                       {QStringLiteral("page"), target}});
            const QString indent((level - 1) * 2, QLatin1Char(' '));
            items.append(indent + (target > 0
                ? QStringLiteral("- [%1](#page-%2)").arg(escapeInline(title)).arg(target)
                : QStringLiteral("- ") + escapeInline(title)));
        }
        if (item->down)
            referenceOutlineEntries(ctx, doc, item->down, std::min(level + 1, 6), items, records);
    }
}

bool writeReferenceBytes(QIODevice& file, const QByteArray& bytes, QString* error)
{
    if (file.write(bytes) == bytes.size())
        return true;
    *error = QCoreApplication::translate("PdfToMarkdown", "写入失败：%1").arg(file.errorString());
    return false;
}

bool writeReferenceFile(const QString& path, const QByteArray& bytes, QString* error)
{
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit())
        return true;
    *error = QCoreApplication::translate("PdfToMarkdown", "保存失败：%1\n%2").arg(path, file.errorString());
    return false;
}

bool MarkdownExporter::saveReferenceAsset(const QString& name, const QByteArray& bytes,
                                           const QString& kind, QJsonArray& assets, QString* error)
{
    if (m_assetsDir.isEmpty() && !createAssetsDirectory(error))
        return false;
    const QString path = QDir(m_assetsDir).filePath(name);
    m_createdAssets.append(path);
    if (!writeReferenceFile(path, bytes, error))
        return false;
    if (m_options.manifest && !kind.isEmpty()) {
        assets.append(QJsonObject{{QStringLiteral("file"), name}, {QStringLiteral("kind"), kind},
                                  {QStringLiteral("bytes"), static_cast<qint64>(bytes.size())},
                                  {QStringLiteral("sha256"), QString::fromLatin1(
                                       QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())}});
    }
    return true;
}

bool MarkdownExporter::saveVectorSnapshot(QString* error)
{
    const QFileInfo output(m_markdownPath);
    if (!QDir().mkpath(output.absolutePath())) {
        *error = QCoreApplication::translate("PdfToMarkdown", "无法创建输出目录：%1").arg(output.absolutePath());
        return false;
    }
    if (!createAssetsDirectory(error))
        return false;

    // The complete PDF preserves document-level objects, signatures and
    // encryption. Extract text and render previews from this same snapshot.
    const QString name = QStringLiteral("layout-vector.pdf");
    const QString path = QDir(m_assetsDir).filePath(name);
    QFile source(m_pdfPath);
    QSaveFile target(path);
    if (!source.open(QIODevice::ReadOnly) || !target.open(QIODevice::WriteOnly)) {
        *error = source.isOpen() ? target.errorString() : source.errorString();
        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray block(1024 * 1024, Qt::Uninitialized);
    qint64 size = 0;
    for (;;) {
        const qint64 count = source.read(block.data(), block.size());
        if (count < 0) {
            *error = source.errorString();
            return false;
        }
        if (count == 0)
            break;
        if (target.write(block.constData(), count) != count) {
            *error = target.errorString();
            return false;
        }
        hash.addData(QByteArrayView(block.constData(), count));
        size += count;
    }
    if (!target.commit()) {
        *error = target.errorString();
        return false;
    }
    m_createdAssets.append(path);
    m_vectorPath = path;
    m_vectorRecord = {{QStringLiteral("file"), name}, {QStringLiteral("kind"), QStringLiteral("fixed-vector")},
                      {QStringLiteral("bytes"), size},
                      {QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex())}};
    return true;
}

QString MarkdownExporter::referenceAssetUrl(const QString& name) const
{
    const QString directory = QString::fromLatin1(QUrl::toPercentEncoding(m_assetsRelative));
    return directory + QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(name));
}

bool MarkdownExporter::runWithoutOcr(MarkdownExportResult* result, QString* error)
{
    struct Statistics {
        int blocks = 0;
        int images = 0;
        int tables = 0;
        int links = 0;
        int scanned = 0;
        int chrome = 0;
    } stats;
    QJsonArray pageRecords;
    QJsonArray assetRecords;
    QJsonArray tocRecords;
    QJsonArray warnings;
    auto warn = [&warnings](const QString& message) {
        if (!warnings.contains(QJsonValue(message)))
            warnings.append(message);
    };

    QHash<int, qsizetype> sizeCounts;
    QVector<int> sizeOrder;
    QHash<QString, int> chromeCounts;
    int sampled = 0;
    constexpr int sampleLimit = 40;
    const int total = m_pageCount * 2;
    const int step = std::max(1, m_pageCount / sampleLimit);
    if (!emitProgress(0, total, error))
        return false;
    for (int index = 0; index < m_pageCount; ++index) {
        if (sampled < sampleLimit && index % step == 0) {
            ReferencePage page(m_ctx);
            QString detail;
            if (readReferencePage(m_doc, index, page, &detail) && page.textError.isEmpty()) {
                ++sampled;
                FontStyleCache fonts;
                const double height = page.bounds.y1 - page.bounds.y0;
                for (const auto* block : page.blocks) {
                    if (block->type != FZ_STEXT_BLOCK_TEXT)
                        continue;
                    QStringList text;
                    for (auto* line = block->u.t.first_line; line; line = line->next) {
                        for (const ReferenceSpan& span : referenceSpans(m_ctx, line, fonts)) {
                            const QString part = span.text.trimmed();
                            if (part.isEmpty())
                                continue;
                            const int key = qRound(rounded(span.size, 1) * 10);
                            if (!sizeCounts.contains(key))
                                sizeOrder.append(key);
                            sizeCounts[key] += part.toUcs4().size();
                            if (!m_options.keepChrome && inChromeBand(block->bbox, height))
                                text.append(part);
                        }
                    }
                    const QString key = referenceChromeKey(text.join(QLatin1Char(' ')));
                    if (!key.isEmpty())
                        ++chromeCounts[key];
                }
            }
        }
        if (!emitProgress(index + 1, total, error))
            return false;
    }
    double body = 11.0;
    qsizetype largest = 0;
    for (const int key : sizeOrder) {
        if (sizeCounts.value(key) > largest) {
            body = key ? key / 10.0 : 11.0;
            largest = sizeCounts.value(key);
        }
    }
    QSet<QString> chrome;
    if (sampled >= 3 && !m_options.keepChrome) {
        const int threshold = std::max(3, static_cast<int>(sampled * 0.4));
        for (auto it = chromeCounts.cbegin(); it != chromeCounts.cend(); ++it) {
            if (it.value() >= threshold)
                chrome.insert(it.key());
        }
    }
    QStringList parts;
    if (m_options.tableOfContents) {
        fz_outline* outline = nullptr;
        fz_var(outline);
        fz_try(m_ctx)
        {
            outline = fz_load_outline(m_ctx, m_doc);
        }
        fz_catch(m_ctx)
        {
            warn(QCoreApplication::translate("PdfToMarkdown", "目录读取失败: %1").arg(QCoreApplication::translate("PdfToMarkdown", fz_caught_message(m_ctx))));
        }
        if (outline) {
            QStringList items;
            referenceOutlineEntries(m_ctx, m_doc, outline, 1, items, tocRecords);
            fz_drop_outline(m_ctx, outline);
            if (!items.isEmpty())
                parts << QString() << QCoreApplication::translate("PdfToMarkdown", "## 目录") << QString() << items.join(QLatin1Char('\n'));
        }
    }

    const QFileInfo output(m_markdownPath);
    if (!QDir().mkpath(output.absolutePath())) {
        *error = QCoreApplication::translate("PdfToMarkdown", "无法创建输出目录：%1").arg(output.absolutePath());
        return false;
    }
    QSaveFile markdown(output.absoluteFilePath());
    if (!markdown.open(QIODevice::WriteOnly)) {
        *error = QCoreApplication::translate("PdfToMarkdown", "无法写入：%1\n%2").arg(output.absoluteFilePath(), markdown.errorString());
        return false;
    }
    if (m_options.manifest && m_assetsDir.isEmpty() && !createAssetsDirectory(error))
        return false;

    const QString preferred = output.completeBaseName() + QStringLiteral("_images");
    const auto writeHeader = [&] {
        const QString header = QStringLiteral("<!-- qtnp_pdf2md v2 source=\"%1\" assets=\"%2\" body_size=%3 -->")
            .arg(QFileInfo(m_pdfPath).fileName(), m_assetsDir.isEmpty() ? preferred : m_assetsRelative,
                 QString::number(body, 'f', 1));
        return writeReferenceBytes(markdown, header.toUtf8(), error);
    };

    // 不生成清单时，必须等到实际导出图片才知道本次使用的资源目录名。
    // 将正文暂存到磁盘，使内存占用只随当前页面正文增长。
    const bool deferredHeader = !m_options.manifest && (m_options.images || m_options.renderEmptyPages);
    QTemporaryFile bodyFile(output.dir().filePath(QStringLiteral(".pdfer-XXXXXX")));
    QIODevice* bodyOutput = &markdown;
    if (deferredHeader) {
        if (!bodyFile.open()) {
            *error = QCoreApplication::translate("PdfToMarkdown", "无法暂存 Markdown：%1").arg(bodyFile.errorString());
            return false;
        }
        bodyOutput = &bodyFile;
    } else if (!writeHeader()) {
        return false;
    }
    const auto writeParts = [&](const QStringList& items) {
        return items.isEmpty() || writeReferenceBytes(*bodyOutput,
            (QStringLiteral("\n\n") + items.join(QStringLiteral("\n\n"))).toUtf8(), error);
    };
    if (!writeParts(parts))
        return false;

    QHash<QByteArray, QString> images;
    for (int index = 0; index < m_pageCount; ++index) {
        const int number = index + 1;
        ReferencePage page(m_ctx);
        FontStyleCache fonts;
        if (!readReferencePage(m_doc, index, page, error))
            return false;
        if (!page.textError.isEmpty())
            warn(QCoreApplication::translate("PdfToMarkdown", "第 %1 页文本提取失败: %2").arg(number).arg(page.textError));
        const bool composite = m_options.images && page.clippedImage;

        QString detail;
        const auto links = referenceLinks(m_doc, page, &detail);
        if (!detail.isEmpty())
            warn(QCoreApplication::translate("PdfToMarkdown", "第 %1 页链接读取失败: %2").arg(number).arg(detail));
        detail.clear();
        const auto tables = m_options.tables ? referenceTables(page, &detail) : QVector<ReferenceTable>();
        if (!detail.isEmpty())
            warn(QCoreApplication::translate("PdfToMarkdown", "第 %1 页表格识别失败: %2").arg(number).arg(detail));

        stats.links += static_cast<int>(links.size());
        stats.tables += static_cast<int>(tables.size());

        const double width = page.bounds.x1 - page.bounds.x0;
        const double height = page.bounds.y1 - page.bounds.y0;
        QJsonObject record;
        if (m_options.manifest) {
            QJsonArray linkRecords;
            for (const ReferenceLink& link : links)
                linkRecords.append(link.record);
            QJsonArray tableRecords;
            for (const ReferenceTable& table : tables)
                tableRecords.append(table.record);
            record = {{QStringLiteral("index"), number},
                      {QStringLiteral("width"), rounded(width, 3)},
                      {QStringLiteral("height"), rounded(height, 3)},
                      {QStringLiteral("rotation"), page.rotation},
                      {QStringLiteral("links"), linkRecords}, {QStringLiteral("tables"), tableRecords}};
        }
        QJsonArray blockRecords;
        QStringList blocks;
        int imageIndex = 0;
        qsizetype textChars = 0;
        double imageArea = 0;
        static const QRegularExpression ignoredCharacters(
            QStringLiteral(R"([\s`*_#\[()>~$\\|\-])"), QRegularExpression::UseUnicodePropertiesOption);
        for (const auto* block : page.blocks) {
            if (block->type == FZ_STEXT_BLOCK_TEXT) {
                if (std::any_of(tables.cbegin(), tables.cend(), [block](const ReferenceTable& table) {
                    return rectOverlapRatio(block->bbox, table.bbox) >= 0.5f;
                })) {
                    continue;
                }
                auto text = renderReferenceText(m_ctx, block, fonts, body, links);
                if (!text.markdown.isEmpty()) {
                    ++stats.blocks;
                    if (inChromeBand(block->bbox, height) && chrome.contains(referenceChromeKey(text.plain))) {
                        text.record.insert(QStringLiteral("chrome"), true);
                        ++stats.chrome;
                    } else {
                        textChars += text.plain.remove(ignoredCharacters).toUcs4().size();
                        blocks.append(text.markdown);
                    }
                }
                if (m_options.manifest)
                    blockRecords.append(text.record);
                continue;
            }
            ++imageIndex;
            imageArea += rectArea(block->bbox);
            QJsonObject imageRecord{{QStringLiteral("bbox"), bboxJson(block->bbox)},
                                    {QStringLiteral("type"), QStringLiteral("image")}};
            if (m_options.images && !composite && block->u.i.image) {
                fz_image* image = block->u.i.image;
                QString ext;
                detail.clear();
                const QByteArray bytes = referenceImageBytes(m_ctx, image, &ext, &detail);
                if (!detail.isEmpty())
                    warn(QCoreApplication::translate("PdfToMarkdown", "第 %1 页图片提取失败: %2").arg(number).arg(detail));
                if (!bytes.isEmpty()) {
                    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha1);
                    QString name = images.value(digest);
                    if (name.isEmpty()) {
                        name = QStringLiteral("image-p%1-%2.%3").arg(number).arg(imageIndex).arg(ext);
                        if (!saveReferenceAsset(name, bytes, QStringLiteral("image"), assetRecords, error))
                            return false;
                        images.insert(digest, name);
                    }
                    imageRecord.insert(QStringLiteral("asset"), name);
                    imageRecord.insert(QStringLiteral("width"), image->w);
                    imageRecord.insert(QStringLiteral("height"), image->h);
                    blocks.append(QStringLiteral("![](%1)").arg(referenceAssetUrl(name)));
                    ++stats.images;
                }
            }
            if (m_options.manifest)
                blockRecords.append(imageRecord);
        }
        for (const ReferenceTable& table : tables)
            blocks.append(table.markdown);
        const double area = width * height;
        const double imageRatio = area <= 0 ? 0 : std::min(1.0, imageArea / area);
        if (textChars < 20 && (imageRatio >= 0.4 || textChars == 0) && tables.isEmpty()) {
            ++stats.scanned;
            if (m_options.manifest)
                record.insert(QStringLiteral("scanned"), true);
            blocks.append(QCoreApplication::translate("PdfToMarkdown", "> **扫描/无文本页：** 未提取到足够的可搜索文字；如需识别，请使用 OCR。"));
            if (m_options.renderEmptyPages && !composite && m_options.visualDpi > 0) {
                blocks.append(QCoreApplication::translate("PdfToMarkdown", "![扫描页 %1](%2)").arg(number).arg(
                    referenceAssetUrl(QStringLiteral("layout-page-%1.png").arg(number))));
            } else if (m_options.renderEmptyPages && !composite) {
                detail.clear();
                const QByteArray bytes = renderReferencePreview(index, 108, &detail);
                if (!detail.isEmpty())
                    warn(QCoreApplication::translate("PdfToMarkdown", "第 %1 页预览渲染失败: %2").arg(number).arg(detail));
                if (!bytes.isEmpty()) {
                    const QString name = QStringLiteral("scanned-page-%1.png").arg(number);
                    if (!saveReferenceAsset(name, bytes, QStringLiteral("page-preview"), assetRecords, error))
                        return false;
                    blocks.append(QCoreApplication::translate("PdfToMarkdown", "![扫描页 %1](%2)").arg(number).arg(referenceAssetUrl(name)));
                }
            }
        }
        if (m_options.visualDpi > 0 || composite) {
            detail.clear();
            const int dpi = m_options.visualDpi > 0 ? m_options.visualDpi : 144;
            const QByteArray bytes = renderReferencePreview(index, dpi, &detail);
            if (bytes.isEmpty()) {
                *error = QCoreApplication::translate("PdfToMarkdown", "第 %1 页版面渲染失败：%2").arg(number).arg(detail);
                return false;
            }
            const QString name = (m_options.visualDpi > 0 ? QStringLiteral("layout-page-%1.png")
                                                          : QStringLiteral("composite-page-%1.png")).arg(number);
            const QString kind = m_options.visualDpi > 0 ? QStringLiteral("fixed-page")
                                                        : QStringLiteral("composite-page");
            if (!saveReferenceAsset(name, bytes, kind, assetRecords, error))
                return false;
            if (m_options.manifest) {
                record.insert(QStringLiteral("page_preview"), QJsonObject{
                    {QStringLiteral("file"), name}, {QStringLiteral("dpi"), dpi},
                    {QStringLiteral("width_pt"), width}, {QStringLiteral("height_pt"), height}});
            }
            if (composite) {
                // A composed page already includes the labels, captions and text.
                // Keep their structured records in the manifest without doubling the visible content.
                if (m_options.manifest) {
                    record.insert(QStringLiteral("image_composite"), true);
                    record.insert(QStringLiteral("extracted_markdown"), blocks.join(QStringLiteral("\n\n")));
                }
                blocks = {QCoreApplication::translate("PdfToMarkdown", "![第 %1 页合成版面](%2)").arg(number).arg(referenceAssetUrl(name))};
                ++stats.images;
            }
        }
        if (m_options.manifest) {
            record.insert(QStringLiteral("blocks"), blockRecords);
            record.insert(QStringLiteral("text_chars"), static_cast<qint64>(textChars));
            record.insert(QStringLiteral("image_area_ratio"), rounded(imageRatio, 3));
            pageRecords.append(record);
        }
        QStringList pageParts;
        if (m_options.pageBreaks && number > 1)
            pageParts << QString() << QStringLiteral("---");
        pageParts << QString() << QStringLiteral("<a id=\"page-%1\"></a>").arg(number)
                  << QStringLiteral("<!-- page:%1 size=%2x%3 -->").arg(number).arg(width, 0, 'f', 2).arg(height, 0, 'f', 2)
                  << QString() << blocks;
        if (!writeParts(pageParts) || !emitProgress(m_pageCount + number, total, error))
            return false;
    }

    if (stats.scanned)
        warn(QCoreApplication::translate("PdfToMarkdown", "%1 页未提取到可搜索文字，建议先做 OCR").arg(stats.scanned));
    if (stats.chrome)
        warn(QCoreApplication::translate("PdfToMarkdown", "已移除 %1 处重复页眉/页脚（如需保留请加 --keep-chrome）").arg(stats.chrome));
    const QJsonObject statistics{
        {QStringLiteral("pages"), m_pageCount}, {QStringLiteral("text_blocks"), stats.blocks},
        {QStringLiteral("images"), stats.images}, {QStringLiteral("tables"), stats.tables},
        {QStringLiteral("links"), stats.links}, {QStringLiteral("scanned_pages"), stats.scanned},
        {QStringLiteral("chrome_blocks"), stats.chrome},
        {QStringLiteral("toc_entries"), static_cast<qint64>(tocRecords.size())}};
    if (m_options.manifest) {
        if (m_options.vectorPages)
            assetRecords.append(m_vectorRecord);
        const QJsonObject metadata = referenceMetadata(m_ctx, m_doc, &warnings);
        QJsonObject manifest{
            {QStringLiteral("version"), 2}, {QStringLiteral("generator"), QStringLiteral("qtnp_pdf2md")},
            {QStringLiteral("source"), QFileInfo(m_pdfPath).fileName()}, {QStringLiteral("assets_dir"), m_assetsRelative},
            {QStringLiteral("page_count"), m_pageCount}, {QStringLiteral("metadata"), metadata},
            {QStringLiteral("toc"), tocRecords}, {QStringLiteral("pages"), pageRecords},
            {QStringLiteral("assets"), assetRecords}, {QStringLiteral("body_font_size"), body},
            {QStringLiteral("stats"), statistics}, {QStringLiteral("warnings"), warnings}};
        if (m_options.vectorPages)
            manifest.insert(QStringLiteral("vector_layout"), m_vectorRecord.value(QStringLiteral("file")));
        if (!saveReferenceAsset(QStringLiteral("_manifest.json"), QJsonDocument(manifest).toJson(),
                                QString(), assetRecords, error)) {
            return false;
        }
    }
    if (deferredHeader) {
        if (!writeHeader())
            return false;
        if (!bodyFile.seek(0)) {
            *error = QCoreApplication::translate("PdfToMarkdown", "无法读取暂存的 Markdown：%1").arg(bodyFile.errorString());
            return false;
        }
        while (!bodyFile.atEnd()) {
            const QByteArray chunk = bodyFile.read(64 * 1024);
            if (chunk.isEmpty()) {
                *error = QCoreApplication::translate("PdfToMarkdown", "无法读取暂存的 Markdown：%1").arg(bodyFile.errorString());
                return false;
            }
            if (!writeReferenceBytes(markdown, chunk, error))
                return false;
        }
    }
    if (!writeReferenceBytes(markdown, QByteArray("\n"), error))
        return false;
    if (!markdown.commit()) {
        *error = QCoreApplication::translate("PdfToMarkdown", "保存失败：%1\n%2").arg(output.absoluteFilePath(), markdown.errorString());
        return false;
    }
    m_committed = true;
    if (result) {
        *result = MarkdownExportResult{};
        result->pageCount = m_pageCount;
        result->imageCount = stats.images;
        result->statistics = statistics;
        result->assetsDirectory = m_assetsDir;
        for (const auto& warning : warnings)
            result->warnings.append(warning.toString());
    }
    return true;
}


bool MarkdownExporter::run(MarkdownExportResult* result, QString* error)
{
    error->clear();

    if (m_options.vectorPages && !saveVectorSnapshot(error))
        return false;
    if (!openContext(&m_ctx, &m_doc, error))
        return false;

    int pages = 0;

    fz_try(m_ctx)
    {
        pages = fz_count_pages(m_ctx, m_doc);
    }
    fz_catch(m_ctx)
    {
        *error = QCoreApplication::translate("PdfToMarkdown", fz_caught_message(m_ctx));
        return false;
    }

    if (pages <= 0 && m_ocr.enabled) {
        *error = QCoreApplication::translate("PdfToMarkdown", "PDF 没有可转换的页面");
        return false;
    }

    m_pageCount = pages;
    if (!m_ocr.enabled)
        return runWithoutOcr(result, error);

    m_ocrLanguage = m_ocr.language.toUtf8();
    const int totalSteps = pages * 2;
    m_ocrProgressTotal = totalSteps;
    if (!emitProgress(0, totalSteps, error))
        return false;

    const QFileInfo output(m_markdownPath);
    if (!QDir().mkpath(output.absolutePath())) {
        *error = QCoreApplication::translate("PdfToMarkdown", "无法创建输出目录：%1").arg(output.absolutePath());
        return false;
    }
    QSaveFile file(output.absoluteFilePath());
    if (!file.open(QIODevice::WriteOnly)) {
        *error = QCoreApplication::translate("PdfToMarkdown", "无法写入：%1\n%2").arg(output.absoluteFilePath(), file.errorString());
        return false;
    }
    // 第一遍判断页面来源，并从文字层页取得标题与重复页眉页脚的判定数据。
    for (int i = 0; i < pages; ++i) {
        if (!analyzePage(m_ctx, m_doc, i, error) || !emitProgress(i + 1, totalSteps, error))
            return false;
    }

    if (m_textLayerPages >= 2) {
        const int threshold = std::max(2, static_cast<int>((m_textLayerPages * 3LL + 4) / 5));
        for (auto it = m_edgeLineCounts.cbegin(); it != m_edgeLineCounts.cend(); ++it) {
            if (it.value() >= threshold)
                m_repeatedEdgeLines.insert(it.key());
        }
    }

    // 第二遍识别需要 OCR 的页面并立即写出，使识别数据只保留当前页。
    const QString toc = tableOfContents();
    if (!toc.isEmpty() && !writeReferenceBytes(file, (toc + QStringLiteral("\n\n")).toUtf8(), error))
        return false;

    for (int i = 0; i < pages; ++i) {
        m_ocrProgressDone = pages + i;
        QString pageMarkdown;
        if (!renderPage(m_ctx, m_doc, i, &pageMarkdown, error))
            return false;

        QString chunk = QStringLiteral("<a id=\"page-%1\"></a>\n").arg(i + 1);
        const QSizeF pageSize = m_pageSizes.value(i);
        if (pageSize.isValid() && pageSize.width() > 0 && pageSize.height() > 0) {
            chunk += QStringLiteral("<!-- page:%1 size=%2x%3 -->\n")
                         .arg(i + 1)
                         .arg(pageSize.width(), 0, 'f', 2)
                         .arg(pageSize.height(), 0, 'f', 2);
        }
        const QString body = pageMarkdown.trimmed();
        if (!body.isEmpty())
            chunk += QLatin1Char('\n') + body;
        chunk += (i + 1 < pages ? QStringLiteral("\n\n") : QStringLiteral("\n"));
        if (!writeReferenceBytes(file, chunk.toUtf8(), error) ||
            !emitProgress(pages + i + 1, totalSteps, error))
            return false;
    }

    if (!file.commit()) {
        *error = QCoreApplication::translate("PdfToMarkdown", "保存失败：%1").arg(file.errorString());
        return false;
    }
    m_committed = true;

    if (result) {
        *result = MarkdownExportResult{};
        result->pageCount = pages;
        result->imageCount = m_imageIndex;
        result->ocrPageCount = m_ocrPageCount;
        result->warnings = m_ocrWarnings;
        result->assetsDirectory = m_imageIndex > 0 ? m_assetsDir : QString();
    }

    return true;
}

} // namespace

bool exportPdfToMarkdown(const QString& pdfPath, const QString& markdownPath,
                         const QString& password, const MarkdownProgressFn& progress,
                         MarkdownExportResult* result, QString* error)
{
    return exportPdfToMarkdown(pdfPath, markdownPath, password, OcrOptions{}, progress, result,
                               error);
}

bool exportPdfToMarkdown(const QString& pdfPath, const QString& markdownPath,
                         const QString& password, const OcrOptions& ocr,
                         const MarkdownProgressFn& progress, MarkdownExportResult* result,
                         QString* error)
{
    return exportPdfToMarkdown(pdfPath, markdownPath, password, ocr, MarkdownExportOptions{},
                               progress, result, error);
}

bool exportPdfToMarkdown(const QString& pdfPath, const QString& markdownPath,
                         const QString& password, const OcrOptions& ocr,
                         const MarkdownExportOptions& options,
                         const MarkdownProgressFn& progress,
                         MarkdownExportResult* result, QString* error)
{
    QString dummy;
    if (!error)
        error = &dummy;

    error->clear();

    if (options.vectorPages && options.visualDpi <= 0) {
        *error = QCoreApplication::translate("PdfToMarkdown", "矢量版面导出需要指定 --visual-dpi。");
        return false;
    }
    if (options.visualDpi < 0 || (options.visualDpi > 0 && (ocr.enabled || !options.manifest))) {
        *error = QCoreApplication::translate("PdfToMarkdown", "整页版面导出需要关闭 OCR 并启用 JSON 清单。");
        return false;
    }

    const QFileInfo pdfInfo(pdfPath);
    if (!pdfInfo.exists() || !pdfInfo.isFile() || !pdfInfo.isReadable()) {
        *error = QCoreApplication::translate("PdfToMarkdown", "文件不存在或不可读取：%1").arg(pdfPath);
        return false;
    }

    if (!ocr.enabled && pdfInfo.suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) != 0) {
        *error = QCoreApplication::translate("PdfToMarkdown", "输入必须是现有 PDF 文件");
        return false;
    }

    if (markdownPath.trimmed().isEmpty()) {
        *error = QCoreApplication::translate("PdfToMarkdown", "未指定输出文件");
        return false;
    }

    const QFileInfo outputInfo(markdownPath);
#ifdef Q_OS_WIN
    constexpr auto caseSensitivity = Qt::CaseInsensitive;
#else
    constexpr auto caseSensitivity = Qt::CaseSensitive;
#endif
    if (pdfInfo.absoluteFilePath().compare(outputInfo.absoluteFilePath(), caseSensitivity) == 0 ||
        (!pdfInfo.canonicalFilePath().isEmpty() &&
         pdfInfo.canonicalFilePath().compare(outputInfo.canonicalFilePath(), caseSensitivity) == 0)) {
        *error = QCoreApplication::translate("PdfToMarkdown", "输出文件不能覆盖原始 PDF 文件");
        return false;
    }

    OcrOptions effectiveOcr = ocr;
#ifdef PDFER_HAVE_MUPDF_OCR
    if (effectiveOcr.enabled) {
        effectiveOcr.language = normalizedOcrLanguage(effectiveOcr.language, error);
        if (effectiveOcr.language.isEmpty())
            return false;
    }
#else
    if (effectiveOcr.enabled) {
        *error = QCoreApplication::translate("PdfToMarkdown", "当前版本没有启用 OCR（MuPDF 构建时未包含 Tesseract）。");
        return false;
    }
#endif

    MarkdownExporter exporter(pdfPath, markdownPath, password, effectiveOcr, options, progress);
    return exporter.run(result, error);
}

} // namespace Reader
