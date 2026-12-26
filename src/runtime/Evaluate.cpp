#include "jsonui/detail/LabelText.hpp"
#include "jsonui/detail/SelectionWheel.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiLayout.hpp"
#include "jsonui/detail/layout/BindingOrder.hpp"
#include "jsonui/detail/layout/Dimensions.hpp"
#include "jsonui/detail/layout/Evaluator.hpp"
#include "jsonui/detail/layout/WidgetVisuals.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <unordered_map>

namespace jsonui::engine::layout {
namespace {
std::vector<Collection> ExtendRows(const std::vector<Collection>& collections, Collection row) {
    std::vector<Collection> rows;
    rows.reserve(collections.size() + 1);
    rows.insert(rows.end(), collections.begin(), collections.end());
    rows.push_back(std::move(row));
    return rows;
}

void AppendEscaped(std::string& result, std::string_view value) {
    size_t start = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        const char* escape;
        switch (value[i]) {
        case '%':
            escape = "%25";
            break;
        case '|':
            escape = "%7C";
            break;
        case ':':
            escape = "%3A";
            break;
        case '\n':
            escape = "%0A";
            break;
        default:
            continue;
        }
        result.append(value.substr(start, i - start));
        result.append(escape, 3);
        start = i + 1;
    }
    result.append(value.substr(start));
}

std::string GeneratedKey(std::string_view scope, std::string_view kind, std::string_view name,
                         std::string_view identity) {
    std::string key;
    key.reserve(scope.size() + kind.size() + name.size() + identity.size() + 3);
    key.append(scope).append("|").append(kind).append(":");
    AppendEscaped(key, name);
    key += ':';
    AppendEscaped(key, identity);
    return key;
}
}

Collection Evaluator::Row(const std::string& name, int index) const {
    auto identity = data.CollectionIdentity(name, index);
    if (memoize)
        Record({.kind = EvalRead::Kind::CollectionIdentity, .index = index, .a = name, .b = identity});
    return {name, index, std::move(identity)};
}

Evaluator::Evaluator(const UiData& data, const UiServices& services) : data(data), services(services) {
}

bool Evaluator::Global(const std::string& name, json::Value& out) const {
    const bool found = ReadGlobal(name, out);
    if (memoize)
        Record({.kind = EvalRead::Kind::Global,
                .found = found,
                .a = name,
                .value = found ? out : json::Value()});
    return found;
}

bool Evaluator::ReadGlobal(const std::string& name, json::Value& out) const {
    if (!services.cacheHostReads)
        return data.Global(name, out);
    if (const auto it = globals.find(name); it != globals.end()) {
        if (!it->second)
            return false;
        out = *it->second;
        return true;
    }
    const bool found = data.Global(name, out);
    if (globals.size() < 4096)
        globals.emplace(name, found ? std::optional<json::Value>(out) : std::nullopt);
    return found;
}

int Evaluator::CollectionSize(const std::string& name) const {
    const int count = ReadCollectionSize(name);
    if (memoize)
        Record({.kind = EvalRead::Kind::CollectionSize, .index = count, .a = name});
    return count;
}

int Evaluator::ReadCollectionSize(const std::string& name) const {
    if (!services.cacheHostReads)
        return data.CollectionSize(name);
    if (const auto it = collectionSizes.find(name); it != collectionSizes.end())
        return it->second;
    const int count = data.CollectionSize(name);
    if (collectionSizes.size() < 4096)
        collectionSizes.emplace(name, count);
    return count;
}

void Evaluator::ResolveCycler(LNode& n) {
    const bool text = n.type == "label_cycler";
    if (!text && n.type != "image_cycler")
        return;
    n.cyclePage = n.cyclePages = 0;
    const auto* entries = n.Get(text ? "text_labels" : "images");
    if (!entries || !entries->IsArray())
        return;
    const auto valid = [text](const json::Value& entry) {
        if (text)
            return true;
        const auto* path = entry.Find("texture_path");
        return path && path->IsString() && !path->StringOrEmpty().empty();
    };
    n.cyclePages = static_cast<std::size_t>(std::ranges::count_if(entries->ArrayOrEmpty(), valid));
    if (n.cyclePages == 0)
        return;
    if (services.cyclerPages) {
        const auto page = services.cyclerPages->find(n.instanceKey);
        const bool found = page != services.cyclerPages->end();
        if (found)
            n.cyclePage = page->second % n.cyclePages;
        if (memoize)
            Record({.kind = EvalRead::Kind::Cycler,
                    .found = found,
                    .index = found ? static_cast<int>(page->second) : -1,
                    .a = n.instanceKey});
    }
    auto pages = entries->ArrayOrEmpty() | std::views::filter(valid);
    const auto& page = *std::next(pages.begin(), static_cast<std::ptrdiff_t>(n.cyclePage));
    if (text) {
        n.p.Set("text", json::Value(page.IsBool() ? (page.BoolOr() ? "true" : "false") : page.StringOr("")));
    } else {
        n.p.Set("texture", *page.Find("texture_path"));
        const auto* system = page.Find("texture_file_system");
        const auto provider = system ? system->StringOr("") : std::string();
        n.p.Set("texture_file_system",
                json::Value(provider.empty() ? std::string(default_texture_file_system) : provider));
    }
}

void Evaluator::ResolveWheelStates(LNode& wheel, const Vars* vars) const {
    const auto* states = wheel.Get("state_controls");
    if (!states)
        return;
    if (!states->IsArray()) {
        if (services.controlDiagnostics)
            services.controlDiagnostics->insert(wheel.src->ns + "." + wheel.src->path +
                                                ": state_controls must be an array");
        return;
    }
    std::vector<LNode*> queue{&wheel};
    bool visibilityChanged = false;
    std::unordered_map<std::string_view, LNode*> byName;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        auto* node = queue[i];
        byName.try_emplace(node->id, node);
        for (auto& child : node->kids)
            queue.push_back(child.get());
    }
    for (const auto& state : states->ArrayOrEmpty()) {
        const auto* name = state.Find("control_name");
        if (!name)
            continue;
        const auto resolved = ResolveValue(wheel, *name, vars);
        if (resolved.IsNull())
            continue;
        if (!resolved.IsString()) {
            if (services.controlDiagnostics)
                services.controlDiagnostics->insert(wheel.src->ns + "." + wheel.src->path +
                                           ": state_controls.control_name must be a string");
            continue;
        }
        if (resolved.StringOrEmpty().empty())
            continue;
        const auto art = byName.find(resolved.StringOrEmpty());
        if (art == byName.end()) {
            if (services.controlDiagnostics)
                services.controlDiagnostics->insert(wheel.src->ns + "." + wheel.src->path +
                                           ": UI control name could not be resolved: '" + resolved.StringOrEmpty() +
                                           "' (referenced by control '" + wheel.id + "')");
            continue;
        }
        if (!services.hostWidgetPresentation) {
            const bool visible = wheel.wheelSlice + 1 == static_cast<int>(wheel.wheelStates.size());
            visibilityChanged |= art->second->visible != visible;
            art->second->visible = visible;
        }
        wheel.wheelStates.push_back(art->second->id);
    }
    // Controls reused from the previous evaluation keep their measurement; one whose visibility
    // just changed here (and the controls around it) must be measured again.
    if (visibilityChanged)
        for (auto* node : queue)
            node->measured = false;
}

std::unique_ptr<LNode> Evaluator::InstantiateGridItem(LNode& grid, const std::vector<Collection>& collections,
                                                      const Vars* vars, bool parentVisible,
                                                      std::string_view generatedScope, int index) {
    const auto collection = grid.Str("collection_name");
    std::vector<Collection> extended;
    if (!collection.empty())
        extended = ExtendRows(collections, Row(collection, index));
    const auto& inner = extended.empty() ? collections : extended;
    const auto scope = collection.empty()
                           ? GeneratedKey(generatedScope, "grid", grid.id, std::to_string(index))
                           : std::string(generatedScope);
    return Instantiate(*grid.src->gridTemplate, inner, vars, grid.layer, grid.descendantAlpha, grid.enabled,
                       parentVisible && grid.visible, nullptr, false, scope);
}

void Evaluator::ResolvePageIndicators(LNode& n) {
    if (pageIndicators.empty())
        return;

    NameScope scope{activeScope, &n};
    ScopeGuard guard{activeScope, scope};

    struct RestoreRecording {
        LNode*& current;
        LNode* saved;
        ~RestoreRecording() { current = saved; }
    } restore{recording, std::exchange(recording, &n)};
    if (auto pending = pageIndicators.extract(&n); !pending.empty()) {
        const auto target = n.Str("cycler_manager_size_control_target");
        const auto findCycler = [&](const auto& self, const LNode& candidate,
                                    const LNode* skip) -> const LNode* {
            if (&candidate == skip)
                return nullptr;
            if ((candidate.type == "label_cycler" || candidate.type == "image_cycler") &&
                candidate.id == target)
                return &candidate;
            for (const auto& child : candidate.kids)
                if (const auto* found = self(self, *child, skip))
                    return found;
            return nullptr;
        };
        const LNode* cycler = nullptr;
        const LNode* visited = nullptr;
        for (auto* search = &scope; search && !cycler && !target.empty(); search = search->parent) {
            cycler = findCycler(findCycler, *search->owner, visited);
            visited = search->owner;
        }
        if (cycler) {
            n.cyclePage = cycler->cyclePage;
            n.cyclePages = std::min<std::size_t>(cycler->cyclePages, 16384);
            const auto current = n.Str("grid_item_when_current");
            const auto other = n.Str("grid_item_when_not_current");
            const auto presentPage = [&](const auto& self, LNode& part, bool selected, int& matches) -> void {
                if ((!current.empty() && part.id == current) || (!other.empty() && part.id == other)) {
                    part.visible = part.id == current ? selected : !selected;
                    ++matches;
                    return;
                }
                for (auto& child : part.kids) {
                    if (matches == 2)
                        break;
                    self(self, *child, selected, matches);
                }
            };
            const auto& build = pending.mapped();
            for (std::size_t i = 0; i < n.cyclePages; ++i) {
                auto cell = InstantiateGridItem(n, build.collections, &build.variables, build.parentVisible,
                                                build.generatedScope, static_cast<int>(i));
                if (!cell)
                    continue;
                cell->pageIndicatorSlot = static_cast<int>(i);
                int matches = 0;
                presentPage(presentPage, *cell, i == n.cyclePage, matches);
                n.kids.push_back(std::move(cell));
            }
        }
    }

    for (auto& child : n.kids) {
        ResolvePageIndicators(*child);
        n.hasArtworkAnimation |= child->hasArtworkAnimation;
    }
}

void Evaluator::ForgetSubtree(const LNode& child) {
    for (const auto& descendant : child.kids)
        ForgetSubtree(*descendant);
    if (auto output = siblingFactoryOutputs.extract(&child); !output.empty())
        for (const auto& descendant : output.mapped().children)
            ForgetSubtree(*descendant);
    fittedGrids.erase(&child);
    pageIndicators.erase(&child);
    if (auto* anim = services.anim) {
        anim->liveInstances.erase(detail::hashed_view(child.instanceKey));
        anim->evaluatedAnimationOwners.erase(detail::hashed_view(child.instanceKey));
    }
}

void Evaluator::AttachSiblingFactoryOutputs(LNode& owner) {
    if (siblingFactoryOutputs.empty())
        return;
    std::vector<const LNode*> factories;
    for (const auto& child : owner.kids)
        if (siblingFactoryOutputs.contains(child.get()))
            factories.push_back(child.get());
    for (std::size_t next = 0; next < factories.size(); ++next) {
        auto entry = siblingFactoryOutputs.extract(factories[next]);
        if (entry.empty())
            continue;
        auto& output = entry.mapped();
        for (auto& child : output.children) {
            if (siblingFactoryOutputs.contains(child.get()))
                factories.push_back(child.get());
            owner.hasArtworkAnimation |= child->hasArtworkAnimation;
            owner.kids.push_back(std::move(child));
        }
        ArrangeFactoryChildren(owner, output.children.size(), output.maximum, output.front);
    }
}

void Evaluator::ArrangeFactoryChildren(LNode& owner, std::size_t generated, int maximum, bool front) {
    auto& kids = owner.kids;
    const auto authored = kids.size() - generated;
    if (front)
        std::rotate(kids.begin(), kids.begin() + static_cast<std::ptrdiff_t>(authored), kids.end());
    std::size_t overflow = 0;
    if (maximum > 0 && kids.size() > static_cast<std::size_t>(maximum)) {
        overflow = kids.size() - static_cast<std::size_t>(maximum);
        const auto first = front ? kids.end() - static_cast<std::ptrdiff_t>(overflow) : kids.begin();
        const auto last = first + static_cast<std::ptrdiff_t>(overflow);
        for (auto child = first; child != last; ++child)
            ForgetSubtree(**child);
        kids.erase(first, last);
    }
    if (const auto fit = fittedGrids.find(&owner); fit != fittedGrids.end()) {
        fit->second.first = front ? kids.size() : authored - std::min(authored, overflow);
        if (maximum > 0)
            fit->second.limit = std::min(fit->second.limit, maximum - static_cast<int>(kids.size()));
    }
}

void Evaluator::FitGridChildren(LNode& grid, FittedGrid& fit, float width, float height) {
    if (fit.limit == 0)
        return;
    // Instantiate generated children inside the same ancestor scopes as authored children.
    std::vector<NameScope> ancestors;
    ancestors.reserve(fit.ancestors.size());
    NameScope* parent = nullptr;
    for (const auto* owner : std::views::reverse(fit.ancestors))
        parent = &ancestors.emplace_back(NameScope{parent, owner});
    NameScope scope{parent, &grid};
    ScopeGuard guard{activeScope, scope};
    struct RestoreRecording {
        LNode*& current;
        LNode* saved;
        ~RestoreRecording() { current = saved; }
    } restore{recording, std::exchange(recording, &grid)};
    const auto append = [&] {
        auto item = InstantiateGridItem(grid, fit.collections, &fit.variables, fit.parentVisible,
                                        fit.generatedScope, static_cast<int>(fit.count));
        if (!item)
            return false;
        ResolvePageIndicators(*item);
        if (!services.hostWidgetPresentation || services.hostWidgetAnimationState)
            ApplyWidgetVisuals(*item, services.hostWidgetPresentation);
        grid.kids.insert(grid.kids.begin() + static_cast<std::ptrdiff_t>(fit.first + fit.count), std::move(item));
        ++fit.count;
        return true;
    };
    if (fit.count == 0 && !append())
        return;
    auto& first = *grid.kids[fit.first];
    Measure(first, width, height, kUnknown, kUnknown, kUnknown, kUnknown);
    const bool vertical = GridVertical(grid);
    const float extent = vertical ? height : width;
    const float step = vertical ? first.h : first.w;
    const auto desired = static_cast<std::size_t>(
        std::isfinite(extent) && step > 0
            ? std::clamp(std::floor(extent / step), 1.f, static_cast<float>(fit.limit))
            : 1.f);
    if (fit.count > desired) {
        const auto start = grid.kids.begin() + static_cast<std::ptrdiff_t>(fit.first + desired);
        const auto end = grid.kids.begin() + static_cast<std::ptrdiff_t>(fit.first + fit.count);
        for (auto it = start; it != end; ++it)
            ForgetSubtree(**it);
        grid.kids.erase(start, end);
        fit.count = desired;
    }
    while (fit.count < desired && append()) {
    }
}

std::unique_ptr<LNode> Evaluator::Instantiate(const Node& node,
                                              const std::vector<Collection>& outerCollections,
                                              const Vars* factoryVars, int parentLayer, float inheritedAlpha,
                                              bool parentEnabled, bool parentVisible, const char* runtimeName,
                                              bool artwork, std::string_view generatedScope,
                                              const LNode* propertyBagOwner, const Vars* creationProperties) {
    LNode* const parentRecord = recording;
    const auto* bagOwner = propertyBagOwner ? propertyBagOwner : parentRecord;
    const auto inheritedBag = bagOwner ? bagOwner->childBag : nullptr;
    const auto inheritedCreation = bagOwner ? bagOwner->descendantCreationProperties : nullptr;
    if (instantiated >= 100000) {
        Volatile("instantiation limit");
        return nullptr;
    }
    ++instantiated;
    auto n = spare ? std::move(spare) : std::make_unique<LNode>();
    static std::atomic<std::uint64_t> stamps{0};
    n->stamp = stamps.fetch_add(1, std::memory_order_relaxed) + 1;
    n->src = &node;
    n->type = node.type;
    NoteType(n->type);
    n->id = runtimeName ? runtimeName : node.name;
    NoteId(n->id);
    n->widgetArtwork = artwork && (!services.hostWidgetPresentation ||
        (services.hostWidgetAnimationState && parentRecord &&
         (parentRecord->type == "button" || parentRecord->type == "toggle")));
    if (memoize) {
        if (!n->memo)
            n->memo = std::make_unique<NodeMemo>();
        auto& memo = *n->memo;
        memo.node = &node;
        memo.inheritedBag = inheritedBag;
        memo.parentLayer = parentLayer;
        memo.inheritedAlpha = inheritedAlpha;
        memo.parentEnabled = parentEnabled;
        memo.parentVisible = parentVisible;
        memo.artwork = artwork;
        memo.hasRuntimeName = runtimeName != nullptr;
        if (runtimeName)
            memo.runtimeName = runtimeName;
        memo.inheritedCreation = inheritedCreation;
        if (creationProperties)
            memo.creationProperties = *creationProperties;
        if (rewriteDepth >= 0)
            memo.escape = static_cast<std::uint8_t>(std::min(buildDepth + 1 - rewriteDepth, 254));
    }

    struct RecordGuard {
        LNode*& current;
        LNode* previous;
        int& depth;
        int& rewrite;
        int rewriteBefore;

        ~RecordGuard() {
            current = previous;
            --depth;
            rewrite = rewriteBefore;
        }
    } recordGuard{recording, parentRecord, ++buildDepth, rewriteDepth, rewriteDepth};

    recording = n.get();
    NameScope scope{activeScope, n.get()};
    ScopeGuard guard{activeScope, scope};
    // A control that is not kept still shaped its parent: its reads (an `ignored` expression, say)
    // decide whether the parent would come out the same next time.
    const auto drop = [&]() -> std::unique_ptr<LNode> {
        ++built;
        if (n->memo && parentRecord && parentRecord->memo) {
            auto& into = *parentRecord->memo;
            if (n->memo->absentState)
                into.reads.push_back({.kind = EvalRead::Kind::State, .a = n->instanceKey});
            if (n->memo->absentOverride)
                into.reads.push_back({.kind = EvalRead::Kind::Override, .a = n->instanceKey});
            into.animationReads |= n->memo->animationReads;
            into.fromRecord |= n->memo->fromRecord;
            std::ranges::move(n->memo->reads, std::back_inserter(into.reads));
            MergeVarReads(into, *n->memo);
            into.reusable = into.reusable && n->memo->reusable;
            into.escape = std::max(into.escape, ParentEscape(n->memo->escape));
            MergeViewSources(into, *n->memo, 1);
        }
        return nullptr;
    };
    const auto finish = [&]() -> std::unique_ptr<LNode> {
        ++built;
        if (n->memo) {
            freshNames.insert(n->id);
            if (node.name != n->id)
                freshNames.insert(node.name);
            n->memo->visible = n->visible;
            n->memo->paint = n->paint;
            if (parentRecord && parentRecord->memo)
                Keep(*parentRecord->memo, *n->memo);
        }
        return std::move(n);
    };

    // Only copy the inherited collection chain when this control changes it.
    std::optional<std::vector<Collection>> scoped;
    const auto extend = [&]() -> std::vector<Collection>& {
        if (!scoped)
            scoped.emplace(outerCollections);
        return *scoped;
    };
    if (const json::Value* cn = node.props.Find("collection_name");
        cn && cn->IsString() && !cn->StringOrEmpty().empty() && node.type != "grid") {
        if (outerCollections.empty() || outerCollections.back().name != cn->StringOrEmpty())
            extend().push_back(Row(cn->StringOrEmpty(), CollectionSize(cn->StringOrEmpty()) == 1 ? 0 : -1));
    }
    json::Value computedIndex;
    const json::Value* ci = node.props.Find("collection_index");
    if (ci && ci->IsString() && IsExpression(ci->StringOrEmpty()) &&
        EvalExpression(ci->StringOrEmpty(), {}, computedIndex))
        ci = &computedIndex;
    if (ci && ci->IsNumber()) {
        auto& chain = extend();
        std::string collection;
        if (const auto* cn = node.props.Find("collection_name"); cn && cn->IsString())
            collection = cn->StringOrEmpty();
        if (collection.empty())
            for (const auto& binding : node.bindings) {
                const auto* type = binding.Find("binding_type");
                const auto* name = binding.Find("binding_collection_name");
                if (type &&
                    (type->StringOr("") == "collection_details" ||
                     (chain.empty() && type->StringOrEmpty() == "collection")) &&
                    name && name->IsString()) {
                    collection = name->StringOrEmpty();
                    break;
                }
            }
        const int index = static_cast<int>(std::clamp(ci->NumberOr(), -1.0, 1048576.0));
        auto found = std::find_if(chain.rbegin(), chain.rend(), [&](const Collection& c) {
            return collection.empty() || c.name == collection;
        });
        if (found != chain.rend()) {
            const std::string name = found->name;
            chain.push_back(Row(name, index));
        } else if (!collection.empty()) {
            chain.push_back(Row(collection, index));
        }
    }
    const std::vector<Collection>& collections = scoped ? *scoped : outerCollections;
    if (!collections.empty()) {
        n->collection = collections.back().name;
        n->index = collections.back().index;
        for (auto it = collections.begin(); it != std::prev(collections.end()); ++it)
            n->outerCollectionRows.emplace_back(it->name, it->index);
    }

    const auto& path = node.path.empty() ? node.name : node.path;
    if (!generatedScope.empty() || !collections.empty()) {
        std::size_t bytes = path.size() + generatedScope.size();
        for (const auto& c : collections)
            bytes += c.name.size() + c.identity.size() + 8;
        n->instanceKey.reserve(bytes);
    }
    n->instanceKey = path;
    n->instanceKey += generatedScope;
    for (const auto& c : collections) {
        n->instanceKey += '|';
        AppendEscaped(n->instanceKey, c.name);
        n->instanceKey += ':';
        if (c.identity.empty())
            n->instanceKey += std::to_string(c.index);
        else {
            n->instanceKey += "id:";
            AppendEscaped(n->instanceKey, c.identity);
        }
        if (c.age > 0) {
            n->initialAnimationAge = c.age;
            n->animationAgeKeyed = !c.identity.empty();
        }
    }
    // Artwork visibility is separate from binding visibility: all state controls still
    // participate in binding evaluation, but only presented ones run their tracks.
    struct ArtworkScope {
        int& depth;
        bool& active;
        const int oldDepth;
        const bool oldActive;
        ~ArtworkScope() { depth = oldDepth; active = oldActive; }
    } artworkScope{artworkDepth, artworkAnimationActive, artworkDepth, artworkAnimationActive};
    if (memoize)
        n->memo->artworkActive = artworkAnimationActive; // as inherited (compared on reuse)
    if (n->widgetArtwork && services.anim) {
        ++artworkDepth;
        const bool presented = services.anim->activeWidgetArtwork.contains(n->instanceKey);
        artworkAnimationActive &= presented;
        if (memoize)
            Record({.kind = EvalRead::Kind::Artwork, .found = presented, .a = n->instanceKey});
    }
    if (memoize) {
        n->memo->age = n->initialAnimationAge;
        if (auto reused =
                TryReuse(n->instanceKey, node, factoryVars, parentLayer, inheritedAlpha, parentEnabled,
                         parentVisible, runtimeName, artwork,
                         n->animationAgeKeyed ? -1.0 : n->initialAnimationAge, inheritedCreation,
                         creationProperties)) {
            if (parentRecord && parentRecord->memo)
                Keep(*parentRecord->memo, *reused->memo);
            // Undo what was set above and is not set again for every control.
            auto& memo = *n->memo;
            memo.reads.clear();
            memo.runtimeName.clear();
            memo.creationProperties.reset();
            memo.escape = 0;
            n->collection.clear();
            n->index = -1;
            n->outerCollectionRows.clear();
            n->initialAnimationAge = 0;
            n->animationAgeKeyed = false;
            spare = std::move(n);
            return reused;
        }
    }
    // Private authored values win; missing/null private entries inherit the parent's
    // child bag. Host state and bindings are applied afterwards as usual.
    if (inheritedBag) {
        const auto* own = node.props.Find("property_bag");
        for (const auto& [key, value] : inheritedBag->ObjectOrEmpty()) {
            const auto* local = own ? own->Find(key) : nullptr;
            if (!local || local->IsNull())
                n->bag.Set(key, value);
        }
    }
    if (inheritedCreation)
        for (const auto& [key, value] : *inheritedCreation)
            n->bag.Set(key, value);
    n->descendantCreationProperties = inheritedCreation;
    if (creationProperties && !creationProperties->empty()) {
        auto properties = inheritedCreation ? std::make_shared<Vars>(*inheritedCreation) : std::make_shared<Vars>();
        for (const auto& [key, value] : *creationProperties)
            properties->insert_or_assign(key, value);
        n->descendantCreationProperties = std::move(properties);
    }
    if (services.controlProperties) {
        const auto* state = services.controlProperties(n->instanceKey);
        if (memoize && !state)
            n->memo->absentState = true;
        if (memoize && state) {
            EvalRead read{.kind = EvalRead::Kind::State, .a = n->instanceKey};
            read.vars = std::make_unique<const Vars>(*state);
            Record(std::move(read));
        }
        if (state) {
            for (const auto& [key, value] : *state)
                n->bag.Set(key, value);
        }
    }
    {
        auto& bag = n->bag.As<json::Value::Object>();
        bag.reserve(bag.size() + 3);
        for (const char* state : {"#focused", "#hovered", "#pressed"})
            if (!n->bag.Find(state))
                bag.emplace_back(state, json::Value(false));
    }

    for (auto it = collections.rbegin(); it != collections.rend(); ++it) {
        if (it->name != "chat_text_grid")
            continue;
        n->rawChatIndex = it->index;
        break;
    }
    std::optional<Vars> instanceVars;
    std::optional<VarLayer> instanceLayer;
    if (!node.conditionalVariables.empty()) {
        instanceVars.emplace();
        instanceLayer.emplace(*this, *instanceVars, factoryVars);
        for (const auto& condition : node.conditionalVariables) {
            const auto* requiresValue = condition.Find("requires");
            if (requiresValue && !Truthy(ResolveValue(*n, *requiresValue, &*instanceVars)))
                continue;
            for (const auto& [key, value] : condition.ObjectOrEmpty()) {
                if (!key.starts_with('$'))
                    continue;
                const auto split = key.find('|');
                const auto name = key.substr(0, split);
                if (split != std::string::npos && key.substr(split + 1) == "default" &&
                    FindVar(&*instanceVars, name))
                    continue;
                instanceVars->insert_or_assign(name, ResolveValue(*n, value, &*instanceVars));
            }
        }
    }
    const Vars* vars = instanceVars ? &*instanceVars : factoryVars;
    bool deferredView = false;
    for (const json::Value& b : node.bindings) {
        if (!b.IsObject() || !b.Find("binding_type") || b.Find("binding_type")->StringOr("") != "view")
            continue;
        if (!FindViewSource(*n, b, vars))
            deferredView = true;
    }
    const auto applyOverrides = [&] {
        if (services.controlOverrides) {
            const auto* values = services.controlOverrides(n->instanceKey);
            if (memoize && !values)
                n->memo->absentOverride = true;
            if (memoize && values) {
                EvalRead read{.kind = EvalRead::Kind::Override, .a = n->instanceKey};
                read.vars = std::make_unique<const Vars>(*values);
                Record(std::move(read));
            }
            if (values) {
                for (const auto& [key, value] : *values)
                    n->bag.Set(key, value);
            }
        }
    };
    // A toggle owns its state: the value a template puts in its property bag is not a starting state.
    if ((n->type == "toggle" || n->type == "dropdown") && !n->bag.Find("#toggle_state")) {
        const auto* initial = node.props.Find("toggle_default_state");
        n->bag.Set("#toggle_state", json::Value(initial && Truthy(ResolveValue(*n, *initial, vars))));
    }
    applyOverrides();
    ApplyBindings(*n, collections, vars, parentVisible);
    applyOverrides();
    MaterializeDefaults(*n, vars);
    // The label of a text field has an empty text, not a missing one, before anything is typed.
    if (const auto* own = n->IsLabel() ? node.props.Find("property_bag") : nullptr)
        if (const auto* field = own->Find("#property_field");
            field && field->StringOrEmpty().starts_with('#') && !n->bag.Find(field->StringOrEmpty()))
            n->bag.Set(field->StringOrEmpty(), json::Value(std::string()));
    ResolveProps(*n, vars);
    if (services.radioSelection && n->type == "toggle" && n->Bool("radio_toggle_group", false)) {
        const auto group = n->Str("toggle_name");
        if (!group.empty()) {
            int& next = radioIndices[group];
            const int before = next;
            const int forced = static_cast<int>(n->Num("toggle_group_forced_index", -1));
            const int index = forced >= 0 ? forced : next;
            next = std::max(next, index + 1);
            const auto found = services.radioSelection->find(group);
            if (memoize) {
                // The index depends on the toggles built before it: TryReuse checks the counter.
                n->memo->radioIn.emplace_back(group, before);
                n->memo->radioOut.emplace_back(group, next);
                Record({.kind = EvalRead::Kind::Radio,
                        .found = found != services.radioSelection->end(),
                        .index = found != services.radioSelection->end() ? found->second : -1,
                        .a = group});
            }
            const int selected = found != services.radioSelection->end()
                                     ? found->second
                                     : static_cast<int>(n->Num("toggle_group_default_selected", 0));
            n->bag.Set("#toggle_state", json::Value(index == selected));
            n->bag.Set("#toggle_index", json::Value(index));
        }
    }
    n->enabled = parentEnabled && n->Bool("enabled", true);

    if (const json::Value* ignored = n->p.Find("ignored"); ignored && Truthy(*ignored))
        return drop();

    bool visible = true;
    if (const json::Value* v = n->p.Find("visible"))
        visible = Truthy(*v) || (v->IsString() && v->StringOrEmpty().empty());

    if (const json::Value* v = n->bag.Find("#visible"))
        visible = Truthy(*v);

    if (artwork && !n->bag.Find("#visible")) {
        const auto* declared = node.props.Find("visible");
        if (declared && declared->IsBool() && !declared->BoolOr())
            visible = true;
    }
    n->visible = visible;
    // Keep the parent and its binding reads. A title change can activate
    // it on the next evaluation, without populating every inactive grid.
    // The control stays in the tree, so it is live: its binding records (which its memo points
    // to) must survive this evaluation like any other control's.
    if (node.deferDisabledPanel && !deferredView && !visible && !n->enabled && !artwork) {
        if (services.anim) {
            const detail::hashed_view key(n->instanceKey);
            if (n->memo)
                n->memo->keyHash = key.hash;
            services.anim->liveInstances.insert(key);
        }
        return finish();
    }
    ResolveCycler(*n);
    if (n->type == "selection_wheel" && !n->bag.Find("#hover_slice"))
        n->bag.Set("#hover_slice", json::Value(-1));
    if (services.anim) {
        const detail::hashed_view key(n->instanceKey);
        if (n->memo)
            n->memo->keyHash = key.hash;
        services.anim->liveInstances.insert(key);
        const bool destroyed =
            !services.anim->destroyed.empty() && services.anim->destroyed.contains(n->instanceKey);
        // Only dropped controls need an owned destroyed read. Retained nodes
        // are tested directly against the host's usually empty destroyed set.
        if (memoize && destroyed)
            Record({.kind = EvalRead::Kind::Destroyed, .found = destroyed, .a = n->instanceKey});
        if (destroyed) {
            services.anim->destroyedSeen.insert(n->instanceKey);
            // Still live, but the node goes away: keep its key somewhere that outlives it.
            services.anim->liveInstances.erase(key);
            services.anim->liveInstances.insert(
                detail::hashed_view(services.anim->liveStorage.emplace_back(n->instanceKey), key.hash));
            return drop();
        }
    }
    if (visible && parentVisible) {
        if (n->memo)
            n->memo->animationOwner = true;
        ApplyAnimations(*n, AnimKey(*n), vars);
    }

    n->layer = parentLayer + static_cast<int>(n->Num("layer", 0));
    float alpha = 1.0f;
    if (const json::Value* a = n->p.Find("alpha")) {
        if (a->IsNumber())
            alpha = static_cast<float>(a->NumberOr());
        else if (a->IsString() && !a->StringOrEmpty().empty() && a->StringOrEmpty()[0] == '@') {
            // An animated or host-driven alpha: the host override is a recorded read, a track is
            // recorded by RunTracked (volatile only while it runs).
            const auto override = services.alphaOverride
                                      ? services.alphaOverride(a->StringOrEmpty(), n->instanceKey)
                                      : std::nullopt;
            if (memoize)
                Record({.kind = EvalRead::Kind::Alpha, .a = a->StringOrEmpty(), .b = n->instanceKey,
                        .number = override});
            if (override) {
                alpha = *override;
            } else if (visible && parentVisible && artworkAnimationActive && services.anim && services.animDef) {
                std::unordered_map<std::string, json::Value> out;
                RunTracked(a->StringOrEmpty(), n->src->ns, AnimKey(*n) + "|" + a->StringOrEmpty(), n.get(),
                           out, vars);
                const auto it = out.find("alpha");
                alpha = it != out.end() && it->second.IsNumber() ? static_cast<float>(it->second.NumberOr())
                                                                 : 1.0f;
            } else {
                alpha = AnimatedAlpha(a->StringOrEmpty(), n->instanceKey);
            }
        }
    }
    if (const json::Value* a = n->bag.Find("#alpha"); a && a->IsNumber())
        alpha = static_cast<float>(a->NumberOr());
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    n->alpha = inheritedAlpha * alpha;
    const bool propagate = n->Bool("propagate_alpha", false) ||
                           (n->bag.Find("#propagateAlpha") && Truthy(*n->bag.Find("#propagateAlpha")));
    n->descendantAlpha = inheritedAlpha * (propagate ? alpha : 1.0f);
    if (n->memo) {
        n->memo->ownAlpha = alpha;
        n->memo->propagateAlpha = propagate;
        n->memo->ownLayer = n->layer - parentLayer;
    }

    if (n->IsLabel()) {
        n->text = ResolveText(*n, vars);
    } else if (n->type == "edit_box") {
        if (const auto* field = n->bag.Find("#property_field"); field && field->IsString())
            n->text = field->StringOrEmpty();
    }

    // Only explicitly authored child properties propagate; private properties never do.
    n->childBag = inheritedBag;
    if (const auto* declared = n->Get("property_bag_for_children"); declared && declared->IsObject() &&
        !declared->ObjectOrEmpty().empty()) {
        auto childBag = vars ? SubstituteVars(*declared, vars) : *declared;
        for (auto& [key, value] : childBag.As<json::Value::Object>()) {
            (void)key;
            if (value.IsString() && !value.IsLiteralString() && IsExpression(value.StringOrEmpty()) &&
                !UsesBindings(value.StringOrEmpty())) {
                json::Value evaluated;
                if (EvalExpression(value.StringOrEmpty(), {}, evaluated))
                    value = std::move(evaluated);
            }
        }
        if (inheritedBag) {
            for (const auto& [key, value] : inheritedBag->ObjectOrEmpty()) {
                const auto* local = childBag.Find(key);
                if (!local || local->IsNull())
                    childBag.Set(key, value);
            }
        }
        n->childBag = std::make_shared<const json::Value>(std::move(childBag));
    }

    auto addKid = [&](std::unique_ptr<LNode> kid) {
        if (kid) {
            n->hasArtworkAnimation |= kid->hasArtworkAnimation;
            n->kids.push_back(std::move(kid));
        }
    };
    const std::string gridCollection = n->type == "grid" ? n->Str("collection_name") : std::string();
    int cols = 1, rows = 1;
    if (!gridCollection.empty())
        GridDimensions(*n, cols, rows);
    const auto buildGridChild = [&](const Node& child, size_t index) {
        if (gridCollection.empty())
            return Instantiate(child, collections, vars, n->layer, n->descendantAlpha, n->enabled,
                               parentVisible && n->visible, nullptr, IsWidgetArtwork(*n, child.name),
                               generatedScope);
        LNode cell;
        if (const auto* position = child.props.Find("grid_position"))
            cell.p.Set("grid_position", ResolveValue(*n, *position, vars));
        size_t col = 0, row = 0;
        if (!GridCell(*n, cell, index, cols, rows, col, row))
            return std::unique_ptr<LNode>{};
        const auto slot = n->Str("grid_fill_direction") == "vertical" ? col * static_cast<size_t>(rows) + row
                                                                      : row * static_cast<size_t>(cols) + col;
        const auto inner = ExtendRows(collections, Row(gridCollection, static_cast<int>(slot)));
        return Instantiate(child, inner, vars, n->layer, n->descendantAlpha, n->enabled,
                           parentVisible && n->visible, nullptr, false, generatedScope);
    };
    // Widget visuals rewrite an edit box's text labels after layout (only while it has text), so
    // its children are never reused. Slider visuals rewrite their thumb unconditionally.
    const bool rewritesChildren = n->type == "edit_box";
    if (rewritesChildren) {
        ++widgetDepth;
        rewriteDepth = buildDepth; // restored when this control is done
    }

    struct DepthGuard {
        int& depth;
        bool active;

        ~DepthGuard() {
            if (active)
                --depth;
        }
    } depthGuard{widgetDepth, rewritesChildren};

    const auto childCount = node.children.size();
    n->kids.reserve(childCount);
    const auto& order = [&]() -> const std::vector<std::size_t>& {
        if (node.hasBindingPlan || childCount < 2)
            return node.childBindingOrder;
        auto [entry, inserted] = childOrders.try_emplace(&node);
        if (inserted)
            entry->second = ChildBindingOrder(node);
        return entry->second;
    }();
    if (!order.empty())
        scope.pendingChildren.resize(childCount);
    if (order.empty()) {
        for (std::size_t i = 0; i < childCount; ++i)
            addKid(buildGridChild(*node.children[i], i));
    } else {
        std::vector<std::unique_ptr<LNode>> built(childCount);
        for (const auto index : order) {
            scope.childIndex = index;
            built[index] = buildGridChild(*node.children[index], index);
            scope.pendingChildren[index] = built[index].get();
        }
        scope.pendingChildren.clear();
        for (auto& child : built)
            addKid(std::move(child));
    }
    if (deferredView) {
        ApplyBindings(*n, collections, vars, parentVisible);
        applyOverrides();
        MaterializeDefaults(*n, vars);
        ResolveProps(*n, vars, true);
        n->enabled = parentEnabled && n->Bool("enabled", true);

        if (n->IsLabel())
            n->text = ResolveText(*n, vars);
        bool nowVisible = true;
        if (const json::Value* v = n->p.Find("visible"))
            nowVisible = Truthy(*v) || (v->IsString() && v->StringOrEmpty().empty());
        if (const json::Value* v = n->bag.Find("#visible"))
            nowVisible = Truthy(*v);
        if (artwork && !n->bag.Find("#visible")) {
            const auto* declared = node.props.Find("visible");
            if (declared && declared->IsBool() && !declared->BoolOr())
                nowVisible = true;
        }
        n->visible = nowVisible;
    }

    if (node.gridTemplate && n->type == "grid_page_indicator") {
        Volatile("page indicator");
        pageIndicators.emplace(n.get(), PageIndicator{collections, FlattenVars(vars), std::string(generatedScope),
                                                       parentVisible});
    } else if (node.gridTemplate) {
        int cols = 0, rows = 0;
        GridDimensions(*n, cols, rows);
        const auto collection = n->Str("collection_name");
        const auto rescale = n->Str("grid_rescaling_type");
        const auto direction = n->Str("grid_fill_direction");
        const bool rescaling = rescale == "horizontal" || rescale == "vertical";
        const bool fitted = !rescaling && (direction == "horizontal" || direction == "vertical") &&
                            !node.props.Find("grid_dimension_binding");
        const int available = collection.empty() ? 16384 : std::clamp(CollectionSize(collection), 0, 16384);
        int count = std::min(cols * rows, available);
        if (rescaling) {
            const auto* limit = n->bag.Find("#maximum_grid_items");
            if (!limit || !limit->GetIf<std::int64_t>())
                limit = n->Get("maximum_grid_items");
            const auto* integer = limit ? limit->GetIf<std::int64_t>() : nullptr;
            const auto maxItems = integer ? std::clamp(*integer, std::int64_t{-1}, std::int64_t{16384}) : -1;
            if (collection.empty())
                count = static_cast<int>(std::max<std::int64_t>(0, maxItems));
            else
                count = maxItems < 0 ? available : std::min(static_cast<int>(maxItems), available);
        }
        if (fitted) {
            Volatile("fitted grid");
            FittedGrid fit{collections, FlattenVars(vars), std::string(generatedScope), {},
                           parentVisible, n->kids.size(), 0, available};
            for (const auto* outer = scope.parent; outer; outer = outer->parent)
                if (outer->owner)
                    fit.ancestors.push_back(outer->owner);
            fittedGrids.emplace(n.get(), std::move(fit));
        } else {
            n->kids.reserve(n->kids.size() + static_cast<std::size_t>(count));
            for (int i = 0; i < count; ++i)
                addKid(InstantiateGridItem(*n, collections, vars, parentVisible, generatedScope, i));
        }
    }
    if (!node.factoryControls.empty()) {
        std::string name = node.name;
        const auto* factory = FactoryConfig(n->p, n->type);
        const auto& config = factory ? *factory : n->p;
        const bool insertInParent = factory == &n->p && scope.parent && scope.parent->owner;
        // Its output lives in the parent: reuse it only together with the parent's subtree (the
        // parent is rebuilt whenever this control's factory read or any generated sibling changes).
        if (insertInParent)
            SiblingView();
        const auto& destination = insertInParent ? *scope.parent->owner : *n;
        const bool rowsVisible = parentVisible && (insertInParent || n->visible);
        if (factory && factory != &n->p)
            if (const auto* fn = factory->Find("name"); fn && fn->IsString())
                name = fn->StringOrEmpty();
        const auto* max = config.Find("max_children_size");
        const auto* integer = max ? max->GetIf<std::int64_t>() : nullptr;
        const int maximum = integer && *integer > 0 ? static_cast<int>(std::min<std::int64_t>(*integer, 16384)) : 0;
        const int limit = maximum > 0 ? std::min(maximum, 16384) : 16384;
        const auto* insertion = config.Find("insert_location");
        const bool front = insertion && insertion->IsString() && insertion->StringOrEmpty() == "front";
        const auto* templateName = config.Find("control_name");
        const bool cloneByName = templateName && templateName->IsString() && !templateName->StringOrEmpty().empty();
        const auto* copiedNames = config.Find("factory_variables");
        int generated = 0;
        SiblingFactoryOutput siblingOutput{{}, maximum, front};
        const auto addFactoryChild = [&](const FactoryControl& entry, const std::vector<Collection>& inner,
                                         const FactoryItem* request, const std::string& path,
                                         const char* runtimeName = nullptr) {
            const auto* supplied = request ? &request->vars : nullptr;
            std::optional<Vars> specialization;
            const Vars* itemVars = vars;
            if (node.factoryVariables) {
                const auto variant = [&]() -> Vars& {
                    if (!specialization)
                        specialization.emplace(*node.factoryVariables);
                    return *specialization;
                };
                if (supplied) {
                    for (const auto& [key, value] : *supplied)
                        if (key.starts_with('$') && !node.factoryVariables->contains(key))
                            variant().emplace(key, value);
                }
                if (copiedNames && copiedNames->IsArray())
                    for (const auto& name : copiedNames->ArrayOrEmpty())
                        if (name.IsString() && instanceVars && instanceVars->contains(name.StringOrEmpty()))
                            variant().insert_or_assign(name.StringOrEmpty(), instanceVars->at(name.StringOrEmpty()));
                itemVars = specialization ? &*specialization : node.factoryVariables.get();
            } else if (supplied && !cloneByName) {
                specialization.emplace(FlattenVars(vars));
                for (const auto& [key, value] : *supplied)
                    specialization->insert_or_assign(key, value);
                itemVars = &*specialization;
            }
            auto tmpl = entry.second;
            if (entry.deferred && specialization && services.specializedFactoryTemplate) {
                Volatile("specialized factory template");
                tmpl = services.specializedFactoryTemplate(*entry.deferred, *specialization);
                if (tmpl)
                    factoryVariants.push_back(tmpl);
            } else if (!tmpl && entry.deferred && services.factoryTemplate) {
                tmpl = services.factoryTemplate(*entry.deferred);
            }
            if (!tmpl)
                return false;
            ScopeGuard factoryScope{activeScope, insertInParent ? *scope.parent : scope};
            auto kid = Instantiate(*tmpl, inner, itemVars, destination.layer, destination.descendantAlpha,
                                   destination.enabled, rowsVisible, runtimeName, false, path,
                                   insertInParent ? (cloneByName ? n.get() : &destination) : nullptr,
                                   request ? &request->properties : nullptr);
            if (!kid)
                return true;
            // A generated sibling sits beside this control, not under it: what it reads above
            // itself is as far above this control.
            if (insertInParent && kid->memo && n->memo) {
                n->memo->escape = std::max(n->memo->escape, kid->memo->escape);
                MergeViewSources(*n->memo, *kid->memo, 0);
                n->memo->treeLookup = n->memo->treeLookup || kid->memo->treeLookup;
            }
            kid->ownedSource = std::move(tmpl);
            kid->fromFactory = true;
            ++generated;
            if (insertInParent)
                siblingOutput.children.push_back(std::move(kid));
            else
                addKid(std::move(kid));
            return true;
        };
        // A visibility-gated factory is deliberately unpopulated until its
        // collection-length binding has fired. Falling back to host-supplied
        // items here instantiates every inactive route in large server forms.
        const bool waitingForVisibility = !n->bag.Find("#collection_length") &&
            (!parentVisible || !n->visible) &&
            std::ranges::any_of(node.bindings, [](const json::Value& binding) {
                const auto* condition = binding.Find("binding_condition");
                const auto* target = binding.Find("binding_name_override");
                if (!target)
                    target = binding.Find("binding_name");
                return condition && condition->StringOrEmpty() == "visibility_changed" &&
                       target && target->StringOrEmpty() == "#collection_length";
            });
        bool expanded = waitingForVisibility;
        // Rows are created in order, and a full destination drops its oldest child for each new one.
        const auto firstKept = [&](int rows) {
            return maximum > 0 && !front ? std::max(0, rows - maximum) : 0;
        };
        if (const json::Value* count = n->bag.Find("#collection_length");
            count && count->IsNumber() && !std::isnan(count->NumberOr()) && node.factoryControls.size() == 1) {
            const std::string c = n->Str("collection_name");
            const int rows = static_cast<int>(std::clamp(count->NumberOr(), 0.0, 16384.0));
            const int first = firstKept(rows), total = std::min(rows, first + limit);
            expanded = true;
            for (int i = first; i < total; i++) {
                std::vector<Collection> inner;
                if (!collections.empty() && collections.back().name == c && collections.back().index < 0) {
                    inner = collections;
                    inner.back() = Row(c, i);
                } else if (!c.empty())
                    inner = ExtendRows(collections, Row(c, i));
                const auto scope = c.empty()
                                       ? GeneratedKey(generatedScope, "factory", name, std::to_string(i))
                                       : std::string(generatedScope);
                if (!addFactoryChild(node.factoryControls.front(), inner.empty() ? collections : inner,
                                     nullptr, scope))
                    break;
            }
        }
        if (const json::Value* ids = n->bag.Find("#collection_length"); ids && ids->IsArray()) {
            expanded = true;
            int index = 0;
            const int first = firstKept(static_cast<int>(ids->ArrayOrEmpty().size()));
            for (const json::Value& id : ids->ArrayOrEmpty()) {
                if (generated >= limit)
                    break;
                if (index < first) {
                    ++index;
                    continue;
                }
                if (id.IsString())
                    for (const auto& entry : node.factoryControls)
                        if (cloneByName || entry.first == id.StringOrEmpty()) {
                            std::vector<Collection> extended;
                            if (const std::string c = n->Str("collection_name"); !c.empty())
                                extended = ExtendRows(collections, Row(c, index));
                            const auto& inner = extended.empty() ? collections : extended;
                            const auto identity = inner.empty() || inner.back().identity.empty()
                                                      ? std::to_string(index)
                                                      : "id:" + inner.back().identity;
                            const auto scope =
                                GeneratedKey(generatedScope, "selector", name, id.StringOrEmpty() + ":" + identity);
                            addFactoryChild(entry, inner, nullptr, scope);
                            break;
                        }
                index++;
            }
        }
        if (!expanded) {
            std::unordered_map<std::string, size_t> occurrences;
            size_t ordinal = 0;
            const auto items = Factory(name);
            const auto listed = [&](const FactoryItem& item) {
                return cloneByName ? !node.factoryControls.empty()
                                   : std::ranges::any_of(node.factoryControls, [&](const auto& entry) {
                                         return entry.first == item.id;
                                     });
            };
            int skipped = firstKept(static_cast<int>(std::ranges::count_if(*items, listed)));
            for (const FactoryItem& item : *items) {
                const auto position = ordinal++;
                if (skipped > 0 && listed(item)) {
                    --skipped;
                    continue;
                }
                if (generated >= limit)
                    break;
                for (const auto& entry : node.factoryControls)
                    if (cloneByName || entry.first == item.id) {
                        std::vector<Collection> inner;
                        std::string rowIdentity = item.identity;
                        if (!item.collection.empty()) {
                            auto row = Row(item.collection, item.index);
                            if (!item.identity.empty())
                                row.identity = item.identity;
                            rowIdentity = row.identity;
                            row.age = item.age;
                            inner = ExtendRows(collections, std::move(row));
                        }

                        const auto logical = !rowIdentity.empty() ? "id:" + rowIdentity
                                             : !item.collection.empty()
                                                 ? "row:" + item.collection + ":" + std::to_string(item.index)
                                                 : "ordinal:" + std::to_string(position);
                        auto scope = GeneratedKey(generatedScope, "factory", name, item.id);
                        std::string occurrenceKey;
                        occurrenceKey.reserve(scope.size() + 1 + logical.size());
                        occurrenceKey.append(scope).append("|");
                        AppendEscaped(occurrenceKey, logical);
                        const auto duplicate = occurrences[std::move(occurrenceKey)]++;
                        scope = GeneratedKey(scope, "instance", logical, std::to_string(duplicate));
                        const char* runtimeName = name == "chat_item_factory" ? "chat_grid_item" : nullptr;
                        if (!item.name.empty())
                            runtimeName = item.name.c_str();
                        addFactoryChild(entry, inner.empty() ? collections : inner, &item, scope,
                                        runtimeName);
                        break;
                    }
            }
        }
        if (generated != 0) {
            if (insertInParent)
                siblingFactoryOutputs.emplace(n.get(), std::move(siblingOutput));
            else
                ArrangeFactoryChildren(*n, static_cast<std::size_t>(generated), maximum, front);
        }
    }
    AttachSiblingFactoryOutputs(*n);
    if (n->type == "selection_wheel") {
        // ResolveWheelStates sets its state controls' visibility after they were built; a reused
        // wheel would leave them with their build-time visibility.
        Volatile("selection wheel");
        const auto count = jsonui::detail::wheel_slice_count(n->p);
        n->wheelSlice = jsonui::detail::wheel_initial_slice(n->p, count);
        if (services.wheelSelections) {
            const auto found = services.wheelSelections->find(n->instanceKey);
            const bool selected = found != services.wheelSelections->end();
            if (selected)
                n->wheelSlice = found->second;
            if (memoize)
                Record({.kind = EvalRead::Kind::Wheel,
                        .found = selected,
                        .index = selected ? found->second : -1,
                        .a = n->instanceKey});
        }
        if (!n->enabled || n->wheelSlice < 0 || n->wheelSlice >= count)
            n->wheelSlice = -1;
        ResolveWheelStates(*n, vars);
    }
    return finish();
}
}

namespace jsonui::engine {
namespace {
// Fitted grids create their items while measuring, after their ancestors were flagged.
bool MarkArtworkAnimations(LNode& n) {
    for (auto& child : n.kids)
        n.hasArtworkAnimation |= MarkArtworkAnimations(*child);
    return n.hasArtworkAnimation;
}

// `previous`, when given, is the last tree for the same root; unchanged controls move out of it.
std::unique_ptr<LNode> Evaluate(const Node& root, const UiData& data, const UiServices& services, float guiW,
                                float guiH, bool memoize, std::unique_ptr<LNode>* previous,
                                std::size_t* reused, std::size_t* rebuilt = nullptr,
                                bool* keptLayout = nullptr, bool* scrollPlacementOnly = nullptr,
                                std::unique_ptr<RetainedLayout>* retained = nullptr) {
    layout::Evaluator evaluator(data, services);
    evaluator.EnableMemo(memoize);
    evaluator.retained = retained;
    if (AnimHost* host = services.anim) {
        host->epoch++;
        host->seenBindingRecs = 0;
        // The host can consume its live set between evaluations. Only keep the exact
        // views from this tree, including the original owner of duplicate keys.
        if (retained && *retained &&
            std::ranges::equal(host->liveInstances, (*retained)->instances, [](const auto& a, const auto& b) {
                return a.text.data() == b.text.data() && a.text.size() == b.text.size() && a.hash == b.hash;
            })) {
            evaluator.previousInstances.swap(host->liveInstances);
        } else {
            if (retained)
                retained->reset();
            host->liveInstances.clear();
        }
        host->liveStorage.clear();
        host->evaluatedAnimationOwners.clear();
        host->animating = false;
        host->observedEvents.clear();
        host->replayNeeded = false;
        evaluator.reopened = std::exchange(host->reopened, false);
        const std::string key = root.ns + "." + (root.path.empty() ? root.name : root.path);
        if (host->rootKey != key) {
            const bool switching = !host->rootKey.empty();
            host->rootKey = key;
            if (switching) {
                host->recs.clear();
                host->activeWidgetArtwork.clear();
                host->bindingRecs.clear();
                host->events.clear();
                host->eventSerials.clear();
                host->notifications = {};
            }
            host->Fire("screen.entrance_push");
        }
        host->destroyed.clear();
        host->destroyedSeen.clear();
        for (const auto& rec : host->recs)
            if (rec.second.finished && !rec.second.destroyName.empty())
                host->destroyed.insert(rec.second.destroyName);
    }
    if (previous) {
        const auto* host = services.anim;
        evaluator.mayKeepLayout = (*previous)->w == guiW && (*previous)->h == guiH &&
                                  !(*previous)->hasArtworkAnimation &&
                                  (!host || (host->activeWidgetArtwork.empty() && !host->events.contains("screen.exit_pop")));
        evaluator.PrepareReuse(*previous);
    }
    auto tree = evaluator.Instantiate(root, {}, nullptr, 0, 1.0f);
    if (tree)
        evaluator.ResolvePageIndicators(*tree);
    evaluator.EndReuse();
    if (reused)
        *reused = evaluator.reused;
    // Drops the tracks and binding records of controls that are gone.
    const auto retireRecords = [&] {
        AnimHost* host = services.anim;
        if (!host)
            return;
        for (auto it = host->recs.begin(); it != host->recs.end();)
            it = (it->second.seen != host->epoch &&
                  (!host->liveInstances.contains(std::string_view(it->second.ownerKey)) ||
                   host->evaluatedAnimationOwners.contains(std::string_view(it->second.ownerKey))) &&
                  (it->second.destroyName.empty() || !host->destroyedSeen.contains(it->second.destroyName)))
                     ? host->recs.erase(it)
                     : std::next(it);
        if (host->seenBindingRecs == host->bindingRecs.size())
            return;
        std::erase_if(host->bindingRecs, [&](const auto& entry) {
            // Controls of the new tree hold raw pointers to their records (NodeMemo::bindingRecs)
            // and refresh `seen` when their bindings run or when they are adopted, so a record
            // seen in this evaluation may belong to a control that is reused next time: never
            // free it. Freeing one left a dangling pointer that Adopt wrote through.
            return entry.second.seen != host->epoch &&
                   (!host->liveInstances.contains(
                        std::string_view(entry.first).substr(0, entry.second.ownerSize)) ||
                    host->epoch - entry.second.seen > 600);
        });
    };
    // Fitted grids create their items while measuring. Until then those look gone.
    const bool itemsPending = tree && evaluator.HasFittedGrids();
    if (!itemsPending)
        retireRecords();
    if (!tree)
        return nullptr;
    if (AnimHost* host = services.anim; host && host->events.contains("screen.exit_pop")) {
        std::unordered_set<std::string> visible;
        const auto visit = [&](const auto& self, const LNode& node) -> void {
            if (!node.visible)
                return;
            visible.insert(node.instanceKey);
            for (const auto& child : node.kids)
                self(self, *child);
        };
        visit(visit, *tree);
        for (auto& [key, rec] : host->recs)
            if (rec.transitionEvent == "screen.exit_pop" && !visible.contains(rec.ownerKey))
                rec.transitionUntil = host->now;
    }
    if (evaluator.keptLayout) {
        const bool changed = evaluator.hasScroll && evaluator.UpdateScrollPlacement();
        if (keptLayout)
            *keptLayout = !changed;
        if (scrollPlacementOnly)
            *scrollPlacementOnly = changed;
        return tree;
    }
    const bool presentsArtwork = !services.hostWidgetPresentation || services.hostWidgetAnimationState;
    if (presentsArtwork)
        layout::ApplyWidgetVisuals(*tree, services.hostWidgetPresentation);
    evaluator.Measure(*tree, guiW, guiH, layout::kUnknown, layout::kUnknown, layout::kUnknown,
                      layout::kUnknown, true);
    if (itemsPending) {
        MarkArtworkAnimations(*tree);
        retireRecords();
    }
    if (auto* host = services.anim;
        host && presentsArtwork && (tree->hasArtworkAnimation || !host->activeWidgetArtwork.empty())) {
        AnimHost::KeySet active;
        const auto collect = [&](const auto& self, const LNode& n) -> void {
            if (!n.visible || !n.paint || !n.hasArtworkAnimation)
                return;
            if (n.widgetArtwork)
                active.insert(n.instanceKey);
            for (const auto& child : n.kids)
                self(self, *child);
        };
        collect(collect, *tree);
        if (active != host->activeWidgetArtwork) {
            host->activeWidgetArtwork = std::move(active);
            host->replayNeeded = true;
            host->animating = true;
        }
    }
    if (rebuilt)
        *rebuilt = evaluator.built;
    if (evaluator.hasTooltip)
        evaluator.LayoutTooltips(*tree, guiW, guiH);
    tree->w = guiW;
    tree->h = guiH;
    evaluator.Place(*tree, 0, 0);
    if (evaluator.hasScroll)
        evaluator.FitScrollbars(*tree);
    if (evaluator.hasSlider && !services.hostWidgetPresentation)
        evaluator.FitSliders(*tree);
    if (tree->memo)
        tree->memo->simplePlacement = !evaluator.hasScroll && !evaluator.hasTooltip;
    return tree;
}
}

std::uint64_t EvaluationCache::Digest() {
    if (!digest_)
        digest_ = tree_ ? LayoutDigest(*tree_) : 0;
    return *digest_;
}

std::uint64_t LayoutDigest(const LNode& root) {
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&](std::uint64_t v) {
        h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    };
    const auto f = [&](float v) {
        mix(std::bit_cast<std::uint32_t>(v));
    };
    const auto str = [&](std::string_view s) {
        mix(detail::fast_string_hash{}(s));
    };
    const auto visit = [&](const auto& self, const LNode& n) -> void {
        mix(n.stamp);
        mix((n.visible ? 1u : 0u) | (n.paint ? 2u : 0u) | (n.enabled ? 4u : 0u) | (n.scrollGesture ? 8u : 0u) |
            (n.scrollGestureMotion ? 16u : 0u) | (n.touchScrollbar ? 32u : 0u) | (n.scrollContent ? 64u : 0u) |
            (n.scrollHorizontal ? 128u : 0u) | (n.sliderVertical ? 256u : 0u));
        if (!n.visible || (n.alpha <= 0 && n.descendantAlpha <= 0))
            return;
        for (float v : {n.x, n.y, n.w, n.h, n.ax, n.ay, n.alpha, n.descendantAlpha, n.scrollTrackTop,
                        n.scrollTrackHeight, n.scrollMax, n.scrollTrackX, n.scrollTrackWidth, n.scrollOffset,
                        n.scrollRange, n.scrollViewportLength, n.sliderStart, n.sliderEnd, n.textWidth,
                        n.textMeasureWrap})
            f(v);
        for (float v : n.sliderThumb)
            f(v);
        f(n.sliderProgressRatio.value_or(-1.f));
        if (n.nineSliceOverride)
            for (float v : *n.nineSliceOverride)
                f(v);
        mix(static_cast<std::uint64_t>(n.layer));
        mix(n.cyclePage);
        mix(static_cast<std::uint64_t>(n.wheelSlice));
        mix(static_cast<std::uint64_t>(n.textLines));
        str(n.text);
        mix(n.lines.size());
        for (const auto& line : n.lines)
            str(line);
        mix(n.kids.size());
        for (const auto& kid : n.kids)
            self(self, *kid);
    };
    visit(visit, root);
    return h;
}

std::unique_ptr<LNode> EvaluateTree(const Node& root, const UiData& data, const UiServices& services,
                                    float guiW, float guiH) {
    return Evaluate(root, data, services, guiW, guiH, false, nullptr, nullptr);
}

const LNode* EvaluateTree(const Node& root, const UiData& data, const UiServices& services,
                          EvaluationCache& cache, float guiW, float guiH) {
    const std::string rootKey = root.ns + "." + (root.path.empty() ? root.name : root.path);
    // Binding records (and the pointers memos keep to them) are dropped when the host switches
    // screens; anything else that changes the meaning of a reused control resets too.
    const bool fresh = cache.root_ != &root || cache.generation_ != services.contentGeneration ||
                       cache.anim_ != services.anim || (services.anim && services.anim->rootKey != rootKey) ||
                       cache.rootKey_ != rootKey || cache.guiScale_ != services.guiScale ||
                       cache.hostPresentation_ != services.hostWidgetPresentation ||
                       cache.hostAnimations_ != services.hostWidgetAnimationState;
    if (fresh)
        cache.Reset();
    cache.root_ = &root;
    cache.generation_ = services.contentGeneration;
    cache.guiScale_ = services.guiScale;
    cache.hostPresentation_ = services.hostWidgetPresentation;
    cache.hostAnimations_ = services.hostWidgetAnimationState;
    cache.keptLayout = cache.scrollPlacementOnly = false;
    cache.anim_ = services.anim;
    cache.rootKey_ = rootKey;
    auto previous = std::move(cache.tree_);
    std::size_t reused = 0;
    std::size_t rebuilt = 0;
    cache.tree_ = Evaluate(root, data, services, guiW, guiH, true, previous ? &previous : nullptr, &reused,
                           &rebuilt, &cache.keptLayout, &cache.scrollPlacementOnly, &cache.retained_);
    if (cache.retainRetired && previous)
        cache.retired_.push_back(std::move(previous));
    if (!cache.keptLayout) {
        cache.retained_.reset();
        cache.digest_.reset();
    }
    cache.reusedControls = reused;
    cache.rebuiltControls = rebuilt;
    cache.volatileReasons.clear();
    if (cache.collectVolatileReasons && cache.tree_ && !cache.keptLayout) {
        std::unordered_map<std::string, std::size_t> counts;
        const auto visit = [&](const auto& self, const LNode& n) -> void {
            if (n.memo && !n.memo->adopted && n.memo->volatileReason) {
                ++counts[n.memo->volatileReason];
                static const bool keys = std::getenv("JSONUI_DEBUG_VOLATILE") != nullptr;
                if (keys)
                    std::fprintf(stderr, "volatile %s: %s\n", n.memo->volatileReason, n.instanceKey.c_str());
            }
            for (const auto& kid : n.kids)
                self(self, *kid);
        };
        visit(visit, *cache.tree_);
        cache.volatileReasons.assign(counts.begin(), counts.end());
        std::ranges::sort(cache.volatileReasons, std::greater{}, &std::pair<std::string, std::size_t>::second);
    }
    return cache.tree_.get();
}
}
