# PDFer document profile 与 MDView

本模式面向含复杂公式、图片和图表的 PDF，严格使用原生文字层，不调用 OCR。
输出是 Markdown 与同级资源目录组成的文档包，不是把所有数学结构自动还原为可编辑 LaTeX。

## 使用

已重编 PDFer CLI 且系统具备 Python / PyMuPDF 时：

```sh
pdfer_pdf2md input.pdf --out book.md --lossless-document
```

也可直接运行已经完成本轮整书测试的 Python 转换器：

```sh
python -m pip install PyMuPDF==1.26.6
python tools/pdfer_document.py input.pdf --out book.md
python tools/pdfer_document.py --verify book.md --report verification.json
python tools/pdfer_document.py --verify book.md --verify-svg
python tools/pdfer_document.py --restore book.md --out restored-original.pdf
```

恢复输出必须是新文件。输入内容复制权限受保护时，须使用有权限的口令。
空用户口令不会跳过复制权限检查；有效所有者口令可用于授权。
校验报告不得写入 Markdown 或资源目录，也不得使用它们的硬链接/符号链接别名。
普通报告可原子更新；恢复输出完整写入后独占发布，失败不留下半成品。
`--verify-svg` 使用清单登记的 PyMuPDF 版本从封存 PDF 重新生成 SVG 并逐页比对字节，报告中的 `svg_pages_equal` 为通过页数。该检查与显示端像素比较各有独立结果。
POSIX 文件系统若不支持同目录硬链接原子发布，恢复会安全失败，不退回覆盖写入。
原版文档模式不能省略清单/图片，不会在依赖缺失时改用其它导出方式。
Python 与 PyMuPDF 是此模式的转换依赖；MDView 阅读已经生成的文档不需要 Python。

在改进后的 MDView 中打开 book.md：

- 原版版式：默认使用经校验的 144 DPI 页面 PNG，同时覆盖原生文字选择层和页面链接。
- 矢量缩放：使用字形轮廓和图形组成的 SVG；原本的位图仍保持位图。不同渲染器不保证逐像素相同。
- 文字重排：显示 Markdown 原生文字正文和目录；公式的完整二维含义以原版为准。
- 页序跳转、PDF 目录和全文搜索基于全部页面的索引；图片和文字坐标按可见范围加载，避免整书页面同时解码。
- Markdown 被编辑后，校验不符会回退到文字视图，防止用旧原版页面冒充编辑后的内容。

MDView 1.1.1 的原版/矢量 HTML 导出会逐页读取经校验的原生文字、链接及图片，包含未滚动到的页面与目录。
命名目标若原始记录已包含目标页，也会生成跳转。原生文字仍受 PDF 自身字符映射质量约束。
图片保存到 HTML 同级的 `_pages_<标识>` 目录，须与 HTML 一并保留；不再依赖原文档绝对路径。
导出页按 PDF 点尺寸显示，窄窗口允许横向滚动，无须脚本维持文字/图片缩放对齐。
原生宿主的资源复制、原子提交与跨目录打开需要在目标平台验收。

页序从 PDF 的第一张物理页开始计算；原来的印刷页码保留在页面图像内。

## 保真范围

| 项目 | 保存方式 | 验证 |
| --- | --- | --- |
| 原 PDF | original.pdf 保留原字节 | SHA-256 与恢复结果比对 |
| 可提取文字与字形坐标 | 逐页原生 JSON，保留字体、字形和坐标 | 与原 PDF 的 rawdict / text 逐页比较 |
| 链接 | 原始链接记录及阅读用目标 | 与原 PDF 逐页比较 |
| 原版像素参考 | 144 DPI RGB PNG，无 OCR | 每页全部 RGB 样本一致 |
| 矢量版式 | SVG 字形轮廓、图形及位图 | XML 解析和独立 SVG 渲染；不声称像素全等 |
| Markdown | 原生文字重排、目录和原版页面链接 | 控制字符映射显式标记；不推测 LaTeX |

修改显示缩放比例会引入显示端的重采样，不能把参考图的像素一致解释为任何屏幕/DPI 下的像素全等。
无损恢复原件、固定 DPI 像素保真、可编辑 Markdown 的语义保真是不同的验收项。

本轮测试书共有 541 页、1,281,915 个原生字形、8,607 条链接和 181 条 PDF 目录记录。
541 页文字、坐标、链接和参考 PNG 全部核对通过，原件恢复后的 SHA-256 完全相同。
SVG 清除了冗余 data-text 属性中的 XML 非法字符引用，实际绘制路径未删除；541 页均可由独立 librsvg/Cairo 渲染。

该 PDF 的文字层有 1,065 处非标准控制码映射。Markdown 将其标记为 U+XXXX，完整原始代码仍保存在 JSON 中，
原版字形仍在页面中。这些字符的语义和完整 LaTeX 未经推断，不能宣称纯 Markdown 数学结构完全无损。

## 当前验证边界

转换与数据/像素比较使用 PyMuPDF 1.26.6，SVG 独立检查使用 librsvg/Cairo。
MDView 的 JS 状态/请求队列单元检查使用 DOM 替身；不是浏览器版式测试。
当前环境无法启动本地 Chromium，云浏览器也不允许 file: 页面；没有运行 Windows WebView2。
C++ Qt/MSVC 包装、MDView EXE 和各平台原生 CTest 尚未编译/验收，没有生成新 EXE。

工具 tools/verify_document_viewer.py 用于具备本地 Chromium / Playwright 的开发环境，
可测试实际内嵌页面的查找、选择、缩放模式和 HTML 导出；本轮未把该项标为通过。
