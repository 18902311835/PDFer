#pragma once

#include "mupdf/fitz.h"

namespace Reader {

struct PdfOcrPageContent
{
    int usableCharacters = 0;
    bool hasArtwork = false;
    bool hasScanImageCoverage = false;

    bool needsOcr() const;
};

// The structured-text page includes images and vectors but no layout segmentation.
PdfOcrPageContent inspectPdfOcrPage(const fz_stext_page* text);

enum class PdfOcrStatus { Completed, Cancelled, Failed };

using PdfOcrProgress = int (*)(fz_context*, void*, int);

// On success, the caller owns text, which is in raster coordinates.
struct PdfOcrPageResult
{
    fz_stext_page* text = nullptr;
    fz_rect bounds = fz_empty_rect;
    float zoom = 1;
    const char* error = nullptr;
};

PdfOcrStatus recognizePdfPage(fz_context* ctx, fz_page* page, int dpi,
                              const char* language, const char* dataDirectory,
                              PdfOcrProgress progress, void* progressArg,
                              PdfOcrPageResult& result);

} // namespace Reader
