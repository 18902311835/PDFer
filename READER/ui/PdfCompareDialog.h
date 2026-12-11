#pragma once

#include "PdfComparison.h"

class QWidget;

namespace Reader {

void showPdfComparison(QWidget* parent, const PdfComparisonInput& before, const QString& password);

}
