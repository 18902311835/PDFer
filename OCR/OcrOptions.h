#pragma once

#include <QString>

namespace Reader {

// PDF -> Markdown 导出时的 OCR 配置。
// 只有 enabled 为 true 时才会对「检测为扫描页」的页面调用 Tesseract。
struct OcrOptions
{
    bool enabled = false;
    // 跳过自动检测，对所有页面执行 OCR。
    bool force = false;
    // 渲染页面的分辨率；Tesseract 对 300 DPI 的印刷体效果最好。
    int dpi = 300;
    // Tesseract 语言串，例如 "chi_sim+eng" 或 "eng"。
    QString language = QStringLiteral("chi_sim+eng");
    // tessdata 目录；为空时按运行时规则自动查找。
    QString tessdataPath;
};

} // namespace Reader
