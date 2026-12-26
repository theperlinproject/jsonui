#include <jsonui/jsonui.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace jsonui;

#define CHECK(condition)                                                                                     \
    do {                                                                                                     \
        if (!(condition)) {                                                                                  \
            std::cerr << "line " << __LINE__ << ": " #condition "\n";                                        \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (false)

namespace {
const control* seek(const frame& scene, std::string_view name) {
    const auto it = std::ranges::find(scene.controls, name, &control::id);
    return it == scene.controls.end() ? nullptr : &*it;
}

const control& find(const frame& scene, std::string_view name) {
    if (const auto* node = seek(scene, name))
        return *node;
    throw std::runtime_error("missing control: " + std::string(name));
}
}

int main() {
    context ctx;
    const extent view{320, 180};
    value pack;
    std::string error;
    CHECK(value::Parse(R"UI({
        "namespace":"shop",
        "window":{"type":"panel","$fits_content|default":false,"$frame_size|default":["100%","100%"],
            "size":"$frame_size","variables":[{"requires":"$fits_content","$frame_size":[200,"100%c + 8px"]}],
            "controls":[{"content@$content":{}}]},
        "column":{"type":"stack_panel","size":["100%","100%c"],
            "controls":[{"heading":{"type":"panel","size":["100%",20]}},{"cards":{"type":"panel","size":["50%","100%x"]}}]},
        "fitted@shop.window":{"$fits_content":true,"$content":"shop.column"},
        "full@shop.window":{"$content":"shop.column"},
        "own_rule@shop.window":{"$fits_content":true,"$content":"shop.column","variables":[]},
        "page":{"type":"panel","controls":[{"box@$box":{}}]},
        "fitted_page@shop.page":{"$box":"shop.fitted"},
        "full_page@shop.page":{"$box":"shop.full"},
        "own_rule_page@shop.page":{"$box":"shop.own_rule"},

        "notice":{"type":"panel","$kind|default":"","$marker":"('%' + $kind + '%')",
            "controls":[{"mark":{"type":"label","text":"$marker","localize":false}}]},
        "news@shop.notice":{"$kind":"news"},
        "cell":{"type":"label","text":"#label","localize":false,"collection_index":"$at",
            "bindings":[{"binding_type":"collection","binding_collection_name":"goods","binding_name":"#label"}]},
        "drawer":{"type":"stack_panel","collection_name":"goods","bindings":[
            {"binding_name":"#open","binding_name_override":"#visible"}],"controls":[
            {"first@shop.kit":{"collection_index":0}},{"second@shop.kit":{"collection_index":1}}]},
        "kit":{"type":"label","text":"#item","localize":false,"bindings":[
            {"binding_type":"collection","binding_collection_name":"goods","binding_name":"#label",
                "binding_condition":"always_when_visible"},
            {"binding_type":"view","source_property_name":"('@' + #label)","target_property_name":"#item"},
            {"binding_type":"view","source_property_name":"(not (#item = '@'))","target_property_name":"#visible"}]},
        "channel":{"type":"panel","controls":[
            {"kept":{"type":"panel","size":[0,0],"bindings":[{"binding_name":"#title"},
                {"binding_name":"#title","binding_name_override":"#last","binding_condition":"always_when_visible"},
                {"binding_type":"view","target_property_name":"#visible","source_property_name":
                    "(not (#title = #last) and not ((#title - 'timer;') = #title))"}]}},
            {"timer":{"type":"label","text":"#text","localize":false,"bindings":[{"binding_type":"view",
                "source_control_name":"kept","source_property_name":"('@' + #last)",
                "target_property_name":"#text"}]}}]},
        "row":{"type":"panel","$row_name":"('row' + $at)","collection_name":"goods",
            "controls":[{"$row_name@shop.cell":{}},{"marker":{"type":"panel","size":[4,4],
                "bindings":[{"binding_type":"view","source_control_name":"$row_name",
                    "source_property_name":"(not (#label = ''))","target_property_name":"#visible"}]}}]},
        "rows":{"type":"stack_panel","$first|default":1,"controls":[
            {"a@shop.row":{"$at":"($first + 0)"}},{"b@shop.row":{"$at":"($first + 1)"}}]},

        "feed":{"type":"stack_panel","size":[100,100],"factory":{"name":"lines","max_children_size":2,
            "control_ids":{"line":"@shop.feed_line"}}},
        "feed_line":{"type":"label","text":"$line","localize":false},
        "toast_page":{"type":"panel","controls":[{"toast@shop.toast":{}}]},
        "toast":{"type":"stack_panel","size":[100,"100%c"],"controls":[
            {"gap":{"type":"panel","size":[0,-5]}},{"first":{"type":"panel","size":[100,10]}},
            {"second":{"type":"panel","size":[100,8]}}]},
        "timeline":{"type":"stack_panel","orientation":"horizontal","size":[100,"100%cm"],"controls":[
            {"left":{"type":"panel","size":["fill",60]}},
            {"line":{"type":"panel","size":[4,"100%sm"],"controls":[{"bar":{"type":"image","size":["100%","100% - 2px"]}}]}},
            {"right":{"type":"panel","size":["fill",40]}}]},

        "latest":{"type":"stack_panel","collection_name":"goods","property_bag":{"#collection_length":3},
            "factory":{"name":"latest","max_children_size":2,"control_name":"shop.latest_item"}},
        "latest_item":{"type":"label","text":"#label","localize":false,
            "bindings":[{"binding_type":"collection","binding_collection_name":"goods","binding_name":"#label"}]},

        "search":{"type":"panel","controls":[
            {"box":{"type":"edit_box","text_control":"typed","controls":[{"typed":{"type":"label","text":"#query",
                "property_bag":{"#property_field":"#query"}}}]}},
            {"hint":{"type":"label","text":"Search","localize":false,"bindings":[{"binding_type":"view",
                "source_control_name":"typed","source_property_name":"(#query = '')","target_property_name":"#visible"}]}}]},

        "badge":{"type":"button","size":[20,20],"default_control":"default","hover_control":"hover","pressed_control":"hover",
            "controls":[{"artwork":{"type":"image"}},{"hover":{"type":"image"}}]}
    })UI",
                       pack, error));
    const auto layout = [&](std::string_view reference) {
        return ctx.create_document(pack, reference).layout(view);
    };

    // A template's conditional variables see what the control that uses it declares.
    const auto fitted = layout("shop.fitted_page");
    CHECK(find(fitted, "box").bounds.width == 200 && find(fitted, "box").bounds.height == 128);
    CHECK(find(fitted, "cards").bounds.height == 100);
    CHECK(find(layout("shop.full_page"), "box").bounds.height == 180);
    CHECK(find(layout("shop.own_rule_page"), "box").bounds.height == 180);

    auto rows = ctx.create_document(pack, "shop.rows");
    rows.set_collection("goods", {{{"#label", value("zero")}}, {{"#label", value("one")}}, {{"#label", value("")}}});
    const auto& listed = rows.layout(view);
    CHECK(find(listed, "row1").text == "one");
    CHECK(std::ranges::count(listed.controls, "marker", &control::id) == 1);

    // A slot reads its text only while it shows, and shows only when it has a text.
    auto drawer = ctx.create_document(pack, "shop.drawer");
    drawer.set("#open", value(false));
    drawer.set_collection("goods", {{{"#label", value("sword")}}, {{"#label", value("")}}});
    CHECK(!seek(drawer.layout(view), "first"));
    drawer.set("#open", value(true));
    for (int i = 0; i < 2; ++i) {
        CHECK(find(drawer.layout(view), "first").text == "@sword");
        CHECK(!seek(drawer.layout(view), "second"));
    }
    drawer.set_collection("goods", {{{"#label", value("bow")}}, {{"#label", value("arrow")}}});
    CHECK(find(drawer.layout(view), "first").text == "@bow");
    CHECK(find(drawer.layout(view), "second").text == "@arrow");

    // A control that also compares a value it always reads stays closed until that value fits.
    auto channel = ctx.create_document(pack, "shop.channel");
    const auto timer = [&](const char* title) {
        channel.set("#title", value(title));
        return find(channel.layout(view), "timer").text;
    };
    CHECK(timer("Welcome").empty());
    CHECK(timer("timer;5") == "@timer;5");
    CHECK(timer("Fight!") == "@timer;5");

    // A full factory drops its oldest rows.
    auto latest = ctx.create_document(pack, "shop.latest");
    latest.set_collection("goods", {{{"#label", value("zero")}}, {{"#label", value("one")}}, {{"#label", value("two")}}});
    std::vector<std::string> kept;
    for (const auto& node : latest.layout(view).controls)
        if (node.type == "label")
            kept.push_back(node.text);
    CHECK(kept == std::vector<std::string>({"one", "two"}));

    auto feed = ctx.create_document(pack, "shop.feed");
    std::vector<factory_item> lines;
    for (const auto* text : {"old", "newer", "newest"}) {
        factory_item line;
        line.id = "line";
        line.vars["$line"] = value(text);
        lines.push_back(std::move(line));
    }
    feed.set_factory("lines", std::move(lines));
    kept.clear();
    for (const auto& node : feed.layout(view).controls)
        if (node.type == "label")
            kept.push_back(node.text);
    CHECK(kept == std::vector<std::string>({"newer", "newest"}));

    // Filling children are siblings too.
    const auto timeline = layout("shop.timeline");
    CHECK(find(timeline, "line").bounds.height == 60 && find(timeline, "bar").bounds.height == 58);

    CHECK(find(layout("shop.news"), "mark").text == "%news%");

    const auto toast = layout("shop.toast_page");
    CHECK(find(toast, "toast").bounds.height == 13);
    CHECK(find(toast, "second").bounds.y == find(toast, "toast").bounds.y + 5);

    CHECK(seek(layout("shop.search"), "hint"));

    const auto badge = layout("shop.badge");
    CHECK(seek(badge, "artwork"));
    CHECK(std::ranges::none_of(badge.draws, [&](const draw_command& command) {
        return badge.controls[command.control_index].id == "hover";
    }));
    std::cout << "Pack templates passed\n";
}
