# PDFer 发行与开源共享

[English](RELEASE.en.md) · [发行记录模板](RELEASE-RECORD.md)

按本次构建的 `PDFER_RELEASE_VERSION` 统一版本号、标签、二进制和源码附件。每个目标平台先运行原生测试，再从最终发行归档解包验证运行时与对应源码材料。对外列出已有验收记录的平台和架构。

## 每个平台的材料

每份发行记录平台、系统版本、CPU、编译器、Qt 版本与链接方式、MuPDF 版本/补丁、构建参数、
工程指纹、测试日志及成品 SHA-256。当前软件包的 `pdfer-features.txt` 记录平台、架构、Qt 版本和实际功能。

同一发行中提供 `PDFer-<版本>-source.zip` 与准确对应的依赖源码、修改及构建说明。
`PDFER_SOURCE_URL` 只填写已经确认的公开源码地址。当前没有预先声称存在的远程仓库或 tag。
公开源码包使用下述项目打包命令，从与待发二进制相同的源码生成。发行前核对包内版本与源码指纹和二进制一致，并确认归档没有本机编译日志或开发缓存。

```sh
python tools/make-source.py
# 自定义正式版标识：python tools/make-source.py --version 1.0.1
```

源码 ZIP 使用排序后的文件列表、固定归档时间和标准权限。同一源码与同一 Python/zlib 环境可重复生成相同字节。归档校验通过后才提交 ZIP 与 `.zip.sha256`。复制或上传完成后请对最终文件执行 `sha256sum -c PDFer-<版本>-source.zip.sha256`，并对照待发二进制的项目源码指纹。

正式发行时传入待发二进制对应构建目录中的指纹。以下以 Windows 预设为例。

```sh
python tools/make-source.py --out dist --build-fingerprint build/windows-msvc-x64/pdfer-source-sha256.txt
```

该命令解包暂存 ZIP，调用归档内原有 CMake 指纹脚本。与构建指纹不一致时会拒绝提交新 ZIP，并保留旧归档及校验值。结合成品验收中的 `--source-sha256` 检查，可核对发行的项目源码和实际二进制。若本机 CMake 不在 PATH 中，可用 `--cmake` 指定路径。

运行时与项目源码分开。Windows `-WithSource` 归档 PDFer 和 MuPDF。Qt、Qt PDF/PDFium 的实际依赖源码、修改和配置应另外归档，并与构建输入的哈希核对。对照目标平台的安全公告处理适用修复，发布页同时提供运行包、对应源码、许可声明与最终 SHA-256。
MuPDF 官方完整源码归档与固定校验值见 BUILDING.md。

## 许可文本与依赖源码

保留本项目 AGPL v3、GPL/LGPL 文本，以及模型的 Apache-2.0 文本和 NOTICE。
将本次实际使用的 Qt / PDFium、MuPDF / Tesseract / Leptonica 及其他链接组件的版权、许可和修改说明收齐。

```sh
python tools/collect-notices.py --qt-source /path/to/qt-sources \
  --mupdf-source "$MUPDF_DIR" --out /new/path/to/third-party-notices
```

该工具逐文件保留完整文本与 SHA-256，供维护者对照实际链接清单审阅；它不自行判定材料已完整或许可证义务已满足。
Qt 源码参数应包含 `qtbase` 与 `qtwebengine`（含 PDFium）。Windows 用 `-NoticesDir` 将材料加入
运行时 `THIRD-PARTY-NOTICES/`。Linux 可放入 `licenses/third-party/`，macOS 可放入
`.app/Contents/Resources/licenses/third-party/`，并在最终签名前完成。

静态 Qt 发行须准备可重建/重链接的准确材料，并实跑验证。现有重链接入口为 `tools/relink.bat` / `.ps1`，
需要应用 `.obj/.res`、非 Qt 静态库、`link-libs.txt` 与本次生成的 `pdfer.manifest`。
使用交付材料验证可用修改后的兼容 Qt 重建或重链接阅读器和转换器；如走整套源码重建方式，记录确切命令。
共享 Qt 发行也保留相应版权、许可、源码及修改说明。

官方参考：[Qt PDF 许可](https://doc.qt.io/qt-6.8/qtpdf-licensing.html)、
[Qt LGPL 说明](https://www.qt.io/development/open-source-lgpl-obligations)、
[MuPDF 1.27.2 许可](https://mupdf.readthedocs.io/en/1.27.2/license.html)。

## Windows

```bat
bld.bat clean
tools\make-release.bat -WithSource
```

`-WithSource` 调用同一份 `tools/make-source.py`，需要 Python 3.9+。可以通过
`-PythonPath` 指定解释器。暂存 ZIP 解包后的指纹必须与构建记录一致。

使用指定或共享 Qt 构建时：

```powershell
.\tools\make-release.ps1 -ExePath .\build\windows-msvc-x64\PDFer.exe `
  -QtPrefix C:\Qt\6.8.3\msvc2022_64 -WithSource
```

脚本读取实际功能，复制 OCR 模型，按需运行 `windeployqt`，核对当前源码、配置记录、GUI / CLI 版本与指纹。
从暂存运行时执行 PDF 渲染、文字导出和真实扫描页 OCR；校验失败不会先删除旧运行时目录。
共享 Qt 的检查清除开发者 Qt 路径，避免 PATH 中的 DLL 掩盖缺失部署。

在干净 Windows 机器解压后，独立运行 `tools/check-installed-windows.ps1`，传入包目录、版本和测试 fixture 目录。
重点覆盖中文用户名、中文/空格安装目录、中文模型目录、加密另存、合并拒绝与已有目标不变、文件关联。
确认 UTF-8 manifest 已嵌入两个程序及测试。签名后的 EXE 要重新计算文件校验清单，并对最终归档计算 SHA-256。

## Mac mini

```sh
BUILD_DIR="$PWD/build/macos-arm64" QT_PREFIX=/path/to/qt tools/make-release-macos.sh
# Intel 构建将 BUILD_DIR 改为 build/macos-x64
```

脚本安装 `.app` 与 CLI，部署共享 Qt 并签名，然后从最终 ZIP 解包，验证版本、指纹、模型、PDF 渲染、OCR、开发路径残留和逐文件校验值。
默认 ad-hoc 签名适合候选版测试，不宣称通过 Developer ID / Gatekeeper 公证验收。
配置 `CODESIGN_IDENTITY` 后可使用 Developer ID；`PDFER_NOTARY_PROFILE` 选择构建机中已有的 notarization 凭据。
当前流程不要求上传任何凭据。本轮未实际签名或公证 macOS 成品。

必须在 Apple Silicon 和 Intel 机器分别解压实际发布 ZIP，通过 `tools/check-installed-macos.sh` 及交互操作验收。
另验收 Finder 打开 PDF、复制 `.app` 到 Applications 后模型仍可找到、无 Qt / Tesseract 开发环境时可运行。

## Linux x64 与麒麟

```sh
BUILD_DIR="$PWD/build/linux-x64" tools/make-tar-linux.sh
BUILD_DIR="$PWD/build/kylin-arm64" PDFER_PLATFORM=kylin tools/make-tar-linux.sh
# Debian 兼容环境可用：BUILD_DIR=... tools/make-deb-linux.sh
```

tar 包会安装到临时用户目录并运行检查；DEB 会检查元数据、依赖与解包运行。
便携安装器校验暂存包的完整文件清单，然后更新用户目录。升级验收应覆盖未入清单文件、相同 `PREFIX` 并发请求及更新失败回滚。异常中断遗留的锁和备份见包内 `README-portable.txt`。
共享 Qt 便携包要求目标系统具有兼容 Qt 运行时和平台插件，不能宣称完全自包含。
麒麟的包要在相同发行版、CPU 与 glibc 条件下构建/验收，RPM 系统使用 tar 入口或另外实现原生 RPM 打包。
检查桌面项、文件关联、中文字体、升级、卸载、OCR 模型及缺少依赖时的行为。

## 正式版晋级

核对当前发行记录中的未完成项后，将 `PDFER_RELEASE_VERSION` 设为本次正式版本
（构建脚本使用 `RELEASE_VERSION`），重新构建、测试、打包、签名及验收。
共享同一份工程源码，分别发布 Windows、Mac arm64、Mac x64、Linux x64、麒麟 x64 / ARM64 的实际成品与证据。

## Windows x64 静态完整版的放行检查

以下流程针对带 MuPDF 和 OCR 的 Windows x64 成品。普通开发打包仍可生成本地候选包。

1. 从实际用于构建的 Qt 和 MuPDF 源码树收集原始许可文本。对照链接表确认 Qt 模块、PDFium、MuPDF 自带组件、字体与 OCR 模型的声明齐全，保留其著作权和许可。若有计划签名，在打包前签好两份 EXE。
2. 将许可目录交给 Windows 打包器并从运行时目录创建最终 ZIP。保留原始 Qt/PDFium 源码归档以及实际 MuPDF 源码归档，随构建记录交付补丁及重构建所需文件。
3. 在干净 Windows x64 环境解开最终 ZIP，运行包内程序和源码中的 `tools/check-installed-windows.ps1`，保存日志。为 GUI 和 CLI 保存实际 DLL 导入与依赖清单，并验证中英文、中文扫描 OCR、连续手绘、框选移动、撤销和保存重开。再从拟发布的源码与配置重建，记录一项可观察的 Qt 修改，以及用这套 Qt 重建或重链接两份 EXE 并成功运行的结果。
4. 将 [附件记录模板](RELEASE-ASSETS.example.json) 复制到源码树以外。填写实际维护者、版本、预计公开的 HTTPS 发布页及八项文件的 SHA-256。构建记录应写明 Qt/PDFium、MuPDF 与第三方组件的准确版本、来源及哈希、补丁、完整命令、工具链和链接方式。安全评估应覆盖最终使用的依赖和适用公告，记录更新或回补及对应回归。证据中可公开的构建和重链接材料随对应源码提供。日志中的本机路径、账号和原始文档应在归档前检查。
5. 用 Python 3.11+ 和 CMake 运行附件校验。校验通过后仍需维护者核阅实测证据和第三方归档对应关系。通过发布页以未登录状态重新下载程序与源码，按最终哈希核对，再开放下载。

在项目根目录的 PowerShell 中，例如：

```powershell
python tools/collect-notices.py --qt-source $QtSources --mupdf-source $MuPdfSources --out $Notices
tools\make-release.bat -WithSource -MuPdfDir $MuPdfSources -NoticesDir $Notices
Compress-Archive -Path "dist/PDFer-$Version" -DestinationPath "$Stage/PDFer-$Version-windows-x64.zip"
python tools/verify-release.py $Stage $Record
```

将 `$QtSources`、`$MuPdfSources`、`$Notices`、`$Stage`、`$Record` 和 `$Version` 设为本次构建的真实路径及版本。命令使用新的许可输出目录与附件暂存目录。将项目源码、Qt 和 MuPDF 归档、文档及验收记录也放进暂存目录。校验器检查项目指纹、EXE 头、静态构建元数据、下载地址的一致性、内外两层校验值与许可目录完整性。第三方源码是否实际用于编译，必须由构建记录、归档和原生重建共同证明。

静态 Qt 发行页必须同时提供 Qt 对应源码（qtbase + qtwebengine）与静态构建配置；运行包必须包含完整第三方许可文本目录（Windows `THIRD-PARTY-NOTICES/`，Linux / 麒麟 `share/doc/pdfer/licenses/third-party/`）。
