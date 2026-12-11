#include "PdfToMarkdown.h"
#include "PdfTableGrid.h"
#include "FixtureContract.h"

#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QImage>
#include <QFile>
#include <QFileInfo>
#include <QPdfDocument>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QString testData(const QString& name)
{
    return QStringLiteral(PDFER_TEST_DATA_DIR "/") + name;
}

bool readUtf8(const QString& path, QString* text)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;

    *text = QString::fromUtf8(file.readAll());
    return true;
}

} // namespace

class MarkdownExport : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void missingInputFails();
    void corruptInputFails();
    void samplePdfConverts();
    void richPdfConverts();
    void encryptedPdfRequiresPassword();
    void unicodePathConverts();
    void cancelStopsExport();
    void repeatExportPreservesExistingImages();
    void coexistsWithQtPdf();
    void enhancedFormatMatchesQtNotePad();
    void wordGeneratedPdfConvertsFully();
    void inlineFeaturesConvert();
    void exportOptionsAndManifest();
    void fixedLayoutExportsPageRasters();
    void cancelledVectorExportRemovesSnapshot();
    void ownerPasswordAllowsExport();
    void rotatedLinksFollowText();
    void fragmentedTableGridUsesAllTouchingRules();
    void deferredOutputPreservesExistingFilesOnCancel();
    void dumpFixturesForDebug();
};

void MarkdownExport::initTestCase()
{
    const QString error = PDFerTest::fixtureContract(QStringLiteral(PDFER_TEST_DATA_DIR));
    QVERIFY2(error.isEmpty(), qPrintable(error));
}

// 行内链接、等宽代码片段、上标、断词连字符与 CJK 空格清理，逐项对齐
// QtNotePad 的 qtnp_pdf2md.py。
void MarkdownExport::inlineFeaturesConvert()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("inline.md"));

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-inline.pdf")), output,
                                         QString(), Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));

    QString markdown;
    QVERIFY(readUtf8(output, &markdown));

    QVERIFY2(markdown.contains(QStringLiteral("# Inline Features")), qPrintable(markdown));
    QVERIFY(markdown.contains(
        QStringLiteral("[Visit Example site for details.](https://example.com/)")));
    QVERIFY(markdown.contains(QStringLiteral("Run `print('hi')` now.")));
    QVERIFY(markdown.contains(QStringLiteral("E = mc<sup>2</sup>")));
    QVERIFY(markdown.contains(QStringLiteral("This is a long example of hyphenation.")));
    QVERIFY(markdown.contains(QStringLiteral("中文内容，标点 ( 括号 )测试。")));
}

// 调试辅助：设置 PDFER_MD_DUMP_DIR 时把各 fixture 的导出结果写到该目录，
// 便于与 QtNotePad 的 qtnp_pdf2md.py 输出逐份对比；正常测试运行时跳过。
void MarkdownExport::dumpFixturesForDebug()
{
    const QByteArray dumpDir = qgetenv("PDFER_MD_DUMP_DIR");
    if (dumpDir.isEmpty())
        QSKIP("未设置 PDFER_MD_DUMP_DIR");

    const QStringList fixtures = {
        QStringLiteral("sample.pdf"),
        QStringLiteral("sample-rich.pdf"),
        QStringLiteral("sample-enhanced.pdf"),
        QStringLiteral("sample-word-table.pdf"),
        QStringLiteral("sample-navigation.pdf"),
        QStringLiteral("sample-inline.pdf"),
    };

    for (const QString& fixture : fixtures) {
        const QString stem = QFileInfo(fixture).completeBaseName();
        const QString dirPath = QString::fromLocal8Bit(dumpDir) + QLatin1Char('/') + stem;
        QVERIFY(QDir().mkpath(dirPath));

        QString error;
        QVERIFY2(Reader::exportPdfToMarkdown(
                     testData(fixture), dirPath + QLatin1Char('/') + stem + QStringLiteral(".md"),
                     QString(), Reader::MarkdownProgressFn(), nullptr, &error),
                 qPrintable(error));
    }
}

// Word/WPS 生成的 PDF 使用细矩形绘制表格线。
void MarkdownExport::wordGeneratedPdfConvertsFully()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("word.md"));

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-word-table.pdf")), output,
                                         QString(), Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));

    QString markdown;
    QVERIFY(readUtf8(output, &markdown));

    QVERIFY2(markdown.contains(QStringLiteral("- [往返转换测试文档](#page-1)")),
             qPrintable(markdown));
    QVERIFY(markdown.contains(QStringLiteral("### 往返转换测试文档")));
    QVERIFY2(markdown.contains(QStringLiteral("| 项目 | 数量 | 单价 |")), qPrintable(markdown));
    QVERIFY(markdown.contains(QStringLiteral("| 苹果 | 3 | 5.00 |")));
    QVERIFY(markdown.contains(QStringLiteral("| 香蕉 | 4 | 3.20 |")));

    QVERIFY(markdown.contains(QStringLiteral("E = mc^2 + y = 2x")));
    QVERIFY(markdown.contains(QStringLiteral("第一项：提取文字")));
    QVERIFY(markdown.contains(QStringLiteral("第二项：保留图片")));
    QVERIFY(markdown.contains(QStringLiteral("image-p1-1.jpeg")));
}

// 导出格式对齐 QtNotePad 的增强 Markdown 预览：目录、页锚点、页注释、
// GFM 表格、公式原文、图片。
void MarkdownExport::enhancedFormatMatchesQtNotePad()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("enhanced.md"));

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-enhanced.pdf")), output,
                                         QString(), Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));

    QString markdown;
    QVERIFY(readUtf8(output, &markdown));

    // 目录：按 PDF 大纲生成，层级用缩进，条目链接到页锚点。
    QVERIFY2(markdown.contains(QStringLiteral("## 目录")), qPrintable(markdown.left(800)));
    // 目录标题与 qtnp_pdf2md.py 一样做 CJK 空格清理。
    QVERIFY(markdown.contains(QStringLiteral("- [第一章概述](#page-1)")));
    QVERIFY(markdown.contains(QStringLiteral("  - [1.1 表格与公式](#page-1)")));

    // 每页锚点与页注释。
    QVERIFY(markdown.contains(QStringLiteral("<a id=\"page-1\"></a>")));
    QVERIFY(markdown.contains(QStringLiteral("<!-- page:1 size=595.00x842.00 -->")));
    QVERIFY(markdown.contains(QStringLiteral("<a id=\"page-2\"></a>")));

    // 标题层级。
    QVERIFY(markdown.contains(QStringLiteral("# Enhanced Markdown Fixture")));
    QVERIFY(markdown.contains(QStringLiteral("## Second Page")));

    // GFM 表格附在原始页面块之后。
    QVERIFY2(markdown.contains(QStringLiteral("| Item | Qty | Price |")), qPrintable(markdown));
    QVERIFY(markdown.contains(QStringLiteral("| Banana | 4 | 3.20 |")));

    QVERIFY(markdown.contains(QStringLiteral("\nE = mc^2 + y = 2x\n")));
    QVERIFY(markdown.contains(QStringLiteral("| --- | --- | --- |")));
    QVERIFY(markdown.indexOf(QStringLiteral("![](")) < markdown.indexOf(QStringLiteral("| Item")));

    // 图片资源。
    QCOMPARE(result.imageCount, 1);
    QVERIFY(markdown.contains(QStringLiteral("![](enhanced_images/image-p1-1.png)")));
}

void MarkdownExport::missingInputFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    Reader::MarkdownExportResult result;
    QString error;

    QVERIFY(!Reader::exportPdfToMarkdown(QStringLiteral("Z:/__pdfer_no_such_file__.pdf"),
                                         dir.filePath(QStringLiteral("out.md")), QString(),
                                         Reader::MarkdownProgressFn(), &result, &error));

    QVERIFY(!error.isEmpty());
}

void MarkdownExport::corruptInputFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString pdfPath = dir.filePath(QStringLiteral("broken.pdf"));

    {
        QFile file(pdfPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("this is not a PDF document");
    }

    Reader::MarkdownExportResult result;
    QString error;

    QVERIFY(!Reader::exportPdfToMarkdown(pdfPath, dir.filePath(QStringLiteral("out.md")), QString(),
                                         Reader::MarkdownProgressFn(), &result, &error));

    QVERIFY(!error.isEmpty());
}

void MarkdownExport::samplePdfConverts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString output = dir.filePath(QStringLiteral("sample.md"));

    Reader::MarkdownExportResult result;
    QString error;

    int lastDone = 0;
    int lastTotal = 0;

    const bool ok = Reader::exportPdfToMarkdown(
        testData(QStringLiteral("sample.pdf")), output, QString(),
        [&lastDone, &lastTotal](int done, int total) {
            lastDone = done;
            lastTotal = total;
            return true;
        },
        &result, &error);

    QVERIFY2(ok, qPrintable(error));
    QVERIFY(result.pageCount > 0);
    QVERIFY(result.imageCount == 0);
    QVERIFY(lastTotal == result.pageCount * 2);
    QVERIFY(lastDone <= lastTotal);

    QString markdown;
    QVERIFY(readUtf8(output, &markdown));
    QVERIFY(markdown.contains(QStringLiteral("PDF reader")));
}

void MarkdownExport::richPdfConverts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString output = dir.filePath(QStringLiteral("rich.md"));

    Reader::MarkdownExportResult result;
    QString error;

    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-rich.pdf")), output,
                                         QString(), Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));

    QString markdown;
    QVERIFY(readUtf8(output, &markdown));

    // 编号列表规则先于字号规则。
    QVERIFY(markdown.contains(QStringLiteral("# **PDFer** 转换测试")));
    QVERIFY(markdown.contains(QStringLiteral("\n1. 简介\n")));
    QVERIFY(markdown.contains(QStringLiteral("### **2.1** 英文段落")));

    // 行内样式。
    QVERIFY(markdown.contains(QStringLiteral("**bold**")));
    QVERIFY(markdown.contains(QStringLiteral("*italic*")));

    // 列表。
    QVERIFY(markdown.contains(QStringLiteral("- 第一项：提取文字")));
    QVERIFY(markdown.contains(QStringLiteral("第二项：保留图片")));

    // 图片与资源目录。
    QCOMPARE(result.imageCount, 1);
    QVERIFY(markdown.contains(QStringLiteral("![](rich_images/image-p1-1.png)")));
    QVERIFY(!result.assetsDirectory.isEmpty());
    QVERIFY(
        QFileInfo::exists(QDir(result.assetsDirectory).filePath(QStringLiteral("image-p1-1.png"))));

    // 参考实现至少采样三页才删除重复页眉页脚。
    QVERIFY(markdown.contains(QStringLiteral("- 1 -")));
    QVERIFY(markdown.contains(QStringLiteral("- 2 -")));

    // 第二页正文仍在。
    QVERIFY(markdown.contains(QStringLiteral("第二页用来验证跨页处理")));
}

void MarkdownExport::encryptedPdfRequiresPassword()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString pdf = testData(QStringLiteral("sample-encrypted.pdf"));
    const QString output = dir.filePath(QStringLiteral("encrypted.md"));

    QString error;

    // 密码错误：必须失败并给出提示。
    QVERIFY(!Reader::exportPdfToMarkdown(pdf, output, QStringLiteral("wrong-password"),
                                         Reader::MarkdownProgressFn(), nullptr, &error));

    QVERIFY(error.contains(QStringLiteral("密码")));
    QVERIFY(!QFileInfo::exists(output));

    // 正确密码：正常导出。
    QVERIFY2(Reader::exportPdfToMarkdown(pdf, output, QStringLiteral("pdfer"),
                                         Reader::MarkdownProgressFn(), nullptr, &error),
             qPrintable(error));

    QString markdown;
    QVERIFY(readUtf8(output, &markdown));
    QVERIFY(markdown.contains(QStringLiteral("PDF reader")));
}

void MarkdownExport::unicodePathConverts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString pdfPath = dir.filePath(QStringLiteral("示例 文档.pdf"));
    QVERIFY(QFile::copy(testData(QStringLiteral("sample.pdf")), pdfPath));

    const QString output = dir.filePath(QStringLiteral("导出 结果.md"));

    QString error;

    QVERIFY2(Reader::exportPdfToMarkdown(pdfPath, output, QString(), Reader::MarkdownProgressFn(),
                                         nullptr, &error),
             qPrintable(error));

    QVERIFY(QFileInfo::exists(output));
}

void MarkdownExport::cancelStopsExport()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString output = dir.filePath(QStringLiteral("cancelled.md"));

    QString error;
    int calls = 0;

    const bool ok = Reader::exportPdfToMarkdown(
        testData(QStringLiteral("sample.pdf")), output, QString(),
        [&calls](int, int) {
            ++calls;
            return false;
        },
        nullptr, &error);

    QVERIFY(!ok);
    QVERIFY(calls > 0);
    QVERIFY(error.contains(QStringLiteral("取消")));
    QVERIFY(!QFileInfo::exists(output));
}

void MarkdownExport::repeatExportPreservesExistingImages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QDir base(dir.path());
    QVERIFY(base.mkdir(QStringLiteral("report_images")));
    const QString oldImage = dir.filePath(QStringLiteral("report_images/image-p1-1.png"));
    const QString output = dir.filePath(QStringLiteral("report.md"));
    const QByteArray imageSentinel("existing asset");
    const QByteArray markdownSentinel("existing report");
    for (const auto& item : {qMakePair(oldImage, imageSentinel),
                             qMakePair(output, markdownSentinel)}) {
        QFile file(item.first);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(item.second), item.second.size());
    }

    const QString input = testData(QStringLiteral("sample-rich.pdf"));
    QString error;
    QVERIFY(!Reader::exportPdfToMarkdown(
        input, output, QString(), [](int done, int total) { return done <= total / 2; },
        nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("取消")));
    QCOMPARE(base.entryList(QDir::Dirs | QDir::NoDotAndDotDot),
             QStringList{QStringLiteral("report_images")});
    QString markdown;
    QVERIFY(readUtf8(output, &markdown));
    QCOMPARE(markdown, QString::fromUtf8(markdownSentinel));

    Reader::MarkdownExportResult result;
    QVERIFY2(Reader::exportPdfToMarkdown(input, output, QString(), {}, &result, &error),
             qPrintable(error));
    QFile existingAsset(oldImage);
    QVERIFY(existingAsset.open(QIODevice::ReadOnly));
    QCOMPARE(existingAsset.readAll(), imageSentinel);
    QCOMPARE(result.imageCount, 1);
    QVERIFY(QFileInfo::exists(QDir(result.assetsDirectory).filePath(QStringLiteral("image-p1-1.png"))));
    QVERIFY(readUtf8(output, &markdown));
    const QString resource = QFileInfo(result.assetsDirectory).fileName();
    QVERIFY(resource.startsWith(QStringLiteral("report_images-")));
    QVERIFY(markdown.contains(QStringLiteral("![](%1/image-p1-1.png)").arg(resource)));
}

// 阅读器里 QPdfDocument（PDFium）与 MuPDF 静态链接在同一个进程：两家的
// 第三方库（尤其 lcms2）会重名，曾导致导出直接崩溃。这里先让 Qt PDF 加载并
// 渲染一页，再走一遍导出流程。
void MarkdownExport::coexistsWithQtPdf()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QPdfDocument doc;
    QCOMPARE(doc.load(testData(QStringLiteral("sample-rich.pdf"))),
             QPdfDocument::Error::None);
    QVERIFY(!doc.render(0, QSize(400, 600)).isNull());

    const QString output = dir.filePath(QStringLiteral("qtpdf.md"));

    Reader::MarkdownExportResult result;
    QString error;

    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-rich.pdf")), output,
                                         QString(), Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));

    QVERIFY(QFileInfo::exists(output));
    QCOMPARE(result.pageCount, doc.pageCount());
}

void MarkdownExport::exportOptionsAndManifest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Reader::MarkdownExportOptions options;
    options.images = false;
    options.tables = false;
    options.tableOfContents = false;
    options.pageBreaks = true;
    Reader::MarkdownExportResult result;
    QString error;
    const QString modified = dir.filePath(QStringLiteral("nested/modified.md"));
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-enhanced.pdf")),
                                         modified, {}, {}, options, {}, &result, &error),
             qPrintable(error));
    QCOMPARE(result.imageCount, 0);
    QCOMPARE(result.ocrPageCount, 0);
    QString markdown;
    QVERIFY(readUtf8(modified, &markdown));
    QVERIFY(!markdown.contains(QStringLiteral("## 目录")));
    QVERIFY(!markdown.contains(QStringLiteral("| Item")));
    QVERIFY(!markdown.contains(QStringLiteral("![](")));
    QVERIFY(markdown.contains(QStringLiteral("Item")));
    QVERIFY(markdown.contains(QStringLiteral("\n---\n")));

    QFile manifest(QDir(result.assetsDirectory).filePath(QStringLiteral("_manifest.json")));
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(manifest.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), 2);
    QCOMPARE(root.value(QStringLiteral("page_count")).toInt(), 2);
    const auto page = root.value(QStringLiteral("pages")).toArray().first().toObject();
    QVERIFY(page.value(QStringLiteral("tables")).toArray().isEmpty());
    QVERIFY(page.value(QStringLiteral("image_area_ratio")).toDouble() > 0);
    QCOMPARE(root.value(QStringLiteral("stats")).toObject(), result.statistics);

    options.renderEmptyPages = true;
    options.manifest = true;
    const QString scan = dir.filePath(QStringLiteral("scan.md"));
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-scanned.pdf")),
                                         scan, {}, {}, options, {}, &result, &error),
             qPrintable(error));
    QVERIFY(readUtf8(scan, &markdown));
    QVERIFY(markdown.contains(QStringLiteral("![扫描页 1](scan_images/scanned-page-1.png)")));
    QVERIFY(markdown.contains(QStringLiteral("扫描/无文本页")));
    QCOMPARE(result.statistics.value(QStringLiteral("scanned_pages")).toInt(), 1);
    QVERIFY(!result.warnings.isEmpty());
    QFile preview(dir.filePath(QStringLiteral("scan_images/scanned-page-1.png")));
    QVERIFY(preview.open(QIODevice::ReadOnly));
    QFile scanManifest(dir.filePath(QStringLiteral("scan_images/_manifest.json")));
    QVERIFY(scanManifest.open(QIODevice::ReadOnly));
    const auto asset = QJsonDocument::fromJson(scanManifest.readAll()).object()
        .value(QStringLiteral("assets")).toArray().first().toObject();
    QCOMPARE(asset.value(QStringLiteral("kind")).toString(), QStringLiteral("page-preview"));
    const auto sha256 = QCryptographicHash::hash(preview.readAll(), QCryptographicHash::Sha256).toHex();
    QCOMPARE(asset.value(QStringLiteral("sha256")).toString(), QString::fromLatin1(sha256));

    options.manifest = false;
    options.renderEmptyPages = false;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-scanned.pdf")),
                                         dir.filePath(QStringLiteral("noassets.md")), {}, {},
                                         options, {}, &result, &error), qPrintable(error));
    QVERIFY(result.assetsDirectory.isEmpty());
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("noassets_images"))));
}

void MarkdownExport::fixedLayoutExportsPageRasters()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto input = testData(QStringLiteral("sample-rotated-links.pdf"));
    const auto output = dir.filePath(QStringLiteral("layout.md"));
    Reader::MarkdownExportOptions options;
    options.images = false;
    options.visualDpi = 144;
    options.vectorPages = true;
    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(input, output, {}, {}, options, {}, &result, &error),
             qPrintable(error));
    QCOMPARE(result.pageCount, 2);
    QCOMPARE(result.imageCount, 0);
    QDir assets(result.assetsDirectory);
    QFile manifest(assets.filePath(QStringLiteral("_manifest.json")));
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const auto root = QJsonDocument::fromJson(manifest.readAll()).object();
    const auto pages = root.value(QStringLiteral("pages")).toArray();
    QCOMPARE(pages.size(), 2);
    for (int index = 0; index < pages.size(); ++index) {
        const auto page = pages.at(index).toObject().value(QStringLiteral("page_preview")).toObject();
        QCOMPARE(page.value(QStringLiteral("dpi")).toInt(), 144);
        const QImage img(assets.filePath(page.value(QStringLiteral("file")).toString()));
        QVERIFY(!img.isNull());
        QCOMPARE(img.width(), qRound(page.value(QStringLiteral("width_pt")).toDouble() * 2));
        QCOMPARE(img.height(), qRound(page.value(QStringLiteral("height_pt")).toDouble() * 2));
    }
    const auto rendered = root.value(QStringLiteral("assets")).toArray();
    QCOMPARE(rendered.size(), 3);
    QCOMPARE(rendered.first().toObject().value(QStringLiteral("kind")).toString(),
             QStringLiteral("fixed-page"));

    const QString vectorPath = assets.filePath(root.value(QStringLiteral("vector_layout")).toString());
    QFile vectorBytes(vectorPath);
    QFile originalBytes(input);
    QVERIFY(vectorBytes.open(QIODevice::ReadOnly));
    QVERIFY(originalBytes.open(QIODevice::ReadOnly));
    QCOMPARE(vectorBytes.readAll(), originalBytes.readAll());
    QPdfDocument vector;
    QCOMPARE(vector.load(vectorPath), QPdfDocument::Error::None);
    QCOMPARE(vector.pageCount(), 2);
    for (int i = 0; i < vector.pageCount(); ++i) {
        const auto layout = pages.at(i).toObject().value(QStringLiteral("page_preview")).toObject();
        QCOMPARE(vector.pagePointSize(i), QSizeF(layout.value(QStringLiteral("width_pt")).toDouble(),
                                                layout.value(QStringLiteral("height_pt")).toDouble()));
    }

    options.manifest = false;
    const auto invalid = dir.filePath(QStringLiteral("invalid.md"));
    QVERIFY(!Reader::exportPdfToMarkdown(input, invalid, {}, {}, options, {}, nullptr, &error));
    QVERIFY(!QFileInfo::exists(invalid));
}

void MarkdownExport::cancelledVectorExportRemovesSnapshot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("layout.md"));
    QFile previous(output);
    QVERIFY(previous.open(QIODevice::WriteOnly));
    QCOMPARE(previous.write("previous"), 8);
    previous.close();

    Reader::MarkdownExportOptions options;
    options.visualDpi = 144;
    options.vectorPages = true;
    QString error;
    const auto input = testData(QStringLiteral("sample-rotated-links.pdf"));
    QVERIFY(!Reader::exportPdfToMarkdown(input, output, {}, {}, options,
        [](int done, int total) { return done <= total / 2; }, nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("取消")));
    QString content;
    QVERIFY(readUtf8(output, &content));
    QCOMPARE(content, QStringLiteral("previous"));
    QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
             QStringList{QStringLiteral("layout.md")});
}

void MarkdownExport::ownerPasswordAllowsExport()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto input = testData(QStringLiteral("sample-restricted.pdf"));
    const auto output = dir.filePath(QStringLiteral("layout.md"));
    Reader::MarkdownExportOptions options;
    options.visualDpi = 144;
    options.vectorPages = true;
    QString error;
    QVERIFY(!Reader::exportPdfToMarkdown(input, output, QStringLiteral("review"), {}, options,
                                         {}, nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("复制")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("layout_images"))));

    Reader::MarkdownExportResult result;
    QVERIFY2(Reader::exportPdfToMarkdown(input, output, QStringLiteral("qa-owner"), {}, options,
                                         {}, &result, &error), qPrintable(error));
    QFile source(input);
    QFile vector(QDir(result.assetsDirectory).filePath(QStringLiteral("layout-vector.pdf")));
    QVERIFY(source.open(QIODevice::ReadOnly));
    QVERIFY(vector.open(QIODevice::ReadOnly));
    QCOMPARE(vector.readAll(), source.readAll());
}

void MarkdownExport::rotatedLinksFollowText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("rotated.md"));
    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-rotated-links.pdf")),
                                         output, {}, {}, &result, &error), qPrintable(error));
    QString markdown;
    QVERIFY(readUtf8(output, &markdown));
    QVERIFY2(markdown.contains(QStringLiteral("[A rotated page links to Example.](https://example.org/abc)")),
             qPrintable(markdown));
    QVERIFY2(markdown.contains(QStringLiteral("[An internal link points to the next page.](#page-2)")),
             qPrintable(markdown));

    QFile manifest(QDir(result.assetsDirectory).filePath(QStringLiteral("_manifest.json")));
    QVERIFY(manifest.open(QIODevice::ReadOnly));
    const auto page = QJsonDocument::fromJson(manifest.readAll()).object()
        .value(QStringLiteral("pages")).toArray().first().toObject();
    QCOMPARE(page.value(QStringLiteral("rotation")).toInt(), 90);
    const auto links = page.value(QStringLiteral("links")).toArray();
    QCOMPARE(links.size(), 2);
    QVERIFY(links.first().toObject().value(QStringLiteral("bbox")).toArray().first().toDouble() > 400);
}

void MarkdownExport::fragmentedTableGridUsesAllTouchingRules()
{
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    QVERIFY(ctx);
    const QByteArray input = testData(QStringLiteral("sample-fragmented-grid.pdf")).toUtf8();
    fz_document* doc = nullptr;
    fz_page* page = nullptr;
    const char* message = nullptr;
    fz_rect bounds = fz_empty_rect;
    fz_var(doc);
    fz_var(page);
    fz_var(message);
    fz_var(bounds);
    fz_try(ctx)
    {
        fz_register_document_handlers(ctx);
        doc = fz_open_document(ctx, input.constData());
        page = fz_load_page(ctx, doc, 0);
        bounds = fz_bound_page(ctx, page);
    }
    fz_catch(ctx)
    {
        message = fz_caught_message(ctx);
    }
    const auto grids = message ? std::vector<Reader::PdfTableGrid>() :
        Reader::findPdfTableGrids(ctx, page, fz_identity, bounds, nullptr, &message);
    const QString error = QString::fromUtf8(message);
    fz_drop_page(ctx, page);
    fz_drop_document(ctx, doc);
    fz_drop_context(ctx);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(grids.size(), std::size_t(1));
    QCOMPARE(grids.front().rows.size(), std::size_t(1));
    QCOMPARE(grids.front().rows.front().size(), std::size_t(2));
    QCOMPARE(grids.front().bounds.x0, 5.0f);
    QCOMPARE(grids.front().bounds.x1, 25.0f);
}

void MarkdownExport::deferredOutputPreservesExistingFilesOnCancel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QDir base(dir.path());
    QVERIFY(base.mkdir(QStringLiteral("deferred_images")));
    const QString path = dir.filePath(QStringLiteral("deferred.md"));
    QFile oldMarkdown(path);
    QVERIFY(oldMarkdown.open(QIODevice::WriteOnly));
    QCOMPARE(oldMarkdown.write("previous export"), 15);
    oldMarkdown.close();

    Reader::MarkdownExportOptions options;
    options.manifest = false;
    const QString input = testData(QStringLiteral("sample-rich.pdf"));
    QString error;
    QVERIFY(!Reader::exportPdfToMarkdown(input, path, {}, {}, options,
        [](int done, int total) { return done <= total / 2; }, nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("取消")));
    QString markdown;
    QVERIFY(readUtf8(path, &markdown));
    QCOMPARE(markdown, QStringLiteral("previous export"));
    QCOMPARE(base.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name),
             (QStringList{QStringLiteral("deferred.md"), QStringLiteral("deferred_images")}));

    Reader::MarkdownExportResult result;
    QVERIFY2(Reader::exportPdfToMarkdown(input, path, {}, {}, options, {}, &result, &error),
             qPrintable(error));
    QVERIFY(readUtf8(path, &markdown));
    const QString assets = QFileInfo(result.assetsDirectory).fileName();
    QVERIFY(assets.startsWith(QStringLiteral("deferred_images-")));
    QVERIFY(markdown.contains(QStringLiteral("assets=\"%1\"").arg(assets)));
    QVERIFY(markdown.contains(QStringLiteral("![](%1/image-p1-1.png)").arg(assets)));
    QVERIFY(!QFileInfo::exists(QDir(result.assetsDirectory).filePath(QStringLiteral("_manifest.json"))));
}

QTEST_MAIN(MarkdownExport)
#include "markdown_export.moc"
