# PDFer Windows 交接

工程名称、构建宏、环境变量、ProgID 和二进制已统一为 PDFer / PDFER / pdfer。
输出为 `build/windows-msvc-x64/PDFer.exe` 与 `pdfer_pdf2md.exe`。

更名前用户提供过静态 Qt + MuPDF + OCR 的五项测试通过结果。
该结果不证明当前更名、manifest 和跨平台改动已经通过 Windows 编译。
本轮必须重新执行 `bld.bat clean`、全部测试和干净机器打包验收。

需重点执行 PdfEdit 的 `rejectedImportsLeaveSessionUsable`，以及 OcrExport 的
`unicodeModelDirectoryWorks`。两个生产 EXE 和测试须带 `pdfer.manifest`。
编译宏、模型环境变量现在使用 `PDFER_` 前缀，不再读取更名前的配置路径。

静态 Qt 与共享 Qt 均有打包入口；共享构建由 windeployqt 部署后再执行包检查。
公开分发所需对应源码、第三方许可与静态重链接材料仍须按实际构建收齐。
详细命令见 docs/BUILDING.md 和 docs/RELEASE.md。
