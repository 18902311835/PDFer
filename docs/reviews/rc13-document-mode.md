# PDFer 1.0.1-rc13 文档模式评审

本轮在 rc12 基础上新增无 OCR 的 PDFer document profile，与 MDView 1.1.0 对接。
用户提供的 541 页整书已完成转换：1,281,915 个原生字形、8,607 条链接记录、181 条目录记录均保留。
541 页原生文字、字形坐标、链接以及 144 DPI 参考图 RGB 像素逐页核对通过。原始 PDF 恢复后的 SHA-256 完全相同。

SVG 经 XML 检查和独立 librsvg/Cairo 渲染：541 页均可渲染，0 解析/渲染失败。
不同渲染器的抗锯齿和色彩处理不同，SVG 不能宣称逐像素一致；原版像素参考模式通过了精确比较。

PDF 文字层本身有 1,065 处非标准字符映射，重排 Markdown 中用 U+XXXX 标签显示，
原始代码和坐标仍在 JSON 内，原版字形仍在页面资源中。普通 Markdown 不等同可编辑的完整 LaTeX。

PDFer CLI 增加 --lossless-document，内嵌同一 Python 转换器；该模式明确要求 Python/PyMuPDF。
MDView 增加按需加载、原生文字选择、全文搜索、目录/页序跳转、原版/矢量/文字切换；Markdown 修改后回退文字视图，防止显示旧原版。

验证范围与使用命令见 docs/DOCUMENT-PROFILE.md。当前没有 Qt/MSVC/CMake 环境，未生成新 EXE。
本地 Chromium 受运行环境限制不能启动；云浏览器不允许 file: 页面。因此浏览器与 Windows WebView2 的实际交互/显示未验证，
不得将 JS 状态测试的 DOM 替身等同于浏览器测试。之前的平台原生发行验收仍未关闭。

---

## 前一候选版评审记录

# PDFer 1.0.1-rc12 正式发行前评审

日期：2026-11-16。基线：本轮提供的完整 PDFer 1.0.1-rc11 源码及 Windows 构建日志。

**结论：已在实际 rc11 源码上修复样例与测试不同步的问题，并完成当前环境可运行的回归；
继续作为候选版，尚未生成 rc12 原生二进制。**

## 本轮发现及修复

日志中的五个失败用例分布在三个 Qt 测试套件中：

| 失败用例 | 已确认的输入问题 | 源码包中的修复 |
| --- | --- | --- |
| EditGui::pageManagerInsertEncryptedSource | 样例加密口令未随更名更新 | 重建加密样例，用户口令为 pdfer |
| EditGui::encryptedDocumentPassword | 同上 | 同上 |
| MarkdownExport::encryptedPdfRequiresPassword | 同上 | 同上 |
| PdfEdit::encryptedUndoKeepsEncryption | 同上 | 同上 |
| MarkdownExport::richPdfConverts | PDF 压缩正文中的标题未更新 | 重建 PDFer 标题，保持字号、粗体与中文文字层 |

完整源码中的生成脚本已经使用新名称，但部分实际 PDF 字节仍是旧内容。
导航和签名字段样例的标题元数据已更新，受限、审阅加密样例的元数据则仍需更新。
因此本轮直接审阅和修复完整源码，没有绕过此前增量包的哈希保护，也没有把旧工程重新命名冒充当前源码。

共更新 8 个需要修复的 PDF：加密样例、富文本及两份批注派生样例、受限与审阅样例、扫描件和混合 OCR 样例。
已经正确的导航与签名字段样例保持原字节。受限/审阅口令、权限、页数、导航和签名字段语义保持不变。
批注保留类型、坐标、顶点、内容、颜色、标志及原始外观流，避免重新生成时漂移或更换图标。

增加 `tools/regenerate-fixtures.py`，在临时目录运行现有生成脚本，并同步生成带批注的派生件。
新增 9 项 Python 样例语义回归；原生 MarkdownExport 的 initTestCase 也会用 Qt PDF 检查标题、口令和页内容。
前者需要 PyMuPDF；后者不增加应用运行时依赖。
CI 的源码任务先运行样例检查，原生构建任务依赖其通过，尽早拦截不一致的二进制样例。

构建改进包括：

- 将 /W4 限定到应用和测试目标，保留第三方目标 /W0，移除日志中 687 条重复告警的冲突来源。
- 将 MuPDF 外部头文件标记为 SYSTEM，保留项目源码告警。
- 将表格单元格变量改为 cellText，消除局部变量遮蔽。
- 静态 Windows Qt 默认限制插件包探测，明确导入桌面所需插件，避免无关插件链触发依赖查找。
  运行时检查所用 Qt 配置是否支持发现保护；不支持则退回原有方式。
  可用 `-DPDFER_LIMIT_QT_PLUGINS=OFF` 关闭此优化。

Qt 插件选择与 MSVC 告警修复均已落实到源码，仍须在真实静态 Qt/MSVC 工具链上确认结果，不能把源码检查当成编译通过。
原有 Windows UTF-8 manifest、源码内容指纹、macOS OCR、Linux/麒麟安装入口及六个目标 preset 均保留。

## 本轮验证

| 检查 | 结果 | 证据边界 |
| --- | --- | --- |
| Python 回归 | 29 项：18 通过、11 跳过，0 失败 | 含新增 9 项样例检查；不是 Qt 原生 CTest |
| 原始包负向验证 | 原始口令、标题、扫描品牌三个问题组均被新检查检出 | 验证检查确实能拦住本轮输入问题 |
| 交叉 PDF 引擎 | pypdf 解密、Poppler 解密/标题提取通过 | 独立于 PyMuPDF；未运行应用自身转换器 |
| 批注保持 | 原始属性和外观流 SHA-256 一致 | 包括重新生成派生样例的回归 |
| Linux 用户安装生命周期 | 通过 | 升级到精简版、模拟失败恢复、保留已有用户文件 |
| Python / Shell 语法 | 15 个 Python、13 个 Shell、2 个 DEB hook 通过 | PowerShell 当前不可用 |
| 配置与资源 | 六个 preset、CI YAML、macOS plist、Windows manifest 解析通过；两份模型原 SHA-256 匹配 | 未运行 CI 或目标平台程序 |
| Windows/macOS/Linux/麒麟原生编译和 CTest | 未执行 | 当前环境缺少 CMake/Ninja、Qt 和目标平台工具链 |

11 个跳过项：8 项需要 PowerShell，2 项需要 CMake，1 项需要原生转换器。
本轮实际跑过的回归数与上轮环境不同，因此不能把此前 19/20 的结果当成本轮结果。

旧产品名称的普通字节扫描不足以覆盖压缩正文、加密元数据和扫描图像。
本轮通过解密、文字提取、元数据检查及独立 OCR 检查覆盖被品牌化的样例，避免再次仅凭字节扫描宣称完成。

## Windows 下一步复验

解压完整源码，在现有工具链环境中运行：

```bat
set RELEASE_VERSION=1.0.1-rc12
bld.bat
```

显式版本号用于覆盖旧构建目录中缓存的候选版本。源码指纹机制刷新应用对象和 autogen。
也可在手动配置时传 `-DPDFER_RELEASE_VERSION=1.0.1-rc12`。

要求 ReaderSmoke、EditGui、MarkdownExport、OcrExport、PdfEdit 五套原生测试全部通过。
特别确认上述五个失败用例、Unicode 模型目录，以及静态 Qt 插件载入与 GUI 启动。
调试导出目录未设置时，dumpFixturesForDebug 的跳过仍属于可选调试行为。

## 正式发行前仍待完成

- 在 Windows、两种 Mac mini、Linux x64、麒麟 x64/ARM64 上完成原生重编及完整 CTest。
- Windows 验证静态/共享 Qt、中文路径、模型随包运行及重链接流程。
- macOS 验证两个 CPU 的 Framework/模型部署、Finder 打开、签名及实际分发所需验收。
- 在对应麒麟版本实机检查依赖、中文字体和安装生命周期，不能由 Ubuntu 代替验收。
- 对照最终链接材料核对依赖版权/许可与源码材料，确认真实公开源码地址后配置 PDFER_SOURCE_URL。
- 最终签名、归档后重新计算校验值，并使用实际分发的包完成干净机器验收。

项目仍按现有 AGPL v3 共享。本轮提供完整 rc12 项目源码，不包含新 EXE，不代为发布正式版。
