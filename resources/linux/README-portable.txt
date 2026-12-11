PDFer Linux 便携版
====================

解压后即可使用，不需要 sudo：

    tar xzf PDFer-<版本>-linux-<架构>.tar.gz
    cd PDFer-<版本>-linux-<架构>
    ./pdfer 示例.pdf

也可以直接运行 bin/pdfer；lib/ 里是随包的 MuPDF 共享库，程序通过相对
运行时路径自动找到它，不依赖系统安装的 MuPDF。

可选：安装到当前用户目录（默认 ~/.local），获得桌面启动项和图标：

    ./install-user.sh
    PREFIX=/path/to/prefix ./install-user.sh

安装后可双击桌面项启动，或在终端执行 pdfer（~/.local/bin 需在 PATH 中）。
随后可在程序的「帮助 → 设为默认 PDF 打开程序」里把 PDFer 设为 PDF 默认应用。
升级时可使用同一安装目录。切换到精简构建时，安装器会移除旧版本附带的转换器、
MuPDF 库或 OCR 模型。自定义 OCR 模型可存放在独立目录，并用 PDFER_TESSDATA 指定。
安装器先暂存包内文件并核对完整清单，再更新安装路径。同一 PREFIX 同时只允许一个安装。
异常中断留下 .pdfer-install.lock 时，先确认没有安装正在运行，并检查其中是否有待恢复的 backup，
保全备份后再处理锁目录。请在解压目录之外选择安装位置。

目录内容：
  pdfer                启动器（调用 bin/pdfer）
  install-user.sh       安装到当前用户目录（可选）
  MANIFEST.sha256         安装时校验的文件清单
  bin/pdfer            主程序
  bin/pdfer_pdf2md     PDF 转 Markdown 命令（完整构建）
  lib/pdfer/           MuPDF 运行时库
  share/pdfer/tools/   Markdown、Word 与 PDF 转换工具（完整构建）
  share/pdfer/tessdata/ OCR 语言模型（启用 OCR 时）
  share/applications/   桌面启动项
  share/icons/          启动器图标
  share/doc/pdfer/     说明书、README、许可证与第三方组件说明

支持的目标系统与架构以该发行归档的验收记录为准。共享 Qt 构建需要兼容的 Qt 运行时、
Qt PDF 和 PDF Widgets 模块及所用平台插件。桌面会话可使用 X11 或 Wayland。
许可证为 GNU AGPL v3。对应源码信息见 share/doc/pdfer/SOURCE-INFO.txt。
