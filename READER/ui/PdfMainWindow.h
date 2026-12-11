#pragma once

#include <QDateTime>
#include <QMainWindow>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QString>
#include <memory>
#include <optional>

#ifdef PDFER_WITH_MUPDF
#include "PdfEditSession.h"
#include "SelectablePdfView.h"
#endif

namespace Reader { class PdfAnnotationPanel; class PdfDocumentOperations; }

class QAction;
class QDialog;
class QLabel;
class QLineEdit;
class QPdfDocument;
class QPdfSearchModel;
class SelectablePdfView;
class QSpinBox;
class QTimer;
class QToolBar;
class QToolButton;
class ReaderNavigation;

class PdfMainWindow : public QMainWindow {
    Q_OBJECT

public:
    // displayName 为可选的显示名。由 Office 文档转换而来时，
    // 标题栏与「另存为」应当用原始文档名，而不是临时产物的 report.pdf。
    explicit PdfMainWindow(const QString& filePath,
                           QWidget* parent = nullptr,
                           const QString& displayName = QString());
    ~PdfMainWindow() override;

    bool isLoaded() const
    {
        return m_loaded;
    }

    bool isBusy() const { return m_busy; }
    bool hasUnsavedChanges() const;
    bool confirmClose();
    QString filePath() const { return m_filePath; }
    void focusDocument();
    void revealPage(int page);

    QString errorString() const
    {
        return m_error;
    }

signals:
    // savedPage >= 0 表示刚写入副本，工作区需重新加载并显示该页。
    void openRequested(const QString& filePath, int savedPage = -1);
    void closeRequested();
    void documentStateChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onOpen();
    void onZoomIn();
    void onZoomOut();
    void onZoomActual();
    void onFitWidth();
    void onFitPage();
    void onPagePrev();
    void onPageNext();
    void onPageGoto(int page);
    void onPageNumberChanged(int page);
    void onFind();
    void onFindNext();
    void onFindPrev();
    void onFindClose();
    void onSearchTextChanged(const QString& text);
    void onSaveAs();
    void onRegisterPdfType();
    void onUnregisterPdfType();
    void onSetDefaultPdfApp();
    void onUserGuide();
    void onAbout();
#ifdef PDFER_WITH_MUPDF
    void onSave();
    void onUndoEdit();
    void onRedoEdit();
    void onExportMarkdown();
    void onPrint();
    void onCopyPage();
    void onCopySelection();
    void onAddNote();
    void onStrikeOutSelection();
    void onSquigglySelection();
    void onPageManager();
    void onExportCurrentPage();
    void onMergePdfs();
    void onAddFreeText();
    void onAddStamp();
    void onInsertImage();
    void onPlaceAnnotation(int page, const QPointF& position);
    void onHighlightSelection();
    void onUnderlineSelection();
    bool openForOperation(Reader::PdfDocumentOperations& operation, const QString& title);
#endif

private:
    void buildUi();
    void buildFindBar();
    void buildMenus();
    void loadDocument();
    void rememberSource();
    bool sourceUnchanged(const QString& title);
    void showDocumentProperties();
    void comparePdfVersions();
    void jumpToPage(int page, QPointF location = {}, qreal zoom = 0);
    int currentPage() const;
    qreal effectiveZoom() const;
    void beginSearch();
    void scanSearchPage();
    void selectSearchResult(int row);
    // 返回注册 PDF 文件类型用的图标路径；发行目录里没有 pdf.ico 时，
    // 从嵌入资源释放到用户本地数据目录。失败返回空（回退到 EXE 图标）。
    QString ensurePdfIconFile();
    void updateSearchStatus();
    void updateZoomLabel();

    QString m_filePath;
    QString m_displayName;
    QString m_error;
    QString m_sourceCanonicalPath;
    QDateTime m_sourceLastModified;
    qint64 m_sourceSize = -1;
    // 打开加密 PDF 时用户输入的密码，导出 Markdown 时复用。
    QString m_password;
    bool m_loaded = false;
    bool m_busy = false;

    QPdfDocument* m_doc = nullptr;
    SelectablePdfView* m_view = nullptr;
    QSpinBox* m_pageSpin = nullptr;
    QLabel* m_pageTotal = nullptr;
    ReaderNavigation* m_navigation = nullptr;
    QPointer<QDialog> m_userGuide;

    // 工具栏上的当前缩放比例，随 zoomFactor 变化实时更新。
    QLabel* m_zoomLabel = nullptr;

    // 查找栏：默认隐藏，Ctrl+F 显示；命中结果由 QPdfView 高亮。
    QToolBar* m_findToolBar = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QLabel* m_searchStatus = nullptr;
    QPdfSearchModel* m_searchModel = nullptr;
    QTimer* m_searchDelay = nullptr;
    QTimer* m_searchScan = nullptr;
    int m_nextSearchPage = 0;
    bool m_jumpToFirstMatch = true;
    QPersistentModelIndex m_selectedSearchResult;
    QList<QAction*> m_documentActions;

    // 工具栏与菜单共用同一批 QAction，避免同一快捷键被注册两次
    // （Qt 会把重复注册报成 ambiguous shortcut）。
    QAction* m_openAction = nullptr;
    QAction* m_saveAction = nullptr;
#ifdef PDFER_WITH_MUPDF
    Reader::PdfEditSession* editSession(const QString& title);
    bool refreshEditPreview(int page, bool preserveScroll = false);
    void updateEditState();
    void stepEditHistory(bool redo);
    bool saveEdits(bool choosePath);
    std::unique_ptr<Reader::PdfEditSession> m_editSession;
    QByteArray m_previewBytes;
    quint64 m_previewRevision = 0;
    quint64 m_savedRevision = 0;
    bool m_editWorkingCopy = false;
    QAction* m_undoEditAction = nullptr;
    QAction* m_redoEditAction = nullptr;
    enum class Placement { None, Note, Text, Stamp, Image };
    enum class AnnotationAction { Edit, Reply, Color, Delete };
    void applyMarkupToSelection(Reader::PdfEditSession::Markup markup);
    bool beginAnnotationDrawing(SelectablePdfView::Drawing drawing);
    void applyAnnotationDrawing(int page, SelectablePdfView::Drawing drawing,
                                const QPolygonF& points, const QColor& color, qreal width);
    void reloadAnnotations();
    void exportAnnotationSummary();
    void selectPageAnnotation(int page, QPointF position);
    void setAnnotationMoveMode(bool enabled);
    void selectAnnotationToMove(int page, QPointF position, QSizeF hitMargin);
    void selectAnnotationsInArea(int page, const QRectF& area);
    void movePageAnnotation(int page, QPointF delta);
    void showMoveSelection(int page, const QTransform& toView);
    std::optional<QTransform> annotationToView(int page) const;
    QRectF showAnnotationBounds(int page, const QRectF& bounds);
    void locateSelectedAnnotation(bool navigate);
    void changeSelectedAnnotation(AnnotationAction action);
    Reader::PdfAnnotationPanel* m_annotations = nullptr;
    QToolBar* m_annotationToolbar = nullptr;
    QAction* m_annotationToggle = nullptr;
    QAction* m_inkAction = nullptr;
    QAction* m_moveAnnotationAction = nullptr;
    QList<Reader::PdfAnnotationRef> m_annotationsToMove;
    QColor m_inkColor = QColor(25, 65, 130);
    qreal m_inkWidth = 2.0;
    QString m_annotationAuthor;
    QColor m_markupColor;
    std::optional<Reader::PdfEditSession::Markup> m_activeMarkup;
    void endTextMarkup();
    Placement m_placement = Placement::None;
    void beginAnnotationPlacement(Placement placement);
    QToolButton* m_editTools = nullptr;
    QAction* m_exportMarkdownAction = nullptr;
    QAction* m_printAction = nullptr;
#endif
    QAction* m_prevPageAction = nullptr;
    QAction* m_nextPageAction = nullptr;
    QAction* m_zoomInAction = nullptr;
    QAction* m_zoomOutAction = nullptr;
    QAction* m_actualSizeAction = nullptr;
    QAction* m_fitWidthAction = nullptr;
    QAction* m_fitPageAction = nullptr;
    QAction* m_findAction = nullptr;
    QAction* m_findNextAction = nullptr;
    QAction* m_findPrevAction = nullptr;
    QAction* m_findCloseAction = nullptr;
};
