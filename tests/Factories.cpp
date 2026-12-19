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
    const auto item = [](std::string id, std::string identity) {
        factory_item result;
        result.id = std::move(id);
        result.identity = std::move(identity);
        return result;
    };
    value factoryDocument;
    std::string factoryError;
    CHECK(value::Parse(R"({
        "namespace":"mailroom",
        "parcel":{"type":"image","size":[9,5]},
        "letter":{"type":"image","size":[7,5]},
        "shelf":{"type":"stack_panel","controls":[{"marker_a":{"type":"panel","size":[3,5]}},
            {"marker_b":{"type":"panel","size":[3,5]}}],
            "factory":{"name":"delivery","control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "front@mailroom.shelf":{"factory":{"name":"delivery","insert_location":"front",
            "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "bounded_front@mailroom.shelf":{"factory":{"name":"delivery","insert_location":"front","max_children_size":3,
            "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "bounded_back@mailroom.shelf":{"factory":{"name":"delivery","max_children_size":3,
            "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "zero@mailroom.shelf":{"factory":{"name":"delivery","max_children_size":0,
            "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "negative@mailroom.shelf":{"factory":{"name":"delivery","max_children_size":-2,
            "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "float@mailroom.shelf":{"factory":{"name":"delivery","max_children_size":1.0,"insert_location":"Front",
            "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "batch":{"type":"stack_panel","controls":[{"marker_a":{"type":"panel"}}],
            "property_bag":{"#collection_length":2},"factory":{"name":"delivery","insert_location":"front",
                "control_ids":{"large":"mailroom.parcel"}}},
        "selected":{"type":"stack_panel","controls":[{"marker_a":{"type":"panel"}}],
            "property_bag":{"#collection_length":["small","unknown","large"]},
            "factory":{"name":"delivery","insert_location":"front",
                "control_ids":{"large":"mailroom.parcel","small":"mailroom.letter"}}},
        "direct":{"type":"factory","insert_location":"front","control_ids":{"large":"mailroom.parcel"},
            "size":[0,0],"factory":{"name":"delivery","max_children_size":1,
                "control_ids":{"large":"mailroom.letter"}}},
        "direct_page":{"type":"stack_panel","controls":[{"marker_a":{"type":"panel"}},
            {"direct@mailroom.direct":{}}]},
        "direct_bound_page":{"type":"stack_panel","controls":[{"marker_a":{"type":"panel"}},
            {"direct@mailroom.direct":{"max_children_size":1}}]},
        "inner":{"type":"factory","insert_location":"front","control_ids":{"large":"mailroom.parcel"}},
        "nested_page":{"type":"stack_panel","controls":[{"outer":{"type":"factory",
            "control_ids":{"inner":"mailroom.inner"}}}]}
    })",
                       factoryDocument, factoryError));
    const auto childOrder = [](const frame& frame) {
        std::vector<std::string> ids;
        for (const auto& node : frame.controls)
            if (node.parent_index == 0)
                ids.push_back(node.id);
        return ids;
    };
    const auto delivery = [&](std::string_view reference, std::string_view name = "delivery") {
        auto shelf = ctx.create_document(factoryDocument, reference);
        shelf.set_factory(name, {item("large", "a"), item("small", "b")});
        return childOrder(shelf.layout(view));
    };
    const std::vector<std::string> tail{"marker_a", "marker_b", "parcel", "letter"};
    CHECK(delivery("mailroom.shelf") == tail);
    CHECK(delivery("mailroom.front") ==
          std::vector<std::string>({"parcel", "letter", "marker_a", "marker_b"}));
    CHECK(delivery("mailroom.bounded_front") == std::vector<std::string>({"parcel", "letter", "marker_a"}));
    CHECK(delivery("mailroom.bounded_back") == std::vector<std::string>({"marker_b", "parcel", "letter"}));
    CHECK(delivery("mailroom.zero") == tail);
    CHECK(delivery("mailroom.negative") == tail);
    CHECK(delivery("mailroom.float") == tail);
    CHECK(delivery("mailroom.batch") == std::vector<std::string>({"parcel", "parcel", "marker_a"}));
    CHECK(delivery("mailroom.selected") == std::vector<std::string>({"letter", "parcel", "marker_a"}));
    CHECK(delivery("mailroom.direct_page", "direct") ==
          std::vector<std::string>({"parcel", "marker_a", "direct"}));
    CHECK(delivery("mailroom.direct_bound_page", "direct") == std::vector<std::string>({"parcel"}));
    auto nested = ctx.create_document(factoryDocument, "mailroom.nested_page");
    nested.set_factory("outer", {item("inner", "a")});
    nested.set_factory("inner", {item("large", "a")});
    CHECK(childOrder(nested.layout(view)) == std::vector<std::string>({"parcel", "outer", "inner"}));

    value variableFactoryDocument;
    CHECK(value::Parse(R"UI({
        "namespace":"dispatch",
        "first":{"type":"label","text":"First choice","localize":false},
        "second":{"type":"label","text":"Second choice","localize":false},
        "ticket":{"type":"panel","size":"$ticket_size","$private|default":"public",
            "$part|default":"dispatch.first","controls":[
                {"heading":{"type":"label","localize":false,"text":"($color + ':' + $private)"}},
                {"payload@$part":{}}
            ]},
        "page":{"type":"stack_panel","$theme":"amber","$color":"$theme","$ticket_size":[32,11],
            "$private":"parent only","$forwarded":["$color","$ticket_size"],
            "factory":{"name":"dispatch","factory_variables":"$forwarded","control_ids":{"row":"dispatch.ticket"}}},
        "clone_page":{"type":"panel","factory":{"name":"clone","control_name":"receipt@dispatch.first",
            "control_ids":{"different":"dispatch.second"}}},
        "carrier":{"type":"panel","$color":"amber","$ticket_size":[32,11],
            "variables":[{"requires":"#change","$color":"green"}],
            "factory":{"name":"inside","factory_variables":["$color","$ticket_size"],
                "control_ids":{"row":"dispatch.ticket"}}},
        "carrier_page":{"type":"panel","factory":{"name":"outside","control_ids":{"carrier":"dispatch.carrier"}}}
    })UI",
                       variableFactoryDocument, factoryError));
    auto dispatch = ctx.create_document(variableFactoryDocument, "dispatch.page");
    value suppliedSize;
    CHECK(value::Parse("[70,40]", suppliedSize, factoryError));
    const auto ticket = [&](std::string identity, const char* part) {
        auto entry = item("row", std::move(identity));
        entry.vars = {{"$color", value("blue")}, {"$ticket_size", suppliedSize}, {"$part", value(part)}};
        return entry;
    };
    dispatch.set_factory("dispatch", {ticket("one", "dispatch.second"), ticket("two", "dispatch.first")});
    const auto& tickets = dispatch.layout(view);
    std::vector<std::string> headlines, choices;
    for (const auto& cell : tickets.controls) {
        if (cell.id == "heading")
            headlines.push_back(cell.text);
        if (cell.id == "payload")
            choices.push_back(cell.text);
    }
    CHECK(headlines == std::vector<std::string>({"amber:public", "amber:public"}));
    CHECK(choices == std::vector<std::string>({"Second choice", "First choice"}));
    CHECK(find(tickets, "ticket").bounds.width == 32 && find(tickets, "ticket").bounds.height == 11);
    const auto previousTicket = paths(tickets, "ticket").front();
    dispatch.set_factory("dispatch", {ticket("one", "dispatch.first")});
    const auto& revised = dispatch.layout(view);
    CHECK(paths(revised, "ticket") == std::vector<std::string>({previousTicket}));
    CHECK(find(revised, "payload").text == "First choice");
    auto clone = ctx.create_document(variableFactoryDocument, "dispatch.clone_page");
    clone.set_factory("clone", {item("different", "a"), item("unlisted", "b")});
    CHECK(childOrder(clone.layout(view)) == std::vector<std::string>({"receipt", "receipt"}));
    auto conditional = ctx.create_document(variableFactoryDocument, "dispatch.carrier_page");
    auto carrier = item("carrier", "a");
    carrier.collection = "conditions";
    carrier.index = 0;
    conditional.set_factory("outside", {carrier});
    conditional.set_factory("inside", {item("row", "a")});
    conditional.set_collection("conditions", {{{"#change", value(true)}}});
    CHECK(find(conditional.layout(view), "heading").text == "green:public");
    conditional.set_collection("conditions", {{{"#change", value(false)}}});
    CHECK(find(conditional.layout(view), "heading").text == "amber:public");

    value templateDocument;
    CHECK(value::Parse(R"({
        "namespace":"museum",
        "label":{"type":"label","text":"Display label","size":[40,8]},
        "page":{"type":"screen","controls":[
            {"@museum.label":{}},
            {"grid":{"type":"grid","grid_dimensions":[1,1],"grid_item_template":"plate@museum.label"}},
            {"anonymous":{"type":"grid","grid_dimensions":[1,1],"grid_item_template":"@museum.label"}},
            {"dynamic":{"type":"panel","factory":{"name":"exhibits",
                "control_ids":{"row":"@museum.label","caption":"caption@museum.label"}}}},
            {"copier":{"type":"panel","factory":{"name":"copies","control_name":"@museum.label"}}}
        ]}
    })",
                       templateDocument, factoryError));
    auto museum = ctx.create_document(templateDocument, "museum.page");
    auto renamedRow = item("row", "second");
    renamedRow.name = "renamed_row";
    auto renamedCopy = item("unused", "second");
    renamedCopy.name = "renamed_copy";
    museum.set_factory("exhibits", {item("row", "first"), renamedRow, item("caption", "third")});
    museum.set_factory("copies", {item("unused", "first"), renamedCopy});
    const auto& exhibits = museum.layout(view);
    CHECK(paths(exhibits, "{ui_control}").size() == 4);
    CHECK(find(exhibits, "plate").text == "Display label");
    CHECK(find(exhibits, "caption").text == "Display label");
    CHECK(find(exhibits, "renamed_row").text == "Display label");
    CHECK(find(exhibits, "renamed_copy").text == "Display label");
    CHECK(paths(exhibits, "row").empty() && paths(exhibits, "label").empty());
    CHECK(museum.report().missingControls.empty() && museum.report().invalidControls.empty());

    value childBagDocument;
    std::string childBagError;
    CHECK(value::Parse(R"UI({
        "namespace":"nursery",
        "tag":{"type":"label","size":[18,8],"text":"#crop","localize":false},
        "orchard":{"type":"screen","$crop_name":"Apricot","property_bag":{"#private_note":"owner"},
            "property_bag_for_children":{"#crop":"$crop_name","#shade":7,"#flag":true,
                "#sample":[2,9],"#metadata":{"organic":true},"#literal":"#source_name","#math":"(2 + 5)"},
            "controls":[
                {"bed":{"type":"panel","property_bag":{"#crop":"Pear","#shade":0,"#flag":false,"#sample":null},
                    "property_bag_for_children":{"#crop":null,"#shade":3},"controls":[
                        {"label@nursery.tag":{"bindings":[{"binding_name":"#seasonal_crop","binding_name_override":"#crop"}]}}]}},
                {"bench":{"type":"grid","grid_dimensions":[2,1],"grid_item_template":"nursery.tag",
                    "property_bag_for_children":{"#crop":"Lime"}}},
                {"row":{"type":"grid","grid_fill_direction":"horizontal","size":[48,10],
                    "grid_item_template":"nursery.tag","property_bag_for_children":{"#crop":"Fig"}}},
                {"drawer":{"type":"panel","factory":{"name":"drawer","control_ids":{"row":"drawer_tag@nursery.tag"}},
                    "property_bag_for_children":{"#crop":"Plum"}}},
                {"pack":{"type":"factory","control_name":"pack_tag@nursery.tag",
                    "property_bag_for_children":{"#crop":"Quince"}}},
                {"cart":{"type":"factory","control_ids":{"row":"cart_tag@nursery.tag"},
                    "property_bag_for_children":{"#crop":"Peach"}}}
            ]}
    })UI",
                       childBagDocument, childBagError));
    auto orchard = ctx.create_document(childBagDocument, "nursery.orchard");
    orchard.set("#source_name", "external");
    orchard.set_factory("drawer", {item("row", "a")});
    orchard.set_factory("pack", {item("ignored_by_clone", "a")});
    orchard.set_factory("cart", {item("row", "a")});
    const auto& garden = orchard.layout(view);
    const auto& bed = find(garden, "bed");
    CHECK(bed.property_bag.Find("#crop")->StringOrEmpty() == "Pear" && number(bed, "#shade") == 0);
    CHECK(!bed.property_bag.Find("#flag")->BoolOr() && !bed.property_bag.Find("#private_note"));
    const auto* sample = bed.property_bag.Find("#sample");
    const auto* metadata = bed.property_bag.Find("#metadata");
    const auto* literal = bed.property_bag.Find("#literal");
    CHECK(sample && sample->IsArray() && sample->ArrayOrEmpty().size() == 2 && sample->ArrayOrEmpty()[1].IntegerOr(-1) == 9);
    CHECK(metadata && metadata->Find("organic") && metadata->Find("organic")->BoolOr());
    CHECK(literal && literal->StringOrEmpty() == "#source_name" && number(bed, "#math") == 7);
    const auto& label = find(garden, "label");
    CHECK(label.text == "Apricot" && number(label, "#shade") == 3 &&
          label.property_bag.Find("#flag")->BoolOr());
    std::vector<std::string> gridTags;
    for (const auto& cell : garden.controls)
        if (cell.id == "tag")
            gridTags.push_back(cell.text);
    CHECK(gridTags == std::vector<std::string>({"Lime", "Lime", "Fig", "Fig"}));
    CHECK(find(garden, "drawer_tag").text == "Plum");
    CHECK(find(garden, "pack_tag").text == "Quince");
    CHECK(find(garden, "cart_tag").text == "Apricot");
    orchard.set("#seasonal_crop", "Cherry");
    CHECK(find(orchard.layout(view), "label").text == "Cherry");

    value requestDocument;
    std::string requestError;
    CHECK(value::Parse(R"({
        "namespace":"station",
        "sign":{"type":"label","size":[34,9],"text":"#notice","localize":false},
        "card":{"type":"panel","$destination|default":"Depot","property_bag":{"#notice":"Card default"},
            "property_bag_for_children":{"#notice":"Inherited default","#platform":4},"controls":[
                {"heading@station.sign":{"property_bag":{"#notice":"Heading default","#destination":"$destination"}}},
                {"details":{"type":"panel","controls":[{"detail@station.sign":{}}]}},
                {"live@station.sign":{"bindings":[{"binding_name":"#now_boarding","binding_name_override":"#notice"}]}},
                {"grid":{"type":"grid","grid_fill_direction":"horizontal","size":[70,12],"grid_item_template":"station.sign"}}
            ]},
        "page":{"type":"screen","controls":[
            {"shelf":{"type":"panel","factory":{"name":"cards","control_ids":{"row":"station.card"}}}},
            {"other@station.sign":{"property_bag":{"#notice":"Outside"}}}
        ]},
        "clone_page":{"type":"screen","controls":[
            {"clone":{"type":"panel","factory":{"name":"clones","control_name":"station.card"}}}
        ]}
    })",
                       requestDocument, requestError));
    auto departures = ctx.create_document(requestDocument, "station.page");
    value changes;
    CHECK(value::Parse("[6,8]", changes, requestError));
    auto train = item("row", "train");
    train.vars = {{"$destination", value("Harbour")}};
    train.properties = {{"#notice", value("Delayed")}, {"#platform", value()}, {"#changes", changes}};
    departures.set("#now_boarding", "Boarding");
    departures.set_factory("cards", {train});
    const auto& board = departures.layout(view);
    CHECK(find(board, "card").property_bag.Find("#notice")->StringOrEmpty() == "Card default");
    CHECK(find(board, "heading").text == "Delayed" && find(board, "detail").text == "Delayed");
    CHECK(find(board, "live").text == "Boarding" && find(board, "other").text == "Outside");
    const auto& heading = find(board, "heading").property_bag;
    CHECK(heading.Find("#destination")->StringOrEmpty() == "Harbour");
    const auto* platform = heading.Find("#platform");
    const auto* changeList = heading.Find("#changes");
    CHECK(platform && platform->IsNull() && changeList && changeList->Dump() == "[6,8]");
    const auto fittedSigns = std::ranges::count_if(board.controls, [](const auto& cell) {
        return cell.id == "sign" && cell.text == "Delayed";
    });
    CHECK(fittedSigns == 2);
    const auto firstPath = find(board, "heading").path;
    train.properties.erase("#notice");
    departures.set_factory("cards", {train});
    const auto& updated = departures.layout(view);
    CHECK(find(updated, "heading").text == "Heading default" && find(updated, "heading").path == firstPath);
    CHECK(find(updated, "detail").text == "Inherited default");
    auto clonedDepartures = ctx.create_document(requestDocument, "station.clone_page");
    train.properties.insert_or_assign("#notice", value("Cancelled"));
    clonedDepartures.set_factory("clones", {train});
    CHECK(find(clonedDepartures.layout(view), "detail").text == "Cancelled");

    // Chat-style rows: a factory item keeps its identity while its age grows every tick. Ageing
    // alone must not rebuild the rows (it only seeds new animation tracks), so an unrelated
    // re-evaluation reuses every message.
    value chatDocument;
    CHECK(value::Parse(R"UI({
        "namespace":"chatui",
        "row":{"type":"panel","size":["100%","100%c"],"controls":[
            {"bg":{"type":"image","size":["100%","100%c"],"controls":[
                {"line":{"type":"label","localize":false,"size":["100%","default"],"text":"#text",
                    "bindings":[{"binding_name":"#chat_text","binding_name_override":"#text",
                        "binding_type":"collection","binding_collection_name":"chat_text_grid",
                        "binding_condition":"once"}]}}]}}]},
        "page":{"type":"stack_panel","size":[200,"100%c"],"controls":[
            {"status":{"type":"label","localize":false,"text":"#status","bindings":[{"binding_name":"#status"}]}}],
            "factory":{"name":"chat_item_factory","max_children_size":50,
                "control_ids":{"chat_item":"chatui.row"}}}
    })UI",
                       chatDocument, factoryError));
    auto chat = ctx.create_document(chatDocument, "chatui.page");
    const auto chatItems = [](double age) {
        std::vector<factory_item> items;
        for (int i = 0; i < 20; ++i) {
            factory_item it;
            it.id = "chat_item";
            it.collection = "chat_text_grid";
            it.index = i;
            it.identity = "message:" + std::to_string(100 - i);
            it.age = age + i;
            items.push_back(std::move(it));
        }
        return items;
    };
    std::vector<collection_row> chatRows;
    for (int i = 0; i < 20; ++i)
        chatRows.push_back({"message:" + std::to_string(100 - i), {{"#chat_text", value("hello " + std::to_string(i))}}});
    chat.set_collection_rows("chat_text_grid", chatRows);
    chat.set("#status", value("a"));
    chat.set_factory("chat_item_factory", chatItems(0.0));
    chat.layout(view);
    chat.layout(view);
    const auto settled = chat.last_evaluation().rebuilt;
    chat.set("#status", value("b"));
    chat.set_factory("chat_item_factory", chatItems(0.05));
    chat.layout(view);
    // Only the status label may rebuild; 20 rows x 3 controls must all be reused.
    CHECK(chat.last_evaluation().rebuilt <= settled + 2);
    CHECK(chat.last_evaluation().reused >= 60);

    std::cout << "Factory placement and creation-property checks passed\n";
}
