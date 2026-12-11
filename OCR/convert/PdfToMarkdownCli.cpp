#include "PdfToMarkdown.h"
#include "../../READER/app/AppLanguage.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QFile>
#include <QTextStream>

#include <cstdio>

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("pdfer_pdf2md"));
    QCoreApplication::setApplicationVersion(QStringLiteral(PDFER_APP_VERSION));
    QTranslator translator;
    Reader::installTranslation(translator, true);

    QCommandLineParser parser;
    parser.setApplicationDescription(QCoreApplication::translate("PdfToMarkdownCli", "PDF 转 Markdown（默认使用文字层）"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption sourceHash(QStringLiteral("source-sha256"),
        QCoreApplication::translate("PdfToMarkdownCli", "显示编译进程序的工程源码指纹"));
    parser.addOption(sourceHash);
    const QCommandLineOption documentProfile(QStringLiteral("lossless-document"),
        QCoreApplication::translate("PdfToMarkdownCli", "原生文字 + 原版版式资源包（需要 Python/PyMuPDF，不使用 OCR）"));
    parser.addOption(documentProfile);
    parser.addPositionalArgument(QStringLiteral("pdf"), QCoreApplication::translate("PdfToMarkdownCli", "输入 PDF"));
    const QCommandLineOption output(QStringLiteral("out"), QCoreApplication::translate("PdfToMarkdownCli", "Markdown 输出路径"), QStringLiteral("md"));
    const QCommandLineOption password(QStringLiteral("password"), QCoreApplication::translate("PdfToMarkdownCli", "输入 PDF 的口令"), QStringLiteral("password"));
    const QCommandLineOption noManifest(QStringLiteral("no-manifest"), QCoreApplication::translate("PdfToMarkdownCli", "省略 JSON 转换清单"));
    const QCommandLineOption noImages(QStringLiteral("no-images"), QCoreApplication::translate("PdfToMarkdownCli", "省略内嵌图片"));
    const QCommandLineOption noTables(QStringLiteral("no-tables"), QCoreApplication::translate("PdfToMarkdownCli", "将表格保留为原始文本块"));
    const QCommandLineOption noToc(QStringLiteral("no-toc"), QCoreApplication::translate("PdfToMarkdownCli", "省略目录"));
    const QCommandLineOption keepChrome(QStringLiteral("keep-chrome"), QCoreApplication::translate("PdfToMarkdownCli", "保留重复页眉页脚"));
    const QCommandLineOption pageBreaks(QStringLiteral("page-breaks"), QCoreApplication::translate("PdfToMarkdownCli", "插入分页分隔线"));
    const QCommandLineOption previews(QStringLiteral("render-empty-pages"), QCoreApplication::translate("PdfToMarkdownCli", "为扫描页和空白页渲染整页预览"));
    const QCommandLineOption visual(QStringLiteral("visual-dpi"),
                                    QCoreApplication::translate("PdfToMarkdownCli", "以指定 DPI 保留每页的可见版面（PNG，需要清单）"),
                                    QStringLiteral("dpi"));
    const QCommandLineOption vectors(QStringLiteral("vector-pages"),
                                     QCoreApplication::translate("PdfToMarkdownCli", "封存完整原始 PDF（要求 --visual-dpi）"));
    const QCommandLineOption debug(QStringLiteral("debug"), QCoreApplication::translate("PdfToMarkdownCli", "失败时显示输入和输出路径"));
    const QCommandLineOption ocrLanguage(QStringLiteral("ocr-lang"),
        QCoreApplication::translate("PdfToMarkdownCli", "为扫描页启用 OCR，例如 eng 或 chi_sim+eng"), QStringLiteral("language"));
    const QCommandLineOption tessdata(QStringLiteral("tessdata"),
        QCoreApplication::translate("PdfToMarkdownCli", "OCR 模型目录（可选）"), QStringLiteral("directory"));
    parser.addOptions({output, password, noManifest, noImages, noTables, noToc,
                       keepChrome, pageBreaks, previews, visual, vectors, debug,
                       ocrLanguage, tessdata});
    parser.process(app);
    if (parser.isSet(sourceHash)) {
        std::puts(PDFER_SOURCE_SHA256);
        return 0;
    }
    if (parser.positionalArguments().size() != 1 || !parser.isSet(output) || parser.value(output).isEmpty())
        parser.showHelp(2);

    QTextStream errors(stderr);
    Reader::OcrOptions ocr;
    if (parser.isSet(ocrLanguage)) {
#if defined(PDFER_HAVE_MUPDF_OCR)
        ocr.enabled = true;
        ocr.language = parser.value(ocrLanguage).trimmed();
        if (ocr.language.isEmpty()) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "--ocr-lang 至少需要指定一种语言。\n");
            return 2;
        }
        ocr.tessdataPath = parser.value(tessdata);
#else
        errors << QCoreApplication::translate("PdfToMarkdownCli", "当前构建未启用 OCR。\n");
        return 2;
#endif
    } else if (parser.isSet(tessdata)) {
        errors << QCoreApplication::translate("PdfToMarkdownCli", "--tessdata 需与 --ocr-lang 一起使用。\n");
        return 2;
    }
    const QFileInfo inputInfo(parser.positionalArguments().constFirst());
    const QFileInfo outputInfo(parser.value(output));
    if (!inputInfo.isFile() || inputInfo.suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) != 0) {
        errors << QCoreApplication::translate("PdfToMarkdownCli", "输入必须是现有 PDF 文件\n");
        return 2;
    }
    const QString input = inputInfo.canonicalFilePath();
    const QString path = outputInfo.canonicalFilePath().isEmpty() ? outputInfo.absoluteFilePath()
                                                                 : outputInfo.canonicalFilePath();
    if (input == path) {
        errors << QCoreApplication::translate("PdfToMarkdownCli", "输出路径不能与输入相同\n");
        return 2;
    }

    if (parser.isSet(documentProfile)) {
        if (parser.isSet(ocrLanguage) || parser.isSet(tessdata) || parser.isSet(noManifest) ||
            parser.isSet(noImages) || parser.isSet(noTables) || parser.isSet(noToc) ||
            parser.isSet(visual) || parser.isSet(vectors)) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "原版文档模式不能与 OCR、资源省略或旧版版式选项组合。\n");
            return 2;
        }
        QString python;
        for (const QString& candidate : {QStringLiteral("python3"), QStringLiteral("python"), QStringLiteral("py")}) {
            python = QStandardPaths::findExecutable(candidate);
            if (!python.isEmpty()) break;
        }
        if (python.isEmpty()) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "原版文档模式需要 Python 和 PyMuPDF；未找到 Python。\n");
            return 2;
        }
        QTemporaryDir directory;
        QFile resource(QStringLiteral(":/pdfer-tools/pdfer_document.py"));
        if (!directory.isValid() || !resource.open(QIODevice::ReadOnly)) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "无法读取内嵌原版文档转换器。\n");
            return 1;
        }
        const QByteArray bytes = resource.readAll();
        const QString script = directory.filePath(QStringLiteral("pdfer_document.py"));
        QFile extracted(script);
        if (!extracted.open(QIODevice::WriteOnly) || extracted.write(bytes) != bytes.size()) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "无法释放原版文档转换器。\n");
            return 1;
        }
        extracted.close();
        QStringList arguments;
        if (QFileInfo(python).baseName().compare(QStringLiteral("py"), Qt::CaseInsensitive) == 0)
            arguments << QStringLiteral("-3");
        arguments << QStringLiteral("-X") << QStringLiteral("utf8") << script << input
                  << QStringLiteral("--out") << path;
        if (parser.isSet(password)) arguments << QStringLiteral("--password") << parser.value(password);
        QProcess process;
        process.setProcessChannelMode(QProcess::ForwardedChannels);
        process.start(python, arguments);
        if (!process.waitForStarted(10000) || !process.waitForFinished(-1) ||
            process.exitStatus() != QProcess::NormalExit) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "原版文档转换进程失败：%1\n").arg(process.errorString());
            return 1;
        }
        return process.exitCode();
    }

    Reader::MarkdownExportOptions options;
    options.manifest = !parser.isSet(noManifest);
    options.images = !parser.isSet(noImages);
    options.tables = !parser.isSet(noTables);
    options.tableOfContents = !parser.isSet(noToc);
    options.keepChrome = parser.isSet(keepChrome);
    options.pageBreaks = parser.isSet(pageBreaks);
    options.renderEmptyPages = parser.isSet(previews);
    if (parser.isSet(visual)) {
        bool ok = false;
        options.visualDpi = parser.value(visual).toInt(&ok);
        if (!ok || options.visualDpi <= 0) {
            errors << QCoreApplication::translate("PdfToMarkdownCli", "--visual-dpi 需要正整数。\n");
            return 2;
        }
    }
    options.vectorPages = parser.isSet(vectors);
    Reader::MarkdownExportResult result;
    QString error;
    if (!Reader::exportPdfToMarkdown(input, path, parser.value(password), ocr,
                                     options, {}, &result, &error)) {
        if (parser.isSet(debug))
            errors << QCoreApplication::translate("PdfToMarkdownCli", "输入：%1\n输出：%2\n").arg(input, path);
        errors << QCoreApplication::translate("PdfToMarkdownCli", "转换失败：") << error << Qt::endl;
        return 1;
    }

    const QFileInfo actualOutput(path);
    const QString assets = result.assetsDirectory.isEmpty()
        ? actualOutput.dir().filePath(actualOutput.completeBaseName() + QStringLiteral("_images"))
        : result.assetsDirectory;
    QTextStream out(stdout);
    out << "OUTPUT=" << path << Qt::endl
        << "ASSETS=" << assets << Qt::endl
        << "STATS=" << QString::fromUtf8(QJsonDocument(result.statistics).toJson(QJsonDocument::Compact)) << Qt::endl;
    for (const QString& warning : result.warnings)
        errors << "WARNING=" << warning << Qt::endl;
    return 0;
}
