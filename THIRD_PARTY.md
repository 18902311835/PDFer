# PDFer 第三方组件

[English](THIRD_PARTY.en.md)

本工程以 GNU AGPL v3 共享。第三方组件保留各自版权和许可。
源码包包含项目本身与 OCR 模型，外部 Qt / MuPDF 依赖在构建前另行准备。
源码仓库与发行页：<https://github.com/18902311835/PDFer>，发行页 <https://github.com/18902311835/PDFer/releases/tag/v1.0.0>（工程源码、MuPDF 1.27.2 源码与 Qt 6.11.1 源码同页提供）。

| 组件 | 版本依据 | 用途 | 许可 / 文本来源 |
|---|---|---|---|
| Qt | 6.11.1（静态；qtbase + qtwebengine / PDFium） | GUI、PDF、打印、网络与测试 | LGPL v3；对应源码与静态构建配置见发行页 |
| PDFium / Chromium 第三方库 | 随所选 Qt PDF | 阅读与渲染 | PDFium 和实际 Qt PDF 来源中的各组件文本 |
| MuPDF | 固定 1.27.2 | 编辑、批注、打印、文本和 Markdown 导出 | 开源构建 AGPL v3；MuPDF COPYING 与 thirdparty |
| Tesseract | MuPDF 1.27.2 自带 5.5.0 + 补丁 | OCR | Apache-2.0；准确依赖树中的版权/许可 |
| Leptonica | MuPDF 1.27.2 自带 1.85.0 + 补丁 | OCR 图像处理 | BSD 类许可；准确依赖树中的版权/许可 |
| tessdata_fast | 本项目 eng / chi_sim 文件，按 SHA256SUMS 固定 | OCR 语言数据 | Apache-2.0；licenses/Apache-2.0.txt 与模型 NOTICE |
| OpenSSL | 3.6.3（仅 Linux / 麒麟静态 Qt） | TLS 与加密 | Apache-2.0；文本见 THIRD-PARTY-NOTICES/openssl |
| 其他 MuPDF 依赖 | 随准确的 1.27.2 源码 | 字体、图像、颜色等 | freetype、zlib、libjpeg、openjpeg、jbig2dec、lcms2、brotli 等各自原许可 |

Windows 构建静态链接 MuPDF / Tesseract / Leptonica，可使用静态或共享 Qt。
macOS、Linux 与麒麟使用共享 MuPDF；Qt 的形态由所选 kit 决定。
不能把某一平台的链接清单直接当作其他平台的最终依赖清单。

官方依据：[Qt PDF 许可](https://doc.qt.io/qt-6.8/qtpdf-licensing.html)、
[Qt 第三方组件](https://doc.qt.io/qt-6.8/licenses-used-in-qt.html)、
[MuPDF 许可](https://mupdf.readthedocs.io/en/1.27.2/license.html)、
[MuPDF 1.27.2 第三方版本](https://mupdf.readthedocs.io/en/1.27.2/other/third-party.html)。

MuPDF 官方完整源码归档：
<https://casper.mupdf.com/downloads/archive/mupdf-1.27.2-source.tar.gz>

SHA-256：`553867b135303dc4c25ab67c5f234d8e900a0e36e66e8484d99adc05fe1e8737`。
`tools/fetch-mupdf.py` 可校验并解压此归档。

模型来源：<https://github.com/tesseract-ocr/tessdata_fast>。
模型 SHA-256 固定于 resources/tessdata/SHA256SUMS；本轮没有更改其字节。

## 发行前材料

本源码包的 GPL / LGPL / AGPL 与 Apache 文本，不代替全部依赖的准确版权和许可。
使用 `tools/collect-notices.py` 从本次 Qt 与 MuPDF 完整源码收集文本与校验清单，
然后对照实际链接组件与 Qt SBOM 完成审阅，保留依赖对应源码和修改。

1.0.0 发行按 LGPL v3 的源码重建路线提供 Qt 6.11.1 对应源码（qtbase + qtwebengine）与静态构建配置，并随包提供完整第三方许可文本；对象级重链接包未单独提供，用户可依源码与配置重新构建。
如需对象级重链接包，还需应用对象、资源、所需非 Qt 库、link-libs.txt，以及本次生成的 pdfer.manifest。
共享 Qt 发行使用 windeployqt / macdeployqt 或目标系统的兼容运行时，并保留相应材料。
详情见 docs/RELEASE.md。此清单记录工程流程，不作已经完成正式发行许可审阅的结论。

## 翻译源与可选工具

Qt 中文部件翻译从 `resources/i18n/qtbase_zh_CN.ts` 构建。该文件来自
[Qt Translations v6.8.3](https://github.com/qt/qttranslations/blob/v6.8.3/translations/qtbase_zh_CN.ts)，
SHA-256 为 `21c2d863020a5fdd86ddf6c30d3875b37795efb7002b47d623e0e4b8dbea3ce8`。
发行时保存这个上游版本及其适用许可材料。PDFer 英文翻译源文件为 `resources/i18n/pdfer_en.ts`。

CLI 的原版文档模式依赖可选的 Python/PyMuPDF。若随包分发 PyMuPDF，应按其实际版本单独记录许可和对应源码。

1.0.0 发行包内含完整第三方许可文本：Windows 为 `THIRD-PARTY-NOTICES/`，Linux / 麒麟为 `share/doc/pdfer/licenses/third-party/`，由 `tools/collect-notices.py` 从实际 Qt / MuPDF 源码树收集，`NOTICE-MANIFEST.json` 记录逐文件 SHA-256。
