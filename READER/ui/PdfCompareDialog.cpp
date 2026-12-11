#include "PdfCompareDialog.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPdfWriter>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableWidget>
#include <QTextDocument>
#include <QThread>
#include <QVBoxLayout>
#include <memory>
#include <utility>

Q_DECLARE_METATYPE(Reader::PdfComparisonResult)
Q_DECLARE_METATYPE(Reader::PdfComparisonPreview)

namespace Reader {
namespace {

class CompareWorker : public QObject
{
    Q_OBJECT

public:
    CompareWorker(PdfComparisonInput before, PdfComparisonInput after, QString password)
        : m_before(std::move(before)), m_after(std::move(after)), m_password(std::move(password))
    {
    }

    void compare(const QString& password)
    {
        if (!m_comparison)
            m_comparison = std::make_unique<PdfComparison>(m_before, m_after, m_password);
        emit compared(m_comparison->compare(password, [] {
            return QThread::currentThread()->isInterruptionRequested();
        }, [this](int done, int total) {
            emit progress(done, total);
        }));
    }

    void preview(int index, const PdfPageDifference& row)
    {
        emit previewed(index, m_comparison->preview(row));
    }

signals:
    void compared(const PdfComparisonResult& result);
    void progress(int done, int total);
    void previewed(int index, const PdfComparisonPreview& preview);

private:
    PdfComparisonInput m_before;
    PdfComparisonInput m_after;
    QString m_password;
    std::unique_ptr<PdfComparison> m_comparison;
};

class PagePreview : public QWidget
{
public:
    explicit PagePreview(QColor accent, QWidget* parent)
        : QWidget(parent), m_accent(std::move(accent))
    {
        setMinimumSize(140, 180);
    }

    void setPage(const QImage& image, const QList<QRect>& highlights, const QString& emptyMessage)
    {
        m_image = image;
        m_highlights = highlights;
        m_emptyMessage = emptyMessage;
        update();
    }

    void setHighlightsVisible(bool visible)
    {
        m_showHighlights = visible;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), palette().brush(QPalette::AlternateBase));
        if (m_image.isNull()) {
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, m_emptyMessage);
            return;
        }

        const QSize bounds = size() - QSize(24, 24);
        const QSize imageSize = m_image.size().scaled(bounds, Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - imageSize.width()) / 2, (height() - imageSize.height()) / 2), imageSize);
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawRect(target.adjusted(-1, -1, 0, 0));
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, m_image);
        if (m_showHighlights && !m_highlights.isEmpty()) {
            painter.setClipRect(target);
            painter.translate(target.topLeft());
            painter.scale(target.width() / qreal(m_image.width()), target.height() / qreal(m_image.height()));
            painter.setPen(Qt::NoPen);
            painter.setBrush(m_accent);
            painter.drawRects(m_highlights.constData(), static_cast<int>(m_highlights.size()));
        }
    }

private:
    QColor m_accent;
    QImage m_image;
    QList<QRect> m_highlights;
    QString m_emptyMessage;
    bool m_showHighlights = true;
};

class CompareDialog : public QDialog
{
    Q_OBJECT

public:
    CompareDialog(QWidget* parent, PdfComparisonInput before, PdfComparisonInput after, const QString& password)
        : QDialog(parent), m_before(std::move(before)), m_after(std::move(after))
    {
        setObjectName(QStringLiteral("PdfCompareDialog"));
        setWindowTitle(tr("比较 PDF 版本"));
        resize(1140, 740);

        auto* layout = new QVBoxLayout(this);
        auto* controls = new QHBoxLayout;
        m_changesOnly = new QCheckBox(tr("仅显示差异"), this);
        m_changesOnly->setObjectName(QStringLiteral("CompareChangesOnly"));
        m_changesOnly->setChecked(true);
        m_marks = new QCheckBox(tr("高亮变化区域"), this);
        m_marks->setChecked(true);
        m_previous = new QPushButton(tr("上一页对照"), this);
        m_next = new QPushButton(tr("下一页对照"), this);
        controls->addWidget(m_changesOnly);
        controls->addWidget(m_marks);
        controls->addStretch();
        controls->addWidget(m_previous);
        controls->addWidget(m_next);
        layout->addLayout(controls);

        auto* splitter = new QSplitter(Qt::Horizontal, this);
        splitter->setChildrenCollapsible(false);
        m_table = new QTableWidget(0, 3, splitter);
        m_table->setObjectName(QStringLiteral("ComparePages"));
        m_table->setAccessibleName(tr("页面差异"));
        m_table->setHorizontalHeaderLabels({tr("基准"), tr("新版"), tr("结果")});
        m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        m_table->horizontalHeader()->setStretchLastSection(true);
        m_table->verticalHeader()->hide();
        m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_table->setSelectionMode(QAbstractItemView::SingleSelection);
        m_table->setAlternatingRowColors(true);
        m_table->setMinimumWidth(215);

        const auto makePane = [&](const QString& heading, const QString& name, QColor accent, QLabel*& label,
                                  PagePreview*& preview) {
            auto* pane = new QWidget(splitter);
            auto* paneLayout = new QVBoxLayout(pane);
            paneLayout->setContentsMargins(0, 0, 0, 0);
            label = new QLabel(heading, pane);
            QFont font = label->font();
            font.setBold(true);
            label->setFont(font);
            label->setTextFormat(Qt::PlainText);
            auto* file = new QLabel(name, pane);
            file->setTextFormat(Qt::PlainText);
            file->setWordWrap(true);
            file->setTextInteractionFlags(Qt::TextSelectableByMouse);
            preview = new PagePreview(std::move(accent), pane);
            preview->setAccessibleName(heading);
            paneLayout->addWidget(label);
            paneLayout->addWidget(file);
            paneLayout->addWidget(preview, 1);
            splitter->addWidget(pane);
        };
        splitter->addWidget(m_table);
        const QString beforeName = m_before.preview.isEmpty()
            ? m_before.name : tr("%1（含未保存修改）").arg(m_before.name);
        makePane(tr("基准版本"), beforeName, QColor(190, 60, 38, 102), m_beforeLabel, m_beforePreview);
        makePane(tr("新版"), m_after.name, QColor(21, 124, 89, 102), m_afterLabel, m_afterPreview);
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        splitter->setStretchFactor(2, 1);
        splitter->setSizes({235, 435, 435});
        layout->addWidget(splitter, 1);

        m_summary = new QLabel(this);
        m_summary->setObjectName(QStringLiteral("CompareSummary"));
        m_summary->setTextFormat(Qt::PlainText);
        m_summary->setWordWrap(true);
        m_detail = new QLabel(this);
        m_detail->setObjectName(QStringLiteral("CompareDetail"));
        m_detail->setTextFormat(Qt::PlainText);
        m_detail->setWordWrap(true);
        m_progress = new QProgressBar(this);
        m_progress->setRange(0, 0);
        layout->addWidget(m_summary);
        layout->addWidget(m_detail);
        layout->addWidget(m_progress);

        auto* buttons = new QDialogButtonBox(this);
        m_export = buttons->addButton(tr("导出报告…"), QDialogButtonBox::ActionRole);
        m_export->setObjectName(QStringLiteral("CompareExport"));
        m_export->setEnabled(false);
        m_close = buttons->addButton(QDialogButtonBox::Close);
        m_close->setText(tr("取消比较"));
        layout->addWidget(buttons);

        connect(buttons, &QDialogButtonBox::rejected, this, &CompareDialog::reject);
        connect(m_export, &QPushButton::clicked, this, &CompareDialog::exportReport);
        connect(m_changesOnly, &QCheckBox::toggled, this, &CompareDialog::populate);
        connect(m_marks, &QCheckBox::toggled, this, [this](bool enabled) {
            m_beforePreview->setHighlightsVisible(enabled);
            m_afterPreview->setHighlightsVisible(enabled);
        });
        connect(m_table, &QTableWidget::currentCellChanged, this, &CompareDialog::selectPage);
        connect(m_previous, &QPushButton::clicked, this, [this] {
            m_table->selectRow(m_table->currentRow() - 1);
        });
        connect(m_next, &QPushButton::clicked, this, [this] {
            m_table->selectRow(m_table->currentRow() + 1);
        });

        m_worker = new CompareWorker(m_before, m_after, password);
        m_worker->moveToThread(&m_thread);
        connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
        connect(m_worker, &CompareWorker::compared, this, &CompareDialog::comparisonFinished);
        connect(m_worker, &CompareWorker::previewed, this, &CompareDialog::previewFinished);
        connect(m_worker, &CompareWorker::progress, this, [this](int done, int total) {
            m_progress->setRange(0, total);
            m_progress->setValue(done);
            if (!m_closing)
                m_summary->setText(tr("正在比较 · 已读取 %1 / %2 页").arg(done).arg(total));
        });

        populate();
        m_changesOnly->setEnabled(false);
        m_marks->setEnabled(false);
        m_thread.start();
        start();
    }

    ~CompareDialog() override
    {
        m_thread.requestInterruption();
        m_thread.quit();
        m_thread.wait();
    }

protected:
    void reject() override
    {
        if (!m_comparing) {
            QDialog::reject();
            return;
        }
        m_closing = true;
        m_close->setEnabled(false);
        m_summary->setText(tr("正在取消比较…"));
        m_thread.requestInterruption();
    }

private:
    QString changeLabel(PdfPageChange change) const
    {
        switch (change) {
        case PdfPageChange::Unchanged: return tr("相同");
        case PdfPageChange::Modified: return tr("内容变化");
        case PdfPageChange::Resized: return tr("尺寸变化");
        case PdfPageChange::Added: return tr("新增页");
        case PdfPageChange::Removed: return tr("移除页");
        }
        return {};
    }

    void start(const QString& password = {})
    {
        m_comparing = true;
        m_progress->setRange(0, 0);
        m_summary->setText(tr("正在准备两份 PDF…"));
        QMetaObject::invokeMethod(m_worker, [worker = m_worker, password] {
            worker->compare(password);
        }, Qt::QueuedConnection);
    }

    void comparisonFinished(const PdfComparisonResult& result)
    {
        using Status = PdfComparisonResult::Status;
        m_comparing = false;
        if (m_closing || result.status == Status::Cancelled) {
            QDialog::reject();
            return;
        }
        if (result.status == Status::PasswordRequired) {
            bool accepted = false;
            const QString password = QInputDialog::getText(this, tr("新版 PDF 需要密码"),
                tr("请输入新版 PDF 的密码。"), QLineEdit::Password, {}, &accepted);
            if (accepted)
                start(password);
            else
                QDialog::reject();
            return;
        }

        m_progress->hide();
        m_close->setText(tr("关闭"));
        m_result = result;
        if (result.status == Status::Error) {
            m_summary->setText(result.error);
            return;
        }

        int changed = 0;
        int added = 0;
        int removed = 0;
        for (const auto& row : result.pages) {
            switch (row.change) {
            case PdfPageChange::Modified:
            case PdfPageChange::Resized: ++changed; break;
            case PdfPageChange::Added: ++added; break;
            case PdfPageChange::Removed: ++removed; break;
            case PdfPageChange::Unchanged: break;
            }
        }
        m_summary->setText(tr("基准 %1 页 · 新版 %2 页 · %3 页变化 · %4 页新增 · %5 页移除")
                           .arg(result.beforeCount).arg(result.afterCount).arg(changed).arg(added).arg(removed));
        m_changesOnly->setEnabled(true);
        m_marks->setEnabled(true);
        m_export->setEnabled(true);
        populate();
    }

    void populate()
    {
        const int previous = m_selected;
        int match = 0;
        {
            const QSignalBlocker blocker(m_table);
            m_table->setRowCount(0);
            for (int index = 0; index < m_result.pages.size(); ++index) {
                const auto& row = m_result.pages.at(index);
                if (m_changesOnly->isChecked() && row.change == PdfPageChange::Unchanged)
                    continue;
                const int position = m_table->rowCount();
                m_table->insertRow(position);
                auto* before = new QTableWidgetItem(pageLabel(row.before));
                before->setData(Qt::UserRole, index);
                m_table->setItem(position, 0, before);
                m_table->setItem(position, 1, new QTableWidgetItem(pageLabel(row.after)));
                m_table->setItem(position, 2, new QTableWidgetItem(changeLabel(row.change)));
                if (index == previous)
                    match = position;
            }
            if (m_table->rowCount() > 0)
                m_table->selectRow(match);
        }
        selectPage();
    }

    static QString pageLabel(int page)
    {
        return page >= 0 ? QString::number(page + 1) : QStringLiteral("—");
    }

    void selectPage()
    {
        const int row = m_table->currentRow();
        m_previous->setEnabled(row > 0);
        m_next->setEnabled(row >= 0 && row + 1 < m_table->rowCount());
        const auto* item = row >= 0 ? m_table->item(row, 0) : nullptr;
        const int selection = item ? item->data(Qt::UserRole).toInt() : -1;
        if (selection < 0) {
            m_selected = -1;
            m_beforeLabel->setText(tr("基准版本"));
            m_afterLabel->setText(tr("新版"));
            m_beforePreview->setPage({}, {}, {});
            m_afterPreview->setPage({}, {}, {});
            if (m_result.status == PdfComparisonResult::Status::Complete)
                m_detail->setText(tr("当前筛选下没有页面差异。取消「仅显示差异」可浏览全部页面。"));
            return;
        }
        if (selection == m_selected)
            return;

        m_selected = selection;
        const auto& page = m_result.pages.at(selection);
        m_beforeLabel->setText(tr("基准版本 · %1").arg(pageLabel(page.before)));
        m_afterLabel->setText(tr("新版 · %1").arg(pageLabel(page.after)));
        m_detail->setText(changeLabel(page.change));
        m_beforePreview->setPage({}, {}, tr("正在渲染…"));
        m_afterPreview->setPage({}, {}, tr("正在渲染…"));
        requestPreview();
    }

    void requestPreview()
    {
        if (m_previewBusy || m_selected < 0)
            return;
        m_previewBusy = true;
        const int index = m_selected;
        const auto page = m_result.pages.at(index);
        QMetaObject::invokeMethod(m_worker, [worker = m_worker, index, page] {
            worker->preview(index, page);
        }, Qt::QueuedConnection);
    }

    void previewFinished(int index, const PdfComparisonPreview& preview)
    {
        m_previewBusy = false;
        if (index != m_selected) {
            requestPreview();
            return;
        }

        const auto& row = m_result.pages.at(index);
        m_beforePreview->setPage(preview.before, preview.highlights,
            row.before < 0 ? tr("本版本无对应页") : tr("预览无法渲染"));
        m_afterPreview->setPage(preview.after, preview.highlights,
            row.after < 0 ? tr("本版本无对应页") : tr("预览无法渲染"));
        QString detail = changeLabel(row.change);
        if (row.change == PdfPageChange::Modified && !preview.highlights.isEmpty()) {
            const double total = double(preview.before.width()) * preview.before.height();
            detail = tr("内容变化 · %1 个像素（%2%）")
                         .arg(preview.changedPixels).arg(100.0 * preview.changedPixels / total, 0, 'f', 2);
        } else if (row.change == PdfPageChange::Resized) {
            detail = tr("尺寸变化 · %1 × %2 → %3 × %4 pt")
                         .arg(row.beforeSize.width(), 0, 'f', 2).arg(row.beforeSize.height(), 0, 'f', 2)
                         .arg(row.afterSize.width(), 0, 'f', 2).arg(row.afterSize.height(), 0, 'f', 2);
        }
        m_detail->setText(detail);
    }

    QByteArray jsonReport() const
    {
        const auto inputJson = [](const PdfComparisonInput& input, const QByteArray& hash, int pages) {
            return QJsonObject{{"name", input.name}, {"sha256", QString::fromLatin1(hash)},
                               {"page_count", pages}, {"includes_unsaved_preview", !input.preview.isEmpty()}};
        };
        const auto pageJson = [](int page, QSizeF points) -> QJsonValue {
            if (page < 0)
                return QJsonValue::Null;
            return QJsonObject{{"page", page + 1}, {"width_pt", points.width()}, {"height_pt", points.height()}};
        };
        QJsonArray rows;
        for (const auto& row : m_result.pages) {
            static constexpr const char* names[] = {"unchanged", "modified", "resized", "added", "removed"};
            rows.append(QJsonObject{{"before", pageJson(row.before, row.beforeSize)},
                                    {"after", pageJson(row.after, row.afterSize)},
                                    {"change", QString::fromLatin1(names[static_cast<int>(row.change)])}});
        }
        const QJsonObject report{{"format", QStringLiteral("pdfer.visual-comparison")},
                                 {"version", 1},
                                 {"reference_dpi", PdfComparison::ReferenceDpi},
                                 {"max_image_edge", PdfComparison::MaxImageEdge},
                                 {"before", inputJson(m_before, m_result.beforeHash, m_result.beforeCount)},
                                 {"after", inputJson(m_after, m_result.afterHash, m_result.afterCount)},
                                 {"pages", rows}};
        return QJsonDocument(report).toJson();
    }

    void writePdfReport(QIODevice& output) const
    {
        QString html = QStringLiteral("<h1>%1</h1><p>%2</p>").arg(
            tr("PDFer · PDF 版本比较报告").toHtmlEscaped(), m_summary->text().toHtmlEscaped());
        const auto input = [&](const QString& title, const PdfComparisonInput& file, const QByteArray& hash) {
            html += QStringLiteral("<p><b>%1</b>　%2<br/><small>SHA256 %3</small></p>").arg(
                title.toHtmlEscaped(), file.name.toHtmlEscaped(), QString::fromLatin1(hash));
        };
        input(m_before.preview.isEmpty() ? tr("基准") : tr("基准（含未保存修改）"), m_before, m_result.beforeHash);
        input(tr("新版"), m_after, m_result.afterHash);
        html += QStringLiteral("<p>%1</p>").arg(
            tr("视觉比较 · 参考 %1 DPI · 最长边 %2 像素。下表列出有变化的页码配对。")
                .arg(PdfComparison::ReferenceDpi).arg(PdfComparison::MaxImageEdge).toHtmlEscaped());
        html += QStringLiteral(R"(<table width="100%" cellspacing="0" cellpadding="6" border="1">)"
                               "<thead><tr><th>%1</th><th>%2</th><th>%3</th></tr></thead>").arg(
            tr("基准页").toHtmlEscaped(), tr("新版页").toHtmlEscaped(), tr("比较结果").toHtmlEscaped());
        for (const auto& row : m_result.pages) {
            if (row.change == PdfPageChange::Unchanged)
                continue;
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>").arg(
                pageLabel(row.before), pageLabel(row.after), changeLabel(row.change).toHtmlEscaped());
        }
        html += QStringLiteral("</table>");
        QTextDocument document;
        document.setDefaultFont(font());
        document.setHtml(html);
        QPdfWriter writer(&output);
        writer.setTitle(tr("PDFer · PDF 版本比较报告"));
        writer.setCreator(QStringLiteral("PDFer"));
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setResolution(96);
        document.print(&writer);
    }

    void exportReport()
    {
        const QString jsonFilter = tr("JSON 报告 (*.json)");
        const QString pdfFilter = tr("PDF 报告 (*.pdf)");
        const QString suggested = QFileInfo(m_after.path).dir().filePath(QStringLiteral("pdfer-comparison"));
        QFileDialog chooser(this, tr("导出 PDF 比较报告"), suggested,
                            pdfFilter + QStringLiteral(";;") + jsonFilter);
        chooser.setAcceptMode(QFileDialog::AcceptSave);
        chooser.setDefaultSuffix(QStringLiteral("pdf"));
        connect(&chooser, &QFileDialog::filterSelected, &chooser, [&](const QString& filter) {
            chooser.setDefaultSuffix(filter == pdfFilter ? QStringLiteral("pdf") : QStringLiteral("json"));
        });
        if (chooser.exec() != QDialog::Accepted)
            return;

        const QString path = chooser.selectedFiles().value(0);
        const QFileInfo info(path);
        const QString suffix = info.suffix().toLower();
        if ((suffix != QStringLiteral("json") && suffix != QStringLiteral("pdf")) ||
            info == QFileInfo(m_before.path) || info == QFileInfo(m_after.path)) {
            QMessageBox::warning(this, tr("无法导出报告"), tr("请为报告选择独立的 PDF 或 JSON 文件。"));
            return;
        }

        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) {
            QMessageBox::warning(this, tr("无法导出报告"), output.errorString());
            return;
        }
        bool written = false;
        if (suffix == QStringLiteral("pdf")) {
            writePdfReport(output);
            written = output.error() == QFileDevice::NoError && output.pos() > 0;
        } else {
            const QByteArray data = jsonReport();
            written = output.write(data) == data.size();
        }
        if (!written || !output.commit()) {
            QMessageBox::warning(this, tr("无法导出报告"),
                                 output.error() == QFileDevice::NoError ? tr("未能生成比较报告。")
                                                                      : output.errorString());
            return;
        }
        m_detail->setText(tr("已保存比较报告：%1").arg(info.fileName()));
    }

    PdfComparisonInput m_before;
    PdfComparisonInput m_after;
    PdfComparisonResult m_result;
    QThread m_thread;
    CompareWorker* m_worker = nullptr;
    bool m_comparing = false;
    bool m_closing = false;
    bool m_previewBusy = false;
    int m_selected = -1;
    QTableWidget* m_table = nullptr;
    QCheckBox* m_changesOnly = nullptr;
    QCheckBox* m_marks = nullptr;
    QPushButton* m_previous = nullptr;
    QPushButton* m_next = nullptr;
    QPushButton* m_export = nullptr;
    QPushButton* m_close = nullptr;
    QLabel* m_summary = nullptr;
    QLabel* m_detail = nullptr;
    QLabel* m_beforeLabel = nullptr;
    QLabel* m_afterLabel = nullptr;
    PagePreview* m_beforePreview = nullptr;
    PagePreview* m_afterPreview = nullptr;
    QProgressBar* m_progress = nullptr;
};

} // namespace

void showPdfComparison(QWidget* parent, const PdfComparisonInput& before, const QString& password)
{
    const QString path = QFileDialog::getOpenFileName(parent,
        QCoreApplication::translate("PdfCompareDialog", "选择新版 PDF"), QFileInfo(before.path).absolutePath(),
        QCoreApplication::translate("PdfCompareDialog", "PDF 文件 (*.pdf)"));
    if (path.isEmpty())
        return;
    const QFileInfo after(path);
    CompareDialog dialog(parent, before, {path, after.fileName(), {}, after.lastModified(), after.size()}, password);
    dialog.exec();
}

} // namespace Reader

#include "PdfCompareDialog.moc"
