# 更新记录 / Changelog

## 1.0.0 发行修订 · 2026-12-10

- 改善高倍率和高 DPI 屏幕上的 PDF 文字清晰度。按屏幕分辨率对可见区域进行超采样，再平滑缩小，以保留中文细笔画。
- Sharpened PDF text at high zoom and on high-DPI displays by supersampling visible regions.

## 1.0.0 · 2026-12-09

### 简体中文

- 支持简体中文和英文界面、应用内提示、弹窗和说明书。语言设置保存后，重新打开 PDFer 生效。
- 支持连续手绘、画笔颜色与粗细、中文写字，以及框选多笔笔迹与文字后整组移动。整组移动可一次撤销或重做。
- 补充中英双语发行、依赖许可、静态 Qt 重建与验收说明。
- 用可再生成的合成中文扫描页替换来源未核实的 OCR 测试样例，保留双页、分条图片与无文字层的覆盖。
- 增加 Windows x64 静态发行附件校验，核对最终 ZIP、对应源码、许可清单和验收记录。

### English

- Added Simplified Chinese and English menus, application dialogs, messages, and user guides. The saved language preference takes effect after reopening PDFer.
- Added continuous freehand drawing, pen color and width, Chinese text placement, and group selection of strokes and text. A group move is one undoable edit.
- Added bilingual release, dependency licensing, static Qt rebuilding, and validation instructions.
- Replaced the Chinese OCR fixture of unverified provenance with reproducible, text-free, two-page synthetic scans stored in strips.
- Added verification of the final Windows x64 static ZIP, matching source, dependency notices, and validation records.
