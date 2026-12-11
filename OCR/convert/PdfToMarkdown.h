#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>

#include "OcrOptions.h"

namespace Reader {

// qtnp_pdf2md.py 的导出选项，仅用于未启用 OCR 的转换。
struct MarkdownExportOptions
{
    bool manifest = true;
    bool images = true;
    bool tables = true;
    bool tableOfContents = true;
    bool keepChrome = false;
    bool pageBreaks = false;
    bool renderEmptyPages = false;
    // 0 保持文字层导出。正数为整页 PNG 版面的渲染分辨率。
    int visualDpi = 0;
    bool vectorPages = false;
};

// PDF -> Markdown 转换结果。
struct MarkdownExportResult
{
    int pageCount = 0;
    int imageCount = 0;
    // 实际走 OCR 的页数（仅启用 OCR 时可能非零）。
    int ocrPageCount = 0;
    // 图片或清单实际写入的目录（绝对路径）。没有资源时为空。
    QString assetsDirectory;
    QStringList warnings;
    QJsonObject statistics;
};

// 进度回调：done / total 为页数（内部会分两遍扫描，因此 total 是页数的两倍）。
// 返回 false 表示用户取消。
using MarkdownProgressFn = std::function<bool(int done, int total)>;

// 把 pdfPath 转换为 markdownPath（UTF-8 文本，原子写入）。
// 未启用 OCR 时，图片和清单写入同级的 "<文件名>_images" 目录。
// password 用于加密 PDF，可留空。
// 返回 false 时 error 中给出可读的中文错误信息。
bool exportPdfToMarkdown(const QString& pdfPath, const QString& markdownPath,
                         const QString& password, const MarkdownProgressFn& progress,
                         MarkdownExportResult* result, QString* error);

// 带 OCR 配置的版本。ocr.enabled 为 false 时行为与上面的重载完全一致。
bool exportPdfToMarkdown(const QString& pdfPath, const QString& markdownPath,
                         const QString& password, const OcrOptions& ocr,
                         const MarkdownProgressFn& progress,
                         MarkdownExportResult* result, QString* error);

bool exportPdfToMarkdown(const QString& pdfPath, const QString& markdownPath,
                         const QString& password, const OcrOptions& ocr,
                         const MarkdownExportOptions& options,
                         const MarkdownProgressFn& progress,
                         MarkdownExportResult* result, QString* error);

} // namespace Reader
