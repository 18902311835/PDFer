#pragma once

#include <QMainWindow>
#include <QStringList>

class QStackedWidget;
class QTabWidget;
class QWidget;
class QTimer;
class QMenu;

class PdfWorkspace : public QMainWindow
{
    Q_OBJECT

public:
    explicit PdfWorkspace(QWidget* parent = nullptr);

    // Opening may show a password dialog. Requests arriving during a dialog
    // stay queued until the current operation has completed.
    void requestOpen(const QStringList& paths);
    static void addLanguageMenu(QMenu& parentMenu);

protected:
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    struct OpenRequest {
        QString path;
        int savedPage = -1;
    };
    void enqueueOpen(OpenRequest request);
    void browse();
    void openNext();
    void closeTab(int index);
    void updateWindowTitle();
    void activateWorkspace();

    QStackedWidget* m_pages;
    QWidget* m_empty;
    QTabWidget* m_tabs;
    QTimer* m_openTimer;
    QList<OpenRequest> m_pending;
    bool m_opening = false;
    bool m_closing = false;
    bool m_activate = false;
};
