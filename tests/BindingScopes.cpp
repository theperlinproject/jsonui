#include <jsonui/jsonui.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unordered_set>

using namespace jsonui;
namespace fs = std::filesystem;

#define CHECK(condition)                                                                                     \
    do {                                                                                                     \
        if (!(condition)) {                                                                                  \
            std::cerr << "line " << __LINE__ << ": " #condition "\n";                                        \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (false)

namespace {
const control& find(const frame& scene, std::string_view name, int index = -2) {
    const auto it = std::ranges::find_if(scene.controls, [&](const auto& node) {
        return node.id == name && (index == -2 || node.index == index);
    });
    if (it == scene.controls.end())
        throw std::runtime_error("missing control: " + std::string(name));
    return *it;
}

double number(const control& node, std::string_view key) {
    const auto* property = node.property_bag.Find(key);
    return property ? property->NumberOr(-9999) : -9999;
}

std::vector<std::string> paths(const frame& scene, std::string_view name) {
    std::vector<std::string> result;
    for (const auto& node : scene.controls)
        if (node.id == name)
            result.push_back(node.path);
    return result;
}
}

int main() {
    context ctx;
    const extent view{320, 180};
    std::string gridError;
    const auto item = [](std::string id, std::string identity) {
        factory_item result;
        result.id = std::move(id);
        result.identity = std::move(identity);
        return result;
    };
    value bindingScopeDocument;
    CHECK(value::Parse(R"JSON({
        "namespace":"dispatch_board",
        "reader":{"type":"panel","$source|default":"producer","$sibling|default":false,
            "$ancestor|default":false,"bindings":[
                {"binding_type":"view","source_control_name":"$source","source_property_name":"#slot",
                    "target_property_name":"#received","resolve_sibling_scope":"$sibling",
                    "resolve_ancestor_scope":"$ancestor"}
            ]},
        "page":{"type":"screen","property_bag":{"#slot":99},"$hidePrimary|default":false,"controls":[
            {"panel":{"type":"panel","controls":[
                {"near":{"type":"panel","controls":[{"producer":{"type":"panel","property_bag":{"#slot":22}}}]}},
                {"later":{"type":"panel","controls":[{"producer":{"type":"panel","property_bag":{"#slot":33}}}]}},
                {"default@dispatch_board.reader":{}},
                {"sibling@dispatch_board.reader":{"$sibling":true}},
                {"parent@dispatch_board.reader":{"$source":"page","$ancestor":true}},
                {"contradictory@dispatch_board.reader":{"$source":"page","$ancestor":true,"$sibling":true}},
                {"computed@dispatch_board.reader":{"$source":"('pro' + 'ducer')","$sibling":"(1 = 0)"}},
                {"implicit_self":{"type":"panel","property_bag":{"#slot":13},"bindings":[
                    {"binding_type":"view","source_property_name":"#slot","target_property_name":"#received",
                        "resolve_sibling_scope":true}
                ]}},
                {"deep":{"type":"panel","controls":[{"nest":{"type":"panel","controls":[
                    {"level":{"type":"panel","property_bag":{"#slot":50}}}
                ]}}]}},
                {"shallow":{"type":"panel","controls":[{"level":{"type":"panel","property_bag":{"#slot":60}}}]}},
                {"depth@dispatch_board.reader":{"$source":"level","$sibling":true}},
                {"page":{"type":"panel","property_bag":{"#slot":111}}}
            ]}},
            {"producer":{"type":"panel","ignored":"$hidePrimary","property_bag":{"#slot":10}}},
            {"producer":{"type":"panel","property_bag":{"#slot":11}}}
        ]},
        "message":{"type":"panel","property_bag":{"#slot":55}},
        "messages":{"type":"screen","controls":[
            {"spawn":{"type":"factory","insert_location":"front","control_name":"dispatch_board.message"}},
            {"receive@dispatch_board.reader":{"$source":"message","$sibling":true}}
        ]}
    })JSON",
                       bindingScopeDocument, gridError));
    auto dispatchBoard = ctx.create_document(bindingScopeDocument, "dispatch_board.page");
    const auto& bindingBoard = dispatchBoard.layout(view);
    CHECK(number(find(bindingBoard, "default"), "#received") == 10);
    CHECK(number(find(bindingBoard, "sibling"), "#received") == 22);
    CHECK(number(find(bindingBoard, "parent"), "#received") == 99);
    CHECK(number(find(bindingBoard, "contradictory"), "#received") == 111);
    CHECK(number(find(bindingBoard, "computed"), "#received") == 10);
    CHECK(number(find(bindingBoard, "implicit_self"), "#received") == 13);
    CHECK(number(find(bindingBoard, "depth"), "#received") == 60);
    dispatchBoard.set_variable("$hidePrimary", value(true));
    CHECK(number(find(dispatchBoard.layout(view), "default"), "#received") == 11);
    auto messages = ctx.create_document(bindingScopeDocument, "dispatch_board.messages");
    messages.set_factory("spawn", {item("created", "first")});
    CHECK(number(find(messages.layout(view), "receive"), "#received") == 55);

    value conditionsDocument;
    CHECK(value::Parse(R"({
        "namespace":"timetable",
        "page":{"type":"screen","controls":[
            {"source":{"type":"panel","bindings":[
                {"binding_name":"#feed","binding_name_override":"#reading"}
            ]}},
            {"reader":{"type":"panel","visible":"#show","property_bag":{"#captured":-1,"#edge":-2},"bindings":[
                {"binding_type":"view","source_control_name":"source","source_property_name":"#reading",
                    "target_property_name":"#subscription","binding_condition":"once"},
                {"binding_name":"#late","binding_name_override":"#captured","binding_condition":"once"},
                {"binding_name":"#feed","binding_name_override":"#edge","binding_condition":"visibility_changed"}
            ]}},
            {"mirror":{"type":"panel","bindings":[
                {"binding_type":"view","source_control_name":"reader","source_property_name":"#subscription",
                    "target_property_name":"#reading","binding_condition":"always_when_visible"},
                {"binding_type":"view","source_control_name":"reader","source_property_name":"#captured",
                    "target_property_name":"#captured"},
                {"binding_type":"view","source_control_name":"reader","source_property_name":"#edge",
                    "target_property_name":"#edge"}
            ]}},
            {"row":{"type":"panel","collection_name":"arrivals","property_bag":{"#capture":-3},"bindings":[
                {"binding_type":"collection","binding_collection_name":"arrivals","binding_name":"#delay",
                    "binding_name_override":"#capture","binding_condition":"once"}
            ]}},
            {"late_caption":{"type":"label","text":"#late","bindings":[
                {"binding_name":"#late","binding_condition":"once"}
            ]}}
        ]}
    })",
                       conditionsDocument, gridError));
    auto timetable = ctx.create_document(conditionsDocument, "timetable.page");
    const auto mirror = [&](const char* name) {
        return number(find(timetable.layout(view), "mirror"), name);
    };
    timetable.set("#feed", value(10));
    CHECK(mirror("#reading") == 10 && mirror("#captured") == -1 && mirror("#edge") == -2);
    CHECK(paths(timetable.layout(view), "reader").empty());
    timetable.set("#late", value(100));
    timetable.set("#feed", value(20));
    timetable.set("#show", value(true));
    CHECK(mirror("#reading") == 20 && mirror("#captured") == -1 && mirror("#edge") == 20);
    CHECK(find(timetable.layout(view), "late_caption").text.empty());
    timetable.set("#feed", value(30));
    CHECK(mirror("#reading") == 30 && mirror("#edge") == 20);
    timetable.set("#show", value(false));
    timetable.set("#feed", value(40));
    CHECK(mirror("#reading") == 40 && mirror("#edge") == 40);
    timetable.set("#feed", value(50));
    CHECK(mirror("#reading") == 50 && mirror("#edge") == 40);

    timetable.set_collection_rows("arrivals", {{"first", {}}});
    CHECK(number(find(timetable.layout(view), "row"), "#capture") == -3);
    timetable.set_collection_rows("arrivals", {{"first", {{"#delay", value(7)}}}});
    CHECK(number(find(timetable.layout(view), "row"), "#capture") == -3);
    timetable.set_collection_rows("arrivals", {{"second", {{"#delay", value(11)}}}});
    CHECK(number(find(timetable.layout(view), "row"), "#capture") == 11);

    value captionDocument;
    CHECK(value::Parse(R"JSON({
        "namespace":"caption",
        "screen":{"type":"screen","controls":[
            {"row":{"type":"label","collection_name":"rows","text":"#text",
                "property_bag":{"#counter":0},"bindings":[
                {"binding_type":"collection","binding_collection_name":"rows","binding_name":"#raw",
                    "binding_condition":"always_when_visible"},
                {"binding_type":"view","source_property_name":"(#raw - '|')","target_property_name":"#caption"},
                {"binding_type":"view","source_property_name":"#caption","target_property_name":"#text"},
                {"binding_type":"view","source_property_name":"(#counter + 1)","target_property_name":"#counter"},
                {"binding_name":"#shown","binding_name_override":"#visible"}
            ]}}
        ]}
    })JSON", captionDocument, gridError));
    auto caption = ctx.create_document(captionDocument, "caption.screen");
    caption.set("#shown", value(false));
    caption.set_collection_rows("rows", {{"first", {{"#raw", value("|Open pack|")}}}});
    CHECK(paths(caption.layout(view), "row").empty());
    caption.set("#shown", value(true));
    CHECK(find(caption.layout(view), "row").text == "Open pack");
    CHECK(number(find(caption.layout(view), "row"), "#counter") == 1);
    caption.set_collection_rows("rows", {{"first", {{"#raw", value("|Close pack|")}}}});
    CHECK(find(caption.layout(view), "row").text == "Close pack");
    caption.set("#shown", value(false));
    CHECK(paths(caption.layout(view), "row").empty());
    caption.set("#shown", value(true));
    CHECK(find(caption.layout(view), "row").text == "Close pack");

    // A search filter read from a control the screen does not have stays empty, so rows that
    // compare against it remain visible; once the search box exists, it filters them.
    value filterDocument;
    CHECK(value::Parse(R"JSON({
        "namespace":"catalogue",
        "row":{"type":"panel","size":[10,10],"bindings":[
            {"binding_name":"#row_text"},
            {"binding_type":"view","source_control_name":"display_text","source_property_name":"#item_name",
                "target_property_name":"#filter"},
            {"binding_type":"view",
                "source_property_name":"(not((#row_text - #filter) = #row_text) or (#filter = ''))",
                "target_property_name":"#visible"}
        ]},
        "plain":{"type":"screen","controls":[{"entry@catalogue.row":{}}]},
        "searchable":{"type":"screen","controls":[
            {"display_text":{"type":"panel","property_bag":{"#item_name":"Wings"}}},
            {"entry@catalogue.row":{}}
        ]}
    })JSON",
                       filterDocument, gridError));
    auto plain = ctx.create_document(filterDocument, "catalogue.plain");
    plain.set("#row_text", value(std::string("Tag")));
    CHECK(paths(plain.layout(view), "entry").size() == 1);
    auto searchable = ctx.create_document(filterDocument, "catalogue.searchable");
    searchable.set("#row_text", value(std::string("Tag")));
    CHECK(paths(searchable.layout(view), "entry").empty());
    searchable.set("#row_text", value(std::string("Wings")));
    CHECK(paths(searchable.layout(view), "entry").size() == 1);

    // The common toggle template puts a true state in its property bag. The toggle still starts from
    // toggle_default_state, and a control reading it sees that state.
    value switchDocument;
    CHECK(value::Parse(R"JSON({
        "namespace":"switchboard",
        "base":{"type":"toggle","$start|default":false,"toggle_default_state":"$start",
            "property_bag":{"#toggle_state":true}},
        "reader":{"type":"panel","size":[10,10],"bindings":[
            {"binding_type":"view","source_control_name":"$source","source_property_name":"#toggle_state",
                "target_property_name":"#visible"}
        ]},
        "page":{"type":"screen","controls":[
            {"off@switchboard.base":{}},
            {"on@switchboard.base":{"$start":true}},
            {"bound@switchboard.base":{"bindings":[{"binding_name":"#power","binding_name_override":"#toggle_state"}]}},
            {"off_reader@switchboard.reader":{"$source":"off"}},
            {"on_reader@switchboard.reader":{"$source":"on"}},
            {"bound_reader@switchboard.reader":{"$source":"bound"}}
        ]}
    })JSON",
                       switchDocument, gridError));
    auto switches = ctx.create_document(switchDocument, "switchboard.page");
    CHECK(paths(switches.layout(view), "off_reader").empty());
    CHECK(paths(switches.layout(view), "on_reader").size() == 1);
    CHECK(paths(switches.layout(view), "bound_reader").empty());
    switches.set("#power", value(true));
    CHECK(paths(switches.layout(view), "bound_reader").size() == 1);

    std::cout << "Binding scope and condition checks passed\n";
}
