# 发行记录模板 / Release Record Template

每个发行平台和架构保留一份。填入真实取值，并将证据与相应的发布版本对应起来。  
Keep one record per platform and architecture. Fill in the actual values and tie the evidence to the release.

| 字段 / Field | 记录 / Record |
| --- | --- |
| 版本、标签、发布日期 / Version, tag, release date |  |
| 公开地址 / Public release URL |  |
| 系统版本与架构 / OS and CPU architecture |  |
| 编译器、SDK、CMake、Ninja / Compiler, SDK, CMake, Ninja |  |
| Qt 与 Qt PDF 版本、PDFium 版本或提交 / Qt and Qt PDF versions, PDFium version or commit |  |
| MuPDF、OCR、链接方式 / MuPDF, OCR, link configuration |  |
| 构建、安装及重链接命令 / Build, install, and relink commands |  |
| 项目指纹与实际配置 / Project source fingerprint and actual configuration |  |
| 已采用的补丁及适用的安全公告 / Applied patches and relevant security advisories |  |
| 中文翻译源及版本 / Simplified Chinese catalog source and version |  |
| CTest 与双语界面、OCR 验收记录 / CTest, bilingual UI, and OCR evidence |  |
| 干净系统安装与实际链接表 / Clean-system installation and dependency imports |  |
| 使用修改版 Qt 重建或重链接的结果 / Rebuild or relink result with modified Qt |  |
| 代码签名、公证和发布时间戳 / Code signature, notarization, and timestamp |  |

## 发布文件 / Assets

| 文件 / File | 版本、实际来源或下载 URL / Version, provenance or URL | SHA-256 |
| --- | --- | --- |
| 实际安装包或运行包 / Runtime package |  |  |
| PDFer 对应源码 / PDFer corresponding source |  |  |
| Qt 与 Qt PDF/PDFium 对应源码 / Qt and Qt PDF/PDFium corresponding source |  |  |
| MuPDF、内置库及相应补丁 / MuPDF, bundled components, and patches |  |  |
| 许可、版权、模型声明 / Licenses, copyright, and model notices |  |  |
| 静态重构建或重链接材料 / Static rebuild or relink materials |  |  |

发布前确认 / Before publishing:

- [ ] 程序、源码和依赖指纹已核对 / Binary, source, and dependency fingerprints match.
- [ ] 真实公开下载链接可用 / Actual public download links work.
- [ ] 中英文手册与发行版本一致 / Both user guides match the release.
- [ ] 源码、版权、许可、修改日期与重链接说明齐全 / Sources, notices, change dates, and relinking instructions are present.
- [ ] 对最终归档执行本机安装验证 / The final archive was installed and verified on the target OS.
- [ ] 对最终文件重新计算并核对 SHA-256 / SHA-256 was computed and verified over the final files.
