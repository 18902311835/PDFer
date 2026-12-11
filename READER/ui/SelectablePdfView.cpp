#include "SelectablePdfView.h"

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfSearchModel>
#include <QScreen>
#include <QScrollBar>
#include <QSet>
#include <algorithm>
#include <cmath>

SelectablePdfView::SelectablePdfView(QWidget* parent)
    : QPdfView(parent),
      m_dpiScale(QGuiApplication::primaryScreen()->logicalDotsPerInch() / 72.0)
{
    setFocusPolicy(Qt::StrongFocus);
    const auto invalidate = [this]() { invalidatePageLayout(); };
    connect(this, &QPdfView::zoomModeChanged, this, invalidate);
    connect(this, &QPdfView::zoomFactorChanged, this, invalidate);
    connect(this, &QPdfView::pageSpacingChanged, this, invalidate);
    connect(this, &QPdfView::documentMarginsChanged, this, invalidate);
    connect(this, &QPdfView::pageModeChanged, this, invalidate);
    connect(pageNavigator(), &QPdfPageNavigator::currentPageChanged, this, [this]() {
        if (pageMode() == PageMode::SinglePage)
            invalidatePageLayout();
    });
    connect(this, &QPdfView::documentChanged, this, [this](QPdfDocument* document) {
        disconnect(m_documentStatus);
        resetPageRenderer(document);
        m_drawingPage = -1;
        m_drawingPoints.clear();
        clearSelection();
        showAnnotation(-1, {});
        invalidatePageLayout();
        if (document) {
            m_documentStatus = connect(document, &QPdfDocument::statusChanged, this,
                [this, document](QPdfDocument::Status status) {
                    resetPageRenderer(document);
                    if (status != QPdfDocument::Status::Ready)
                        clearSelection();
                    invalidatePageLayout();
                    viewport()->update();
                });
        }
    });

    m_autoScroll.setInterval(24);
    connect(&m_autoScroll, &QTimer::timeout, this, &SelectablePdfView::updateAutoScroll);
}

SelectablePdfView::~SelectablePdfView()
{
    resetPageRenderer(nullptr);
}

void SelectablePdfView::resetPageRenderer(QPdfDocument* document)
{
    // A renderer can return a queued request ID for the same page and size
    // across setDocument(). Give each ready document its own render queue.
    if (m_renderer) {
        m_renderer->setRenderMode(QPdfPageRenderer::RenderMode::SingleThreaded);
        m_renderer.reset();
    }
    m_pendingRenders.clear();
    m_renderedTiles.clear();
    if (!document || document->status() != QPdfDocument::Status::Ready)
        return;

    m_renderer = std::make_unique<QPdfPageRenderer>();
    m_renderer->setRenderMode(QPdfPageRenderer::RenderMode::MultiThreaded);
    m_renderer->setDocument(document);
    connect(m_renderer.get(), &QPdfPageRenderer::pageRendered, this,
            [this](int, QSize, const QImage& image, QPdfDocumentRenderOptions, quint64 id) {
                const auto pending = m_pendingRenders.find(id);
                if (pending == m_pendingRenders.end())
                    return;
                auto tile = std::make_unique<QImage>(image.scaled(pending->tile.size(),
                    Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
                const qsizetype bytes = qMax<qsizetype>(1, tile->sizeInBytes());
                m_renderedTiles.insert(pending.value(), tile.release(), bytes);
                m_pendingRenders.erase(pending);
                viewport()->update();
            });
}

void SelectablePdfView::beginPlacement()
{
    clearSelection();
    finishPlacement();
    m_placing = true;
    viewport()->setCursor(Qt::CrossCursor);
    setFocus(Qt::OtherFocusReason);
}

void SelectablePdfView::cancelPlacement()
{
    if (m_placing) {
        finishPlacement();
        emit placementCanceled();
    }
}

void SelectablePdfView::beginTextMarkup()
{
    cancelPlacement();
    m_markingText = true;
    viewport()->setCursor(Qt::IBeamCursor);
    setFocus(Qt::OtherFocusReason);
}

void SelectablePdfView::endTextMarkup()
{
    if (m_markingText) {
        m_markingText = false;
        viewport()->unsetCursor();
    }
}

void SelectablePdfView::beginDrawing(Drawing mode, const QColor& color, qreal width)
{
    beginPlacement();
    m_drawing = mode;
    m_drawingColor = color;
    m_drawingWidth = width;
}

void SelectablePdfView::setInkStyle(const QColor& color, qreal width)
{
    if (m_drawing == Drawing::Ink) {
        m_drawingColor = color;
        m_drawingWidth = width;
        viewport()->update();
    }
}

void SelectablePdfView::showAnnotation(int page, const QRectF& bounds)
{
    cancelAnnotationDrag();
    m_selectedAnnotations.clear();
    m_annotationPage = page;
    m_annotationBounds = bounds;
    viewport()->update();
}

void SelectablePdfView::showAnnotationSelection(int page, QList<QRectF> bounds)
{
    QRectF group;
    for (const auto& rect : std::as_const(bounds))
        group = group.united(rect);
    showAnnotation(group.isEmpty() ? -1 : page, group);
    m_selectedAnnotations = std::move(bounds);
}

void SelectablePdfView::setAnnotationMoveMode(bool enabled)
{
    if (m_annotationMoveMode == enabled)
        return;
    cancelAnnotationDrag();
    clearSelection();
    m_annotationMoveMode = enabled;
    if (enabled) {
        viewport()->setCursor(Qt::ArrowCursor);
        setFocus(Qt::OtherFocusReason);
    } else {
        viewport()->unsetCursor();
    }
}

void SelectablePdfView::updateAnnotationDrag(QPointF position)
{
    if (!m_annotationDrag)
        return;
    preparePageLayout();
    auto& drag = *m_annotationDrag;
    bool invertible;
    const QTransform inverse = pageTransform(drag.page).inverted(&invertible);
    if (!invertible) {
        cancelAnnotationDrag();
        return;
    }
    if (!drag.started && (position - drag.viewportPress).manhattanLength() < 3)
        return;
    drag.started = true;
    const QPointF delta = inverse.map(position) - drag.pagePress;
    const QSizeF size = m_pagePoints.at(drag.page - m_firstPage);
    const QRectF pageRect(QPointF(), size);
    const QRectF source = drag.moving ? m_annotationBounds : QRectF(drag.pagePress, QSizeF(0, 0));
    const QRectF allowed = drag.moving ? pageRect.united(source) : pageRect;
    drag.delta = QPointF(qBound(allowed.left() - source.left(), delta.x(),
                               allowed.right() - source.right()),
                         qBound(allowed.top() - source.top(), delta.y(),
                               allowed.bottom() - source.bottom()));
    viewport()->setCursor(drag.moving ? Qt::ClosedHandCursor : Qt::CrossCursor);
    viewport()->update();
}

void SelectablePdfView::cancelAnnotationDrag()
{
    if (!m_annotationDrag)
        return;
    m_annotationDrag.reset();
    viewport()->setCursor(Qt::ArrowCursor);
    viewport()->update();
}

void SelectablePdfView::finishPlacement()
{
    m_placing = false;
    m_drawing.reset();
    m_drawingPage = -1;
    m_drawingPoints.clear();
    viewport()->unsetCursor();
    viewport()->update();
}

void SelectablePdfView::extendDrawing(QPointF position)
{
    const int index = m_drawingPage - m_firstPage;
    if (index < 0 || index >= m_pagePoints.size() || m_drawingPoints.isEmpty())
        return;
    const QSizeF size = m_pagePoints.at(index);
    const QPointF point = pageTransform(m_drawingPage).inverted().map(position);
    const QPointF bounded(qBound(0.0, point.x(), size.width()),
                          qBound(0.0, point.y(), size.height()));
    if (m_drawing != Drawing::Ink) {
        m_drawingPoints.last() = bounded;
    } else if ((bounded - m_drawingPoints.last()).manhattanLength() >= 0.5) {
        // Thin the existing samples uniformly if a very long stroke fills the list.
        constexpr qsizetype maxSamples = 20'000;
        if (m_drawingPoints.size() == maxSamples) {
            for (qsizetype i = 1; i < maxSamples / 2; ++i)
                m_drawingPoints[i] = m_drawingPoints.at(i * 2);
            m_drawingPoints.resize(maxSamples / 2);
        }
        m_drawingPoints.append(bounded);
    }
    viewport()->update();
}

QString SelectablePdfView::selectedText() const
{
    return m_selection ? m_selection->text() : QString();
}

QList<QPolygonF> SelectablePdfView::selectionBounds() const
{
    if (!m_selection)
        return {};
    return m_selection->bounds();
}

void SelectablePdfView::clearSelection()
{
    m_autoScroll.stop();
    m_dragging = false;
    m_selectionPending = false;
    m_anchorPage = -1;
    const bool hadSelection = !selectedText().isEmpty();
    m_selection.reset();
    m_selectionPage = -1;
    if (hadSelection) {
        viewport()->update();
        emit selectionChanged(false);
    }
}

void SelectablePdfView::invalidatePageLayout()
{
    m_layoutDirty = true;
    if (m_selectionPage >= 0)
        viewport()->update();
}

void SelectablePdfView::preparePageLayout()
{
    if (!m_layoutDirty && m_layoutViewport == viewport()->size())
        return;
    m_layoutDirty = false;
    m_layoutViewport = viewport()->size();
    m_pageRects.clear();
    m_pagePoints.clear();
    if (!document() || document()->status() != QPdfDocument::Status::Ready)
        return;

    const int pageCount = document()->pageCount();
    const bool single = pageMode() == PageMode::SinglePage;
    m_firstPage = single ? pageNavigator()->currentPage() : 0;
    if (m_firstPage < 0 || m_firstPage >= pageCount)
        return;
    const int endPage = single ? m_firstPage + 1 : pageCount;
    const QMargins margins = documentMargins();
    const int availableWidth = qMax(1, m_layoutViewport.width() - margins.left() - margins.right());
    const QSize available(availableWidth, qMax(1, m_layoutViewport.height() - pageSpacing()));
    m_pageRects.reserve(endPage - m_firstPage);
    m_pagePoints.reserve(endPage - m_firstPage);

    int widest = 0;
    int top = margins.top();
    for (int page = m_firstPage; page < endPage; ++page) {
        const QSizeF points = document()->pagePointSize(page);
        m_pagePoints.append(points);
        QSize pixels(0, 0);
        if (!points.isEmpty()) {
            const QSize actual = (points * m_dpiScale).toSize();
            switch (zoomMode()) {
            case ZoomMode::Custom:
                pixels = (points * m_dpiScale * zoomFactor()).toSize();
                break;
            case ZoomMode::FitToWidth:
                if (actual.width() > 0)
                    pixels = actual * (qreal(availableWidth) / actual.width());
                break;
            case ZoomMode::FitInView:
                pixels = actual.scaled(available, Qt::KeepAspectRatio);
                break;
            }
        }
        m_pageRects.append(QRect(QPoint(0, top), pixels));
        widest = qMax(widest, pixels.width());
        top += pixels.height() + pageSpacing();
    }

    const int width = qMax(m_layoutViewport.width(), widest + margins.left() + margins.right());
    for (QRect& rect : m_pageRects)
        rect.moveLeft((width - rect.width()) / 2);
}

QTransform SelectablePdfView::pageTransform(int page) const
{
    const int index = page - m_firstPage;
    if (index < 0 || index >= m_pageRects.size() || m_pageRects.at(index).isEmpty())
        return QTransform::fromScale(0, 0);
    const QRect rect = m_pageRects.at(index);
    const QSizeF points = m_pagePoints.at(index);
    QTransform transform;
    transform.translate(rect.x() - horizontalScrollBar()->value(),
                        rect.y() - verticalScrollBar()->value());
    transform.scale(rect.width() / points.width(), rect.height() / points.height());
    return transform;
}

int SelectablePdfView::pageAt(QPointF viewportPoint)
{
    preparePageLayout();
    const QPointF documentPoint = viewportPoint
        + QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
    const auto page = std::upper_bound(m_pageRects.cbegin(), m_pageRects.cend(), documentPoint.y(),
                                      [](qreal y, const QRect& rect) { return y < rect.top(); });
    if (page == m_pageRects.cbegin())
        return -1;
    const auto candidate = std::prev(page);
    return QRectF(*candidate).contains(documentPoint)
        ? m_firstPage + static_cast<int>(candidate - m_pageRects.cbegin())
        : -1;
}

qsizetype SelectablePdfView::paintPageImage(QPainter& painter, int page, const QRect& target,
                                          const QRect& visible)
{
    constexpr int tileSize = 768;
    constexpr int sampleScale = 2;
    const QSize pagePixels = (target.size() * viewport()->devicePixelRatioF())
                                 .expandedTo(QSize(1, 1));
    QSize scaledPage = pagePixels * sampleScale;
#if QT_VERSION < QT_VERSION_CHECK(6, 11, 0)
    // The PDFium in Qt 6.8–6.10 truncates the page's point size before applying
    // the clip matrix. Restore the scale so tiles align with the page overlays.
    const QSizeF points = m_pagePoints.at(page - m_firstPage);
    const auto correctScale = [](int pixels, qreal points) {
        return points >= 1 ? qRound(pixels * points / std::floor(points)) : pixels;
    };
    scaledPage = QSize(correctScale(scaledPage.width(), points.width()),
                       correctScale(scaledPage.height(), points.height()));
#endif
    const QRect pageRect(QPoint(), pagePixels);
    QTransform toPixels;
    toPixels.scale(qreal(pagePixels.width()) / target.width(),
                   qreal(pagePixels.height()) / target.height());
    const QTransform toViewport = toPixels.inverted();
    const QRect clip = toPixels.mapRect(QRectF(target.intersected(visible)
                                                   .translated(-target.topLeft())))
                           .toAlignedRect().intersected(pageRect);
    qsizetype visibleBytes = 0;
    for (int y = clip.y() / tileSize * tileSize; y <= clip.bottom(); y += tileSize) {
        for (int x = clip.x() / tileSize * tileSize; x <= clip.right(); x += tileSize) {
            const QRect tile = pageRect.intersected(QRect(x, y, tileSize, tileSize));
            visibleBytes += qsizetype(tile.width()) * tile.height() * 4;
            const RenderKey key{page, pagePixels, tile};
            if (const QImage* image = m_renderedTiles.object(key)) {
                painter.drawImage(toViewport.mapRect(QRectF(tile)).translated(target.topLeft()),
                                  *image);
                continue;
            }
            if (!m_renderer || m_pendingRenders.size() >= 2
                || std::find(m_pendingRenders.cbegin(), m_pendingRenders.cend(), key)
                       != m_pendingRenders.cend()) {
                continue;
            }
            QPdfDocumentRenderOptions options;
            options.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
            if (tile != pageRect) {
                options.setScaledSize(scaledPage);
                // Qt PDF computes the span as right - left and bottom - top.
                // Supply the exclusive bounds to give adjacent tiles the same scale.
                options.setScaledClipRect(QRect(tile.topLeft() * sampleScale,
                                               tile.size() * sampleScale + QSize(1, 1)));
            }
            m_pendingRenders.insert(m_renderer->requestPage(page, tile.size() * sampleScale,
                                                            options), key);
        }
    }
    return visibleBytes;
}

void SelectablePdfView::paintEvent(QPaintEvent* event)
{
    preparePageLayout();
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.fillRect(event->rect(), palette().brush(QPalette::Dark));
    const QPoint scroll(horizontalScrollBar()->value(), verticalScrollBar()->value());
    const QRect visible = viewport()->rect().translated(scroll);
    qsizetype visibleBytes = 0;
    const auto first = std::lower_bound(m_pageRects.cbegin(), m_pageRects.cend(), visible.top(),
                                       [](const QRect& rect, int top) { return rect.bottom() < top; });
    for (auto it = first; it != m_pageRects.cend() && it->top() <= visible.bottom(); ++it) {
        if (!it->intersects(visible))
            continue;
        const int page = m_firstPage + int(it - m_pageRects.cbegin());
        const QRect target = it->translated(-scroll);
        painter.fillRect(target, Qt::white);
        visibleBytes += paintPageImage(painter, page, target, viewport()->rect());

        const QTransform transform = pageTransform(page);
        if (auto* search = searchModel()) {
            QColor match = palette().color(QPalette::Highlight);
            match.setAlpha(90);
            for (const QPdfLink& link : search->resultsOnPage(page)) {
                for (const QRectF& rect : link.rectangles())
                    painter.fillRect(transform.mapRect(rect), match);
            }
            const int current = currentSearchResultIndex();
            if (current >= 0 && current < search->rowCount({})) {
                const QPdfLink link = search->resultAtIndex(current);
                if (link.page() == page) {
                    painter.setPen(QPen(palette().color(QPalette::Highlight), 2));
                    painter.setBrush(Qt::NoBrush);
                    for (const QRectF& rect : link.rectangles())
                        painter.drawRect(transform.mapRect(rect));
                }
            }
        }
        if (m_selection && m_selectionPage == page) {
            painter.setPen(Qt::NoPen);
            QColor color = palette().color(QPalette::Highlight);
            color.setAlpha(112);
            painter.setBrush(color);
            for (const QPolygonF& bounds : m_selection->bounds())
                painter.drawPolygon(transform.map(bounds));
        }
        if (page == m_annotationPage && !m_annotationBounds.isEmpty()) {
            painter.save();
            painter.setClipRect(target);
            QColor highlight = palette().color(QPalette::Highlight);
            painter.setBrush(Qt::NoBrush);
            const QPointF delta = m_annotationDrag && m_annotationDrag->moving
                ? m_annotationDrag->delta : QPointF();
            if (m_selectedAnnotations.size() > 1) {
                QColor memberColor = highlight;
                memberColor.setAlpha(140);
                painter.setPen(QPen(memberColor, 1));
                for (const auto& rect : std::as_const(m_selectedAnnotations))
                    painter.drawRect(transform.mapRect(rect.translated(delta)));
            }
            painter.setPen(QPen(highlight, 2, Qt::DashLine));
            const QRectF bounds = m_annotationBounds.translated(delta);
            painter.drawRect(transform.mapRect(bounds).adjusted(-3, -3, 3, 3));
            painter.restore();
        }
        if (m_annotationDrag && !m_annotationDrag->moving && m_annotationDrag->started
            && page == m_annotationDrag->page) {
            painter.save();
            painter.setClipRect(target);
            QColor color = palette().color(QPalette::Highlight);
            painter.setPen(QPen(color, 1, Qt::DashLine));
            color.setAlpha(45);
            painter.setBrush(color);
            const QPointF start = m_annotationDrag->pagePress;
            painter.drawRect(transform.mapRect(QRectF(start, start + m_annotationDrag->delta)
                                                   .normalized()));
            painter.restore();
        }
        if (m_drawing && page == m_drawingPage && !m_drawingPoints.isEmpty()) {
            painter.save();
            painter.setClipRect(target);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setWorldTransform(transform);
            painter.setPen(QPen(m_drawingColor, m_drawingWidth,
                                Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            switch (*m_drawing) {
            case Drawing::Rectangle: painter.drawRect(m_drawingPoints.boundingRect()); break;
            case Drawing::Ellipse: painter.drawEllipse(m_drawingPoints.boundingRect()); break;
            case Drawing::Ink:
                if (m_drawingPoints.size() == 1) {
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(m_drawingColor);
                    painter.drawEllipse(m_drawingPoints.first(), m_drawingWidth / 2,
                                        m_drawingWidth / 2);
                } else {
                    painter.drawPolyline(m_drawingPoints);
                }
                break;
            }
            painter.restore();
        }
    }
    // Keep the full visible tile set even on large high-DPI displays. Extra
    // space lets recently visible tiles be reused during short scrolls.
    m_renderedTiles.setMaxCost(qMax(pageCacheBytes, visibleBytes + pageCacheBytes / 4));
}

void SelectablePdfView::resizeEvent(QResizeEvent* event)
{
    invalidatePageLayout();
    QPdfView::resizeEvent(event);
}

void SelectablePdfView::scrollContentsBy(int dx, int dy)
{
    QPdfView::scrollContentsBy(dx, dy);
    if (m_dragging)
        m_selectionPending = true;
    if (m_selectionPage >= 0)
        viewport()->update();
}

void SelectablePdfView::mousePressEvent(QMouseEvent* event)
{
    if (m_annotationMoveMode && event->button() == Qt::LeftButton) {
        setFocus(Qt::MouseFocusReason);
        cancelAnnotationDrag();
        const int page = pageAt(event->position());
        const QTransform inverse = pageTransform(page).inverted();
        const QPointF point = inverse.map(event->position());
        // Convert a small screen-space margin to page points for thin strokes and dots.
        const QSizeF margin(4 * inverse.m11(), 4 * inverse.m22());
        const bool insideSelection = page == m_annotationPage && !m_selectedAnnotations.isEmpty()
            && m_annotationBounds.adjusted(-margin.width(), -margin.height(),
                                           margin.width(), margin.height()).contains(point);
        if (!insideSelection)
            emit annotationMovePressed(page, point, margin);
        if (page >= 0) {
            const bool moving = page == m_annotationPage && !m_selectedAnnotations.isEmpty();
            m_annotationDrag = AnnotationDrag{page, event->position(), point, {}, moving};
        }
        event->accept();
        return;
    }
    if (m_placing && event->button() == Qt::LeftButton) {
        setFocus(Qt::MouseFocusReason);
        if (m_drawing) {
            m_drawingPage = pageAt(event->position());
            if (m_drawingPage >= 0) {
                const QPointF point = pageTransform(m_drawingPage).inverted().map(event->position());
                m_drawingPoints = m_drawing == Drawing::Ink ? QPolygonF{point}
                                                           : QPolygonF{point, point};
                viewport()->update();
            }
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        setFocus(Qt::MouseFocusReason);
        clearSelection();
        m_pressPosition = event->position();
        m_anchorPage = pageAt(m_pressPosition);
        if (m_anchorPage >= 0)
            m_anchor = pageTransform(m_anchorPage).inverted().map(m_pressPosition);
    }
    QPdfView::mousePressEvent(event);
}

void SelectablePdfView::mouseMoveEvent(QMouseEvent* event)
{
    if (m_annotationMoveMode && (event->buttons() & Qt::LeftButton)) {
        updateAnnotationDrag(event->position());
        event->accept();
        return;
    }
    if (m_placing) {
        if (m_drawingPage >= 0 && (event->buttons() & Qt::LeftButton))
            extendDrawing(event->position());
        event->accept();
        return;
    }
    if (!(event->buttons() & Qt::LeftButton) || m_anchorPage < 0) {
        QPdfView::mouseMoveEvent(event);
        return;
    }
    m_pointer = event->position();
    if (!m_dragging && (m_pointer - m_pressPosition).manhattanLength() < 3) {
        return;
    }
    m_dragging = true;
    setCursor(Qt::IBeamCursor);
    if (!m_autoScroll.isActive()) {
        m_autoScroll.start();
        updateSelection(m_pointer);
    } else {
        m_selectionPending = true;
    }
    event->accept();
}

void SelectablePdfView::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    if (m_annotationMoveMode) {
        updateAnnotationDrag(event->position());
        const auto drag = m_annotationDrag;
        cancelAnnotationDrag();
        event->accept();
        if (drag && drag->started && !drag->delta.isNull()) {
            if (drag->moving) {
                emit annotationMoveFinished(drag->page, drag->delta);
            } else {
                const QRectF area(drag->pagePress, drag->pagePress + drag->delta);
                emit annotationAreaSelected(drag->page, area.normalized());
            }
        }
        return;
    }
    if (m_placing) {
        event->accept();
        if (m_drawing) {
            if (m_drawingPage < 0)
                return;
            extendDrawing(event->position());
            const int page = m_drawingPage;
            const Drawing mode = *m_drawing;
            const QPolygonF points = m_drawingPoints;
            const QColor color = m_drawingColor;
            const qreal width = m_drawingWidth;
            const QRectF bounds = points.boundingRect();
            const bool boxValid = bounds.width() >= 2 && bounds.height() >= 2;
            if (mode != Drawing::Ink && boxValid) {
                finishPlacement();
            } else {
                m_drawingPage = -1;
                m_drawingPoints.clear();
                viewport()->update();
            }
            if (mode == Drawing::Ink || boxValid)
                emit drawingFinished(page, mode, points, color, width);
            return;
        }
        const int page = pageAt(event->position());
        if (page >= 0) {
            const QPointF point = pageTransform(page).inverted().map(event->position());
            finishPlacement();
            emit placementChosen(page, point);
        }
        return;
    }
    const int clickPage = m_dragging ? -1 : pageAt(event->position());
    const bool clicked = clickPage >= 0 && clickPage == m_anchorPage
        && (event->position() - m_pressPosition).manhattanLength() < 3;
    const QPointF point = clicked ? pageTransform(clickPage).inverted().map(event->position())
                                  : QPointF();
    const bool wasDragging = m_dragging;
    if (wasDragging)
        updateSelection(event->position(), true);
    m_autoScroll.stop();
    m_dragging = false;
    m_selectionPending = false;
    m_anchorPage = -1;
    if (wasDragging)
        setCursor(Qt::ArrowCursor);
    else
        QPdfView::mouseReleaseEvent(event);
    if (clicked)
        emit pageClicked(clickPage, point);
    if (wasDragging && m_markingText && m_selection)
        emit textMarkupSelected();
}

void SelectablePdfView::keyPressEvent(QKeyEvent* event)
{
    if (m_annotationMoveMode && event->key() == Qt::Key_Escape) {
        if (m_annotationDrag)
            cancelAnnotationDrag();
        else
            emit annotationMoveModeCanceled();
        event->accept();
        return;
    }
    if (m_placing && event->key() == Qt::Key_Escape) {
        cancelPlacement();
        event->accept();
        return;
    }
    if (m_markingText && event->key() == Qt::Key_Escape) {
        endTextMarkup();
        clearSelection();
        emit textMarkupCanceled();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && m_selectionPage >= 0) {
        clearSelection();
        event->accept();
        return;
    }
    QPdfView::keyPressEvent(event);
}

void SelectablePdfView::updateSelection(QPointF viewportPoint, bool final)
{
    if (m_anchorPage < 0 || pageAt(viewportPoint) != m_anchorPage)
        return;
    const QPointF end = pageTransform(m_anchorPage).inverted().map(viewportPoint);
    QPdfSelection selection = document()->getSelection(m_anchorPage, m_anchor, end);
    // Qt computes the final character boundary from the second argument,
    // including when selecting in reverse. Compare both directions.
    const auto reversed = document()->getSelection(m_anchorPage, end, m_anchor);
    if (reversed.text().size() > selection.text().size())
        selection = reversed;
    if (final && selection.text().isEmpty()) {
        if (const auto glyph = selectSingleGlyph(end))
            selection = *glyph;
    }
    if (selection.text().isEmpty() || selection.bounds().isEmpty()) {
        // Keep the last candidate when the pointer leaves the text line.
        return;
    }

    const bool hadSelection = !selectedText().isEmpty();
    m_selection = selection;
    m_selectionPage = m_anchorPage;
    viewport()->update();
    if (!hadSelection)
        emit selectionChanged(true);
}

std::optional<QPdfSelection> SelectablePdfView::selectSingleGlyph(QPointF end) const
{
    const QPointF delta = end - m_anchor;
    const qreal length = std::hypot(delta.x(), delta.y());
    if (length <= 0 || length > 56)
        return {};
    const QPointF middle = (m_anchor + end) / 2;
    const auto pageText = document()->getAllText(m_anchorPage);
    if (!pageText.boundingRectangle().normalized().contains(middle))
        return {};
    if (pageText.endIndex() - pageText.startIndex() == 1)
        return pageText;

    // Qt returns an empty range for two positions in the same glyph. Probe
    // nearby positions, then verify the actual glyph bounds before accepting.
    const QPointF direction = delta / length;
    QSet<int> checked;
    for (const qreal displacement : {10.0, -10.0, 22.0, -22.0, 42.0, -42.0}) {
        const auto span = document()->getSelection(m_anchorPage, m_anchor,
                                                    middle + direction * displacement);
        if (span.text().isEmpty())
            continue;
        for (const int index : {span.startIndex(), span.endIndex() - 1, span.endIndex()}) {
            if (index < pageText.startIndex() || index >= pageText.endIndex() ||
                checked.contains(index))
                continue;
            checked.insert(index);
            const auto glyph = document()->getSelectionAtIndex(m_anchorPage, index, 1);
            if (glyph.boundingRectangle().normalized().contains(middle))
                return glyph;
        }
    }
    return {};
}

void SelectablePdfView::updateAutoScroll()
{
    preparePageLayout();
    const int index = m_anchorPage - m_firstPage;
    if (index < 0 || index >= m_pageRects.size())
        return;
    // Do not scroll into the next page while extending a single-page selection.
    auto* bar = verticalScrollBar();
    const QRect page = m_pageRects.at(index);
    constexpr int edge = 16;
    constexpr int step = 14;
    if (m_pointer.y() < edge && bar->value() > page.top())
        bar->setValue(qMax(page.top(), bar->value() - step));
    const int last = page.bottom() + 1 - viewport()->height();
    if (m_pointer.y() > viewport()->height() - edge && bar->value() < last)
        bar->setValue(qMin(last, bar->value() + step));
    if (m_selectionPending) {
        m_selectionPending = false;
        updateSelection(m_pointer);
    }
}
