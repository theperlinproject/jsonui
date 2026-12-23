#include "archive_fixture.hpp"
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <jsonui/sprite.hpp>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {
struct fixture {
    fs::path root =
        fs::temp_directory_path() /
        ("jsonui-assets-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    ~fixture() {
        std::error_code error;
        fs::remove_all(root, error);
    }

    void write(const fs::path& relative, std::string_view text) const {
        const auto path = root / relative;
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary);
        out.write(text.data(), text.size());
        if (!out)
            throw std::runtime_error("Could not write asset fixture");
    }

    void png(const fs::path& relative, unsigned char w, unsigned char h) const {
        const std::array<unsigned char, 24> header{137, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13,
                                                   'I', 'H', 'D', 'R', 0,  0,  0,  w,  0, 0, 0, h};
        write(relative, {reinterpret_cast<const char*>(header.data()), header.size()});
    }
};

void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
}

int main() {
    fixture f;
    f.png("base/textures/ui/panel.png", 16, 16);
    f.png("top/textures/ui/panel.png", 32, 8);
    f.write("base/textures/ui/panel.json", R"({"nineslice_size":2,"base_size":[16,16]})");
    f.png("base/textures/ui/invalid_margins.png", 8, 8);
    f.write("base/textures/ui/invalid_margins.json", R"({"nineslice_size":[3,4],"base_size":[8,8]})");
    f.write("base/texts/en_US.lang", "hello=Hello\nother=Fallback\n");
    f.write("base/texts/fr_FR.lang", "hello=Bonjour\n");
    f.write("top/texts/fr_FR.lang", "hello=Salut\t# note\r\n");
    jsonui::assets pack({f.root / "top", f.root / "base"});
    auto texture = pack.texture("textures/ui/panel");
    check(texture && texture->width == 32 && texture->height == 8, "Overlay image precedence");
    check(texture->metadata.nine && texture->metadata.slice[0] == 2, "Independent metadata inheritance");
    const auto invalid = pack.texture("textures/ui/invalid_margins");
    check(invalid && invalid->metadata.present && !invalid->metadata.nine && invalid->metadata.baseW == 8,
          "Two margins are ignored without discarding the rest of the sidecar");
    check(!pack.resolve("../base/textures/ui/panel.png"), "Reject traversal");
    check(!pack.resolve((f.root / "base/textures/ui/panel.png").string()), "Reject absolute path");
    check(!pack.texture("textures/ui/missing"), "Missing texture");
    pack.load_language("fr_FR");
    check(pack.localize("hello") == "Salut", "Locale overlay precedence");
    check(pack.localize("other") == "Fallback", "English fallback");
    check(pack.localize("unknown") == "unknown", "Unknown key fallback");
    f.png("top/textures/ui/panel.png", 64, 64);
    pack.invalidate();
    texture = pack.texture("textures/ui/panel");
    check(texture && texture->width == 64, "Invalidate dimensions cache");

    fs::create_directories(f.root / "archived/__brarchive/textures");
    const auto archive = f.root / "archived/__brarchive/textures/ui.brarchive";
    const std::string_view packed_png("\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR\0\0\0\x18\0\0\0\x0c", 24);
    write_archive(archive, {{"panel.png", packed_png},
                            {"panel.json", R"({"base_size":[24,12],"nineslice_size":[3,4,5,6]})"}});
    write_archive(f.root / "archived/__brarchive/texts.brarchive", {{"en_US.lang", "hello=Packed text\n"}});
    jsonui::assets packed({f.root / "archived", f.root / "base"});
    texture = packed.texture("textures/ui/panel");
    check(texture && texture->path.empty() && texture->width == 24 && texture->height == 12,
          "Archive texture overrides a lower loose texture");
    check(texture->metadata.baseW == 24 && texture->metadata.baseH == 12, "Archived texture sidecar");
    const auto& slice = texture->metadata.slice;
    check(texture->metadata.nine && slice[0] == 3 && slice[1] == 4 && slice[2] == 5 && slice[3] == 6,
          "Four margins are preserved for archived textures");
    check(packed.read(texture->resource_path) == packed_png, "Read archived texture bytes");
    check(!packed.read("textures/../textures/ui/panel.png"), "Reject traversal into an archive");
    packed.load_language("en_US");
    check(packed.localize("hello") == "Packed text", "Archived locale overrides a lower loose locale");

    f.png("archived/textures/ui/panel.png", 48, 16);
    packed.invalidate();
    texture = packed.texture("textures/ui/panel");
    check(texture && !texture->path.empty() && texture->width == 48 && texture->metadata.baseW == 24,
          "Loose texture overrides the same archive member and inherits the sidecar");

    f.write("data/texture_backwards_compatibility_mapping.json", R"({
        "textures/ui/widget":{"back_compat_texture":"textures/gui/sheet",
                              "uv":[18,12],"uv_size":[9,6],"base_size":[32,24]},
        "textures/ui/moved":{"back_compat_texture":"textures/gui/sheet"},
        "textures/ui/clamped":{"back_compat_texture":"textures/gui/sheet","uv":[-1,12,99],"uv_size":[9,6]},
        "../outside":{"back_compat_texture":"textures/gui/sheet"},
        "textures/ui/missing_sheet":{"back_compat_texture":"textures/gui/missing"}
    })");
    const auto pack_root = f.root / "data/resource_packs";
    f.png("overlay/textures/gui/sheet.png", 64, 48);
    f.png("data/resource_packs/vanilla/textures/ui/widget.png", 9, 6);
    f.png("data/resource_packs/vanilla/textures/ui/missing_sheet.png", 9, 6);
    jsonui::assets compatibility({f.root / "overlay", pack_root / "vanilla/"});
    const auto atlas = compatibility.texture("textures/ui/widget");
    check(atlas && atlas->resource_path == "textures/gui/sheet.png" && atlas->width == 64 &&
              atlas->height == 48 && atlas->default_uv == std::array{18.f, 12.f} &&
              atlas->default_uv_size == std::array{9.f, 6.f},
          "A higher-priority legacy sheet supplies the sprite and default region");
    const auto missing_sheet = compatibility.texture("textures/ui/missing_sheet");
    check(missing_sheet && missing_sheet->resource_path == "textures/ui/missing_sheet.png",
          "A missing legacy resource leaves the modern texture available");
    const auto clamped = compatibility.texture("textures/ui/clamped");
    check(clamped && clamped->default_uv == std::array{0.f, 12.f},
          "Mapping coordinates read the first two components and clamp negatives to zero");
    check(!compatibility.texture("../outside"), "Compatibility mappings preserve relative path checks");

    jsonui::value sprites;
    std::string error;
    check(jsonui::value::Parse(R"({
        "namespace":"legacy",
        "page":{"type":"screen","controls":[
            {"default@image":{}},
            {"offset@image":{"uv":[0,3]}},
            {"extent@image":{"uv":[0,0],"uv_size":[4,0]}},
            {"moved@image":{"texture":"textures/ui/moved"}}
        ]},
        "image":{"type":"image","texture":"textures/ui/widget","size":[30,20],
                 "keep_ratio":false,"anchor_from":"top_left","anchor_to":"top_left"}
    })",
                               sprites, error),
          "Parse original sprite definitions");
    jsonui::context ui;
    auto screen = ui.create_document(std::move(sprites), "legacy.page");
    const auto& frame = screen.layout({120, 100});
    const auto quad = [&](std::size_t index) {
        const auto& node = frame.controls.at(index);
        const auto* name = node.properties.Find("texture");
        check(name && name->IsString(), "Image resolves its texture property");
        const auto asset = compatibility.texture(name->StringOrEmpty());
        check(asset.has_value(), "Image resolves its legacy texture asset");
        const auto geometry = jsonui::sprite_geometry(node, *asset, 2.f);
        check(geometry.size() == 1, "Image emits one quad");
        return geometry.front().source;
    };
    auto source = quad(1);
    check(source.x == 18 && source.y == 12 && source.width == 9 && source.height == 6,
          "Default region addresses its atlas in physical texels");
    source = quad(2);
    check(source.x == 0 && source.y == 3 && source.width == 9 && source.height == 6,
          "A nonzero authored origin replaces the default origin only");
    source = quad(3);
    check(source.x == 18 && source.y == 12 && source.width == 4 && source.height == 0,
          "An authored single-axis extent replaces the default extent only");
    source = quad(4);
    check(source.x == 0 && source.y == 0 && source.width == 64 && source.height == 48,
          "A path-only mapping uses the whole replacement texture");

    f.png("overlay/textures/ui/widget.png", 12, 8);
    compatibility.invalidate();
    texture = compatibility.texture("textures/ui/widget");
    check(texture && texture->width == 12 && texture->resource_path == "textures/ui/widget.png" &&
              texture->default_uv_size == std::array{0.f, 0.f},
          "A modern texture wins within the same pack and clears the inherited region");
    jsonui::assets modern_first({pack_root / "vanilla", f.root / "overlay"});
    texture = modern_first.texture("textures/ui/widget");
    check(texture && texture->width == 9 && texture->resource_path == "textures/ui/widget.png",
          "A modern texture in a higher-priority pack wins");

    fs::create_directories(f.root / "app/__brarchive/textures");
    write_archive(f.root / "app/__brarchive/textures/ui.brarchive",
                  {{"panel.png", packed_png}, {"panel.json", R"({"base_size":[12,6]})"}});
    const jsonui::texture_mounts mounts{
        {"InAppPackage", {f.root / "app"}},
        {"InServerPackage", {f.root / "server"}},
        {"BogusProvider", {f.root / "base"}},
    };
    jsonui::assets providers({f.root / "base"}, mounts);
    check(providers.texture("textures/ui/panel")->width == 16, "Use the pack stack for omitted providers");
    check(!providers.texture("textures/ui/panel", "InServerPackage"),
          "Do not search the user pack for server assets");
    check(!providers.texture("textures/ui/panel", "BogusProvider"),
          "Unrecognized providers do not resolve assets");
    const auto app = providers.texture("textures/ui/panel", "InAppPackage");
    check(app && app->path.empty() && app->width == 24 && app->metadata.baseW == 12,
          "App packages resolve their own archived textures and metadata");
    check(providers.read(app->resource_path, "InAppPackage") == packed_png &&
              providers.read(app->resource_path) != packed_png,
          "Read archive bytes from the selected provider");
    f.png("server/textures/ui/panel.png", 9, 7);
    providers.invalidate();
    check(providers.texture("textures/ui/panel", "InServerPackage")->width == 9,
          "Invalidation clears provider-specific misses");

    std::array<char, 21> tga{};
    tga[2] = 2;
    tga[12] = tga[14] = 1;
    tga[16] = 24;
    tga[18] = 7;
    tga[19] = 11;
    tga[20] = 23;
    const auto pixelPack = f.root / "pixels";
    fs::create_directories(pixelPack / "__brarchive" / "textures");
    write_archive(pixelPack / "__brarchive/textures/ui.brarchive", {{"single.tga", {tga.data(), tga.size()}}});
    jsonui::assets rasterAssets({pixelPack});
    const auto pixelImage = rasterAssets.pixels("textures/ui/single");
    check(pixelImage && pixelImage->width == 1 && pixelImage->height == 1 && pixelImage->rgba[0] == 23 &&
              pixelImage->rgba[1] == 11 && pixelImage->rgba[2] == 7,
          "Decode an archived texture for the native renderer");

    f.write("base/ui/filesystem.json", R"({
        "namespace":"filesystem",
        "page":{"type":"screen","controls":[
            {"local@image":{}},
            {"app@image":{"texture_file_system":"InAppPackage"}},
            {"switch@image":{"bindings":[
                {"binding_name":"#provider","binding_name_override":"#texture_file_system"}
            ]}}
        ]},
        "image":{"type":"image","texture":"textures/ui/panel","size":["default","default"]}
    })");
    jsonui::context mounted;
    check(mounted.load_packs({f.root / "base"}, mounts), "Load UI and texture provider mounts");
    auto mountedScreen = mounted.create("filesystem.page");
    mountedScreen.set("#provider", jsonui::value("InServerPackage"));
    const auto& mountedFrame = mountedScreen.layout({120, 100});
    const auto provider = [](const jsonui::frame& frame, std::size_t index) {
        return jsonui::texture_file_system(frame.controls[index].properties);
    };
    check(provider(mountedFrame, 1) != provider(mountedFrame, 2) &&
              provider(mountedFrame, 2) == "InAppPackage" && provider(mountedFrame, 3) == "InServerPackage",
          "Equal texture names stay separate across providers");
    check(mountedFrame.controls[1].bounds.width == 120 && mountedFrame.controls[1].bounds.height == 100,
          "An image with a default size fills its parent, whatever its texture");
    mountedScreen.set("#provider", jsonui::value("InAppPackage"));
    check(provider(mountedScreen.layout({120, 100}), 3) == "InAppPackage",
          "A provider binding changes the asset while keeping its name");
    mountedScreen.set("#provider", jsonui::value());
    check(jsonui::texture_file_system(mountedScreen.layout({120, 100}).controls[3].properties).empty(),
          "A null provider binding selects the unresolved provider");
    check(mounted.reload(), "Reload mounted files");
    auto reopened = mounted.create("filesystem.page");
    check(provider(reopened.layout({120, 100}), 2) == "InAppPackage", "Reload keeps the provider mounts");
    std::cout << "Asset and localization checks passed\n";
}
