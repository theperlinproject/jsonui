#include <jsonui/jsonui.hpp>
#include <jsonui/sprite.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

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

const control* find(const frame& scene, std::string_view id, int index = -2) {
    const auto it = std::ranges::find_if(scene.controls, [&](const auto& node) {
        return node.id == id && (index == -2 || index == node.index);
    });
    return it == scene.controls.end() ? nullptr : &*it;
}

const control& get(const frame& scene, std::string_view id, int index = -2) {
    const auto* node = find(scene, id, index);
    if (!node)
        throw std::runtime_error("missing test control: " + std::string(id));
    return *node;
}

bool close(double a, double b) {
    return std::abs(a - b) < 0.001;
}

}

int main() {
    context ctx;
    const extent viewport{200, 150};
    value galleryDocument;
    std::string galleryError;
    CHECK(value::Parse(R"({
        "namespace":"gallery",
        "cycler":{"next_sub_page_button_name":"button.gallery_next","prev_sub_page_button_name":"button.gallery_prev",
            "button_mappings":[{"from_button_id":"button.menu_tab_right","to_button_id":"button.gallery_next",
                "mapping_type":"global","scope":"view"}]},
        "page":{"type":"screen","controls":[
            {"caption@gallery.cycler":{"type":"label_cycler","text_labels":["gallery.first","Wider caption","Last"],
                "size":["default","default"]}},
            {"picture@gallery.cycler":{"type":"image_cycler","images":[
                {"texture_path":"textures/first","texture_file_system":"InAppPackage"},
                "textures/ignored",{},{"texture_path":"textures/second"}],
                "size":["default","default"]}},
            {"empty@gallery.cycler":{"type":"label_cycler","text_labels":[],"text":"Empty"}},
            {"mixed":{"type":"label_cycler","text_labels":[true,19,"Done"],"localize":false,
                "next_sub_page_button_name":"button.mixed_next"}},
            {"disabled@gallery.cycler":{"type":"label_cycler","text_labels":["Still","Moved"],"enabled":false}},
            {"next":{"type":"button","size":[15,15],"anchor_from":"top_left","anchor_to":"top_left",
                "button_mappings":[{"from_button_id":"button.menu_select","to_button_id":"button.gallery_next",
                    "mapping_type":"pressed"}]}}
        ]}
    })",
                       galleryDocument, galleryError));
    auto gallery = ctx.create_document(galleryDocument, "gallery.page");
    services galleryServices;
    galleryServices.localize = [](const std::string& key) {
        return key == "gallery.first" ? std::string("Start") : key;
    };
    gallery.set_services(galleryServices);
    const auto& initialGallery = gallery.layout(viewport);
    CHECK(get(initialGallery, "caption").text == "Start");
    CHECK(get(initialGallery, "picture").properties.Find("texture")->StringOrEmpty() == "textures/first");
    CHECK(get(initialGallery, "picture").bounds.width == viewport.width);
    CHECK(std::ranges::any_of(initialGallery.draws, [&](const auto& draw) {
        return draw.kind == command_kind::label &&
               initialGallery.controls[draw.control_index].id == "caption";
    }));
    CHECK(std::ranges::any_of(initialGallery.draws, [&](const auto& draw) {
        return draw.kind == command_kind::image &&
               initialGallery.controls[draw.control_index].id == "picture";
    }));
    const auto narrowCaption = get(initialGallery, "caption").bounds.width;
    input_router galleryRouter;
    gallery.apply_input(galleryRouter.press(initialGallery, 1, 5, 5));
    gallery.apply_input(galleryRouter.release(gallery.layout(viewport), 1, 5, 5));
    const auto& advanced = gallery.layout(viewport);
    CHECK(get(advanced, "caption").text == "Wider caption" &&
          get(advanced, "caption").bounds.width > narrowCaption);
    const auto& secondImage = get(advanced, "picture");
    CHECK(secondImage.properties.Find("texture")->StringOrEmpty() == "textures/second");
    CHECK(secondImage.properties.Find("texture_file_system")->StringOrEmpty() == "InUserPackage");
    gallery.fire("button.menu_tab_right");
    CHECK(get(gallery.layout(viewport), "caption").text == "Last");
    CHECK(get(gallery.layout(viewport), "picture").properties.Find("texture")->StringOrEmpty() == "textures/first");
    gallery.fire("button.gallery_next");
    CHECK(get(gallery.layout(viewport), "caption").text == "Start");
    gallery.fire("button.gallery_prev");
    gallery.fire("button.gallery_prev");
    CHECK(get(gallery.layout(viewport), "caption").text == "Wider caption");
    CHECK(get(gallery.layout(viewport), "disabled").text == "Still");
    CHECK(get(gallery.layout(viewport), "empty").text == "Empty");
    CHECK(get(gallery.layout(viewport), "mixed").text == "true");
    gallery.fire("button.mixed_next");
    CHECK(get(gallery.layout(viewport), "mixed").text.empty());
    gallery.fire("button.mixed_next");
    CHECK(get(gallery.layout(viewport), "mixed").text == "Done");

    value indicatorDocument;
    CHECK(value::Parse(R"({
        "namespace":"tour",
        "dot":{
            "type":"panel","size":["fill","100%"],"controls":[
                {"art":{"type":"panel","controls":[
                    {"lit":{"type":"image","texture":"textures/lit","visible":false,"size":[4,4]}},
                    {"dim":{"type":"image","texture":"textures/dim","size":[3,3]}}
                ]}}
            ]
        },
        "indicator":{
            "type":"grid_page_indicator","size":[60,10],"anchor_from":"top_left","anchor_to":"top_left",
            "grid_item_template":"tour.dot","grid_item_when_current":"lit","grid_item_when_not_current":"dim"
        },
        "page":{"type":"screen","controls":[
            {"dots@tour.indicator":{"cycler_manager_size_control_target":"host",
                "collection_name":"steps","grid_dimensions":[1,2],"grid_fill_direction":"vertical"}},
            {"missing@tour.indicator":{"cycler_manager_size_control_target":"unknown"}},
            {"empty_dots@tour.indicator":{"cycler_manager_size_control_target":"empty"}},
            {"side":{"type":"panel","controls":[
                {"host":{"type":"label_cycler","text_labels":["Start","Middle","End"],"localize":false,
                    "next_sub_page_button_name":"button.tour_next","prev_sub_page_button_name":"button.tour_prev"}},
                {"empty":{"type":"label_cycler","text_labels":[]}}
            ]}}
        ]}
    })",
                       indicatorDocument, galleryError));
    auto tour = ctx.create_document(indicatorDocument, "tour.page");
    const auto& start = tour.layout(viewport);
    CHECK(get(start, "dots").cycle_pages == 3 && get(start, "dots").cycle_page == 0);
    CHECK(get(start, "empty_dots").cycle_pages == 0 && get(start, "missing").cycle_pages == 0);
    CHECK(std::ranges::count_if(start.controls, [](const auto& cell) {
              return cell.id == "dot";
          }) == 3);
    for (int i = 0; i < 3; ++i) {
        const auto& dot = get(start, "dot", i);
        CHECK(dot.collection == "steps" && close(dot.bounds.x, i * 20) && close(dot.bounds.y, 0) &&
              close(dot.bounds.width, 20) && close(dot.bounds.height, 10));
        CHECK(find(start, i == 0 ? "lit" : "dim", i) && !find(start, i == 0 ? "dim" : "lit", i));
    }
    tour.fire("button.tour_next");
    const auto& middle = tour.layout(viewport);
    CHECK(get(middle, "dots").cycle_page == 1 && get(middle, "host").text == "Middle");
    CHECK(find(middle, "dim", 0) && find(middle, "lit", 1) && find(middle, "dim", 2));
    CHECK(!find(middle, "lit", 0) && !find(middle, "dim", 1) && !find(middle, "lit", 2));
    tour.fire("button.tour_prev");
    tour.fire("button.tour_prev");
    const auto& end = tour.layout(viewport);
    CHECK(get(end, "dots").cycle_page == 2 && get(end, "host").text == "End" && find(end, "lit", 2));
    tour.fire("button.tour_next");
    CHECK(find(tour.layout(viewport), "lit", 0));

    value tooltipDocument;
    CHECK(value::Parse(R"({
        "namespace":"hints",
        "trigger":{"type":"tooltip_trigger","tooltip_area":"limit","tooltip_top_content_control":"above",
            "tooltip_bottom_content_control":"below","size":[15,10],"layer":3,
            "anchor_from":"top_left","anchor_to":"top_left"},
        "item":{"type":"panel","size":[60,48],"anchor_from":"top_left","anchor_to":"top_left",
            "$top_y|default":10,"$secondary_focus|default":false,
            "controls":[
                {"limit":{"type":"panel","size":[60,30],"offset":[0,10],
                    "anchor_from":"top_left","anchor_to":"top_left"}},
                {"behind":{"type":"button","size":[40,10],"offset":[0,18],
                    "anchor_from":"top_left","anchor_to":"top_left"}},
                {"primary@hints.trigger":{"offset":[0,18],"consume_hover_events":false}},
                {"secondary@hints.trigger":{"offset":[20,18],"focus_enabled":"$secondary_focus",
                    "focus_change_right":"next"}},
                {"above":{"type":"label","text":"Above","visible":false,"size":[30,8],"offset":[0,"$top_y"],
                    "anchor_from":"top_left","anchor_to":"top_left"}},
                {"below":{"type":"label","text":"Below","visible":true,"size":[30,8],"offset":[0,29],
                    "anchor_from":"top_left","anchor_to":"top_left"}}
            ]},
        "page":{"type":"screen","controls":[
            {"first@hints.item":{}},
            {"second@hints.item":{"offset":[60,0],"$top_y":9,"$secondary_focus":true}},
            {"next":{"type":"button","size":[15,10],"offset":[95,18],"focus_identifier":"next",
                "focus_enabled":true,"anchor_from":"top_left","anchor_to":"top_left"}},
            {"orphan@hints.trigger":{"offset":[0,60],"tooltip_area":"missing",
                "tooltip_top_content_control":"orphan_top","tooltip_bottom_content_control":"orphan_bottom"}},
            {"orphan_top":{"type":"label","text":"Needs an area","visible":false}},
            {"orphan_bottom":{"type":"label","text":"Needs an area","visible":false}}
        ]}
    })",
                       tooltipDocument, galleryError));
    auto hints = ctx.create_document(tooltipDocument, "hints.page");
    input_router hintRouter;
    const auto& quiet = hints.layout(viewport);
    CHECK(!find(quiet, "above") && !find(quiet, "below"));
    hints.apply_input(hintRouter.move(quiet, 0, 5, 23));
    const auto& above = hints.layout(viewport);
    CHECK(get(above, "above").bounds.x == 0 && get(above, "above").bounds.y == 10 && !find(above, "below"));
    CHECK(get(above, "behind").property_bag.Find("#hovered")->BoolOr(false));
    hints.apply_input(hintRouter.move(above, 0, 25, 23));
    const auto& shared = hints.layout(viewport);
    CHECK(find(shared, "above") && !get(shared, "behind").property_bag.Find("#hovered")->BoolOr(false));
    hints.apply_input(hintRouter.move(shared, 0, 65, 23));
    const auto& below = hints.layout(viewport);
    CHECK(get(below, "below").bounds.x == 60 && get(below, "below").bounds.y == 29 && !find(below, "above"));
    hints.apply_input(hintRouter.leave());
    CHECK(!find(hints.layout(viewport), "above") && !find(hints.layout(viewport), "below"));
    hints.apply_input(hintRouter.press(hints.layout(viewport), 1, 85, 23));
    hints.apply_input(hintRouter.release(hints.layout(viewport), 1, 85, 23));
    const auto& focusedHint = hints.layout(viewport);
    CHECK(find(focusedHint, "below") && hintRouter.focused() != "");
    hints.apply_input(hintRouter.navigate(focusedHint, focus_direction::right));
    CHECK(!find(hints.layout(viewport), "below"));
    hints.apply_input(hintRouter.move(hints.layout(viewport), 0, 5, 65));
    const auto& withoutArea = hints.layout(viewport);
    CHECK(get(withoutArea, "orphan").property_bag.Find("#hovered")->BoolOr(false));
    CHECK(!find(withoutArea, "orphan_top") && !find(withoutArea, "orphan_bottom"));

    std::cout << "Cycler, page indicator, and tooltip checks passed\n";
}
