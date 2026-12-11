# PDFer

[English](README.en.md) · [更新记录](CHANGELOG.md)

PDFer 是以 GNU AGPL v3 共享的跨平台 PDF 阅读、OCR、原生编辑和 Markdown 导出工具。
当前版本为 **1.0.0**。1.0.0 包含 PDF 版本比较，支持并排查看、定位页面变化与导出比较报告。公开发行流程见 [发行与开源共享](docs/RELEASE.md)。

| 目标平台 | CPU / CMake preset | 程序 | 发行形式 |
|---|---|---|---|
| Windows 10（1903+）/ Windows 11 | x64 / `windows-msvc-x64` | `PDFer.exe` | 静态 Qt 目录包；或部署 Qt DLL 后的目录包 |
| Mac mini，Apple Silicon | arm64 / `macos-arm64` | `PDFer.app` | 含 OCR 模型与依赖的 ZIP |
| Mac mini，Intel | x64 / `macos-x64` | `PDFer.app` | 单独构建的 Intel ZIP |
| Linux x64 | x64 / `linux-x64` | `pdfer` | tar.gz；Debian 兼容系统可制作 DEB |
| 麒麟 x64 | x64 / `kylin-x64` | `pdfer` | 在对应麒麟系统构建的 tar.gz；DEB 仅适用于兼容的发行版 |
| 麒麟 ARM64 | arm64 / `kylin-arm64` | `pdfer` | 在对应麒麟系统构建的 tar.gz |

最低系统要求还受所用 Qt kit 约束。Linux / 麒麟的软件包需要与目标系统的 glibc、Qt 运行时和 CPU 匹配，
不能将 Ubuntu 构建成功当作麒麟验收通过。当前验证状态见 [评审报告](PROFESSIONAL_REVIEW.md)。

## 功能

- 多文档标签、书签、缩略图、查找、文本选择、缩放、打印。
- 通过「文件 → 比较 PDF 版本」查看两版 PDF 的页面外观，定位新增、移除、尺寸或像素变化，并导出 PDF 或 JSON 报告。
- 页面删除、旋转、重排、插入、提取、合并、裁剪与空白页。
- 便笺、高亮、下划线、删除线、波浪线、绘图、印章与批注回复。
- 注解面板可将当前文档的注解和回复导出为 JSON 摘要，包含尚未保存的注解。导出受 PDF 内容复制权限约束。
- 页面操作与批注支持撤销和重做。写入编辑副本时保留加密，并检查密码、复制和编辑权限。带签名的 PDF 受编辑保护。
- PDF → Markdown；扫描页自动 OCR，随包提供中文、英文模型。
- Markdown / Word 往返工具；固定版面使用页面图像，精确恢复使用封存的 PDF，普通 Word 重排另行处理。

在首页选择「界面语言 / Language」，或打开「帮助 → 界面语言」。保存工作并重开 PDFer 即可切换。
操作说明：[简体中文](resources/help/user-guide.zh_CN.html) · [English](resources/help/user-guide.en.html)。

## 构建

需要 CMake 3.21+、Ninja、C++17 工具链、Qt 6.8+（含 Core、Gui、Widgets、Network、Pdf、PdfWidgets、PrintSupport、Test、LinguistTools），
以及完整 MuPDF **1.27.2** 源码（含 thirdparty）。Windows 使用 MSVC 2022 x64。
源码下载辅助脚本需要 Python 3.12；Word 工具需要 Python 3.10+ 及相应可选依赖。

```sh
python tools/fetch-mupdf.py --out _deps
```

下载脚本核对固定 SHA-256，也接受 `--archive` 指定已经下载的官方源码归档。
将 `MUPDF_DIR` 指向解压后的 `mupdf-1.27.2-source`；非系统 Qt 用 `QT_PREFIX` 或 `CMAKE_PREFIX_PATH` 指定。
详细步骤见 [BUILDING.md](docs/BUILDING.md)。

Windows（已有 MSVC 与静态 Qt kit）：

```bat
set MUPDF_DIR=C:\Deps\mupdf-1.27.2-source
set QT_PREFIX=C:\Qt\6.11.1\msvc2022_64-static
bld.bat clean
```

从上一候选版复用构建目录时，先在 `RELEASE_VERSION` 设定本次发行版本，再运行 `bld.bat`，
避免旧 CMake 缓存继续指定上一版本。源码指纹会刷新应用对象与 autogen；仍须运行全部原生测试。

Linux / 麒麟：

```sh
export MUPDF_DIR="$PWD/_deps/mupdf-1.27.2-source"
tools/build-mupdf-ocr-linux.sh "$MUPDF_DIR"
tools/build-linux.sh
# 麒麟构建：PDFER_PLATFORM=kylin tools/build-linux.sh
```

Mac mini（在对应架构的 macOS 上）：

```sh
export MUPDF_DIR="$PWD/_deps/mupdf-1.27.2-source"
tools/build-mupdf-macos.sh "$MUPDF_DIR"
tools/build-macos.sh
```

也可使用 `cmake --preset <名称>`、`cmake --build --preset <名称>` 和 `ctest --preset <名称>`。
Preset 使用 `MUPDF_DIR`，Qt 位置可通过 `-DCMAKE_PREFIX_PATH=...` 补充。
默认构建启用编辑与 OCR；`PDFER_ENABLE_OCR=OFF` 为无 OCR 构建，`PDFER_WITH_MUPDF=OFF` 为 Qt-only 阅读器。

## 发行与验证

```bat
rem Windows：成功重建并通过测试后执行；动态 Qt 构建可传 -QtPrefix
 tools\make-release.bat -WithSource
```

```sh
# 已构建的 Linux / 麒麟目录；按实际 preset 指定 BUILD_DIR
BUILD_DIR="$PWD/build/linux-x64" tools/make-tar-linux.sh
# Mac mini
BUILD_DIR="$PWD/build/macos-arm64" tools/make-release-macos.sh
# 本工程源码包及 SHA-256
python tools/make-source.py
```

[RELEASE.md](docs/RELEASE.md) 说明依赖部署、许可材料、签名与各平台验收。
正式版必须重新构建和验收，不能只重命名候选版文件。`--version` 和 `--source-sha256` 可用于核对构建身份。

## 开源与源码

项目保留 GNU AGPL v3 许可，全文见 [LICENSE.txt](LICENSE.txt)，原作者版权见 [COPYRIGHT.md](COPYRIGHT.md)。
第三方组件各自保留原许可，见 [THIRD_PARTY.md](THIRD_PARTY.md)。
运行时、同版本项目源码、准确的依赖源码/修改及所需重链接材料应作为同一发行的材料提供。

源码仓库与发行页：<https://github.com/18902311835/PDFer>（发行版 <https://github.com/18902311835/PDFer/releases/tag/v1.0.0>）。官方二进制、同版本工程源码、MuPDF / Qt 源码与第三方许可材料在同一发行页提供。贡献方法见 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 开发验证

```sh
python -m unittest discover -s tests -p 'test_*.py' -v
bash tests/portable_install.sh resources/linux/install-user.sh
```

Python 测试中的包检查使用命令替身，不能替代原生应用测试；缺少依赖的跳过项须单独查看。
Windows、两种 Mac 架构、Linux 和麒麟的发行验收请分别在对应系统完成。

样例内容检查需要 PyMuPDF；扫描件品牌的独立 OCR 检查需要 Tesseract 命令及 eng 模型。
原生 MarkdownExport 套件也会使用 Qt PDF 校验样例标题与口令，不增加应用运行时的 Python 依赖。
需要重新生成带品牌的样例及其批注派生件时，执行：

```sh
python tools/regenerate-fixtures.py
# 或先生成到单独目录进行检查
python tools/regenerate-fixtures.py --out ../PDFer-fixture-review
```

静态 Windows Qt 默认仅探测桌面所需的插件包，减少无关的虚拟键盘、QML OPC UA 和 WebView 依赖探测。
该优化仍需在实际静态 Qt kit 上复验；配置时用 `-DPDFER_LIMIT_QT_PLUGINS=OFF` 可恢复原有发现方式。

## PDFer 文档模式

`pdfer_pdf2md input.pdf --out book.md --lossless-document` 输出可供改进后的 MDView 阅读的文档包。
该模式需要系统 Python 与 PyMuPDF；普通导出与应用阅读功能不因此增加 Python 依赖。
本轮已用提供的 541 页 PDF 验证，详见 [文档模式说明](docs/DOCUMENT-PROFILE.md)。
原生文字、坐标、矢量页面、144 DPI 像素参考及原始 PDF 分开保存；不推测 LaTeX，不调用 OCR。

可用 `python tools/pdfer_document.py --verify book.md --verify-svg` 校验矢量资产是否与原件重新生成的 SVG 一致。Word 往返工具从 DOCX 精确恢复原 PDF 时要求使用新文件名。参见 [文档模式说明](docs/DOCUMENT-PROFILE.md)。

GitHub 发行页同时提供 Qt 6.11.1 对应源码、静态构建配置与完整第三方许可文本。仓库 HEAD 含 1.0.0 发行后的文档修订；1.0.0 构建对应源码以 `v1.0.0` 标签及 `PDFer-1.0.0-source.zip` 附件为准。HEAD 的文档修订（包括 `CMakeLists.txt` 版本行）会改变从 HEAD 计算的源码指纹，因此二进制内嵌指纹 `a4b21d6e…` 对应的是标签与源码附件，而不是 HEAD。
