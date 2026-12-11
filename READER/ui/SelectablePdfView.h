#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QPdfPageRenderer>
#include <QPdfSelection>
#include <QPdfView>
#include <QPolygonF>
#include <QTimer>
#include <QVector>
#include <memory>
#include <optional>

class SelectablePdfView : public QPdfView
{
    Q_OBJECT

public:
    explicit SelectablePdfView(QWidget* parent = nullptr);
    ~SelectablePdfView() override;
    QString selectedText() const;
    void clearSelection();

    // 选区所在页与页面坐标系下的选区多边形（左上原点、Y 向下）。
    int selectionPage() const { return m_selectionPage; }
    QList<QPolygonF> selectionBounds() const;
    enum class Drawing { Rectangle, Ellipse, Ink };
    void beginPlacement();
    void cancelPlacement();
    void beginTextMarkup();
    void endTextMarkup();
    void beginDrawing(Drawing mode, const QColor& color, qreal width = 2.0);
    void setInkStyle(const QColor& color, qreal width);
    void showAnnotation(int page, const QRectF& bounds);
    void showAnnotationSelection(int page, QList<QRectF> bounds);
    void setAnnotationMoveMode(bool enabled);

signals:
    void selectionChanged(bool hasSelection);
    void textMarkupSelected();
    void textMarkupCanceled();
    void placementChosen(int page, const QPointF& position);
    void placementCanceled();
    void drawingFinished(int page, SelectablePdfView::Drawing mode, const QPolygonF& points,
                         const QColor& color, qreal width);
    void pageClicked(int page, QPointF position);
    void annotationMovePressed(int page, QPointF point, QSizeF hitMargin);
    void annotationAreaSelected(int page, const QRectF& bounds);
    void annotationMoveFinished(int page, QPointF delta);
    void annotationMoveModeCanceled();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void resetPageRenderer(QPdfDocument* document);
    void invalidatePageLayout();
    void preparePageLayout();
    qsizetype paintPageImage(QPainter& painter, int page, const QRect& target,
                            const QRect& visible);
    QTransform pageTransform(int page) const;
    int pageAt(QPointF viewportPoint);
    void updateSelection(QPointF viewportPoint, bool final = false);
    std::optional<QPdfSelection> selectSingleGlyph(QPointF end) const;
    void updateAutoScroll();
    void finishPlacement();
    void extendDrawing(QPointF position);
    void updateAnnotationDrag(QPointF position);
    void cancelAnnotationDrag();

    struct RenderKey {
        int page;
        QSize pagePixels;
        QRect tile;

        bool operator==(const RenderKey& other) const
        {
            return page == other.page && pagePixels == other.pagePixels && tile == other.tile;
        }

        friend size_t qHash(const RenderKey& key, size_t seed = 0) noexcept
        {
            return qHashMulti(seed, key.page, key.pagePixels, key.tile.topLeft());
        }
    };
    static constexpr qsizetype pageCacheBytes = 48 * 1024 * 1024;
    std::unique_ptr<QPdfPageRenderer> m_renderer;
    QCache<RenderKey, QImage> m_renderedTiles{pageCacheBytes};
    QHash<quint64, RenderKey> m_pendingRenders;

    // QPdfView paints into a scrolled document layout and does not expose page
    // rectangles. Cache the geometry used by Qt 6.8–6.11 for point conversion.
    QVector<QRect> m_pageRects;
    QVector<QSizeF> m_pagePoints;
    int m_firstPage = 0;
    qreal m_dpiScale;
    QSize m_layoutViewport;
    bool m_layoutDirty = true;
    QMetaObject::Connection m_documentStatus;

    std::optional<QPdfSelection> m_selection;
    int m_selectionPage = -1;
    int m_anchorPage = -1;
    QPointF m_pressPosition;
    QPointF m_anchor;
    QPointF m_pointer;
    bool m_dragging = false;
    bool m_selectionPending = false;
    bool m_placing = false;
    bool m_markingText = false;
    std::optional<Drawing> m_drawing;
    int m_drawingPage = -1;
    QColor m_drawingColor;
    qreal m_drawingWidth = 2.0;
    QPolygonF m_drawingPoints;
    int m_annotationPage = -1;
    QRectF m_annotationBounds;
    QList<QRectF> m_selectedAnnotations;
    struct AnnotationDrag {
        int page;
        QPointF viewportPress;
        QPointF pagePress;
        QPointF delta;
        bool moving;
        bool started = false;
    };
    bool m_annotationMoveMode = false;
    std::optional<AnnotationDrag> m_annotationDrag;
    QTimer m_autoScroll;
};
