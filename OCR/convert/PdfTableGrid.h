#pragma once

#include <vector>

#include "mupdf/fitz.h"

namespace Reader {

struct PdfTableGrid
{
    fz_rect bounds;
    // Empty rectangles represent slots covered by a merged cell.
    std::vector<std::vector<fz_rect>> rows;
};

// Collect closed cells from a PDF's drawn rules in unrotated page coordinates.
// The finder uses the reference's default line, snap, join and intersection
// tolerances. A caller discards grids with no text.
std::vector<PdfTableGrid> findPdfTableGrids(fz_context* ctx, fz_page* page,
                                           fz_matrix transform, fz_rect clip,
                                           const fz_stext_page* text, const char** error);

} // namespace Reader
