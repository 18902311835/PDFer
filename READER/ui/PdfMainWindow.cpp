#include "PdfMainWindow.h"
#include "PdfWorkspace.h"
#include "../app/AppLanguage.h"

#include "AboutDialog.h"
#include "FileAssociation.h"
#include "PdfCompareDialog.h"
#include "ReaderNavigation.h"
#include "SafeFileCopy.h"
#include "SelectablePdfView.h"

#ifdef PDFER_WITH_MUPDF
#include "PageManagerDialog.h"
#include "PdfAnnotationPanel.h"
#include "PdfDocumentDialogs.h"
#include "PdfDocumentOperations.h"
#include "PdfEditSession.h"
#include "PdfToMarkdown.h"
#endif

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QColorDialog>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QGuiApplication>
#include <QImageReader>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPdfDocument>
#include <QPdfLink>
#include <QPdfPageNavigator>
#include <QPdfSearchModel>
#include <QPdfView>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTextLayout>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

PdfMainWindow::PdfMainWindow(const QString& filePath,
                             QWidget* parent,
                             const QString& displayName)
    : QMainWindow(parent),
      m_filePath(QFileInfo(filePath).absoluteFilePath()),
      m_displayName(displayName.isEmpty()
                        ? QFileInfo(filePath).fileName()
                        : displayName)
{
    setWindowTitle(
        tr("PDF 查看器 — %1")
            .arg(m_displayName));
    setWindowFlag(Qt::Window, parent == nullptr);
    setAttribute(Qt::WA_DeleteOnClose, parent == nullptr);
    resize(1120, 840);
    setAcceptDrops(parent == nullptr);

    buildUi();
    buildMenus();
    loadDocument();
    for (QAction* action : m_documentActions)
        action->setEnabled(m_loaded);
    m_pageSpin->setEnabled(m_loaded);
    m_findNextAction->setEnabled(false);
    m_findPrevAction->setEnabled(false);
    m_findCloseAction->setEnabled(false);
    if (m_loaded)
        onPageNumberChanged(currentPage());
#ifdef PDFER_WITH_MUPDF
    updateEditState();
#endif

    if (!m_loaded && !m_error.isEmpty())
        statusBar()->showMessage(m_error);
}

PdfMainWindow::~PdfMainWindow()
{
    m_view->viewport()->removeEventFilter(this);
    // Stop outstanding page renders and search before destroying their document.
    delete m_navigation;
    delete m_view;
    delete m_searchModel;
    if (m_doc)
        m_doc->close();
}

void PdfMainWindow::focusDocument()
{
    m_view->setFocus(Qt::OtherFocusReason);
}

void PdfMainWindow::revealPage(int page)
{
    if (m_loaded)
        onPageGoto(qBound(0, page, m_doc->pageCount() - 1));
}

bool PdfMainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (m_view && watched == m_view->viewport() && event->type() == QEvent::Resize)
        updateZoomLabel();
    return QMainWindow::eventFilter(watched, event);
}

void PdfMainWindow::closeEvent(QCloseEvent* event)
{
    if (!confirmClose()) {
        event->ignore();
        return;
    }
    QMainWindow::closeEvent(event);
}

bool PdfMainWindow::hasUnsavedChanges() const
{
#ifdef PDFER_WITH_MUPDF
    return m_editSession && m_editSession->revision() != m_savedRevision;
#else
    return false;
#endif
}

bool PdfMainWindow::confirmClose()
{
    if (m_busy)
        return false;
#ifdef PDFER_WITH_MUPDF
    if (hasUnsavedChanges()) {
        QScopedValueRollback<bool> busy(m_busy, true);
        QMessageBox prompt(QMessageBox::Question, tr("未保存的修改"),
                           tr("要保存对「%1」的修改吗？").arg(m_displayName),
                           QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
        prompt.setDefaultButton(QMessageBox::Save);
        prompt.setEscapeButton(QMessageBox::Cancel);
        const auto answer = prompt.exec();
        if (answer == QMessageBox::Save)
            return saveEdits(false);
        return answer == QMessageBox::Discard;
    }
#endif
    return true;
}

void PdfMainWindow::buildUi()
{
    auto* toolbar = addToolBar(tr("工具"));
    toolbar->setObjectName(QStringLiteral("ReaderMainToolbar"));
    toolbar->setIconSize(QSize(20, 20));
    toolbar->setMovable(false);

    m_openAction = toolbar->addAction(
        style()->standardIcon(
            QStyle::SP_DialogOpenButton),
        tr("打开..."));

    m_openAction->setShortcut(QKeySequence::Open);

    connect(m_openAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onOpen);

    m_saveAction = toolbar->addAction(
        style()->standardIcon(
            QStyle::SP_DialogSaveButton),
#ifdef PDFER_WITH_MUPDF
        tr("保存"));
#else
        tr("另存为…"));
#endif
    m_saveAction->setShortcut(QKeySequence::Save);
    m_saveAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_saveAction);

#ifdef PDFER_WITH_MUPDF
    connect(m_saveAction, &QAction::triggered, this, &PdfMainWindow::onSave);
    m_annotationToggle = toolbar->addAction(tr("注解"));
    m_annotationToggle->setObjectName(QStringLiteral("ReaderAnnotationToggle"));
    m_annotationToggle->setCheckable(true);
    m_editTools = new QToolButton(toolbar);
    m_editTools->setObjectName(QStringLiteral("ReaderPdfEditTools"));
    m_editTools->setText(tr("编辑 PDF"));
    m_editTools->setPopupMode(QToolButton::InstantPopup);
    m_editTools->setToolButtonStyle(Qt::ToolButtonTextOnly);
    toolbar->addWidget(m_editTools);
    m_printAction = toolbar->addAction(tr("打印…"));
    m_printAction->setShortcut(QKeySequence::Print);
    connect(m_printAction, &QAction::triggered, this, &PdfMainWindow::onPrint);

    m_exportMarkdownAction = toolbar->addAction(tr("导出 MD…"));
    m_exportMarkdownAction->setToolTip(tr("把当前 PDF 转换为 Markdown 文档"));
    m_exportMarkdownAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+M")));
    m_exportMarkdownAction->setEnabled(false);

    connect(m_exportMarkdownAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onExportMarkdown);
#else
    connect(m_saveAction, &QAction::triggered, this, &PdfMainWindow::onSaveAs);
#endif

    toolbar->addSeparator();

    m_prevPageAction = toolbar->addAction(
        style()->standardIcon(QStyle::SP_ArrowLeft),
        tr("上一页"));

    m_prevPageAction->setShortcut(Qt::Key_PageUp);

    connect(m_prevPageAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onPagePrev);

    m_pageSpin = new QSpinBox(toolbar);
    m_pageSpin->setObjectName(
        QStringLiteral("ReaderPageSpin"));
    m_pageSpin->setRange(1, 1);
    m_pageSpin->setAccessibleName(tr("转到页码"));
    m_pageSpin->setKeyboardTracking(false);
    m_pageSpin->setAlignment(Qt::AlignCenter);
    m_pageSpin->setMinimumWidth(60);

    connect(
        m_pageSpin,
        QOverload<int>::of(
            &QSpinBox::valueChanged),
        this,
        [this](int value) {
            onPageGoto(value - 1);
        });

    toolbar->addWidget(m_pageSpin);

    m_pageTotal = new QLabel(
        QStringLiteral(" / 0 "),
        toolbar);
    m_pageTotal->setMinimumWidth(50);
    toolbar->addWidget(m_pageTotal);

    m_nextPageAction = toolbar->addAction(
        style()->standardIcon(QStyle::SP_ArrowRight),
        tr("下一页"));

    m_nextPageAction->setShortcut(Qt::Key_PageDown);

    connect(m_nextPageAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onPageNext);

    toolbar->addSeparator();

    m_zoomOutAction =
        toolbar->addAction(tr("缩小"));
    m_zoomOutAction->setShortcut(
        QKeySequence::ZoomOut);

    connect(m_zoomOutAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onZoomOut);

    m_actualSizeAction =
        toolbar->addAction(tr("实际大小"));

    connect(m_actualSizeAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onZoomActual);

    m_zoomInAction =
        toolbar->addAction(tr("放大"));
    m_zoomInAction->setShortcut(
        QKeySequence::ZoomIn);

    connect(m_zoomInAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onZoomIn);

    m_zoomLabel = new QLabel(QStringLiteral("100%"), toolbar);
    m_zoomLabel->setObjectName(
        QStringLiteral("ReaderZoomLabel"));
    m_zoomLabel->setAlignment(Qt::AlignCenter);
    m_zoomLabel->setMinimumWidth(56);
    m_zoomLabel->setToolTip(tr("当前缩放比例"));
    toolbar->addWidget(m_zoomLabel);

    m_fitWidthAction =
        toolbar->addAction(tr("适合宽度"));

    connect(m_fitWidthAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onFitWidth);

    m_fitPageAction =
        toolbar->addAction(tr("整页"));

    connect(m_fitPageAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onFitPage);

    toolbar->addSeparator();

    // 查找动作挂在主窗口上而不是查找栏上：查找栏隐藏时 Ctrl+F 仍然有效。
    m_findAction = new QAction(tr("查找..."), this);
    m_findAction->setShortcut(QKeySequence::Find);
    connect(m_findAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onFind);
    toolbar->addAction(m_findAction);

    m_view = new SelectablePdfView(this);
    m_view->setObjectName(QStringLiteral("ReaderPdfView"));
    m_view->setAccessibleName(tr("PDF 页面"));
    m_view->setPageSpacing(9);
    m_view->setDocumentMargins(QMargins(12, 12, 12, 12));
    m_view->setPageMode(
        QPdfView::PageMode::MultiPage);
    m_view->setZoomMode(
        QPdfView::ZoomMode::FitToWidth);

    connect(m_view,
            &QPdfView::zoomFactorChanged,
            this,
            &PdfMainWindow::updateZoomLabel);
    connect(m_view, &QPdfView::zoomModeChanged, this, &PdfMainWindow::updateZoomLabel);

    setCentralWidget(m_view);
#ifdef PDFER_WITH_MUPDF
    connect(m_view, &SelectablePdfView::placementChosen, this, &PdfMainWindow::onPlaceAnnotation);
    connect(m_view, &SelectablePdfView::drawingFinished, this, &PdfMainWindow::applyAnnotationDrawing);
    connect(m_view, &SelectablePdfView::pageClicked, this, &PdfMainWindow::selectPageAnnotation);
    connect(m_view, &SelectablePdfView::annotationMovePressed,
            this, &PdfMainWindow::selectAnnotationToMove);
    connect(m_view, &SelectablePdfView::annotationAreaSelected,
            this, &PdfMainWindow::selectAnnotationsInArea);
    connect(m_view, &SelectablePdfView::annotationMoveFinished,
            this, &PdfMainWindow::movePageAnnotation);
    connect(m_view, &SelectablePdfView::annotationMoveModeCanceled,
            this, [this]() { setAnnotationMoveMode(false); });
    connect(m_view, &SelectablePdfView::textMarkupSelected, this, [this]() {
        if (m_activeMarkup)
            applyMarkupToSelection(*m_activeMarkup);
    });
    connect(m_view, &SelectablePdfView::textMarkupCanceled, this, [this]() {
        endTextMarkup();
        statusBar()->clearMessage();
    });
    connect(m_view, &SelectablePdfView::placementCanceled, this, [this]() {
        m_placement = Placement::None;
        m_inkAction->setChecked(false);
        statusBar()->clearMessage();
    });
#endif

    buildFindBar();
    m_view->viewport()->installEventFilter(this);

    m_navigation = new ReaderNavigation(m_searchModel, this);
    addDockWidget(Qt::LeftDockWidgetArea, m_navigation);
    connect(m_navigation, &ReaderNavigation::pageRequested, this, &PdfMainWindow::onPageGoto);
    connect(m_navigation, &ReaderNavigation::bookmarkRequested, this,
            &PdfMainWindow::jumpToPage);
    connect(m_navigation, &ReaderNavigation::searchResultRequested, this,
            &PdfMainWindow::selectSearchResult);

    m_documentActions = {m_saveAction, m_zoomInAction, m_zoomOutAction, m_actualSizeAction,
                         m_fitWidthAction, m_fitPageAction, m_findAction};
#ifdef PDFER_WITH_MUPDF
    m_annotations = new Reader::PdfAnnotationPanel(this);
    addDockWidget(Qt::RightDockWidgetArea, m_annotations);
    m_annotations->hide();
    m_documentActions << m_annotationToggle;
    connect(m_annotations, &Reader::PdfAnnotationPanel::annotationSelected,
            this, [this]() { locateSelectedAnnotation(true); });
    connect(m_annotations, &Reader::PdfAnnotationPanel::editRequested,
            this, [this]() { changeSelectedAnnotation(AnnotationAction::Edit); });
    connect(m_annotations, &Reader::PdfAnnotationPanel::replyRequested,
            this, [this]() { changeSelectedAnnotation(AnnotationAction::Reply); });
    connect(m_annotations, &Reader::PdfAnnotationPanel::colorRequested,
            this, [this]() { changeSelectedAnnotation(AnnotationAction::Color); });
    connect(m_annotations, &Reader::PdfAnnotationPanel::deleteRequested,
            this, [this]() { changeSelectedAnnotation(AnnotationAction::Delete); });
    connect(m_annotations, &Reader::PdfAnnotationPanel::exportRequested,
            this, &PdfMainWindow::exportAnnotationSummary);

    addToolBarBreak(Qt::TopToolBarArea);
    m_annotationToolbar = new QToolBar(tr("注解工具"), this);
    m_annotationToolbar->setObjectName(QStringLiteral("ReaderAnnotationTools"));
    m_annotationToolbar->setMovable(false);
    m_annotationToolbar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    addToolBar(Qt::TopToolBarArea, m_annotationToolbar);
    m_annotationToolbar->hide();
    connect(m_annotationToggle, &QAction::triggered, this, [this](bool visible) {
        m_annotations->setVisible(visible);
    });
    connect(m_annotations, &QDockWidget::visibilityChanged, this, [this]() {
        const bool open = !m_annotations->isHidden();
        m_annotationToggle->setChecked(open);
        m_annotationToolbar->setVisible(open);
        if (open) {
            reloadAnnotations();
        } else if (!m_moveAnnotationAction->isChecked()) {
            m_view->showAnnotation(-1, {});
        }
    });
#endif
    statusBar()->showMessage(tr("正在加载..."));
}

void PdfMainWindow::buildFindBar()
{
    addToolBarBreak(Qt::TopToolBarArea);
    m_findToolBar = addToolBar(tr("查找"));
    m_findToolBar->setObjectName(
        QStringLiteral("ReaderFindToolBar"));
    m_findToolBar->setIconSize(QSize(20, 20));
    m_findToolBar->setMovable(false);
    m_findToolBar->hide();

    m_searchModel = new QPdfSearchModel(this);

    m_searchEdit = new QLineEdit(m_findToolBar);
    m_searchEdit->setObjectName(
        QStringLiteral("ReaderSearchEdit"));
    m_searchEdit->setPlaceholderText(tr("查找文本…"));
    m_searchEdit->setAccessibleName(tr("全文查找"));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setMinimumWidth(220);
    m_searchEdit->setMaximumWidth(280);
    m_findToolBar->addWidget(m_searchEdit);

    m_searchStatus = new QLabel(m_findToolBar);
    m_searchStatus->setObjectName(
        QStringLiteral("ReaderSearchStatus"));
    m_searchStatus->setAlignment(Qt::AlignCenter);
    m_searchStatus->setMinimumWidth(80);
    m_findToolBar->addWidget(m_searchStatus);

    m_findPrevAction = new QAction(
        style()->standardIcon(QStyle::SP_ArrowBack),
        tr("上一个"),
        this);
    m_findPrevAction->setShortcut(
        QKeySequence(Qt::SHIFT | Qt::Key_F3));
    connect(m_findPrevAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onFindPrev);
    m_findToolBar->addAction(m_findPrevAction);

    m_findNextAction = new QAction(
        style()->standardIcon(QStyle::SP_ArrowForward),
        tr("下一个"),
        this);
    m_findNextAction->setShortcut(Qt::Key_F3);
    connect(m_findNextAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onFindNext);
    m_findToolBar->addAction(m_findNextAction);

    m_findCloseAction = new QAction(
        style()->standardIcon(QStyle::SP_DialogCloseButton),
        tr("关闭查找"),
        this);
    m_findCloseAction->setShortcut(Qt::Key_Escape);
    connect(m_findCloseAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onFindClose);
    m_findToolBar->addAction(m_findCloseAction);

    connect(m_searchEdit,
            &QLineEdit::textChanged,
            this,
            &PdfMainWindow::onSearchTextChanged);
    connect(m_searchEdit,
            &QLineEdit::returnPressed,
            this,
            &PdfMainWindow::onFindNext);

    m_searchDelay = new QTimer(this);
    m_searchDelay->setSingleShot(true);
    m_searchDelay->setInterval(220);
    connect(m_searchDelay, &QTimer::timeout, this, &PdfMainWindow::beginSearch);

    m_searchScan = new QTimer(this);
    m_searchScan->setInterval(12);
    connect(m_searchScan, &QTimer::timeout, this, &PdfMainWindow::scanSearchPage);

    connect(m_searchModel, &QPdfSearchModel::countChanged, this,
            &PdfMainWindow::updateSearchStatus, Qt::QueuedConnection);
}

void PdfMainWindow::buildMenus()
{
    QMenu* fileMenu = menuBar()->addMenu(tr("文件(&F)"));
    fileMenu->addAction(m_openAction);
    fileMenu->addAction(m_saveAction);
#ifdef PDFER_WITH_MUPDF
    auto* saveAs = fileMenu->addAction(tr("另存为…"), QKeySequence::SaveAs,
                                       this, &PdfMainWindow::onSaveAs);
    saveAs->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(saveAs);
    m_documentActions << saveAs;
    fileMenu->addAction(m_printAction);
    fileMenu->addAction(m_exportMarkdownAction);
    auto* merge = fileMenu->addAction(tr("合并 PDF…"), this, &PdfMainWindow::onMergePdfs);
    m_documentActions << m_printAction << m_exportMarkdownAction;
#endif
    auto* compare = fileMenu->addAction(tr("比较 PDF 版本…"), this, &PdfMainWindow::comparePdfVersions);
    compare->setObjectName(QStringLiteral("ReaderCompareVersions"));
    m_documentActions << compare;
    m_documentActions << fileMenu->addAction(tr("文档属性…"), QKeySequence(Qt::CTRL | Qt::Key_D),
                                            this, &PdfMainWindow::showDocumentProperties);
    fileMenu->addSeparator();

    QAction* closeAction = fileMenu->addAction(tr("关闭当前 PDF"));
    QList<QKeySequence> closeKeys = QKeySequence::keyBindings(QKeySequence::Close);
    const QKeySequence closeTabKey(Qt::CTRL | Qt::Key_W);
    if (!closeKeys.contains(closeTabKey))
        closeKeys.prepend(closeTabKey);
    closeAction->setShortcuts(closeKeys);
    addAction(closeAction);
    connect(closeAction, &QAction::triggered, this, [this]() {
        if (isWindow())
            close();
        else
            emit closeRequested();
    });

    QAction* quitAction = fileMenu->addAction(tr("退出"));
    quitAction->setShortcut(QKeySequence::Quit);
    connect(quitAction, &QAction::triggered, this, [this]() { window()->close(); });

    QMenu* pageMenu = menuBar()->addMenu(tr("页面(&P)"));
    pageMenu->addAction(m_prevPageAction);
    pageMenu->addAction(m_nextPageAction);
    m_documentActions << pageMenu->addAction(tr("转到页码…"), QKeySequence(Qt::CTRL | Qt::Key_G),
                                            this, [this]() {
                                                m_pageSpin->setFocus(Qt::ShortcutFocusReason);
                                                m_pageSpin->selectAll();
                                            });
    m_documentActions << pageMenu->addAction(tr("首页"), QKeySequence(Qt::CTRL | Qt::Key_Home),
                                            this, [this]() { onPageGoto(0); });
    m_documentActions << pageMenu->addAction(tr("末页"), QKeySequence(Qt::CTRL | Qt::Key_End),
                                            this, [this]() { onPageGoto(m_doc->pageCount() - 1); });
#ifdef PDFER_WITH_MUPDF
    auto* organize = pageMenu->addAction(
        tr("组织页面…"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P), this,
        &PdfMainWindow::onPageManager);
    auto* extract = pageMenu->addAction(tr("导出当前页为 PDF…"), this,
                                        &PdfMainWindow::onExportCurrentPage);
    m_documentActions << organize << extract;
#endif

    auto* navigator = m_view->pageNavigator();
    pageMenu->addSeparator();
    auto* back = pageMenu->addAction(tr("上一个视图"), QKeySequence(Qt::ALT | Qt::Key_Left),
                                     navigator, &QPdfPageNavigator::back);
    auto* forward = pageMenu->addAction(tr("下一个视图"), QKeySequence(Qt::ALT | Qt::Key_Right),
                                        navigator, &QPdfPageNavigator::forward);
    back->setEnabled(false);
    forward->setEnabled(false);
    connect(navigator, &QPdfPageNavigator::backAvailableChanged, back, &QAction::setEnabled);
    connect(navigator, &QPdfPageNavigator::forwardAvailableChanged, forward, &QAction::setEnabled);
    pageMenu->addSeparator();
    pageMenu->addAction(m_fitWidthAction);
    pageMenu->addAction(m_fitPageAction);
    pageMenu->addAction(m_actualSizeAction);
    pageMenu->addAction(m_zoomInAction);
    pageMenu->addAction(m_zoomOutAction);

    QMenu* viewMenu = menuBar()->addMenu(tr("视图(&V)"));
    auto* modes = new QActionGroup(this);
    for (const auto mode : {QPdfView::PageMode::SinglePage, QPdfView::PageMode::MultiPage}) {
        const bool continuous = mode == QPdfView::PageMode::MultiPage;
        auto* action = viewMenu->addAction(continuous ? tr("连续页面") : tr("单页"));
        action->setCheckable(true);
        action->setChecked(continuous);
        modes->addAction(action);
        m_documentActions << action;
        connect(action, &QAction::triggered, this, [this, mode]() {
            m_view->setPageMode(mode);
            updateZoomLabel();
        });
    }
    viewMenu->addSeparator();
    auto* navigationToggle = m_navigation->toggleViewAction();
    navigationToggle->setShortcut(QKeySequence(Qt::Key_F4));
    viewMenu->addAction(navigationToggle);
    m_documentActions << navigationToggle;
    auto* fullScreen = viewMenu->addAction(tr("全屏"), QKeySequence(Qt::Key_F11), this, [this]() {
        QWidget* workspace = window();
        workspace->isFullScreen() ? workspace->showNormal() : workspace->showFullScreen();
    });
    m_documentActions << fullScreen;

    QMenu* findMenu = menuBar()->addMenu(tr("编辑(&E)"));
    findMenu->addAction(m_findAction);
    findMenu->addAction(m_findNextAction);
    findMenu->addAction(m_findPrevAction);
    m_documentActions << findMenu->addAction(tr("显示搜索结果"),
        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), this, [this]() {
            onFind();
            m_navigation->showSearchResults();
        });
    auto* copy = findMenu->addAction(tr("复制所选文本"));
    copy->setObjectName(QStringLiteral("ReaderCopySelection"));
    copy->setShortcut(QKeySequence::Copy);
    copy->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    copy->setEnabled(false);
    m_view->addAction(copy);
#ifdef PDFER_WITH_MUPDF
    connect(copy, &QAction::triggered, this, &PdfMainWindow::onCopySelection);
    connect(m_view, &SelectablePdfView::selectionChanged, copy, &QAction::setEnabled);
#else
    copy->setToolTip(tr("此构建需要 MuPDF 才能校验 PDF 的复制权限"));
#endif
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    QList<QAction*> contextActions{copy};
#ifdef PDFER_WITH_MUPDF
    m_undoEditAction = new QAction(tr("撤销文档修改"), this);
    m_undoEditAction->setObjectName(QStringLiteral("ReaderUndoEdit"));
    m_undoEditAction->setIconText(tr("撤销"));
    m_undoEditAction->setShortcut(QKeySequence::Undo);
    m_undoEditAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_undoEditAction);
    findMenu->insertAction(m_findAction, m_undoEditAction);
    connect(m_undoEditAction, &QAction::triggered, this, &PdfMainWindow::onUndoEdit);
    m_redoEditAction = new QAction(tr("重做文档修改"), this);
    m_redoEditAction->setObjectName(QStringLiteral("ReaderRedoEdit"));
    m_redoEditAction->setIconText(tr("重做"));
    m_redoEditAction->setShortcuts(QKeySequence::Redo);
    m_redoEditAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_redoEditAction);
    findMenu->insertAction(m_findAction, m_redoEditAction);
    connect(m_redoEditAction, &QAction::triggered, this, &PdfMainWindow::onRedoEdit);

    m_documentActions << findMenu->addAction(tr("复制当前页文本"), this,
                                            &PdfMainWindow::onCopyPage);
    QMenu* reviewMenu = menuBar()->addMenu(tr("审阅(&R)"));
    reviewMenu->addAction(m_annotationToggle);
    reviewMenu->addActions({m_undoEditAction, m_redoEditAction});
    reviewMenu->addSeparator();
    m_moveAnnotationAction = reviewMenu->addAction(tr("选择／移动"));
    m_moveAnnotationAction->setObjectName(QStringLiteral("ReaderMoveAnnotation"));
    m_moveAnnotationAction->setCheckable(true);
    m_moveAnnotationAction->setToolTip(tr("点击选择单项，或从空白处拖出选框，再拖动所选注解"));
    connect(m_moveAnnotationAction, &QAction::triggered,
            this, &PdfMainWindow::setAnnotationMoveMode);
    auto* note = reviewMenu->addAction(tr("添加便笺…"), this, &PdfMainWindow::onAddNote);
    auto* text = reviewMenu->addAction(tr("写入文字…"), this,
                                       &PdfMainWindow::onAddFreeText);
    auto* stamp = reviewMenu->addAction(tr("添加印章…"), this, &PdfMainWindow::onAddStamp);
    reviewMenu->addSeparator();
    auto* highlight = reviewMenu->addAction(
        tr("高亮所选文本"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H), this,
        &PdfMainWindow::onHighlightSelection);
    auto* underline = reviewMenu->addAction(
        tr("下划线所选文本"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_U), this,
        &PdfMainWindow::onUnderlineSelection);
    auto* strike = reviewMenu->addAction(
        tr("给所选文本加删除线"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K), this,
        &PdfMainWindow::onStrikeOutSelection);
    auto* squiggly = reviewMenu->addAction(tr("给所选文本加波浪线"), this,
                                           &PdfMainWindow::onSquigglySelection);
    reviewMenu->addSeparator();
    auto* rectangle = reviewMenu->addAction(tr("矩形"), this, [this]() {
        beginAnnotationDrawing(SelectablePdfView::Drawing::Rectangle);
    });
    auto* ellipse = reviewMenu->addAction(tr("椭圆"), this, [this]() {
        beginAnnotationDrawing(SelectablePdfView::Drawing::Ellipse);
    });
    m_inkAction = reviewMenu->addAction(tr("手绘"));
    m_inkAction->setObjectName(QStringLiteral("ReaderInk"));
    m_inkAction->setCheckable(true);
    connect(m_inkAction, &QAction::triggered, this, [this](bool checked) {
        if (!checked)
            m_view->cancelPlacement();
        else if (!beginAnnotationDrawing(SelectablePdfView::Drawing::Ink))
            m_inkAction->setChecked(false);
    });
    auto* penColor = reviewMenu->addAction(tr("画笔颜色…"));
    penColor->setObjectName(QStringLiteral("ReaderInkColor"));
    penColor->setIconText(tr("笔色 %1").arg(m_inkColor.name()));
    connect(penColor, &QAction::triggered, this, [this, penColor]() {
        const QColor chosen = QColorDialog::getColor(m_inkColor, this, tr("选择画笔颜色"));
        if (chosen.isValid()) {
            m_inkColor = chosen;
            penColor->setIconText(tr("笔色 %1").arg(m_inkColor.name()));
            m_view->setInkStyle(m_inkColor, m_inkWidth);
        }
        if (m_inkAction->isChecked())
            focusDocument();
    });
    auto* penWidth = reviewMenu->addAction(tr("画笔粗细…"));
    penWidth->setObjectName(QStringLiteral("ReaderInkWidth"));
    penWidth->setIconText(tr("粗细 %1 点").arg(m_inkWidth));
    connect(penWidth, &QAction::triggered, this, [this, penWidth]() {
        using Session = Reader::PdfEditSession;
        bool ok = false;
        const double width = QInputDialog::getDouble(this, tr("画笔粗细"), tr("笔宽（点）"),
            m_inkWidth, Session::minDrawingWidth, Session::maxDrawingWidth, 1, &ok);
        if (ok) {
            m_inkWidth = width;
            penWidth->setIconText(tr("粗细 %1 点").arg(m_inkWidth));
            m_view->setInkStyle(m_inkColor, m_inkWidth);
        }
        if (m_inkAction->isChecked())
            focusDocument();
    });
    auto* toolColor = reviewMenu->addAction(tr("标记颜色…"), this, [this]() {
        const QColor chosen = QColorDialog::getColor(m_markupColor.isValid()
            ? m_markupColor : QColor(255, 214, 0), this, tr("选择标记颜色"));
        if (chosen.isValid())
            m_markupColor = chosen;
    });

    note->setIconText(tr("便笺"));
    text->setIconText(tr("写入文字"));
    stamp->setIconText(tr("印章"));
    highlight->setIconText(tr("高亮"));
    underline->setIconText(tr("下划线"));
    strike->setIconText(tr("删除线"));
    squiggly->setIconText(tr("波浪线"));
    m_annotationToolbar->addActions({m_undoEditAction, m_redoEditAction});
    m_annotationToolbar->addSeparator();
    m_annotationToolbar->addActions({m_moveAnnotationAction, m_inkAction, penColor, penWidth,
                                    text, stamp});
    m_annotationToolbar->addSeparator();
    m_annotationToolbar->addActions({note, highlight, underline, strike, squiggly});
    m_annotationToolbar->addSeparator();
    m_annotationToolbar->addActions({rectangle, ellipse, toolColor});

    auto* image = new QAction(tr("插入图片…"), this);
    findMenu->insertAction(m_findAction, image);
    connect(image, &QAction::triggered, this, &PdfMainWindow::onInsertImage);
    findMenu->insertSeparator(m_findAction);
    m_documentActions << note << text << stamp << image << rectangle << ellipse
                      << m_moveAnnotationAction << m_inkAction << penColor << penWidth << toolColor;
    auto* tools = new QMenu(m_editTools);
    tools->addActions({m_undoEditAction, m_redoEditAction});
    tools->addSection(tr("页面"));
    tools->addActions({organize, extract, merge});
    tools->addSection(tr("页面内容"));
    tools->addAction(image);
    tools->addSection(tr("批注"));
    tools->addActions({m_annotationToggle, m_moveAnnotationAction, m_inkAction, penColor, penWidth, text,
                       note, stamp, highlight, underline, strike});
    m_editTools->setMenu(tools);
    contextActions << highlight << underline << strike << squiggly;
    m_documentActions << highlight << underline << strike << squiggly;
#endif
    connect(m_view, &QWidget::customContextMenuRequested, this,
            [this, contextActions](const QPoint& point) {
        QMenu menu(this);
        menu.addActions(contextActions);
        menu.exec(m_view->viewport()->mapToGlobal(point));
    });

    QMenu* helpMenu = menuBar()->addMenu(tr("帮助(&H)"));
    auto* guide = helpMenu->addAction(tr("用户说明书"), QKeySequence::HelpContents,
                                      this, &PdfMainWindow::onUserGuide);
    guide->setObjectName(QStringLiteral("ReaderUserGuide"));
    PdfWorkspace::addLanguageMenu(*helpMenu->addMenu(tr("界面语言")));
    helpMenu->addSeparator();

    QAction* registerTypeAction =
        helpMenu->addAction(tr("注册 PDF 文件类型(&R)..."));
    connect(registerTypeAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onRegisterPdfType);

    QAction* unregisterTypeAction =
        helpMenu->addAction(tr("取消 PDF 文件类型注册(&U)"));
    connect(unregisterTypeAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onUnregisterPdfType);

    QAction* defaultAppAction =
        helpMenu->addAction(tr("设为默认 PDF 打开程序..."));
    connect(defaultAppAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onSetDefaultPdfApp);

    helpMenu->addSeparator();

    QAction* aboutAction = helpMenu->addAction(tr("关于 PDFer(&A)"));
    connect(aboutAction,
            &QAction::triggered,
            this,
            &PdfMainWindow::onAbout);
}

void PdfMainWindow::loadDocument()
{
    const QFileInfo info(m_filePath);

    if (!info.exists()
        || !info.isFile()
        || !info.isReadable()) {
        m_error = tr("文件不存在或不可读取：%1")
                      .arg(m_filePath);
        return;
    }

    rememberSource();
    m_doc = new QPdfDocument(this);

    QPdfDocument::Error error =
        m_doc->load(m_filePath);

    int retry = 0;

    while (error == QPdfDocument::Error::IncorrectPassword && retry < 3) {
        bool accepted = false;

        const QString password =
            QInputDialog::getText(
                window(),
                tr("需要密码"),
                tr("请输入 PDF 密码："),
                QLineEdit::Password,
                QString(),
                &accepted);

        if (!accepted)
            return;

        m_doc->setPassword(password);
        m_password = password;
        error = m_doc->load(m_filePath);
        ++retry;
    }

    if (error != QPdfDocument::Error::None) {
        m_password.clear();
        switch (error) {
        case QPdfDocument::Error::IncorrectPassword:
            m_error = tr("密码不正确。请确认密码后重新打开。");
            break;
        case QPdfDocument::Error::UnsupportedSecurityScheme:
            m_error = tr("此 PDF 使用了当前阅读器不支持的安全机制。");
            break;
        case QPdfDocument::Error::InvalidFileFormat:
            m_error = tr("文件不是有效的 PDF，或文件已损坏。");
            break;
        default:
            m_error = tr("无法读取 PDF（错误 %1）。").arg(int(error));
            break;
        }
        return;
    }

    const int total = m_doc->pageCount();

    if (total <= 0) {
        m_error = tr("PDF 没有可显示的页面");
        return;
    }

    m_view->setDocument(m_doc);
    m_searchModel->setDocument(m_doc);
    m_navigation->setDocument(m_doc);

    m_pageSpin->setRange(1, total);
    m_pageTotal->setText(
        QStringLiteral(" / %1 ").arg(total));

    if (QPdfPageNavigator* navigator =
            m_view->pageNavigator()) {
        connect(
            navigator,
            &QPdfPageNavigator::currentPageChanged,
            this,
            &PdfMainWindow::onPageNumberChanged);
    }

    m_loaded = true;
    updateZoomLabel();

    statusBar()->showMessage(
        tr("共 %1 页").arg(total),
        3000);
}

void PdfMainWindow::rememberSource()
{
    const QFileInfo info(m_filePath);
    m_sourceCanonicalPath = info.canonicalFilePath();
    m_sourceLastModified = info.lastModified();
    m_sourceSize = info.size();
}

bool PdfMainWindow::sourceUnchanged(const QString& title)
{
    const QFileInfo source(m_filePath);
    if (source.isFile() && source.size() == m_sourceSize
        && source.lastModified() == m_sourceLastModified
        && source.canonicalFilePath() == m_sourceCanonicalPath) {
        return true;
    }
    QMessageBox::warning(this, title, tr("源文件已被修改、移动或删除。请重新打开文档后再试。"));
    return false;
}

void PdfMainWindow::onOpen()
{
    const QString startDirectory =
        QFileInfo(m_filePath).absolutePath();

    const QStringList paths = QFileDialog::getOpenFileNames(
        this, tr("打开 PDF"), startDirectory,
        tr("PDF 文件 (*.pdf);;所有文件 (*.*)"));
    for (const QString& path : paths)
        emit openRequested(path);
}

void PdfMainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    if (!event->mimeData()->hasUrls())
        return;

    const QList<QUrl> urls = event->mimeData()->urls();

    if (urls.size() == 1
        && urls.first().isLocalFile()
        && QFileInfo(urls.first().toLocalFile())
               .suffix()
               .compare(QStringLiteral("pdf"),
                        Qt::CaseInsensitive)
               == 0) {
        event->acceptProposedAction();
    }
}

void PdfMainWindow::dropEvent(QDropEvent* event)
{
    const QList<QUrl> urls = event->mimeData()->urls();

    if (urls.size() != 1 || !urls.first().isLocalFile())
        return;

    const QString path = urls.first().toLocalFile();

    if (QFileInfo(path)
            .suffix()
            .compare(QStringLiteral("pdf"),
                     Qt::CaseInsensitive)
        != 0) {
        return;
    }

    event->acceptProposedAction();
    emit openRequested(path);
}

qreal PdfMainWindow::effectiveZoom() const
{
    if (!m_loaded || m_view->zoomMode() == QPdfView::ZoomMode::Custom)
        return m_view->zoomFactor();

    const QScreen* screen = QGuiApplication::primaryScreen();
    const qreal dpiScale = screen ? screen->logicalDotsPerInch() / 72 : 1;
    const QSizeF points = m_doc->pagePointSize(currentPage()) * dpiScale;
    if (points.isEmpty())
        return m_view->zoomFactor();
    const QSize area = m_view->viewport()->size();
    const QMargins margins = m_view->documentMargins();
    const qreal widthRatio = qMax(1, area.width() - margins.left() - margins.right())
        / points.width();
    if (m_view->zoomMode() == QPdfView::ZoomMode::FitToWidth)
        return widthRatio;
    return qMin(widthRatio, qMax(1, area.height() - m_view->pageSpacing()) / points.height());
}

void PdfMainWindow::onZoomIn()
{
    const qreal zoom = std::clamp(effectiveZoom() * 1.25, 0.1, 8.0);
    m_view->setZoomFactor(zoom);
    m_view->setZoomMode(QPdfView::ZoomMode::Custom);
}

void PdfMainWindow::onZoomOut()
{
    const qreal zoom = std::clamp(effectiveZoom() / 1.25, 0.1, 8.0);
    m_view->setZoomFactor(zoom);
    m_view->setZoomMode(QPdfView::ZoomMode::Custom);
}

void PdfMainWindow::onZoomActual()
{
    m_view->setZoomFactor(1.0);
    m_view->setZoomMode(QPdfView::ZoomMode::Custom);
}

void PdfMainWindow::onFitWidth()
{
    m_view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
}

void PdfMainWindow::onFitPage()
{
    m_view->setZoomMode(QPdfView::ZoomMode::FitInView);
}

int PdfMainWindow::currentPage() const
{
    return m_view->pageNavigator()->currentPage();
}

void PdfMainWindow::onPagePrev()
{
    onPageGoto(currentPage() - 1);
}

void PdfMainWindow::onPageNext()
{
    onPageGoto(currentPage() + 1);
}

void PdfMainWindow::onPageGoto(int page)
{
    if (page != currentPage())
        jumpToPage(page);
}

void PdfMainWindow::jumpToPage(int page, QPointF location, qreal zoom)
{
    if (!m_loaded || page < 0 || page >= m_doc->pageCount())
        return;
    auto* navigator = m_view->pageNavigator();
    navigator->jump(page, location, qFuzzyIsNull(zoom) ? navigator->currentZoom() : zoom);
}

void PdfMainWindow::onPageNumberChanged(int page)
{
    const QSignalBlocker blocker(m_pageSpin);
    m_pageSpin->setValue(page + 1);
    m_prevPageAction->setEnabled(m_loaded && page > 0);
    m_nextPageAction->setEnabled(m_loaded && page + 1 < m_doc->pageCount());
    m_navigation->setCurrentPage(page);
    updateZoomLabel();
}

void PdfMainWindow::onFind()
{
    if (!m_loaded)
        return;

    if (m_findToolBar->isHidden())
        m_findToolBar->show();

    m_findCloseAction->setEnabled(true);
    m_searchEdit->setFocus(Qt::ShortcutFocusReason);
    m_searchEdit->selectAll();
}

void PdfMainWindow::onFindClose()
{
    if (!m_findToolBar || m_findToolBar->isHidden())
        return;

    m_findToolBar->hide();
    m_findCloseAction->setEnabled(false);

    // 清空查找文本会同时清掉 QPdfView 里的高亮。
    if (m_searchEdit)
        m_searchEdit->clear();

    if (m_view)
        m_view->setFocus();
}

void PdfMainWindow::onSearchTextChanged(const QString& text)
{
    if (!m_loaded)
        return;
    m_jumpToFirstMatch = true;
    m_searchDelay->stop();
    m_searchScan->stop();
    m_selectedSearchResult = QModelIndex();
    m_view->setSearchModel(nullptr);
    m_searchModel->setSearchString(QString());
    if (!text.trimmed().isEmpty())
        m_searchDelay->start();
    updateSearchStatus();
}

void PdfMainWindow::beginSearch()
{
    m_searchDelay->stop();
    m_nextSearchPage = 0;
    m_searchModel->setSearchString(m_searchEdit->text().trimmed());
    m_searchScan->start();
    m_view->setSearchModel(m_searchModel);
    scanSearchPage();
}

void PdfMainWindow::scanSearchPage()
{
    // Qt does not expose a signal for the end of a search. Visit each page
    // through the public cache API to track completion, including zero-hit PDFs.
    const auto pageResults = m_searchModel->resultsOnPage(m_nextSearchPage++);
    if (m_jumpToFirstMatch && !m_selectedSearchResult.isValid() && !pageResults.isEmpty())
        selectSearchResult(0);
    if (m_nextSearchPage >= m_doc->pageCount())
        m_searchScan->stop();
    updateSearchStatus();
}

void PdfMainWindow::selectSearchResult(int row)
{
    if (row < 0 || row >= m_searchModel->count())
        return;
    const QPdfLink result = m_searchModel->resultAtIndex(row);
    if (!result.isValid())
        return;
    m_selectedSearchResult = m_searchModel->index(row, 0);
    m_navigation->setCurrentResult(m_selectedSearchResult);
    m_view->setCurrentSearchResultIndex(row);
    jumpToPage(result.page(), result.location());
    updateSearchStatus();
}

void PdfMainWindow::onFindNext()
{
    if (m_searchDelay->isActive()) {
        beginSearch();
        return;
    }
    const int count = m_searchModel->count();
    if (count == 0)
        return;
    selectSearchResult((m_selectedSearchResult.row() + 1) % count);
}

void PdfMainWindow::onFindPrev()
{
    const int count = m_searchModel->count();
    if (count == 0)
        return;
    const int row = m_selectedSearchResult.row();
    selectSearchResult(row <= 0 ? count - 1 : row - 1);
}

void PdfMainWindow::updateSearchStatus()
{
    const int count = m_searchModel->count();
    m_findNextAction->setEnabled(count > 0);
    m_findPrevAction->setEnabled(count > 0);
    if (m_searchEdit->text().trimmed().isEmpty()) {
        m_searchStatus->clear();
        return;
    }
    if (m_searchDelay->isActive()) {
        m_searchStatus->setText(tr("等待搜索…"));
        return;
    }

    const int row = m_selectedSearchResult.row();
    if (row >= 0)
        m_view->setCurrentSearchResultIndex(row);
    QString label = count == 0 ? tr("无结果") : tr("共 %1 项").arg(count);
    if (row >= 0)
        label = QStringLiteral("%1 / %2").arg(row + 1).arg(count);
    if (m_searchScan->isActive()) {
        label = tr("搜索中 · %1 / %2 页 · %3 项")
            .arg(m_nextSearchPage).arg(m_doc->pageCount()).arg(count);
    }
    m_searchStatus->setText(label);
}

void PdfMainWindow::updateZoomLabel()
{
    m_zoomLabel->setText(QStringLiteral("%1%").arg(qMax(1, qRound(effectiveZoom() * 100))));
}

void PdfMainWindow::comparePdfVersions()
{
    if (!m_loaded || m_busy)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    Reader::PdfComparisonInput before{m_filePath, m_displayName, {}, m_sourceLastModified, m_sourceSize};
#ifdef PDFER_WITH_MUPDF
    if (hasUnsavedChanges())
        before.preview = m_previewBytes;
#endif
    if (before.preview.isEmpty() && !sourceUnchanged(tr("无法比较 PDF")))
        return;
    Reader::showPdfComparison(this, before, m_password);
}

void PdfMainWindow::showDocumentProperties()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("文档属性"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    const auto addRow = [&](const QString& name, const QString& value) {
        auto* field = new QLineEdit(value.isEmpty() ? tr("未指定") : value, &dialog);
        field->setReadOnly(true);
        field->setCursorPosition(0);
        form->addRow(name, field);
    };

    using Field = QPdfDocument::MetaDataField;
    addRow(tr("文件"), QDir::toNativeSeparators(QFileInfo(m_filePath).absoluteFilePath()));
    addRow(tr("文件大小"), QLocale().formattedDataSize(QFileInfo(m_filePath).size()));
    addRow(tr("页数"), QString::number(m_doc->pageCount()));
    addRow(tr("标题"), m_doc->metaData(Field::Title).toString());
    addRow(tr("作者"), m_doc->metaData(Field::Author).toString());
    addRow(tr("主题"), m_doc->metaData(Field::Subject).toString());
    addRow(tr("关键字"), m_doc->metaData(Field::Keywords).toString());
    addRow(tr("创建工具"), m_doc->metaData(Field::Creator).toString());
    addRow(tr("PDF 生成器"), m_doc->metaData(Field::Producer).toString());
    for (const auto field : {Field::CreationDate, Field::ModificationDate}) {
        const QDateTime date = m_doc->metaData(field).toDateTime();
        addRow(field == Field::CreationDate ? tr("创建时间") : tr("修改时间"),
               date.isValid() ? QLocale().toString(date.toLocalTime(), QLocale::ShortFormat)
                              : QString());
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(560, dialog.sizeHint().height());
    dialog.exec();
}

void PdfMainWindow::onSaveAs()
{
    if (!m_loaded || m_busy)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
#ifdef PDFER_WITH_MUPDF
    if (m_editSession && (hasUnsavedChanges() || m_editWorkingCopy)) {
        saveEdits(true);
        return;
    }
#endif
    const QString defaultDirectory =
        QStandardPaths::writableLocation(
            QStandardPaths::DocumentsLocation);

    // 用展示名推导建议文件名：Office 文档转换来的 PDF 是临时产物，
    // 拿它的名字（报告.docx.pdf 或随机名）做默认值会很别扭。
    const QString suggestedName =
        QFileInfo(m_displayName).completeBaseName()
        + QStringLiteral(".pdf");

    const QString outputPath =
        QFileDialog::getSaveFileName(
            this,
            tr("保存 PDF"),
            QDir(defaultDirectory).filePath(suggestedName),
            tr("PDF 文件 (*.pdf)"));

    if (outputPath.isEmpty() || !sourceUnchanged(tr("无法另存 PDF")))
        return;

    QString error;

    if (!Reader::copyFileAtomically(
            m_filePath, outputPath, &error)) {
        QMessageBox::critical(
            this,
            tr("保存失败"),
            tr("无法写入：%1\n%2")
                .arg(outputPath, error));
        return;
    }

    statusBar()->showMessage(
        tr("已保存到 %1").arg(outputPath),
        3000);
}

QString PdfMainWindow::ensurePdfIconFile()
{
#ifdef Q_OS_WIN
    const QString bundled = QDir(
        QCoreApplication::applicationDirPath())
        .filePath(QStringLiteral("pdf.ico"));

    if (QFileInfo::exists(bundled))
        return bundled;

    // 便携版可能只有 EXE：把嵌入的 pdf.ico 释放到用户本地数据目录，
    // 供注册表的 DefaultIcon 引用（qrc 路径在注册表里不可用）。
    const QString dataDir =
        QStandardPaths::writableLocation(
            QStandardPaths::AppLocalDataLocation);

    if (dataDir.isEmpty())
        return QString();

    if (!QDir().mkpath(dataDir))
        return QString();

    const QString extracted =
        QDir(dataDir).filePath(QStringLiteral("pdf.ico"));

    if (!QFileInfo::exists(extracted)) {
        if (!QFile::copy(QStringLiteral(":/pdf.ico"), extracted))
            return QString();
    }

    return extracted;
#else
    // 桌面项（Desktop Entry）的 Icon 只能是主题名或真实文件路径，
    // qrc 路径不可用。用 256×256 的 PNG 释放到应用数据目录。
    const QString bundled = QDir(
        QCoreApplication::applicationDirPath())
        .filePath(QStringLiteral("pdfer.png"));

    if (QFileInfo::exists(bundled))
        return bundled;

    const QString dataDir =
        QStandardPaths::writableLocation(
            QStandardPaths::AppLocalDataLocation);

    if (dataDir.isEmpty() || !QDir().mkpath(dataDir))
        return QString();

    const QString extracted =
        QDir(dataDir).filePath(QStringLiteral("pdfer.png"));

    if (!QFileInfo::exists(extracted)) {
        if (!QFile::copy(QStringLiteral(":/app.png"), extracted))
            return QString();
    }

    return extracted;
#endif
}

void PdfMainWindow::onRegisterPdfType()
{
    const QString exePath = QCoreApplication::applicationFilePath();
    QString error;

    if (!PDFerFileType::registerPdfType(
            exePath, ensurePdfIconFile(), error)) {
        QMessageBox::critical(
            this,
            tr("注册 PDF 文件类型失败"),
            tr("无法注册 PDF 文件类型：\n%1").arg(error));
        return;
    }

    statusBar()->showMessage(
        tr("已注册 PDF 文件类型：%1").arg(exePath), 5000);

#ifdef Q_OS_WIN
    const QMessageBox::StandardButton answer =
        QMessageBox::question(
            this,
            tr("注册 PDF 文件类型"),
            tr("已把 PDFer 加入 PDF 的「打开方式」列表。\n\n"
               "Windows 不允许程序静默修改默认打开程序，"
               "是否现在打开系统的「打开方式」对话框，"
               "勾选「始终使用此应用」把 PDFer 设为默认？"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes);

    if (answer == QMessageBox::Yes)
        onSetDefaultPdfApp();
#else
    const QMessageBox::StandardButton answer =
        QMessageBox::question(
            this,
            tr("注册 PDF 文件类型"),
            tr("已把 PDFer 加入 PDF 的「打开方式」列表。\n\n"
               "是否现在把 PDFer 设为 PDF 的默认打开程序？"),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::Yes);

    if (answer == QMessageBox::Yes)
        onSetDefaultPdfApp();
#endif
}

void PdfMainWindow::onUnregisterPdfType()
{
#ifdef Q_OS_WIN
    const QString question =
        tr("将从当前用户注册表删除 PDFer 的 PDF 文件类型注册。\n"
           "已有的 PDF 文件不会被删除或修改。是否继续？");
#elif defined(Q_OS_MACOS)
    const QString question =
        tr("将取消 PDFer 作为 PDF 默认打开程序的登记。\n"
           "已有的 PDF 文件不会被删除或修改。是否继续？");
#else
    const QString question =
        tr("将删除 PDFer 的用户桌面项，并从 PDF 的关联列表中移除。\n"
           "已有的 PDF 文件不会被删除或修改。是否继续？");
#endif

    const QMessageBox::StandardButton answer =
        QMessageBox::question(
            this,
            tr("取消 PDF 文件类型注册"),
            question,
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);

    if (answer != QMessageBox::Yes)
        return;

    QString error;

    if (!PDFerFileType::unregisterPdfType(error)) {
        QMessageBox::critical(
            this,
            tr("取消注册失败"),
            error);
        return;
    }

    statusBar()->showMessage(tr("已取消 PDF 文件类型注册"), 5000);
}

void PdfMainWindow::onSetDefaultPdfApp()
{
    // 系统的「打开方式」对话框只列出已注册的程序，先确保注册存在。
    QString error;

    if (!PDFerFileType::registerPdfType(
            QCoreApplication::applicationFilePath(),
            ensurePdfIconFile(),
            error)) {
        QMessageBox::critical(
            this,
            tr("注册 PDF 文件类型失败"),
            tr("无法写入当前用户注册表：\n%1").arg(error));
        return;
    }

    if (!PDFerFileType::openWithDialog(error)) {
        if (error == tr("已取消")) {
            statusBar()->showMessage(tr("已取消设置默认程序"), 3000);
            return;
        }

#ifdef Q_OS_WIN
        const QString hint =
            tr("也可以在 Windows「设置 → 应用 → 默认应用」中"
               "手动为 .pdf 选择 PDFer。");
#elif defined(Q_OS_MACOS)
        const QString hint =
            tr("也可以在 Finder 中右键 PDF 文件 → 显示简介 → 打开方式，"
               "选择 PDFer 并点「全部更改」。");
#else
        const QString hint =
            tr("也可以在系统设置的「默认应用」中手动为 PDF 选择 PDFer。");
#endif
        QMessageBox::critical(
            this,
            tr("无法设置默认程序"),
            tr("%1\n\n%2").arg(error, hint));
        return;
    }

    statusBar()->showMessage(tr("已完成默认程序选择"), 5000);
}

void PdfMainWindow::onUserGuide()
{
    if (m_userGuide) {
        m_userGuide->showNormal();
        m_userGuide->raise();
        m_userGuide->activateWindow();
        return;
    }

    auto* dialog = new QDialog(this);
    m_userGuide = dialog;
    dialog->setObjectName(QStringLiteral("ReaderUserGuideDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("PDFer 用户说明书"));
    dialog->resize(780, 670);

    auto* layout = new QVBoxLayout(dialog);
    auto* browser = new QTextBrowser(dialog);
    browser->setAccessibleName(tr("用户说明书正文"));
    browser->setOpenExternalLinks(false);
    browser->setSource(QUrl(Reader::usesEnglish() ? QStringLiteral("qrc:/help/user-guide.en.html")
                                                : QStringLiteral("qrc:/help/user-guide.zh_CN.html")));
    layout->addWidget(browser);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    buttons->button(QDialogButtonBox::Close)->setText(tr("关闭"));
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QWidget::close);
    layout->addWidget(buttons);
    dialog->show();
}

void PdfMainWindow::onAbout()
{
    AboutDialog dialog(this);
    dialog.exec();
}

#ifdef PDFER_WITH_MUPDF
namespace {

QString pdfPathKey(const QString& path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    QString key = canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    key = key.toCaseFolded();
#endif
    return key;
}

}

Reader::PdfEditSession* PdfMainWindow::editSession(const QString& title)
{
    if (m_editSession) {
        if (m_previewRevision != m_editSession->revision() && !refreshEditPreview(currentPage()))
            return nullptr;
        return m_editSession.get();
    }
    if (!sourceUnchanged(title))
        return nullptr;

    QString error;
    auto session = std::make_unique<Reader::PdfEditSession>();
    if (!session->open(m_filePath, m_password, &error, true)) {
        QMessageBox::warning(this, title, error);
        return nullptr;
    }
    if (!sourceUnchanged(title))
        return nullptr;
    m_editSession = std::move(session);
    return m_editSession.get();
}

bool PdfMainWindow::refreshEditPreview(int page, bool preserveScroll)
{
    updateEditState();
    QString error;
    const QByteArray bytes = m_editSession->documentBytes(&error);
    if (bytes.isEmpty()) {
        QMessageBox::warning(this, tr("无法更新编辑预览"), error);
        return false;
    }

    auto* next = new QPdfDocument(this);
    auto* buffer = new QBuffer(next);
    buffer->setData(bytes);
    buffer->open(QIODevice::ReadOnly);
    next->setPassword(m_password);
    next->load(buffer);
    if (next->status() != QPdfDocument::Status::Ready || next->pageCount() <= 0) {
        const auto code = next->error();
        delete next;
        QMessageBox::warning(this, tr("无法更新编辑预览"),
                             tr("无法显示当前修改（错误 %1）。可保存副本后重新打开。").arg(int(code)));
        return false;
    }

    const auto* navigator = m_view->pageNavigator();
    const QPoint scroll(m_view->horizontalScrollBar()->value(), m_view->verticalScrollBar()->value());
    if (preserveScroll)
        page = currentPage();
    const QPointF location = page == currentPage() ? navigator->currentLocation() : QPointF();
    const qreal zoom = navigator->currentZoom();
    const auto zoomMode = m_view->zoomMode();
    const qreal zoomFactor = m_view->zoomFactor();

    auto* previous = m_doc;
    m_searchDelay->stop();
    m_searchScan->stop();
    m_selectedSearchResult = QModelIndex();
    m_view->setSearchModel(nullptr);
    m_searchModel->setSearchString(QString());
    m_doc = next;
    m_view->setDocument(m_doc);
    m_searchModel->setDocument(m_doc);
    m_navigation->setDocument(m_doc);
    delete previous;

    const int total = m_doc->pageCount();
    {
        const QSignalBlocker blocker(m_pageSpin);
        m_pageSpin->setRange(1, total);
    }
    m_pageTotal->setText(tr(" / %1 ").arg(total));
    m_view->setZoomFactor(zoomFactor);
    m_view->setZoomMode(zoomMode);
    page = qBound(0, page, total - 1);
    jumpToPage(page, location, zoom);
    if (preserveScroll) {
        m_view->horizontalScrollBar()->setValue(scroll.x());
        m_view->verticalScrollBar()->setValue(scroll.y());
    }
    onPageNumberChanged(preserveScroll ? currentPage() : page);
    onSearchTextChanged(m_searchEdit->text());
    m_jumpToFirstMatch = false;

    m_previewBytes = bytes;
    m_previewRevision = m_editSession->revision();
    reloadAnnotations();
    statusBar()->showMessage(hasUnsavedChanges() ? tr("有未保存的修改，可按 Ctrl+S 保存。")
                                                : tr("已回到保存时的版本。"), 3500);
    return true;
}

void PdfMainWindow::updateEditState()
{
    const bool dirty = hasUnsavedChanges();
    m_saveAction->setEnabled(m_loaded && dirty);
    m_undoEditAction->setEnabled(m_editSession && m_editSession->canUndo());
    m_redoEditAction->setEnabled(m_editSession && m_editSession->canRedo());
    setWindowTitle(tr("PDF 查看器 — %1%2").arg(m_displayName, dirty ? QStringLiteral(" *") : QString()));
    emit documentStateChanged();
}

void PdfMainWindow::onUndoEdit()
{
    stepEditHistory(false);
}

void PdfMainWindow::onRedoEdit()
{
    stepEditHistory(true);
}

void PdfMainWindow::stepEditHistory(bool redo)
{
    if (!m_editSession || m_busy || !(redo ? m_editSession->canRedo() : m_editSession->canUndo()))
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    QString error;
    const bool restored = redo ? m_editSession->redo(&error) : m_editSession->undo(&error);
    if (!restored) {
        QMessageBox::warning(this, redo ? tr("重做失败") : tr("撤销失败"), error);
        return;
    }
    if (refreshEditPreview(currentPage(),
                           m_inkAction->isChecked() || m_moveAnnotationAction->isChecked()))
        statusBar()->showMessage(redo ? tr("已重做上一步修改。") : tr("已撤销上一步修改。"), 3500);
}

void PdfMainWindow::onSave()
{
    if (!hasUnsavedChanges() || m_busy)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    saveEdits(false);
}

bool PdfMainWindow::saveEdits(bool choosePath)
{
    QString destination = m_filePath;
    if (choosePath || !m_editWorkingCopy) {
        const QFileInfo current(m_filePath);
        const QString name = current.completeBaseName() + QStringLiteral("-edited.pdf");
        QFileDialog output(this, tr("保存编辑副本"), current.dir().filePath(name),
                           tr("PDF 文件 (*.pdf)"));
        output.setAcceptMode(QFileDialog::AcceptSave);
        output.setDefaultSuffix(QStringLiteral("pdf"));
        if (output.exec() != QDialog::Accepted)
            return false;
        destination = output.selectedFiles().constFirst();
    }
    const QString destinationKey = pdfPathKey(destination);
    if (destinationKey == pdfPathKey(m_filePath) && !sourceUnchanged(tr("无法保存 PDF")))
        return false;
    const auto readers = window()->findChildren<PdfMainWindow*>();
    for (const auto* reader : readers) {
        if (reader != this && destinationKey == pdfPathKey(reader->filePath())) {
            QMessageBox::warning(this, tr("无法保存 PDF"), tr("目标 PDF 已在另一个标签页中打开。"));
            return false;
        }
    }

    QString error;
    if (!m_editSession->saveCopy(destination, &error)) {
        QMessageBox::warning(this, tr("保存失败"), error);
        return false;
    }

    m_filePath = QFileInfo(destination).absoluteFilePath();
    m_displayName = QFileInfo(m_filePath).fileName();
    rememberSource();
    m_editWorkingCopy = true;
    m_editSession->setWorkingPath(m_filePath);
    m_savedRevision = m_editSession->revision();
    updateEditState();
    statusBar()->showMessage(tr("已保存到 %1").arg(m_filePath), 4500);
    return true;
}

bool PdfMainWindow::openForOperation(Reader::PdfDocumentOperations& operation, const QString& title)
{
    QString error;
    if (m_editSession && m_previewRevision != m_editSession->revision()
        && !refreshEditPreview(currentPage()))
        return false;
    if (!m_previewBytes.isEmpty()) {
        if (operation.openData(m_previewBytes, m_password, error))
            return true;
    } else {
        if (!sourceUnchanged(title))
            return false;
        if (operation.open(m_filePath, m_password, error) && operation.pageCount() == m_doc->pageCount())
            return sourceUnchanged(title);
    }

    if (error.isEmpty())
        error = tr("文件已被修改。请重新打开文档后再试。");
    QMessageBox::warning(this, title, error);
    return false;
}

void PdfMainWindow::onPrint()
{
    if (!m_loaded || m_busy)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    Reader::PdfDocumentOperations operation;
    if (!openForOperation(operation, tr("无法打印")))
        return;
    if (!operation.canPrint()) {
        QMessageBox::warning(this, tr("无法打印"), tr("文档禁止打印。"));
        return;
    }
    Reader::printDocument(this, operation, currentPage(), m_displayName);
}

void PdfMainWindow::onCopySelection()
{
    const QString text = m_view->selectedText();
    if (!m_loaded || m_busy || text.isEmpty())
        return;

    QScopedValueRollback<bool> busy(m_busy, true);
    Reader::PdfDocumentOperations operation;
    if (!openForOperation(operation, tr("无法复制文本")))
        return;
    if (!operation.canCopy()) {
        statusBar()->showMessage(tr("此 PDF 限制了文本复制"), 5000);
        return;
    }
    QApplication::clipboard()->setText(text);
    statusBar()->showMessage(tr("已复制所选文本"), 3500);
}

void PdfMainWindow::onCopyPage()
{
    if (!m_loaded || m_busy)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    Reader::PdfDocumentOperations operation;
    if (!openForOperation(operation, tr("无法复制文本")))
        return;

    QString error;
    const QString text = operation.pageText(currentPage(), error);
    if (!error.isEmpty()) {
        QMessageBox::warning(this, tr("无法复制文本"), error);
    } else if (text.trimmed().isEmpty()) {
        statusBar()->showMessage(tr("当前页没有可复制的文字"), 3500);
    } else {
        QApplication::clipboard()->setText(text);
        statusBar()->showMessage(tr("已复制第 %1 页文本").arg(currentPage() + 1), 3500);
    }
}

void PdfMainWindow::reloadAnnotations()
{
    if (!m_loaded || (!m_annotations->isVisible() && !m_moveAnnotationAction->isChecked()))
        return;
    m_annotationsToMove.clear();
    auto* session = m_editSession.get();
    if (!session)
        session = editSession(tr("无法打开注解面板"));
    if (!session) {
        m_annotations->setError(tr("无法读取此 PDF 的注解。"));
        m_view->showAnnotation(-1, {});
        return;
    }

    QString error;
    QList<Reader::PdfAnnotation> annotations = session->annotations(&error);
    if (!error.isEmpty()) {
        m_annotations->setError(error);
        m_view->showAnnotation(-1, {});
        return;
    }
    m_annotations->setAnnotations(std::move(annotations), session->canAnnotate(),
                                  session->canExtract());
    if (m_annotations->isVisible())
        locateSelectedAnnotation(false);
}

void PdfMainWindow::exportAnnotationSummary()
{
    if (m_busy || !m_loaded || !m_editSession || !m_editSession->canExtract())
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    const QFileInfo current(m_filePath);
    const QString name = current.completeBaseName() + QStringLiteral("-annotations.json");
    QFileDialog output(this, tr("导出注解摘要"), current.dir().filePath(name), tr("JSON 文件 (*.json)"));
    output.setAcceptMode(QFileDialog::AcceptSave);
    output.setDefaultSuffix(QStringLiteral("json"));
    if (output.exec() != QDialog::Accepted)
        return;

    const QString destination = output.selectedFiles().constFirst();
    const QString destinationKey = pdfPathKey(destination);
    const auto readers = window()->findChildren<PdfMainWindow*>();
    if (destinationKey == pdfPathKey(m_filePath) ||
        std::any_of(readers.cbegin(), readers.cend(), [&destinationKey](const PdfMainWindow* reader) {
            return destinationKey == pdfPathKey(reader->filePath());
        })) {
        QMessageBox::warning(this, tr("无法导出注解"), tr("导出目标与已打开的 PDF 相同。"));
        return;
    }
    QString error;
    if (!m_annotations->exportSummary(destination, error)) {
        QMessageBox::warning(this, tr("无法导出注解"), error);
        return;
    }
    statusBar()->showMessage(tr("已导出注解摘要：%1").arg(QDir::toNativeSeparators(destination)), 4500);
}

void PdfMainWindow::selectPageAnnotation(int page, QPointF position)
{
    if (m_busy || !m_editSession || !m_annotations->isVisible())
        return;
    const auto toView = annotationToView(page);
    if (!toView)
        return;
    if (m_annotations->selectAt(page, toView->inverted().map(position)))
        locateSelectedAnnotation(false);
    else
        m_view->showAnnotation(-1, {});
}

void PdfMainWindow::setAnnotationMoveMode(bool enabled)
{
    m_moveAnnotationAction->setChecked(enabled);
    m_annotationsToMove.clear();
    if (!enabled) {
        m_view->setAnnotationMoveMode(false);
        m_view->showAnnotation(-1, {});
        statusBar()->clearMessage();
        return;
    }
    if (!m_loaded || m_busy) {
        m_moveAnnotationAction->setChecked(false);
        return;
    }
    QScopedValueRollback<bool> busy(m_busy, true);
    const auto* session = editSession(tr("无法移动注解"));
    if (!session || !session->canAnnotate()) {
        m_moveAnnotationAction->setChecked(false);
        if (session)
            statusBar()->showMessage(tr("此 PDF 限制了注解操作。"), 3500);
        return;
    }
    m_view->cancelPlacement();
    endTextMarkup();
    m_view->setAnnotationMoveMode(true);
    reloadAnnotations();
    statusBar()->showMessage(tr("点击选择单项，或从空白处拖出选框。拖动选框内区域可一起移动，按 Esc 退出。"));
}

void PdfMainWindow::selectAnnotationToMove(int page, QPointF position, QSizeF hitMargin)
{
    m_annotationsToMove.clear();
    m_view->showAnnotation(-1, {});
    if (m_busy || !m_editSession || m_previewRevision != m_editSession->revision())
        return;

    const auto toView = annotationToView(page);
    if (!toView) {
        m_annotations->selectMovableAt(-1, {}, {});
        return;
    }
    const QTransform toPage = toView->inverted();
    const QSizeF margin(hitMargin.width() * toPage.m11(), hitMargin.height() * toPage.m22());
    const auto* item = m_annotations->selectMovableAt(page, toPage.map(position), margin);
    if (item) {
        m_annotationsToMove.append(item->ref);
        m_view->showAnnotationSelection(page, {toView->mapRect(item->bounds)});
    }
}

void PdfMainWindow::selectAnnotationsInArea(int page, const QRectF& area)
{
    if (m_busy || !m_editSession || m_previewRevision != m_editSession->revision())
        return;
    const auto toView = annotationToView(page);
    if (!toView)
        return;

    const QTransform toPage = toView->inverted();
    const QRectF viewPage(QPointF(), m_doc->pagePointSize(page));
    m_annotationsToMove = m_annotations->selectMovableIn(page, toPage.mapRect(area),
                                                        toPage.mapRect(viewPage));
    showMoveSelection(page, *toView);
    if (m_annotationsToMove.size() > 1)
        statusBar()->showMessage(tr("已选中 %1 项，拖动选框内任意位置可一起移动。")
                                     .arg(m_annotationsToMove.size()), 4000);
}

void PdfMainWindow::showMoveSelection(int page, const QTransform& toView)
{
    QList<QRectF> bounds;
    bounds.reserve(m_annotationsToMove.size());
    for (const auto& ref : std::as_const(m_annotationsToMove)) {
        if (const auto* item = m_annotations->annotation(ref))
            bounds.append(toView.mapRect(item->bounds));
    }
    m_view->showAnnotationSelection(page, std::move(bounds));
}

void PdfMainWindow::movePageAnnotation(int page, QPointF delta)
{
    if (m_busy || m_annotationsToMove.isEmpty() || !m_editSession
        || m_annotationsToMove.first().page != page
        || m_previewRevision != m_editSession->revision())
        return;
    const auto refs = m_annotationsToMove;
    QScopedValueRollback<bool> busy(m_busy, true);
    const auto toView = annotationToView(page);
    if (!toView)
        return;
    QString error;
    const QPointF offset = toView->inverted().map(delta);
    const auto revision = m_editSession->revision();
    if (!m_editSession->moveAnnotations(refs, offset, &error)) {
        QMessageBox::warning(this, tr("无法移动注解"), error);
        return;
    }
    if (m_editSession->revision() == revision || !refreshEditPreview(page, true))
        return;
    m_annotationsToMove = refs;
    showMoveSelection(page, *toView);
    statusBar()->showMessage(tr("已移动 %1 项，可按 %2 撤销。").arg(refs.size())
        .arg(m_undoEditAction->shortcut().toString(QKeySequence::NativeText)), 3500);
}

std::optional<QTransform> PdfMainWindow::annotationToView(int page) const
{
    if (!m_editSession || page < 0 || page >= m_doc->pageCount())
        return std::nullopt;
    QString error;
    const QSizeF pageSize = m_editSession->pageSize(page, &error);
    const QSizeF viewSize = m_doc->pagePointSize(page);
    if (pageSize.isEmpty() || viewSize.isEmpty())
        return std::nullopt;
    return QTransform::fromScale(viewSize.width() / pageSize.width(),
                                 viewSize.height() / pageSize.height());
}

QRectF PdfMainWindow::showAnnotationBounds(int page, const QRectF& pageBounds)
{
    const auto toView = annotationToView(page);
    const QRectF bounds = toView ? toView->mapRect(pageBounds) : QRectF();
    m_view->showAnnotation(page, bounds);
    return bounds;
}

void PdfMainWindow::locateSelectedAnnotation(bool navigate)
{
    const auto* item = m_annotations->selectedAnnotation();
    if (!item || !m_editSession) {
        m_view->showAnnotation(-1, {});
        return;
    }

    const int page = item->ref.page;
    const QRectF bounds = showAnnotationBounds(page, m_annotations->selectedBounds());
    if (navigate) {
        const QPointF target = bounds.isEmpty() ? QPointF()
            : QPointF(qMax(0.0, bounds.left() - 16), qMax(0.0, bounds.top() - 16));
        jumpToPage(page, target);
    }
}

void PdfMainWindow::changeSelectedAnnotation(AnnotationAction action)
{
    const auto* selected = m_annotations->selectedAnnotation();
    if (m_busy || !selected || !m_editSession)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    const Reader::PdfAnnotation item = *selected;

    bool changed = false;
    QString error;
    switch (action) {
    case AnnotationAction::Edit: {
        QString author = item.author;
        QString text = item.contents;
        if (!Reader::editAnnotationText(this, tr("编辑注解"), &author, &text, false)
            || (author == item.author && text == item.contents))
            return;
        changed = m_editSession->editAnnotation(item.ref, author, text, &error);
        break;
    }
    case AnnotationAction::Reply: {
        QString author = m_annotationAuthor;
        QString text;
        if (!Reader::editAnnotationText(this, tr("回复注解"), &author, &text, true))
            return;
        changed = m_editSession->replyToAnnotation(item.ref, author, text, &error);
        if (changed)
            m_annotationAuthor = author;
        break;
    }
    case AnnotationAction::Color: {
        const QColor color = QColorDialog::getColor(item.color, this, tr("更改注解颜色"));
        if (!color.isValid() || color == item.color)
            return;
        changed = m_editSession->colorAnnotation(item.ref, color, &error);
        break;
    }
    case AnnotationAction::Delete:
        changed = m_editSession->deleteAnnotation(item.ref, &error);
        break;
    }
    if (!changed) {
        QMessageBox::warning(this, tr("无法修改注解"), error);
        return;
    }
    refreshEditPreview(currentPage());
}

void PdfMainWindow::onAddNote()
{
    beginAnnotationPlacement(Placement::Note);
}

bool PdfMainWindow::beginAnnotationDrawing(SelectablePdfView::Drawing drawing)
{
    if (!m_loaded || m_busy)
        return false;
    QScopedValueRollback<bool> busy(m_busy, true);
    const auto title = tr("无法添加标记");
    auto* session = editSession(title);
    if (!session)
        return false;
    if (!session->canAnnotate()) {
        QMessageBox::warning(this, title, tr("此 PDF 限制了注解。"));
        return false;
    }
    if (m_moveAnnotationAction->isChecked())
        setAnnotationMoveMode(false);
    m_view->cancelPlacement();
    endTextMarkup();
    const bool ink = drawing == SelectablePdfView::Drawing::Ink;
    m_inkAction->setChecked(ink);
    if (ink) {
        m_view->beginDrawing(drawing, m_inkColor, m_inkWidth);
        statusBar()->showMessage(tr("拖动手绘，点击画点。按 Esc 结束手绘。"));
    } else {
        m_view->beginDrawing(drawing, m_markupColor.isValid() ? m_markupColor : QColor(190, 35, 47));
        statusBar()->showMessage(tr("在页面上拖动绘制，按 Esc 取消。"));
    }
    return true;
}

void PdfMainWindow::applyAnnotationDrawing(int page, SelectablePdfView::Drawing drawing,
                                          const QPolygonF& points, const QColor& color, qreal width)
{
    statusBar()->clearMessage();
    if (!m_loaded || m_busy || !m_editSession)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);

    QString error;
    const QSizeF pageSize = m_editSession->pageSize(page, &error);
    const QSizeF viewSize = m_doc->pagePointSize(page);
    if (pageSize.isEmpty() || viewSize.isEmpty())
        return;
    const auto toPage = QTransform::fromScale(pageSize.width() / viewSize.width(),
                                              pageSize.height() / viewSize.height());
    using Drawing = Reader::PdfEditSession::Drawing;
    Drawing type = Drawing::Rectangle;
    switch (drawing) {
    case SelectablePdfView::Drawing::Rectangle: break;
    case SelectablePdfView::Drawing::Ellipse: type = Drawing::Ellipse; break;
    case SelectablePdfView::Drawing::Ink: type = Drawing::Ink; break;
    }
    QPolygonF mapped;
    for (const auto& point : points) {
        const auto p = toPage.map(point);
        mapped.append(QPointF(qBound(0.0, p.x(), pageSize.width()),
                              qBound(0.0, p.y(), pageSize.height())));
    }
    if (!m_editSession->addDrawing(page, type, mapped, color, &error, width)) {
        QMessageBox::warning(this, tr("无法添加标记"), error);
        return;
    }
    if (refreshEditPreview(page, type == Drawing::Ink) && type == Drawing::Ink)
        statusBar()->showMessage(tr("可继续手绘，按 %1 撤销，按 Esc 结束。")
            .arg(m_undoEditAction->shortcut().toString(QKeySequence::NativeText)));
}

void PdfMainWindow::beginAnnotationPlacement(Placement placement)
{
    if (!m_loaded || m_busy)
        return;
    if (m_moveAnnotationAction->isChecked())
        setAnnotationMoveMode(false);
    m_view->cancelPlacement();
    endTextMarkup();
    m_placement = placement;
    m_view->beginPlacement();
    statusBar()->showMessage(placement == Placement::Text
        ? tr("在页面上点击文字起始位置，按 Esc 取消。")
        : tr("在页面上点击放置位置，按 Esc 取消。"));
}

void PdfMainWindow::onAddFreeText()
{
    beginAnnotationPlacement(Placement::Text);
}

void PdfMainWindow::onAddStamp()
{
    beginAnnotationPlacement(Placement::Stamp);
}

void PdfMainWindow::onInsertImage()
{
    beginAnnotationPlacement(Placement::Image);
}

void PdfMainWindow::onPlaceAnnotation(int page, const QPointF& position)
{
    const Placement placement = m_placement;
    m_placement = Placement::None;
    statusBar()->clearMessage();
    if (placement == Placement::None || m_busy)
        return;

    QScopedValueRollback<bool> busy(m_busy, true);
    const bool editingImage = placement == Placement::Image;
    const QString title = editingImage ? tr("无法插入图片") : tr("无法添加批注");
    auto* session = editSession(title);
    if (!session)
        return;
    if (editingImage ? !session->canEdit() : !session->canAnnotate()) {
        QMessageBox::warning(this, title, editingImage ? tr("文档限制了页面内容编辑。")
            : tr("文档限制了批注，或含有签名字段、认证或使用权限。"));
        return;
    }
    QString error;
    const QSizeF size = session->pageSize(page, &error);
    if (size.isEmpty()) {
        QMessageBox::warning(this, title, error);
        return;
    }
    const QSizeF qtSize = m_doc->pagePointSize(page);
    if (qtSize.isEmpty())
        return;
    const QPointF point(position.x() * size.width() / qtSize.width(),
                        position.y() * size.height() / qtSize.height());
    const auto positionRect = [&](const QSizeF& box) {
        return QRectF(QPointF(qBound(0.0, point.x(), size.width() - box.width()),
                              qBound(0.0, point.y(), size.height() - box.height())), box);
    };

    bool applied = false;
    if (placement == Placement::Note) {
        QString author = m_annotationAuthor;
        QString text;
        if (!Reader::editAnnotationText(this, tr("第 %1 页 · 添加便笺批注").arg(page + 1),
                                        &author, &text, true))
            return;
        const QPointF relative(qBound(0.0, position.x() / qtSize.width(), 1.0),
                               qBound(0.0, position.y() / qtSize.height(), 1.0));
        applied = session->addNote(page, relative, author, text, &error);
        if (applied)
            m_annotationAuthor = author;
    } else if (placement == Placement::Stamp || editingImage) {
        const QString imagePath = QFileDialog::getOpenFileName(
            this, editingImage ? tr("选择图片") : tr("选择印章图像"),
            QFileInfo(m_filePath).absolutePath(), tr("图片 (*.png *.jpg *.jpeg)"));
        if (imagePath.isEmpty())
            return;
        QImageReader reader(imagePath);
        reader.setAutoTransform(true);
        const QSize dimensions = reader.size();
        if (dimensions.isEmpty() || qint64(dimensions.width()) * dimensions.height()
                                         > 16'000'000) {
            QMessageBox::warning(this, title, tr("图像无效或超过 1600 万像素。"));
            return;
        }
        const QImage image = reader.read();
        if (image.isNull()) {
            QMessageBox::warning(this, title, reader.errorString());
            return;
        }
        bool ok = false;
        const int width = QInputDialog::getInt(this, editingImage ? tr("图片大小") : tr("印章大小"),
            tr("宽度（点）"), editingImage ? 144 : 96, 8, 1200, 1, &ok);
        if (!ok)
            return;
        const QSizeF available(qMin(qreal(width), size.width()), size.height());
        const QSizeF box = QSizeF(image.size()).scaled(available, Qt::KeepAspectRatio);
        applied = editingImage
            ? session->addPageImage(page, positionRect(box), image, &error)
            : session->addStamp(page, positionRect(box), image, &error);
    } else {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("页上文字批注"));
        auto* form = new QFormLayout(&dialog);
        auto* text = new QPlainTextEdit(&dialog);
        text->setAccessibleName(tr("批注文字"));
        text->setPlaceholderText(tr("输入要写在 PDF 页面上的文字"));
        form->addRow(tr("文字"), text);
        auto* fontSize = new QSpinBox(&dialog);
        fontSize->setRange(6, 96);
        fontSize->setValue(16);
        form->addRow(tr("字号（点）"), fontSize);
        QColor color(192, 0, 0);
        auto* swatch = new QPushButton(color.name(), &dialog);
        form->addRow(tr("文字颜色"), swatch);
        connect(swatch, &QPushButton::clicked, &dialog, [&]() {
            const QColor chosen = QColorDialog::getColor(color, &dialog, tr("选择文字颜色"));
            if (chosen.isValid()) {
                color = chosen;
                swatch->setText(color.name());
            }
        });
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                             &dialog);
        form->addRow(buttons);
        auto* accept = buttons->button(QDialogButtonBox::Ok);
        accept->setEnabled(false);
        connect(text, &QPlainTextEdit::textChanged, &dialog, [=]() {
            accept->setEnabled(!text->toPlainText().trimmed().isEmpty());
        });
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        text->setFocus();
        if (dialog.exec() != QDialog::Accepted)
            return;

        QFont font;
        font.setFamily(QStringLiteral("Helvetica"));
        font.setPixelSize(fontSize->value() + 2);
        const QString annotation = text->toPlainText().trimmed();
        if (annotation.size() > 4096) {
            QMessageBox::warning(this, title, tr("批注文字过长，请缩短后再试。"));
            return;
        }
        const auto paragraphs = annotation.split(u'\n');
        const QFontMetricsF metrics(font);
        qreal width = 0;
        for (const QString& paragraph : paragraphs)
            width = qMax(width, metrics.horizontalAdvance(paragraph));
        width = qMin(qMin(300.0, size.width()), width + 12);
        int lines = 0;
        for (const QString& paragraph : paragraphs) {
            QTextLayout layout(paragraph, font);
            layout.beginLayout();
            int paragraphLines = 0;
            for (QTextLine line = layout.createLine(); line.isValid();
                 line = layout.createLine()) {
                line.setLineWidth(qMax(1.0, width - 12));
                ++paragraphLines;
            }
            layout.endLayout();
            lines += qMax(1, paragraphLines);
        }
        const qreal height = lines * fontSize->value() * 1.45 + 8;
        if (height > size.height() || width < fontSize->value()) {
            QMessageBox::warning(this, title, tr("文字超出页面可用区域，请缩短文字或减小字号。"));
            return;
        }
        applied = session->addFreeText(page, positionRect(QSizeF(width, height)), annotation,
                                      color, fontSize->value(), &error);
    }
    if (!applied) {
        QMessageBox::warning(this, title, error);
        return;
    }

    const bool wroteText = placement == Placement::Text;
    if (refreshEditPreview(page, wroteText) && wroteText) {
        focusDocument();
        statusBar()->showMessage(tr("已写入文字，可按 %1 撤销。")
            .arg(m_undoEditAction->shortcut().toString(QKeySequence::NativeText)), 3500);
    }
}

void PdfMainWindow::onExportCurrentPage()
{
    if (!m_loaded || m_busy)
        return;
    const int page = currentPage();
    QString path;
    {
        QScopedValueRollback<bool> busy(m_busy, true);
        const QString title = tr("无法导出页面");
        const QFileInfo input(m_filePath);
        QFileDialog output(this, tr("导出当前页为 PDF"),
            input.absoluteDir().filePath(tr("%1-page-%2.pdf").arg(input.completeBaseName())
                                             .arg(page + 1)),
            tr("PDF 文件 (*.pdf)"));
        output.setAcceptMode(QFileDialog::AcceptSave);
        output.setDefaultSuffix(QStringLiteral("pdf"));
        if (output.exec() != QDialog::Accepted)
            return;

        auto* session = editSession(title);
        if (!session)
            return;
        QString error;
        path = output.selectedFiles().constFirst();
        if (!session->extractPages({page}, path, &error)) {
            QMessageBox::warning(this, title, error);
            return;
        }
    }
    statusBar()->showMessage(tr("已导出第 %1 页：%2").arg(page + 1).arg(path), 5000);
    emit openRequested(path, 0);
}

void PdfMainWindow::onMergePdfs()
{
    if (m_busy)
        return;
    QString path;
    {
        QScopedValueRollback<bool> busy(m_busy, true);
        path = Reader::mergePdfFiles(this, QFileInfo(m_filePath).absolutePath());
    }
    if (!path.isEmpty())
        emit openRequested(path, 0);
}

void PdfMainWindow::onPageManager()
{
    if (!m_loaded || m_busy)
        return;
    QScopedValueRollback<bool> busy(m_busy, true);
    const QString title = tr("无法编辑");
    auto* session = editSession(title);
    if (!session)
        return;
    if (!session->canEdit()) {
        QMessageBox::warning(this, title, tr("文档限制了页面编辑，或含有签名 / 认证信息。"));
        return;
    }

    const quint64 before = session->revision();
    Reader::PageManagerDialog dialog(*session, this, currentPage());
    dialog.exec();
    if (session->revision() != before)
        refreshEditPreview(dialog.focusedPage());
}

void PdfMainWindow::applyMarkupToSelection(Reader::PdfEditSession::Markup markup)
{
    if (!m_loaded || m_busy)
        return;

    QScopedValueRollback<bool> busy(m_busy, true);
    const QString title = tr("无法添加批注");
    auto* session = editSession(title);
    if (!session)
        return;
    if (!session->canAnnotate()) {
        QMessageBox::warning(this, title, tr("文档限制了批注，或含有签名字段、认证或使用权限。"));
        return;
    }

    QString error;
    QVector<QPolygonF> quads;
    const int page = m_view->selectionPage();
    const QList<QPolygonF> bounds = m_view->selectionBounds();
    if (page < 0 || bounds.isEmpty()) {
        if (m_moveAnnotationAction->isChecked())
            setAnnotationMoveMode(false);
        m_view->beginTextMarkup();
        m_activeMarkup = markup;
        statusBar()->showMessage(tr("在页面上拖动以选择文字，按 Esc 退出标记。"));
        return;
    }
    if (m_activeMarkup)
        m_activeMarkup = markup;

    using Markup = Reader::PdfEditSession::Markup;
    QColor color = m_markupColor;
    if (!color.isValid()) {
        switch (markup) {
        case Markup::Highlight: color = QColor(255, 214, 0); break;
        case Markup::Underline: color = QColor(30, 120, 255); break;
        case Markup::StrikeOut: color = QColor(190, 35, 47); break;
        case Markup::Squiggly: color = QColor(24, 130, 100); break;
        }
    }
    const double opacity = markup == Markup::Highlight ? 0.4 : 1.0;
    if (!session->mapQtQuadsToPdf(page, bounds, &quads, &error)
        || !session->addMarkup(page, quads, markup, color, opacity, {}, m_annotationAuthor, &error)) {
        QMessageBox::warning(this, title, error);
        return;
    }
    if (refreshEditPreview(page) && m_activeMarkup)
        statusBar()->showMessage(tr("已添加注解。继续选择文字，或按 Esc 退出标记。"));
}

void PdfMainWindow::endTextMarkup()
{
    m_view->endTextMarkup();
    m_activeMarkup.reset();
}

void PdfMainWindow::onHighlightSelection()
{
    applyMarkupToSelection(Reader::PdfEditSession::Markup::Highlight);
}

void PdfMainWindow::onUnderlineSelection()
{
    applyMarkupToSelection(Reader::PdfEditSession::Markup::Underline);
}

void PdfMainWindow::onStrikeOutSelection()
{
    applyMarkupToSelection(Reader::PdfEditSession::Markup::StrikeOut);
}

void PdfMainWindow::onSquigglySelection()
{
    applyMarkupToSelection(Reader::PdfEditSession::Markup::Squiggly);
}

void PdfMainWindow::onExportMarkdown()
{
    if (!m_loaded || m_filePath.isEmpty() || m_busy)
        return;

    QScopedValueRollback<bool> busy(m_busy, true);

    const QFileInfo pdfInfo(m_filePath);
    const QString suggestedName =
        pdfInfo.completeBaseName() + QStringLiteral(".md");

    Reader::OcrOptions ocr;
    Reader::MarkdownExportOptions markdownOptions;
    {
        QDialog optionsDialog(this);
        optionsDialog.setWindowTitle(tr("导出选项"));
        auto* layout = new QVBoxLayout(&optionsDialog);

#ifdef PDFER_HAVE_MUPDF_OCR
        auto* ocrCheck = new QCheckBox(tr("对扫描页启用 OCR（Tesseract）"), &optionsDialog);
        ocrCheck->setToolTip(tr("没有文字层的页面会被渲染并经 Tesseract 识别，速度较慢"));
        layout->addWidget(ocrCheck);
        auto* languageCombo = new QComboBox(&optionsDialog);
        languageCombo->addItem(tr("中文 + 英文"), QStringLiteral("chi_sim+eng"));
        languageCombo->addItem(tr("英文"), QStringLiteral("eng"));
        auto* form = new QFormLayout;
        form->addRow(tr("OCR 语言"), languageCombo);
        layout->addLayout(form);
        languageCombo->setEnabled(false);
        connect(ocrCheck, &QCheckBox::toggled, languageCombo, &QWidget::setEnabled);
#endif

        auto* textOptions = new QWidget(&optionsDialog);
        auto* textLayout = new QVBoxLayout(textOptions);
        textLayout->setContentsMargins(0, 0, 0, 0);
        auto addOption = [textOptions, textLayout](const QString& label, bool checked) {
            auto* option = new QCheckBox(label, textOptions);
            option->setChecked(checked);
            textLayout->addWidget(option);
            return option;
        };
        auto* manifest = addOption(tr("导出转换清单（JSON）"), markdownOptions.manifest);
        auto* images = addOption(tr("提取内嵌图片"), markdownOptions.images);
        auto* tables = addOption(tr("提取表格"), markdownOptions.tables);
        auto* toc = addOption(tr("生成目录"), markdownOptions.tableOfContents);
        auto* chrome = addOption(tr("保留重复的页眉和页脚"), markdownOptions.keepChrome);
        auto* breaks = addOption(tr("插入分页分隔线"), markdownOptions.pageBreaks);
        auto* preview = addOption(tr("为扫描页和空白页生成整页预览"), markdownOptions.renderEmptyPages);
        layout->addWidget(textOptions);
#ifdef PDFER_HAVE_MUPDF_OCR
        connect(ocrCheck, &QCheckBox::toggled, textOptions, [textOptions](bool enabled) {
            textOptions->setDisabled(enabled);
        });
#endif

        auto* buttons = new QDialogButtonBox(
            QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &optionsDialog);
        connect(buttons, &QDialogButtonBox::accepted, &optionsDialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &optionsDialog, &QDialog::reject);
        layout->addWidget(buttons);
        if (optionsDialog.exec() != QDialog::Accepted)
            return;

#ifdef PDFER_HAVE_MUPDF_OCR
        ocr.enabled = ocrCheck->isChecked();
        ocr.language = languageCombo->currentData().toString();
#endif
        markdownOptions.manifest = manifest->isChecked();
        markdownOptions.images = images->isChecked();
        markdownOptions.tables = tables->isChecked();
        markdownOptions.tableOfContents = toc->isChecked();
        markdownOptions.keepChrome = chrome->isChecked();
        markdownOptions.pageBreaks = breaks->isChecked();
        markdownOptions.renderEmptyPages = preview->isChecked();
    }

    QFileDialog output(this, tr("导出为 Markdown"),
                       QDir(pdfInfo.absolutePath()).filePath(suggestedName),
                       tr("Markdown 文件 (*.md)"));
    output.setAcceptMode(QFileDialog::AcceptSave);
    output.setDefaultSuffix(QStringLiteral("md"));
    if (output.exec() != QDialog::Accepted)
        return;
    const QString outputPath = output.selectedFiles().constFirst();
    QString inputPath = m_filePath;
    std::unique_ptr<QTemporaryDir> snapshotDir;
    if (m_editSession && m_previewRevision != m_editSession->revision()
        && !refreshEditPreview(currentPage()))
        return;
    if (!m_previewBytes.isEmpty()) {
        snapshotDir = std::make_unique<QTemporaryDir>();
        inputPath = snapshotDir->filePath(pdfInfo.fileName());
        QFile input(inputPath);
        if (!snapshotDir->isValid() || !input.open(QIODevice::WriteOnly)
            || input.write(m_previewBytes) != m_previewBytes.size() || !input.flush()) {
            QMessageBox::warning(this, tr("无法导出"), tr("无法准备当前 PDF 的导出数据。"));
            return;
        }
    } else if (!sourceUnchanged(tr("无法导出"))) {
        return;
    }

    QProgressDialog progress(tr("正在解析 PDF..."), tr("取消"), 0, 0, this);
    progress.setWindowTitle(tr("导出 Markdown"));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setAutoClose(false);
    progress.setAutoReset(false);
    progress.setValue(0);
    progress.show();

    Reader::MarkdownExportResult result;
    QString error;

    const bool ok = Reader::exportPdfToMarkdown(
        inputPath,
        outputPath,
        m_password,
        ocr,
        markdownOptions,
        [&progress](int done, int total) {
            if (progress.maximum() != total)
                progress.setRange(0, total);
            progress.setValue(done);
            QApplication::processEvents();
            return !progress.wasCanceled();
        },
        &result,
        &error);

    progress.close();

    if (!ok) {
        if (progress.wasCanceled()) {
            statusBar()->showMessage(tr("已取消导出 Markdown"), 3000);
            return;
        }

        QMessageBox::critical(
            this,
            tr("导出 Markdown 失败"),
            tr("无法把 PDF 转换为 Markdown：\n%1").arg(error));
        return;
    }

    QString message = tr("已导出 %1 页").arg(result.pageCount);
    if (result.imageCount > 0)
        message += tr("、%1 张图片").arg(result.imageCount);
    if (result.ocrPageCount > 0)
        message += tr("、%1 页经 OCR 识别").arg(result.ocrPageCount);
    message += QStringLiteral("：\n") + outputPath;
    if (!result.warnings.isEmpty())
        message += QStringLiteral("\n\n") + result.warnings.join(QLatin1Char('\n'));

    statusBar()->showMessage(
        tr("Markdown 已保存到 %1").arg(outputPath),
        5000);

    QMessageBox::information(this, tr("导出 Markdown"), message);
}
#endif
