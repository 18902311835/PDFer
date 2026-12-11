// EDIT 模块的 GUI 验收测试：驱动真实的 PdfMainWindow / PageManagerDialog，
// 选中文字、点击按钮、同时自动应答保存 / 密码 / 确认对话框。
//
// 文件对话框强制使用 Qt 自己的实现（AA_DontUseNativeDialogs），
// 这样自动化输入不依赖系统原生对话框。

#include "PageManagerDialog.h"
#include "PdfAnnotationPanel.h"
#include "PdfEditSession.h"
#include "PdfMainWindow.h"
#include "PdfWorkspace.h"
#include "SelectablePdfView.h"
#include "../READER/app/AppLanguage.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRectF>
#include <QScreen>
#include <QScrollBar>
#include <QSizeF>
#include <QStatusBar>
#include <QStringList>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QToolButton>
#include <QtTest>

#include <cmath>
#include <functional>

using Reader::PageManagerDialog;
using Reader::PdfEditSession;

namespace {

QString fixturePath(const QString& name)
{
    return QStringLiteral(PDFER_TEST_DATA_DIR "/") + name;
}

QString copyFixture(const QTemporaryDir& dir, const QString& name)
{
    const QString target = dir.filePath(name);
    QFile::remove(target);
    if (!QFile::copy(fixturePath(name), target))
        return QString();
    return target;
}

// 模态对话框自动应答器。定时器在 exec() 的嵌套事件循环里轮询当前的模态窗口。
QPushButton* buttonByText(QWidget* parent, const QString& text);

class ModalDriver : public QObject
{
public:
    explicit ModalDriver(QObject* parent = nullptr)
        : QObject(parent)
    {
        connect(&m_timer, &QTimer::timeout, this, &ModalDriver::poll);
        m_timer.start(10);
    }

    // 密码输入框的应答。
    QString inputValue;
    // 按对话框标题指定保存 / 打开的文件路径。
    QHash<QString, QString> savePaths;
    QHash<QString, QString> openPaths;
    QStringList mergePaths;
    QString freeText;
    QColor inkColor;
    double inkWidth = 2.0;
    // 裁剪边距（毫米），顺序为左、上、右、下。
    double cropMm[4] = {0, 0, 0, 0};

    // 页面管理对话框出现后执行的操作。
    std::function<void(Reader::PageManagerDialog*)> pageManagerSteps;
    bool cancelFirstEditSave = false;
    QMessageBox::StandardButton closeChoice = QMessageBox::Cancel;
    QString noteText;

    QStringList messages;
    bool sawPageManager = false;
    bool sawCrop = false;
    bool cropPreviewChanged = false;
    bool cropDragSetsMargins = false;
    bool rejectsOversizedCrop = false;
    int saveCount = 0;
    int openCount = 0;

private:
    void poll()
    {
        if (m_closing)
            return;
        QWidget* modal = QApplication::activeModalWidget();
        if (!modal)
            return;
        if (auto* file = qobject_cast<QFileDialog*>(modal)) {
            const bool saving = file->acceptMode() == QFileDialog::AcceptSave;
            if (m_file != file) {
                m_file = file;
                if (saving)
                    ++saveCount;
                else
                    ++openCount;

                if (cancelFirstEditSave && saving
                    && file->windowTitle() == QStringLiteral("保存编辑副本")) {
                    cancelFirstEditSave = false;
                    file->reject();
                    return;
                }
                const bool choosingMergeFiles =
                    file->windowTitle() == QStringLiteral("选择要合并的 PDF");
                const QString path = choosingMergeFiles ? mergePaths.value(0)
                    : saving ? savePaths.value(file->windowTitle())
                             : openPaths.value(file->windowTitle());
                if (path.isEmpty()) {
                    file->reject();
                    return;
                }

                // Restore an existing directory before selecting a file. Qt
                // may remember a temporary directory removed by a prior test.
                const QFileInfo selected(path);
                if (saving)
                    QFile::remove(path);
                file->setDirectory(selected.absolutePath());
                if (auto* name = file->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"))) {
                    QString selection = path;
                    if (choosingMergeFiles) {
                        QStringList names;
                        for (const QString& filePath : mergePaths)
                            names << QStringLiteral("\"%1\"").arg(QFileInfo(filePath).fileName());
                        selection = names.join(u' ');
                    }
                    name->setText(selection);
                } else {
                    file->selectFile(path);
                }
                return;
            }

            // QFileDialog validates the selected file when accepting. A second
            // tick lets the directory model settle before that validation.
            QMetaObject::invokeMethod(file, "accept");
            return;
        }

        if (auto* box = qobject_cast<QMessageBox*>(modal)) {
            m_closing = true;
            messages << box->text();
            QAbstractButton* button = box->windowTitle() == QStringLiteral("未保存的修改")
                ? box->button(closeChoice) : box->button(QMessageBox::Yes);
            if (!button)
                button = box->button(QMessageBox::Ok);
            if (!button)
                button = box->button(QMessageBox::No);
            if (button)
                button->click();
            m_closing = false;
            return;
        }

        if (auto* color = qobject_cast<QColorDialog*>(modal)) {
            if (color->windowTitle() == QStringLiteral("选择画笔颜色") && inkColor.isValid()) {
                color->setCurrentColor(inkColor);
                color->accept();
                return;
            }
        }

        if (auto* input = qobject_cast<QInputDialog*>(modal)) {
            m_closing = true;
            if (input->inputMode() == QInputDialog::TextInput)
                input->setTextValue(inputValue);
            else if (input->windowTitle() == QStringLiteral("画笔粗细"))
                input->setDoubleValue(inkWidth);
            input->accept();
            m_closing = false;
            return;
        }

        if (modal->windowTitle() == QStringLiteral("页上文字批注")) {
            m_closing = true;
            modal->findChild<QPlainTextEdit*>()->setPlainText(freeText);
            modal->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            m_closing = false;
            return;
        }

        if (modal->objectName() == QStringLiteral("AnnotationTextDialog")) {
            m_closing = true;
            modal->findChild<QLineEdit*>()->setText(QStringLiteral("Reviewer"));
            modal->findChild<QPlainTextEdit*>()->setPlainText(noteText);
            modal->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            m_closing = false;
            return;
        }

        if (modal->windowTitle() == QStringLiteral("合并 PDF")
            && modal->findChild<QListWidget*>(QStringLiteral("MergePdfFiles")) && !m_startedMerge) {
            m_startedMerge = true;
            QTimer::singleShot(0, this, [modal]() {
                const auto buttons = modal->findChildren<QPushButton*>();
                for (auto* button : buttons) {
                    if (button->text() == QStringLiteral("添加 PDF…"))
                        button->click();
                }
                auto* list = modal->findChild<QListWidget*>(QStringLiteral("MergePdfFiles"));
                auto* box = modal->findChild<QDialogButtonBox*>();
                if (list->count() != 2) {
                    box->button(QDialogButtonBox::Cancel)->click();
                    return;
                }
                // Put the last selected item first and verify the order in the merged output.
                list->setCurrentRow(1);
                for (auto* button : buttons) {
                    if (button->text() == QStringLiteral("上移"))
                        button->click();
                }
                box->button(QDialogButtonBox::Save)->click();
            });
            return;
        }

        if (auto* manager = qobject_cast<Reader::PageManagerDialog*>(modal)) {
            if (!sawPageManager) {
                sawPageManager = true;
                if (pageManagerSteps) {
                    // 必须离开本定时器回调再执行步骤：步骤里点击按钮会打开
                    // 新的模态对话框，如果本回调一直占着，定时器无法再次触发。
                    const auto steps = pageManagerSteps;
                    QTimer::singleShot(0, this, [steps, manager]() { steps(manager); });
                } else {
                    manager->accept();
                }
            }
            return;
        }

        if (!sawCrop) {
            const QList<QDoubleSpinBox*> spins = modal->findChildren<QDoubleSpinBox*>();
            if (spins.size() == 4) {
                m_closing = true;
                sawCrop = true;
                auto* preview = modal->findChild<QWidget*>(QStringLiteral("CropPreview"));
                const QImage before = preview ? preview->grab().toImage() : QImage();
                if (preview) {
                    const QPoint center = preview->rect().center();
                    const QPoint from = center - QPoint(36, 43);
                    const QPoint to = center + QPoint(36, 43);
                    QTest::mousePress(preview, Qt::LeftButton, Qt::NoModifier, from);
                    QTest::mouseMove(preview, to);
                    QTest::mouseRelease(preview, Qt::LeftButton, Qt::NoModifier, to);
                    cropDragSetsMargins = spins[0]->value() > 0 && spins[1]->value() > 0;
                }
                if (auto* buttons = modal->findChild<QDialogButtonBox*>()) {
                    auto* ok = buttons->button(QDialogButtonBox::Ok);
                    spins[0]->setValue(5000.0);
                    rejectsOversizedCrop = ok && !ok->isEnabled();
                }
                for (int i = 0; i < 4; ++i)
                    spins.at(i)->setValue(cropMm[i]);
                cropPreviewChanged = !before.isNull() && preview->grab().toImage() != before;
                if (auto* buttons = modal->findChild<QDialogButtonBox*>()) {
                    if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                        ok->click();
                }
                m_closing = false;
            }
        }
    }

    QTimer m_timer;
    QPointer<QFileDialog> m_file;
    bool m_closing = false;
    bool m_startedMerge = false;
};

QPushButton* buttonByText(QWidget* parent, const QString& text)
{
    const QList<QPushButton*> buttons = parent->findChildren<QPushButton*>();
    for (QPushButton* button : buttons) {
        if (button->text() == text)
            return button;
    }
    return nullptr;
}

void selectListRow(QListWidget* list, int row)
{
    list->clearSelection();
    list->setCurrentRow(row);
    if (QListWidgetItem* item = list->item(row))
        item->setSelected(true);
}

// 在页面上从 from 拖到 to（页面坐标，左上原点、Y 向下）。
// 与 reader_smoke.cpp 的约定一致：窗口已显示，连续页面、适合宽度。
void dragOnPage(SelectablePdfView* view, int page, QPointF from, QPointF to)
{
    QWidget* canvas = view->viewport();
    const QMargins margins = view->documentMargins();
    const QSizeF points = view->document()->pagePointSize(page);
    const int width = canvas->width() - margins.left() - margins.right();
    const qreal screenScale = QGuiApplication::primaryScreen()->logicalDotsPerInch() / 72;
    QSize pixels;
    int top = margins.top();
    int left = margins.left();
    if (view->zoomMode() == QPdfView::ZoomMode::FitToWidth) {
        pixels = (points * (width / points.width())).toSize();
        if (view->pageMode() == QPdfView::PageMode::MultiPage) {
            for (int p = 0; p < page; ++p) {
                const QSizeF size = view->document()->pagePointSize(p);
                top += qRound(size.height() * width / size.width()) + view->pageSpacing();
            }
        }
    } else {
        QCOMPARE(view->pageMode(), QPdfView::PageMode::SinglePage);
        if (view->zoomMode() == QPdfView::ZoomMode::FitInView) {
            pixels = (points * screenScale).toSize().scaled(
                QSize(width, canvas->height() - view->pageSpacing()), Qt::KeepAspectRatio);
            left = (canvas->width() - pixels.width()) / 2;
        } else {
            pixels = (points * (screenScale * view->zoomFactor())).toSize();
            left = qMax(margins.left(), (canvas->width() - pixels.width()) / 2);
        }
    }
    const qreal xScale = pixels.width() / points.width();
    const qreal yScale = pixels.height() / points.height();
    const QPoint offset(left - view->horizontalScrollBar()->value(),
                        top - view->verticalScrollBar()->value());
    const QPoint start = QPointF(from.x() * xScale, from.y() * yScale).toPoint() + offset;
    const QPoint end = QPointF(to.x() * xScale, to.y() * yScale).toPoint() + offset;
    QVERIFY2(canvas->rect().contains(start), "Selection start must be visible");
    QVERIFY2(canvas->rect().contains(end), "Selection end must be visible");
    QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, start);
    QTest::mouseMove(canvas, end);
    QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, end);
}

// 第 0 到 count-1 个字形的横向跨度（页面坐标）。
QPair<QPointF, QPointF> glyphSpan(SelectablePdfView* view, int page, int count)
{
    QPdfDocument* doc = view->document();
    const QRectF first =
        doc->getSelectionAtIndex(page, 0, 1).boundingRectangle().normalized();
    const QRectF last =
        doc->getSelectionAtIndex(page, count - 1, 1).boundingRectangle().normalized();
    return {QPointF(first.left() + 0.5, first.center().y()),
            QPointF(last.right() - 0.5, last.center().y())};
}

int nonWhitePixels(const QImage& image)
{
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (color.red() < 240 || color.green() < 240 || color.blue() < 240)
                ++count;
        }
    }
    return count;
}

int annotationPixels(QWidget* canvas, bool stamp)
{
    const QImage image = canvas->grab().toImage();
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (stamp ? color.green() > 130 && color.red() < 80 && color.blue() < 80
                      : color.red() > 150 && color.green() < 65 && color.blue() < 65)
                ++count;
        }
    }
    return count;
}

} // namespace

class EditGui : public QObject
{
    Q_OBJECT

private slots:
    void markupSavedCopyReopens();
    void annotationsPanelManagesLocalReview();
    void replacingPreviewDiscardsQueuedRendering();
    void annotationSummaryHonorsCopyPermissions();
    void pageManagerRotateAndMove();
    void pageManagerDelete();
    void pageManagerInsert();
    void pageManagerInsertEncryptedSource();
    void pageManagerInsertBrokenFile();
    void pageManagerExtract();
    void pageManagerCrop();
    void pageManagerKeepsChangesAfterCanceledSave();
    void workspacePromptsForUnsavedChanges();
    void restrictedDocumentRefusedInGui();
    void signatureFieldRefusedInGui();
    void reviewCopyAnnotatesButCannotEditPages();
    void scannedPdfRendersAndEdits();
    void encryptedDocumentPassword();
    void encryptedWrongPasswordRejected();
    void visibleAnnotationsExtractAndMerge();
    void continuousInkAndFormText();
    void marqueeMovesInkTogether();
    void organizeRangeAndInsertBlank();
    void dragSelectionUpdatesSavedOrder();
    void editToolbarInsertsNativeImage();
    void localizedUiAndErrors();
};

void EditGui::continuousInkAndFormText()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));
    const QString output = dir.filePath(QStringLiteral("filled.pdf"));
    ModalDriver driver;
    driver.inkColor = QColor(0, 130, 85);
    driver.inkWidth = 8.5;
    driver.freeText = QStringLiteral("示例文字");
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    PdfWorkspace workspace;
    workspace.show();
    workspace.requestOpen({source});
    auto* tabs = workspace.findChild<QTabWidget*>(QStringLiteral("ReaderDocumentTabs"));
    QVERIFY(tabs);
    QTRY_COMPARE(tabs->count(), 1);
    auto* reader = qobject_cast<PdfMainWindow*>(tabs->currentWidget());
    QVERIFY(reader);
    auto& window = *reader;
    auto* view = window.findChild<SelectablePdfView*>();
    auto* ink = window.findChild<QAction*>(QStringLiteral("ReaderInk"));
    auto* color = window.findChild<QAction*>(QStringLiteral("ReaderInkColor"));
    auto* width = window.findChild<QAction*>(QStringLiteral("ReaderInkWidth"));
    auto* toggle = window.findChild<QAction*>(QStringLiteral("ReaderAnnotationToggle"));
    auto* undo = window.findChild<QAction*>(QStringLiteral("ReaderUndoEdit"));
    auto* redo = window.findChild<QAction*>(QStringLiteral("ReaderRedoEdit"));
    auto* move = window.findChild<QAction*>(QStringLiteral("ReaderMoveAnnotation"));
    auto* toolbar = window.findChild<QToolBar*>(QStringLiteral("ReaderAnnotationTools"));
    auto* tree = window.findChild<QTreeWidget*>(QStringLiteral("AnnotationList"));
    QVERIFY(view && ink && color && width && toggle && undo && redo && move && toolbar && tree);
    toggle->trigger();
    QTRY_VERIFY(toolbar->isVisible());
    auto* undoButton = toolbar->widgetForAction(undo);
    auto* redoButton = toolbar->widgetForAction(redo);
    QVERIFY(undoButton && redoButton);
    QVERIFY(!undoButton->isEnabled() && !redoButton->isEnabled());
    const auto annotationCount = [tree]() {
        const auto* group = tree->topLevelItem(0);
        return group ? group->childCount() : 0;
    };

    const int page = 1;
    window.revealPage(page);
    QTRY_COMPARE(view->pageNavigator()->currentPage(), page);
    auto* scrollBar = view->verticalScrollBar();
    scrollBar->setValue(scrollBar->value() + 120);
    const int scroll = scrollBar->value();
    const QSizeF size = view->document()->pagePointSize(page);
    const qreal y = size.height() * 0.32;

    ink->trigger();
    QVERIFY(ink->isChecked());
    dragOnPage(view, page, {55, y}, {105, y + 14});
    QCOMPARE(scrollBar->value(), scroll);
    QVERIFY(ink->isChecked());
    color->trigger();
    width->trigger();
    QVERIFY(ink->isChecked());
    dragOnPage(view, page, {114, y + 24}, {171, y + 10});
    const QPointF dot(185, y + 18);
    dragOnPage(view, page, dot, dot);
    QVERIFY(ink->isChecked());
    QCOMPARE(annotationCount(), 3);
    QTest::mouseClick(undoButton, Qt::LeftButton);
    QCOMPARE(annotationCount(), 2);
    QVERIFY(ink->isChecked());
    QTest::mouseClick(redoButton, Qt::LeftButton);
    QCOMPARE(annotationCount(), 3);
    QTest::mouseClick(undoButton, Qt::LeftButton);
    dragOnPage(view, page, dot, dot);
    QCOMPARE(annotationCount(), 3);
    QVERIFY(!redoButton->isEnabled());
    QCOMPARE(scrollBar->value(), scroll);
    QTest::keyClick(view, Qt::Key_Escape);
    QVERIFY(!ink->isChecked());
    QCOMPARE(view->viewport()->cursor().shape(), Qt::ArrowCursor);

    const QPointF textPosition(size.width() - 138, y + 46);
    ink->trigger();
    QVERIFY(QMetaObject::invokeMethod(&window, "onAddFreeText"));
    QVERIFY(!ink->isChecked());
    dragOnPage(view, page, textPosition, textPosition);
    QCOMPARE(scrollBar->value(), scroll);
    QCOMPARE(annotationCount(), 4);
    // Offscreen Qt does not activate the parent window when a modal closes.
    workspace.activateWindow();
    QTRY_VERIFY(view->hasFocus());
    QTest::keySequence(view, QKeySequence(QKeySequence::Undo));
    QCOMPARE(annotationCount(), 3);
    QCOMPARE(scrollBar->value(), scroll);
    QTest::keySequence(view, QKeySequence(QKeySequence::Undo));
    QCOMPARE(annotationCount(), 2);
    QTest::keySequence(view, QKeySequence(QKeySequence::Redo));
    QCOMPARE(annotationCount(), 3);
    QTest::keySequence(view, QKeySequence(QKeySequence::Redo));
    QCOMPARE(annotationCount(), 4);

    QPdfDocumentRenderOptions options;
    options.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
    const auto renderPage = [&] { return view->document()->render(page, size.toSize(), options); };
    const QImage originalPositions = renderPage();
    QVERIFY(!originalPositions.isNull());
    auto* moveButton = toolbar->widgetForAction(move);
    QVERIFY(moveButton && moveButton->isVisible());
    QTest::mouseClick(moveButton, Qt::LeftButton);
    QVERIFY(move->isChecked());
    const QPointF movedDot = dot + QPointF(18, 39);
    dragOnPage(view, page, dot, dot);
    QVERIFY(tree->currentItem() && tree->currentItem()->text(0).startsWith(QStringLiteral("手绘")));
    QCOMPARE(renderPage(), originalPositions);
    dragOnPage(view, page, dot, movedDot);
    const QImage dotMoved = renderPage();
    QVERIFY(dotMoved != originalPositions);
    QCOMPARE(scrollBar->value(), scroll);

    toggle->trigger();
    QTRY_VERIFY(!toolbar->isVisible());
    QVERIFY(move->isChecked());
    const QPointF textOffset(-54, 20);
    const QPointF textHit = textPosition + QPointF(5, 4);
    dragOnPage(view, page, textHit, textHit + textOffset);
    const QImage bothMoved = renderPage();
    QVERIFY(bothMoved != dotMoved);
    const int movedScroll = scrollBar->value();
    QTest::keySequence(view, QKeySequence(QKeySequence::Undo));
    QCOMPARE(renderPage(), dotMoved);
    QTest::keySequence(view, QKeySequence(QKeySequence::Undo));
    QCOMPARE(renderPage(), originalPositions);
    QTest::keySequence(view, QKeySequence(QKeySequence::Redo));
    QCOMPARE(renderPage(), dotMoved);
    QTest::keySequence(view, QKeySequence(QKeySequence::Redo));
    QCOMPARE(renderPage(), bothMoved);
    QCOMPARE(scrollBar->value(), movedScroll);
    QTest::keyClick(view, Qt::Key_Escape);
    QVERIFY(!move->isChecked());

    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY2(QFileInfo::exists(output), qPrintable(driver.messages.join(u'\n')));

    PdfEditSession saved;
    QString error;
    QVERIFY2(saved.open(output, {}, &error), qPrintable(error));
    const auto annotations = saved.annotations(&error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(annotations.size(), 4);
    QCOMPARE(annotations[0].type, QStringLiteral("Ink"));
    QCOMPARE(annotations[0].color.name(), QStringLiteral("#194182"));
    for (int i : {1, 2}) {
        QCOMPARE(annotations[i].ref.page, page);
        QCOMPARE(annotations[i].type, QStringLiteral("Ink"));
        QCOMPARE(annotations[i].color.name(), driver.inkColor.name());
    }
    QVERIFY(annotations[2].bounds.contains(movedDot));
    QVERIFY(!annotations[2].bounds.contains(dot));
    const QImage rendered = saved.preview(page, size.toSize(), &error);
    QVERIFY2(!rendered.isNull(), qPrintable(error));
    const QColor dotPixel = rendered.pixelColor(movedDot.toPoint());
    QVERIFY(dotPixel.green() > 100 && dotPixel.red() < 40);
    const auto innerDotPixel = rendered.pixelColor((movedDot + QPointF(2, 0)).toPoint());
    QVERIFY(innerDotPixel.green() - innerDotPixel.red() > 30);
    QCOMPARE(annotations[3].type, QStringLiteral("FreeText"));
    QCOMPARE(annotations[3].contents, driver.freeText);
    QVERIFY(qAbs(annotations[3].bounds.left() - textPosition.x() - textOffset.x()) < 2);
    QVERIFY(qAbs(annotations[3].bounds.top() - textPosition.y() - textOffset.y()) < 2);
}

void EditGui::marqueeMovesInkTogether()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("saved-signature.pdf"));
    const QString output = dir.filePath(QStringLiteral("moved-signature.pdf"));
    constexpr int page = 1;
    PdfEditSession seed;
    QString error;
    QVERIFY2(seed.open(fixturePath(QStringLiteral("sample-navigation.pdf")), {}, &error),
             qPrintable(error));
    const auto ink = PdfEditSession::Drawing::Ink;
    QVERIFY2(seed.addDrawing(page, ink, QPolygonF{{60, 85}, {93, 103}}, Qt::blue, &error, 3),
             qPrintable(error));
    QVERIFY2(seed.addDrawing(page, ink, QPolygonF{{120, 91}, {165, 115}}, Qt::green, &error, 5),
             qPrintable(error));
    QVERIFY2(seed.addDrawing(page, ink, QPolygonF{{175, 100}}, Qt::red, &error, 8),
             qPrintable(error));
    QVERIFY2(seed.saveCopy(source, &error), qPrintable(error));
    const auto original = seed.annotations(&error);
    QCOMPARE(original.size(), 3);

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    PdfMainWindow window(source);
    QVERIFY(window.isLoaded());
    window.show();
    auto* view = window.findChild<SelectablePdfView*>();
    auto* move = window.findChild<QAction*>(QStringLiteral("ReaderMoveAnnotation"));
    auto* undo = window.findChild<QAction*>(QStringLiteral("ReaderUndoEdit"));
    auto* redo = window.findChild<QAction*>(QStringLiteral("ReaderRedoEdit"));
    QVERIFY(view && move && undo && redo);
    view->setPageMode(QPdfView::PageMode::SinglePage);
    view->setZoomMode(QPdfView::ZoomMode::FitInView);
    window.revealPage(page);
    QTRY_COMPARE(view->pageNavigator()->currentPage(), page);
    move->trigger();
    QVERIFY(move->isChecked());

    QPdfDocumentRenderOptions options;
    options.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
    const QSize size = view->document()->pagePointSize(page).toSize();
    const auto renderPage = [&] { return view->document()->render(page, size, options); };
    const QImage before = renderPage();
    QVERIFY(!before.isNull());
    // Drag the marquee in reverse. The red dot straddles its right edge.
    dragOnPage(view, page, {184, 135}, {45, 65});
    QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("已选中 2 项")));
    QVERIFY(!undo->isEnabled());
    QCOMPARE(renderPage(), before);

    // Grab the space between the two selected strokes and repeat after moving.
    const QPointF grab(108, 99);
    const QPointF firstMove(39, 52);
    const QPointF totalMove(50, 74);
    dragOnPage(view, page, grab, grab + firstMove);
    const QImage once = renderPage();
    QVERIFY(once != before);
    dragOnPage(view, page, grab + firstMove, grab + totalMove);
    const QImage twice = renderPage();
    QVERIFY(twice != once);
    undo->trigger();
    QCOMPARE(renderPage(), once);
    undo->trigger();
    QCOMPARE(renderPage(), before);
    QVERIFY(!undo->isEnabled());
    redo->trigger();
    QCOMPARE(renderPage(), once);
    redo->trigger();
    QCOMPARE(renderPage(), twice);
    QVERIFY(!redo->isEnabled());

    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY2(QFileInfo::exists(output), qPrintable(driver.messages.join(u'\n')));
    PdfEditSession saved;
    QVERIFY2(saved.open(output, {}, &error), qPrintable(error));
    const auto annotations = saved.annotations(&error);
    QCOMPARE(annotations.size(), original.size());
    for (int i : {0, 1}) {
        const auto delta = annotations[i].bounds.topLeft() - original[i].bounds.topLeft();
        QVERIFY2((delta - totalMove).manhattanLength() < 4,
                 qPrintable(QStringLiteral("Stroke %1 moved by (%2, %3)")
                                .arg(i).arg(delta.x()).arg(delta.y())));
        QCOMPARE(annotations[i].color, original[i].color);
    }
    QCOMPARE(annotations[2].bounds, original[2].bounds);
}

void EditGui::visibleAnnotationsExtractAndMerge()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString seed = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));
    const QString source = dir.filePath(QStringLiteral("source.pdf"));
    const QString red = dir.filePath(QStringLiteral("red.pdf"));
    const QString stamped = dir.filePath(QStringLiteral("stamped.pdf"));
    const QString page = dir.filePath(QStringLiteral("a-single.pdf"));
    const QString other = dir.filePath(QStringLiteral("z-other.pdf"));
    const QString combined = dir.filePath(QStringLiteral("merged.pdf"));
    QString error;
    PdfEditSession setup;
    QVERIFY2(setup.open(seed, {}, &error), qPrintable(error));
    QVERIFY2(setup.cropPage(1, 10, 20, 30, 25, &error), qPrintable(error));
    QVERIFY2(setup.saveCopy(source, &error), qPrintable(error));
    QVERIFY2(setup.extractPages({0}, other, &error), qPrintable(error));

    QImage stamp(75, 50, QImage::Format_ARGB32);
    stamp.fill(Qt::transparent);
    for (int y = 2; y < 20; ++y) {
        for (int x = 2; x < 28; ++x)
            stamp.setPixelColor(x, y, QColor(20, 180, 20));
    }
    const QString stampPath = dir.filePath(QStringLiteral("stamp.png"));
    QVERIFY(stamp.save(stampPath));

    ModalDriver driver;
    driver.freeText = QStringLiteral("红色批注 Red review");
    driver.openPaths.insert(QStringLiteral("选择印章图像"), stampPath);
    {
        PdfMainWindow window(source);
        QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
        window.show();
        auto* view = window.findChild<SelectablePdfView*>();
        QVERIFY(view);
        view->setPageMode(QPdfView::PageMode::SinglePage);
        view->setZoomMode(QPdfView::ZoomMode::FitInView);
        view->pageNavigator()->jump(1, {});
        QTest::qWait(30);

        QVERIFY(QMetaObject::invokeMethod(&window, "onAddFreeText"));
        QTest::keyClick(view, Qt::Key_Escape);
        QCOMPARE(view->viewport()->cursor().shape(), Qt::ArrowCursor);
        driver.savePaths.insert(QStringLiteral("保存编辑副本"), red);
        QVERIFY(QMetaObject::invokeMethod(&window, "onAddFreeText"));
        dragOnPage(view, 1, {32, 54}, {32, 54});
        QVERIFY(window.hasUnsavedChanges());
        QCOMPARE(driver.saveCount, 0);
        QCOMPARE(view->pageNavigator()->currentPage(), 1);
        QTRY_VERIFY(annotationPixels(view->viewport(), false) > 12);
        QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
        QVERIFY2(QFileInfo::exists(red), qPrintable(driver.messages.join(u'\n')));
    }
    {
        PdfMainWindow reopened(red);
        QVERIFY2(reopened.isLoaded(), qPrintable(reopened.errorString()));
        reopened.show();
        auto* view = reopened.findChild<SelectablePdfView*>();
        QVERIFY(view);
        view->setPageMode(QPdfView::PageMode::SinglePage);
        view->setZoomMode(QPdfView::ZoomMode::FitInView);
        view->pageNavigator()->jump(1, {});
        QTRY_VERIFY(annotationPixels(view->viewport(), false) > 12);
        driver.savePaths.insert(QStringLiteral("保存编辑副本"), stamped);
        QVERIFY(QMetaObject::invokeMethod(&reopened, "onAddStamp"));
        dragOnPage(view, 1, {82, 189}, {82, 189});
        QVERIFY(reopened.hasUnsavedChanges());
        QVERIFY(QMetaObject::invokeMethod(&reopened, "onSave"));
        QVERIFY2(QFileInfo::exists(stamped), qPrintable(driver.messages.join(u'\n')));
    }
    {
        PdfMainWindow reopened(stamped);
        QVERIFY2(reopened.isLoaded(), qPrintable(reopened.errorString()));
        reopened.show();
        auto* view = reopened.findChild<SelectablePdfView*>();
        QVERIFY(view);
        view->setPageMode(QPdfView::PageMode::SinglePage);
        view->setZoomMode(QPdfView::ZoomMode::FitInView);
        view->pageNavigator()->jump(1, {});
        QTRY_VERIFY(annotationPixels(view->viewport(), false) > 12);
        QTRY_VERIFY(annotationPixels(view->viewport(), true) > 25);
        driver.savePaths.insert(QStringLiteral("导出当前页为 PDF"), page);
        QVERIFY(QMetaObject::invokeMethod(&reopened, "onExportCurrentPage"));
        QVERIFY2(QFileInfo::exists(page), qPrintable(driver.messages.join(u'\n')));

        driver.mergePaths = {page, other};
        driver.savePaths.insert(QStringLiteral("保存合并 PDF"), combined);
        QVERIFY(QMetaObject::invokeMethod(&reopened, "onMergePdfs"));
        QVERIFY2(QFileInfo::exists(combined), qPrintable(driver.messages.join(u'\n')));
    }

    PdfEditSession single;
    QVERIFY2(single.open(page, {}, &error), qPrintable(error));
    QCOMPARE(single.pageCount(), 1);
    QCOMPARE(single.annotationCount(0, &error), 2);
    PdfEditSession merged;
    QVERIFY2(merged.open(combined, {}, &error), qPrintable(error));
    QCOMPARE(merged.pageCount(), 2);
    QCOMPARE(merged.annotationCount(0, &error), 0);
    QCOMPARE(merged.annotationCount(1, &error), 2);
    const QImage rendered = single.preview(0, {800, 1400}, &error);
    QVERIFY(!rendered.isNull());
    const QSizeF points = single.pageSize(0, &error);
    const QTransform pixels = QTransform::fromScale(rendered.width() / points.width(),
                                                   rendered.height() / points.height());
    const auto isGreen = [&](const QPointF& point) {
        const QColor color = rendered.pixelColor(pixels.map(point).toPoint());
        return color.green() > 130 && color.red() < 80 && color.blue() < 80;
    };
    QVERIFY2(isGreen({96, 200}), "Stamp ink must be upright at its chosen location");
    QVERIFY2(!isGreen({145, 219}), "Transparent part of the stamp must leave the page visible");
    QCOMPARE(merged.preview(1, {800, 1400}, &error), rendered);
}

void EditGui::organizeRangeAndInsertBlank()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));
    const QString output = dir.filePath(QStringLiteral("organized.pdf"));
    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    bool stepsOk = false;
    driver.pageManagerSteps = [&](PageManagerDialog* manager) {
        auto* grid = manager->findChild<QListWidget*>(QStringLiteral("EditablePageGrid"));
        auto* range = manager->findChild<QLineEdit*>(QStringLiteral("PageRange"));
        auto* quick = manager->findChild<QComboBox*>(QStringLiteral("PageSelectionPresets"));
        auto* blank = buttonByText(manager, QStringLiteral("插入空白页"));
        if (!grid || !range || !quick || !blank || grid->count() != 3) {
            manager->reject();
            return;
        }
        const auto rows = [&]() {
            QList<int> values;
            for (auto* item : grid->selectedItems())
                values.append(grid->row(item));
            std::sort(values.begin(), values.end());
            return values;
        };
        const QList<int> secondAndThird{1, 2};
        const QList<int> firstAndThird{0, 2};
        const QList<int> firstAndSecond{0, 1};
        range->setText(QStringLiteral(" 2 – 3，3"));
        QTest::keyClick(range, Qt::Key_Return);
        const bool selectedRange = rows() == secondAndThird && manager->isVisible();
        range->setText(QStringLiteral("4"));
        QTest::keyClick(range, Qt::Key_Return);
        const bool keptSelection = rows() == secondAndThird;
        QMetaObject::invokeMethod(quick, "activated", Q_ARG(int, 2));
        const bool selectedOdd = rows() == firstAndThird;
        range->setText(QStringLiteral("2-3"));
        QTest::keyClick(range, Qt::Key_Return);
        QMetaObject::invokeMethod(manager, "moveSelectionBefore", Q_ARG(int, 0));
        const bool moved = rows() == firstAndSecond;
        blank->click();
        stepsOk = selectedRange && keptSelection && selectedOdd && moved && grid->count() == 4;
        if (!stepsOk)
            qWarning() << selectedRange << keptSelection << selectedOdd << moved << grid->count();
        manager->accept();
    };
    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(stepsOk);
    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 4);
    QCOMPARE(reopened.pageRotation(0, &error), 90);
    QCOMPARE(reopened.pageRotation(1, &error), 0);
    QCOMPARE(reopened.pageSize(1, &error), reopened.pageSize(0, &error));
}

void EditGui::editToolbarInsertsNativeImage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));
    const QString output = dir.filePath(QStringLiteral("art.pdf"));
    const QString artPath = dir.filePath(QStringLiteral("art.png"));
    QImage art(80, 60, QImage::Format_ARGB32);
    art.fill(QColor(20, 180, 25));
    QVERIFY(art.save(artPath));
    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    driver.openPaths.insert(QStringLiteral("选择图片"), artPath);

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    window.show();
    auto* tool = window.findChild<QToolButton*>(QStringLiteral("ReaderPdfEditTools"));
    QVERIFY(tool && tool->menu());
    QAction* insert = nullptr;
    for (auto* action : tool->menu()->actions()) {
        if (action->text() == QStringLiteral("插入图片…"))
            insert = action;
    }
    QVERIFY(insert && insert->isEnabled());
    auto* view = window.findChild<SelectablePdfView*>();
    QVERIFY(view);
    view->setPageMode(QPdfView::PageMode::SinglePage);
    view->setZoomMode(QPdfView::ZoomMode::FitInView);
    view->pageNavigator()->jump(1, {});
    QTest::qWait(30);
    insert->trigger();
    dragOnPage(view, 1, {31, 100}, {31, 100});
    QCOMPARE(driver.saveCount, 0);
    QTRY_VERIFY(annotationPixels(view->viewport(), true) > 200);
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY2(QFileInfo::exists(output), qPrintable(driver.messages.join(u'\n')));

    QString error;
    PdfEditSession edited;
    QVERIFY2(edited.open(output, {}, &error), qPrintable(error));
    QCOMPARE(edited.annotationCount(1, &error), 0);
    PdfMainWindow reopened(output);
    QVERIFY2(reopened.isLoaded(), qPrintable(reopened.errorString()));
    reopened.show();
    view = reopened.findChild<SelectablePdfView*>();
    QVERIFY(view);
    view->setPageMode(QPdfView::PageMode::SinglePage);
    view->setZoomMode(QPdfView::ZoomMode::FitInView);
    view->pageNavigator()->jump(1, {});
    QTRY_VERIFY(annotationPixels(view->viewport(), true) > 200);
}

void EditGui::dragSelectionUpdatesSavedOrder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-page-tree.pdf"));
    const QString output = dir.filePath(QStringLiteral("dragged.pdf"));
    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    bool moved = false;
    driver.pageManagerSteps = [&](PageManagerDialog* manager) {
        auto* grid = manager->findChild<QListWidget*>(QStringLiteral("EditablePageGrid"));
        auto* range = manager->findChild<QLineEdit*>(QStringLiteral("PageRange"));
        if (!grid || !range || grid->count() != 3) {
            manager->reject();
            return;
        }
        range->setText(QStringLiteral("2-3"));
        QTest::keyClick(range, Qt::Key_Return);
        QTest::qWait(30);
        auto* viewport = grid->viewport();
        const QPoint origin = grid->visualItemRect(grid->item(2)).center();
        const QPoint target = grid->visualItemRect(grid->item(0)).center() - QPoint(22, 0);
        QTest::mousePress(viewport, Qt::LeftButton, Qt::NoModifier, origin);
        QMouseEvent move(QEvent::MouseMove, target, viewport->mapToGlobal(target),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        QTest::mouseRelease(viewport, Qt::LeftButton, Qt::NoModifier, target);
        moved = grid->item(0)->isSelected() && grid->item(1)->isSelected()
                && !grid->item(2)->isSelected();
        manager->accept();
    };
    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(moved);
    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(1, &error), 90);
    QCOMPARE(reopened.pageRotation(2, &error), 0);
}

void EditGui::markupSavedCopyReopens()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    QVERIFY(!source.isEmpty());

    ModalDriver driver;
    const QString highlightPath = dir.filePath(QStringLiteral("highlight.pdf"));
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), highlightPath);

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    window.show();
    auto* view = window.findChild<SelectablePdfView*>(QStringLiteral("ReaderPdfView"));
    QVERIFY(view);
    QCoreApplication::processEvents();

    const auto span = glyphSpan(view, 0, 10);
    dragOnPage(view, 0, span.first, span.second);
    QVERIFY(!view->selectedText().isEmpty());
    QRectF selection;
    for (const QPolygonF& polygon : view->selectionBounds())
        selection = selection.united(polygon.boundingRect());

    QVERIFY(QMetaObject::invokeMethod(&window, "onHighlightSelection"));
    QVERIFY(window.hasUnsavedChanges());
    dragOnPage(view, 0, span.first, span.second);
    QVERIFY(!view->selectedText().isEmpty());
    QVERIFY(QMetaObject::invokeMethod(&window, "onUnderlineSelection"));
    driver.pageManagerSteps = [](PageManagerDialog* manager) {
        auto* grid = manager->findChild<QListWidget*>(QStringLiteral("EditablePageGrid"));
        selectListRow(grid, 1);
        buttonByText(manager, QStringLiteral("右旋"))->click();
        manager->accept();
    };
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(view->pageNavigator()->currentPage(), 1);
    window.revealPage(0);
    driver.noteText = QStringLiteral("第二轮审阅");
    QVERIFY(QMetaObject::invokeMethod(&window, "onAddNote"));
    dragOnPage(view, 0, {100, 125}, {100, 125});
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(!QFileInfo::exists(highlightPath));
    window.activateWindow();
    view->setFocus();
    QTRY_VERIFY(window.isActiveWindow());
    QTest::keySequence(view, QKeySequence(QKeySequence::Save));
    QCOMPARE(driver.saveCount, 1);
    QVERIFY2(QFileInfo::exists(highlightPath), qPrintable(driver.messages.join(u'\n')));
    QVERIFY(!window.hasUnsavedChanges());

    QString error;
    {
        PdfEditSession reopened;
        QVERIFY2(reopened.open(highlightPath, QString(), &error), qPrintable(error));
        QCOMPARE(reopened.annotationCount(0, &error), 3);
        QCOMPARE(reopened.pageRotation(1, &error), 90);
        const QImage image = reopened.preview(0, QSize(420, 600), &error);
        QVERIFY(!image.isNull());
        PdfEditSession original;
        QVERIFY2(original.open(source, {}, &error), qPrintable(error));
        const QImage before = original.preview(0, image.size(), &error);
        QCOMPARE(before.size(), image.size());
        const QSizeF points = reopened.pageSize(0, &error);
        const QRect area = QTransform::fromScale(image.width() / points.width(),
                                                 image.height() / points.height())
            .mapRect(selection).toAlignedRect().intersected(image.rect());
        QVERIFY(!area.isEmpty());
        int highlighted = 0;
        for (int y = area.top(); y <= area.bottom(); ++y) {
            for (int x = area.left(); x <= area.right(); ++x) {
                if (image.pixelColor(x, y).blue() + 10 < before.pixelColor(x, y).blue())
                    ++highlighted;
            }
        }
        QVERIFY2(highlighted > 20, "保存后的高亮应落在选区内");
    }

    // Undo the note after saving, then save again to the same file without a dialog.
    QVERIFY(QMetaObject::invokeMethod(&window, "onUndoEdit"));
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QCOMPARE(driver.saveCount, 1);
    QVERIFY(!window.hasUnsavedChanges());

    PdfEditSession reopened;
    QVERIFY2(reopened.open(highlightPath, {}, &error), qPrintable(error));
    QCOMPARE(reopened.annotationCount(0, &error), 2);
    PdfEditSession original;
    QVERIFY2(original.open(source, {}, &error), qPrintable(error));
    QCOMPARE(original.annotationCount(0, &error), 0);
}

void EditGui::annotationsPanelManagesLocalReview()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));
    const QString output = dir.filePath(QStringLiteral("local-review.pdf"));
    const QString summaryPath = dir.filePath(QStringLiteral("注解 摘要.json"));
    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    driver.savePaths.insert(QStringLiteral("导出注解摘要"), summaryPath);

    PdfMainWindow window(source);
    QVERIFY(window.isLoaded());
    window.show();
    auto* view = window.findChild<SelectablePdfView*>();
    auto* toggle = window.findChild<QAction*>(QStringLiteral("ReaderAnnotationToggle"));
    auto* panel = window.findChild<Reader::PdfAnnotationPanel*>();
    auto* toolbar = window.findChild<QToolBar*>(QStringLiteral("ReaderAnnotationTools"));
    QVERIFY(view && toggle && panel && toolbar);
    view->setPageMode(QPdfView::PageMode::SinglePage);
    view->setZoomMode(QPdfView::ZoomMode::FitInView);
    toggle->trigger();
    QTRY_VERIFY(panel->isVisible());
    QVERIFY(toolbar->isVisible());
    auto* tree = panel->findChild<QTreeWidget*>(QStringLiteral("AnnotationList"));
    auto* search = panel->findChild<QLineEdit*>(QStringLiteral("AnnotationSearch"));
    auto* filter = panel->findChild<QComboBox*>(QStringLiteral("AnnotationFilter"));
    QVERIFY(tree && search && filter);

    window.revealPage(1);
    driver.noteText = QStringLiteral("请复核标题");
    QVERIFY(QMetaObject::invokeMethod(&window, "onAddNote"));
    dragOnPage(view, 1, {45, 65}, {45, 65});
    QVERIFY(window.hasUnsavedChanges());
    QCOMPARE(tree->topLevelItemCount(), 1);
    QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("第 2 页"));

    window.revealPage(0);
    auto* note = tree->topLevelItem(0)->child(0);
    QVERIFY(note);
    tree->setCurrentItem(note);
    QCOMPARE(view->pageNavigator()->currentPage(), 1);
    auto* reply = buttonByText(panel, QStringLiteral("回复…"));
    auto* edit = buttonByText(panel, QStringLiteral("编辑…"));
    auto* remove = buttonByText(panel, QStringLiteral("删除"));
    QVERIFY(reply && edit && remove);
    driver.noteText = QStringLiteral("已看过");
    reply->click();
    QCOMPARE(tree->topLevelItem(0)->child(0)->childCount(), 1);
    QVERIFY(!remove->isEnabled());

    search->setText(QStringLiteral("已看过"));
    QCOMPARE(tree->topLevelItem(0)->child(0)->childCount(), 1);
    search->setText(QStringLiteral("没有这个词"));
    QCOMPARE(tree->topLevelItemCount(), 0);
    search->setText(QStringLiteral("Reviewer"));
    auto* response = tree->topLevelItem(0)->child(0)->child(0);
    QVERIFY(response);
    tree->setCurrentItem(response);
    QVERIFY(edit->isEnabled() && remove->isEnabled());
    driver.noteText = QStringLiteral("已确认");
    edit->click();
    QVERIFY(tree->topLevelItem(0)->child(0)->child(0)->text(0).contains(driver.noteText));
    remove->click();
    QCOMPARE(tree->topLevelItem(0)->child(0)->childCount(), 0);
    QVERIFY(QMetaObject::invokeMethod(&window, "onUndoEdit"));
    QCOMPARE(tree->topLevelItem(0)->child(0)->childCount(), 1);
    auto* redo = window.findChild<QAction*>(QStringLiteral("ReaderRedoEdit"));
    QVERIFY(redo && redo->isEnabled());
    redo->trigger();
    QCOMPARE(tree->topLevelItemCount(), 1);
    QCOMPARE(tree->topLevelItem(0)->child(0)->childCount(), 0);
    QVERIFY(!redo->isEnabled());
    QVERIFY(QMetaObject::invokeMethod(&window, "onUndoEdit"));
    QCOMPARE(tree->topLevelItem(0)->child(0)->childCount(), 1);
    search->clear();

    QAction* rectangle = nullptr;
    QAction* strike = nullptr;
    for (auto* action : toolbar->actions()) {
        if (action->text() == QStringLiteral("矩形"))
            rectangle = action;
        if (action->iconText() == QStringLiteral("删除线"))
            strike = action;
    }
    QVERIFY(rectangle && strike);
    rectangle->trigger();
    dragOnPage(view, 1, {65, 125}, {145, 170});
    QTRY_VERIFY(annotationPixels(view->viewport(), false) > 30);

    window.revealPage(0);
    strike->trigger();
    const auto span = glyphSpan(view, 0, 8);
    dragOnPage(view, 0, span.first, span.second);
    QTest::keyClick(view, Qt::Key_Escape);
    QVERIFY(filter->findData(QStringLiteral("StrikeOut")) > 0);
    QVERIFY(filter->findData(QStringLiteral("Square")) > 0);
    filter->setCurrentIndex(filter->findData(QStringLiteral("Square")));
    QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
    QVERIFY(tree->topLevelItem(0)->child(0)->text(0).startsWith(QStringLiteral("矩形")));

    QCOMPARE(driver.saveCount, 0);
    auto* exportButton = panel->findChild<QPushButton*>(QStringLiteral("AnnotationExport"));
    QVERIFY(exportButton && exportButton->isEnabled());
    exportButton->click();
    QCOMPARE(driver.saveCount, 1);
    QVERIFY(window.hasUnsavedChanges());
    QFile summaryFile(summaryPath);
    QVERIFY2(summaryFile.open(QIODevice::ReadOnly), qPrintable(summaryFile.errorString()));
    const QJsonObject summary = QJsonDocument::fromJson(summaryFile.readAll()).object();
    QCOMPARE(summary.value(QStringLiteral("format")).toString(),
             QStringLiteral("pdfer.annotation-summary"));
    QCOMPARE(summary.value(QStringLiteral("version")).toInt(), 1);
    const QJsonArray records = summary.value(QStringLiteral("annotations")).toArray();
    QCOMPARE(records.size(), 4);
    QCOMPARE(records.at(0).toObject().value(QStringLiteral("page")).toInt(), 1);
    const QJsonObject responseRecord = records.at(2).toObject();
    QCOMPARE(responseRecord.value(QStringLiteral("page")).toInt(), 2);
    QCOMPARE(responseRecord.value(QStringLiteral("replyToObjectNumber")).toInt(),
             records.at(1).toObject().value(QStringLiteral("objectNumber")).toInt());
    QCOMPARE(responseRecord.value(QStringLiteral("content")).toString(), QStringLiteral("已确认"));

    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QCOMPARE(driver.saveCount, 2);
    QVERIFY(!window.hasUnsavedChanges());
    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    const auto annotations = reopened.annotations(&error);
    QCOMPARE(annotations.size(), 4);
    QVERIFY(error.isEmpty());
    QCOMPARE(annotations.at(0).type, QStringLiteral("StrikeOut"));
    QCOMPARE(annotations.at(2).replyTo, annotations.at(1).objectNumber);
    QCOMPARE(annotations.at(2).contents, QStringLiteral("已确认"));
    QCOMPARE(annotations.at(3).type, QStringLiteral("Square"));

    QFile original(source);
    QFile fixture(fixturePath(QStringLiteral("sample-navigation.pdf")));
    QVERIFY(original.open(QIODevice::ReadOnly) && fixture.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), fixture.readAll());
}

void EditGui::replacingPreviewDiscardsQueuedRendering()
{
    const QString source = fixturePath(QStringLiteral("sample-navigation.pdf"));
    QPdfDocument before;
    QCOMPARE(before.load(source), QPdfDocument::Error::None);

    QString error;
    PdfEditSession session;
    QVERIFY2(session.open(source, {}, &error), qPrintable(error));
    const QPolygonF bounds{QPointF(65, 125), QPointF(145, 170)};
    QVERIFY2(session.addDrawing(0, PdfEditSession::Drawing::Rectangle, bounds,
                                QColor(190, 35, 47), &error), qPrintable(error));
    QBuffer preview;
    preview.setData(session.documentBytes(&error));
    QVERIFY2(!preview.data().isEmpty(), qPrintable(error));
    QVERIFY(preview.open(QIODevice::ReadOnly));
    QPdfDocument after;
    after.load(&preview);
    QCOMPARE(after.status(), QPdfDocument::Status::Ready);

    SelectablePdfView view;
    view.resize(600, 620);
    view.setPageMode(QPdfView::PageMode::SinglePage);
    view.setZoomMode(QPdfView::ZoomMode::FitInView);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    view.setDocument(&before);
    view.viewport()->grab();
    // Let the worker finish while the GUI still holds the old result queued.
    QTest::qSleep(100);
    view.setDocument(&after);
    QTRY_VERIFY(annotationPixels(view.viewport(), false) > 30);
}

void EditGui::annotationSummaryHonorsCopyPermissions()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString destination = dir.filePath(QStringLiteral("annotations.json"));
    Reader::PdfAnnotationPanel panel(nullptr);
    auto* button = panel.findChild<QPushButton*>(QStringLiteral("AnnotationExport"));
    QVERIFY(button);
    QVERIFY(!button->isEnabled());

    Reader::PdfAnnotation annotation;
    annotation.ref = {0, 0};
    annotation.type = QStringLiteral("Text");
    annotation.contents = QStringLiteral("批注内容");
    panel.setAnnotations({annotation}, true, false);
    QVERIFY(!button->isEnabled());
    QString error;
    QVERIFY(!panel.exportSummary(destination, error));
    QVERIFY(!QFileInfo::exists(destination));

    panel.setAnnotations({annotation}, false, true);
    QVERIFY(button->isEnabled());
    QVERIFY(!panel.exportSummary(dir.filePath(QStringLiteral("test.pdf")), error));
    QVERIFY(!panel.exportSummary(dir.filePath(QStringLiteral("absent/summary.json")), error));
    QVERIFY2(panel.exportSummary(destination, error), qPrintable(error));
    QVERIFY(QFileInfo::exists(destination));
}

void EditGui::pageManagerKeepsChangesAfterCanceledSave()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("rotated-after-cancel.pdf"));
    ModalDriver driver;
    driver.cancelFirstEditSave = true;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    driver.pageManagerSteps = [](PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        auto* rotate = buttonByText(manager, QStringLiteral("右旋"));
        if (!list || !rotate) {
            manager->reject();
            return;
        }
        list->selectAll();
        rotate->click();
        manager->accept();
    };
    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QCOMPARE(driver.saveCount, 1);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(!QFileInfo::exists(output));
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QCOMPARE(driver.saveCount, 2);
    QVERIFY(!window.hasUnsavedChanges());
    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(0, &error), 90);
    QCOMPARE(reopened.pageRotation(1, &error), 90);
}

void EditGui::workspacePromptsForUnsavedChanges()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString other = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));
    ModalDriver driver;
    driver.pageManagerSteps = [](PageManagerDialog* manager) {
        buttonByText(manager, QStringLiteral("右旋"))->click();
        manager->accept();
    };

    PdfWorkspace workspace;
    workspace.show();
    workspace.requestOpen({source, other});
    auto* tabs = workspace.findChild<QTabWidget*>(QStringLiteral("ReaderDocumentTabs"));
    QVERIFY(tabs);
    QTRY_COMPARE(tabs->count(), 2);
    auto* reader = qobject_cast<PdfMainWindow*>(tabs->widget(0));
    QVERIFY(reader);
    tabs->setCurrentWidget(reader);
    QVERIFY(QMetaObject::invokeMethod(reader, "onPageManager"));
    QVERIFY(reader->hasUnsavedChanges());
    QVERIFY(tabs->tabText(0).endsWith(u'*'));
    tabs->setCurrentIndex(1);
    QVERIFY(!workspace.close());
    QCOMPARE(tabs->currentWidget(), reader);
    QVERIFY(reader->hasUnsavedChanges());

    driver.closeChoice = QMessageBox::Discard;
    QVERIFY(QMetaObject::invokeMethod(tabs, "tabCloseRequested", Q_ARG(int, 0)));
    QCOMPARE(tabs->count(), 1);

    driver.sawPageManager = false;
    auto* remaining = qobject_cast<PdfMainWindow*>(tabs->widget(0));
    QVERIFY(remaining);
    QVERIFY(QMetaObject::invokeMethod(remaining, "onPageManager"));
    QVERIFY(remaining->hasUnsavedChanges());
    const QString saved = dir.filePath(QStringLiteral("closed-and-saved.pdf"));
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), saved);
    driver.closeChoice = QMessageBox::Save;
    QVERIFY(workspace.close());
    QCOMPARE(driver.saveCount, 1);

    QString error;
    PdfEditSession original;
    QVERIFY2(original.open(source, {}, &error), qPrintable(error));
    QCOMPARE(original.pageRotation(0, &error), 0);
    PdfEditSession reopened;
    QVERIFY2(reopened.open(saved, {}, &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(0, &error), 90);
}

void EditGui::pageManagerRotateAndMove()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("edited.pdf"));

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* rotate = buttonByText(manager, QStringLiteral("右旋"));
        QPushButton* down = buttonByText(manager, QStringLiteral("下移"));
        stepsOk = list && rotate && down && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        rotate->click();
        down->click();
        stepsOk = list->count() == 2;
        if (auto* buttons = manager->findChild<QDialogButtonBox*>()) {
            if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                ok->click();
        }
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(stepsOk);
    QVERIFY(driver.sawPageManager);
    QVERIFY2(QFileInfo::exists(output), qPrintable(output));

    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 2);
    QCOMPARE(reopened.pageRotation(1, &error), 90);
    QCOMPARE(reopened.pageRotation(0, &error), 0);
}

void EditGui::pageManagerDelete()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("deleted.pdf"));

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* remove = buttonByText(manager, QStringLiteral("删除"));
        stepsOk = list && remove && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        remove->click(); // 确认框由驱动点击「是」
        stepsOk = list->count() == 1;
        if (auto* buttons = manager->findChild<QDialogButtonBox*>()) {
            if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                ok->click();
        }
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(stepsOk);
    QVERIFY(!driver.messages.isEmpty());
    QVERIFY2(driver.messages.join(QStringLiteral("\n")).contains(QStringLiteral("删除")),
             qPrintable(driver.messages.join(QStringLiteral("\n"))));

    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 1);
}

void EditGui::pageManagerInsert()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("inserted.pdf"));

    QString error;
    int otherCount = 0;
    {
        PdfEditSession other;
        QVERIFY2(other.open(fixturePath(QStringLiteral("sample.pdf")), QString(), &error),
                 qPrintable(error));
        otherCount = other.pageCount();
    }
    QVERIFY(otherCount > 0);

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    driver.openPaths.insert(QStringLiteral("插入 PDF"), fixturePath(QStringLiteral("sample.pdf")));
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* insert = buttonByText(manager, QStringLiteral("插入 PDF…"));
        stepsOk = list && insert && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 1);
        insert->click(); // 文件对话框由驱动选择 sample.pdf
        stepsOk = list->count() > 2;
        if (auto* buttons = manager->findChild<QDialogButtonBox*>()) {
            if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                ok->click();
        }
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(stepsOk);
    QCOMPARE(driver.openCount, 1);

    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 2 + otherCount);
}

void EditGui::pageManagerInsertEncryptedSource()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("inserted-encrypted.pdf"));

    ModalDriver driver;
    driver.inputValue = QStringLiteral("pdfer");
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    driver.openPaths.insert(QStringLiteral("插入 PDF"),
                            fixturePath(QStringLiteral("sample-encrypted.pdf")));
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* insert = buttonByText(manager, QStringLiteral("插入 PDF…"));
        stepsOk = list && insert && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        insert->click(); // 密码框由驱动填写 pdfer
        // sample-encrypted.pdf 是 2 页的 sample.pdf 加密版。
        stepsOk = list->count() == 4;
        if (auto* buttons = manager->findChild<QDialogButtonBox*>()) {
            if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                ok->click();
        }
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY2(stepsOk,
             qPrintable(driver.messages.join(QStringLiteral("\n")) + QStringLiteral(" saves=")
                        + QString::number(driver.saveCount)));

    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 4);
}

void EditGui::pageManagerInsertBrokenFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString broken = dir.filePath(QStringLiteral("broken.pdf"));
    {
        QFile file(broken);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("this is not a PDF document");
    }

    ModalDriver driver;
    driver.openPaths.insert(QStringLiteral("插入 PDF"), broken);
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* insert = buttonByText(manager, QStringLiteral("插入 PDF…"));
        stepsOk = list && insert && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        insert->click(); // 应提示「插入失败」，而不是弹出密码框
        stepsOk = list->count() == 2;
        manager->reject();
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QVERIFY(stepsOk);
    QVERIFY(!driver.messages.isEmpty());
    const QString message = driver.messages.join(QStringLiteral("\n"));
    QVERIFY2(!message.contains(QStringLiteral("密码")), qPrintable(message));
}

void EditGui::pageManagerExtract()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString extracted = dir.filePath(QStringLiteral("extracted.pdf"));

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("提取页面"), extracted);
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk, &extracted](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* extract = buttonByText(manager, QStringLiteral("提取…"));
        stepsOk = list && extract && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        extract->click(); // 保存对话框 + 成功提示都由驱动处理
        stepsOk = QFileInfo::exists(extracted);
        manager->reject();
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QVERIFY(stepsOk);
    QCOMPARE(driver.saveCount, 1);
    QVERIFY2(QFileInfo::exists(extracted), qPrintable(extracted));

    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(extracted, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 1);
}

void EditGui::pageManagerCrop()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("cropped.pdf"));

    QString error;
    QSizeF before;
    {
        PdfEditSession original;
        QVERIFY2(original.open(source, QString(), &error), qPrintable(error));
        before = original.pageSize(0, &error);
    }
    QVERIFY(before.isValid());

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    driver.cropMm[0] = 10;
    driver.cropMm[1] = 5;
    driver.cropMm[2] = 0;
    driver.cropMm[3] = 0;
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* crop = buttonByText(manager, QStringLiteral("裁剪…"));
        stepsOk = list && crop && list->count() == 2;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        crop->click(); // 边距对话框由驱动填写并确定
        if (auto* buttons = manager->findChild<QDialogButtonBox*>()) {
            if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                ok->click();
        }
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(stepsOk);
    QVERIFY(driver.sawCrop);
    QVERIFY(driver.cropPreviewChanged);
    QVERIFY(driver.cropDragSetsMargins);
    QVERIFY(driver.rejectsOversizedCrop);

    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    const QSizeF after = reopened.pageSize(0, &error);
    constexpr qreal mmToPoint = 72.0 / 25.4;
    QVERIFY(std::abs(after.width() - (before.width() - 10 * mmToPoint)) <= 2.0);
    QVERIFY(std::abs(after.height() - (before.height() - 5 * mmToPoint)) <= 2.0);
}

void EditGui::restrictedDocumentRefusedInGui()
{
    ModalDriver driver;
    driver.inputValue = QStringLiteral("review");

    PdfMainWindow window(fixturePath(QStringLiteral("sample-restricted.pdf")));
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    window.show();
    auto* view = window.findChild<SelectablePdfView*>(QStringLiteral("ReaderPdfView"));
    QVERIFY(view);
    QCoreApplication::processEvents();

    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QVERIFY(!driver.sawPageManager);
    QVERIFY2(driver.messages.join(QStringLiteral("\n")).contains(QStringLiteral("限制了页面编辑")),
             qPrintable(driver.messages.join(QStringLiteral("\n"))));

    const auto span = glyphSpan(view, 0, 10);
    dragOnPage(view, 0, span.first, span.second);
    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onHighlightSelection"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY2(driver.messages.join(QStringLiteral("\n")).contains(QStringLiteral("限制了批注")),
             qPrintable(driver.messages.join(QStringLiteral("\n"))));
}

void EditGui::signatureFieldRefusedInGui()
{
    ModalDriver driver;
    PdfMainWindow window(fixturePath(QStringLiteral("sample-signature-field.pdf")));
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    window.show();
    auto* view = window.findChild<SelectablePdfView*>(QStringLiteral("ReaderPdfView"));
    QVERIFY(view);
    QCoreApplication::processEvents();

    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QVERIFY(!driver.sawPageManager);
    QVERIFY2(driver.messages.join(QStringLiteral("\n")).contains(QStringLiteral("限制了页面编辑")),
             qPrintable(driver.messages.join(QStringLiteral("\n"))));

    const auto span = glyphSpan(view, 0, 10);
    dragOnPage(view, 0, span.first, span.second);
    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onUnderlineSelection"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY2(driver.messages.join(QStringLiteral("\n")).contains(QStringLiteral("限制了批注")),
             qPrintable(driver.messages.join(QStringLiteral("\n"))));
}

void EditGui::reviewCopyAnnotatesButCannotEditPages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString output = dir.filePath(QStringLiteral("review-annotated.pdf"));

    ModalDriver driver;
    driver.inputValue = QStringLiteral("review");
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);

    PdfMainWindow window(fixturePath(QStringLiteral("sample-review-encrypted.pdf")));
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    window.show();
    auto* view = window.findChild<SelectablePdfView*>(QStringLiteral("ReaderPdfView"));
    QVERIFY(view);
    QCoreApplication::processEvents();

    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QVERIFY(!driver.sawPageManager);
    QVERIFY2(driver.messages.join(QStringLiteral("\n")).contains(QStringLiteral("限制了页面编辑")),
             qPrintable(driver.messages.join(QStringLiteral("\n"))));

    const auto span = glyphSpan(view, 0, 10);
    dragOnPage(view, 0, span.first, span.second);
    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onHighlightSelection"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QCOMPARE(driver.saveCount, 1);
    QVERIFY2(QFileInfo::exists(output), qPrintable(output));

    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QStringLiteral("review"), &error), qPrintable(error));
    QCOMPARE(reopened.annotationCount(0, &error), 1);
    // 另存副本保留原加密。
    PdfEditSession noPassword;
    QVERIFY(!noPassword.open(output, QString(), &error));
}

void EditGui::scannedPdfRendersAndEdits()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-scanned.pdf"));
    QVERIFY(!source.isEmpty());
    const QString output = dir.filePath(QStringLiteral("scanned-rotated.pdf"));

    ModalDriver driver;
    driver.savePaths.insert(QStringLiteral("保存编辑副本"), output);
    bool stepsOk = true;
    driver.pageManagerSteps = [&stepsOk](Reader::PageManagerDialog* manager) {
        auto* list = manager->findChild<QListWidget*>();
        QPushButton* rotate = buttonByText(manager, QStringLiteral("右旋"));
        stepsOk = list && rotate && list->count() == 1;
        if (!stepsOk) {
            manager->reject();
            return;
        }
        selectListRow(list, 0);
        rotate->click();
        if (auto* buttons = manager->findChild<QDialogButtonBox*>()) {
            if (auto* ok = buttons->button(QDialogButtonBox::Ok))
                ok->click();
        }
    };

    PdfMainWindow window(source);
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));
    window.show();
    QCoreApplication::processEvents();

    // JPEG 图片必须真正渲染出来（libjpeg 符号隔离的回归检查）。
    auto* view = window.findChild<SelectablePdfView*>(QStringLiteral("ReaderPdfView"));
    QVERIFY(view);
    const QImage pageImage = view->document()->render(0, QSize(300, 420));
    QVERIFY(!pageImage.isNull());
    QVERIFY2(nonWhitePixels(pageImage) > 1000, "扫描页应当有图像内容");

    // 没有文字层：批注请求应提示先选择文字，而不是弹出保存框。
    driver.messages.clear();
    QVERIFY(QMetaObject::invokeMethod(&window, "onHighlightSelection"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("选择文字")));

    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QCOMPARE(driver.saveCount, 0);
    QVERIFY(window.hasUnsavedChanges());
    QVERIFY(QMetaObject::invokeMethod(&window, "onSave"));
    QVERIFY(stepsOk);
    QVERIFY2(QFileInfo::exists(output), qPrintable(output));

    QString error;
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(0, &error), 90);
}

void EditGui::encryptedDocumentPassword()
{
    ModalDriver driver;
    driver.inputValue = QStringLiteral("pdfer");

    PdfMainWindow window(fixturePath(QStringLiteral("sample-encrypted.pdf")));
    QVERIFY2(window.isLoaded(), qPrintable(window.errorString()));

    QVERIFY(QMetaObject::invokeMethod(&window, "onPageManager"));
    QVERIFY(driver.sawPageManager);
}

void EditGui::encryptedWrongPasswordRejected()
{
    ModalDriver driver;
    driver.inputValue = QStringLiteral("wrong-password");

    PdfMainWindow window(fixturePath(QStringLiteral("sample-encrypted.pdf")));
    QVERIFY(!window.isLoaded());
    QVERIFY2(window.errorString().contains(QStringLiteral("密码不正确")),
             qPrintable(window.errorString()));
}

void EditGui::localizedUiAndErrors()
{
    QTemporaryDir settingsDir;
    QVERIFY(settingsDir.isValid());
    const auto previousFormat = QSettings::defaultFormat();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    const QByteArray previousLanguage = qgetenv("PDFER_LANGUAGE");
    qunsetenv("PDFER_LANGUAGE");
    Reader::languageSettings().setValue(QStringLiteral("language"), QStringLiteral("en"));
    QTranslator translator;
    Reader::installTranslation(translator, true);
    if (previousLanguage.isNull())
        qunsetenv("PDFER_LANGUAGE");
    else
        qputenv("PDFER_LANGUAGE", previousLanguage);
    QVERIFY(Reader::usesEnglish());

    PdfMainWindow window(fixturePath(QStringLiteral("sample-navigation.pdf")));
    QVERIFY(window.isLoaded());
    window.show();
    QVERIFY(window.windowTitle().startsWith(QStringLiteral("PDF Viewer")));
    auto* move = window.findChild<QAction*>(QStringLiteral("ReaderMoveAnnotation"));
    QVERIFY(move);
    QCOMPARE(move->text(), QStringLiteral("Select / Move"));
    auto* guide = window.findChild<QAction*>(QStringLiteral("ReaderUserGuide"));
    QVERIFY(guide);
    QCOMPARE(guide->text(), QStringLiteral("User Guide"));
    guide->trigger();
    auto* englishGuide = window.findChild<QTextBrowser*>();
    QVERIFY(englishGuide);
    QCOMPARE(englishGuide->accessibleName(), QStringLiteral("User guide content"));
    QVERIFY(englishGuide->toPlainText().contains(QStringLiteral("Review → Select / Move")));

    PdfEditSession probe;
    bool passwordRequired = false;
    QString error;
    const QString encrypted = fixturePath(QStringLiteral("sample-encrypted.pdf"));
    QVERIFY(!probe.open(encrypted, {}, &error, false, &passwordRequired));
    QVERIFY(passwordRequired);
    QVERIFY2(error.contains(QStringLiteral("password")), qPrintable(error));
    QVERIFY2(probe.open(encrypted, QStringLiteral("pdfer"), &error, false, &passwordRequired),
             qPrintable(error));
    QVERIFY(!passwordRequired);

    ModalDriver driver;
    PdfWorkspace workspace;
    workspace.show();
    workspace.requestOpen({settingsDir.filePath(QStringLiteral("missing.pdf"))});
    QTRY_VERIFY(!driver.messages.isEmpty());
    QVERIFY(driver.messages.constFirst().contains(QStringLiteral("File missing or unreadable")));

    QMenu menu;
    PdfWorkspace::addLanguageMenu(menu);
    QCOMPARE(menu.actions().size(), 2);
    menu.actions().constFirst()->trigger();
    QCOMPARE(Reader::preferredLanguage(), QStringLiteral("zh_CN"));
    QVERIFY(Reader::usesEnglish());
    QVERIFY(driver.messages.constLast().startsWith(QStringLiteral("Language preference saved.")));
    QSettings::setDefaultFormat(previousFormat);
    qApp->setProperty("pdferEnglish", false);
}

int main(int argc, char* argv[])
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    EditGui test;
    return QTest::qExec(&test, argc, argv);
}

#include "edit_gui_tests.moc"
