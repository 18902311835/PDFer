#pragma once

#include <QDialog>
#include <QCache>
#include <QIcon>
#include <QList>
#include <QSet>
#include <QString>
#include <QTimer>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace Reader {

class PdfEditSession;

// 页面管理：删除 / 旋转 / 重排 / 插入 / 提取 / 裁剪。
// 操作应用到当前文档的内存会话，关闭窗口后继续编辑。
class PageManagerDialog : public QDialog
{
    Q_OBJECT

public:
    explicit PageManagerDialog(PdfEditSession& session, QWidget* parent = nullptr,
                               int currentPage = 0);
    int focusedPage() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void moveSelectionBefore(int beforePage);

private:
    void refreshPages(int selectPage = -1, const QList<int>& selection = {});
    void selectPages(const QList<int>& pages, int focus);
    void applyPageRange();
    QIcon thumbnail(int page);
    void renderThumbnail();
    void updateButtons();
    QList<int> selectedPages() const;

    void rotateSelected(int degrees);
    void deleteSelected();
    void moveSelected(int delta);
    void chooseMoveDestination();
    void insertPdf();
    void insertBlank();
    void extractSelected();
    void cropSelected();
    void stepHistory(bool redo);

    PdfEditSession& m_session;
    QListWidget* m_pages = nullptr;
    QPushButton* m_rotateLeft = nullptr;
    QPushButton* m_rotateRight = nullptr;
    QPushButton* m_delete = nullptr;
    QPushButton* m_moveUp = nullptr;
    QPushButton* m_moveDown = nullptr;
    QPushButton* m_moveTo = nullptr;
    QPushButton* m_insert = nullptr;
    QPushButton* m_blank = nullptr;
    QPushButton* m_extract = nullptr;
    QPushButton* m_crop = nullptr;
    QPushButton* m_undo = nullptr;
    QPushButton* m_redo = nullptr;
    QLabel* m_selectionSummary = nullptr;
    QLabel* m_rangeError = nullptr;
    QLineEdit* m_range = nullptr;
    QCache<int, QIcon> m_thumbnails{128};
    QSet<int> m_failedThumbnails;
    QList<int> m_pendingThumbnails;
    QTimer m_thumbnailTimer;
};

} // namespace Reader
