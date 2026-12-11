# PDFer 开发说明

PDFer 是 GNU AGPL v3 的跨平台 PDF 阅读、OCR、编辑与转换工具。
目标为 Windows x64、Mac mini arm64 / x64、Linux x64 和麒麟 x64 / ARM64。

- `READER/`：工作区、阅读器、导航、文件关联与文档操作。
- `OCR/`：OCR、表格分析、Markdown 导出及命令行转换器。
- `EDIT/`：MuPDF 编辑会话、页面管理、批注与撤销。
- `resources/tessdata/`：中文和英文模型，按 SHA256SUMS 核对。
- `CMakePresets.json`、`tools/`：各平台独立配置、构建、打包和安装检查。

构建与发行的权威说明见 README.md、docs/BUILDING.md、docs/RELEASE.md。
候选版结果、已验证范围和待完成项见 PROFESSIONAL_REVIEW.md。

Qt 6.8+；MuPDF 必须为匹配的 1.27.2 源码、头文件和库。
Windows 由 CMake 编译 MuPDF 自带的 Tesseract / Leptonica；Unix 使用各平台脚本构建共享库。

Windows 静态 Qt 的三个链接前提（本机 kit 实测，缺失时的现象写在括号里）：

- QtPdf 使用的 libjpeg 可能拆成独立的 `Qt6::BundledLibjpeg` 且不经 `Qt6::Pdf` 传递，
  PDFer 与所有使用 QtPdf 的测试都须链接它（否则 LNK2019 `jpeg_*` 未解析）。
- 插件必须显式链接插件库及其 `*_init` 对象库；只调用 `qt_import_plugins()` 不会注册
  平台插件（缺少平台插件时，GUI 进程可能在初始化阶段中止）。
- GUI 测试需要调用 `pdfer_link_static_plugins()`。OCR 测试使用 Qt Core，
  通过同一入口验证 CLI 所需的识别链。
- rc14 随附的 Windows 构建日志记录了两项超时。当前验收要求见 RELEASE-VALIDATION.md。

macOS 的 OCR 与非 OCR、arm64 与 x64 引擎各自放到独立输出目录。

MuPDF 异常基于 setjmp/longjmp；fz_try / fz_always 内不能 return，不能绕过 C++ 对象析构。
在 try 内改变、后续还需读取的局部变量用 fz_var 保护，C 指针通过 fz_always 清理。
Windows 程序和测试必须包含 UTF-8 manifest；模型目录使用 UTF-8 传入 OCR。

编辑按权限、签名字段与原件保护规则执行。QSaveFile 负责原子提交，失败不得覆盖旧目标。
撤销快照与加密副本写入保留加密参数。文件关联自动测试必须使用隔离注册表或临时用户目录。

代码使用 4 空格、Allman 函数括号、C++17；用户可见文本用 tr() 中文。
修复编译告警，针对实际行为添加回归，不使用临时诊断输出来代替验证。
