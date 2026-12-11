#include "PdfWorkspace.h"

#include "../app/AppLanguage.h"
#include "PdfMainWindow.h"
#ifdef PDFER_WITH_MUPDF
#include "PdfDocumentDialogs.h"
#endif

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <utility>

namespace {

QString documentKey(const QString& path)
{
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    const QString absolute = canonical.isEmpty() ? info.absoluteFilePath() : canonical;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return absolute.toCaseFolded();
#else
    return absolute;
#endif
}

QStringList droppedPdfs(const QMimeData* mime)
{
    QStringList paths;
    for (const QUrl& url : mime->urls()) {
        if (!url.isLocalFile())
            continue;
        const QString path = url.toLocalFile();
        if (QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0)
            paths.append(path);
    }
    return paths;
}

}

PdfWorkspace::PdfWorkspace(QWidget* parent)
    : QMainWindow(parent),
      m_pages(new QStackedWidget(this)),
      m_empty(new QWidget(m_pages)),
      m_tabs(new QTabWidget(m_pages)),
      m_openTimer(new QTimer(this))
{
    resize(1120, 840);
    setAcceptDrops(true);
    setCentralWidget(m_pages);

    m_tabs->setObjectName(QStringLiteral("ReaderDocumentTabs"));
    m_tabs->setAccessibleName(tr("已打开的 PDF"));
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setUsesScrollButtons(true);
    m_tabs->setElideMode(Qt::ElideMiddle);
    m_pages->addWidget(m_empty);
    m_pages->addWidget(m_tabs);

    auto* open = new QAction(style()->standardIcon(QStyle::SP_DialogOpenButton),
                             tr("打开 PDF…"), m_empty);
    open->setShortcut(QKeySequence::Open);
    open->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    m_empty->addAction(open);
    connect(open, &QAction::triggered, this, &PdfWorkspace::browse);

    auto* layout = new QVBoxLayout(m_empty);
    auto* openButton = new QPushButton(open->icon(), open->text(), m_empty);
    openButton->setAccessibleDescription(tr("也可以把 PDF 文件拖到窗口中"));
    connect(openButton, &QPushButton::clicked, open, &QAction::trigger);
    layout->addStretch();
    layout->addWidget(openButton, 0, Qt::AlignHCenter);
#ifdef PDFER_WITH_MUPDF
    auto* mergeButton = new QPushButton(tr("合并 PDF…"), m_empty);
    connect(mergeButton, &QPushButton::clicked, this, [this]() {
        const QString path = Reader::mergePdfFiles(this,
            QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
        if (!path.isEmpty())
            requestOpen({path});
    });
    layout->addWidget(mergeButton, 0, Qt::AlignHCenter);
#endif
    auto* hint = new QLabel(tr("也可以把 PDF 文件拖到这里"), m_empty);
    layout->addWidget(hint, 0, Qt::AlignHCenter);
    auto* languageButton = new QPushButton(tr("界面语言 / Language"), m_empty);
    auto* languageMenu = new QMenu(languageButton);
    addLanguageMenu(*languageMenu);
    languageButton->setMenu(languageMenu);
    layout->addWidget(languageButton, 0, Qt::AlignHCenter);
    layout->addStretch();
    m_empty->setFocusProxy(openButton);
    openButton->setFocus();

    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &PdfWorkspace::closeTab);
    connect(m_tabs, &QTabWidget::currentChanged, this, &PdfWorkspace::updateWindowTitle);
    const auto switchTab = [this](int step) {
        const int count = m_tabs->count();
        if (count > 1)
            m_tabs->setCurrentIndex((m_tabs->currentIndex() + count + step) % count);
    };
    auto* next = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Tab), this);
    connect(next, &QShortcut::activated, this, [switchTab]() { switchTab(1); });
    auto* previous = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab), this);
    connect(previous, &QShortcut::activated, this, [switchTab]() { switchTab(-1); });
    m_openTimer->setSingleShot(true);
    connect(m_openTimer, &QTimer::timeout, this, &PdfWorkspace::openNext);
    updateWindowTitle();
}

void PdfWorkspace::addLanguageMenu(QMenu& parentMenu)
{
    const auto addChoice = [&parentMenu](const QString& label, const QString& language) {
        parentMenu.addAction(label, &parentMenu, [&parentMenu, language] {
            auto settings = Reader::languageSettings();
            settings.setValue(QStringLiteral("language"), language);
            settings.sync();
            if (settings.status() != QSettings::NoError) {
                QMessageBox::warning(parentMenu.parentWidget(), tr("界面语言"),
                                     tr("无法保存语言设置。"));
                return;
            }
            if (Reader::usesEnglish() != (language == QStringLiteral("en"))) {
                QMessageBox::information(parentMenu.parentWidget(), tr("界面语言"),
                    tr("语言设置已保存。请保存当前工作，然后关闭并重新打开 PDFer。"));
            }
        });
    };
    addChoice(QStringLiteral("简体中文"), QStringLiteral("zh_CN"));
    addChoice(QStringLiteral("English"), QStringLiteral("en"));
}

void PdfWorkspace::requestOpen(const QStringList& paths)
{
    for (const QString& path : paths)
        enqueueOpen({path});
}

void PdfWorkspace::enqueueOpen(OpenRequest request)
{
    m_pending.append(std::move(request));
    m_activate = true;
    if (!m_openTimer->isActive() && !m_opening)
        m_openTimer->start(0);
}

void PdfWorkspace::openNext()
{
    if (m_opening)
        return;
    if (m_closing || QApplication::activeModalWidget()) {
        m_openTimer->start(100);
        return;
    }
    QScopedValueRollback<bool> opening(m_opening, true);
    if (m_activate) {
        m_activate = false;
        activateWorkspace();
    }
    if (m_pending.isEmpty())
        return;

    const OpenRequest request = m_pending.takeFirst();
    const QString& path = request.path;
    const QString key = documentKey(path);
    PdfMainWindow* existing = nullptr;
    for (int index = 0; index < m_tabs->count(); ++index) {
        auto* reader = static_cast<PdfMainWindow*>(m_tabs->widget(index));
        if (documentKey(reader->filePath()) == key) {
            existing = reader;
            break;
        }
    }

    if (existing && (request.savedPage < 0 || existing->hasUnsavedChanges())) {
        m_tabs->setCurrentWidget(existing);
    } else {
        // Use the visible workspace for modal password prompts. QTabWidget
        // reparents the loaded reader only after it has opened successfully.
        auto* reader = new PdfMainWindow(path, this);
        if (!reader->isLoaded()) {
            const QString error = reader->errorString();
            delete reader;
            if (!error.isEmpty()) {
                QMessageBox::warning(this, tr("无法打开 PDF"),
                                     tr("%1\n%2").arg(path, error));
            }
        } else {
            connect(reader, &PdfMainWindow::openRequested, this,
                    [this](const QString& file, int savedPage) { enqueueOpen({file, savedPage}); });
            connect(reader, &PdfMainWindow::closeRequested, this,
                    [this, reader]() { closeTab(m_tabs->indexOf(reader)); });
            int tab = m_tabs->count();
            if (existing) {
                tab = m_tabs->indexOf(existing);
                m_tabs->removeTab(tab);
                existing->deleteLater();
            }
            const int index = m_tabs->insertTab(tab, reader, QFileInfo(path).fileName());
            m_tabs->setTabToolTip(index, reader->filePath());
            connect(reader, &PdfMainWindow::documentStateChanged, this, [this, reader]() {
                const int tabIndex = m_tabs->indexOf(reader);
                if (tabIndex < 0)
                    return;
                const QString name = QFileInfo(reader->filePath()).fileName();
                m_tabs->setTabText(tabIndex, reader->hasUnsavedChanges()
                    ? name + QStringLiteral(" *") : name);
                m_tabs->setTabToolTip(tabIndex, reader->filePath());
                updateWindowTitle();
            });
            m_pages->setCurrentWidget(m_tabs);
            m_tabs->setCurrentIndex(index);
            if (request.savedPage >= 0)
                reader->revealPage(request.savedPage);
            reader->focusDocument();
        }
    }
    if (!m_pending.isEmpty() || m_activate)
        m_openTimer->start(0);
}

void PdfWorkspace::browse()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("打开 PDF"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
        tr("PDF 文件 (*.pdf);;所有文件 (*.*)"));
    if (!files.isEmpty())
        requestOpen(files);
}

void PdfWorkspace::closeTab(int index)
{
    auto* reader = qobject_cast<PdfMainWindow*>(m_tabs->widget(index));
    if (!reader || !reader->close())
        return;

    m_tabs->removeTab(index);
    reader->deleteLater();
    if (m_tabs->count() == 0) {
        m_pages->setCurrentWidget(m_empty);
        m_empty->setFocus();
    }
}

void PdfWorkspace::updateWindowTitle()
{
    if (m_tabs->currentWidget())
        setWindowTitle(tr("PDFer — %1").arg(m_tabs->tabText(m_tabs->currentIndex())));
    else
        setWindowTitle(QStringLiteral("PDFer"));
}

void PdfWorkspace::activateWorkspace()
{
    if (isMinimized())
        setWindowState(windowState() & ~Qt::WindowMinimized);
    show();
    raise();
    activateWindow();
}

void PdfWorkspace::closeEvent(QCloseEvent* event)
{
    if (m_opening || m_closing) {
        event->ignore();
        return;
    }
    QScopedValueRollback<bool> closing(m_closing, true);
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (static_cast<PdfMainWindow*>(m_tabs->widget(i))->isBusy()) {
            event->ignore();
            return;
        }
    }
    for (int i = 0; i < m_tabs->count(); ++i) {
        auto* reader = static_cast<PdfMainWindow*>(m_tabs->widget(i));
        if (reader->hasUnsavedChanges()) {
            m_tabs->setCurrentWidget(reader);
            if (!reader->confirmClose()) {
                event->ignore();
                return;
            }
        }
    }
    QMainWindow::closeEvent(event);
}

void PdfWorkspace::dragEnterEvent(QDragEnterEvent* event)
{
    if (!droppedPdfs(event->mimeData()).isEmpty())
        event->acceptProposedAction();
}

void PdfWorkspace::dropEvent(QDropEvent* event)
{
    const QStringList paths = droppedPdfs(event->mimeData());
    if (!paths.isEmpty()) {
        event->acceptProposedAction();
        requestOpen(paths);
    }
}
