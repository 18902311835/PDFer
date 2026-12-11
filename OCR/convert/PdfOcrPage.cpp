#include "PdfOcrPage.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace Reader {
namespace {

double area(fz_rect rect)
{
    return fz_is_empty_rect(rect) ? 0 : double(rect.x1 - rect.x0) * (rect.y1 - rect.y0);
}

bool isUsableCharacter(int value)
{
    return value > 0x20 && value != 0xFFFD && value <= 0x10FFFF &&
           !(value >= 0x7F && value <= 0x9F) &&
           !(value >= 0xE000 && value <= 0xF8FF) &&
           !(value >= 0xF0000 && value <= 0xFFFFD) &&
           !(value >= 0x100000 && value <= 0x10FFFD) &&
           !(value >= 0x2000 && value <= 0x200F) &&
           !(value >= 0x2028 && value <= 0x202F) &&
           !(value >= 0x2060 && value <= 0x206F) &&
           value != 0xA0 && value != 0x1680 && value != 0x205F &&
           value != 0x3000 && value != 0xFEFF;
}

// A tiled scan can cover the page together. Repeated/overlapping pictures
// must not double-count the same area.
double imageUnionArea(const std::vector<fz_rect>& images)
{
    std::vector<float> boundaries;
    boundaries.reserve(images.size() * 2);
    for (const fz_rect& image : images) {
        boundaries.push_back(image.x0);
        boundaries.push_back(image.x1);
    }
    std::sort(boundaries.begin(), boundaries.end());
    boundaries.erase(std::unique(boundaries.begin(), boundaries.end()), boundaries.end());

    std::vector<std::pair<float, float>> intervals;
    double covered = 0;
    for (size_t i = 1; i < boundaries.size(); ++i) {
        intervals.clear();
        for (const fz_rect& image : images) {
            if (image.x0 < boundaries[i] && image.x1 > boundaries[i - 1])
                intervals.emplace_back(image.y0, image.y1);
        }
        std::sort(intervals.begin(), intervals.end());
        double height = 0;
        float bottom = intervals.empty() ? 0.0f : intervals.front().first;
        for (const auto& [top, end] : intervals) {
            const float uncovered = std::max(top, bottom);
            if (end > uncovered)
                height += end - uncovered;
            bottom = std::max(bottom, end);
        }
        covered += height * (boundaries[i] - boundaries[i - 1]);
    }
    return covered;
}

struct ProgressState
{
    PdfOcrProgress callback;
    void* argument;
    bool cancelled = false;
};

int notifyProgress(fz_context* ctx, void* raw, int percent)
{
    auto& state = *static_cast<ProgressState*>(raw);
    if (!state.cancelled && state.callback)
        state.cancelled = state.callback(ctx, state.argument, percent) != 0;
    return state.cancelled ? 1 : 0;
}

} // namespace

bool PdfOcrPageContent::needsOcr() const
{
    return hasArtwork && (usableCharacters == 0 || (usableCharacters < 16 && hasScanImageCoverage));
}

PdfOcrPageContent inspectPdfOcrPage(const fz_stext_page* text)
{
    PdfOcrPageContent content;
    std::vector<fz_rect> images;
    const double minimumScanArea = 0.4 * area(text->mediabox);
    double sum = 0;
    for (auto* block = text->first_block; block; block = block->next) {
        if (block->type == FZ_STEXT_BLOCK_TEXT) {
            for (auto* line = block->u.t.first_line; line && content.usableCharacters < 16; line = line->next) {
                for (auto* ch = line->first_char; ch && content.usableCharacters < 16; ch = ch->next) {
                    if (isUsableCharacter(ch->c))
                        ++content.usableCharacters;
                }
            }
        } else if (block->type == FZ_STEXT_BLOCK_IMAGE || block->type == FZ_STEXT_BLOCK_VECTOR) {
            const auto clipped = fz_intersect_rect(block->bbox, text->mediabox);
            const double clippedArea = area(clipped);
            if (clippedArea <= 0)
                continue;
            content.hasArtwork = true;
            if (block->type == FZ_STEXT_BLOCK_IMAGE && !content.hasScanImageCoverage) {
                if (clippedArea >= minimumScanArea) {
                    content.hasScanImageCoverage = true;
                } else {
                    images.push_back(clipped);
                    sum += clippedArea;
                }
            }
        }
    }
    // Compute the union only when it can affect the automatic OCR decision.
    if (content.usableCharacters > 0 && content.usableCharacters < 16 &&
        !content.hasScanImageCoverage && minimumScanArea > 0 && sum >= minimumScanArea)
        content.hasScanImageCoverage = imageUnionArea(images) >= minimumScanArea;
    return content;
}

PdfOcrStatus recognizePdfPage(fz_context* ctx, fz_page* page, int dpi,
                              const char* language, const char* dataDirectory,
                              PdfOcrProgress progress, void* progressArg,
                              PdfOcrPageResult& result)
{
    result = {};
    result.zoom = static_cast<float>(dpi > 0 ? dpi : 300) / 72.0f;
    const fz_matrix transform = fz_scale(result.zoom, result.zoom);
    ProgressState state{progress, progressArg};
    fz_device* textDevice = nullptr;
    fz_device* ocrDevice = nullptr;

    fz_var(state);
    fz_var(textDevice);
    fz_var(ocrDevice);
    fz_try(ctx)
    {
        result.bounds = fz_bound_page(ctx, page);
        fz_stext_options options{};
        options.flags = FZ_STEXT_DEHYPHENATE | FZ_STEXT_CLIP;
        result.text = fz_new_stext_page(ctx, fz_transform_rect(result.bounds, transform));
        textDevice = fz_new_stext_device(ctx, result.text, &options);
        ocrDevice = fz_new_ocr_device(ctx, textDevice, transform, result.bounds, 0,
                                      language, dataDirectory, progress ? notifyProgress : nullptr, &state);
        // Use the same transform for both the OCR raster and drawing the page.
        fz_run_page(ctx, page, ocrDevice, transform, nullptr);
        // Recognition happens here and may throw, including on cancellation.
        fz_close_device(ctx, ocrDevice);
        fz_close_device(ctx, textDevice);
    }
    fz_always(ctx)
    {
        fz_drop_device(ctx, ocrDevice);
        fz_drop_device(ctx, textDevice);
    }
    fz_catch(ctx)
    {
        result.error = fz_caught_message(ctx);
    }

    if (state.cancelled || result.error) {
        fz_drop_stext_page(ctx, result.text);
        result.text = nullptr;
        return state.cancelled ? PdfOcrStatus::Cancelled : PdfOcrStatus::Failed;
    }
    return PdfOcrStatus::Completed;
}

} // namespace Reader
