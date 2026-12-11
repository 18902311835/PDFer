# PDFer 构建说明

默认构建版本由 CMakeLists.txt 的项目版本提供。所有架构使用独立构建目录与对应 Qt / MuPDF 库。

复用早期候选版的构建目录时，显式传入 `-DPDFER_RELEASE_VERSION=<本次版本>`，
或在构建脚本中设置 `RELEASE_VERSION=<本次版本>`，避免沿用缓存中的旧版本号。
CMake preset 会核对配置的目标架构；配置不匹配时在探测 Qt 前失败。

[English](BUILDING.en.md)

## 通用依赖

CMake 3.21+、Ninja、C++17、Qt 6.8+ 和 MuPDF 1.27.2 完整源码。
Qt 必须包含 Qt PDF / PDF Widgets / Print Support / Test 和 LinguistTools。构建时用 lrelease 将两份 .ts 编译为内嵌翻译。
下载 Qt 官方二进制时这些模块通常随 Qt WebEngine 附加模块提供。
系统 Qt 可以直接由 CMake 查找；自编译或下载的 Qt 用 `CMAKE_PREFIX_PATH` / `QT_PREFIX` 指定。

```sh
python tools/fetch-mupdf.py --out _deps
# 或：python tools/fetch-mupdf.py --archive /path/to/mupdf-1.27.2-source.tar.gz --out _deps
```

该辅助脚本需要 Python 3.12，SHA-256 固定为
`553867b135303dc4c25ab67c5f234d8e900a0e36e66e8484d99adc05fe1e8737`。
无网络环境可自行解压准确的完整源码归档，不要求运行下载脚本。

## Windows x64

先准备 MSVC 2022 x64、CMake、Ninja 与 Qt。`bld.bat` 保留既有静态 kit 的默认路径，
其他机器需设置 `VCVARS`、`QT_PREFIX`、`CMAKE_BIN`、`NINJA_BIN`、`MUPDF_DIR`。
MuPDF、Tesseract、Leptonica 在此平台直接由 CMake 静态编译。

```bat
set MUPDF_DIR=C:\Deps\mupdf-1.27.2-source
set QT_PREFIX=C:\Qt\6.11.1\msvc2022_64-static
bld.bat clean
```

输出为 `build/windows-msvc-x64/PDFer.exe`，CLI 为 `pdfer_pdf2md.exe`。
默认 `OCR=ON`；精简构建可 `set OCR=OFF`。正式版本号可 `set RELEASE_VERSION=1.0.0`。
脚本强制启用测试；没有测试也返回失败。CTest 输出记录在
`build/windows-msvc-x64/pdfer-ctest.log`。切换 Qt kit 时使用 `bld.bat clean`。

共享 Qt 构建可在已初始化的 x64 VS Developer Shell 中使用：

```bat
cmake --preset windows-msvc-x64 -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/msvc2022_64
cmake --build --preset windows-msvc-x64 --parallel 2
ctest --preset windows-msvc-x64
```

未显式指定 CRT 时，CMake 按静态/共享 Qt 选择匹配的 MSVC 运行时。
GUI、CLI 和本工程测试均嵌入 UTF-8 Windows manifest，模型路径显式传递 UTF-8。
此方案针对 Windows 10 1903+ / Windows 11；中文模型目录回归仍需在 Windows 原生环境执行。
重新链接的成品也必须带本次构建生成的 `pdfer.manifest`。

## Mac mini

Apple Silicon 使用 `macos-arm64`；Intel 使用 `macos-x64`。最低目标为 macOS 13，
同时须符合所选 Qt kit 的系统要求。建议各自在原生架构上构建与验收。

```sh
export MUPDF_DIR="$PWD/_deps/mupdf-1.27.2-source"
export QT_PREFIX=/path/to/qt
# PDFER_ENABLE_OCR 默认 ON；OFF 构建不带 OCR 的引擎与应用
export PDFER_ENABLE_OCR=ON
tools/build-mupdf-macos.sh "$MUPDF_DIR"
tools/build-macos.sh
```

MuPDF OCR 库输出到 `build/shared-ocr-release-arm64` 或 `build/shared-ocr-release-x86_64`，
非 OCR 库输出到 `build/shared-release-<架构>`，避免两个架构复用同一批旧对象。
应用位于 `build/macos-arm64/PDFer.app` 或 `build/macos-x64/PDFer.app`。
OCR 模型、项目许可与源码信息放入 `.app/Contents/Resources/`；CLI 也能定位该处模型。

## Linux x64 与麒麟

在目标发行版及 CPU 架构上准备适配的 Qt 6.8+ 和工具链，再构建共享 MuPDF：

```sh
export MUPDF_DIR="$PWD/_deps/mupdf-1.27.2-source"
export JOBS=4
tools/build-mupdf-ocr-linux.sh "$MUPDF_DIR"
tools/build-linux.sh
# 麒麟：PDFER_PLATFORM=kylin tools/build-linux.sh
```

构建目录自动区分 `linux-x64`、`linux-arm64`、`kylin-x64`、`kylin-arm64`。
发行目标中的 Linux x64 与麒麟各自验收；不能只根据 CPU 相同复用另一发行版的包。
需要静态 OpenSSL 的自编译静态 Qt 可设置 `OPENSSL_ROOT_DIR`。

MuPDF 的 Linux OCR 库位于 `build/shared-ocr-release/libmupdf.so`。
无 OCR 库用 `tools/build-mupdf-linux.sh`，应用配置须同时设置 `PDFER_ENABLE_OCR=OFF`。
通过 preset 构建时，对应开关使用 `-DPDFER_ENABLE_OCR=OFF`。

自定义引擎目录可用 `PDFER_MUPDF_OCR_BUILD_DIR` 或 `PDFER_MUPDF_BUILD_DIR`。
头文件与库必须来自同一 MuPDF 1.27.2 构建，不能混用 ABI。

## 避免旧产物

替换源代码后先执行 CMake 配置或平台构建脚本。配置按文件内容计算工程指纹，
变化时刷新本工程对象与 autogen，不把应用指纹宏加到 MuPDF 库。
GUI 与 CLI 都将实际编译时的指纹嵌入程序，打包时核对配置记录与二进制。
外部依赖的修改仍须自行重建对应库。

## 发行时的源码与 LGPL 材料

静态 Qt 发行须把 Qt 6.11.1 对应源码（qtbase + qtwebengine，含 PDFium）与本次静态构建配置随发行页提供，供收件人按 LGPL v3 重建或重链接。构建时设置
`-DPDFER_SOURCE_URL=https://github.com/18902311835/PDFer/releases/tag/<版本>`，使程序内嵌与 `SOURCE-INFO.txt` 指向实际源码页。

运行包须包含 `tools/collect-notices.py` 从实际 Qt / MuPDF 源码树收集的完整第三方许可文本：Windows 用 `-NoticesDir` 放入 `THIRD-PARTY-NOTICES/`，Linux 放入 `share/doc/pdfer/licenses/third-party/`。
