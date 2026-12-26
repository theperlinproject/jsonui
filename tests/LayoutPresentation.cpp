#ifdef NDEBUG
#undef NDEBUG
#endif
#include "jsonui/detail/layout/WidgetVisuals.hpp"
#include "jsonui/detail/layout/Evaluator.hpp"
#include "jsonui/detail/layout/Dimensions.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
using namespace jsonui;
using namespace jsonui::engine;
using namespace jsonui::engine::layout;

namespace {
struct EmptyData final : UiData {
    bool Global(const std::string&, json::Value&) const override { return false; }
};
LNode& child(LNode& parent, const char* id, const char* type) {
    auto node = std::make_unique<LNode>();
    node->id = id;
    node->type = type;
    node->instanceKey = parent.instanceKey + "/" + id;
    auto& ref = *node;
    parent.kids.push_back(std::move(node));
    return ref;
}
bool near(float a, float b) { return std::abs(a-b) < .0001f;
}

void live_set_test() {
    using jsonui::detail::hashed_view;
    std::vector<std::string> names;
    for (int i = 0; i < 40; ++i)
        names.push_back("control_" + std::to_string(i));
    // Few hash values, so that keys share slots and erasing has to move others.
    const auto key = [&](std::size_t i) { return hashed_view(names[i], i % 5); };
    jsonui::detail::hashed_view_set live;
    std::unordered_set<std::string_view> expected;
    std::size_t next = 7;
    for (int step = 0; step < 4000; ++step) {
        next = next * 1103515245 + 12345;
        const std::size_t i = (next >> 16) % names.size();
        if ((next >> 8) % 3)
            assert(live.insert(key(i)) == expected.insert(names[i]).second);
        else
            assert(live.erase(key(i)) == expected.erase(names[i]));
        assert(live.size() == expected.size() && live.contains(key(i)) == expected.contains(names[i]));
        for (const auto& held : live)
            assert(expected.contains(held.text) && live.contains(held));
    }
    const auto copy = std::string(names[0]);
    live.clear();
    assert(live.empty() && !live.contains(key(0)));
    assert(live.insert(key(0)) && !live.insert(hashed_view(copy, 0)));
    assert(live.begin()->text.data() == names[0].data());
}

void bound_absolute_size_test() {
    struct DimensionsData final : UiData {
        double width = 90;
        bool Global(const std::string& name, json::Value& out) const override {
            if (name != "#width")
                return false;
            out = json::Value(width);
            return true;
        }
    } data;
    json::Value document;
    std::string error;
    assert(json::Value::Parse(R"({
        "namespace":"test",
        "screen":{"type":"panel","size":[240,180],"controls":[
            {"region":{"type":"panel","size":[0,32],"anchor_from":"top_left","anchor_to":"top_left",
                "bindings":[{"binding_name":"#width","binding_name_override":"#size_binding_x_absolute"}],
                "controls":[{"image":{"type":"image","size":["50%","100%"]}}]}},
            {"fixed_width":{"type":"panel","size":[42,0],
                "property_bag":{"#size_binding_y_absolute":18,"#size_binding_x_absolute":"bad"}}}
        ]}
    })", document, error));
    const auto library = UiLibrary::WithDocument(nullptr, document);
    BuildReport report;
    const auto root = BuildTree(*library, "test.screen", {}, report);
    assert(root);
    EvaluationCache cache;
    UiServices services;
    services.cacheHostReads = true;
    for (const double width : {90, 160, 0, 40}) {
        data.width = width;
        const auto* evaluated = EvaluateTree(*root, data, services, cache, 240, 180);
        assert(evaluated && evaluated->kids.size() == 2);
        const auto& region = *evaluated->kids[0];
        const auto& image = *region.kids.at(0);
        assert(near(region.w, width) && near(region.h, 32));
        assert(near(image.w, width * .5) && near(image.h, 32));
        const auto& fixed = *evaluated->kids[1];
        assert(near(fixed.w, 42) && near(fixed.h, 18));
    }
}

void retained_label_test() {
    EmptyData data;
    UiServices services;
    services.hostWidgetPresentation = true;
    services.cacheHostReads = true;
    services.textWidth = [](const std::string& text, float scale, FontKind) {
        return text.size() * 6.f * scale;
    };
    Vars props;
    services.controlProperties = [&](std::string_view key) -> const Vars* {
        return key == "hud" ? &props : nullptr;
    };
    EvaluationCache cache;
    Node root;
    root.name = root.path = "hud";
    root.type = "panel";
    auto& child = *root.children.emplace_back(std::make_unique<Node>());
    child.name = child.path = "caption";
    child.type = "label";
    child.props.Set("anchor_from", json::Value("top_right"));
    child.props.Set("text", json::Value("Long text with line breaks and wrapping"));
    for (int i = 0; i < 16; ++i) {
        props["#count"] = json::Value(i);
        if (i == 10) {
            child.props.Set("text", json::Value("Another label"));
            ++services.contentGeneration;
        }
        const float width = i % 4 < 2 ? 72.f : 192.f;
        const auto* actual = EvaluateTree(root, data, services, cache, width, 80);
        EvaluationCache reference;
        const auto* fresh = EvaluateTree(root, data, services, reference, width, 80);
        // Node creation stamps deliberately differ between independent trees.
        assert(actual && fresh);
        const auto& a = *actual->kids.at(0);
        const auto& b = *fresh->kids.at(0);
        assert(a.ax == b.ax && a.ay == b.ay && a.w == b.w && a.h == b.h);
        assert(a.lines == b.lines && a.text == b.text && !a.lines.empty());
        if (i != 0 && i != 10)
            assert(cache.reusedControls == 1);
    }
}

void repeated_siblings_test() {
    EmptyData data;
    UiServices services;
    Vars props;
    services.controlProperties = [&](std::string_view key) -> const Vars* {
        return key == "hud" ? &props : nullptr;
    };
    EvaluationCache cache;
    Node root;
    root.name = root.path = "hud";
    root.type = "panel";
    for (int i = 0; i < 12; ++i) {
        auto& node = *root.children.emplace_back(std::make_unique<Node>());
        node.name = node.path = "repeated";
        node.type = "panel";
    }
    for (int frame = 0; frame < 16; ++frame) {
        props["#count"] = json::Value(frame);
        const auto* tree = EvaluateTree(root, data, services, cache, 640, 360);
        assert(tree && tree->kids.size() == root.children.size());
        for (size_t i = 0; i < tree->kids.size(); ++i)
            assert(tree->kids[i]->src == root.children[i].get());
        if (frame)
            assert(cache.reusedControls == 12 && cache.rebuiltControls == 1);
    }
}

void retained_layout_test() {
    EmptyData data;
    UiServices services;
    AnimHost anim;
    services.anim = &anim;
    services.cacheHostReads = true;
    services.hostWidgetPresentation = true;
    services.textWidth = [](const std::string& s, float scale, FontKind) { return s.size() * 6.f * scale; };
    Vars overrides;
    bool overrideActive = false;
    Vars state;
    services.controlProperties = [&](std::string_view key) -> const Vars* {
        return key == "caption" && !state.empty() ? &state : nullptr;
    };
    services.controlOverrides = [&](std::string_view key) -> const Vars* {
        return key == "caption" && overrideActive ? &overrides : nullptr;
    };
    EvaluationCache cache;
    Node root;
    root.name = root.path = "stack";
    root.type = "stack_panel";
    auto& label = *root.children.emplace_back(std::make_unique<Node>());
    label.name = label.path = "caption";
    label.type = "label";
    label.props.Set("text", json::Value("Initial"));
    const auto evaluate = [&](float width) {
        return EvaluateTree(root, data, services, cache, width, 200.f);
    };
    const auto first = LayoutDigest(*evaluate(320));
    assert(!cache.keptLayout && cache.Digest() == first);
    ++anim.now;
    assert(LayoutDigest(*evaluate(320)) == first && cache.keptLayout);
    assert(cache.rebuiltControls == 0 && cache.reusedControls == 2 && anim.liveInstances.size() == 2);
    assert(cache.Digest() == first);
    assert(evaluate(240)->w == 240 && !cache.keptLayout);
    assert(cache.Digest() != first && cache.Digest() == LayoutDigest(*cache.Tree()));
    state["#edit_display_text"] = json::Value("State");
    assert(evaluate(240)->kids.at(0)->text == "State" && !cache.keptLayout);
    state.clear();
    assert(evaluate(240)->kids.at(0)->text == "Initial" && !cache.keptLayout);
    overrideActive = true;
    overrides["#edit_display_text"] = json::Value("Changed");
    assert(evaluate(240)->kids.at(0)->text == "Changed" && !cache.keptLayout);
    assert(cache.Digest() == LayoutDigest(*cache.Tree()));
    ++services.contentGeneration;
    evaluate(240);
    assert(!cache.keptLayout);
    root.type = "scroll_view";
    cache.Reset();
    evaluate(240);
    services.scrollOffset = 12.f;
    assert(evaluate(240)->scrollRange == 0 && cache.keptLayout);
}

void retained_grid_test() {
    struct GridData final : UiData {
        std::string caption = "First";

        bool Global(const std::string& name, json::Value& out) const override {
            if (name != "#caption")
                return false;
            out = json::Value(caption);
            return true;
        }
    } data;

    UiServices services;
    AnimHost anim;
    services.anim = &anim;
    services.cacheHostReads = true;
    services.hostWidgetPresentation = true;
    services.textWidth = [](const std::string& s, float scale, FontKind) {
        return s.size() * 6.f * scale;
    };
    EvaluationCache cache;
    Node grid;
    grid.name = grid.path = "grid";
    grid.type = "grid";
    for (const char* id : {"first", "second"}) {
        auto& label = *grid.children.emplace_back(std::make_unique<Node>());
        label.name = label.path = id;
        label.type = "label";
        label.props.Set("text", json::Value("#caption"));
        auto& binding = label.bindings.emplace_back(json::Value::MakeObject());
        binding.Set("binding_name", json::Value("#caption"));
    }
    const auto evaluate = [&](float width) {
        ++anim.now;
        return EvaluateTree(grid, data, services, cache, width, 200.f);
    };
    const auto first = LayoutDigest(*evaluate(320));
    for (int i = 0; i < 4; ++i) {
        assert(LayoutDigest(*evaluate(320)) == first && cache.keptLayout);
        assert(cache.reusedControls == 3 && anim.liveInstances.size() == 3);
    }
    anim.liveInstances.clear();
    assert(evaluate(320) && anim.liveInstances.size() == 3);
    data.caption = "New";
    const auto* changed = evaluate(320);
    assert(!cache.keptLayout);
    for (const auto& label : changed->kids)
        assert(label->text == data.caption);
    assert(evaluate(320) && cache.keptLayout);
    assert(evaluate(240)->w == 240 && !cache.keptLayout);
    assert(evaluate(240) && cache.keptLayout);
    Vars overrides;
    overrides["#edit_display_text"] = json::Value("Override");
    services.controlOverrides = [&](std::string_view key) -> const Vars* {
        return key == "first" ? &overrides : nullptr;
    };
    ++services.contentGeneration;
    assert(evaluate(240)->kids.front()->text == "Override" && !cache.keptLayout);
    overrides.clear();
    assert(evaluate(240)->kids.front()->text == data.caption && !cache.keptLayout);
    services.controlOverrides = {};
    grid.props.Set("grid_dimension_binding", json::Value("dimensions"));
    ++services.contentGeneration;
    assert(evaluate(240));
    assert(evaluate(240) && !cache.keptLayout);
}

void partial_reuse_test(bool animated, bool widgetAnimations) {
    struct Data final : UiData {
        std::string counter, caption = "First";
        bool shown = true;

        bool Global(const std::string& name, json::Value& out) const override {
            if (name == "#shown")
                out = json::Value(shown);
            else if (name == "#counter" || name == "#caption")
                out = json::Value(name == "#counter" ? counter : caption);
            else
                return false;
            return true;
        }
    } data;

    Node root;
    root.name = root.path = "root";
    root.type = "panel";
    const auto add = [](Node& parent, std::string name, const char* type) -> Node& {
        auto& node = *parent.children.emplace_back(std::make_unique<Node>());
        node.name = node.path = std::move(name);
        node.type = type;
        return node;
    };
    const auto bind = [](Node& node, const char* source, const char* target) {
        auto& binding = node.bindings.emplace_back(json::Value::MakeObject());
        binding.Set("binding_name", json::Value(source));
        binding.Set("binding_name_override", json::Value(target));
    };
    auto& counter = add(root, "counter", "label");
    counter.props.Set("text", json::Value("#text"));
    bind(counter, "#counter", "#text");
    auto& panel = add(root, "panel", "panel");
    bind(panel, "#shown", "#visible");
    for (int i = 0; i < 80; ++i) {
        auto& label = add(panel, "label_" + std::to_string(i), "label");
        label.props.Set("text", json::Value("#text"));
        bind(label, "#caption", "#text");
    }

    AnimHost anim;
    UiServices services;
    services.anim = animated ? &anim : nullptr;
    services.cacheHostReads = true;
    services.hostWidgetPresentation = true;
    services.hostWidgetAnimationState = widgetAnimations;
    services.textWidth = [](const std::string& s, float scale, FontKind) {
        return s.size() * 6.f * scale;
    };
    EvaluationCache cache;
    for (int frame = 0; frame < 20; ++frame) {
        data.counter = std::to_string(frame);
        data.shown = frame < 6 || frame >= 11;
        if (frame == 4 || frame == 9 || frame == 15)
            data.caption += "!";
        const float width = frame % 2 == 0 ? 320.f : 420.f;
        ++anim.now;
        const auto* tree = EvaluateTree(root, data, services, cache, width, 180.f);
        assert(tree && !cache.keptLayout && tree->kids[0]->text == data.counter);
        const auto& group = *tree->kids[1];
        assert(group.visible == data.shown && group.kids.size() == 80);
        if (frame == 2)
            assert((group.memo->subtree != nullptr) == !widgetAnimations);
        if (animated)
            assert(anim.liveInstances.size() == 83);
        UiServices fresh = services;
        AnimHost reference;
        reference.now = anim.now;
        fresh.anim = animated ? &reference : nullptr;
        const auto full = EvaluateTree(root, data, fresh, width, 180.f);
        for (std::size_t i = 0; i < group.kids.size(); ++i) {
            const auto& expected = *full->kids[1]->kids[i];
            const auto& actual = *group.kids[i];
            assert(actual.text == expected.text && actual.lines == expected.lines);
            assert(actual.ax == expected.ax && actual.ay == expected.ay);
            assert(actual.visible == expected.visible && actual.paint == expected.paint);
            assert(actual.w == expected.w && actual.h == expected.h);
        }
    }
}

void retained_scroll_test() {
    EmptyData data;
    UiServices services;
    services.cacheHostReads = true;
    services.hostWidgetPresentation = true;
    AnimHost anim;
    services.anim = &anim;
    EvaluationCache cache;
    Node root;
    root.name = root.path = "view";
    root.type = "scroll_view";
    using V = json::Value;
    root.props.Set("scroll_content", V("paper"));
    const auto add = [&](const char* id, const char* type, int w, int h) -> Node& {
        auto& node = *root.children.emplace_back(std::make_unique<Node>());
        node.name = node.path = id;
        node.type = type;
        node.props.Set("size", V(V::Array{V(w), V(h)}));
        node.props.Set("anchor_from", V("top_left"));
        node.props.Set("anchor_to", V("top_left"));
        return node;
    };
    add("paper", "panel", 80, 300);
    add("scrollbar_track", "scroll_track", 10, 100);
    add("scrollbar_box", "scrollbar_box", 10, 20).props.Set("draggable", V("vertical"));
    add("fixed", "panel", 10, 20);
    for (const float request : {0.f, 40.f, 140.f, 100.f, 100.f, 300.f, -10.f, .2f, 0.f}) {
        ++anim.now;
        services.scrollOffset = request;
        const auto* view = EvaluateTree(root, data, services, cache, 100, 100);
        const auto offset = std::clamp(request, 0.f, 200.f);
        assert(view->scrollViewport && view->scrollRange == 200 && view->scrollOffset == offset);
        assert(near(view->kids[0]->ay, -std::trunc(offset * 8.f) / 8.f));
        assert(near(view->kids[2]->ay, offset * .4f) && view->kids[2]->h == 20);
        assert(view->kids[1]->ay == 0 && view->kids[3]->ay == 0);
        const auto fresh = EvaluateTree(root, data, services, 100, 100);
        assert(cache.Digest() == LayoutDigest(*view));
        for (size_t i = 0; i < view->kids.size(); ++i) {
            assert(near(view->kids[i]->ay, fresh->kids[i]->ay));
            assert(near(view->kids[i]->h, fresh->kids[i]->h));
        }
    }
}

void native_backup_font_test() {
    EmptyData data;
    UiServices services;
    services.resolveFont = [](FontKind kind) {
        return kind == FontKind::Seven ? FontKind::Bitmap : kind;
    };
    services.textWidth = [](const std::string&, float, FontKind kind) {
        return kind == FontKind::Ten ? 50.f : 20.f;
    };
    Node label;
    label.name = label.path = "label";
    label.type = "label";
    label.props.Set("text", json::Value("Title"));
    label.props.Set("font_type", json::Value("MinecraftSeven"));
    label.props.Set("backup_font_type", json::Value("MinecraftTen"));
    auto layout = EvaluateTree(label, data, services, 320, 180);
    assert(layout && layout->Str("font_type") == "MinecraftTen" && near(layout->textWidth, 50));

    label.props.Set("font_type", json::Value("default"));
    layout = EvaluateTree(label, data, services, 320, 180);
    assert(layout && layout->Str("font_type") == "default" && near(layout->textWidth, 20));
}
void hover_tests() {
    LNode button;
    button.instanceKey = "button";
    button.type = "button";
    button.p.Set("default_control", json::Value("rest"));
    button.p.Set("hover_control", json::Value("hot"));
    button.p.Set("pressed_control", json::Value("pressed"));
    auto& rest = child(button,"rest","image");
    auto& hot = child(button,"hot","image");
    auto& pressed = child(button,"pressed","image");
    const auto update = [&](bool hovered, bool down = false) {
        button.bag.Set("#hovered", json::Value(hovered));
        button.bag.Set("#pressed", json::Value(down));
        ApplyWidgetVisuals(button);
    };
    update(false); assert(rest.paint && !hot.paint && !pressed.paint);
    update(true); assert(!rest.paint && hot.paint && !pressed.paint);
    update(true,true); assert(!rest.paint && !hot.paint && pressed.paint);
    update(false); assert(rest.paint && !hot.paint && !pressed.paint);
}
void authored_hover_tests(bool external, bool incremental) {
    EmptyData data;
    AnimHost host;
    UiServices services;
    services.anim = &host;
    services.hostWidgetPresentation = external;
    services.hostWidgetAnimationState = external;
    Vars input;
    services.controlProperties = [&](std::string_view key) -> const Vars* {
        return key == "button" ? &input : nullptr;
    };
    Node button;
    button.name = button.path = "button";
    button.type = "button";
    button.ns = "test";
    button.props.Set("default_control", json::Value("rest"));
    button.props.Set("hover_control", json::Value("hot"));
    const auto add = [](Node& parent, const char* name, const char* type) -> Node& {
        auto n = std::make_unique<Node>();
        n->name = name; n->path = parent.path + "/" + name; n->type = type; n->ns = "test";
        n->props.Set("size", json::Value(json::Value::Array{json::Value(100),json::Value(40)}));
        auto& ref = *n; parent.children.push_back(std::move(n)); return ref;
    };
    add(button,"rest","image");
    auto& hot = add(button,"hot","panel");
    auto& border = add(hot,"border","image");
    // Equivalent timings and endpoints to the supplied resource pack (no assets needed).
    json::Value tracks;
    std::string error;
    assert(json::Value::Parse(R"([{"anim_type":"alpha","duration":0.45,"easing":"out_cubic","from":0,"to":1},{"anim_type":"offset","duration":0.45,"easing":"out_cubic","from":[-2,-2],"to":[0,0]}])", tracks, error));
    border.props.Set("anims", std::move(tracks));
    EvaluationCache cache;
    std::unique_ptr<LNode> owned;
    auto tick = [&](double t, bool hovered) -> const LNode& {
        host.now = t;
        input["#hovered"] = json::Value(hovered);
        const LNode* result = nullptr;
        for (int pass=0; pass<8; ++pass) {
            if (incremental) result = EvaluateTree(button,data,services,cache,200,100);
            else { owned = EvaluateTree(button,data,services,200,100); result = owned.get(); }
            assert(result);
            if (!host.replayNeeded) break;
        }
        assert(!host.replayNeeded);
        return *result;
    };
    const auto sample = [&](double t,bool hovered,float alpha) {
        const auto& tree=tick(t,hovered);
        assert(tree.kids[1]->paint == hovered);
        if (hovered) {
            const auto& node=*tree.kids[1]->kids[0];
            assert(near(node.alpha,alpha));
            const auto* offset=node.Get("offset");
            assert(offset && offset->IsArray());
            assert(near(float(offset->ArrayOrEmpty()[0].NumberOr()), -2*(1-alpha)));
        }
    };
    sample(0,false,0); assert(host.recs.empty());
    sample(10,false,0); assert(host.recs.empty()); // no hidden playback
    sample(11,true,0); assert(host.animating);
    sample(11.225,true,.875f);
    sample(11.451,true,1); assert(!host.animating);
    sample(12,false,0); assert(host.recs.empty());
    sample(20,true,0); // re-enter starts at authored from value
    sample(20.225,true,.875f);
    sample(20.3,false,0); assert(host.recs.empty());
    sample(20.31,true,0); // rapid re-entry
}
// Server forms put every button below a factory whose output is attached beside it, and grids can
// create their items while measuring. Their hover artwork must be tracked like authored buttons.
void generated_hover_test(bool grid) {
    struct Data final : UiData {
        bool Global(const std::string&, json::Value&) const override { return false; }
        std::vector<FactoryItem> Factory(const std::string& name) const override {
            return name == "rows" ? std::vector<FactoryItem>{{.id = "row"}} : std::vector<FactoryItem>{};
        }
    } data;
    AnimHost host;
    UiServices services;
    services.anim = &host;
    services.hostWidgetPresentation = services.hostWidgetAnimationState = true;
    Vars input;
    input["#hovered"] = json::Value(true);
    std::string hovered;
    services.controlProperties = [&](std::string_view key) -> const Vars* {
        return !hovered.empty() && key == hovered ? &input : nullptr;
    };
    const auto make = [](const char* name, const char* type, const char* source) {
        auto n = std::make_shared<Node>();
        n->name = n->path = name;
        n->type = type;
        n->ns = "test";
        std::string error;
        assert(json::Value::Parse(source, n->props, error));
        return n;
    };
    auto button = make("button", "button",
                       R"({"size":[100,40],"default_control":"rest","hover_control":"hot"})");
    const auto artwork = [&](const char* name, const char* source) {
        auto n = std::make_unique<Node>(std::move(*make(name, "image", source)));
        n->path = std::string("button/") + name;
        button->children.push_back(std::move(n));
    };
    artwork("rest", R"({"size":[100,40]})");
    artwork("hot", R"({"size":[100,40],"anims":[{"anim_type":"alpha","duration":0.5,"from":0,"to":1}]})");
    Node root;
    root.name = root.path = "screen";
    root.type = "panel";
    root.ns = "test";
    auto rows = grid ? make("rows", "grid", R"({"size":[200,40],"grid_fill_direction":"horizontal"})")
                     : make("rows", "factory", R"({"control_ids":{"row":"@test.button"}})");
    if (grid)
        rows->gridTemplate = std::make_unique<Node>(std::move(*button));
    else
        rows->factoryControls.push_back({"row", button, nullptr});
    root.children.push_back(std::make_unique<Node>(std::move(*rows)));
    EvaluationCache cache;
    const auto tick = [&](double t) -> const LNode& {
        host.now = t;
        const LNode* tree = nullptr;
        for (int pass = 0; pass < 8; ++pass) {
            tree = EvaluateTree(root, data, services, cache, 200, 100);
            assert(tree);
            if (!host.replayNeeded)
                break;
        }
        assert(!host.replayNeeded && tree->hasArtworkAnimation);
        const LNode& row = *(grid ? tree->kids.at(0)->kids : tree->kids).back();
        assert(row.type == "button" && row.hasArtworkAnimation);
        return row;
    };
    const auto& idle = tick(0);
    assert(idle.kids[0]->paint && !idle.kids[1]->paint && host.recs.empty());
    hovered = idle.instanceKey;
    assert(near(tick(1).kids[1]->alpha, 0));
    const auto& hot = tick(1.25);
    assert(!hot.kids[0]->paint && hot.kids[1]->paint && near(hot.kids[1]->alpha, .5f));
    hovered.clear();
    assert(tick(2).kids[0]->paint && host.recs.empty());
}
void inherited_bag_tests(bool incremental) {
    struct Host final : UiData {
        int amount = 7;
        bool Global(const std::string& key, json::Value& v) const override {
            if (key != "#amount") return false;
            v = json::Value(amount); return true;
        }
    } data;
    UiServices services;
    Node root; root.name = root.path = "root"; root.ns = "test"; root.type = "panel";
    const auto props = [](Node& n, const char* source) {
        std::string error;
        assert(json::Value::Parse(source, n.props, error));
    };
    props(root, R"({"property_bag":{"#private":"only root"},"property_bag_for_children":{"#amount":"#amount","#shared":7,"#object":{"x":2}}})");
    const auto add = [](Node& n, const char* name) -> Node& {
        auto child = std::make_unique<Node>();
        child->name = name; child->path = n.path + "/" + name; child->ns = "test"; child->type = "panel";
        auto& ref = *child; n.children.push_back(std::move(child)); return ref;
    };
    auto& branch = add(root, "branch");
    props(branch, R"({"property_bag":{"#shared":9,"#amount":null},"property_bag_for_children":{"#branch":true,"#shared":null}})");
    auto& leaf = add(branch, "leaf"); leaf.type = "label";
    props(leaf, R"({"text":"#amount","localize":false})");
    auto& sibling = add(root, "sibling");
    props(sibling, R"({"property_bag":{"#amount":42}})");
    EvaluationCache cache;
    std::unique_ptr<LNode> owned;
    auto evaluate = [&]() -> const LNode& {
        if (incremental) return *EvaluateTree(root,data,services,cache,200,100);
        owned = EvaluateTree(root,data,services,200,100); return *owned;
    };
    for (int amount : {7, 7, 18, 18}) {
        data.amount = amount;
        const auto& tree = evaluate();
        const auto& b = *tree.kids[0]; const auto& l = *b.kids[0]; const auto& sib = *tree.kids[1];
        assert(b.bag.Find("#amount")->StringOrEmpty() == "#amount");
        assert(b.bag.Find("#shared")->IntegerOr() == 9);
        assert(l.bag.Find("#shared")->IntegerOr() == 7);
        assert(l.bag.Find("#branch")->BoolOr());
        assert(l.bag.Find("#object")->Find("x")->IntegerOr() == 2);
        assert(!l.bag.Find("#private"));
        assert(sib.bag.Find("#amount")->IntegerOr() == 42);
        assert(!sib.bag.Find("#branch"));
        assert(l.text == "#amount");
    }
}

void layout_tests() {
    EmptyData data;
    UiServices services;
    services.textWidth = [](const std::string& s,float scale,FontKind) {return s.size()*6.f*scale;};
    services.lineHeight = [](float scale,FontKind) {return 9.f*scale;};
    Evaluator evaluator(data,services);
    LNode root;
    root.type = "panel";
    auto& label = child(root,"label","label");
    label.text = "alpha beta gamma";
    label.p.Set("size",json::Value(json::Value::Array{json::Value(120),json::Value("default")}));
    label.p.Set("max_size",json::Value(json::Value::Array{json::Value(36),json::Value(0)}));
    label.p.Set("anchor_from",json::Value("top_left"));
    label.p.Set("anchor_to",json::Value("top_left"));
    label.p.Set("offset",json::Value(json::Value::Array{json::Value(7),json::Value(11)}));
    label.bag.Set("#offset",json::Value(json::Value::Array{json::Value(7),json::Value(11)})); // Already projected into p by ResolveProps.
    evaluator.Measure(root,200,100,kUnknown,kUnknown,kUnknown,kUnknown,true);
    evaluator.Place(root,0,0);
    assert(near(label.ax,7) && near(label.ay,11));
    assert(near(label.w,36) && near(label.h,28) && label.lines.size()==3); // game: 8 + 2 x 10
    assert(label.lines[0]=="alpha" && label.lines[1]=="beta" && label.lines[2]=="gamma");
    label.p.Set("use_anchored_offset",json::Value(true));
    label.bag.Set("#anchored_offset_value_x",json::Value(3));
    label.bag.Set("#anchored_offset_value_y",json::Value(-2));
    evaluator.Place(root,0,0);
    assert(near(label.ax,7) && near(label.ay,11));
    label.anchoredOffset = AnimHost::AnchoredOffset{{.05f,.09f}};
    evaluator.Place(root,0,0);
    assert(near(label.ax,10) && near(label.ay,9));
    label.p.Set("size",json::Value(json::Value::Array{json::Value(120),json::Value("default")}));
    label.p.Set("max_size",json::Value(json::Value::Array{json::Value(120),json::Value(0)}));
    root.measured = label.measured = false;
    evaluator.Measure(root,200,100,kUnknown,kUnknown,kUnknown,kUnknown,true);
    evaluator.Place(root,0,0);
    assert(label.lines.size()==1 && near(label.h,8)); // game: the 8-unit first-line box
    label.p.Set("line_padding", json::Value(true));
    root.measured = label.measured = false;
    evaluator.Measure(root, 200, 100, kUnknown, kUnknown, kUnknown, kUnknown, true);
    assert(near(label.h, 9));
    label.p.Set("font_scale_factor", json::Value(false));
    root.measured = label.measured = false;
    evaluator.Measure(root, 200, 100, kUnknown, kUnknown, kUnknown, kUnknown, true);
    assert(near(label.h, 0));
}

// A kept tree shows the same content as a new one when its screen is opened again with other data.
void reopened_screen_test() {
    struct Loot final : UiData {
        std::string name;
        bool known = true, shown = true;
        bool Global(const std::string& binding, json::Value& out) const override {
            if (binding == "#shown") {
                out = json::Value(shown);
                return true;
            }
            if (binding != "#name" || !known)
                return false;
            out = json::Value(name);
            return true;
        }
    };
    Node root;
    root.name = root.path = "screen";
    root.type = "panel";
    const auto conditions = {"none", "once", "visible", "visibility_changed", "always_when_visible"};
    for (const char* condition : conditions) {
        auto& label = *root.children.emplace_back(std::make_unique<Node>());
        label.name = label.path = condition;
        label.type = "label";
        label.props.Set("text", json::Value("#name"));
        auto shown = json::Value::MakeObject();
        shown.Set("binding_name", json::Value("#shown"));
        shown.Set("binding_name_override", json::Value("#visible"));
        label.bindings.push_back(std::move(shown));
        auto binding = json::Value::MakeObject();
        binding.Set("binding_name", json::Value("#name"));
        binding.Set("binding_condition", json::Value(condition));
        label.bindings.push_back(std::move(binding));
    }
    Vars state;
    UiServices services;
    services.textWidth = [](const std::string& s, float scale, FontKind) { return s.size() * 6.f * scale; };
    services.controlProperties = [&](std::string_view key) -> const Vars* {
        return state.empty() || key == "screen" ? nullptr : &state;
    };
    const auto texts = [](const LNode& tree) {
        std::vector<std::string> out;
        for (const auto& kid : tree.kids) {
            const auto* name = kid->bag.Find("#name");
            out.push_back(kid->text + (kid->visible ? "|shown|" : "|hidden|") + (name ? name->Dump() : "none"));
        }
        return out;
    };
    AnimHost kept;
    EvaluationCache cache;
    Loot loot;
    for (const char* name : {"Bread", "Sword", "", "Bow"}) {
        enum Visibility { Shown, Hidden, Blinking };
        struct Opening {
            bool known;
            Visibility visibility;
        };
        for (const auto [known, visibility] :
             {Opening{true, Shown}, {false, Shown}, {true, Shown}, {true, Blinking}, {false, Hidden},
              {true, Hidden}, {false, Blinking}, {true, Blinking}, {false, Hidden}}) {
            loot.name = name;
            loot.known = known;
            loot.shown = visibility == Shown;
            kept.Reopen();
            AnimHost anim;
            EvaluationCache reference;
            for (int frame = 0; frame < 5; ++frame) {
                // Rebuild every control once, so its conditional bindings use their records.
                state.clear();
                if (frame == 2)
                    state["#touched"] = json::Value(true);
                if (visibility == Blinking)
                    loot.shown = frame == 1 || frame == 3;
                kept.now = anim.now = frame;
                services.anim = &kept;
                const auto* again = EvaluateTree(root, loot, services, cache, 320, 200);
                services.anim = &anim;
                const auto* fresh = EvaluateTree(root, loot, services, reference, 320, 200);
                assert(again && fresh && texts(*again) == texts(*fresh));
            }
        }
    }
    services.anim = &kept;
    loot.known = loot.shown = true;
    for (int opening = 0; opening < 2; ++opening) {
        kept.Reopen();
        EvaluateTree(root, loot, services, cache, 320, 200);
    }
    assert(cache.reusedControls > 0); // the same content is not built again
}

// Controls that read another one by name are kept while a sibling moves, and still follow the
// control the name leads to.
void view_source_test() {
    struct Host final : UiData {
        std::unordered_map<std::string, json::Value> values;
        bool Global(const std::string& name, json::Value& out) const override {
            const auto it = values.find(name);
            if (it != values.end())
                out = it->second;
            return it != values.end();
        }
    } host;
    json::Value document;
    std::string error;
    const bool parsed = json::Value::Parse(R"({"namespace":"test",
        "screen":{"type":"panel","controls":[
            {"title":{"type":"panel","ignored":"#no_early","bindings":[{"binding_name":"#no_early"},
                {"binding_name":"#early","binding_name_override":"#t"}]}},
            {"header":{"type":"panel","ignored":"#no_header","bindings":[{"binding_name":"#no_header"}],"controls":[
                {"title":{"type":"panel","bindings":[{"binding_name":"#title","binding_name_override":"#t"}]}}]}},
            {"body":{"type":"panel","controls":[
                {"ticker":{"type":"panel","bindings":[{"binding_name":"#tick"}]}},
                {"first@test.row":{}},{"second@test.row":{}},{"third@test.row":{}}]}}]},
        "row":{"type":"panel","controls":[{"text":{"type":"panel","bindings":[
            {"binding_type":"view","source_control_name":"title","source_property_name":"#t",
                "target_property_name":"#shown"}]}}]}})",
                                           document, error);
    assert(parsed);
    const auto library = UiLibrary::WithDocument(nullptr, document);
    BuildReport report;
    const auto root = BuildTree(*library, "test.screen", {}, report);
    assert(root);
    EvaluationCache cache;
    UiServices services;
    services.cacheHostReads = true;
    const auto evaluate = [&](EvaluationCache& into) {
        std::vector<std::string> shown;
        const auto visit = [&](const auto& self, const LNode& n) -> void {
            if (n.id == "text")
                shown.push_back(n.bag.Find("#shown") ? n.bag.Find("#shown")->Dump() : "none");
            for (const auto& kid : n.kids)
                self(self, *kid);
        };
        const auto* tree = EvaluateTree(*root, host, services, into, 320, 200);
        assert(tree);
        visit(visit, *tree);
        return shown;
    };
    const auto show = [&](const char* expected) {
        const auto shown = evaluate(cache);
        EvaluationCache reference;
        assert(shown == evaluate(reference) && shown.size() == 3);
        for (const auto& text : shown)
            assert(text == json::Value(expected).Dump());
    };
    host.values = {{"#no_early", json::Value(true)}, {"#early", json::Value("early")},
                   {"#no_header", json::Value(false)}, {"#title", json::Value("title")}};
    show("title");
    for (int tick = 0; tick < 3; ++tick) {
        host.values["#tick"] = json::Value(tick);
        show("title");
        assert(cache.rebuiltControls <= 4 && cache.reusedControls >= 8); // the ticker and its ancestors
    }
    host.values["#title"] = json::Value("renamed");
    show("renamed");
    host.values["#no_early"] = json::Value(false);
    show("early");
    host.values["#no_early"] = json::Value(true);
    show("renamed");
    host.values["#no_early"] = json::Value(false);
    host.values["#no_header"] = json::Value(true);
    show("early");
    // The name leads nowhere: what a kept reader showed must not stay.
    host.values["#no_early"] = json::Value(true);
    host.values["#tick"] = json::Value(9);
    const auto lost = evaluate(cache);
    EvaluationCache reference;
    assert(lost == evaluate(reference) && lost == std::vector<std::string>(3, json::Value("").Dump()));
}
}
int main() {
    live_set_test();
    bound_absolute_size_test();
    view_source_test();
    reopened_screen_test();
    retained_label_test();
    repeated_siblings_test();
    retained_layout_test();
    retained_grid_test();
    for (bool animated : {false, true}) for (bool widgetAnimations : {false, true})
        partial_reuse_test(animated, widgetAnimations);
    retained_scroll_test();
    hover_tests();
    native_backup_font_test();
    for (bool external : {false,true}) for (bool incremental : {false,true}) authored_hover_tests(external,incremental);
    generated_hover_test(false);
    generated_hover_test(true);
    layout_tests();
    inherited_bag_tests(false);
    inherited_bag_tests(true);
    std::cout << "Widget selection, 450ms cubic authored playback/re-entry, host and cached evaluation, bound offsets and wrapping passed\n";
}
