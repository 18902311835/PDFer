#include "PdfTableGrid.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <utility>

namespace Reader {
namespace {

constexpr float tolerance = 3.0f;

struct Rule
{
    float axis;
    float start;
    float end;
};

struct Rules
{
    std::vector<Rule> horizontal;
    std::vector<Rule> vertical;
    std::vector<fz_rect> drawings;
};

struct Path
{
    Rules* rules;
    fz_matrix transform;
    fz_rect clip;
    fz_point start{};
    fz_point last{};
};

void addRule(std::vector<Rule>& rules, float axis, float a, float b,
             float axisMin, float axisMax, float lengthMin, float lengthMax)
{
    if (axis < axisMin || axis > axisMax)
        return;
    const float start = std::max(std::min(a, b), lengthMin);
    const float end = std::min(std::max(a, b), lengthMax);
    if (end > start)
        rules.push_back({axis, start, end});
}

void moveTo(fz_context*, void* arg, float x, float y)
{
    auto& path = *static_cast<Path*>(arg);
    path.last = path.start = fz_transform_point_xy(x, y, path.transform);
}

void addSegment(const Path& path, fz_point a, fz_point b)
{
    if (std::abs(a.y - b.y) < 0.01f)
        addRule(path.rules->horizontal, (a.y + b.y) / 2, a.x, b.x,
                path.clip.y0, path.clip.y1, path.clip.x0, path.clip.x1);
    if (std::abs(a.x - b.x) < 0.01f)
        addRule(path.rules->vertical, (a.x + b.x) / 2, a.y, b.y,
                path.clip.x0, path.clip.x1, path.clip.y0, path.clip.y1);
}

void lineTo(fz_context*, void* arg, float x, float y)
{
    auto& path = *static_cast<Path*>(arg);
    const fz_point end = fz_transform_point_xy(x, y, path.transform);
    addSegment(path, path.last, end);
    path.last = end;
}

void curveTo(fz_context*, void* arg, float, float, float, float, float x, float y)
{
    auto& path = *static_cast<Path*>(arg);
    path.last = fz_transform_point_xy(x, y, path.transform);
}

void closePath(fz_context*, void* arg)
{
    auto& path = *static_cast<Path*>(arg);
    addSegment(path, path.last, path.start);
    path.last = path.start;
}

void rectTo(fz_context*, void* arg, float x0, float y0, float x1, float y1)
{
    auto& path = *static_cast<Path*>(arg);
    const fz_point a = fz_transform_point_xy(x0, y0, path.transform);
    const fz_point b = fz_transform_point_xy(x1, y0, path.transform);
    const fz_point c = fz_transform_point_xy(x1, y1, path.transform);
    const fz_point d = fz_transform_point_xy(x0, y1, path.transform);
    path.start = path.last = a;
    const bool aligned = (std::abs(a.x - b.x) < 0.01f && std::abs(a.y - d.y) < 0.01f) ||
                         (std::abs(a.y - b.y) < 0.01f && std::abs(a.x - d.x) < 0.01f);
    if (!aligned) {
        addSegment(path, a, b);
        addSegment(path, b, c);
        addSegment(path, c, d);
        addSegment(path, d, a);
        return;
    }
    const float left = std::min(a.x, c.x);
    const float right = std::max(a.x, c.x);
    const float top = std::min(a.y, c.y);
    const float bottom = std::max(a.y, c.y);
    const float width = right - left;
    const float height = bottom - top;
    if (width <= tolerance && width < height) {
        const float x = (left + right) / 2;
        addSegment(path, {x, top}, {x, bottom});
    } else if (height <= tolerance && height < width) {
        const float y = (top + bottom) / 2;
        addSegment(path, {left, y}, {right, y});
    } else {
        addSegment(path, {left, top}, {right, top});
        addSegment(path, {right, top}, {right, bottom});
        addSegment(path, {right, bottom}, {left, bottom});
        addSegment(path, {left, bottom}, {left, top});
    }
}

struct RuleDevice
{
    fz_device super;
    Rules* rules;
    fz_rect clip;
};

void collectPath(fz_context* ctx, fz_device* dev, const fz_path* source,
                 fz_matrix transform, float alpha)
{
    if (alpha <= 0)
        return;
    const auto* device = reinterpret_cast<RuleDevice*>(dev);
    Path path{device->rules, transform, fz_intersect_rect(device->clip, fz_device_current_scissor(ctx, dev))};
    const fz_path_walker walker{moveTo, lineTo, curveTo, closePath,
                               nullptr, nullptr, nullptr, rectTo};
    fz_walk_path(ctx, source, &walker, &path);
    const fz_rect bounds = fz_bound_path(ctx, source, nullptr, transform);
    if (fz_is_valid_rect(bounds) && fz_is_valid_rect(fz_intersect_rect(bounds, path.clip)))
        path.rules->drawings.push_back(fz_intersect_rect(bounds, path.clip));
}

void fillPath(fz_context* ctx, fz_device* dev, const fz_path* path, int,
              fz_matrix transform, fz_colorspace*, const float*, float alpha, fz_color_params)
{
    collectPath(ctx, dev, path, transform, alpha);
}

void strokePath(fz_context* ctx, fz_device* dev, const fz_path* path, const fz_stroke_state*,
                fz_matrix transform, fz_colorspace*, const float*, float alpha, fz_color_params)
{
    collectPath(ctx, dev, path, transform, alpha);
}

bool nearBounds(fz_rect a, fz_rect b)
{
    const auto within = [](float value, float first, float last) {
        return value >= first - tolerance && value <= last + tolerance;
    };
    const auto touches = [&within](fz_rect inner, fz_rect outer) {
        return (within(inner.x0, outer.x0, outer.x1) || within(inner.x1, outer.x0, outer.x1)) &&
               (within(inner.y0, outer.y0, outer.y1) || within(inner.y1, outer.y0, outer.y1));
    };
    return touches(a, b) || touches(b, a);
}

bool containsText(fz_rect box, const fz_stext_page* text)
{
    if (!text || fz_is_empty_rect(box))
        return false;
    for (auto* block = text->first_block; block; block = block->next) {
        if (block->type != FZ_STEXT_BLOCK_TEXT ||
            fz_is_empty_rect(fz_intersect_rect(box, block->bbox)))
            continue;
        for (auto* line = block->u.t.first_line; line; line = line->next) {
            for (auto* ch = line->first_char; ch; ch = ch->next) {
                if (ch->c > 32 && ch->c != 160 && ch->origin.x >= box.x0 && ch->origin.x < box.x1 &&
                    ch->origin.y > box.y0 && ch->origin.y <= box.y1)
                    return true;
            }
        }
    }
    return false;
}

void addDrawingEnvelopes(Rules& rules, fz_rect clip, const fz_stext_page* text)
{
    auto& boxes = rules.drawings;
    const auto key = [](fz_rect box) { return std::make_tuple(box.y1, box.x0, box.y0, box.x1); };
    std::sort(boxes.begin(), boxes.end(), [&key](fz_rect a, fz_rect b) { return key(a) < key(b); });
    boxes.erase(std::unique(boxes.begin(), boxes.end(), [&key](fz_rect a, fz_rect b) {
        return key(a) == key(b);
    }), boxes.end());
    std::vector<bool> consumed(boxes.size());
    for (size_t i = 0; i < boxes.size(); ++i) {
        if (consumed[i])
            continue;
        fz_rect envelope = boxes[i];
        bool expanded = true;
        while (expanded) {
            expanded = false;
            for (size_t j = boxes.size(); j-- > i + 1;) {
                if (consumed[j] || !nearBounds(envelope, boxes[j]))
                    continue;
                const fz_rect b = boxes[j];
                const fz_rect joined = fz_make_rect(std::min(envelope.x0, b.x0), std::min(envelope.y0, b.y0),
                                                    std::max(envelope.x1, b.x1), std::max(envelope.y1, b.y1));
                expanded |= key(joined) != key(envelope);
                envelope = joined;
                consumed[j] = true;
            }
        }
        if (!containsText(envelope, text))
            continue;
        const Path path{&rules, fz_identity, clip};
        const auto [x0, y0, x1, y1] = envelope;
        addSegment(path, {x0, y0}, {x1, y0});
        addSegment(path, {x1, y0}, {x1, y1});
        addSegment(path, {x1, y1}, {x0, y1});
        addSegment(path, {x0, y1}, {x0, y0});
    }
}

std::vector<Rule> mergeRules(std::vector<Rule> rules)
{
    std::sort(rules.begin(), rules.end(), [](const Rule& a, const Rule& b) {
        return a.axis < b.axis;
    });
    std::vector<Rule> merged;
    for (auto first = rules.begin(); first != rules.end();) {
        auto end = first + 1;
        float sum = first->axis;
        while (end != rules.end() && end->axis - (end - 1)->axis <= tolerance) {
            sum += end->axis;
            ++end;
        }
        const float axis = sum / static_cast<float>(end - first);
        std::sort(first, end, [](const Rule& a, const Rule& b) { return a.start < b.start; });
        Rule joined{axis, first->start, first->end};
        for (auto it = first + 1; it != end; ++it) {
            if (it->start <= joined.end + tolerance) {
                joined.end = std::max(joined.end, it->end);
            } else {
                if (joined.end - joined.start >= tolerance)
                    merged.push_back(joined);
                joined = {axis, it->start, it->end};
            }
        }
        if (joined.end - joined.start >= tolerance)
            merged.push_back(joined);
        first = end;
    }
    return merged;
}

bool reaches(const Rule& rule, float position)
{
    return position >= rule.start - tolerance && position <= rule.end + tolerance;
}

using Point = std::pair<float, float>;

struct Intersection
{
    std::vector<size_t> horizontal;
    std::vector<size_t> vertical;
};

void addRuleIndex(std::vector<size_t>& indices, size_t index)
{
    if (std::find(indices.begin(), indices.end(), index) == indices.end())
        indices.push_back(index);
}

bool shareRule(const std::vector<size_t>& a, const std::vector<size_t>& b)
{
    return std::any_of(a.begin(), a.end(), [&b](size_t index) {
        return std::find(b.begin(), b.end(), index) != b.end();
    });
}

std::vector<fz_rect> findCells(const Rules& rules)
{
    std::map<Point, Intersection> intersections;
    std::map<float, std::vector<float>> byX;
    std::map<float, std::vector<float>> byY;
    for (size_t x = 0; x < rules.vertical.size(); ++x) {
        const Rule& v = rules.vertical[x];
        const auto start = std::lower_bound(rules.horizontal.begin(), rules.horizontal.end(),
                                            v.start - tolerance,
                                            [](const Rule& rule, float axis) { return rule.axis < axis; });
        for (auto it = start; it != rules.horizontal.end() && reaches(v, it->axis); ++it) {
            if (!reaches(*it, v.axis))
                continue;
            const size_t y = static_cast<size_t>(it - rules.horizontal.begin());
            // Two disjoint runs can both reach the same intersection within tolerance.
            auto& crossing = intersections[{v.axis, it->axis}];
            addRuleIndex(crossing.horizontal, y);
            addRuleIndex(crossing.vertical, x);
        }
    }
    for (const auto& entry : intersections) {
        const auto [x, y] = entry.first;
        byX[x].push_back(y);
        byY[y].push_back(x);
    }

    std::vector<fz_rect> cells;
    for (const auto& entry : intersections) {
        const auto [x, y] = entry.first;
        const Intersection& origin = entry.second;
        const auto& ys = byX.at(x);
        const auto& xs = byY.at(y);
        bool found = false;
        for (auto bottom = std::upper_bound(ys.begin(), ys.end(), y);
             bottom != ys.end() && !found; ++bottom) {
            const Intersection& bottomLeft = intersections.at({x, *bottom});
            if (!shareRule(bottomLeft.vertical, origin.vertical))
                continue;
            for (auto right = std::upper_bound(xs.begin(), xs.end(), x); right != xs.end(); ++right) {
                const Intersection& topRight = intersections.at({*right, y});
                if (!shareRule(topRight.horizontal, origin.horizontal))
                    continue;
                const auto corner = intersections.find({*right, *bottom});
                if (corner != intersections.end() &&
                    shareRule(corner->second.vertical, topRight.vertical) &&
                    shareRule(corner->second.horizontal, bottomLeft.horizontal)) {
                    cells.push_back(fz_make_rect(x, y, *right, *bottom));
                    found = true;
                    break;
                }
            }
        }
    }
    return cells;
}

std::vector<PdfTableGrid> groupCells(const std::vector<fz_rect>& cells)
{
    std::map<Point, std::vector<size_t>> corners;
    for (size_t i = 0; i < cells.size(); ++i) {
        const fz_rect c = cells[i];
        for (const Point& p : {Point{c.x0, c.y0}, {c.x0, c.y1}, {c.x1, c.y0}, {c.x1, c.y1}})
            corners[p].push_back(i);
    }
    std::vector<PdfTableGrid> grids;
    std::vector<bool> seen(cells.size());
    for (size_t i = 0; i < cells.size(); ++i) {
        if (seen[i])
            continue;
        std::vector<size_t> group{i};
        seen[i] = true;
        fz_rect bounds = fz_empty_rect;
        std::map<float, std::map<float, fz_rect>> rows;
        std::set<float> lefts;
        std::set<float> rights;
        for (size_t j = 0; j < group.size(); ++j) {
            const fz_rect c = cells[group[j]];
            bounds = fz_union_rect(bounds, c);
            rows[c.y0].emplace(c.x0, c);
            lefts.insert(c.x0);
            rights.insert(c.x1);
            for (const Point& p : {Point{c.x0, c.y0}, {c.x0, c.y1}, {c.x1, c.y0}, {c.x1, c.y1}}) {
                for (const size_t neighbor : corners.at(p)) {
                    if (!seen[neighbor]) {
                        seen[neighbor] = true;
                        group.push_back(neighbor);
                    }
                }
                corners.at(p).clear();
            }
        }
        if (lefts.size() < 2 || rights.size() < 2)
            continue;
        PdfTableGrid grid{bounds, {}};
        for (const auto& row : rows) {
            auto& rowCells = grid.rows.emplace_back();
            for (const float x : lefts) {
                const auto cell = row.second.find(x);
                rowCells.push_back(cell != row.second.end() ? cell->second : fz_empty_rect);
            }
        }
        grids.push_back(std::move(grid));
    }
    std::sort(grids.begin(), grids.end(), [](const PdfTableGrid& a, const PdfTableGrid& b) {
        return std::tie(a.bounds.y0, a.bounds.x0) < std::tie(b.bounds.y0, b.bounds.x0);
    });
    return grids;
}

} // namespace

std::vector<PdfTableGrid> findPdfTableGrids(fz_context* ctx, fz_page* page,
                                           fz_matrix transform, fz_rect clip,
                                           const fz_stext_page* text, const char** error)
{
    // MuPDF errors jump back through the device callbacks. Keep their mutable
    // state on the heap so it remains valid after fz_catch.
    const auto rules = std::make_unique<Rules>();
    fz_device* device = nullptr;
    fz_var(device);
    *error = nullptr;
    fz_try(ctx)
    {
        auto* collector = fz_new_derived_device(ctx, RuleDevice);
        device = &collector->super;
        collector->rules = rules.get();
        collector->clip = clip;
        device->fill_path = fillPath;
        device->stroke_path = strokePath;
        fz_run_page(ctx, page, device, transform, nullptr);
        fz_close_device(ctx, device);
    }
    fz_always(ctx)
    {
        fz_drop_device(ctx, device);
    }
    fz_catch(ctx)
    {
        *error = fz_caught_message(ctx);
        return {};
    }
    addDrawingEnvelopes(*rules, clip, text);
    rules->horizontal = mergeRules(std::move(rules->horizontal));
    rules->vertical = mergeRules(std::move(rules->vertical));
    return groupCells(findCells(*rules));
}

} // namespace Reader
