#pragma once

#include "PdfEditSession.h"

#include <QDockWidget>
#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTextEdit;
class QTreeWidget;
class QTreeWidgetItem;

namespace Reader {

class PdfAnnotationPanel : public QDockWidget
{
    Q_OBJECT

public:
    explicit PdfAnnotationPanel(QWidget* parent);

    void setAnnotations(QList<PdfAnnotation> annotations, bool canReply, bool canCopy);
    void setError(const QString& message);
    bool exportSummary(const QString& destination, QString& error) const;
    const PdfAnnotation* selectedAnnotation() const;
    const PdfAnnotation* annotation(PdfAnnotationRef ref) const;
    const PdfAnnotation* selectMovableAt(int page, QPointF position, QSizeF margin);
    QList<PdfAnnotationRef> selectMovableIn(int page, const QRectF& area, const QRectF& pageBounds);
    bool selectAt(int page, QPointF position);
    QRectF selectedBounds() const;

signals:
    void annotationSelected();
    void editRequested();
    void replyRequested();
    void colorRequested();
    void deleteRequested();
    void exportRequested();

private:
    void rebuild();
    void updateSelection();
    int itemIndex(const QTreeWidgetItem* item) const;
    void selectAnnotationAtIndex(int index);

    QList<PdfAnnotation> m_annotations;
    QString m_error;
    QLineEdit* m_search;
    QComboBox* m_type;
    QTreeWidget* m_tree;
    QLabel* m_count;
    QTextEdit* m_detail;
    QPushButton* m_edit;
    QPushButton* m_reply;
    QPushButton* m_color;
    QPushButton* m_delete;
    QPushButton* m_export;
    bool m_canReply = false;
    bool m_canCopy = false;
};

} // namespace Reader
