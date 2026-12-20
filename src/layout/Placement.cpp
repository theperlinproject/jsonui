#include "jsonui/detail/LabelText.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiLayout.hpp"
#include "jsonui/detail/layout/Dimensions.hpp"
#include "jsonui/detail/layout/Evaluator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace jsonui::engine::layout {
void Evaluator::Measure(LNode& n, float pw, float ph, float fillW, float fillH, float sibW, float sibH,
                        bool viewport) {
    const std::array<float, 8> inputs{pw, ph, fillW, fillH, sibW, sibH, viewport ? 1.0f : 0.0f,
                                      float((parentWFromChildren ? 1 : 0) | (parentHFromChildren ? 2 : 0))};
    if (n.measured && std::equal(inputs.begin(), inputs.end(), n.measureInputs.begin(), [](float a, float b) {
            return a == b || (std::isnan(a) && std::isnan(b));
        }))
        return;
    n.measured = true;
    n.measureInputs = inputs;
    n.dependsW = n.dependsH = false;
    const bool isStack = n.type == "stack_panel";
    const bool isGrid = n.type == "grid" || n.type == "grid_page_indicator";
    const auto fit = fittedGrids.find(&n);
    const bool fitted = fit != fittedGrids.end();
    // "default" is the parent's extent. When the parent is itself sized by its content along a stack panel's
    // axis, that would be circular (and collapse to zero): the stack then takes its children laid end to end.
    // common.scroll_bar_and_track sizes the scrollbar column this way ("100%c" around a "default" stack).
    const bool stackVertical = isStack && StackVertical(n);
    // A stack panel with no size at all (implicit "default") also takes its children's sum inside a
    // parent whose extent comes from its children, where the parent's size would be circular.
    const bool implicitSize = isStack && !n.Get("size");
    // A size-less stack whose visible children are all sized by their own content along its axis
    // (pixels, "100%c"/"100%cm", label text) is as long as those children, like Bedrock: the
    // vanilla hud_title_text stack (offset [0, -19], centred by its default anchor) then sits just
    // above the screen's centre instead of filling the screen with its first line at the very top.
    // Stacks with a parent-relative child keep the parent's extent (scroll_bar_and_track needs it).
    const auto contentChildren = [&](bool vertical) {
        bool any = false;
        for (const auto& kid : n.kids) {
            if (!kid->visible)
                continue;
            Dim kw, kh;
            SizeSpecs(*kid, kw, kh);
            const Dim& main = vertical ? kh : kw;
            if (main.empty() || UsesParent(main) || (UsesKind(main, Term::Default) && !kid->IsLabel()))
                return false;
            any = true;
        }
        return any;
    };
    const bool contentW =
        fitted || (isStack && !stackVertical &&
                   (!Known(pw) || (implicitSize && (parentWFromChildren || contentChildren(false)))));
    const bool contentH =
        fitted || (isStack && stackVertical &&
                   (!Known(ph) || (implicitSize && (parentHFromChildren || contentChildren(true)))));

    Dim wd, hd;
    SizeSpecs(n, wd, hd);
    if (viewport) {
        wd = {{Term::Px, pw, 1}};
        hd = {{Term::Px, ph, 1}};
    }
    n.dependsW = UsesParent(wd) || UsesKind(wd, Term::Default);
    n.dependsH = UsesParent(hd) || UsesKind(hd, Term::Default);

    float intrinsicW = kUnknown, intrinsicH = kUnknown;
    Intrinsic(n, pw, ph, wd, fillW, sibW, intrinsicW, intrinsicH);

    float w = kUnknown, h = kUnknown;
    auto resolve = [&]() {
        DimContext cw, ch;
        cw.parent = pw;
        ch.parent = ph;

        cw.parentX = ch.parentX = w;
        cw.parentY = ch.parentY = h;
        cw.fill = fillW;
        ch.fill = fillH;
        cw.sibling = sibW;
        ch.sibling = sibH;
        cw.intrinsic = intrinsicW;
        ch.intrinsic = intrinsicH;
        cw.defaultValue = contentW ? kUnknown : pw;
        ch.defaultValue = contentH ? kUnknown : ph;
        for (int pass = 0; pass < 2; ++pass) {
            cw.parentX = w;
            cw.parentY = h;
            if (!Known(w) && EvalDim(wd, cw, w) && !viewport)
                ClampSize(n, pw, ph, w, h, 0);
            ch.parentX = w;
            ch.parentY = h;
            if (!Known(h) && EvalDim(hd, ch, h) && !viewport)
                ClampSize(n, pw, ph, w, h, 1);
        }
    };
    resolve();

    if (!viewport)
        ClampSize(n, pw, ph, w, h);
    const bool wKnown0 = Known(w), hKnown0 = Known(h);
    const float w0 = w, h0 = h;

    const bool needsChildrenW = UsesKind(wd, Term::PctChildren) || UsesKind(wd, Term::PctChildrenMax);
    const bool needsChildrenH = UsesKind(hd, Term::PctChildren) || UsesKind(hd, Term::PctChildrenMax);
    const bool inheritW = n.Bool("inherit_max_sibling_width", false),
               inheritH = n.Bool("inherit_max_sibling_height", false);
    const bool needsSiblingW = UsesKind(wd, Term::PctSibling) || inheritW;
    const bool needsSiblingH = UsesKind(hd, Term::PctSibling) || inheritH;
    n.needSibW = needsSiblingW;
    n.needSibH = needsSiblingH;

    if (fitted)
        FitGridChildren(n, fit->second, w, h);
    std::vector<LNode*> live;
    live.reserve(n.kids.size());
    for (auto& k : n.kids)
        if (k->visible)
            live.push_back(k.get());

    const bool vertical = isStack && StackVertical(n);
    // Children measured from here on see whether this control's extent comes from them.
    struct DerivedScope {
        bool& w;
        bool& h;
        const bool oldW, oldH;
        ~DerivedScope() {
            w = oldW;
            h = oldH;
        }
    } derived{parentWFromChildren, parentHFromChildren, parentWFromChildren, parentHFromChildren};
    parentWFromChildren = needsChildrenW || contentW;
    parentHFromChildren = needsChildrenH || contentH;
    MeasureChildren(n, live, w, h, isStack, vertical, isGrid);

    float sumW = 0, sumH = 0, maxW = 0, maxH = 0;
    if (isGrid) {
        GridExtent(n, live, Known(w) ? w : n.w, Known(h) ? h : n.h, sumW, sumH);
        maxW = sumW;
        maxH = sumH;
    } else {

        const auto control = [&](const char* key) -> std::string_view {
            const auto* v = n.p.Find(key);
            return v && v->IsString() ? std::string_view(v->StringOrEmpty()) : std::string_view{};
        };
        std::array<std::string_view, 7> resting;
        size_t count = 0;
        if (n.type == "button" || n.type == "edit_box") {
            const auto normal = control("default_control");
            for (const char* key : {"hover_control", "pressed_control", "locked_control"})
                if (const auto name = control(key); !name.empty() && name != normal)
                    resting[count++] = name;
        } else if (n.type == "toggle" || n.type == "dropdown") {
            const auto normal = control("unchecked_control");
            for (const char* key : {"checked_control", "checked_hover_control", "unchecked_hover_control",
                                    "checked_locked_control", "unchecked_locked_control",
                                    "checked_locked_hover_control", "unchecked_locked_hover_control"})
                if (const auto name = control(key); !name.empty() && name != normal)
                    resting[count++] = name;
        }
        for (LNode* k : live) {
            if (std::find(resting.begin(), resting.begin() + count, k->id) != resting.begin() + count)
                continue;
            maxW = std::max(maxW, k->w);
            maxH = std::max(maxH, k->h);
            sumW += k->w;
            sumH += k->h;
        }
    }
    {
        DimContext cw, ch;
        cw.parent = pw;
        ch.parent = ph;
        cw.parentX = ch.parentX = w;
        cw.parentY = ch.parentY = h;
        cw.fill = fillW;
        ch.fill = fillH;
        cw.sibling = sibW;
        ch.sibling = sibH;
        cw.intrinsic = intrinsicW;
        ch.intrinsic = intrinsicH;
        cw.defaultValue = contentW ? sumW : pw;
        ch.defaultValue = contentH ? sumH : ph;
        cw.childrenMax = maxW;
        ch.childrenMax = maxH;

        cw.children = isStack && vertical ? maxW : sumW;
        ch.children = isStack && !vertical ? maxH : sumH;
        for (int pass = 0; pass < 2; ++pass) {
            cw.parentX = w;
            cw.parentY = h;
            if (!Known(w) || needsChildrenW) {
                float t = kUnknown;
                if (EvalDim(wd, cw, t)) {
                    w = t;
                    if (!viewport)
                        ClampSize(n, pw, ph, w, h, 0);
                }
            }
            ch.parentX = w;
            ch.parentY = h;
            if (!Known(h) || needsChildrenH) {
                float t = kUnknown;
                if (EvalDim(hd, ch, t)) {
                    h = t;
                    if (!viewport)
                        ClampSize(n, pw, ph, w, h, 1);
                }
            }
        }
    }
    if (!Known(w))
        w = 0;
    if (!Known(h))
        h = 0;
    if (inheritW && Known(sibW))
        w = std::max(w, sibW);
    if (inheritH && Known(sibH))
        h = std::max(h, sibH);
    if (!viewport) {
        ClampSize(n, pw, ph, w, h);

        if (UsesKind(hd, Term::PctX) && !UsesKind(wd, Term::PctY) && !needsChildrenH) {
            DimContext c;
            c.parent = ph;
            c.parentX = w;
            c.parentY = h;
            c.fill = fillH;
            c.sibling = sibH;
            c.intrinsic = intrinsicH;
            c.defaultValue = ph;
            float t = kUnknown;
            if (EvalDim(hd, c, t)) {
                h = t;
                ClampSize(n, pw, ph, w, h, 1);
            }
        } else if (UsesKind(wd, Term::PctY) && !UsesKind(hd, Term::PctX) && !needsChildrenW) {
            DimContext c;
            c.parent = pw;
            c.parentX = w;
            c.parentY = h;
            c.fill = fillW;
            c.sibling = sibW;
            c.intrinsic = intrinsicW;
            c.defaultValue = pw;
            float t = kUnknown;
            if (EvalDim(wd, c, t)) {
                w = t;
                ClampSize(n, pw, ph, w, h, 0);
            }
        }
    }
    if (n.IsLabel() && UsesKind(hd, Term::Default) && w > 0 && w != n.textMeasureWrap &&
        (w + 0.001f < n.textWidth || (n.textMeasureWrap > 0 && w > n.textMeasureWrap && n.textLines > 1))) {
        float measuredWidth = 0, measuredHeight = 0;
        MeasureLabel(n, w, measuredWidth, measuredHeight);
        DimContext c;
        c.parent = ph;
        c.parentX = w;
        c.parentY = h;
        c.fill = fillH;
        c.sibling = sibH;
        c.intrinsic = measuredHeight;
        c.defaultValue = ph;
        float resolved = h;
        if (EvalDim(hd, c, resolved)) {
            h = resolved;
            ClampSize(n, pw, ph, w, h, 1);
            if (inheritH && Known(sibH))
                h = std::max(h, sibH);
        }
    }
    n.w = std::isfinite(w) ? std::max(0.0f, w) : 0.0f;
    n.h = std::isfinite(h) ? std::max(0.0f, h) : 0.0f;

    {
        bool redo = false;
        for (LNode* k : live)
            if ((k->dependsW && (!wKnown0 || w0 != n.w)) || (k->dependsH && (!hKnown0 || h0 != n.h)))
                redo = true;
        if (redo)
            MeasureChildren(n, live, n.w, n.h, isStack, vertical, isGrid);
    }
}

void Evaluator::Place(LNode& n, float ax, float ay) {
    n.ax = ax;
    n.ay = ay;
    const bool retained = services.hostWidgetPresentation && !services.hostWidgetAnimationState;
    if (n.IsLabel()) {
        auto* memo = retained && !services.fonts ? n.memo.get() : nullptr;
        if (memo && memo->wrap && memo->wrap->w == n.w && memo->wrap->h == n.h &&
            !memo->wrap->lines.empty()) {
            n.lines = std::move(memo->wrap->lines);
            memo->wrap->lines.clear();
        } else {
            WrapFinal(n);
            if (memo) {
                if (!memo->wrap && !n.lines.empty())
                    memo->wrap = std::make_unique<NodeMemo::LabelWrap>();
                if (memo->wrap) {
                    memo->wrap->lines.clear();
                    memo->wrap->w = n.w;
                    memo->wrap->h = n.h;
                }
            }
        }
    }
    if (n.type == "stack_panel") {
        const bool vertical = StackVertical(n);
        if (n.Bool("use_priority", false)) {
            const float available = vertical ? n.h : n.w;
            float required = 0;
            for (const auto& k : n.kids)
                if (k->visible && k->Str("priority_rule") != "show_when_controls_are_hidden")
                    required += vertical ? k->h : k->w;
            if (required <= available) {
                for (auto& k : n.kids)
                    if (k->visible && k->Str("priority_rule") == "show_when_controls_are_hidden")
                        k->visible = false;
            } else if (available > 0) {
                struct RankedChild {
                    LNode* node;
                    double priority;
                };

                std::vector<RankedChild> ordered;
                ordered.reserve(n.kids.size());
                for (auto& k : n.kids)
                    if (k->visible)
                        ordered.push_back({k.get(), k->Num("priority", 0)});
                std::stable_sort(ordered.begin(), ordered.end(),
                                 [](const RankedChild& a, const RankedChild& b) {
                                     return a.priority < b.priority;
                                 });
                float remaining = available;
                for (const auto& [k, priority] : ordered) {
                    const float extent = vertical ? k->h : k->w;
                    if (priority <= 0 || extent <= remaining)
                        remaining -= extent;
                    else
                        k->visible = false;
                }
            }
        }
        const bool childAnchors = n.Bool("use_child_anchors", false);
        float cursor = 0;
        for (auto& k : n.kids) {
            if (!k->visible)
                continue;
            float ox = 0, oy = 0;
            Offset(*k, n.w, n.h, ox, oy);
            if (vertical) {
                float cx = 0, cy = 0;
                if (childAnchors)
                    AnchorPosition(*k, n.w, n.h, cx, cy);
                k->x = cx + ox;
                k->y = cursor + oy;
                cursor += k->h;
            } else {
                float cx = 0, cy = 0;
                if (childAnchors)
                    AnchorPosition(*k, n.w, n.h, cx, cy);
                k->x = cursor + ox;
                k->y = cy + oy;
                cursor += k->w;
            }
            Place(*k, ax + k->x, ay + k->y);
        }
    } else if (n.type == "grid" || n.type == "grid_page_indicator") {
        std::vector<LNode*> live;
        live.reserve(n.kids.size());
        for (auto& k : n.kids)
            if (k->visible)
                live.push_back(k.get());
        PlaceGrid(n, live, ax, ay);
    } else {
        for (auto& k : n.kids) {
            if (!k->visible)
                continue;
            // Anchors and dimension expressions belong to the retained node.
            // Absolute origin still follows the parent every time it moves.
            auto* pos = retained && k->memo && !k->anchoredOffset ? &k->memo->placement : nullptr;
            if (pos && *pos && (*pos)->pw == n.w && (*pos)->ph == n.h && (*pos)->w == k->w &&
                (*pos)->h == k->h) {
                k->x = (*pos)->x;
                k->y = (*pos)->y;
            } else {
                float ox = 0, oy = 0;
                Offset(*k, n.w, n.h, ox, oy);
                float cx = 0, cy = 0;
                AnchorPosition(*k, n.w, n.h, cx, cy);
                k->x = cx + ox;
                k->y = cy + oy;
                if (pos)
                    *pos = NodeMemo::Placement{n.w, n.h, k->w, k->h, k->x, k->y};
            }
            Place(*k, ax + k->x, ay + k->y);
        }
    }
}

void Evaluator::LayoutTooltips(LNode& root, float width, float height) {
    const auto hasTrigger = [](const auto& self, const LNode& node) -> bool {
        return node.type == "tooltip_trigger" || std::ranges::any_of(node.kids, [&](const auto& child) {
            return self(self, *child);
        });
    };
    if (!hasTrigger(hasTrigger, root))
        return;
    struct Trigger {
        LNode* node;
        bool active;
    };

    std::vector<Trigger> triggers;
    std::unordered_map<LNode*, LNode*> parents;
    const auto visit = [](const auto& self, LNode& node, LNode* parent, bool visible,
                          const auto& callback) -> void {
        visible = visible && node.visible && node.paint;
        callback(node, parent, visible);
        for (auto& child : node.kids)
            self(self, *child, &node, visible, callback);
    };
    visit(visit, root, nullptr, true, [&](LNode& node, LNode* parent, bool visible) {
        parents.emplace(&node, parent);
        if (node.type == "tooltip_trigger") {
            const auto state = [&](const char* name) {
                const auto* value = node.bag.Find(name);
                return value && Truthy(*value);
            };
            triggers.push_back({&node, visible && node.enabled && (state("#hovered") || state("#focused"))});
        }
    });

    if (triggers.empty())
        return;

    const auto find = [&](LNode& trigger, const char* property) -> LNode* {
        const auto name = trigger.Str(property);
        if (name.empty())
            return nullptr;
        const auto search = [&](const auto& self, LNode& node, const LNode* skip) -> LNode* {
            if (&node == skip)
                return nullptr;
            if (node.id == name)
                return &node;
            for (auto& child : node.kids)
                if (auto* found = self(self, *child, skip))
                    return found;
            return nullptr;
        };
        LNode* visited = nullptr;
        for (auto* scope = &trigger; scope; scope = parents.at(scope)) {
            if (auto* found = search(search, *scope, visited))
                return found;
            visited = scope;
        }
        return nullptr;
    };
    const auto measure = [&] {
        Measure(root, width, height, kUnknown, kUnknown, kUnknown, kUnknown, true);
    };
    const auto setVisible = [&](LNode& node, bool visible) {
        if (node.visible == visible)
            return;
        node.visible = visible;
        for (auto* ancestor = parents.at(&node); ancestor; ancestor = parents.at(ancestor))
            ancestor->measured = false;
    };

    struct Popup {
        std::string top, bottom, area;
    };

    std::vector<Popup> active;
    std::unordered_set<std::string> popups;
    std::unordered_set<std::string> visible;
    for (const auto& trigger : triggers) {
        auto* top = find(*trigger.node, "tooltip_top_content_control");
        auto* bottom = find(*trigger.node, "tooltip_bottom_content_control");
        if (top)
            popups.insert(top->instanceKey);
        if (bottom)
            popups.insert(bottom->instanceKey);
        if (trigger.active && top)
            if (auto* area = find(*trigger.node, "tooltip_area")) {
                active.push_back(
                    {top->instanceKey, bottom ? bottom->instanceKey : std::string{}, area->instanceKey});
                visible.insert(top->instanceKey);
            }
    }

    for (const auto& [node, parent] : parents)
        if (popups.contains(node->instanceKey))
            setVisible(*node, visible.contains(node->instanceKey));

    if (!active.empty()) {
        measure();
        // The provisional layout may fit new grid cells or hide lower-priority controls.
        // Use instance keys through measurement and restore the authored visibility after the probe.
        std::unordered_set<std::string> before;
        visit(visit, root, nullptr, true, [&](LNode& node, LNode*, bool) {
            if (node.visible)
                before.insert(node.instanceKey);
        });
        Place(root, 0, 0);
        FitScrollbars(root, true);
        std::unordered_map<std::string_view, float> topEdges;
        parents.clear();
        visit(visit, root, nullptr, true, [&](LNode& node, LNode* parent, bool placed) {
            parents.emplace(&node, parent);
            if (placed)
                topEdges.emplace(node.instanceKey, node.ay);
        });
        visible.clear();
        for (const auto& popup : active) {
            const auto top = topEdges.find(popup.top), area = topEdges.find(popup.area);
            if (top == topEdges.end())
                continue;
            if (area != topEdges.end() && top->second >= area->second)
                visible.insert(popup.top);
            else if (!popup.bottom.empty())
                visible.insert(popup.bottom);
        }
        for (const auto& [node, parent] : parents) {
            if (popups.contains(node->instanceKey))
                setVisible(*node, visible.contains(node->instanceKey));
            else if (!node->visible && before.contains(node->instanceKey))
                node->visible = true;
        }
    }
    measure();
}

namespace {
float ScrollRequest(const UiServices& services, const LNode& view) {
    float request = services.scrollOffset;
    if (services.scrollOffsets) {
        if (const auto it = services.scrollOffsets->find(view.instanceKey);
            it != services.scrollOffsets->end())
            request = it->second;
    }
    return std::isfinite(request) ? request : 0.f;
}

float ScrollPixels(float offset, float range) {
    // Keep subpixel requests for input. Both ends must be exactly reachable.
    return offset == range ? offset : std::trunc(offset * 8.f) * .125f;
}

void ShiftSubtree(LNode& node, float dx, float dy) {
    node.ax += dx;
    node.ay += dy;
    for (auto& child : node.kids)
        ShiftSubtree(*child, dx, dy);
}
}

bool Evaluator::UpdateScrollPlacement() {
    auto& view = *retainedView;
    const float range = view.scrollRange;
    if (services.scrollWrites)
        (*services.scrollWrites)["\x01range:" + view.instanceKey] = range;
    const float next = std::clamp(ScrollRequest(services, view), 0.f, range);
    if (view.scrollOffset == next)
        return false;
    const bool horizontal = view.scrollHorizontal;
    const float delta = ScrollPixels(view.scrollOffset, range) - ScrollPixels(next, range);
    view.scrollOffset = retainedViewport->scrollOffset = next;
    if (delta != 0)
        for (auto* content : retainedContent)
            ShiftSubtree(*content, horizontal ? delta : 0, horizontal ? 0 : delta);
    if (auto* thumb = retainedThumb; thumb && range > 0) {
        const float travel =
            horizontal ? thumb->scrollTrackWidth - thumb->w : thumb->scrollTrackHeight - thumb->h;
        const float at = next / range * travel;
        ShiftSubtree(*thumb, horizontal ? thumb->scrollTrackX + at - thumb->ax : 0,
                     horizontal ? 0 : thumb->scrollTrackTop + at - thumb->ay);
    }
    return true;
}

void Evaluator::FitScrollbars(LNode& node, bool provisional) {
    if (!node.visible)
        return;
    if (node.type == "scroll_view") {
        const std::string viewportName =
            node.Str("scroll_view_port", node.Str("scrolling_view_port", "scrolling_view_port"));
        const std::string contentName =
            node.Str("scroll_content", node.Str("scrolling_content", "scrolling_content"));
        const std::string trackName = node.Str("scrollbar_track", "scrollbar_track");
        const std::string thumbName = node.Str("scrollbar_box", "scrollbar_box");
        LNode* viewport = nullptr;
        LNode* namedContent = nullptr;
        LNode* track = nullptr;
        LNode* thumb = nullptr;
        const auto find = [&](const auto& self, LNode& parent) -> void {
            for (auto& child : parent.kids) {
                if (!child->visible && child->type != "scrollbar_box" && child->type != "scroll_track")
                    continue;
                if (!namedContent && child->id == contentName)
                    namedContent = child.get();
                if (child->type == "scroll_view")
                    continue;
                if (!viewport && child->id == viewportName)
                    viewport = child.get();
                if (child->id == trackName || (!track && child->type == "scroll_track"))
                    track = child.get();
                if (child->id == thumbName || (!thumb && child->type == "scrollbar_box"))
                    thumb = child.get();
                self(self, *child);
            }
        };
        find(find, node);
        // A scroll view may own its content directly. Resolve named content through
        // wrappers, but never borrow a nested scroller's track, viewport or rows.
        if (!viewport)
            viewport = &node;
        std::vector<LNode*> content;
        if (namedContent && namedContent != viewport)
            content.push_back(namedContent);
        else
            for (auto& child : viewport->kids)
                if (child->visible && child.get() != track && child.get() != thumb)
                    content.push_back(child.get());

        const auto& bounds = namedContent ? *namedContent : *viewport;
        float endX = bounds.ax + bounds.w, endY = bounds.ay + bounds.h;
        const auto extend = [&](const auto& self, const LNode& item) -> void {
            if (!item.visible)
                return;
            endX = std::max(endX, item.ax + item.w);
            endY = std::max(endY, item.ay + item.h);
            if (item.type != "scroll_view" && !item.Bool("clips_children", false))
                for (const auto& child : item.kids)
                    self(self, *child);
        };
        if (namedContent && namedContent != viewport) {
            for (const auto& child : namedContent->kids)
                extend(extend, *child);
        } else {
            for (const auto* child : content)
                extend(extend, *child);
        }
        const float spanX = endX - (namedContent ? std::min(viewport->ax, namedContent->ax) : viewport->ax);
        const float spanY = endY - (namedContent ? std::min(viewport->ay, namedContent->ay) : viewport->ay);
        const auto direction = thumb ? thumb->Str("draggable") : std::string{};
        const bool horizontal =
            direction == "horizontal" ||
            (direction != "vertical" && (node.Str("orientation") == "horizontal" ||
                                         (namedContent && namedContent->Str("draggable") == "horizontal") ||
                                         (spanY <= viewport->h && spanX > viewport->w)));
        const auto length = [horizontal](const LNode& child) { return horizontal ? child.w : child.h; };
        if (viewport->visible && length(*viewport) > 0) {
            const float viewportLength = length(*viewport);
            const float contentLength = horizontal ? spanX : spanY;
            const float range = std::max(0.f, contentLength - viewportLength);
            float requested = ScrollRequest(services, node);
            // A bound force signal is consumed once, even if its source stays true between ticks.
            const auto* force = node.bag.Find("#force_scroll_to_end");
            const bool forceRequested = force && force->BoolOr(false);
            bool toEnd = forceRequested &&
                         (!services.scrollForceLatched || !services.scrollForceLatched->contains(node.instanceKey));
            if (forceRequested && !provisional) {
                if (services.scrollForceWrites)
                    services.scrollForceWrites->insert(node.instanceKey);
                node.bag.Set("#force_scroll_to_end", json::Value(false));
            }
            if (node.Bool("jump_to_bottom_on_update", false) && services.scrollRanges) {
                const auto previous = services.scrollRanges->find(node.instanceKey);
                if (previous == services.scrollRanges->end() || range > previous->second + 1e-3f)
                    toEnd = true;
            }
            if (toEnd)
                requested = range;
            if (!provisional && services.scrollWrites) {
                (*services.scrollWrites)["\x01range:" + node.instanceKey] = range;
                if (toEnd)
                    (*services.scrollWrites)[node.instanceKey] = range;
            }
            const bool touch = node.Bool("touch_mode", false);
            const auto fade = touch && services.touchScrollbarAlpha
                                  ? services.touchScrollbarAlpha(node.instanceKey) : std::nullopt;
            node.touchScrollbar = thumb && touch;
            node.scrollGesture = track && thumb && !content.empty();
            const auto* gesture = node.bag.Find("#gesture_control_enabled");
            const auto integerFlag = [&](const char* key, bool fallback) {
                const auto* p = node.p.Find(key);
                if (!p)
                    return fallback;
                return p->BoolOr(p->IsInteger() ? p->IntegerOr() != 0 : fallback);
            };
            const bool gestureEnabled = gesture ? gesture->BoolOr(false) : integerFlag("gesture_control_enabled", false);
            node.scrollGestureMotion =
                node.scrollGesture && gestureEnabled &&
                (integerFlag("allow_scroll_even_when_content_fits", true) || range > 0);
            const float elastic = !toEnd && services.scrollElastic && services.scrollElastic(node.instanceKey)
                                     ? viewportLength * .25f : 0.f;
            const float offset = std::clamp(requested, -elastic, range + elastic);
            if (!provisional && node.touchScrollbar) {
                thumb->bag.Set("#is_scroll_bar_box", json::Value(true));
                node.bag.Set("#scroll_bar_visible", json::Value(fade ? *fade > 0 : thumb->visible));
            }
            const float positionedOffset = ScrollPixels(offset, range);
            node.scrollOffset = offset;
            node.scrollRange = range;
            node.scrollHorizontal = horizontal;
            node.scrollViewportLength = viewportLength;
            viewport->scrollViewport = true;
            viewport->scrollHorizontal = horizontal;
            viewport->scrollOffset = offset;
            viewport->scrollRange = range;
            viewport->p.Set("clips_children", json::Value(true));
            for (auto* child : content) {
                child->scrollContent = true;
                child->scrollClipSource = viewport;
                if (positionedOffset != 0)
                    ShiftSubtree(*child, horizontal ? -positionedOffset : 0.f,
                                 horizontal ? 0.f : -positionedOffset);
            }

            // The bar and track are only shown while there is something to scroll.
            if (!provisional && range <= 0 && !node.Bool("scrollbar_always_visible", false)) {
                const auto panel = node.Str("scroll_box_and_track_panel");
                const auto hide = [&](const auto& self, LNode& parent) -> void {
                    for (auto& child : parent.kids) {
                        if (child->type == "scroll_view")
                            continue;
                        if ((!panel.empty() && child->id == panel) || child.get() == thumb || child.get() == track) {
                            child->paint = false;
                            child->visible = false;
                        }
                        else
                            self(self, *child);
                    }
                };
                hide(hide, node);
            }
            if (!provisional && fade && thumb &&
                (range > 0 || node.Bool("scrollbar_always_visible", false))) {
                thumb->visible = thumb->paint = *fade > 0;
                const auto scaleAlpha = [&](const auto& self, LNode& child, float scale) -> void {
                    child.alpha *= scale;
                    child.descendantAlpha *= scale;
                    for (auto& descendant : child.kids)
                        self(self, *descendant, scale);
                };
                for (auto& child : thumb->kids) {
                    const bool propagates = child->Bool("propagate_alpha", false) ||
                        (child->bag.Find("#propagateAlpha") && Truthy(*child->bag.Find("#propagateAlpha")));
                    if (propagates && child->descendantAlpha > 0) {
                        const float scale = thumb->descendantAlpha * *fade / child->descendantAlpha;
                        for (auto& descendant : child->kids)
                            scaleAlpha(scaleAlpha, *descendant, scale);
                        child->descendantAlpha = thumb->descendantAlpha * *fade;
                    }
                    child->alpha = thumb->descendantAlpha * *fade;
                }
            }
            if (track && thumb && length(*track) > 0 && (horizontal ? thumb->h : thumb->w) > 0) {
                const float trackLength = length(*track);
                const float fraction = contentLength > viewportLength ? std::max(.1f, viewportLength / contentLength)
                                                                      : 1.f;
                // Respect a fixed authored thumb. A full-track template is auto-sized.
                float thumbLength = std::min(trackLength, std::ceil(trackLength * fraction));
                const auto* size = thumb->Get("size");
                const size_t axis = horizontal ? 0 : 1;
                if (size && size->ArrayOrEmpty().size() > axis && size->ArrayOrEmpty()[axis].IsNumber() &&
                    length(*thumb) > 0 && length(*thumb) < trackLength)
                    thumbLength = length(*thumb);
                if (range > 0 && trackLength > 1)
                    thumbLength = std::min(thumbLength, trackLength - 1);
                const float travel = trackLength - thumbLength;
                const float thumbOffset = range > 0 ? std::clamp(offset / range, 0.f, 1.f) * travel : 0.f;
                const float width = horizontal ? thumbLength : thumb->w;
                const float height = horizontal ? thumb->h : thumbLength;
                const float x = horizontal ? track->ax + thumbOffset : thumb->ax;
                const float y = horizontal ? thumb->ay : track->ay + thumbOffset;
                Measure(*thumb, width, height, kUnknown, kUnknown, kUnknown, kUnknown, true);
                Place(*thumb, x, y);
                thumb->scrollHorizontal = horizontal;
                thumb->scrollViewportLength = viewportLength;
                thumb->scrollTrackX = horizontal ? track->ax : std::min(track->ax, x);
                thumb->scrollTrackTop = horizontal ? std::min(track->ay, y) : track->ay;
                thumb->scrollTrackWidth = horizontal ? trackLength
                    : std::max(track->ax + track->w, x + width) - thumb->scrollTrackX;
                thumb->scrollTrackHeight = horizontal ? std::max(track->ay + track->h, y + height) - thumb->scrollTrackTop
                                                     : trackLength;
                thumb->scrollMax = range;
            }
        }
    }
    for (auto& child : node.kids)
        FitScrollbars(*child, provisional);
}

}
