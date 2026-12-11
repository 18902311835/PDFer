#pragma once

#include <QByteArray>
#include <QColor>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QVector>

struct fz_context;
struct pdf_document;
struct pdf_annot;

namespace Reader {

struct PdfAnnotationRef
{
    int page = -1;
    int index = -1;

    bool operator==(const PdfAnnotationRef& other) const
    {
        return page == other.page && index == other.index;
    }
};

struct PdfAnnotation
{
    PdfAnnotationRef ref;
    int objectNumber = 0;
    int replyTo = 0;
    QString type;
    QString author;
    QString contents;
    QDateTime modified;
    QRectF bounds;
    QColor color;
    bool editable = false;
    bool deletable = false;
    bool colorEditable = false;
    bool movable = false;
};

// 文档的内存编辑会话，共用页面操作、批注和撤销历史。
class PdfEditSession
{
public:
    enum class Markup
    {
        Highlight,
        Underline,
        StrikeOut,
        Squiggly
    };

    enum class Drawing
    {
        Rectangle,
        Ellipse,
        Ink
    };
    static constexpr qreal minDrawingWidth = 0.5;
    static constexpr qreal maxDrawingWidth = 24.0;

    struct MergeInput
    {
        QString path;
        QString password;
    };

    PdfEditSession() = default;
    ~PdfEditSession();
    PdfEditSession(const PdfEditSession&) = delete;
    PdfEditSession& operator=(const PdfEditSession&) = delete;

    bool open(const QString& path, const QString& password, QString* error,
              bool keepSourceInMemory = false, bool* passwordRequired = nullptr);
    QString sourcePath() const { return m_workingPath; }
    void setWorkingPath(const QString& path) { m_workingPath = path; }

    int pageCount() const;
    bool canEdit() const { return m_canEdit; }
    bool canAnnotate() const { return m_canAnnotate; }
    bool canExtract() const { return m_canExtract; }
    bool isModified() const { return m_revision != 0; }
    quint64 revision() const { return m_revision; }

    // 页面操作。page 从 0 开始；to 是移动后的最终位置。
    bool rotatePage(int page, int degrees, QString* error);
    bool deletePage(int page, QString* error);
    bool rotatePages(const QList<int>& pages, int degrees, QString* error);
    bool deletePages(const QList<int>& pages, QString* error);
    bool movePage(int from, int to, QString* error);
    bool movePages(const QList<int>& pages, int beforePage, QString* error);
    bool insertBlankPage(int beforePage, const QSizeF& size, QString* error);
    bool insertPdf(const QString& otherPath, const QString& otherPassword, int atPage,
                   QString* error);
    // 按显示方向从当前可见区域裁剪，边距单位为点。
    bool cropPage(int page, float left, float top, float right, float bottom, QString* error);
    bool cropPages(const QList<int>& pages, float left, float top, float right, float bottom,
                   QString* error);

    // 把选中页提取为新 PDF。
    bool extractPages(const QList<int>& pages, const QString& destination, QString* error);
    static bool mergePdfs(const QList<MergeInput>& inputs, const QString& destination,
                          QString* error);

    // 便笺定位使用当前可见页面中的归一化坐标。
    bool addNote(int page, QPointF position, const QString& author, const QString& text,
                 QString* error);

    // 区域使用旋转和裁剪后的页面坐标，原点在左上角，单位为点。
    bool addFreeText(int page, const QRectF& rect, const QString& text, const QColor& color,
                     float fontSize, QString* error);
    bool addStamp(int page, const QRectF& rect, const QImage& image, QString* error);
    bool addPageImage(int page, const QRectF& rect, const QImage& image, QString* error);

    // 把 Qt 的页面坐标（左上原点、Y 向下，QPdfSelection::bounds() 的坐标系）
    // 转换为 PDF 用户空间（左下原点、Y 向上），供 addMarkup 使用。
    bool mapQtQuadsToPdf(int page, const QList<QPolygonF>& quads, QVector<QPolygonF>* pdfQuads,
                         QString* error) const;

    // 批注：quads 为 PDF 用户空间坐标（Y 向上）。
    bool addMarkup(int page, const QVector<QPolygonF>& quads, Markup type, const QColor& color,
                   double opacity, const QString& contents, const QString& author,
                   QString* error);

    bool addDrawing(int page, Drawing type, const QPolygonF& points, const QColor& color,
                    QString* error, qreal width = 2.0);

    QList<PdfAnnotation> annotations(QString* error) const;
    bool editAnnotation(PdfAnnotationRef ref, const QString& author, const QString& text,
                        QString* error);
    bool colorAnnotation(PdfAnnotationRef ref, const QColor& color, QString* error);
    bool replyToAnnotation(PdfAnnotationRef ref, const QString& author, const QString& text,
                           QString* error);
    bool deleteAnnotation(PdfAnnotationRef ref, QString* error);
    // delta is in displayed page points, using the same axes as annotation bounds.
    bool moveAnnotation(PdfAnnotationRef ref, QPointF delta, QString* error);
    bool moveAnnotations(const QList<PdfAnnotationRef>& refs, QPointF delta, QString* error);

    // 把当前文档另存为副本（保留原加密）。
    bool saveCopy(const QString& destination, QString* error);
    QByteArray documentBytes(QString* error);

    bool canUndo() const { return !m_undo.isEmpty(); }
    bool undo(QString* error);
    bool canRedo() const { return !m_redo.isEmpty(); }
    bool redo(QString* error);

    QImage preview(int page, const QSize& bounds, QString* error) const;
    QSizeF pageSize(int page, QString* error) const;
    int pageRotation(int page, QString* error) const;
    int annotationCount(int page, QString* error) const;

private:
    enum class AnnotationChange { Edit, Color, Reply, Delete };
    struct Snapshot
    {
        quint64 revision;
        QByteArray bytes;
    };
    bool changeAnnotation(PdfAnnotationRef ref, AnnotationChange change, const QString& author,
                          const QString& text, const QColor& color, QString* error);
    bool preparePageEdit(QList<int>& pages, QString* error) const;
    bool validatePlacement(int page, const QRectF& rect, QString* error) const;
    bool snapshot(QString* error);
    bool restoreSnapshot(const Snapshot& snapshot, QString* error);
    bool stepHistory(QVector<Snapshot>& from, QVector<Snapshot>& to, QString* error);
    void trimHistory(QVector<Snapshot>& preferred);
    bool writeDocument(const QString& destination, pdf_document* doc, bool keepEncryption,
                       QString* error);
    bool addPlacedAnnotation(int page, const QRectF& rect, const QByteArray& text,
                             const QColor& color, float fontSize, const QByteArray& stampPng,
                             QString* error);
    void rollBackMutation(QString* error);
    void finishMutation();
    void closeDocument();

    fz_context* m_ctx = nullptr;
    pdf_document* m_doc = nullptr;
    QString m_path;
    QString m_workingPath;
    QByteArray m_sourceData;
    // 加密历史快照使用打开文档时的密码重新认证。
    QString m_password;
    bool m_canEdit = false;
    bool m_canAnnotate = false;
    bool m_canExtract = false;
    quint64 m_revision = 0;
    quint64 m_nextRevision = 0;
    QByteArray m_documentBytes;
    QVector<Snapshot> m_undo;
    QVector<Snapshot> m_redo;
};

} // namespace Reader
