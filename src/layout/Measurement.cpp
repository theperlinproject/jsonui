#include "jsonui/detail/LabelStyle.hpp"
#include "jsonui/detail/LabelText.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiLayout.hpp"
#include "jsonui/detail/layout/Dimensions.hpp"
#include "jsonui/detail/layout/Evaluator.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <optional>
#include <unordered_map>

namespace jsonui::engine::layout {
void Evaluator::GridDimensions(const LNode& n, int& cols, int& rows) const {
    if (n.type == "grid_page_indicator") {
        cols = static_cast<int>(n.cyclePages);
        rows = 1;
        return;
    }
    cols = rows = n.src && n.src->gridTemplate ? 0 : 1;
    const auto dimension = [](const json::Value& v) {
        const double n = v.NumberOr(0);
        return std::isfinite(n) ? static_cast<int>(std::clamp(n, 0.0, 16384.0)) : 0;
    };
    if (const json::Value* d = n.Get("grid_dimensions"); d && d->IsArray()) {
        cols = d->ArrayOrEmpty().empty() ? 0 : dimension(d->ArrayOrEmpty()[0]);
        rows = d->ArrayOrEmpty().size() < 2 ? 0 : dimension(d->ArrayOrEmpty()[1]);
    }
    if (const json::Value* b = n.Get("grid_dimension_binding"); b) {
        json::Value v;
        if (b->IsArray())
            v = *b;
        else if (b->IsString()) {
            if (const auto* bound = n.bag.Find(b->StringOrEmpty()))
                v = *bound;
            else
                Global(b->StringOrEmpty(), v);
        }
        if (v.IsArray() && v.ArrayOrEmpty().size() >= 2) {
            cols = dimension(v.ArrayOrEmpty()[0]);
            rows = dimension(v.ArrayOrEmpty()[1]);
        }
    }
}

bool Evaluator::StackVertical(const LNode& n) {
    const json::Value* o = n.Get("orientation");
    return !(o && o->IsString() && o->StringOrEmpty() == "horizontal");
}

void Evaluator::SizeSpecs(LNode& n, Dim& w, Dim& h) const {
    const json::Value* size = n.Get("size");
    if (size && size->IsArray() && size->ArrayOrEmpty().size() >= 2) {
        w = ParseDim(size->ArrayOrEmpty()[0]);
        h = ParseDim(size->ArrayOrEmpty()[1]);
    } else if (size && size->IsString()) {
        w = h = ParseDim(*size);
    }
    const bool fill = n.Bool("fill", false);
    if (w.empty() || h.empty()) {
        Term hundred{Term::Pct, 100, 1};
        Term def{Term::Default, 0, 1};

        const bool intrinsic = n.IsLabel();
        (void)fill;
        if (n.type == "grid")
            hundred.kind = Term::PctChildren;
        if (w.empty())
            w.push_back(intrinsic ? def : hundred);
        if (h.empty())
            h.push_back(intrinsic ? def : hundred);

        // A stack panel without a size takes "default" along its axis: the parent's extent, or its
        // children laid end to end when the parent's extent is unknown (inside a "100%c" parent);
        // see Measure. Always using the children's sum collapsed scrollbars (bar_and_track).
        if (n.type == "stack_panel" && !size) {
            Dim& main = StackVertical(n) ? h : w;
            main = {def};
        }
    }
}

void Evaluator::MeasureLabel(LNode& n, float wrap, float& iw, float& ih) {
    const auto& plain = n.text;
    n.textMeasureWrap = Known(wrap) && wrap > 0 ? wrap : 0.f;
    if (services.fonts) {
        auto style = detail::label_style(n.p);
        style.wrap_width = n.textMeasureWrap;
        style.gui_scale = services.guiScale;
        style.editing = n.bag.Find("#edit_display_text") != nullptr;
        const auto layout = services.fonts->layout_metrics(plain, style);
        iw = layout.width;
        ih = plain.empty() && !style.editing ? 0.f : layout.height;
        n.textLines = std::max<int>(1, static_cast<int>(layout.lines.size()));
        n.textWidth = layout.width;
        return;
    }
    const auto scale = FontScale(n);
    const auto font = LabelFont(n);
    int lines = 1;
    float width = 0;
    LayoutText(plain, scale, font, wrap, lines, width, n.bag.Find("#edit_wrap_long_words"));
    iw = LabelDefaultWidth(width, font == FontKind::Bitmap);
    // The game's text block: the first line's box, then one line step per further line.
    const float padding = detail::label_number(n.p, "line_padding", 0.f);
    ih = plain.empty() && !n.bag.Find("#edit_display_text")
             ? 0.f
             : std::max(0.f, FirstLineBox(scale, font, padding) +
                                 static_cast<float>(lines - 1) * LineStep(scale, font, padding));
    n.textLines = lines;
    n.textWidth = width;
}

void Evaluator::Intrinsic(LNode& n, float pw, float ph, const Dim& wd, float fillW, float sibW,
                          float& iw, float& ih) {
    if (n.IsLabel()) {
        DimContext c;
        c.parent = pw;
        c.fill = fillW;
        c.sibling = sibW;
        float wrap = kUnknown;
        // Resolve an explicit width, including fill and sibling terms. Clamp before wrapping,
        // otherwise a narrower max_size leaves the intrinsic height at the old line count.
        if (!wd.empty() && !UsesKind(wd, Term::Default) && EvalDim(wd, c, wrap)) {
            float h = kUnknown;
            ClampSize(n, pw, ph, wrap, h, 0);
        } else {
            wrap = kUnknown;
            if (const auto* m = n.Get("max_size"); m && m->IsArray() && m->ArrayOrEmpty().size() >= 2) {
                const Dim md = ParseDim(m->ArrayOrEmpty()[0]);
                float maxWidth = 0.f;
                if (!md.empty() && !UsesKind(md, Term::Default) && EvalDim(md, c, maxWidth) && maxWidth > 0) {
                    wrap = maxWidth;
                    float h = kUnknown;
                    ClampSize(n, pw, ph, wrap, h, 0);
                }
            }
        }
        MeasureLabel(n, wrap, iw, ih);
        return;
    }
    if (n.IsImage()) {
        int tw = 0, th = 0;
        const std::string tex = n.Str("texture");
        if (!tex.empty()) {
            const auto provider = texture_file_system(n.p);
            auto key = tex;
            key.push_back('\0');
            key.append(provider);
            const auto it = imageSizes.find(key);
            if (it != imageSizes.end()) {
                tw = it->second.first;
                th = it->second.second;
            } else {
                if (provider == default_texture_file_system) {
                    if (!((services.textureBaseSize && services.textureBaseSize(tex, tw, th)) ||
                          (services.textureSize && services.textureSize(tex, tw, th))))
                        tw = th = 0;
                } else if (services.textureAsset) {
                    if (const auto asset = services.textureAsset(tex, provider)) {
                        tw = asset->metadata.baseW > 0 ? asset->metadata.baseW : asset->width;
                        th = asset->metadata.baseH > 0 ? asset->metadata.baseH : asset->height;
                    }
                } else if (services.textureSize) {
                    services.textureSize(tex, tw, th);
                }
                if (imageSizes.size() < 4096)
                    imageSizes.emplace(std::move(key), std::pair{tw, th});
            }
            if (tw > 0 && th > 0) {
                iw = static_cast<float>(tw);
                ih = static_cast<float>(th);
            }
        }
        if (const auto* base = n.Get("base_size");
            base && base->IsArray() && base->ArrayOrEmpty().size() == 2) {
            const float bw = static_cast<float>(base->ArrayOrEmpty()[0].NumberOr(0));
            const float bh = static_cast<float>(base->ArrayOrEmpty()[1].NumberOr(0));
            if (bw > 0 && bh > 0 && std::isfinite(bw) && std::isfinite(bh)) {
                iw = bw;
                ih = bh;
            }
        }
    }
}

float Evaluator::FontScale(const LNode& n) const {
    const auto factor = detail::label_number(n.p, "font_scale_factor", 1.f);
    return std::clamp(factor, 0.f, 64.f) * font_size_multiplier(n.Str("font_size", "normal"));
}

FontKind Evaluator::LabelFont(const LNode& n) const {
    const auto font = ParseFontKind(n.Str("font_type"));
    return services.resolveFont ? services.resolveFont(font) : font;
}

float Evaluator::Measure(const std::string& text, float scale, FontKind font) const {
    if (!services.textWidth)
        return 6.0f * static_cast<float>(text.size()) * scale;
    if (text.size() > 256 || widths.size() >= 4096)
        return services.textWidth(text, scale, font);
    WidthKey key{text, std::bit_cast<uint32_t>(scale), font};
    if (const auto it = widths.find(key); it != widths.end())
        return it->second;
    const float result = services.textWidth(text, scale, font);
    widths.emplace(std::move(key), result);
    return result;
}

float Evaluator::LineHeight(float scale, FontKind font) const {
    if (services.lineHeight)
        return services.lineHeight(scale, font);
    return 9.0f * scale;
}

// Bedrock lays text out in lines of wrap_height units (10 for the bitmap font) and gives the
// first line a box of 8 units (the glyph cell); line_padding is added to both. Glyphs are
// drawn from the top of each line. Outline fonts use their glyph cell as the box.
float Evaluator::FirstLineBox(float scale, FontKind font, float padding) const {
    if (font == FontKind::Bitmap)
        return (8.0f + padding) * scale;
    return LineHeight(scale, font) + padding * scale;
}

float Evaluator::LineStep(float scale, FontKind font, float padding) const {
    if (font == FontKind::Bitmap)
        return (10.0f + padding) * scale;
    return std::max(9.0f * scale, LineHeight(scale, font)) + padding * scale;
}

void Evaluator::LayoutText(const std::string& text, float scale, FontKind font, float wrapWidth, int& lines,
                           float& width, bool breakLongWords) const {
    lines = 1;
    width = 0;
    if (text.empty())
        return;
    const auto measure = [&](const std::string& s) {
        return Measure(s, scale, font);
    };
    const std::vector<std::string> wrapped =
        WrapLabelText(text, Known(wrapWidth) && wrapWidth > 0 ? wrapWidth : 0.0f, measure, breakLongWords);
    lines = std::max<int>(1, static_cast<int>(wrapped.size()));
    for (const std::string& l : wrapped)
        width = std::max(width, measure(l));
}

void Evaluator::ClampSize(const LNode& n, float pw, float ph, float& w, float& h, int onlyAxis) const {
    auto limit = [&](const char* key, bool isMax) {
        const json::Value* v = n.Get(key);
        if (!v || !v->IsArray() || v->ArrayOrEmpty().size() < 2)
            return;
        for (int axis = 0; axis < 2; axis++) {
            if (onlyAxis >= 0 && axis != onlyAxis)
                continue;
            if (!Known(axis == 0 ? w : h))
                continue;
            const json::Value& e = v->ArrayOrEmpty()[static_cast<size_t>(axis)];
            if (e.IsString() && e.StringOrEmpty() == "default")
                continue;

            if (isMax && ((e.IsNumber() && e.NumberOr() == 0) ||
                          (e.IsString() && (e.StringOrEmpty() == "0" || e.StringOrEmpty() == "0px"))))
                continue;
            const Dim d = ParseDim(e);
            if (d.empty())
                continue;
            DimContext c;
            c.parent = axis == 0 ? pw : ph;
            c.parentX = w;
            c.parentY = h;
            c.children = c.childrenMax = c.sibling = kUnknown;
            float value = 0;
            if (!EvalDim(d, c, value))
                continue;

            if (!std::isfinite(value))
                continue;
            value = std::max(0.0f, value);
            float& target = axis == 0 ? w : h;
            target = isMax ? std::min(target, value) : std::max(target, value);
        }
    };
    limit("max_size", true);
    limit("min_size", false);
}

void Evaluator::MeasureChildren(LNode& n, std::vector<LNode*>& live, float w, float h, bool isStack,
                                bool vertical, bool isGrid) {
    if (n.type == "grid_page_indicator" && n.cyclePages && Known(w)) {
        const float share = w / static_cast<float>(n.cyclePages);
        for (auto* child : live)
            Measure(*child, share, h, share, kUnknown, kUnknown, kUnknown);
        return;
    }
    // Most parents have no fill children. Only split the list at the first fill.
    std::vector<LNode*> nonFill, fills;
    for (auto it = live.begin(); it != live.end(); ++it) {
        LNode* k = *it;
        if (isStack) {
            Dim kw, kh;
            SizeSpecs(*k, kw, kh);
            if (UsesKind(vertical ? kh : kw, Term::Fill)) {
                if (fills.empty()) {
                    nonFill.reserve(live.size());
                    nonFill.insert(nonFill.end(), live.begin(), it);
                }
                fills.push_back(k);
                continue;
            }
        }
        Measure(*k, w, h, kUnknown, kUnknown, kUnknown, kUnknown);
        if (!fills.empty())
            nonFill.push_back(k);
    }
    const auto& fixed = fills.empty() ? live : nonFill;
    float maxW = 0, maxH = 0;
    bool anySibling = false;
    for (LNode* k : fixed) {
        if (!k->needSibW)
            maxW = std::max(maxW, k->w);
        if (!k->needSibH)
            maxH = std::max(maxH, k->h);
        anySibling |= k->needSibW || k->needSibH;
    }
    if (anySibling) {
        for (LNode* k : fixed)
            if (k->needSibW || k->needSibH)
                Measure(*k, w, h, kUnknown, kUnknown, k->needSibW ? maxW : kUnknown,
                        k->needSibH ? maxH : kUnknown);
    }
    if (!fills.empty()) {
        float used = 0;
        for (LNode* k : fixed)
            used += vertical ? k->h : k->w;
        const float total = vertical ? h : w;
        const float share =
            Known(total) ? std::max(0.0f, total - used) / static_cast<float>(fills.size()) : 0.0f;
        for (LNode* k : fills)
            Measure(*k, w, h, vertical ? kUnknown : share, vertical ? share : kUnknown, maxW, maxH);
    }
    (void)n;
    (void)isGrid;
}

bool Evaluator::KnownAtFirst(const Dim& d, float parent, float fill, float sib, float intrinsic) const {
    DimContext c;
    c.parent = parent;
    c.fill = fill;
    c.sibling = sib;
    c.intrinsic = intrinsic;
    float v = 0;
    return EvalDim(d, c, v);
}

void Evaluator::GridShape(const LNode& n, const std::vector<LNode*>& live, float width, float height,
                          int& cols, int& rows) const {
    if (const auto fit = fittedGrids.find(&n); fit != fittedGrids.end()) {
        const auto count = static_cast<int>(fit->second.count);
        const bool vertical = GridVertical(n);
        cols = vertical ? 1 : count;
        rows = vertical ? count : 1;
        return;
    }
    GridDimensions(n, cols, rows);
    if (n.type == "grid_page_indicator")
        return;
    const std::string rescale = n.Str("grid_rescaling_type");
    if ((rescale != "horizontal" && rescale != "vertical") || live.empty())
        return;
    float itemW = 0, itemH = 0;
    for (const LNode* k : live) {
        itemW = std::max(itemW, k->w);
        itemH = std::max(itemH, k->h);
    }
    const int items = static_cast<int>(live.size());
    if (rescale == "horizontal") {
        if (itemW > 0 && Known(width) && width > 0)
            cols = static_cast<int>(std::clamp(std::floor((width + 0.01f) / itemW), 1.0f, 16384.0f));
        cols = std::max(cols, 1);
        rows = (items + cols - 1) / cols;
    } else {
        if (itemH > 0 && Known(height) && height > 0)
            rows = static_cast<int>(std::clamp(std::floor((height + 0.01f) / itemH), 1.0f, 16384.0f));
        rows = std::max(rows, 1);
        cols = (items + rows - 1) / rows;
    }
}

bool Evaluator::GridVertical(const LNode& grid) {
    const auto rescale = grid.Str("grid_rescaling_type");
    return rescale == "vertical" ||
           (rescale != "horizontal" && grid.Str("grid_fill_direction") == "vertical");
}

bool Evaluator::GridCell(const LNode& grid, const LNode& child, size_t index, int cols, int rows, size_t& col,
                         size_t& row) {
    if (cols == 0 || rows == 0)
        return false;
    if (child.pageIndicatorSlot >= 0) {
        col = static_cast<std::size_t>(child.pageIndicatorSlot);
        row = 0;
        return col < static_cast<std::size_t>(cols);
    }
    if (const auto* p = child.Get("grid_position"); p && p->IsArray() && p->ArrayOrEmpty().size() >= 2) {
        const double c = p->ArrayOrEmpty()[0].NumberOr(-1), r = p->ArrayOrEmpty()[1].NumberOr(-1);

        if (!grid.Str("collection_name").empty() && grid.src && !grid.src->gridTemplate) {
            if (!std::isfinite(c) || !std::isfinite(r) || c < 0 || r < 0 || c >= cols || r >= 16384)
                return false;
            col = static_cast<size_t>(c);
            row = static_cast<size_t>(r);
            return true;
        }
        if (r < 0 || c < 0 || r >= rows || c >= cols || !std::isfinite(r) || !std::isfinite(c))
            return false;
        row = static_cast<size_t>(r);
        col = static_cast<size_t>(c);
    } else if (GridVertical(grid)) {
        row = index % static_cast<size_t>(rows);
        col = index / static_cast<size_t>(rows);
    } else {
        col = index % static_cast<size_t>(cols);
        row = index / static_cast<size_t>(cols);
    }
    return col < static_cast<size_t>(cols) && row < static_cast<size_t>(rows);
}

void Evaluator::GridMetrics(LNode& n, const std::vector<LNode*>& live, float availW, float availH,
                            std::vector<float>& colWidth, std::vector<float>& rowHeight) const {
    int cols = 1, rows = 1;
    GridShape(n, live, availW, availH, cols, rows);
    colWidth.assign(static_cast<size_t>(cols), 0);
    rowHeight.assign(static_cast<size_t>(rows), 0);
    if (const auto fit = fittedGrids.find(&n); fit != fittedGrids.end() && fit->second.count != 0) {
        const auto& cell = *n.kids[fit->second.first];
        std::ranges::fill(colWidth, cell.w);
        std::ranges::fill(rowHeight, cell.h);
        return;
    }
    float cellW = 0, cellH = 0;
    bool hasPositioned = false;
    for (size_t i = 0; i < live.size(); ++i) {
        size_t c, r;
        if (!GridCell(n, *live[i], i, cols, rows, c, r))
            continue;
        cellW = std::max(cellW, live[i]->w);
        cellH = std::max(cellH, live[i]->h);
        colWidth[c] = std::max(colWidth[c], live[i]->w);
        rowHeight[r] = std::max(rowHeight[r], live[i]->h);
        hasPositioned |= live[i]->Get("grid_position") != nullptr;
    }
    if (n.type == "grid_page_indicator" && cols > 0) {
        std::ranges::fill(colWidth, Known(availW) ? availW / static_cast<float>(cols) : cellW);
        return;
    }
    if (hasPositioned) {
        for (float& w : colWidth)
            if (w == 0)
                w = cellW;
        for (float& h : rowHeight)
            if (h == 0)
                h = cellH;
    }
}

void Evaluator::GridExtent(LNode& n, std::vector<LNode*>& live, float availW, float availH, float& w,
                           float& h) const {
    if (!n.Str("collection_name").empty() && n.src && !n.src->gridTemplate) {
        w = h = 0;
        for (const auto* child : live) {
            w = std::max(w, child->w);
            h = std::max(h, child->h);
        }
        return;
    }
    std::vector<float> colWidth, rowHeight;
    GridMetrics(n, live, availW, availH, colWidth, rowHeight);
    w = h = 0;
    for (float v : colWidth)
        w += v;
    for (float v : rowHeight)
        h += v;
}

void Evaluator::PlaceGrid(LNode& n, std::vector<LNode*>& live, float ax, float ay) {
    if (!n.Str("collection_name").empty() && n.src && !n.src->gridTemplate) {
        int cols = 1, rows = 1;
        GridDimensions(n, cols, rows);
        const float cellW = cols > 0 ? n.w / static_cast<float>(cols) : 0;
        const float cellH = rows > 0 ? n.h / static_cast<float>(rows) : 0;
        for (size_t i = 0; i < live.size(); ++i) {
            size_t col = 0, row = 0;
            auto& child = *live[i];
            if (!GridCell(n, child, i, cols, rows, col, row)) {
                child.visible = false;
                continue;
            }
            float ox = 0, oy = 0;
            Offset(child, n.w, n.h, ox, oy);
            child.x = static_cast<float>(col) * cellW + ox;
            child.y = static_cast<float>(row) * cellH + oy;
            Place(child, ax + child.x, ay + child.y);
        }
        return;
    }
    std::vector<float> colWidth, rowHeight;
    GridMetrics(n, live, n.w, n.h, colWidth, rowHeight);

    std::vector<float> x(colWidth.size() + 1, 0), y(rowHeight.size() + 1, 0);
    for (size_t c = 0; c < colWidth.size(); ++c)
        x[c + 1] = x[c] + colWidth[c];
    for (size_t r = 0; r < rowHeight.size(); ++r)
        y[r + 1] = y[r] + rowHeight[r];
    for (size_t i = 0; i < live.size(); ++i) {
        size_t c, r;
        if (!GridCell(n, *live[i], i, static_cast<int>(colWidth.size()), static_cast<int>(rowHeight.size()),
                      c, r)) {
            live[i]->visible = false;
            continue;
        }
        float ox = 0, oy = 0;
        Offset(*live[i], n.w, n.h, ox, oy);
        float cx = 0, cy = 0;
        if (n.Bool("use_child_anchors", false))
            AnchorPosition(*live[i], colWidth[c], rowHeight[r], cx, cy);
        live[i]->x = x[c] + cx + ox;
        live[i]->y = y[r] + cy + oy;
        Place(*live[i], ax + live[i]->x, ay + live[i]->y);
    }
}

void Evaluator::AnchorFraction(const std::string& name, float& fx, float& fy) {
    fx = fy = 0.5f;
    if (name.empty() || name == "center")
        return;
    if (name == "top_left") {
        fx = 0;
        fy = 0;
    } else if (name == "top_middle") {
        fx = 0.5f;
        fy = 0;
    } else if (name == "top_right") {
        fx = 1;
        fy = 0;
    } else if (name == "left_middle") {
        fx = 0;
        fy = 0.5f;
    } else if (name == "right_middle") {
        fx = 1;
        fy = 0.5f;
    } else if (name == "bottom_left") {
        fx = 0;
        fy = 1;
    } else if (name == "bottom_middle") {
        fx = 0.5f;
        fy = 1;
    } else if (name == "bottom_right") {
        fx = 1;
        fy = 1;
    }
}

void Evaluator::AnchorPosition(const LNode& k, float pw, float ph, float& x, float& y) const {
    float ffx, ffy, tfx, tfy;
    AnchorFraction(k.Str("anchor_from"), ffx, ffy);
    if (k.anchoredOffset) {
        tfx = ffx;
        tfy = ffy;
    } else {
        AnchorFraction(k.Str("anchor_to"), tfx, tfy);
    }
    x = pw * ffx - k.w * tfx;
    y = ph * ffy - k.h * tfy;
}

void Evaluator::Offset(const LNode& k, float pw, float ph, float& x, float& y) const {
    x = y = 0;
    const json::Value* o = k.Get("offset");
    if (o && o->IsArray() && o->ArrayOrEmpty().size() >= 2) {
        for (int axis = 0; axis < 2; axis++) {
            const Dim d = ParseDim(o->ArrayOrEmpty()[static_cast<size_t>(axis)]);
            DimContext c;
            c.parent = axis == 0 ? pw : ph;
            c.parentX = k.w;
            c.parentY = k.h;
            float v = 0;
            if (EvalDim(d, c, v))
                (axis == 0 ? x : y) = v;
        }
    }
    if (k.anchoredOffset && k.anchoredOffset->relative) {
        float ax, ay;
        AnchorFraction(k.Str("anchor_from"), ax, ay);
        if (ax != .5f)
            x = (1.f - 2.f * ax) * k.anchoredOffset->fractions[0] * pw;
        if (ay != .5f)
            y = (1.f - 2.f * ay) * k.anchoredOffset->fractions[1] * ph;
    }
}

}
