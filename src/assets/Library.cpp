#include "BrArchive.hpp"
#include "jsonui/detail/FastHash.hpp"
#include "jsonui/detail/FileIo.hpp"
#include "jsonui/detail/JsonUi.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiReference.hpp"
#include <deque>
#include <optional>
#include <stdexcept>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>

namespace fs = std::filesystem;

namespace jsonui::engine {
namespace reference {
std::string SplitName(const std::string& key, std::string* ref) {
    const size_t at = key.find('@');
    if (at == std::string::npos) {
        if (ref)
            ref->clear();
        return key;
    }
    if (ref)
        *ref = key.substr(at + 1);
    return key.substr(0, at);
}

}

using reference::SplitName;

namespace {
std::string FoldAscii(std::string name) {
    for (auto& c : name)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c + ('a' - 'A'));
    return name;
}

void VisitSectionArchives(const fs::path& directory, const auto& visit) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied, ec),
         end;
         !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        if (it->path().extension() == ".brarchive" && it->is_regular_file(fileError))
            visit(it->path());
    }
}

// Libraries that read the same text share one parsed document while any of them uses it.
class DocumentPool {
  public:
    std::shared_ptr<const json::Value> Parse(std::string_view text, std::string& error) {
        const auto slot =
            Find({text.size(), detail::fast_string_hash{}(text), std::hash<std::string_view>{}(text)});
        const std::lock_guard lock(slot->mutex);
        auto document = slot->document.lock();
        if (document)
            return document;
        json::Value parsed;
        if (!json::Value::ParseFirst(text, parsed, error))
            return nullptr;
        document = std::make_shared<const json::Value>(std::move(parsed));
        slot->document = document;
        return document;
    }

    void RemoveUnused() {
        const std::lock_guard lock(mutex);
        std::erase_if(slots, [](const auto& entry) {
            if (entry.second.use_count() != 1)
                return false;
            const std::lock_guard slotLock(entry.second->mutex);
            return entry.second->document.expired();
        });
    }

  private:
    using Key = std::array<std::size_t, 3>;

    struct Slot {
        std::mutex mutex;
        std::weak_ptr<const json::Value> document;
    };

    std::shared_ptr<Slot> Find(const Key& key) {
        const std::lock_guard lock(mutex);
        auto& slot = slots[key];
        if (!slot)
            slot = std::make_shared<Slot>();
        return slot;
    }

    std::mutex mutex;
    std::map<Key, std::shared_ptr<Slot>> slots;
};

DocumentPool& Documents() {
    static DocumentPool pool;
    return pool;
}

std::string ElementName(const json::Value& element) {
    if (element.IsObject() && !element.ObjectOrEmpty().empty())
        return SplitName(element.ObjectOrEmpty()[0].first);
    return {};
}

struct ArrayEntry {
    std::optional<std::size_t> original;
    const json::Value* payload = nullptr;
};

struct ArrayEdit {
    std::string name;
    std::vector<ArrayEntry> entries;
};

void ApplyModification(const json::Value& def, const json::Value& mod, std::vector<ArrayEdit>& edits) {
    const auto* arrayName = mod.Find("array_name");
    const auto* controlName = mod.Find("control_name");
    const bool namedControl = controlName && controlName->IsString();
    const auto* operation = mod.Find("operation");
    if (!operation || !operation->IsString())
        return;
    auto name = arrayName ? arrayName->StringOr("") : std::string();
    if (name.empty()) {
        if (!namedControl)
            return;
        name = "controls";
    }
    const std::string& op = operation->StringOrEmpty();
    const auto* payload = mod.Find("value");
    const bool insert =
        op == "insert_back" || op == "insert_front" || op == "insert_before" || op == "insert_after";
    if ((insert || op == "replace") && (!payload || payload->IsNull()))
        return;
    const auto* array = def.Find(name);
    if ((!array || !array->IsArray()) && op != "insert_back" && op != "insert_front")
        return;
    auto edit = std::ranges::find(edits, name, &ArrayEdit::name);
    if (edit == edits.end()) {
        ArrayEdit initial{name, {}};
        if (array && array->IsArray()) {
            initial.entries.reserve(array->ArrayOrEmpty().size());
            for (std::size_t index = 0; index < array->ArrayOrEmpty().size(); ++index)
                initial.entries.push_back({index, nullptr});
        }
        edits.push_back(std::move(initial));
        edit = std::prev(edits.end());
    }
    auto& elements = edit->entries;
    const auto match = [&](const json::Value& element, const json::Value& selector) {
        if (selector.IsString())
            return ElementName(element) == SplitName(selector.StringOrEmpty());
        if (selector.IsArray())
            return std::ranges::any_of(selector.ArrayOrEmpty(), [&](const auto& value) {
                return element.Equivalent(value);
            });
        return selector.IsObject() && std::ranges::any_of(selector.ObjectOrEmpty(), [&](const auto& member) {
                   const auto& [key, value] = member;
                   if (key == "control_name" && name == "controls")
                       return value.IsString() && ElementName(element) == SplitName(value.StringOrEmpty());
                   const auto* actual = element.Find(key);
                   return actual && actual->Equivalent(value);
               });
    };
    const auto find = [&](const json::Value& selector) -> size_t {
        // Select against the source array even after earlier edits change the output positions.
        if (!array || !array->IsArray())
            return elements.size();
        const auto first = std::ranges::find_if(array->ArrayOrEmpty(), [&](const auto& value) {
            return match(value, selector);
        });
        if (first == array->ArrayOrEmpty().end())
            return elements.size();
        const auto index = static_cast<std::size_t>(first - array->ArrayOrEmpty().begin());
        const auto entry = std::ranges::find(elements, std::optional(index), &ArrayEntry::original);
        return static_cast<std::size_t>(entry - elements.begin());
    };
    json::Value where;
    if (namedControl)
        where = *controlName;
    else if (const auto* w = mod.Find("where"))
        where = *w;
    else if (const auto* w = mod.Find("binding_name")) {
        where = json::Value::MakeObject();
        where.Set("binding_name", *w);
    } else if (const auto* w = mod.Find("name"))
        where = *w;
    if (op == "insert_front" || op == "insert_back") {
        auto at = op == "insert_front" ? elements.begin() : elements.end();
        elements.insert(at, {std::nullopt, payload});
        return;
    }
    const auto selected = find(where);
    if (op == "move_front" || op == "move_back" || op == "move_before" || op == "move_after" ||
        op == "swap") {
        const bool atEnd = op == "move_back";
        const bool atFront = op == "move_front";
        size_t moving = selected;
        if (moving == elements.size() && where.IsNull() && (atFront || atEnd) && payload &&
            (!payload->IsArray() || !payload->ArrayOrEmpty().empty())) {
            const auto& v = payload->IsArray() ? payload->ArrayOrEmpty().front() : *payload;
            if (name == "controls" && v.IsObject() && !v.ObjectOrEmpty().empty())
                moving = find(json::Value(ElementName(v)));
            else
                moving = find(v);
        }
        if (moving == elements.size())
            return;
        auto anchor = atFront ? 0 : elements.size();
        if (!atFront && !atEnd) {
            const auto* target = mod.Find("target_control");
            if (!target || !target->IsString())
                target = mod.Find("target");
            if (!target)
                target = mod.Find("target_control_name");
            if (!target)
                return;
            anchor = find(*target);
            if (anchor == elements.size() || anchor == moving)
                return;
            if (op == "swap") {
                std::swap(elements[moving], elements[anchor]);
                return;
            }
            if (op == "move_after")
                ++anchor;
        }
        auto entry = std::move(elements[moving]);
        elements.erase(elements.begin() + static_cast<std::ptrdiff_t>(moving));
        if (moving < anchor)
            --anchor;
        elements.insert(elements.begin() + static_cast<std::ptrdiff_t>(anchor), std::move(entry));
        return;
    }
    auto anchor = selected;
    if (anchor == elements.size())
        return;
    if (op == "remove") {
        elements.erase(elements.begin() + static_cast<std::ptrdiff_t>(anchor));
        return;
    }
    if (op == "replace") {
        elements[anchor] = {std::nullopt, payload};
        return;
    }
    if (op == "insert_after")
        ++anchor;
    else if (op != "insert_before")
        return;
    elements.insert(elements.begin() + static_cast<std::ptrdiff_t>(anchor), {std::nullopt, payload});
}

void ApplyModifications(json::Value& def, const json::Value& mods) {
    std::vector<ArrayEdit> edits;
    for (const auto& mod : mods.ArrayOrEmpty())
        ApplyModification(def, mod, edits);
    for (const auto& [name, elements] : edits) {
        const auto* original = def.Find(name);
        auto result = json::Value::MakeArray();
        for (const auto& entry : elements) {
            if (entry.original) {
                result.Push(original->ArrayOrEmpty()[*entry.original]);
            } else if (entry.payload->IsArray()) {
                const auto& values = entry.payload->ArrayOrEmpty();
                auto& array = result.As<json::Value::Array>();
                array.insert(array.end(), values.begin(), values.end());
            } else {
                result.Push(*entry.payload);
            }
        }
        def.Set(name, std::move(result));
    }
}

void MergeUiObject(json::Value& target, const json::Value& overlay, std::size_t packPriority) {
    const bool hasUv = overlay.Find("uv") || overlay.Find("uv_size");
    for (const auto& [key, value] : overlay.ObjectOrEmpty()) {
        if (key == "modifications" || value.IsNull())
            continue;
        if (key == "texture" && hasUv) {
            // Keep the pack's texture candidate until the control has resolved its UV properties.
            target.Set(std::string(reference::packedTexturePrefix) + std::to_string(packPriority), value);
            continue;
        }
        auto* current = target.Find(key);
        if (current && current->IsObject() && value.IsObject())
            MergeUiObject(*current, value, packPriority);
        else
            target.Set(key, value);
    }
}

json::Value* FindNestedControl(json::Value& control, std::string_view path) {
    auto* current = &control;
    for (;;) {
        const auto slash = path.find('/');
        const auto name = path.substr(0, slash);
        auto* children = current->Find("controls");
        if (!children || !children->IsArray())
            return nullptr;

        current = nullptr;
        for (auto& child : children->As<json::Value::Array>()) {
            if (!child.IsObject() || child.ObjectOrEmpty().empty())
                continue;
            auto first =
                std::ranges::min_element(child.As<json::Value::Object>(), {}, &json::Value::Object::value_type::first);
            const std::string_view key = first->first;
            if (key.substr(0, key.find('@')) == name) {
                current = &first->second;
                break;
            }
        }
        if (!current || slash == std::string_view::npos)
            return current;
        path.remove_prefix(slash + 1);
    }
}
}

uint64_t UiLibrary::Stamp(const std::string& path) {
    std::error_code ec;
    const fs::directory_entry entry(path, ec);
    const auto time = entry.last_write_time(ec);
    if (ec)
        return 0;
    const uint64_t size = static_cast<uint64_t>(entry.file_size(ec));
    return static_cast<uint64_t>(time.time_since_epoch().count()) * 1315423911ull ^ size;
}

void UiLibrary::SetRoots(std::vector<std::string> r) {
    roots = std::move(r);
    packRoots = false;
}

void UiLibrary::SetPackRoots(std::vector<std::string> r) {
    roots = std::move(r);
    packRoots = true;
}

bool UiLibrary::Scan() {
    files.clear();
    namespaces.clear();
    parentLibrary.reset();
    documents.clear();
    globals.clear();
    archivedGlobals.assign(roots.size(), std::nullopt);
    globalsLoaded = false;
    globalsPath.clear();
    problems.clear();
    stamps.clear();
    watched.clear();
    watchedArchiveDirectories.clear();
    watchedJsonCount = 0;
    watchedArchiveCount = 0;

    Documents().RemoveUnused();
    std::unordered_map<std::string, std::string> fileNamespaces;
    std::vector<std::string> registered;
    std::unordered_set<std::string> registeredSet;
    const auto registerPath = [&](const std::string& rel) {
        if (registeredSet.insert(rel).second)
            registered.push_back(rel);
    };
    for (size_t r = roots.size(); r-- > 0;) {
        const fs::path root(roots[r]);
        const fs::path ui = packRoots ? root / "ui" : root;
        std::error_code ec;
        if (!fs::is_directory(root, ec)) {
            problems.push_back(root.string() + ": pack directory not found");
            continue;
        }
        const auto base = fs::weakly_canonical(root, ec);
        if (ec)
            continue;
        const auto withinPack = [&](const fs::path& path) {
            std::error_code canonicalError;
            const auto canonical = fs::weakly_canonical(path, canonicalError);
            const auto within = canonical.lexically_relative(base);
            return !canonicalError && !within.empty() && *within.begin() != "..";
        };
        watched.push_back(ui.string());
        std::vector<std::string> found;
        std::unordered_set<std::string> links;
        if (fs::is_directory(ui, ec)) {
            for (fs::recursive_directory_iterator it(ui, fs::directory_options::skip_permission_denied, ec),
                 end;
                 !ec && it != end; it.increment(ec)) {
                if (it->is_regular_file(ec) && it->path().extension() == ".json") {
                    // The iterator already yields descendants of ui. Only links need
                    // canonical relative resolution and their own containment check.
                    const bool link = it->is_symlink(ec);
                    const auto rel =
                        (link ? fs::relative(it->path(), root, ec) : it->path().lexically_relative(root))
                            .generic_string();
                    if (ec)
                        continue;
                    if (link)
                        links.insert(rel);
                    found.push_back(rel);
                }
            }
        }
        watchedJsonCount += found.size();
        std::unordered_set<std::string> loose(found.begin(), found.end());
        struct ArchiveMember {
            size_t archive;
            BrArchive::Entry entry;
        };
        std::vector<BrArchive> archives;
        std::unordered_map<std::string, ArchiveMember> members;
        if (packRoots) {
            const auto readArchive = [&](const fs::path& path, const std::string& prefix) {
                const auto name = path.string();
                stamps.emplace_back(name, Stamp(name));
                std::error_code archiveError;
                if (!fs::is_regular_file(path, archiveError))
                    return;
                if (!withinPack(path)) {
                    problems.push_back(name + ": path escapes resource pack");
                    return;
                }
                auto archive = BrArchive::Open(path);
                if (!archive) {
                    problems.push_back(name + ": invalid UI archive");
                    return;
                }
                for (const auto& [member, entry] : archive->Entries()) {
                    if (!member.ends_with(".json"))
                        continue;
                    const auto relative = prefix + member;
                    if (members.try_emplace(relative, ArchiveMember{archives.size(), entry}).second &&
                        !loose.contains(relative))
                        found.push_back(relative);
                }
                archives.push_back(std::move(*archive));
            };
            const auto archiveRoot = root / "__brarchive";
            readArchive(archiveRoot / "ui.brarchive", "ui/");
            const auto sections = archiveRoot / "ui";
            watchedArchiveDirectories.push_back(sections.string());
            VisitSectionArchives(sections, [&](const fs::path& path) {
                ++watchedArchiveCount;
                auto prefix = path.lexically_relative(archiveRoot);
                prefix.replace_extension();
                readArchive(path, prefix.generic_string() + '/');
            });
        }
        std::ranges::sort(found);
        // Bedrock's registry can use different casing from an actual file. Prefer exact
        // spelling, and permit a case-only match only when it is unambiguous.
        std::unordered_map<std::string, std::optional<std::string>> folded;
        for (const auto& path : found) {
            auto [it, inserted] = folded.try_emplace(FoldAscii(path), path);
            if (!inserted && it->second != path)
                it->second.reset();
        }
        const auto resolve = [&](const std::string& rel) -> std::optional<std::string> {
            std::error_code exactError;
            if (std::binary_search(found.begin(), found.end(), rel) ||
                fs::is_regular_file(root / rel, exactError))
                return rel;
            if (const auto it = folded.find(FoldAscii(rel)); it != folded.end())
                return it->second;
            return {};
        };
        const auto defs = ui / "_ui_defs.json";
        const auto global = ui / "_global_variables.json";
        const bool uiWithinPack = withinPack(ui);
        const auto plainFile = [&](const std::string& relative) {
            return uiWithinPack && loose.contains(relative) && !links.contains(relative);
        };
        const auto read = [&](const std::string& relative, std::string& out, bool checked = false) {
            const auto path = root / relative;
            if (checked && loose.contains(relative))
                return file::Read(path, out);
            std::error_code fileError;
            if (fs::is_regular_file(path, fileError))
                return (checked || withinPack(path)) && file::Read(path, out);
            const auto member = members.find(relative);
            return member != members.end() && archives[member->second.archive].Read(member->second.entry, out);
        };
        if (packRoots) {
            const auto member = members.find("ui/_global_variables.json");
            if (member != members.end()) {
                std::string text;
                if (archives[member->second.archive].Read(member->second.entry, text))
                    archivedGlobals[r] = std::move(text);
            }
        }
        // Share the watch timestamp with the parsed document. Re-statting after
        // parsing could also give the document a different snapshot from Changed().
        std::unordered_map<std::string_view, uint64_t> looseStamps;
        looseStamps.reserve(loose.size());
        for (const auto& rel : loose) {
            const auto path = (root / rel).string();
            const auto stamp = Stamp(path);
            stamps.emplace_back(path, stamp);
            looseStamps.emplace(rel, stamp);
        }
        std::vector<std::string> order;
        std::unordered_set<std::string> ordered;
        const auto add = [&](const std::string& path) {
            if (ordered.insert(path).second)
                order.push_back(path);
        };
        const auto foldedDefs = FoldAscii(defs.generic_string()),
                   foldedGlobal = FoldAscii(global.generic_string());
        const auto manifestPath = packRoots ? resolve("ui/_ui_defs.json") : std::nullopt;
        if (packRoots) {
            for (const auto& rel : registered)
                add(rel);
            if (manifestPath) {
                json::Value manifest;
                std::string text, error;
                if (!read(*manifestPath, text) || !json::Value::Parse(text, manifest, error)) {
                    problems.push_back(defs.string() + ": " + error);
                } else if (const auto* list = manifest.Find("ui_defs"); list && list->IsArray()) {
                    for (const auto& item : list->ArrayOrEmpty()) {
                        if (!item.IsString())
                            continue;
                        const fs::path p(item.StringOrEmpty());
                        const auto normalized = p.lexically_normal();
                        if (p.is_absolute() || p.has_root_name() ||
                            item.StringOrEmpty().find_first_of("\\:") != std::string::npos ||
                            item.StringOrEmpty().contains('\0') ||
                            normalized.empty() || *normalized.begin() == "..") {
                            problems.push_back(defs.string() + ": unsafe ui_defs path " +
                                               item.StringOrEmpty());
                            continue;
                        }
                        auto rel = normalized.generic_string();
                        add(rel);
                        registerPath(rel);
                        if (!resolve(rel) && !fileNamespaces.contains(rel))
                            problems.push_back(defs.string() + ": missing " + rel);
                    }
                } else
                    problems.push_back(defs.string() + ": expected ui_defs array");
            }
        }

        if (!manifestPath)
            for (const auto& rel : found) {
                add(rel);
                if (packRoots)
                    registerPath(rel);
            }
        std::unordered_set<std::string> processed;
        for (const auto& rel : order) {
            const auto actual = resolve(rel);
            if (!actual || !processed.insert(*actual).second)
                continue;
            const auto path = root / *actual;
            if (const auto folded = FoldAscii(path.generic_string());
                folded == foldedDefs || folded == foldedGlobal)
                continue;
            if (!plainFile(*actual) && !withinPack(path)) {
                problems.push_back(path.string() + ": path escapes resource pack");
                continue;
            }
            const auto name = path.string();
            const auto cached = looseStamps.find(*actual);
            const auto stamp = cached != looseStamps.end() ? cached->second : Stamp(name);
            if (cached == looseStamps.end() && !std::binary_search(found.begin(), found.end(), *actual))
                stamps.emplace_back(name, stamp);
            std::shared_ptr<const json::Value> doc;
            std::string text, error;
            if (!read(*actual, text, true) || !(doc = Documents().Parse(text, error)) || !doc->IsObject()) {
                problems.push_back(name + ": invalid UI document " + error);
                continue;
            }
            const auto* declared = doc->Find("namespace");
            std::string ns;
            if (declared && declared->IsString())
                ns = declared->StringOrEmpty();
            if (packRoots) {
                if (!declared || declared->IsNull())
                    ns = "_root";
                else if (declared->IsBool())
                    ns = declared->BoolOr() ? "true" : "false";
                auto [resource, first] = fileNamespaces.try_emplace(rel, ns);
                if (!first && declared && declared->IsObject())
                    resource->second.clear();
            } else {
                if (ns.empty()) {
                    auto inherited = fileNamespaces.find(rel);
                    if (inherited == fileNamespaces.end())
                        inherited = fileNamespaces.find(*actual);
                    if (inherited == fileNamespaces.end())
                        continue;
                    ns = inherited->second;
                }
                fileNamespaces[rel] = ns;
                fileNamespaces[*actual] = ns;
            }
            files.push_back({rel, name, r, stamp, ns, std::move(doc)});
        }
    }
    if (packRoots) {
        std::ranges::stable_sort(files, {}, &File::rel);
        for (auto& file : files)
            file.ns = fileNamespaces.at(file.rel);
    }
    for (size_t i = 0; i < files.size(); i++)
        namespaces[files[i].ns].files.push_back(i);
    if (packRoots)
        RegisterPackDefinitions();
    return !files.empty();
}

bool UiLibrary::Changed() const {
    for (const auto& s : stamps)
        if (Stamp(s.first) != s.second)
            return true;
    size_t count = 0;
    for (const std::string& root : watched) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec),
             end;
             !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec) && it->path().extension() == ".json")
                count++;
    }
    if (count != watchedJsonCount)
        return true;
    size_t archiveCount = 0;
    for (const auto& directory : watchedArchiveDirectories)
        VisitSectionArchives(directory, [&](const fs::path&) { ++archiveCount; });
    return archiveCount != watchedArchiveCount;
}

const Vars& UiLibrary::GlobalVariables() {
    if (!globalsLoaded) {
        globalsLoaded = true;
        for (size_t r = roots.size(); r-- > 0;) {
            const std::string path =
                (fs::path(roots[r]) / (packRoots ? "ui/_global_variables.json" : "_global_variables.json"))
                    .string();
            std::string text;
            if (!file::Read(path, text)) {
                if (r >= archivedGlobals.size() || !archivedGlobals[r])
                    continue;
                text = *archivedGlobals[r];
            }
            json::Value root;
            std::string error;
            if (!json::Value::ParseFirst(text, root, error)) {
                problems.push_back(path + ": " + error);
                continue;
            }
            for (const auto& member : root.ObjectOrEmpty())
                if (!member.first.empty() && member.first[0] == '$') {
                    std::string name = member.first;
                    const size_t bar = name.find('|');
                    const bool onlyDefault = bar != std::string::npos && name.substr(bar + 1) == "default";
                    if (bar != std::string::npos)
                        name = name.substr(0, bar);
                    if (!onlyDefault || !globals.contains(name))
                        globals[name] = member.second;
                }
        }
        for (const auto& [name, value] : nativeVars)
            globals.insert_or_assign(name, value);
        if (globalsObserver)
            globalsObserver(globals);
    }
    return globals;
}

void UiLibrary::LoadPackResource(std::vector<Def>& records, std::span<const File> layers) {
    std::map<std::string, Def, std::less<>> definitions;
    for (const auto& file : layers) {
        const auto index = static_cast<std::size_t>(&file - files.data());
        const auto& nsName = file.ns;
        const auto& doc = *file.document;

        // Unqualified overlay keys resolve against the definitions from the preceding pack.
        std::unordered_map<std::string, Def*> aliases;
        for (auto& [key, def] : definitions)
            aliases.insert_or_assign(SplitName(key), &def);

        using Member = json::Value::Object::value_type;
        std::vector<const Member*> members;
        for (const auto& member : doc.ObjectOrEmpty()) {
            if (member.first != "namespace" && member.second.IsObject())
                members.push_back(&member);
        }
        std::ranges::sort(members, {}, [](const Member* member) -> const std::string& {
            return member->first;
        });

        struct PendingArrayEdit {
            json::Value* root;
            const json::Value* modifications;
            std::string_view path;
            std::size_t depth;
        };

        std::vector<PendingArrayEdit> pending;
        std::unordered_map<Def*, json::Value*> edited;
        const auto writable = [&](Def& def) {
            auto [entry, inserted] = edited.try_emplace(&def, nullptr);
            if (inserted) {
                documents.push_back(*def.json);
                entry->second = &documents.back();
                def.json = entry->second;
                def.sourceFile = index;
            }
            return entry->second;
        };

        for (const auto* member : members) {
            const auto& [key, value] = *member;
            if (definitionFilter && !definitionFilter(nsName, file.rel, SplitName(key)))
                continue;
            const std::string_view path = key;
            const auto slash = path.find('/');
            const bool nested = &file != &layers.front() && slash != std::string_view::npos;
            const auto alias = aliases.find(std::string(path.substr(0, slash)));
            Def* def = alias == aliases.end() ? nullptr : alias->second;
            if (!def && !nested) {
                const auto existing = definitions.find(key);
                if (existing != definitions.end())
                    def = &existing->second;
            }
            if (!def) {
                if (!nested)
                    definitions.emplace(key, Def{&value, key, nsName, index});
                continue;
            }

            auto* root = writable(*def);
            auto* target = nested ? FindNestedControl(*root, path.substr(slash + 1)) : root;
            if (!target)
                continue;
            if (!target->IsObject()) {
                *target = value;
                continue;
            }

            MergeUiObject(*target, value, roots.size() - file.root);
            if (const auto* mods = value.Find("modifications"); mods && mods->IsArray()) {
                const auto depth = static_cast<std::size_t>(std::ranges::count(path, '/'));
                pending.push_back({root, mods, nested ? path.substr(slash + 1) : std::string_view{}, depth});
            }
        }

        // A parent's edits can remove or replace the control selected by a deeper path.
        std::ranges::stable_sort(pending, std::greater{}, &PendingArrayEdit::depth);
        for (const auto& edit : pending) {
            auto* target = edit.depth == 0 ? edit.root : FindNestedControl(*edit.root, edit.path);
            if (target)
                ApplyModifications(*target, *edit.modifications);
        }
    }

    for (auto it = definitions.rbegin(); it != definitions.rend(); ++it)
        records.push_back(std::move(it->second));
}

void UiLibrary::RegisterPackDefinitions() {
    std::vector<Def> definitions;
    const auto resources = std::span(files);
    for (std::size_t first = 0; first < resources.size();) {
        auto end = first + 1;
        while (end < resources.size() && resources[end].rel == resources[first].rel)
            ++end;
        LoadPackResource(definitions, resources.subspan(first, end - first));
        first = end;
    }

    using Name = std::pair<std::string, std::string>;

    struct InheritanceRecord {
        Name name;
        Name parent;
        const json::Value* properties;
        bool processed = false;
    };

    std::vector<InheritanceRecord> inheritance;
    inheritance.reserve(definitions.size());
    std::map<Name, std::vector<std::size_t>> candidates;
    for (const auto& definition : definitions) {
        std::string reference;
        Name name{definition.ns, SplitName(definition.key, &reference)};
        if (reference.starts_with('@'))
            reference.erase(0, 1);
        const auto dot = reference.find('.');
        Name parent{dot == std::string::npos || dot == 0 ? definition.ns : reference.substr(0, dot),
                    dot == std::string::npos ? reference : reference.substr(dot + 1)};
        candidates[name].push_back(inheritance.size());
        inheritance.push_back({std::move(name), std::move(parent), definition.json});
    }

    std::vector<std::size_t> visited(inheritance.size());
    for (std::size_t index = 0; index < inheritance.size(); ++index) {
        auto& root = inheritance[index];
        auto* current = &root;
        if (root.parent.second.empty())
            continue;

        root.processed = true;
        const std::size_t traversal = index + 1;
        visited[index] = traversal;
        json::Value assembled = *root.properties;
        while (current && !current->parent.second.empty()) {
            const auto group = candidates.find(current->parent);
            if (group == candidates.end())
                break;

            current = nullptr;
            for (const auto candidate : group->second) {
                if (visited[candidate] == traversal)
                    continue;
                visited[candidate] = traversal;
                const auto& parent = inheritance[candidate];
                for (const auto& [key, value] : parent.properties->ObjectOrEmpty()) {
                    if (!value.IsNull() && !assembled.Find(key))
                        assembled.Set(key, value);
                }
                // A parent whose properties are already resolved allows the next homonym to fill gaps.
                // Otherwise the loader follows its own parent chain.
                if (!parent.processed) {
                    current = &inheritance[candidate];
                    break;
                }
            }
        }

        if (assembled.ObjectOrEmpty().size() != root.properties->ObjectOrEmpty().size()) {
            documents.push_back(std::move(assembled));
            root.properties = &documents.back();
        }
    }

    for (std::size_t index = 0; index < definitions.size(); ++index) {
        auto& record = inheritance[index];
        auto& definition = definitions[index];
        // The published record carries properties only. A child reference cannot replay this inheritance.
        if (definition.key.find('$') == std::string::npos)
            definition.resolvedJson = record.properties;
        auto& ns = namespaces.at(definition.ns);
        ns.defs.try_emplace(std::move(record.name.second), std::move(definition));
    }
    for (auto& [name, ns] : namespaces)
        ns.loaded = true;
}

void UiLibrary::LoadNamespace(const std::string& nsName, Namespace& ns,
                              std::span<const std::size_t> entries) {
    ns.loaded = true;
    for (const auto index : entries) {
        const File& file = files[index];
        if (!file.document)
            continue;
        for (const auto& member : file.document->ObjectOrEmpty()) {
            if (member.first == "namespace" || !member.second.IsObject())
                continue;
            const std::string name = SplitName(member.first);
            if (definitionFilter && !definitionFilter(nsName, file.rel, name))
                continue;
            if (name.contains('/')) {
                const size_t slash = name.find('/');
                auto& list = ns.nested[name.substr(0, slash)];
                const std::string rest = name.substr(slash + 1);
                auto existing = std::ranges::find_if(list, [&](const auto& e) {
                    return e.first == rest;
                });
                if (existing != list.end())
                    existing->second = &member.second;
                else
                    list.emplace_back(rest, &member.second);
                continue;
            }

            Def def{&member.second, member.first, nsName, index};
            const auto* mods = member.second.Find("modifications");
            const auto existing = ns.defs.find(name);
            const bool sameFile =
                existing != ns.defs.end() && file.rel == files[existing->second.sourceFile].rel;
            const bool canMerge = !file.replaceDefinitions && existing != ns.defs.end() &&
                                  (!member.first.contains('@') || member.first == existing->second.key);
            if (sameFile && (canMerge || (mods && mods->IsArray()))) {
                json::Value merged = *existing->second.json;
                MergeUiObject(merged, member.second, roots.size() - file.root);
                if (mods && mods->IsArray())
                    ApplyModifications(merged, *mods);
                documents.push_back(std::move(merged));
                def.json = &documents.back();
                def.key = existing->second.key;
            } else if (mods && mods->IsArray() && existing != ns.defs.end()) {
                json::Value patched = *existing->second.json;
                ApplyModifications(patched, *mods);
                for (const auto& prop : member.second.ObjectOrEmpty())
                    if (prop.first != "modifications" && prop.first != "controls")
                        patched.Set(prop.first, prop.second);
                documents.push_back(std::move(patched));
                def.json = &documents.back();
                def.key = existing->second.key;
            } else if (canMerge) {
                json::Value merged = *existing->second.json;
                for (const auto& prop : member.second.ObjectOrEmpty())
                    merged.Set(prop.first, prop.second);
                documents.push_back(std::move(merged));
                def.json = &documents.back();
                def.key = existing->second.key;
            }
            ns.defs[name] = def;
        }
    }
}

std::shared_ptr<UiLibrary> UiLibrary::WithDocument(std::shared_ptr<UiLibrary> base, json::Value document) {
    const auto* nsValue = document.Find("namespace");
    if (!nsValue || !nsValue->IsString() || nsValue->StringOrEmpty().empty())
        throw std::invalid_argument("jsonui: document requires a namespace");
    const auto ns = nsValue->StringOrEmpty();
    auto result = std::make_shared<UiLibrary>();
    if (base) {
        result->roots = base->roots;
        result->files = base->files;
        result->namespaces = base->namespaces;
        result->globals = base->GlobalVariables();
        result->packRoots = base->packRoots;
        result->parentLibrary = std::move(base);
    }
    result->globalsLoaded = true;
    const auto shared = std::make_shared<const json::Value>(std::move(document));
    auto& space = result->namespaces[ns];
    space.files.push_back(result->files.size());
    result->files.push_back({"<editor>", "<editor>", 0, 0, ns, shared, true});
    if (result->packRoots) {
        const auto& editor = *shared;
        const bool shadowsPackDefinition = std::ranges::any_of(editor.ObjectOrEmpty(), [&](const auto& member) {
            return member.first != "namespace" && member.second.IsObject() &&
                   space.defs.contains(SplitName(member.first));
        });
        if (shadowsPackDefinition) {
            for (auto& [name, nameSpace] : result->namespaces)
                for (auto& [id, def] : nameSpace.defs)
                    def.resolvedJson = nullptr;
        }
        result->LoadNamespace(ns, space, std::span(space.files).last(1));
    } else {
        space.loaded = false;
        space.defs.clear();
        space.nested.clear();
    }
    return result;
}

std::vector<std::string> UiLibrary::References() {
    std::vector<std::string> result;
    for (auto& [name, ns] : namespaces) {
        if (!ns.loaded)
            LoadNamespace(name, ns, ns.files);
        for (const auto& [id, def] : ns.defs)
            result.push_back(name + "." + id);
    }
    std::ranges::sort(result);
    return result;
}

bool UiLibrary::DefinedBefore(const std::string& ns, size_t root) const {
    auto it = namespaces.find(ns);
    if (it == namespaces.end())
        return false;
    for (const size_t index : it->second.files)
        if (files[index].root < root)
            return true;
    return false;
}

const UiLibrary::Def* UiLibrary::Find(const std::string& ns, const std::string& name) {
    auto it = namespaces.find(ns);
    if (it == namespaces.end())
        return nullptr;
    if (!it->second.loaded)
        LoadNamespace(ns, it->second, it->second.files);
    auto def = it->second.defs.find(name);
    return def == it->second.defs.end() ? nullptr : &def->second;
}

const std::unordered_map<std::string, std::vector<std::pair<std::string, const json::Value*>>>*
UiLibrary::Nested(const std::string& ns) {
    auto it = namespaces.find(ns);
    if (it == namespaces.end())
        return nullptr;
    if (!it->second.loaded)
        LoadNamespace(ns, it->second, it->second.files);
    return it->second.nested.empty() ? nullptr : &it->second.nested;
}

}
