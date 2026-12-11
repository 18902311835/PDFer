# 重新生成 PDF 转 Markdown 测试用的 PDF。
#
# 依赖 PyMuPDF (pip install pymupdf)：
#   python tests/data/generate_fixtures.py
#
# 生成：
#   sample-rich.pdf       标题 / 段落 / 粗斜体 / 列表 / 图片 / 重复页眉页脚
#   sample-encrypted.pdf  用 user 密码 "pdfer" 加密的 sample.pdf

import os

import pymupdf

HERE = os.path.dirname(os.path.abspath(__file__))
RICH = os.path.join(HERE, "sample-rich.pdf")
ENCRYPTED = os.path.join(HERE, "sample-encrypted.pdf")
PLAIN = os.path.join(HERE, "sample.pdf")
IMAGE = os.path.join(HERE, "_rich_img.png")

pix = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 160, 100), False)
pix.set_rect(pix.irect, (210, 80, 60))
pix.save(IMAGE)

doc = pymupdf.open()

for page_no in (1, 2):
    page = doc.new_page(width=595, height=842)
    # 重复的页眉 / 页脚（页码不同，归一化后相同）。
    page.insert_text((72, 40), "PDFer 示例文档", fontsize=8, fontname="helv")
    page.insert_text((72, 800), f"- {page_no} -", fontsize=8, fontname="helv")

    if page_no == 1:
        html = """
        <h1 style="font-size:24pt;margin:0 0 8px 0">PDFer 转换测试</h1>
        <h2 style="font-size:16pt;margin:0 0 6px 0">1. 简介</h2>
        <p style="font-size:11pt">
          这是一段<b>加粗</b>、<i>斜体</i>以及普通文字混排的段落，
          用来验证 PDF 转 Markdown 的段落合并与行内样式。
        </p>
        <h2 style="font-size:16pt;margin:10px 0 6px 0">2. 列表</h2>
        <ul style="font-size:11pt">
          <li>第一项：提取文字</li>
          <li>第二项：保留图片</li>
        </ul>
        <p style="font-size:11pt">
          Plain <b>bold</b> and <i>italic</i> words test inline styles.
        </p>
        <h3 style="font-size:13pt;margin:10px 0 4px 0">2.1 英文段落</h3>
        <p style="font-size:11pt">
          The quick brown fox jumps over the lazy dog. This sentence is
          long enough to wrap across several lines so that paragraph
          merging can be exercised.
        </p>
        """
    else:
        html = """
        <h2 style="font-size:16pt;margin:0 0 6px 0">3. 第二页</h2>
        <p style="font-size:11pt">
          第二页用来验证跨页处理，以及重复页眉页脚是否会被去掉。
          页面底部和顶部的固定文字不应出现在 Markdown 中。
        </p>
        """

    page.insert_htmlbox(pymupdf.Rect(72, 70, 525, 700), html)

    if page_no == 1:
        page.insert_image(pymupdf.Rect(72, 660, 232, 760), filename=IMAGE)

doc.subset_fonts()
doc.save(RICH, garbage=4, deflate=True)
os.remove(IMAGE)

plain = pymupdf.open(PLAIN)
plain.save(
    ENCRYPTED,
    encryption=pymupdf.PDF_ENCRYPT_AES_256,
    user_pw="pdfer",
    owner_pw="owner",
)

print("wrote", RICH)
print("wrote", ENCRYPTED)

# 阅读器导航、打印和批注测试。第二页横排并旋转，便于发现页面坐标问题。
nav = pymupdf.open()
for page_no, size in enumerate(((595, 842), (720, 400), (430, 610)), start=1):
    page = nav.new_page(width=size[0], height=size[1])
    page.insert_text((50, 90), f"Inspection checkpoint {page_no}", fontsize=20)
    page.draw_rect(pymupdf.Rect(50, 120, 170, 185), color=(0, 0, 0), fill=(0.1, 0.3, 0.7))
    if page_no == 2:
        page.set_rotation(90)
nav.set_toc([[1, "Introduction", 1], [1, "Inspection", 2], [2, "Appendix", 3]])
nav.set_page_labels([
    {"startpage": 0, "prefix": "QC-", "style": "D", "firstpagenum": 1},
])
nav.set_metadata({"title": "PDFer QA", "author": "Document Control"})
nav.save(os.path.join(HERE, "sample-navigation.pdf"))

for name, permissions in (
    ("sample-restricted.pdf", 0),
    ("sample-review-encrypted.pdf", pymupdf.PDF_PERM_ANNOTATE | pymupdf.PDF_PERM_PRINT),
):
    nav.save(
        os.path.join(HERE, name),
        encryption=pymupdf.PDF_ENCRYPT_AES_256,
        user_pw="review",
        owner_pw="qa-owner",
        permissions=permissions,
    )

signature = pymupdf.Widget()
signature.field_type = pymupdf.PDF_WIDGET_TYPE_SIGNATURE
signature.field_name = "Approval"
signature.rect = pymupdf.Rect(200, 120, 450, 185)
nav[0].add_widget(signature)
nav.save(os.path.join(HERE, "sample-signature-field.pdf"))

# OCR 测试用：把文字页栅格化成纯图片 PDF（无文字层）。
scan_src = pymupdf.open()
scan_page = scan_src.new_page(width=595, height=842)
scan_page.insert_text((72, 120), "PDFer OCR Test Document", fontsize=24)
scan_page.insert_text((72, 180), "Hello scanned world 12345", fontsize=16)
scan_page.insert_text((72, 220), "The quick brown fox jumps over the lazy dog.", fontsize=12)
scan_pix = scan_page.get_pixmap(dpi=150, colorspace=pymupdf.csGRAY)
scan_jpeg = scan_pix.tobytes("jpeg", jpg_quality=80)
scan_doc = pymupdf.open()
scan_out_page = scan_doc.new_page(width=595, height=842)
scan_out_page.insert_image(scan_out_page.rect, stream=scan_jpeg)
scan_doc.save(os.path.join(HERE, "sample-scanned.pdf"), garbage=4, deflate=True)
print("wrote", os.path.join(HERE, "sample-scanned.pdf"))

# Synthetic Chinese scan: two pages, several independently stored 300-DPI
# strips per page, and no searchable text. Content is written for this test.
with pymupdf.open() as chinese_text, pymupdf.open() as chinese_scan:
    for heading, lines in (
        ("中文扫描测试", ("系统记录已保存，设备运行状态正常。",
                      "测试人员今天完成了设备运行记录。",
                      "所有结果已经保存，可以继续测试。",
                      "这里使用中文文字检验扫描质量。")),
        ("中文识别测试", ("质量检查已经完成，所有结果符合要求。",
                      "测试人员今天完成了文件检查工作。",
                      "所有页面已经核对，可以保存结果。",
                      "这里使用中文文字检验扫描质量。")),
    ):
        text_page = chinese_text.new_page(width=595, height=842)
        text_page.insert_text((72, 90), heading, fontsize=24, fontname="china-s")
        for index, line in enumerate(lines):
            text_page.insert_text((72, 152 + index * 32), line, fontsize=18, fontname="china-s")
        text_page.insert_text((72, 294), "PDFer QA 2026", fontsize=15)
        if text_page.number == 0:
            # Adjacent fragments on one baseline and a centered expression with a pipe.
            text_page.insert_text((72, 333), "展馆", fontsize=17, fontname="china-s")
            text_page.insert_text((111, 333), "开放时间", fontsize=18, fontname="china-s")
            formula = "Pr(A|B) = 0.75"
            width = pymupdf.get_text_length(formula, fontname="helv", fontsize=18)
            text_page.insert_text(((595 - width) / 2, 415), formula, fontsize=18)
        output_page = chinese_scan.new_page(width=595, height=842)
        for top, bottom in zip((0, 130, 240, 450), (130, 240, 450, 842)):
            clip = pymupdf.Rect(0, top, 595, bottom)
            strip = text_page.get_pixmap(dpi=300, clip=clip, colorspace=pymupdf.csGRAY)
            output_page.insert_image(clip, stream=strip.tobytes("jpeg", jpg_quality=88))
    chinese_scan.save(os.path.join(HERE, "sample-scanned1.pdf"),
                     garbage=4, deflate=True, no_new_id=True)

# OCR 版面测试用：无表格线的表格、居中公式、双栏图注、嵌套列表、中文正文，
# 再栅格化成纯图片页（无文字层），验证 OCR 导出的几何版面识别。
lay_src = pymupdf.open()
lay_page = lay_src.new_page(width=595, height=842)
lay_page.insert_text((90, 100), "Scanned Table Report", fontsize=18, fontname="helv")

# 3x3 表格：没有表格线，列间距足够大，OCR 才能按间距切出单元格。
lay_rows = (("Item", "Qty", "Price"), ("Apple", "3", "5.00"), ("Banana", "4", "3.20"))
lay_xs = (90, 300, 450)
for row, values in enumerate(lay_rows):
    for column, value in enumerate(values):
        lay_page.insert_text((lay_xs[column], 160 + row * 40), value,
                             fontsize=14, fontname="helv")

# 居中公式。
lay_formula = "y = 2x + 1"
lay_formula_width = pymupdf.get_text_length(lay_formula, fontname="helv", fontsize=14)
lay_page.insert_text(((595 - lay_formula_width) / 2, 290), lay_formula,
                     fontsize=14, fontname="helv")

# 双栏图注：左栏中文、右栏英文，同一基线。
lay_page.insert_text((90, 340), "图 9.9 左栏说明", fontsize=12, fontname="china-s")
lay_page.insert_text((330, 340), "Figure 9.9 right column caption",
                     fontsize=12, fontname="helv")

# 嵌套列表与正文段落。
lay_page.insert_text((90, 390), "1. First item", fontsize=13, fontname="helv")
lay_page.insert_text((125, 415), "2. Nested item", fontsize=13, fontname="helv")
lay_page.insert_text((90, 470), "这是扫描表格的回归样本，用于验证 OCR 导出的版面识别。",
                     fontsize=12, fontname="china-s")

lay_pix = lay_page.get_pixmap(dpi=200, colorspace=pymupdf.csGRAY)
lay_jpeg = lay_pix.tobytes("jpeg", jpg_quality=92)
lay_doc = pymupdf.open()
lay_out_page = lay_doc.new_page(width=595, height=842)
lay_out_page.insert_image(lay_out_page.rect, stream=lay_jpeg)
lay_doc.save(os.path.join(HERE, "sample-scanned-table.pdf"), garbage=4, deflate=True)
print("wrote", os.path.join(HERE, "sample-scanned-table.pdf"))

# 增强 Markdown 导出：目录、表格、公式、图片。
enh = pymupdf.open()
enh_page = enh.new_page(width=595, height=842)
enh_page.insert_text((72, 80), "Enhanced Markdown Fixture", fontsize=18, fontname="helv")
enh_page.insert_text((72, 112), "This page has a table, a formula and an image.",
                     fontsize=11, fontname="helv")

# 3x3 网格表格（矢量表格线，供 MuPDF table hunt 使用）。
xs = (72, 208, 344, 480)
ys = (150, 190, 230, 270)
for x in xs:
    enh_page.draw_line((x, ys[0]), (x, ys[-1]), color=(0, 0, 0), width=0.8)
for y in ys:
    enh_page.draw_line((xs[0], y), (xs[-1], y), color=(0, 0, 0), width=0.8)
cells = (("Item", "Qty", "Price"), ("Apple", "3", "5.00"), ("Banana", "4", "3.20"))
for row, values in enumerate(cells):
    for col, value in enumerate(values):
        enh_page.insert_text((xs[col] + 6, ys[row] + 26), value, fontsize=10, fontname="helv")

enh_page.insert_text((72, 330), "E = mc^2 + y = 2x", fontsize=12, fontname="helv")
enh_img = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 160, 100), False)
enh_img.set_rect(enh_img.irect, (60, 140, 210))
enh_page.insert_image(pymupdf.Rect(72, 360, 172, 420), stream=enh_img.tobytes("png"))

enh_page = enh.new_page(width=595, height=842)
enh_page.insert_text((72, 80), "Second Page", fontsize=16, fontname="helv")
enh_page.insert_text((72, 110), "End of the enhanced fixture.", fontsize=11, fontname="helv")
enh.set_toc([[1, "第一章 概述", 1], [2, "1.1 表格与公式", 1], [1, "第二章", 2]])
enh.save(os.path.join(HERE, "sample-enhanced.pdf"))
print("wrote", os.path.join(HERE, "sample-enhanced.pdf"))

# 行内特性：链接注释、等宽代码片段、上标、断词连字符与 CJK 空格。
inline = pymupdf.open()
inline_page = inline.new_page(width=595, height=842)
inline_page.insert_text((72, 80), "Inline Features", fontsize=20, fontname="helv")
inline_page.insert_text((72, 120), "Visit Example site for details.", fontsize=11,
                        fontname="helv")
inline_page.insert_link({
    "kind": pymupdf.LINK_URI,
    "from": inline_page.search_for("Example")[0],
    "uri": "https://example.com/",
})
inline_page.insert_text((72, 150), "Run ", fontsize=11, fontname="helv")
inline_page.insert_text((97, 150), "print('hi')", fontsize=11, fontname="cour")
inline_page.insert_text((155, 150), " now.", fontsize=11, fontname="helv")
inline_page.insert_text((72, 180), "E = mc", fontsize=11, fontname="helv")
inline_page.insert_text((106, 176), "2", fontsize=7, fontname="helv")
inline_page.insert_text((72, 210), "This is a long exam-", fontsize=11, fontname="helv")
inline_page.insert_text((72, 225), "ple of hyphenation.", fontsize=11, fontname="helv")
inline_page.insert_text((72, 260), "中文  内容 ，标点 ( 括号 )测试。", fontsize=11,
                        fontname="china-s")
inline.save(os.path.join(HERE, "sample-inline.pdf"), garbage=4, deflate=True)
print("wrote", os.path.join(HERE, "sample-inline.pdf"))

# 旋转页上的外部链接和页内跳转。
rotated = pymupdf.open()
rotated.new_page(width=400, height=500)
rotated.new_page(width=400, height=500)
rotated_page = rotated[0]
rotated_page.insert_text((45, 80), "A rotated page links to Example.", fontsize=11)
rotated_page.insert_text((45, 120), "An internal link points to the next page.", fontsize=11)
rotated_page.insert_link({
    "from": rotated_page.search_for("Example")[0],
    "kind": pymupdf.LINK_URI,
    "uri": "https://example.org/abc",
})
rotated_page.insert_link({
    "from": rotated_page.search_for("next page")[0],
    "kind": pymupdf.LINK_GOTO,
    "page": 1,
})
rotated_page.set_rotation(90)
rotated[1].insert_text((45, 80), "Internal destination on the second page.", fontsize=11)
rotated.save(os.path.join(HERE, "sample-rotated-links.pdf"), deflate=True, use_objstms=1)
print("wrote", os.path.join(HERE, "sample-rotated-links.pdf"))

# 左侧两段线各自都落在第一条水平线的交点容差内。
fragmented = pymupdf.open()
fragmented_page = fragmented.new_page(width=30, height=30)
for y in (10, 20):
    fragmented_page.draw_line((5, y), (25, y), color=(0, 0, 0))
for x, start, end in ((5, 0, 8), (5, 12, 20), (15, 10, 20), (25, 10, 20)):
    fragmented_page.draw_line((x, start), (x, end), color=(0, 0, 0))
fragmented.save(os.path.join(HERE, "sample-fragmented-grid.pdf"), deflate=True, use_objstms=1)
print("wrote", os.path.join(HERE, "sample-fragmented-grid.pdf"))

# 混合 OCR：短标题及小图标、空白页、可识别扫描页、无字整页图片。
ocr_mixed = pymupdf.open()
ocr_cover = ocr_mixed.new_page(width=400, height=500)
ocr_cover.insert_text((50, 95), "Cover", fontsize=24)
ocr_color = pymupdf.Pixmap(pymupdf.csRGB, pymupdf.IRect(0, 0, 40, 40), False)
ocr_color.set_rect(ocr_color.irect, (90, 170, 210))
ocr_color_png = ocr_color.tobytes("png")
ocr_cover.insert_image(pymupdf.Rect(50, 118, 90, 158), stream=ocr_color_png)
ocr_mixed.new_page(width=400, height=500)
with pymupdf.open(os.path.join(HERE, "sample-scanned.pdf")) as ocr_scan:
    ocr_mixed.insert_pdf(ocr_scan)
ocr_art = ocr_mixed.new_page(width=400, height=500)
ocr_art.insert_image(ocr_art.rect, stream=ocr_color_png)
ocr_mixed.save(os.path.join(HERE, "sample-ocr-mixed.pdf"), garbage=4, deflate=True, use_objstms=1)
print("wrote", os.path.join(HERE, "sample-ocr-mixed.pdf"))

# 页树继承、跨分支移动、相对 URI 与命名跳转共用的最小 PDF。
def write_page_tree_fixture(path):
    contents = b"BT /F1 24 Tf 48 200 Td (Inherited page) Tj ET\n"
    objects = (
        b"<< /Type /Catalog /Pages 2 0 R /URI << /Base (https://example.org/chapter/) >> "
        b"/Names << /Dests << /Names [(figure) << /D [6 0 R /XYZ 54 159 1.25] >>] >> >> >>",
        b"<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 3 >>",
        b"<< /Type /Pages /Parent 2 0 R /Kids [5 0 R 6 0 R] /Count 2 "
        b"/MediaBox [0 0 400 600] /Resources << /Font << /F1 9 0 R >> >> >>",
        b"<< /Type /Pages /Parent 2 0 R /Kids [7 0 R] /Count 1 /Rotate 90 "
        b"/MediaBox [0 0 210 280] /CropBox [20 20 200 260] /Resources << /Font << /F1 10 0 R >> >> >>",
        b"<< /Type /Page /Parent 3 0 R /Contents 8 0 R /Annots [11 0 R 12 0 R] >>",
        b"<< /Type /Page /Parent 3 0 R /Contents 8 0 R >>",
        b"<< /Type /Page /Parent 4 0 R /Contents 8 0 R >>",
        b"<< /Length %d >>\nstream\n" % len(contents) + contents + b"endstream",
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>",
        b"<< /Type /Annot /Subtype /Link /Rect [40 240 160 270] /Border [0 0 0] /Dest (figure) >>",
        b"<< /Type /Annot /Subtype /Link /Rect [40 280 160 310] /Border [0 0 0] "
        b"/A << /S /URI /URI (figure.html) >> >>",
    )
    pdf = bytearray(b"%PDF-1.4\n")
    offsets = []
    for number, value in enumerate(objects, 1):
        offsets.append(len(pdf))
        pdf.extend(b"%d 0 obj\n" % number + value + b"\nendobj\n")
    xref = len(pdf)
    pdf.extend(b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1))
    for offset in offsets:
        pdf.extend(b"%010d 00000 n \n" % offset)
    pdf.extend(b"trailer\n<< /Root 1 0 R /Size %d >>\nstartxref\n%d\n%%%%EOF\n"
               % (len(objects) + 1, xref))
    with open(path, "wb") as output:
        output.write(pdf)


write_page_tree_fixture(os.path.join(HERE, "sample-page-tree.pdf"))
