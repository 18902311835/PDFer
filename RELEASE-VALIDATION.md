# PDFer 发行验收

[English](RELEASE-VALIDATION.en.md)

各平台构建见 docs/BUILDING.md；发行材料、依赖部署、签名与干净机器验收见 docs/RELEASE.md。
本轮范围与尚未完成项见 PROFESSIONAL_REVIEW.md。随 rc14 源码提供的 Windows 日志中，MarkdownExport 和 OcrExport 超时。

## 原生测试

```sh
cmake --preset <本机目标>
cmake --build --preset <本机目标> --parallel 2
ctest --preset <本机目标>
```

Windows / Mac / Linux / 麒麟必须各自运行，不以其他系统的通过结果代替。
完整构建包括 ReaderSmoke、EditGui、MarkdownExport、OcrExport、PdfEdit；Linux 另外包含 PortableInstall。
关注 `rejectedImportsLeaveSessionUsable` 与 `unicodeModelDirectoryWorks`，并确认 OCR 用例没有因模型缺失而全部跳过。

超时或失败时，保留 `Testing/Temporary/LastTest.log`，并逐项运行 CTest 的详细输出。
Windows 的 `bld.bat` 另外记录 `pdfer-ctest.log`。

```bat
ctest --preset windows-msvc-x64 -VV -R "PDFer[.]MarkdownExport$"
ctest --preset windows-msvc-x64 -VV -R "PDFer[.]OcrExport$"
```

## 安装后的检查

- Windows：tools/check-installed-windows.ps1，使用最终运行时目录和原生 fixture。
- Mac mini：tools/check-installed-macos.sh，分别在 arm64 与 Intel 环境运行。
- Linux / 麒麟：tools/check-installed-linux.sh；便携包还要验证当前用户安装、升级与失败恢复。

检查最终二进制的版本、源码指纹、实际功能和模型；从包内路径运行 OCR。
原子输出、权限拒绝、加密保持、签名文档、中文路径和文件关联需完整验收。

## 文档模式回归

```sh
python -m unittest discover -s tests -p 'test_document_profile.py' -v
python tools/pdfer_document.py --verify book.md --report verification.json
python tools/pdfer_document.py --restore book.md --out restored-original.pdf
```

文档模式回归必须全部通过，覆盖空口令权限、报告保护、完整资源引用和恢复写入失败。
MDView 1.1.1 的 JS 检查及真实文档数据检查（在 MDView 目录执行）：

```sh
node tests/test_document_viewer.cjs
node tests/test_document_book_export.cjs /path/to/book.md export-data-check.json
```

JS 检查使用 DOM 替身，真实 WebView2 与 HTML 图片复制/提交验收见 PROFESSIONAL_REVIEW.md。

## PDF / Word 往返链

```sh
PDFER_NATIVE_CONVERTER=/path/to/pdfer_pdf2md python tests/test_pdf_roundtrip.py -v
python tools/pdf_roundtrip.py pdf-to-md book.pdf --out book-md --converter /path/to/pdfer_pdf2md --visual-dpi 144 --vector-pages
python tools/pdf_roundtrip.py md-to-docx book-md/book-layout.md --out book.docx --fixed-layout
python tools/pdf_roundtrip.py docx-to-pdf book.docx --out book-vector.pdf --vector-pdf
python tools/pdf_roundtrip.py docx-to-pdf book.docx --out book-restored.pdf
python tools/verify_fidelity.py --original book.pdf --bundle book-md --docx book.docx --vector-pdf book-vector.pdf --restored-pdf book-restored.pdf --out acceptance.json
```

工具需要相应 Python / Word 转换依赖。精确恢复核对原始 PDF 字节；固定版面 Word 使用页面 PNG，
不声称公式已经成为可编辑 Word 公式。普通 Word 重排结果另行记录。

更名前导出的 DOCX 私有部件可按 OPC 关系角色读取；更名后的新文件使用 PDFer 私有命名。
回归包含早期私有命名空间的原 PDF 恢复检查，完整性验证仍然保留。

## 双语版回归

在两种语言下检查首页、菜单、工具栏、文件选择、密码与错误弹窗、关于和 F1 说明书。
完成一次「中文填字 → 多笔手绘 → 框选移动 → 撤销／重做 → 保存重开」。
Windows 静态版还须在干净系统从对应源码重建、解包和运行，使用修改后的兼容 Qt 核对重链接路径。
把最终包、源码、依赖和签名的核对结果填入[发行记录](docs/RELEASE-RECORD.md)。
