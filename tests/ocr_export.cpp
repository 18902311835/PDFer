#include "PdfToMarkdown.h"


#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QString testData(const QString& name)
{
    return QStringLiteral(PDFER_TEST_DATA_DIR "/") + name;
}

QString readUtf8(const QString& path, QString* text)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString();
    *text = QString::fromUtf8(file.readAll());
    return *text;
}

QString tessdataDirectory()
{
#ifdef PDFER_TEST_TESSDATA_DIR
    const QString bundled = QString::fromUtf8(PDFER_TEST_TESSDATA_DIR);
    if (QFileInfo::exists(bundled + QStringLiteral("/eng.traineddata")))
        return bundled;
#endif
    const QStringList candidates = {
        QStringLiteral("/usr/share/tesseract-ocr/5/tessdata"),
        QStringLiteral("/usr/share/tesseract-ocr/4.00/tessdata"),
        QStringLiteral("/usr/share/tessdata"),
    };
    for (const QString& dir : candidates) {
        if (QFileInfo::exists(dir + QStringLiteral("/eng.traineddata")))
            return dir;
    }
    return QString();
}

} // namespace

class OcrExport : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void scannedPdfWithoutOcrHasNoText();
    void scannedPdfWithOcrExtractsText();
    void unicodeModelDirectoryWorks();
    void cancellationStopsOcr();
    void mixedDocumentUsesOcrOnlyOnArtwork();
    void corruptLanguageModelRollsBackExport();
    void textLayerDoesNotRequireLanguageFiles();
    void chineseScannedPdfWithOcrExtractsText();
    void scannedTableFormulaColumns();
};

void OcrExport::initTestCase()
{
#ifdef PDFER_HAVE_MUPDF_OCR
    // An OCR build must exercise OCR; missing release inputs are failures.
    const QString tessdata = tessdataDirectory();
    QVERIFY2(!tessdata.isEmpty(), "OCR build requires eng.traineddata");
    QVERIFY2(QFileInfo::exists(tessdata + QStringLiteral("/chi_sim.traineddata")),
             "OCR build requires chi_sim.traineddata");
    for (const auto* name : {"sample-scanned.pdf", "sample-scanned1.pdf",
                             "sample-ocr-mixed.pdf", "sample-scanned-table.pdf"}) {
        QVERIFY2(QFileInfo::exists(testData(QString::fromLatin1(name))), name);
    }
#endif
}

void OcrExport::unicodeModelDirectoryWorks()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString models = directory.filePath(QStringLiteral("语言模型 数据"));
    QVERIFY(QDir().mkpath(models));
    QVERIFY(QFile::copy(tessdataDirectory() + QStringLiteral("/eng.traineddata"),
                        models + QStringLiteral("/eng.traineddata")));
    Reader::OcrOptions options;
    options.enabled = true;
    options.language = QStringLiteral("eng");
    options.tessdataPath = models;
    Reader::MarkdownExportResult result;
    QString error;
    const QString output = directory.filePath(QStringLiteral("识别结果.md"));
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-scanned.pdf")), output,
                                       {}, options, {}, &result, &error), qPrintable(error));
    QVERIFY(result.ocrPageCount > 0);
    QString text;
    QVERIFY(readUtf8(output, &text).contains(QStringLiteral("Hello scanned world"), Qt::CaseInsensitive));
#endif
}

// 中文扫描件（300 DPI 分条存放的图片页）的回归用例。OCR 设备必须用与
// fz_run_page 相同的 ctm 渲染整页，否则实际按 72 DPI 出图，中文全是乱码。
void OcrExport::chineseScannedPdfWithOcrExtractsText()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    const QString tessdata = tessdataDirectory();
    if (tessdata.isEmpty() ||
        !QFileInfo::exists(tessdata + QStringLiteral("/chi_sim.traineddata"))) {
        QSKIP("没有找到 chi_sim.traineddata");
    }
    const QString sample = testData(QStringLiteral("sample-scanned1.pdf"));
    QVERIFY2(QFileInfo::exists(sample), "Missing generated Chinese OCR fixture: sample-scanned1.pdf");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("chinese.md"));

    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("chi_sim+eng");
    ocr.tessdataPath = tessdata;

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(sample, output, QString(), ocr,
                                         Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));
    QCOMPARE(result.pageCount, 2);
    QCOMPARE(result.ocrPageCount, 2);

    // 调试辅助：设置 PDFER_OCR_DUMP 可把导出结果复制出来人工检查。
    const QByteArray dumpPath = qgetenv("PDFER_OCR_DUMP");
    if (!dumpPath.isEmpty()) {
        QFile::remove(QString::fromLocal8Bit(dumpPath));
        QFile::copy(output, QString::fromLocal8Bit(dumpPath));
    }

    QString text;
    readUtf8(output, &text);
    QVERIFY2(text.contains(QStringLiteral("系统记录")), qPrintable(text.left(600)));
    QVERIFY2(text.contains(QStringLiteral("质量检查")), qPrintable(text.left(600)));
    // OCR 页不猜标题，避免出现「# ESQ」这类噪声。
    QVERIFY(!text.contains(QStringLiteral("###")));

    // 同一视觉行中独立排版的文字片段应合并。
    QVERIFY2(text.contains(QStringLiteral("展馆开放时间")), qPrintable(text));
    // 居中公式输出为 $$ 块，块内不做 Markdown 转义。
    QVERIFY2(text.contains(QStringLiteral("$$")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("Pr(")), qPrintable(text));
    QVERIFY2(!text.contains(QStringLiteral("\\|")), qPrintable(text));
    // OCR 页不导出图片。
    QCOMPARE(result.imageCount, 0);
    QVERIFY(result.assetsDirectory.isEmpty());
#endif
}

// 不启用 OCR 时，扫描件（纯图片页）不能凭空产生文字。
void OcrExport::scannedPdfWithoutOcrHasNoText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("plain.md"));

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-scanned.pdf")), output,
                                         QString(), Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));
    QCOMPARE(result.ocrPageCount, 0);

    // 扫描页会被当作图片导出，因此 Markdown 里可能有图片链接，但不应有正文文字；
    // 与 QtNotePad 的 pdf2md 一样给出「扫描/无文本页」提示。
    QString text;
    readUtf8(output, &text);
    QVERIFY(!text.contains(QStringLiteral("PDFer"), Qt::CaseInsensitive));
    QVERIFY(!text.contains(QStringLiteral("scanned-page-")));
    QVERIFY(text.contains(QStringLiteral("扫描/无文本页")));
    QVERIFY(result.imageCount >= 1);
}

void OcrExport::scannedPdfWithOcrExtractsText()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    const QString tessdata = tessdataDirectory();
    if (tessdata.isEmpty())
        QSKIP("没有找到 tessdata（需要 eng.traineddata）");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("ocr.md"));

    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("eng");
    ocr.tessdataPath = tessdata;

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-scanned.pdf")), output,
                                         QString(), ocr, Reader::MarkdownProgressFn(), &result,
                                         &error),
             qPrintable(error));

    QCOMPARE(result.pageCount, 1);
    QCOMPARE(result.ocrPageCount, 1);

    QString text;
    readUtf8(output, &text);
    QVERIFY2(!text.trimmed().isEmpty(), "OCR 没有输出任何文字");

    // Tesseract 对合成图片的识别结果允许少量误差，这里只要求关键词命中。
    const bool matched = text.contains(QStringLiteral("PDFer"), Qt::CaseInsensitive) ||
                         text.contains(QStringLiteral("OCR"), Qt::CaseInsensitive) ||
                         text.contains(QStringLiteral("12345")) ||
                         text.contains(QStringLiteral("scanned"), Qt::CaseInsensitive);
    QVERIFY2(matched, qPrintable(text.left(400)));
#endif
}

void OcrExport::cancellationStopsOcr()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    const QString tessdata = tessdataDirectory();
    if (tessdata.isEmpty())
        QSKIP("没有找到 tessdata（需要 eng.traineddata）");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("cancelled.md"));

    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("eng");
    ocr.tessdataPath = tessdata;

    Reader::MarkdownExportResult result;
    QString error;
    int firstPageProgressCalls = 0;
    const bool ok = Reader::exportPdfToMarkdown(
        testData(QStringLiteral("sample-scanned.pdf")), output, QString(), ocr,
        [&firstPageProgressCalls](int done, int) {
            // 第一次 done=1 来自第一遍扫描。第二次来自 Tesseract 内部回调。
            return done != 1 || ++firstPageProgressCalls == 1;
        }, &result, &error);

    QVERIFY(!ok);
    QCOMPARE(firstPageProgressCalls, 2);
    QVERIFY(error.contains(QStringLiteral("取消")));
    QVERIFY(!QFileInfo::exists(output));
#endif
}

void OcrExport::mixedDocumentUsesOcrOnlyOnArtwork()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    const QString tessdata = tessdataDirectory();
    if (tessdata.isEmpty())
        QSKIP("没有找到 tessdata（需要 eng.traineddata）");
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("nested/mixed.md"));

    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("eng");
    ocr.tessdataPath = tessdata;
    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-ocr-mixed.pdf")),
                                         output, {}, ocr, {}, &result, &error), qPrintable(error));
    QCOMPARE(result.pageCount, 4);
    QCOMPARE(result.ocrPageCount, 2);
    QCOMPARE(result.imageCount, 2);
    QCOMPARE(result.warnings.size(), 1);
    QVERIFY(result.warnings.first().contains(QStringLiteral("第 4 页")));

    QString text;
    QVERIFY(!readUtf8(output, &text).isEmpty());
    const int cover = text.indexOf(QStringLiteral("Cover"));
    const int blank = text.indexOf(QStringLiteral("空白/无文本页"));
    const int scanned = text.indexOf(QStringLiteral("12345"));
    const int fallback = text.indexOf(QStringLiteral("OCR 未识别到文字"));
    QVERIFY2(cover >= 0 && blank > cover && scanned > blank && fallback > scanned, qPrintable(text));
    QVERIFY(QFileInfo::exists(QDir(result.assetsDirectory).filePath(QStringLiteral("image-0002.png"))));
#endif
}

void OcrExport::corruptLanguageModelRollsBackExport()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QDir base(dir.path());
    QVERIFY(base.mkdir(QStringLiteral("models")));
    QFile bad(dir.filePath(QStringLiteral("models/eng.traineddata")));
    QVERIFY(bad.open(QIODevice::WriteOnly));
    QCOMPARE(bad.write("invalid model"), 13);
    bad.close();

    const QString output = dir.filePath(QStringLiteral("report.md"));
    QFile previous(output);
    QVERIFY(previous.open(QIODevice::WriteOnly));
    QCOMPARE(previous.write("previous report"), 15);
    previous.close();

    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("eng");
    ocr.tessdataPath = dir.filePath(QStringLiteral("models"));
    QString error;
    const bool converted = Reader::exportPdfToMarkdown(testData(QStringLiteral("sample-ocr-mixed.pdf")),
                                                       output, {}, ocr, {}, nullptr, &error);
    QVERIFY(!converted);
    QVERIFY2(error.contains(QStringLiteral("第 3 页 OCR 失败")), qPrintable(error));
    QString text;
    QCOMPARE(readUtf8(output, &text), QStringLiteral("previous report"));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("report_assets"))));
#endif
}

void OcrExport::textLayerDoesNotRequireLanguageFiles()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("digital.md"));
    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("eng");
    ocr.tessdataPath = dir.path(); // 故意留空，不提供 eng.traineddata。
    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(testData(QStringLiteral("sample.pdf")), output,
                                         {}, ocr, {}, &result, &error), qPrintable(error));
    QCOMPARE(result.ocrPageCount, 0);
    QString text;
    QVERIFY(readUtf8(output, &text).contains(QStringLiteral("PDF reader")));
    ocr.force = true;
    QVERIFY(!Reader::exportPdfToMarkdown(testData(QStringLiteral("sample.pdf")),
                                         output, {}, ocr, {}, nullptr, &error));
    QVERIFY(error.contains(QStringLiteral("eng.traineddata")));
    QString after;
    QCOMPARE(readUtf8(output, &after), text);
#endif
}

// 扫描件版面回归：无表格线的表格、居中公式、双栏图注、嵌套列表。
void OcrExport::scannedTableFormulaColumns()
{
#ifndef PDFER_HAVE_MUPDF_OCR
    QSKIP("当前构建没有启用 MuPDF OCR");
#else
    const QString tessdata = tessdataDirectory();
    if (tessdata.isEmpty() ||
        !QFileInfo::exists(tessdata + QStringLiteral("/chi_sim.traineddata"))) {
        QSKIP("没有找到 chi_sim.traineddata");
    }
    const QString sample = testData(QStringLiteral("sample-scanned-table.pdf"));
    if (!QFileInfo::exists(sample))
        QSKIP("缺少扫描表格 fixture：sample-scanned-table.pdf");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("table.md"));

    Reader::OcrOptions ocr;
    ocr.enabled = true;
    ocr.language = QStringLiteral("chi_sim+eng");
    ocr.tessdataPath = tessdata;

    Reader::MarkdownExportResult result;
    QString error;
    QVERIFY2(Reader::exportPdfToMarkdown(sample, output, QString(), ocr,
                                         Reader::MarkdownProgressFn(), &result, &error),
             qPrintable(error));
    QCOMPARE(result.pageCount, 1);
    QCOMPARE(result.ocrPageCount, 1);
    // OCR 页不导出图片。
    QCOMPARE(result.imageCount, 0);
    QVERIFY(result.assetsDirectory.isEmpty());

    const QByteArray dumpPath = qgetenv("PDFER_OCR_DUMP");
    if (!dumpPath.isEmpty()) {
        QFile::remove(QString::fromLocal8Bit(dumpPath));
        QFile::copy(output, QString::fromLocal8Bit(dumpPath));
    }

    QString text;
    readUtf8(output, &text);

    // 表格：表头 + 分隔行 + 两行数据，分隔行里有两个数字列（Qty / Price）。
    int tableLines = 0;
    int numericColumns = 0;
    for (const QString& line : text.split(QLatin1Char('\n'))) {
        if (line.trimmed().startsWith(QStringLiteral("| ")))
            ++tableLines;
        if (line.contains(QStringLiteral("---:"))) {
            numericColumns = line.count(QStringLiteral("---:"));
        }
    }
    QVERIFY2(tableLines >= 4, qPrintable(text.left(800)));
    QVERIFY2(numericColumns >= 2, qPrintable(text.left(800)));
    QVERIFY2(text.contains(QStringLiteral("5.00")) || text.contains(QStringLiteral("3.20")),
             qPrintable(text.left(800)));

    // 居中公式。
    QVERIFY2(text.contains(QStringLiteral("$$")), qPrintable(text.left(800)));
    QVERIFY2(text.contains(QStringLiteral("2x")), qPrintable(text.left(800)));

    // 双栏图注：左栏中文在右栏英文之前。
    const int leftCaption = text.indexOf(QStringLiteral("左栏"));
    const int rightCaption = text.indexOf(QStringLiteral("Figure"), 0, Qt::CaseInsensitive);
    QVERIFY2(leftCaption >= 0, qPrintable(text.left(800)));
    QVERIFY2(rightCaption > leftCaption, qPrintable(text.left(800)));

    // 嵌套列表：第二项缩进两空格。
    QVERIFY2(text.contains(QStringLiteral("Nested item")), qPrintable(text.left(800)));
    QVERIFY2(text.contains(QStringLiteral("\n  2. Nested item")) ||
                 text.contains(QStringLiteral("\n  2.  Nested item")),
             qPrintable(text.left(800)));
#endif
}

QTEST_GUILESS_MAIN(OcrExport)
#include "ocr_export.moc"
