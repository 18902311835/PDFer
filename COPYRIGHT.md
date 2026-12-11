# 版权与许可

[English](COPYRIGHT.en.md)

**PDFer — 跨平台 PDF 阅读、OCR 与编辑工具**

- 版权所有 © 2026 马德有
- 作者资料：<https://github.com/18902311835>
- 联系邮箱：<1751515413@qq.com>
- 对应源码：与运行时同版本的源码附件；具体下载页由发行材料和 `PDFER_SOURCE_URL` 指定。

原有贡献者署名保留：马德有、DeepSeek（LLM）、Claude Code。
阅读器中的部分代码源自同一作者的 QtNotePad 2.36.2，现于本工程中维护。

本工程保留 **GNU Affero General Public License v3（AGPL v3）** 的开源许可，全文见 LICENSE.txt。
更名不移除原作者版权，也不把第三方组件改成项目自己的许可。

| 组件 | 许可 | 本工程中的形态 |
|---|---|---|
| Qt 6.8+ | 以实际模块许可为准，Qt PDF 可采用 LGPL v3 | 静态或共享；准确版本记录于构建元数据 |
| PDFium 及 Qt 内嵌组件 | 各自原有许可 | 随所用 Qt PDF 构建 |
| MuPDF 1.27.2 | 本开源构建采用 AGPL v3 | Windows 静态；Linux / macOS 共享 |
| Tesseract / Leptonica | Apache-2.0 / BSD 类许可 | MuPDF OCR 启用时使用其准确源码树中的实现 |
| eng / chi_sim 模型 | Apache-2.0 | 本源码与 OCR 运行时包随附 |

准确的第三方版权与许可文本、对应源码、修改与重建/重链接材料须随实际发行准备，见 THIRD_PARTY.md 和 docs/RELEASE.md。
所有贡献者与第三方权利人的原署名均应保留。
