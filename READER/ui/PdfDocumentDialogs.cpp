#include "PdfDocumentDialogs.h"

#include "PdfDocumentOperations.h"
#include "PdfEditSession.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPageRanges>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPrintDialog>
#include <QPrinter>
#include <QPrinterInfo>
#include <QProgressDialog>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>

namespace Reader {
namespace {

QList<QPageRanges::Range> selectedRanges(const QPrinter& printer, int currentPage, int total)
{
    if (printer.printRange() == QPrinter::CurrentPage)
        return {{currentPage + 1, currentPage + 1}};
    if (printer.printRange() != QPrinter::PageRange)
        return {{1, total}};
    auto ranges = printer.pageRanges().toRangeList();
    if (ranges.isEmpty() && printer.fromPage() > 0 && printer.toPage() >= printer.fromPage())
        ranges.append({printer.fromPage(), printer.toPage()});
    return ranges;
}

}

void printDocument(QWidget* parent, PdfDocumentOperations& document, int currentPage,
                   const QString& displayName)
{
    if (QPrinterInfo::availablePrinterNames().isEmpty()) {
        QMessageBox::warning(parent, QCoreApplication::translate("PdfDocumentDialogs", "无法打印"), QCoreApplication::translate("PdfDocumentDialogs", "系统没有可用的打印机。"));
        return;
    }
    QPrinter printer(QPrinter::HighResolution);
    QPrintDialog dialog(&printer, parent);
    dialog.setWindowTitle(QCoreApplication::translate("PdfDocumentDialogs", "打印 PDF"));
    dialog.setMinMax(1, document.pageCount());
    dialog.setOption(QAbstractPrintDialog::PrintPageRange);
    dialog.setOption(QAbstractPrintDialog::PrintCurrentPage);
    dialog.setOption(QAbstractPrintDialog::PrintSelection, false);
    dialog.setOption(QAbstractPrintDialog::PrintToFile, false);

    if (dialog.exec() != QDialog::Accepted)
        return;

    auto ranges = selectedRanges(printer, currentPage, document.pageCount());
    const bool reverse = printer.pageOrder() == QPrinter::LastPageFirst;
    if (reverse)
        std::reverse(ranges.begin(), ranges.end());

    qint64 pages = 0;
    for (const auto& range : ranges) {
        if (range.from < 1 || range.to > document.pageCount() || range.from > range.to) {
            QMessageBox::warning(parent, QCoreApplication::translate("PdfDocumentDialogs", "无法打印"), QCoreApplication::translate("PdfDocumentDialogs", "页码范围超出文档。"));
            return;
        }
        pages += qint64(range.to) - range.from + 1;
    }
    const int copies = printer.supportsMultipleCopies() ? 1 : qMax(1, printer.copyCount());
    const bool collated = printer.collateCopies();
    if (pages <= 0 || pages > std::numeric_limits<int>::max() / copies) {
        QMessageBox::warning(parent, QCoreApplication::translate("PdfDocumentDialogs", "无法打印"), QCoreApplication::translate("PdfDocumentDialogs", "请选择有效的打印范围与份数。"));
        return;
    }
    if (copies > 1)
        printer.setCopyCount(1);
    printer.setDocName(displayName);
    printer.setFullPage(false);

    QPainter painter;
    if (!painter.begin(&printer)) {
        QMessageBox::warning(parent, QCoreApplication::translate("PdfDocumentDialogs", "无法打印"), QCoreApplication::translate("PdfDocumentDialogs", "打印设备无法开始作业。"));
        return;
    }
    QProgressDialog progress(QCoreApplication::translate("PdfDocumentDialogs", "正在生成打印页…"), QCoreApplication::translate("PdfDocumentDialogs", "取消"), 0,
                             static_cast<int>(pages * copies), parent);
    progress.setWindowModality(Qt::WindowModal);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    progress.setMinimumDuration(300);
    progress.setValue(0);

    int printed = 0;
    QString error;
    const auto sendPage = [&](int page) {
        if (progress.wasCanceled())
            return false;
        if (printed != 0 && !printer.newPage()) {
            error = QCoreApplication::translate("PdfDocumentDialogs", "打印设备无法开始新的一页。");
            return false;
        }
        if (!document.printPage(printer, painter, page - 1, error)) {
            error = QCoreApplication::translate("PdfDocumentDialogs", "第 %1 页：%2").arg(page).arg(error);
            return false;
        }
        progress.setValue(++printed);
        return !progress.wasCanceled();
    };
    const auto sendAllPages = [&]() {
        for (const auto& range : ranges) {
            const int first = reverse ? range.to : range.from;
            const int last = reverse ? range.from : range.to;
            for (int page = first;; page += (reverse ? -1 : 1)) {
                for (int n = 0; n < (collated ? 1 : copies); ++n) {
                    if (!sendPage(page))
                        return false;
                }
                if (page == last)
                    break;
            }
        }
        return true;
    };

    bool finished = true;
    for (int n = 0; n < (collated ? copies : 1) && finished; ++n)
        finished = sendAllPages();
    if (!finished)
        printer.abort();
    if (!painter.end() && finished)
        error = QCoreApplication::translate("PdfDocumentDialogs", "打印设备未能完成作业。");
    progress.close();

    if (!error.isEmpty())
        QMessageBox::warning(parent, QCoreApplication::translate("PdfDocumentDialogs", "打印失败"), error);
}

bool editAnnotationText(QWidget* parent, const QString& title, QString* author, QString* text,
                        bool requireText)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setObjectName(QStringLiteral("AnnotationTextDialog"));
    auto* form = new QFormLayout(&dialog);
    auto* authorField = new QLineEdit(*author, &dialog);
    authorField->setMaxLength(qMax(120, int(author->size())));
    authorField->setPlaceholderText(QCoreApplication::translate("PdfDocumentDialogs", "选填"));
    form->addRow(QCoreApplication::translate("PdfDocumentDialogs", "作者"), authorField);
    auto* body = new QPlainTextEdit(&dialog);
    body->setPlainText(*text);
    body->setTabChangesFocus(true);
    body->setMinimumWidth(320);
    body->setFixedHeight(body->fontMetrics().lineSpacing() * 6 + 12);
    form->addRow(QCoreApplication::translate("PdfDocumentDialogs", "正文"), body);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    auto* apply = buttons->button(QDialogButtonBox::Ok);
    const auto validate = [=]() {
        apply->setEnabled(!requireText || !body->toPlainText().trimmed().isEmpty());
    };
    validate();
    QObject::connect(body, &QPlainTextEdit::textChanged, &dialog, validate);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    body->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return false;
    *text = body->toPlainText();
    *author = authorField->text().trimmed();
    return true;
}

QString mergePdfFiles(QWidget* parent, const QString& initialDirectory)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(QCoreApplication::translate("PdfDocumentDialogs", "合并 PDF"));
    dialog.resize(640, 360);
    auto* layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(QCoreApplication::translate("PdfDocumentDialogs", "按列表从上到下合并页面。"), &dialog));
    auto* files = new QListWidget(&dialog);
    files->setObjectName(QStringLiteral("MergePdfFiles"));
    files->setDragDropMode(QAbstractItemView::InternalMove);
    files->setAccessibleName(QCoreApplication::translate("PdfDocumentDialogs", "PDF 合并顺序"));
    layout->addWidget(files, 1);
    auto* row = new QHBoxLayout;
    layout->addLayout(row);
    auto* add = new QPushButton(QCoreApplication::translate("PdfDocumentDialogs", "添加 PDF…"), &dialog);
    auto* up = new QPushButton(QCoreApplication::translate("PdfDocumentDialogs", "上移"), &dialog);
    auto* down = new QPushButton(QCoreApplication::translate("PdfDocumentDialogs", "下移"), &dialog);
    auto* remove = new QPushButton(QCoreApplication::translate("PdfDocumentDialogs", "移除"), &dialog);
    for (auto* button : {add, up, down, remove})
        row->addWidget(button);
    row->addStretch();

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel,
                                         &dialog);
    auto* save = buttons->button(QDialogButtonBox::Save);
    save->setText(QCoreApplication::translate("PdfDocumentDialogs", "合并并保存…"));
    layout->addWidget(buttons);
    const auto refresh = [&]() {
        const int i = files->currentRow();
        up->setEnabled(i > 0);
        down->setEnabled(i >= 0 && i < files->count() - 1);
        remove->setEnabled(i >= 0);
        save->setEnabled(files->count() >= 2);
    };
    QObject::connect(files, &QListWidget::currentRowChanged, &dialog, refresh);
    QObject::connect(files->model(), &QAbstractItemModel::rowsMoved, &dialog, refresh);
    QObject::connect(add, &QPushButton::clicked, &dialog, [&]() {
        const QStringList paths = QFileDialog::getOpenFileNames(
            &dialog, QCoreApplication::translate("PdfDocumentDialogs", "选择要合并的 PDF"), initialDirectory, QCoreApplication::translate("PdfDocumentDialogs", "PDF 文件 (*.pdf)"));
        for (const QString& path : paths) {
            auto* item = new QListWidgetItem(QFileInfo(path).fileName(), files);
            item->setData(Qt::UserRole, path);
            item->setToolTip(path);
            files->setCurrentItem(item);
        }
        refresh();
    });
    const auto move = [&](int delta) {
        const int i = files->currentRow();
        if (i >= 0 && i + delta >= 0 && i + delta < files->count()) {
            files->insertItem(i + delta, files->takeItem(i));
            files->setCurrentRow(i + delta);
        }
    };
    QObject::connect(up, &QPushButton::clicked, &dialog, [&]() { move(-1); });
    QObject::connect(down, &QPushButton::clicked, &dialog, [&]() { move(1); });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&]() {
        delete files->takeItem(files->currentRow());
        refresh();
    });

    QString saved;
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        QList<PdfEditSession::MergeInput> inputs;
        for (int i = 0; i < files->count(); ++i) {
            const QString path = files->item(i)->data(Qt::UserRole).toString();
            PdfEditSession probe;
            QString password;
            QString error;
            bool passwordRequired = false;
            bool opened = probe.open(path, password, &error, false, &passwordRequired);
            if (!opened && passwordRequired) {
                bool ok = false;
                password = QInputDialog::getText(&dialog, QCoreApplication::translate("PdfDocumentDialogs", "合并 PDF"),
                    QCoreApplication::translate("PdfDocumentDialogs", "请输入 %1 的密码").arg(QFileInfo(path).fileName()),
                    QLineEdit::Password, {}, &ok);
                if (!ok)
                    return;
                opened = probe.open(path, password, &error);
            }
            if (!opened || !probe.canExtract()) {
                QMessageBox::warning(&dialog, QCoreApplication::translate("PdfDocumentDialogs", "无法合并"),
                    QCoreApplication::translate("PdfDocumentDialogs", "%1：%2").arg(QFileInfo(path).fileName(),
                                     opened ? QCoreApplication::translate("PdfDocumentDialogs", "该 PDF 禁止复制页面。") : error));
                return;
            }
            inputs.append({path, password});
        }
        QFileDialog output(&dialog, QCoreApplication::translate("PdfDocumentDialogs", "保存合并 PDF"),
            QDir(QFileInfo(inputs.constFirst().path).absolutePath()).filePath(QCoreApplication::translate("PdfDocumentDialogs", "合并.pdf")),
            QCoreApplication::translate("PdfDocumentDialogs", "PDF 文件 (*.pdf)"));
        output.setAcceptMode(QFileDialog::AcceptSave);
        output.setDefaultSuffix(QStringLiteral("pdf"));
        if (output.exec() != QDialog::Accepted)
            return;
        QString error;
        const QString path = output.selectedFiles().constFirst();
        if (!PdfEditSession::mergePdfs(inputs, path, &error)) {
            QMessageBox::warning(&dialog, QCoreApplication::translate("PdfDocumentDialogs", "无法合并"), error);
            return;
        }
        saved = path;
        dialog.accept();
    });
    refresh();
    dialog.exec();
    return saved;
}

}
