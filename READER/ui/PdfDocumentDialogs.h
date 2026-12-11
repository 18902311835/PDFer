#pragma once

class QString;
class QWidget;

namespace Reader {

class PdfDocumentOperations;

void printDocument(QWidget* parent, PdfDocumentOperations& document, int currentPage,
                   const QString& displayName);
bool editAnnotationText(QWidget* parent, const QString& title, QString* author, QString* text,
                        bool requireText);
QString mergePdfFiles(QWidget* parent, const QString& initialDirectory);

}
