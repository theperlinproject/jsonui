#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <jsonui/detail/JsonUi.hpp>
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            std::cerr << "line " << __LINE__ << ": " #x "\n";                                                \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (false)
namespace fs = std::filesystem;

int main() {
    {
        // Packs end some files with a second value, which the game never reads.
        jsonui::json::Value value;
        std::string error;
        CHECK(jsonui::json::Value::ParseFirst("// pack\n{\"a\":1}{}", value, error) && value.Find("a"));
        CHECK(!jsonui::json::Value::Parse("{\"a\":1}{}", value, error));
        CHECK(!jsonui::json::Value::ParseFirst("{\"a\":", value, error));

        const auto number = [&](const char* text) {
            return jsonui::json::Value::Parse(text, value, error) ? value.NumberOr(-1) : -1;
        };
        CHECK(number("0.1") == 0.1 && number("+1234.56789") == 1234.56789 && number(".5") == .5);
        CHECK(number("0.30000000000000004") == 0.30000000000000004 && number("2.5e-3") == 2.5e-3);
        CHECK(number("7.") == 7 && value.IsReal() && number("7") == 7 && value.IsInteger());
        CHECK(number("-0.0") == 0 && std::signbit(value.NumberOr()) && number("+-5") == -5);
        CHECK(!jsonui::json::Value::Parse("1.2.3", value, error) && error == "bad number at line 1 column 6");
        CHECK(!jsonui::json::Value::Parse("-", value, error) && !jsonui::json::Value::Parse(".", value, error));
        CHECK(jsonui::json::Value::Parse(R"(["","a long text \"quoted\" twice \u00e9",[],{}])", value, error));
        CHECK(value.ArrayOrEmpty()[1].StringOrEmpty() == "a long text \"quoted\" twice \xc3\xa9");
        CHECK(value.Dump() == "[\"\",\"a long text \\\"quoted\\\" twice \xc3\xa9\",[],{}]");
    }
    auto dir =
        fs::temp_directory_path() /
        ("jsonui-merge-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    struct cleanup {
        fs::path p;

        ~cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } guard{dir};

    fs::create_directories(dir / "base");
    fs::create_directories(dir / "overlay");
    std::ofstream(dir / "base/ui.json")
        << R"({"namespace":"demo","panel":{"type":"panel","controls":[{"one":{}},{"two":{}},{"three":{}}],"button_mappings":[{"from_button_id":"button.slot0"},{"from_button_id":"button.slot1"}]}})";
    std::ofstream(dir / "overlay/ui.json") << R"({"panel":{"modifications":[
        {"array_name":"controls","operation":"swap","where":{"control_name":"one"},"target":{"control_name":"three"}},
        {"array_name":"controls","operation":"move_before","control_name":"two","target_control":"three","target":{"control_name":"one"}},
        {"array_name":"controls","operation":"insert_after","control_name":"one","value":[{"four":{}}]},
        {"operation":"move_front","control_name":"four"},
        {"operation":"move_front","control_name":"one"},
        {"array_name":"controls","operation":"replace","where":{"control_name":"three"},"value":{"five":{}}},
        {"array_name":"button_mappings","operation":"remove","where":{"from_button_id":"button.slot0"}}
    ]}})";
    jsonui::engine::UiLibrary lib;
    lib.SetRoots({(dir / "overlay").string(), (dir / "base").string()});
    CHECK(lib.Scan());
    auto* def = lib.Find("demo", "panel");
    CHECK(def);
    auto* controls = def->json->Find("controls");
    CHECK(controls && controls->ArrayOrEmpty().size() == 4);
    CHECK(controls->ArrayOrEmpty()[0].ObjectOrEmpty()[0].first == "one");
    CHECK(controls->ArrayOrEmpty()[1].ObjectOrEmpty()[0].first == "two");
    CHECK(controls->ArrayOrEmpty()[2].ObjectOrEmpty()[0].first == "five");
    CHECK(controls->ArrayOrEmpty()[3].ObjectOrEmpty()[0].first == "four");
    auto* buttons = def->json->Find("button_mappings");
    CHECK(buttons && buttons->ArrayOrEmpty().size() == 1);
    CHECK(buttons->ArrayOrEmpty()[0].Find("from_button_id")->StringOrEmpty() == "button.slot1");

    {
        jsonui::engine::UiLibrary other;
        other.SetRoots({(dir / "base").string()});
        CHECK(other.Scan());
        const auto* original = other.Find("demo", "panel");
        CHECK(original && original->json->Find("controls")->ArrayOrEmpty().size() == 3);
        jsonui::engine::UiLibrary same;
        same.SetRoots({(dir / "base").string()});
        CHECK(same.Scan() && same.Find("demo", "panel")->json == original->json);

        fs::create_directories(dir / "changed");
        std::ofstream(dir / "changed/ui.json") << R"({"namespace":"demo","panel":{"type":"label"}})";
        same.SetRoots({(dir / "changed").string()});
        CHECK(same.Scan() && same.Find("demo", "panel")->json->Find("type")->StringOrEmpty() == "label");
        CHECK(original->json->Find("type")->StringOrEmpty() == "panel");
    }

    std::ofstream(dir / "base/deep.json") << R"({
        "namespace":"fusion",
        "panel":{"type":"panel","alpha":0.8,"offset":[2,4],
                 "property_bag":{"#nested":{"left":"lower","right":"before","keep":12,"list":[1,2]},
                                 "#first":"preserved","exists":[1,2]},
                 "controls":[{"old":{}}],"button_mappings":[{"from_button_id":"button.old"}],
                 "probe_values":[4,4.0,5,6],"repeated":[7,7,8]}
    })";
    std::ofstream(dir / "overlay/deep.json") << R"({
        "panel":{"alpha":null,"offset":[8],
                 "property_bag":{"#nested":{"right":"after","keep":null,"list":[9],"added":true},
                                 "#new":"added","exists":false},
                 "controls":[{"a":{}},{"b":{}},{"c":{}}],
                 "button_mappings":[{"from_button_id":"button.keep"},
                                    {"from_button_id":"button.remove","to_button_id":"button.match"}],
                 "modifications":[
                    {"operation":"move_after","control_name":"a","where":{"control_name":"b"},"target_control":"c"},
                    {"array_name":"controls","operation":"insert_front","value":[{"first":{}}]},
                    {"operation":"replace","control_name":"first","value":null},
                    {"array_name":"button_mappings","operation":"remove",
                     "where":{"from_button_id":"button.absent","to_button_id":"button.match"}},
                    {"array_name":"probe_values","operation":"remove","where":[4.0,6]},
                    {"array_name":"repeated","operation":"remove","where":[7]},
                    {"array_name":"repeated","operation":"remove","where":[7]}
                 ]}
    })";
    CHECK(lib.Scan());
    const auto* fused = lib.Find("fusion", "panel");
    CHECK(fused);
    CHECK(fused->json->Find("alpha")->NumberOr(0) == 0.8);
    CHECK(fused->json->Find("offset")->ArrayOrEmpty().size() == 1);
    CHECK(fused->json->Find("offset")->ArrayOrEmpty()[0].NumberOr(0) == 8);
    const auto* bag = fused->json->Find("property_bag");
    CHECK(bag && bag->Find("#first") && bag->Find("#new") && !bag->Find("exists")->BoolOr(true));
    const auto* nested = bag->Find("#nested");
    CHECK(nested && nested->Find("left")->StringOr("") == "lower");
    CHECK(nested->Find("right")->StringOr("") == "after" && nested->Find("keep")->NumberOr(0) == 12);
    CHECK(nested->Find("added")->BoolOr(false) && nested->Find("list")->ArrayOrEmpty().size() == 1);
    const auto* changedControls = fused->json->Find("controls");
    CHECK(changedControls && changedControls->ArrayOrEmpty().size() == 4);
    CHECK(changedControls->ArrayOrEmpty()[0].ObjectOrEmpty()[0].first == "first");
    CHECK(changedControls->ArrayOrEmpty()[1].ObjectOrEmpty()[0].first == "b");
    CHECK(changedControls->ArrayOrEmpty()[2].ObjectOrEmpty()[0].first == "c");
    CHECK(changedControls->ArrayOrEmpty()[3].ObjectOrEmpty()[0].first == "a");
    const auto* changedMappings = fused->json->Find("button_mappings");
    CHECK(changedMappings && changedMappings->ArrayOrEmpty().size() == 1);
    CHECK(changedMappings->ArrayOrEmpty()[0].Find("from_button_id")->StringOr("") == "button.keep");
    const auto* selectedValues = fused->json->Find("probe_values");
    CHECK(selectedValues && selectedValues->ArrayOrEmpty().size() == 3);
    CHECK(selectedValues->ArrayOrEmpty()[0].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 4 && selectedValues->ArrayOrEmpty()[1].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 5 &&
          selectedValues->ArrayOrEmpty()[2].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 6);
    const auto* repeated = fused->json->Find("repeated");
    CHECK(repeated && repeated->ArrayOrEmpty().size() == 2 && repeated->ArrayOrEmpty()[0].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 7 &&
          repeated->ArrayOrEmpty()[1].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 8);

    fs::create_directories(dir / "top");
    std::ofstream(dir / "base/tiles.json") << R"({
        "namespace":"tiles",
        "screen":{"type":"screen","controls":[
            {"atlas@atlas":{}},{"plain@plain":{}},{"patched@patched":{}},
            {"cycling@atlas":{"type":"image_cycler"}},
            {"panorama@atlas":{"type":"custom","renderer":"panorama_renderer"}}
        ]},
        "atlas":{"type":"image","texture":"textures/probe/base","uv":[12,16]},
        "plain":{"type":"image","texture":"textures/probe/base"},
        "patched":{"type":"image","texture":"textures/probe/base"}
    })";
    std::ofstream(dir / "overlay/tiles.json") << R"({
        "atlas":{"texture":"textures/probe/middle_atlas","uv_size":[3,4]},
        "plain":{"texture":"textures/probe/middle"},
        "patched":{"texture":"textures/probe/middle_atlas","uv":[0,0]}
    })";
    std::ofstream(dir / "top/tiles.json") << R"({
        "atlas":{"texture":"textures/probe/unqualified"},
        "plain":{"texture":"textures/probe/top"},
        "patched":{"texture":"$atlas","$atlas":"textures/probe/top_atlas","uv_size":[8,9]}
    })";
    jsonui::engine::UiLibrary tiles;
    tiles.SetRoots({(dir / "top").string(), (dir / "overlay").string(), (dir / "base").string()});
    CHECK(tiles.Scan());
    jsonui::engine::BuildReport tileReport;
    const auto tileScreen = jsonui::engine::BuildTree(tiles, "tiles.screen", {}, tileReport);
    CHECK(tileScreen && tileScreen->children.size() == 5);
    const auto& atlas = tileScreen->children[0]->props;
    CHECK(atlas.Find("texture")->StringOr("") == "textures/probe/middle_atlas");
    CHECK(atlas.Find("uv")->ArrayOrEmpty()[0].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 12 && atlas.Find("uv_size")->ArrayOrEmpty()[1].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 4);
    CHECK(tileScreen->children[1]->props.Find("texture")->StringOr("") == "textures/probe/top");
    const auto& patched = tileScreen->children[2]->props;
    CHECK(patched.Find("texture")->StringOr("") == "textures/probe/top_atlas");
    CHECK(patched.Find("uv")->ArrayOrEmpty()[0].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 0 && patched.Find("uv_size")->ArrayOrEmpty()[1].IntegerOr(std::numeric_limits<std::int64_t>::min()) == 9);
    CHECK(tileScreen->children[3]->props.Find("texture")->StringOr("") == "textures/probe/middle_atlas");
    CHECK(tileScreen->children[4]->props.Find("texture")->StringOr("") == "textures/probe/middle_atlas");

    for (const auto* pack : {"base", "overlay", "top"})
        fs::create_directories(dir / pack / "ui");
    std::ofstream(dir / "base/ui/_ui_defs.json") << R"({"ui_defs":["ui/nested.json","ui/earlier.json"]})";
    std::ofstream(dir / "base/ui/nested.json") << R"({
        "namespace":"nested",
        "template_caption":{"type":"label","text":"base"},
        "caption@template_caption":{},
        "template":{"type":"panel","controls":[{"child@caption":{}}]},
        "page":{"type":"screen","controls":[
            {"area":{"type":"panel","controls":[{"label@caption":{"property_bag":{"left":2,"right":3}}},
                                               {"kept":{"type":"panel"}}]}},
            {"area":{"type":"panel","controls":[{"label@caption":{"text":"second branch"}}]}},
            {"inherited@template":{}},
            {"replaced":{"type":"panel"}}
        ]}
    })";
    std::ofstream(dir / "base/ui/earlier.json")
        << R"({"namespace":"nested","different":{"type":"panel","controls":[{"child@caption":{}}]}})";
    std::ofstream(dir / "overlay/ui/nested.json") << R"({
        "page/area/label":{"text":"patched","property_bag":{"left":null,"middle":5}},
        "page/area":{"modifications":[
            {"operation":"insert_back","control_name":"extra","value":[{"extra@nested.caption":{}}]}
        ]},
        "page/replaced":{"alpha":0.1,"modifications":[
            {"array_name":"controls","operation":"insert_back","value":[{"discarded@caption":{}}]}
        ]},
        "page/inherited/child":{"text":"wrong runtime patch"},
        "page/area@something":{"alpha":0.2},
        "page/absent":{"type":"label","text":"wrong new child"},
        "different/child":{"text":"wrong resource path"},
        "new":{"type":"panel","controls":[{"child@caption":{}}]},
        "new/child":{"text":"wrong newly defined root"},
        "page":{"modifications":[
            {"operation":"replace","control_name":"replaced","value":{"replaced":{"type":"panel","alpha":0.9}}}
        ]},
        "caption":{"color":[1,0,0]}
    })";
    std::ofstream(dir / "top/ui/nested.json") << R"({
        "page/area/extra":{"text":"added in lower overlay"},
        "page/area/label":{"property_bag":{"right":9}}
    })";
    jsonui::engine::UiLibrary nestedPack;
    nestedPack.SetPackRoots({(dir / "top").string(), (dir / "overlay").string(), (dir / "base").string()});
    CHECK(nestedPack.Scan());
    const auto* nestedPage = nestedPack.Find("nested", "page");
    CHECK(nestedPage);
    const auto& pageChildren = nestedPage->json->Find("controls")->ArrayOrEmpty();
    CHECK(pageChildren.size() == 4);
    const auto& firstArea = *pageChildren[0].Find("area");
    CHECK(!firstArea.Find("alpha"));
    const auto& firstChildren = firstArea.Find("controls")->ArrayOrEmpty();
    CHECK(firstChildren.size() == 3);
    const auto& label = *firstChildren[0].Find("label@caption");
    CHECK(label.Find("text")->StringOr("") == "patched");
    const auto& labelBag = *label.Find("property_bag");
    CHECK(labelBag.Find("left")->IntegerOr(std::numeric_limits<std::int64_t>::min()) == 2 && labelBag.Find("right")->IntegerOr(std::numeric_limits<std::int64_t>::min()) == 9 &&
          labelBag.Find("middle")->IntegerOr(std::numeric_limits<std::int64_t>::min()) == 5);
    CHECK(firstChildren[2].Find("extra@nested.caption")->Find("text")->StringOr("") ==
          "added in lower overlay");
    const auto& otherArea = pageChildren[1].Find("area")->Find("controls")->ArrayOrEmpty()[0];
    CHECK(otherArea.Find("label@caption")->Find("text")->StringOr("") == "second branch");
    const auto* replacedControl = pageChildren[3].Find("replaced");
    CHECK(replacedControl && replacedControl->Find("alpha")->NumberOr(0) == 0.9 &&
          !replacedControl->Find("controls"));
    const auto* caption = nestedPack.Find("nested", "caption");
    CHECK(caption && caption->key == "caption@template_caption" && caption->json->Find("color"));
    const auto* newPanel = nestedPack.Find("nested", "new");
    CHECK(newPanel && !newPanel->json->Find("controls")->ArrayOrEmpty()[0].Find("child@caption")->Find("text"));
    const auto* different = nestedPack.Find("nested", "different");
    CHECK(different && !different->json->Find("controls")->ArrayOrEmpty()[0].Find("child@caption")->Find("text"));
    jsonui::engine::BuildReport nestedReport;
    const auto nestedScreen = jsonui::engine::BuildTree(nestedPack, "nested.page", {}, nestedReport);
    CHECK(nestedScreen && nestedScreen->children.size() == 4);
    CHECK(nestedScreen->children[2]->children[0]->props.Find("text")->StringOr("") == "base");

    std::ofstream(dir / "base/_global_variables.json") << R"({"$host_value":42})";
    jsonui::engine::UiLibrary hosted;
    hosted.SetRoots({(dir / "overlay").string(), (dir / "base").string()});
    bool notified = false;
    hosted.SetGlobalsObserver([&](const auto& globals) {
        notified = globals.at("$host_value").NumberOr(0) == 42;
    });
    hosted.SetDefinitionFilter([](std::string_view, std::string_view, std::string_view name) {
        return name != "panel";
    });
    CHECK(hosted.Scan());
    hosted.GlobalVariables();
    CHECK(notified);
    CHECK(!hosted.Find("demo", "panel"));

    fs::create_directories(dir / "inheritance");
    std::ofstream(dir / "inheritance/blueprint.json") << R"({
        "namespace":"blueprint",
        "caption":{"type":"label","text":"Blueprint"},
        "shell":{"type":"screen","controls":[
            {"panel":{"type":"panel","controls":[
                {"caption@$slot":{}},
                {"explicit@blueprint.caption":{}},
                {"common_only@notice":{}}
            ]}}
        ]}
    })";
    std::ofstream(dir / "inheritance/studio.json") << R"({
        "namespace":"studio",
        "caption":{"type":"label","text":"Studio"},
        "board@blueprint.shell":{"$slot":"caption"},
        "host":{"type":"screen","controls":[
            {"board@.board":{}},
            {"foreign@blueprint.shell":{"controls":[{"caption@caption":{}}]}}
        ]},
        "templates":{"type":"screen","controls":[
            {"first":{"type":"grid","grid_item_template":"blueprint.caption","controls":[
                {"nested":{"type":"grid","grid_item_template":"caption"}},
                {"inline@caption":{}}
            ]}},
            {"suppressed":{"type":"grid","grid_item_template":"studio.hidden"}},
            {"copier":{"type":"panel","factory":{"control_name":"copy@studio.caption"},"controls":[
                {"before":{"type":"grid","grid_item_template":"caption"}}
            ]}},
            {"last":{"type":"grid","grid_item_template":"caption"}}
        ]},
        "hidden":{"type":"label","ignored":true}
    })";
    std::ofstream(dir / "inheritance/common.json")
        << R"({"namespace":"common","notice":{"type":"label","text":"Common"}})";
    jsonui::engine::UiLibrary inheritance;
    inheritance.SetRoots({(dir / "inheritance").string()});
    CHECK(inheritance.Scan());
    jsonui::engine::BuildReport report;
    const auto host = jsonui::engine::BuildTree(inheritance, "studio.host", {}, report);
    CHECK(host && host->children.size() == 2);
    const auto& board = host->children[0];
    CHECK(board->children.size() == 1 && board->children[0]->children.size() == 2);
    const auto& panel = board->children[0];
    CHECK(panel->children[0]->props.Find("text")->StringOr("") == "Studio");
    CHECK(panel->children[1]->props.Find("text")->StringOr("") == "Blueprint");
    const auto& foreign = host->children[1];
    CHECK(foreign->children.size() == 1);
    CHECK(foreign->children[0]->props.Find("text")->StringOr("") == "Blueprint");
    CHECK(report.missingControls.size() == 1 && report.missingControls.contains("studio.notice"));
    jsonui::engine::BuildReport templatesReport;
    const auto templates =
        jsonui::engine::BuildTree(inheritance, "studio.templates", {}, templatesReport, true);
    CHECK(templates && templates->children.size() == 4);
    const auto& first = templates->children[0];
    CHECK(first->children.size() == 2 && first->children[0]->gridTemplate);
    CHECK(first->children[0]->gridTemplate->props.Find("text")->StringOr("") == "Blueprint");
    CHECK(first->children[1]->props.Find("text")->StringOr("") == "Studio");
    CHECK(!templates->children[1]->gridTemplate);
    const auto& copier = templates->children[2];
    CHECK(copier->children.size() == 1 && copier->children[0]->gridTemplate);
    CHECK(copier->children[0]->gridTemplate->props.Find("text")->StringOr("") == "Blueprint");
    CHECK(copier->factoryControls.size() == 1 && copier->factoryControls[0].second);
    CHECK(copier->factoryControls[0].second->name == "copy");
    const auto& last = templates->children[3];
    CHECK(last->gridTemplate && last->gridTemplate->props.Find("text")->StringOr("") == "Studio");
    CHECK(templatesReport.missingControls.empty() && templatesReport.invalidControls.empty());
    std::cout << "Legacy and modern modification selectors and host hooks passed\n";
}
