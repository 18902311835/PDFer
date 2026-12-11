#include "PdfEditSession.h"

#include <QFile>
#include <QFileInfo>
#include <QPdfDocument>
#include <QPdfLinkModel>
#include <QPolygonF>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

namespace {

QString testData(const QString& name)
{
    return QStringLiteral(PDFER_TEST_DATA_DIR "/") + name;
}

QString copyFixture(const QTemporaryDir& dir, const QString& name)
{
    const QString target = dir.filePath(name);
    QFile::remove(target);
    if (!QFile::copy(testData(name), target))
        return QString();
    return target;
}

bool closeTo(qreal actual, qreal expected, qreal tolerance = 1.0)
{
    return std::abs(actual - expected) <= tolerance;
}

} // namespace

class PdfEdit : public QObject
{
    Q_OBJECT

private slots:
    void rotatePageRoundtrip();
    void deletePageRoundtrip();
    void movePageRoundtrip();
    void insertPdfRoundtrip();
    void extractPagesRoundtrip();
    void cropPageRoundtrip();
    void markupRoundtrip();
    void nativeAnnotationsRoundtrip();
    void movedAnnotationsKeepGeometryAndAppearance();
    void qtQuadMappingForUnrotatedPage();
    void qtQuadMappingForRotatedPage();
    void encryptedMarkupKeepsEncryption();
    void encryptedUndoKeepsEncryption();
    void redoRestoresExactRevisionAndNewEditsDiscardFuture();
    void restrictedDocumentRefusesEditing();
    void signedDocumentRefusesEditing();
    void undoRestoresPageCount();
    void protectedOutputsAndFailedMerge();
    void rejectedImportsLeaveSessionUsable();
    void batchEditsAreAtomicAndUndoTogether();
    void movePageKeepsInheritedGeometryAndResources();
    void linksFollowExtractedAndMergedPages();
    void movedSelectionAndBlankPageRoundtrip();
    void insertedPageImageKeepsRotationAndNativeContent();
};

void PdfEdit::nativeAnnotationsRoundtrip()
{
    using Reader::PdfEditSession;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich-highlight.pdf"));
    QVERIFY(!source.isEmpty());
    PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, {}, &error), qPrintable(error));
    const auto imported = session.annotations(&error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(imported.size(), 1);
    QCOMPARE(imported.first().type, QStringLiteral("Highlight"));
    QVERIFY2(session.rotatePage(0, 90, &error), qPrintable(error));

    const QPolygonF area{{35, 50}, {145, 115}};
    const QPolygonF stroke{{50, 105}, {68, 130}, {105, 108}};
    QVERIFY2(session.addDrawing(0, PdfEditSession::Drawing::Ellipse, area, Qt::blue, &error),
             qPrintable(error));
    QVERIFY2(session.addDrawing(0, PdfEditSession::Drawing::Ink, stroke, Qt::green, &error),
             qPrintable(error));

    const QPolygonF quad{{30, 170}, {125, 170}, {125, 184}, {30, 184}};
    QVector<QPolygonF> pdfQuads;
    QVERIFY2(session.mapQtQuadsToPdf(0, {quad}, &pdfQuads, &error), qPrintable(error));
    QVERIFY2(session.addMarkup(0, pdfQuads, PdfEditSession::Markup::StrikeOut, Qt::red, 1.0,
                               QStringLiteral("删除"), QStringLiteral("甲"), &error),
             qPrintable(error));
    QVERIFY2(session.addMarkup(0, pdfQuads, PdfEditSession::Markup::Squiggly, Qt::blue, 1.0,
                               {}, QStringLiteral("甲"), &error), qPrintable(error));
    auto all = session.annotations(&error);
    QCOMPARE(all.size(), 5);
    QCOMPARE(all.at(1).type, QStringLiteral("Circle"));
    // MuPDF includes the border in the annotation's outer bounds.
    QVERIFY(closeTo(all.at(1).bounds.left(), 35, 2));
    QVERIFY(closeTo(all.at(1).bounds.top(), 50, 2));
    QCOMPARE(all.at(2).type, QStringLiteral("Ink"));
    QVERIFY(all.at(2).bounds.contains(stroke.at(1)));
    QCOMPARE(all.at(3).type, QStringLiteral("StrikeOut"));
    QCOMPARE(all.at(4).type, QStringLiteral("Squiggly"));
    QVERIFY2(session.colorAnnotation(all.at(3).ref, Qt::blue, &error), qPrintable(error));
    QVERIFY2(session.editAnnotation(all.at(3).ref, QStringLiteral("乙"),
                                    QStringLiteral("建议删去"), &error), qPrintable(error));
    QVERIFY2(session.replyToAnnotation(all.at(3).ref, QStringLiteral("丙"),
                                       QStringLiteral("同意"), &error), qPrintable(error));

    all = session.annotations(&error);
    QCOMPARE(all.size(), 6);
    QCOMPARE(all.at(5).replyTo, all.at(3).objectNumber);
    QVERIFY(!all.at(3).deletable);
    QVERIFY(!session.deleteAnnotation(all.at(3).ref, &error));

    const QString output = dir.filePath(QStringLiteral("annotations.pdf"));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    all = reopened.annotations(&error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(all.size(), 6);
    QCOMPARE(all.at(3).author, QStringLiteral("乙"));
    QCOMPARE(all.at(3).contents, QStringLiteral("建议删去"));
    QCOMPARE(all.at(3).color, QColor(Qt::blue));
    QCOMPARE(all.at(5).contents, QStringLiteral("同意"));
    QCOMPARE(all.at(5).replyTo, all.at(3).objectNumber);
    QVERIFY2(reopened.deleteAnnotation(all.at(5).ref, &error), qPrintable(error));
    QVERIFY2(reopened.undo(&error), qPrintable(error));
    QCOMPARE(reopened.annotations(&error).size(), 6);

    PdfEditSession restricted;
    QVERIFY2(restricted.open(testData(QStringLiteral("sample-restricted.pdf")),
                             QStringLiteral("review"), &error), qPrintable(error));
    QVERIFY(!restricted.canAnnotate());
    QVERIFY(!restricted.addDrawing(0, PdfEditSession::Drawing::Rectangle, area, Qt::red, &error));
    QVERIFY(!restricted.deleteAnnotation({0, 0}, &error));
}

void PdfEdit::movedAnnotationsKeepGeometryAndAppearance()
{
    using Reader::PdfEditSession;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = testData(QStringLiteral("sample-rich-highlight.pdf"));
    PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, {}, &error), qPrintable(error));
    QVERIFY2(session.rotatePage(0, 90, &error), qPrintable(error));
    QVERIFY2(session.cropPage(0, 18, 27, 35, 44, &error), qPrintable(error));

    const QPointF vertex(80, 125);
    const QPolygonF stroke{{55, 120}, vertex, {110, 145}};
    const QString text = QStringLiteral("中文批注");
    QVERIFY2(session.addDrawing(0, PdfEditSession::Drawing::Ink, stroke, Qt::green, &error, 6),
             qPrintable(error));
    QVERIFY2(session.addFreeText(0, QRectF(220, 100, 100, 55), text, Qt::magenta, 14, &error),
             qPrintable(error));
    const auto before = session.annotations(&error);
    QCOMPARE(before.size(), 3);
    QVERIFY(!before[0].movable);
    const auto ink = before[1];
    const auto note = before[2];
    QVERIFY(ink.movable && note.movable);

    const auto originalRevision = session.revision();
    QVERIFY(!session.moveAnnotation(before[0].ref, {25, 40}, &error));
    QVERIFY2(session.moveAnnotation(ink.ref, {}, &error), qPrintable(error));
    QVERIFY(!session.moveAnnotations({ink.ref, before[0].ref}, {25, 40}, &error));
    QCOMPARE(session.revision(), originalRevision);
    QCOMPARE(session.annotations(&error)[1].bounds, ink.bounds);
    const QPointF offset(25, 45);
    QVERIFY2(session.moveAnnotations({ink.ref, note.ref}, offset, &error), qPrintable(error));

    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.annotations(&error)[2].bounds, note.bounds);
    QCOMPARE(session.annotations(&error)[1].bounds, ink.bounds);
    QVERIFY2(session.redo(&error), qPrintable(error));
    const auto moved = session.annotations(&error);
    QCOMPARE(moved[1].bounds, ink.bounds.translated(offset));
    QCOMPARE(moved[2].bounds, note.bounds.translated(offset));

    const QString output = dir.filePath(QStringLiteral("moved.pdf"));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));
    PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    const auto saved = reopened.annotations(&error);
    QCOMPARE(saved[1].bounds, moved[1].bounds);
    QCOMPARE(saved[1].color, ink.color);
    QCOMPARE(saved[2].bounds, moved[2].bounds);
    QCOMPARE(saved[2].contents, text);
    const QSize pageSize = reopened.pageSize(0, &error).toSize();
    const QImage rendered = reopened.preview(0, pageSize, &error);
    QVERIFY2(!rendered.isNull(), qPrintable(error));
    QCOMPARE(rendered.pixelColor((vertex + offset).toPoint()), QColor(Qt::green));
    QVERIFY(rendered.pixelColor(vertex.toPoint()) != QColor(Qt::green));
    int magentaPixels = 0;
    const QRect textArea = saved[2].bounds.toAlignedRect();
    for (int y = textArea.top(); y <= textArea.bottom(); ++y) {
        for (int x = textArea.left(); x <= textArea.right(); ++x) {
            const QColor pixel = rendered.pixelColor(x, y);
            magentaPixels += pixel.red() > 150 && pixel.blue() > 150 && pixel.green() < 100;
        }
    }
    QVERIFY(magentaPixels > 20);

    // Recoloring regenerates the appearance from InkList.
    QVERIFY2(reopened.colorAnnotation(saved[1].ref, Qt::blue, &error), qPrintable(error));
    const QImage recolored = reopened.preview(0, pageSize, &error);
    QVERIFY2(!recolored.isNull(), qPrintable(error));
    QCOMPARE(recolored.pixelColor((vertex + offset).toPoint()), QColor(Qt::blue));

    QVERIFY2(reopened.moveAnnotations({saved[1].ref, saved[2].ref}, {10'000, 10'000}, &error),
             qPrintable(error));
    const auto atEdge = reopened.annotations(&error);
    const QRectF combined = atEdge[1].bounds.united(atEdge[2].bounds);
    QVERIFY(closeTo(combined.right(), pageSize.width(), 0.1));
    QVERIFY(closeTo(combined.bottom(), pageSize.height(), 0.1));
    QCOMPARE(atEdge[2].bounds.topLeft() - atEdge[1].bounds.topLeft(),
             saved[2].bounds.topLeft() - saved[1].bounds.topLeft());
}

void PdfEdit::rotatePageRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    QVERIFY(!source.isEmpty());

    const QString output = dir.filePath(QStringLiteral("rotated.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    QVERIFY(session.canEdit());

    const QSizeF before = session.pageSize(0, &error);
    QVERIFY(before.isValid());

    QVERIFY2(session.rotatePage(0, 90, &error), qPrintable(error));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(0, &error), 90);

    const QSizeF after = reopened.pageSize(0, &error);
    QVERIFY(closeTo(after.width(), before.height()));
    QVERIFY(closeTo(after.height(), before.width()));
}

void PdfEdit::deletePageRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("deleted.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    const int count = session.pageCount();
    QVERIFY(count >= 2);

    QVERIFY2(session.deletePage(count - 1, &error), qPrintable(error));
    QCOMPARE(session.pageCount(), count - 1);
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), count - 1);
}

void PdfEdit::movePageRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("moved.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    QVERIFY(session.pageCount() >= 2);

    // 给第一页打上旋转标记，移动后用它确认页序确实变了。
    QVERIFY2(session.rotatePage(0, 90, &error), qPrintable(error));
    QVERIFY2(session.movePage(0, 1, &error), qPrintable(error));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(1, &error), 90);
    QCOMPARE(reopened.pageRotation(0, &error), 0);
}

void PdfEdit::insertPdfRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString other = testData(QStringLiteral("sample.pdf"));
    const QString output = dir.filePath(QStringLiteral("inserted.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    const int count = session.pageCount();

    Reader::PdfEditSession otherSession;
    QVERIFY2(otherSession.open(other, QString(), &error), qPrintable(error));
    const int otherCount = otherSession.pageCount();

    QVERIFY2(session.insertPdf(other, QString(), 0, &error), qPrintable(error));
    QCOMPARE(session.pageCount(), count + otherCount);
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), count + otherCount);
}

void PdfEdit::extractPagesRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("extracted.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    QVERIFY(session.pageCount() >= 2);

    QVERIFY2(session.extractPages({0, 1}, output, &error), qPrintable(error));

    Reader::PdfEditSession extracted;
    QVERIFY2(extracted.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(extracted.pageCount(), 2);
}

void PdfEdit::cropPageRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("cropped.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    const QSizeF before = session.pageSize(0, &error);

    QVERIFY2(session.cropPage(0, 20, 20, 20, 20, &error), qPrintable(error));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    const QSizeF after = reopened.pageSize(0, &error);
    QVERIFY(closeTo(after.width(), before.width() - 40, 2.0));
    QVERIFY(closeTo(after.height(), before.height() - 40, 2.0));
}

void PdfEdit::markupRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString output = dir.filePath(QStringLiteral("markup.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    QVERIFY(session.canAnnotate());

    QList<QPolygonF> qtQuads;
    qtQuads.append(QPolygonF(QRectF(80, 80, 200, 18)));

    QVector<QPolygonF> pdfQuads;
    QVERIFY2(session.mapQtQuadsToPdf(0, qtQuads, &pdfQuads, &error), qPrintable(error));
    QCOMPARE(pdfQuads.size(), 1);

    QVERIFY2(session.addMarkup(0, pdfQuads, Reader::PdfEditSession::Markup::Highlight,
                               QColor(255, 214, 0), 0.4, QString(), QString(), &error),
             qPrintable(error));
    QCOMPARE(session.annotationCount(0, &error), 1);

    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QString(), &error), qPrintable(error));
    QCOMPARE(reopened.annotationCount(0, &error), 1);
}

void PdfEdit::qtQuadMappingForUnrotatedPage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));

    const QSizeF size = session.pageSize(0, &error);
    QVERIFY(size.isValid());

    const QRectF rect(100, 100, 120, 20);
    QList<QPolygonF> qtQuads;
    qtQuads.append(QPolygonF(rect));

    QVector<QPolygonF> pdfQuads;
    QVERIFY2(session.mapQtQuadsToPdf(0, qtQuads, &pdfQuads, &error), qPrintable(error));
    QCOMPARE(pdfQuads.size(), 1);

    const QRectF box = pdfQuads.constFirst().boundingRect();
    QVERIFY(closeTo(box.left(), rect.left()));
    QVERIFY(closeTo(box.right(), rect.right()));
    // Qt 的 Y 轴向下，PDF 用户空间向上：y = 页高 - y_qt。
    // 映射后矩形的下边（min y）对应 Qt 选区下边界，反之亦然。
    QVERIFY(closeTo(box.top(), size.height() - rect.bottom()));
    QVERIFY(closeTo(box.bottom(), size.height() - rect.top()));
}

void PdfEdit::qtQuadMappingForRotatedPage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-navigation.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    QCOMPARE(session.pageRotation(1, &error), 90);

    // 720x400 的页面旋转 90° 后显示为 400x720。
    const QSizeF size = session.pageSize(1, &error);
    QVERIFY(closeTo(size.width(), 400) && closeTo(size.height(), 720));

    QPdfDocument doc;
    QCOMPARE(doc.load(source), QPdfDocument::Error::None);
    const QSizeF renderedSize = doc.pagePointSize(1);
    QVERIFY(closeTo(renderedSize.width(), size.width()) &&
            closeTo(renderedSize.height(), size.height()));

    // 整页矩形映射后应正好覆盖 MediaBox（720x400）。
    QVector<QPolygonF> pdfQuads;
    QList<QPolygonF> pageQuads;
    pageQuads.append(QPolygonF(QRectF(QPointF(0, 0), size)));
    QVERIFY2(session.mapQtQuadsToPdf(1, pageQuads, &pdfQuads, &error), qPrintable(error));
    QCOMPARE(pdfQuads.size(), 1);
    const QRectF pageBox = pdfQuads.constFirst().boundingRect();
    const QString pageBoxMessage = QStringLiteral("pageBox = (%1, %2) - (%3, %4)")
                                       .arg(pageBox.left()).arg(pageBox.bottom())
                                       .arg(pageBox.right()).arg(pageBox.top());
    QVERIFY2(closeTo(pageBox.left(), 0), qPrintable(pageBoxMessage));
    QVERIFY2(closeTo(pageBox.right(), 720), qPrintable(pageBoxMessage));
    QVERIFY2(closeTo(pageBox.top(), 0), qPrintable(pageBoxMessage));
    QVERIFY2(closeTo(pageBox.bottom(), 400), qPrintable(pageBoxMessage));

    // fixture 中第 2 页的 "Inspection" 从用户空间 (50, 310) 附近开始（字号 20）。
    // 如果映射忽略了 /Rotate，结果会落到另一个象限，下面几项就会失败。
    const QRectF textRect =
        doc.getSelectionAtIndex(1, 0, 10).boundingRectangle().normalized();
    QVERIFY(!textRect.isEmpty());
    QList<QPolygonF> textQuads;
    textQuads.append(QPolygonF(textRect));
    QVERIFY2(session.mapQtQuadsToPdf(1, textQuads, &pdfQuads, &error), qPrintable(error));
    const QRectF textBox = pdfQuads.constFirst().boundingRect();
    QString message = QStringLiteral("textBox = (%1, %2) - (%3, %4)")
                          .arg(textBox.left()).arg(textBox.bottom())
                          .arg(textBox.right()).arg(textBox.top());
    QVERIFY2(closeTo(textBox.left(), 50, 6), qPrintable(message));
    QVERIFY2(textBox.right() > 120 && textBox.right() < 170, qPrintable(message));
    QVERIFY2(textBox.top() > 295 && textBox.top() < 315, qPrintable(message));
    QVERIFY2(textBox.bottom() > 315 && textBox.bottom() < 335, qPrintable(message));
}

void PdfEdit::encryptedMarkupKeepsEncryption()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-review-encrypted.pdf"));
    const QString output = dir.filePath(QStringLiteral("annotated.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QStringLiteral("review"), &error), qPrintable(error));
    QVERIFY(session.canAnnotate());
    QVERIFY(!session.canEdit());

    QList<QPolygonF> qtQuads;
    qtQuads.append(QPolygonF(QRectF(80, 80, 160, 18)));
    QVector<QPolygonF> pdfQuads;
    QVERIFY2(session.mapQtQuadsToPdf(0, qtQuads, &pdfQuads, &error), qPrintable(error));
    QVERIFY2(session.addMarkup(0, pdfQuads, Reader::PdfEditSession::Markup::Highlight,
                               QColor(255, 214, 0), 0.4, QString(), QString(), &error),
             qPrintable(error));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    // 另存副本保留原加密：没有密码打不开，用原密码可以打开并看到批注。
    Reader::PdfEditSession noPassword;
    QVERIFY(!noPassword.open(output, QString(), &error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QStringLiteral("review"), &error), qPrintable(error));
    QCOMPARE(reopened.annotationCount(0, &error), 1);
}

void PdfEdit::encryptedUndoKeepsEncryption()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-encrypted.pdf"));
    const QString output = dir.filePath(QStringLiteral("undone.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QStringLiteral("pdfer"), &error), qPrintable(error));
    QVERIFY(session.canEdit());
    QVERIFY2(session.rotatePage(0, 90, &error), qPrintable(error));
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageRotation(0, &error), 0);
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));

    Reader::PdfEditSession noPassword;
    QVERIFY(!noPassword.open(output, QString(), &error));

    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, QStringLiteral("pdfer"), &error), qPrintable(error));
    QCOMPARE(reopened.pageRotation(0, &error), 0);

    QVERIFY(session.canRedo());
    QVERIFY2(session.redo(&error), qPrintable(error));
    QCOMPARE(session.pageRotation(0, &error), 90);
    const QString redone = dir.filePath(QStringLiteral("redone.pdf"));
    QVERIFY2(session.saveCopy(redone, &error), qPrintable(error));
    Reader::PdfEditSession locked, unlocked;
    QVERIFY(!locked.open(redone, {}, &error));
    QVERIFY2(unlocked.open(redone, QStringLiteral("pdfer"), &error), qPrintable(error));
    QCOMPARE(unlocked.pageRotation(0, &error), 90);
}

void PdfEdit::redoRestoresExactRevisionAndNewEditsDiscardFuture()
{
    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(testData(QStringLiteral("sample-page-tree.pdf")), {}, &error),
             qPrintable(error));
    QVERIFY(!session.canRedo());
    QVERIFY2(session.rotatePage(0, 90, &error), qPrintable(error));
    const quint64 rotated = session.revision();
    const QByteArray rotatedBytes = session.documentBytes(&error);
    QVERIFY2(!rotatedBytes.isEmpty(), qPrintable(error));
    QVERIFY2(session.deletePage(1, &error), qPrintable(error));
    const quint64 deleted = session.revision();
    const QByteArray deletedBytes = session.documentBytes(&error);
    QVERIFY2(!deletedBytes.isEmpty(), qPrintable(error));

    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.revision(), rotated);
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.revision(), quint64(0));
    QVERIFY2(session.redo(&error), qPrintable(error));
    QCOMPARE(session.revision(), rotated);
    QCOMPARE(session.documentBytes(&error), rotatedBytes);
    QVERIFY(!session.rotatePage(20, 90, &error));
    QVERIFY(session.canRedo());
    QVERIFY2(session.redo(&error), qPrintable(error));
    QCOMPARE(session.revision(), deleted);
    QCOMPARE(session.pageCount(), 2);
    QCOMPARE(session.documentBytes(&error), deletedBytes);
    QVERIFY(!session.canRedo());

    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageCount(), 3);
    QVERIFY2(session.rotatePage(1, 180, &error), qPrintable(error));
    QVERIFY(session.revision() > deleted);
    QVERIFY(!session.canRedo());
    QVERIFY(!session.redo(&error));
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.documentBytes(&error), rotatedBytes);
}

void PdfEdit::restrictedDocumentRefusesEditing()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-restricted.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QStringLiteral("review"), &error), qPrintable(error));
    QVERIFY(!session.canEdit());

    QVERIFY(!session.rotatePage(0, 90, &error));
    QVERIFY(!error.isEmpty());
}

void PdfEdit::signedDocumentRefusesEditing()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-signature-field.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    QVERIFY(!session.canEdit());
    QVERIFY(!session.canAnnotate());
}

void PdfEdit::undoRestoresPageCount()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));

    Reader::PdfEditSession session;
    QString error;
    QVERIFY2(session.open(source, QString(), &error), qPrintable(error));
    const int count = session.pageCount();
    QVERIFY(count >= 2);

    QVERIFY2(session.deletePage(count - 1, &error), qPrintable(error));
    QCOMPARE(session.pageCount(), count - 1);

    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageCount(), count);
}

void PdfEdit::protectedOutputsAndFailedMerge()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = copyFixture(dir, QStringLiteral("sample-rich.pdf"));
    const QString restricted = copyFixture(dir, QStringLiteral("sample-restricted.pdf"));
    const QString existing = dir.filePath(QStringLiteral("existing.pdf"));
    const QByteArray marker("previous output");
    QFile output(existing);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QCOMPARE(output.write(marker), marker.size());
    output.close();

    QFile original(source);
    QVERIFY(original.open(QIODevice::ReadOnly));
    const QByteArray sourceBytes = original.readAll();
    original.close();
    QString error;
    Reader::PdfEditSession edit;
    QVERIFY2(edit.open(source, {}, &error), qPrintable(error));
    QVERIFY(!edit.saveCopy(source, &error));
    QVERIFY(!edit.extractPages({0}, source, &error));
    QVERIFY(!Reader::PdfEditSession::mergePdfs({{source, {}}, {restricted, {}}},
                                               source, &error));
    QVERIFY(original.open(QIODevice::ReadOnly));
    QCOMPARE(original.readAll(), sourceBytes);
    original.close();

    Reader::PdfEditSession limited;
    QVERIFY2(limited.open(restricted, QStringLiteral("review"), &error), qPrintable(error));
    QVERIFY(!limited.canExtract());
    QVERIFY(!limited.extractPages({0}, existing, &error));
    QVERIFY(!Reader::PdfEditSession::mergePdfs(
        {{source, {}}, {restricted, QStringLiteral("review")}}, existing, &error));
    QVERIFY(output.open(QIODevice::ReadOnly));
    QCOMPARE(output.readAll(), marker);
    output.close();

    Reader::PdfEditSession owner;
    QVERIFY2(owner.open(restricted, QStringLiteral("qa-owner"), &error), qPrintable(error));
    QVERIFY(owner.canExtract());
    QVERIFY2(owner.extractPages({0}, existing, &error), qPrintable(error));
    Reader::PdfEditSession extracted;
    QVERIFY2(extracted.open(existing, {}, &error), qPrintable(error));
    QCOMPARE(extracted.pageCount(), 1);
}

void PdfEdit::rejectedImportsLeaveSessionUsable()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = testData(QStringLiteral("sample-rich.pdf"));
    const QString restricted = testData(QStringLiteral("sample-restricted.pdf"));
    const QString destination = dir.filePath(QStringLiteral("existing.pdf"));
    const QByteArray marker("keep previous output");
    QFile output(destination);
    QVERIFY(output.open(QIODevice::WriteOnly));
    QCOMPARE(output.write(marker), marker.size());
    output.close();

    QString error;
    Reader::PdfEditSession edit;
    QVERIFY2(edit.open(source, {}, &error), qPrintable(error));
    const int originalPages = edit.pageCount();
    const QByteArray originalBytes = edit.documentBytes(&error);
    QVERIFY2(!originalBytes.isEmpty(), qPrintable(error));
    for (int attempt = 0; attempt < 3; ++attempt) {
        QVERIFY(!edit.insertPdf(restricted, QStringLiteral("review"), 0, &error));
        QCOMPARE(error, QStringLiteral("被插入的 PDF 禁止复制页面。"));
        QVERIFY(!edit.canUndo());
        QCOMPARE(edit.pageCount(), originalPages);
        QCOMPARE(edit.documentBytes(&error), originalBytes);
        for (int position = 0; position < 2; ++position) {
            QList<Reader::PdfEditSession::MergeInput> inputs{
                {source, {}}, {source, {}}};
            inputs[position] = {restricted, QStringLiteral("review")};
            QVERIFY(!Reader::PdfEditSession::mergePdfs(inputs, destination, &error));
            QCOMPARE(error, QStringLiteral("sample-restricted.pdf：该 PDF 禁止复制页面。"));
            QVERIFY(output.open(QIODevice::ReadOnly));
            QCOMPARE(output.readAll(), marker);
            output.close();
        }
    }
    QVERIFY2(edit.insertPdf(restricted, QStringLiteral("qa-owner"), 0, &error), qPrintable(error));
    QVERIFY(edit.pageCount() > originalPages);
    QVERIFY2(edit.undo(&error), qPrintable(error));
    QCOMPARE(edit.pageCount(), originalPages);
    QVERIFY(!edit.canUndo());
    QVERIFY2(Reader::PdfEditSession::mergePdfs({{source, {}}, {source, {}}},
                                            destination, &error), qPrintable(error));
    Reader::PdfEditSession merged;
    QVERIFY2(merged.open(destination, {}, &error), qPrintable(error));
    QCOMPARE(merged.pageCount(), originalPages * 2);
}

void PdfEdit::batchEditsAreAtomicAndUndoTogether()
{
    QString error;
    Reader::PdfEditSession session;
    QVERIFY2(session.open(testData(QStringLiteral("sample-page-tree.pdf")), {}, &error),
             qPrintable(error));
    const QSizeF wide = session.pageSize(0, &error);
    const QSizeF narrow = session.pageSize(2, &error);
    QVERIFY(wide.width() > 250 && narrow.width() < 250);

    QVERIFY(!session.cropPages({0, 2}, 250, 0, 0, 0, &error));
    QVERIFY(error.contains(QStringLiteral("3")));
    QCOMPARE(session.pageSize(0, &error), wide);
    QCOMPARE(session.pageSize(2, &error), narrow);
    QVERIFY(!session.canUndo());
    QVERIFY(!session.deletePages({0, 1, 2}, &error));
    QCOMPARE(session.pageCount(), 3);
    QVERIFY(!session.rotatePages({0, 3}, 90, &error));
    QCOMPARE(session.pageRotation(0, &error), 0);

    QVERIFY2(session.rotatePages({2, 0, 0}, 90, &error), qPrintable(error));
    QCOMPARE(session.pageRotation(0, &error), 90);
    QCOMPARE(session.pageRotation(2, &error), 180);
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageRotation(0, &error), 0);
    QCOMPARE(session.pageRotation(2, &error), 90);

    QVERIFY2(session.cropPages({0, 2}, 12, 10, 8, 14, &error), qPrintable(error));
    QCOMPARE(session.pageSize(0, &error), wide - QSizeF(20, 24));
    QCOMPARE(session.pageSize(2, &error), narrow - QSizeF(20, 24));
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageSize(0, &error), wide);
    QCOMPARE(session.pageSize(2, &error), narrow);

    QVERIFY2(session.deletePages({0, 2}, &error), qPrintable(error));
    QCOMPARE(session.pageCount(), 1);
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageCount(), 3);
    QVERIFY(!session.canUndo());
}

void PdfEdit::movePageKeepsInheritedGeometryAndResources()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString error;
    Reader::PdfEditSession session;
    QVERIFY2(session.open(testData(QStringLiteral("sample-page-tree.pdf")), {}, &error),
             qPrintable(error));
    const QImage original = session.preview(0, {600, 900}, &error);
    QVERIFY2(!original.isNull(), qPrintable(error));
    const QSizeF size = session.pageSize(0, &error);
    QCOMPARE(size, QSizeF(400, 600));
    QVERIFY2(session.movePage(0, 2, &error), qPrintable(error));
    const QString path = dir.filePath(QStringLiteral("moved.pdf"));
    QVERIFY2(session.saveCopy(path, &error), qPrintable(error));
    Reader::PdfEditSession moved;
    QVERIFY2(moved.open(path, {}, &error), qPrintable(error));
    QCOMPARE(moved.pageSize(2, &error), size);
    QCOMPARE(moved.pageRotation(2, &error), 0);
    QCOMPARE(moved.preview(2, {600, 900}, &error), original);
}

void PdfEdit::linksFollowExtractedAndMergedPages()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString error;
    const QString source = testData(QStringLiteral("sample-page-tree.pdf"));
    const QString prefix = testData(QStringLiteral("sample.pdf"));
    Reader::PdfEditSession session;
    QVERIFY2(session.open(source, {}, &error), qPrintable(error));

    const auto checkLinks = [](const QString& path, int page, int jumpPage) {
        QPdfDocument pdf;
        QCOMPARE(pdf.load(path), QPdfDocument::Error::None);
        QPdfLinkModel links;
        links.setDocument(&pdf);
        links.setPage(page);
        QCOMPARE(links.rowCount({}), jumpPage < 0 ? 1 : 2);
        bool hasUrl = false;
        bool hasJump = false;
        for (int row = 0; row < links.rowCount({}); ++row) {
            const QModelIndex index = links.index(row, 0);
            const QUrl url = index.data(int(QPdfLinkModel::Role::Url)).toUrl();
            if (!url.isEmpty()) {
                QCOMPARE(url, QUrl(QStringLiteral("https://example.org/chapter/figure.html")));
                hasUrl = true;
            } else {
                QCOMPARE(index.data(int(QPdfLinkModel::Role::Page)).toInt(), jumpPage);
                QVERIFY(closeTo(index.data(int(QPdfLinkModel::Role::Zoom)).toReal(), 1.25, 0.01));
                hasJump = true;
            }
        }
        QVERIFY(hasUrl);
        QCOMPARE(hasJump, jumpPage >= 0);
    };

    const QString single = dir.filePath(QStringLiteral("single.pdf"));
    QVERIFY2(session.extractPages({0}, single, &error), qPrintable(error));
    checkLinks(single, 0, -1);
    const QString reordered = dir.filePath(QStringLiteral("reordered.pdf"));
    QVERIFY2(session.extractPages({1, 0}, reordered, &error), qPrintable(error));
    checkLinks(reordered, 1, 0);
    const QString merged = dir.filePath(QStringLiteral("merged.pdf"));
    QVERIFY2(Reader::PdfEditSession::mergePdfs({{prefix, {}}, {source, {}}}, merged, &error),
             qPrintable(error));
    checkLinks(merged, 2, 3);

    Reader::PdfEditSession insert;
    QVERIFY2(insert.open(prefix, {}, &error), qPrintable(error));
    QVERIFY2(insert.insertPdf(source, {}, 1, &error), qPrintable(error));
    const QString inserted = dir.filePath(QStringLiteral("inserted.pdf"));
    QVERIFY2(insert.saveCopy(inserted, &error), qPrintable(error));
    checkLinks(inserted, 1, 2);
}

void PdfEdit::movedSelectionAndBlankPageRoundtrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString error;
    Reader::PdfEditSession session;
    QVERIFY2(session.open(testData(QStringLiteral("sample-page-tree.pdf")), {}, &error),
             qPrintable(error));
    const QSizeF rotated = session.pageSize(2, &error);
    QVERIFY2(session.movePages({1, 2}, 0, &error), qPrintable(error));
    QCOMPARE(session.pageSize(1, &error), rotated);
    QCOMPARE(session.pageRotation(1, &error), 90);
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageSize(2, &error), rotated);
    QVERIFY(!session.canUndo());
    QVERIFY2(session.insertBlankPage(1, QSizeF(222, 444), &error), qPrintable(error));
    const QString output = dir.filePath(QStringLiteral("blank-inserted.pdf"));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));
    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    QCOMPARE(reopened.pageCount(), 4);
    QCOMPARE(reopened.pageSize(1, &error), QSizeF(222, 444));
    QCOMPARE(reopened.pageRotation(1, &error), 0);
    const QImage blank = reopened.preview(1, {240, 460}, &error);
    QVERIFY(!blank.isNull());
    QCOMPARE(blank.pixelColor(blank.rect().center()), QColor(Qt::white));
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.pageCount(), 3);
}

void PdfEdit::insertedPageImageKeepsRotationAndNativeContent()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString error;
    Reader::PdfEditSession session;
    QVERIFY2(session.open(testData(QStringLiteral("sample-navigation.pdf")), {}, &error),
             qPrintable(error));
    QVERIFY2(session.cropPage(1, 10, 9, 17, 13, &error), qPrintable(error));
    const QString seedPath = dir.filePath(QStringLiteral("crop.pdf"));
    QVERIFY2(session.saveCopy(seedPath, &error), qPrintable(error));
    const QSize bounds(700, 1150);
    const QImage before = session.preview(1, bounds, &error);
    const QImage neighboring = session.preview(0, bounds, &error);
    QVERIFY(!before.isNull());
    QVERIFY(!neighboring.isNull());
    QImage logo(80, 60, QImage::Format_ARGB32);
    logo.fill(Qt::transparent);
    for (int y = 1; y < 21; ++y) {
        for (int x = 1; x < 28; ++x)
            logo.setPixelColor(x, y, QColor(20, 180, 36));
    }
    QVERIFY2(session.addPageImage(1, QRectF(40, 45, 100, 75), logo, &error), qPrintable(error));
    const QString output = dir.filePath(QStringLiteral("image.pdf"));
    QVERIFY2(session.saveCopy(output, &error), qPrintable(error));
    Reader::PdfEditSession reopened;
    QVERIFY2(reopened.open(output, {}, &error), qPrintable(error));
    QCOMPARE(reopened.annotationCount(1, &error), 0);
    QCOMPARE(reopened.pageRotation(1, &error), 90);
    QCOMPARE(reopened.preview(0, bounds, &error), neighboring);
    const QImage after = reopened.preview(1, bounds, &error);
    QCOMPARE(after.size(), before.size());
    const QSizeF page = reopened.pageSize(1, &error);
    const QTransform mapped = QTransform::fromScale(after.width() / page.width(),
                                                    after.height() / page.height());
    const QColor ink = after.pixelColor(mapped.map(QPointF(52, 55)).toPoint());
    QVERIFY2(ink.green() > 140 && ink.red() < 50, qPrintable(ink.name()));
    const QPoint transparent = mapped.map(QPointF(125, 100)).toPoint();
    QCOMPARE(after.pixelColor(transparent), before.pixelColor(transparent));

    QPdfDocument original;
    QPdfDocument edited;
    QCOMPARE(original.load(seedPath), QPdfDocument::Error::None);
    QCOMPARE(edited.load(output), QPdfDocument::Error::None);
    const QString text = original.getAllText(1).text();
    QVERIFY(!text.isEmpty());
    QCOMPARE(edited.getAllText(1).text(), text);
    QVERIFY2(session.undo(&error), qPrintable(error));
    QCOMPARE(session.preview(1, bounds, &error), before);
}

QTEST_MAIN(PdfEdit)
#include "pdf_edit_tests.moc"
