// Incremental evaluation: every control remembers the host reads that shaped it. The next
// evaluation asks the host the same questions; where every answer (and every input from the
// parent) is unchanged, the previous control and its whole subtree move into the new tree instead
// of being rebuilt.
#include "jsonui/detail/layout/Evaluator.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <span>

namespace jsonui::engine::layout {
namespace {

bool SameItems(const std::vector<FactoryItem>& a, const std::vector<FactoryItem>& b) {
    return std::ranges::equal(a, b, [](const FactoryItem& x, const FactoryItem& y) {
        return x.id == y.id && x.collection == y.collection && x.index == y.index &&
               x.identity == y.identity && (!x.identity.empty() || x.age == y.age) && x.vars == y.vars && x.properties == y.properties &&
               x.name == y.name;
    });
}

bool SameVars(const Vars* now, const Vars* then) {
    return now ? then && *now == *then : !then;
}

// Placement results of the previous frame; Place and the fit passes compute them again. Measured
// sizes are kept: Measure returns them unchanged when called with the same inputs, so an unchanged
// subtree is not measured again either.
void ResetLayout(LNode& n) {
    n.visible = n.memo->visible;
    n.paint = n.memo->paint;
    n.x = n.y = n.ax = n.ay = 0;
    n.scrollTrackTop = n.scrollTrackHeight = n.scrollMax = 0;
    n.scrollTrackX = n.scrollTrackWidth = 0;
    n.scrollOffset = n.scrollRange = 0;
    n.scrollGesture = n.scrollGestureMotion = n.touchScrollbar = false;
    n.scrollViewportLength = 0;
    n.scrollClipSource = nullptr;
    n.scrollViewport = n.scrollContent = n.scrollHorizontal = false;
    n.sliderStart = n.sliderEnd = 0;
    n.sliderThumb = {};
    n.sliderVertical = false;
    n.sliderProgressRatio.reset();
    // Hidden labels must expose no old lines. Save them privately until
    // Place confirms that the label is visible and its dimensions match.
    if (n.memo->wrap && !n.lines.empty())
        n.memo->wrap->lines = std::move(n.lines);
    n.lines.clear();
}

// Appends what `into` does not have yet. The entries of `from` differ from each other already.
template <class T> void AddMissing(std::vector<T>& into, const std::vector<T>& from) {
    const auto known = into.size();
    for (const auto& entry : from) {
        const std::span before(into.data(), known);
        if (std::ranges::find(before, entry) == before.end())
            into.push_back(entry);
    }
}

bool CanIndex(const UiServices& services) {
    return services.cacheHostReads && services.hostWidgetPresentation && !services.hostWidgetAnimationState &&
           !services.controlProperties && !services.controlOverrides &&
           (!services.anim || services.anim->destroyed.empty());
}

// Only collapse reads with identical keys and answers. The host still supplies
// every distinct value each frame, including missing bindings that may appear.
struct ReadHash {
    std::size_t operator()(const EvalRead* r) const {
        return detail::fast_string_hash{}(r->a) ^ (detail::fast_string_hash{}(r->b) << 1) ^
               static_cast<std::size_t>(r->index);
    }
};

struct SameRead {
    bool operator()(const EvalRead* a, const EvalRead* b) const {
        return a->kind == b->kind && a->index == b->index && a->a == b->a && a->b == b->b;
    }
};

using ReadSet = std::unordered_set<const EvalRead*, ReadHash, SameRead>;

void AppendReads(const NodeMemo& memo, ReadSet& seen, std::vector<const EvalRead*>& reads) {
    for (const auto& read : memo.reads) {
        if (read.kind == EvalRead::Kind::Global || read.kind == EvalRead::Kind::CollectionValue) {
            const auto [it, inserted] = seen.insert(&read);
            if (!inserted && (*it)->found == read.found && (!read.found || (*it)->value == read.value))
                continue;
        }
        reads.push_back(&read);
    }
}

bool HasExternalDimensions(const LNode& grid) {
    const auto* binding = grid.Get("grid_dimension_binding");
    return binding && binding->IsString() && !grid.bag.Find(binding->StringOrEmpty());
}

template <class Visit> void VisitChildren(LNode& n, bool ordered, Visit&& visit) {
    // Children were built in binding order, usually the same as their order in the tree.
    const auto rank = [](const auto& k) {
        return k->memo->buildRank;
    };
    if (!ordered || std::ranges::is_sorted(n.kids, {}, rank)) {
        for (auto& kid : n.kids)
            visit(*kid);
    } else {
        std::vector<LNode*> kids;
        kids.reserve(n.kids.size());
        for (auto& kid : n.kids)
            kids.push_back(kid.get());
        std::ranges::sort(kids, {}, rank);
        for (LNode* kid : kids)
            visit(*kid);
    }
}

std::unique_ptr<SubtreeIndex> IndexSubtree(LNode& root, std::size_t count, bool animated) {
    auto index = std::make_unique<SubtreeIndex>();
    index->controls = count;
    ReadSet seen;
    const auto visit = [&](const auto& self, LNode& node, bool visible) -> bool {
        // These controls require per-frame bookkeeping in PrepareReuse.
        if (node.type == "scroll_view" || node.type == "tooltip_trigger" || node.type == "slider" ||
            node.type == "grid_page_indicator" || node.scrollContent || node.scrollViewport ||
            node.scrollMax > 0)
            return false;
        if (node.type == "grid") {
            if (HasExternalDimensions(node))
                return false;
            index->hasGrid = true;
        }
        // Ordinary placement can hide a visible child, but cannot expose one
        // hidden at instantiation. The latter stays in its reset state.
        visible = visible && node.memo->visible;
        if (visible)
            index->placed.push_back(&node);
        if (!node.id.empty())
            index->ids[detail::fast_string_hash{}(node.id) % index->ids.size()] = true;
        for (auto& kid : node.kids) {
            // Keep at most one index along any path through the tree.
            kid->memo->subtree.reset();
            if (!self(self, *kid, visible))
                return false;
        }
        AppendReads(*node.memo, seen, index->reads);
        return true;
    };
    if (!visit(visit, root, true))
        return nullptr;
    if (animated) {
        // Duplicate keys retain the first owner in binding order, which can
        // differ from the document order used to validate dependencies.
        index->instances.reserve(count);
        const auto collect = [&](const auto& self, LNode& n) -> void {
            index->instances.emplace_back(n.instanceKey, n.memo->keyHash);
            if (n.memo->animationReads || !n.memo->bindingRecs.empty())
                index->tracked.push_back(&n);
            VisitChildren(n, true, [&](LNode& child) {
                self(self, child);
            });
        };
        collect(collect, root);
    }
    return index;
}

std::unique_ptr<RetainedLayout> IndexLayout(LNode& root, std::size_t count, const AnimHost* host) {
    auto index = std::make_unique<RetainedLayout>();
    index->controls = count;
    if (host)
        index->instances.assign(host->liveInstances.begin(), host->liveInstances.end());
    ReadSet seen;
    const auto visit = [&](const auto& self, LNode& n) -> void {
        const auto& memo = *n.memo;
        if (host && (memo.animationReads || !memo.bindingRecs.empty()))
            index->tracked.push_back(&n);
        for (auto& kid : n.kids)
            self(self, *kid);
        AppendReads(memo, seen, index->reads);
    };
    visit(visit, root);
    return index;
}

} // namespace

void Evaluator::Record(EvalRead read) const {
    if (memoize && recording && recording->memo) {
        recording->memo->animationReads |= read.kind == EvalRead::Kind::Animation;
        recording->memo->reads.push_back(std::move(read));
    }
}

void Evaluator::Volatile(const char* reason) const {
    if (memoize && recording && recording->memo) {
        auto& memo = *recording->memo;
        if (memo.reusable || !memo.volatileReason)
            memo.volatileReason = reason;
        memo.reusable = false;
    }
}

void Evaluator::SiblingView() const {
    if (memoize && recording && recording->memo)
        recording->memo->escape = std::max<std::uint8_t>(recording->memo->escape, 1);
}

void Evaluator::TreeView() const {
    if (memoize && recording && recording->memo)
        recording->memo->escape = NodeMemo::kEscapeRoot;
}

bool Evaluator::CollectionValue(const std::string& collection, int index, const std::string& binding,
                                json::Value& out) const {
    const bool found = data.CollectionValue(collection, index, binding, out);
    if (memoize)
        Record({.kind = EvalRead::Kind::CollectionValue,
                .found = found,
                .index = index,
                .a = collection,
                .b = binding,
                .value = found ? out : json::Value()});
    return found;
}

FactoryItems Evaluator::ReadFactory(const std::string& name) const {
    if (services.cacheHostReads)
        if (const auto it = factories.find(name); it != factories.end())
            return it->second;
    auto items = std::make_shared<const std::vector<FactoryItem>>(data.Factory(name));
    if (services.cacheHostReads && factories.size() < 64)
        factories.emplace(name, items);
    return items;
}

FactoryItems Evaluator::Factory(const std::string& name) const {
    auto items = ReadFactory(name);
    if (memoize)
        Record({.kind = EvalRead::Kind::Factory, .a = name, .items = items});
    return items;
}

bool Evaluator::Requery(const EvalRead& read) const {
    using Kind = EvalRead::Kind;
    switch (read.kind) {
    case Kind::Global: {
        // Comparing a cached string/array directly avoids copying it into a temporary per binding.
        if (services.cacheHostReads)
            if (const auto it = globals.find(read.a); it != globals.end())
                return it->second.has_value() == read.found && (!read.found || *it->second == read.value);
        json::Value value;
        const bool found = ReadGlobal(read.a, value);
        return found == read.found && (!found || value == read.value);
    }
    case Kind::CollectionValue: {
        json::Value value;
        const bool found = data.CollectionValue(read.a, read.index, read.b, value);
        return found == read.found && (!found || value == read.value);
    }
    case Kind::CollectionSize:
        return ReadCollectionSize(read.a) == read.index;
    case Kind::CollectionIdentity:
        return data.CollectionIdentity(read.a, read.index) == read.b;
    case Kind::Factory:
        return SameItems(*ReadFactory(read.a), *read.items);
    case Kind::State:
        return SameVars(services.controlProperties ? services.controlProperties(read.a) : nullptr, read.vars.get());
    case Kind::Override:
        return SameVars(services.controlOverrides ? services.controlOverrides(read.a) : nullptr, read.vars.get());
    case Kind::Alpha:
        return (services.alphaOverride ? services.alphaOverride(read.a, read.b) : std::nullopt) ==
               read.number;
    case Kind::Destroyed:
        return (services.anim && services.anim->destroyed.contains(read.a)) == read.found;
    case Kind::Radio: {
        const auto* selection = services.radioSelection;
        const auto it = selection ? selection->find(read.a) : decltype(selection->end()){};
        const bool found = selection && it != selection->end();
        return found == read.found && (!found || it->second == read.index);
    }
    case Kind::Animation: {
        const AnimHost* host = services.anim;
        if (!host)
            return false;
        const auto rec = host->recs.find(read.a);
        if (rec == host->recs.end())
            return false;
        const auto& r = rec->second;
        if (r.finished != read.found || r.started != (read.index != 0) ||
            read.track->serials != std::array<std::uint64_t, 4>{r.playSerial, r.resetSerial, r.headPlaySerial, r.step})
            return false;
        // No event fired since the read was made: nothing the track consults can have changed.
        if (host->nextEventSerial == read.track->epoch)
            return true;
        return std::ranges::all_of(read.track->events, [&](const auto& event) {
            const auto it = host->eventSerials.find(event.first);
            return (it == host->eventSerials.end() ? 0 : it->second) == event.second;
        });
    }
    case Kind::Cycler: {
        const auto* pages = services.cyclerPages;
        const auto it = pages ? pages->find(read.a) : decltype(pages->end()){};
        const bool found = pages && it != pages->end();
        return found == read.found && (!found || it->second == static_cast<std::size_t>(read.index));
    }
    case Kind::BindingRec: {
        if (!services.anim)
            return false;
        const auto it = services.anim->bindingRecs.find(
            read.keyHash ? detail::hashed_view(read.a, read.keyHash) : detail::hashed_view(read.a));
        if (it == services.anim->bindingRecs.end())
            return !read.found;
        const bool same = it->second.hasValue == read.found && (!read.found || it->second.value == read.value);
        static const bool debugRec = std::getenv("JSONUI_DEBUG_REC") != nullptr;
        if (!same && debugRec)
            std::fprintf(stderr, "rec now has=%d %s / recorded has=%d %s\n", it->second.hasValue,
                         it->second.value.Dump().c_str(), read.found, read.value.Dump().c_str());
        return same;
    }
    case Kind::Artwork:
        return (services.anim && services.anim->activeWidgetArtwork.contains(read.a)) == read.found;
    case Kind::Wheel: {
        const auto* wheels = services.wheelSelections;
        const auto it = wheels ? wheels->find(read.a) : decltype(wheels->end()){};
        const bool found = wheels && it != wheels->end();
        return found == read.found && (!found || it->second == read.index);
    }
    }
    return false;
}

// Requeries what shaped a whole kept tree. Nothing asks for the globals again when it holds, so
// their answers go to the cache only when it does not.
bool Evaluator::SameReads(const std::vector<const EvalRead*>& reads) const {
    std::vector<std::pair<const EvalRead*, std::optional<json::Value>>> answers;
    answers.reserve(64);
    const bool same = std::ranges::all_of(reads, [&](const EvalRead* read) {
        if (read->kind != EvalRead::Kind::Global)
            return Requery(*read);
        json::Value value;
        const bool found = data.Global(read->a, value);
        const bool holds = found == read->found && (!found || value == read->value);
        answers.emplace_back(read, found ? std::optional(std::move(value)) : std::nullopt);
        return holds;
    });
    if (!same)
        for (auto& [read, value] : answers)
            if (globals.size() < 4096)
                globals.try_emplace(read->a, std::move(value));
    return same;
}

void Evaluator::MergeVarReads(NodeMemo& into, const NodeMemo& from) {
    AddMissing(into.vars, from.vars);
    AddMissing(into.viewNames, from.viewNames);
    into.treeLookup = into.treeLookup || from.treeLookup;
}

void Evaluator::MergeViewSources(NodeMemo& into, const NodeMemo& from, std::uint8_t levels) {
    for (const auto& source : from.viewSources) {
        if (source.up <= levels)
            continue; // the source is inside `into`'s subtree
        NodeMemo::ViewSource view{source.name, source.stamp, static_cast<std::uint8_t>(source.up - levels)};
        if (std::ranges::find(into.viewSources, view) == into.viewSources.end())
            into.viewSources.push_back(std::move(view));
    }
}

void Evaluator::Keep(NodeMemo& parent, NodeMemo& child) {
    MergeVarReads(parent, child);
    MergeViewSources(parent, child, 1);
    for (const auto& [group, start] : child.radioIn)
        if (std::ranges::find(parent.radioOut, group, &std::pair<std::string, int>::first) ==
            parent.radioOut.end())
            parent.radioIn.emplace_back(group, start);
    for (const auto& [group, end] : child.radioOut) {
        const auto it = std::ranges::find(parent.radioOut, group, &std::pair<std::string, int>::first);
        if (it != parent.radioOut.end())
            it->second = end;
        else
            parent.radioOut.emplace_back(group, end);
    }
    parent.reusable = parent.reusable && child.reusable;
    parent.escape = std::max(parent.escape, ParentEscape(child.escape));
    child.buildRank = parent.nextRank++;
}

void Evaluator::PrepareReuse(std::unique_ptr<LNode>& root) {
    previous.clear();
    previousRoot = &root;
    structuralChange = false;
    if (!root || !root->memo)
        return;
    if (retained && *retained) {
        if (!reopened && mayKeepLayout && CanIndex(services) &&
            SameReads((*retained)->reads)) {
            root->memo->adopted = false;
            previous[root->instanceKey].add(PreviousNode{root.get(), nullptr, 0});
            return;
        }
        retained->reset();
    }
    if (!previousInstances.empty()) {
        previousInstances.clear();
        services.anim->liveInstances.swap(previousInstances);
    }
    const bool indexable = root->memo->simplePlacement && CanIndex(services);
    bool hasGrid = false;
    // Post-order: a control is stale when any of its own reads changed or any child is stale.
    const auto visit = [&](const auto& self, LNode& n) -> bool {
        auto& memo = *n.memo;
        if (memo.subtree) {
            if (!reopened && indexable && std::ranges::all_of(memo.subtree->reads, [&](const EvalRead* read) {
                    return Requery(*read);
                })) {
                hasGrid |= memo.subtree->hasGrid;
                memo.adopted = false;
                memo.stale = false;
                return false;
            }
            memo.subtree.reset();
        }
        NoteType(n.type);
        // Grid fitting and dynamic widget motion still require full placement. Collect
        // scroll roles during dependency validation, without a second tree search.
        if (mayKeepLayout) {
            if (n.type == "grid_page_indicator")
                mayKeepLayout = false;
            if (n.type == "grid") {
                hasGrid = true;
                // Fitted grids are already volatile. A string dimension not resolved by the
                // property bag can read the host during placement, outside memo recording.
                if (!services.hostWidgetPresentation || services.hostWidgetAnimationState ||
                    HasExternalDimensions(n))
                    mayKeepLayout = false;
            }
            if (n.type == "scroll_view") {
                if (retainedView || !n.visible || n.scrollViewportLength <= 0 ||
                    n.Bool("touch_mode", false) || n.Bool("jump_to_bottom_on_update", false) ||
                    n.bag.Find("#force_scroll_to_end") ||
                    (services.scrollElastic && services.scrollElastic(n.instanceKey)))
                    mayKeepLayout = false;
                retainedView = &n;
            }
            if (n.scrollContent)
                retainedContent.push_back(&n);
            if (n.scrollViewport)
                retainedViewport = &n;
            if (n.scrollMax > 0)
                retainedThumb = &n;
        }
        memo.adopted = false;
        memo.nextRank = 0;
        // The root has no ancestor to be reused with, except for reads of the whole tree.
        bool stale = !memo.reusable || (reopened && memo.fromRecord) ||
                     (&n == root.get() && memo.escape != 0 && memo.escape != NodeMemo::kEscapeRoot);
        for (auto& kid : n.kids)
            stale = (kid && kid->memo ? self(self, *kid) : true) || stale;
        if (!stale && services.anim && !services.anim->destroyed.empty())
            stale = services.anim->destroyed.contains(n.instanceKey);
        if (!stale && memo.absentState && services.controlProperties)
            stale = services.controlProperties(n.instanceKey) != nullptr;
        if (!stale && memo.absentOverride && services.controlOverrides)
            stale = services.controlOverrides(n.instanceKey) != nullptr;
        if (!stale)
            stale = !std::ranges::all_of(memo.reads, [&](const EvalRead& read) {
                if (Requery(read))
                    return true;
                if (read.kind == EvalRead::Kind::Factory || read.kind == EvalRead::Kind::CollectionSize ||
                    read.kind == EvalRead::Kind::CollectionIdentity)
                    structuralChange = true;
                static const bool debug = std::getenv("JSONUI_DEBUG_STALE") != nullptr;
                if (debug)
                    std::fprintf(stderr, "stale read kind=%d a=%s b=%s at %s\n", static_cast<int>(read.kind),
                                 read.a.c_str(), read.b.c_str(), n.instanceKey.c_str());
                return false;
            });
        memo.stale = stale;
        return stale;
    };
    visit(visit, *root);
    if (hasScroll && (hasGrid || !retainedViewport || !retainedView || hasTooltip || hasSlider))
        mayKeepLayout = false;
    // Top-down: a control that depends on the tree above it (other than through NodeMemo::viewSources,
    // which TryReuse checks) is valid only while the ancestor it reaches is
    // unchanged; an ancestor is stale when anything under it is, so a stale parent decides.
    // When factories or collections changed, whole-tree lookups depend on the whole tree.
    const auto escape = [&](const NodeMemo& memo) {
        return memo.escape != 0 || (structuralChange && memo.treeLookup);
    };
    const auto escapes = [&](const auto& self, LNode& n, bool parentStale) -> void {
        auto& memo = *n.memo;
        if (parentStale && escape(memo)) {
            memo.subtree.reset();
            static const bool debugEscape = std::getenv("JSONUI_DEBUG_ESCAPE") != nullptr;
            if (debugEscape && !memo.stale)
                std::fprintf(stderr, "escape-stale e=%d tree=%d %s\n", memo.escape, memo.treeLookup,
                             n.instanceKey.c_str());
            memo.stale = true;
        }
        if (!escape(memo) && !memo.stale)
            return; // nothing below reads above this control
        for (auto& kid : n.kids)
            if (kid && kid->memo)
                self(self, *kid, memo.stale);
    };
    escapes(escapes, *root, false);
    // Only controls that can be reused while their parent is rebuilt are ever looked up: the
    // children of stale controls. Everything under a reusable control moves along with it.
    const auto index = [&](const auto& self, LNode& n, LNode* parent, std::size_t at) -> void {
        if (!n.memo->stale) {
            // Indexed descendants retain the last adoption flag until exposed as candidates.
            n.memo->adopted = false;
            previous[n.instanceKey].add(PreviousNode{&n, parent, at});
            return;
        }
        for (std::size_t i = 0; i < n.kids.size(); ++i)
            if (n.kids[i] && n.kids[i]->memo)
                self(self, *n.kids[i], &n, i);
    };
    index(index, *root, nullptr, 0);
}

std::unique_ptr<LNode> Evaluator::TryReuse(const std::string& key, const Node& node, const Vars* factoryVars,
                                           int parentLayer, float inheritedAlpha, bool parentEnabled,
                                           bool parentVisible, const char* runtimeName, bool artwork,
                                           double age, const std::shared_ptr<const Vars>& inheritedCreation,
                                           const Vars* creationProperties) {
    const auto found = previous.find(key);
    if (found == previous.end())
        return nullptr;
    const auto matches = [&](const PreviousNode& p) {
        return p.node->memo->node == &node && !p.node->memo->adopted;
    };
    auto entry = found->second.first;
    if (!matches(entry)) {
        const auto& more = found->second.more;
        const auto next = std::ranges::find_if(more, matches);
        if (next == more.end())
            return nullptr;
        entry = *next;
    }
    auto [candidate, parent, index] = entry;
    // When this control is rebuilt, its children can still be reused: make them findable.
    static const bool debugReuse = std::getenv("JSONUI_DEBUG_REUSE") != nullptr;
    const char* why = "";
    const auto rebuild = [&]() -> std::unique_ptr<LNode> {
        if (retained && *retained) {
            // A root input changed independently of the indexed host reads.
            retained->reset();
            PrepareReuse(*previousRoot);
        }
        candidate->memo->subtree.reset();
        if (debugReuse)
            std::fprintf(stderr, "reject %s stale=%d %s\n", why, candidate->memo->stale, key.c_str());
        for (std::size_t i = 0; i < candidate->kids.size(); ++i)
            if (auto* kid = candidate->kids[i].get(); kid && kid->memo && !kid->memo->stale &&
                                                      kid->memo->escape == 0 &&
                                                      !(structuralChange && kid->memo->treeLookup)) {
                kid->memo->adopted = false;
                previous[kid->instanceKey].add(PreviousNode{kid, candidate, i});
            }
        return nullptr;
    };
    const auto& memo = *candidate->memo;
    // A row identity keeps its bindings when it moves, but its response index changes.
    if (candidate->index != recording->index || candidate->outerCollectionRows != recording->outerCollectionRows)
        return memo.stale ? nullptr : (why = "collection rows", rebuild());
    const auto& inheritedBag = recording->memo->inheritedBag;
    // A parent can be rebuilt while its child's host inputs remain unchanged.
    // Do not adopt the child if the propagated properties changed in the meantime.
    if (memo.inheritedBag != inheritedBag &&
        (!memo.inheritedBag || !inheritedBag || *memo.inheritedBag != *inheritedBag))
        return memo.stale ? nullptr : (why = "inherited bag", rebuild());
    // Factory creation properties are inputs like the property bag (factory items carry them).
    if ((memo.inheritedCreation != inheritedCreation &&
         (!memo.inheritedCreation || !inheritedCreation || *memo.inheritedCreation != *inheritedCreation)) ||
        memo.creationProperties.has_value() != (creationProperties != nullptr) ||
        (creationProperties && *memo.creationProperties != *creationProperties))
        return memo.stale ? nullptr : (why = "creation properties", rebuild());
    if (memo.stale || memo.adopted || !memo.reusable || memo.node != &node ||
        memo.parentEnabled != parentEnabled || memo.parentVisible != parentVisible ||
        memo.artwork != artwork || (age >= 0 && memo.age != age) || memo.artworkActive != artworkAnimationActive ||
        memo.hasRuntimeName != (runtimeName != nullptr) ||
        (runtimeName && memo.runtimeName != runtimeName))
        return memo.stale ? nullptr : (why = "inputs", rebuild());
    // Every $variable the subtree read must resolve to the same value from the new parent scope.
    // (A value an inner layer shadowed can only make this stricter, never wrongly lenient.)
    const bool sameVars = std::ranges::all_of(memo.vars, [&](const auto& read) {
        const json::Value* now = nullptr;
        for (const Vars* layer = factoryVars; layer && !now;) {
            if (const auto it = layer->find(read.first); it != layer->end())
                now = &it->second;
            else {
                const auto up = varParents.find(layer);
                layer = up != varParents.end() ? up->second : nullptr;
            }
        }
        return now ? read.second && *now == *read.second : !read.second;
    });
    if (!sameVars)
        return why = "vars", rebuild();
    // A view lookup inside saw only the controls built before it: a newly built control of a
    // looked-up name could now be found instead.
    for (const auto& name : memo.viewNames)
        if (freshNames.contains(std::string_view(name)))
            return why = "fresh view name", rebuild();
    // The views that read further away hold while their search ends at the control they read.
    for (const auto& source : memo.viewSources) {
        const auto* now = FindControl(source.name, false);
        if (!now || now->stamp != source.stamp)
            return why = "view source", rebuild();
    }
    // Radio toggles inside keep their indices only if every group counter starts where it did.
    for (const auto& [group, start] : memo.radioIn) {
        const auto it = radioIndices.find(group);
        if ((it != radioIndices.end() ? it->second : 0) != start)
            return why = "radio", rebuild();
    }
    std::unique_ptr<LNode>& slot = parent ? parent->kids[index] : *previousRoot;
    if (slot.get() != candidate)
        return nullptr;
    auto reusedNode = std::move(slot);
    // A parent fading in, or moved to another layer, changes only these inherited values.
    if (memo.inheritedAlpha != inheritedAlpha || memo.parentLayer != parentLayer)
        Inherit(*reusedNode, inheritedAlpha, parentLayer);
    keptLayout = !parent && mayKeepLayout;
    Adopt(*reusedNode, parent != nullptr);
    for (const auto& [group, end] : reusedNode->memo->radioOut)
        radioIndices[group] = end;
    return reusedNode;
}

void Evaluator::Inherit(LNode& n, float inheritedAlpha, int parentLayer) {
    auto& memo = *n.memo;
    memo.inheritedAlpha = inheritedAlpha;
    memo.parentLayer = parentLayer;
    n.alpha = inheritedAlpha * memo.ownAlpha;
    n.descendantAlpha = inheritedAlpha * (memo.propagateAlpha ? memo.ownAlpha : 1.0f);
    n.layer = parentLayer + memo.ownLayer;
    for (auto& kid : n.kids)
        Inherit(*kid, n.descendantAlpha, n.layer);
}

void Evaluator::Adopt(LNode& root, bool child) {
    AnimHost* host = services.anim;
    const auto epoch = host ? host->epoch : 0;
    const auto refresh = [&](LNode& n) {
        const auto& memo = *n.memo;
        // Settled animation tracks: their records stay current exactly as a rebuild running
        // them would leave them (seen this epoch, ticked now, consulted events observed).
        bool animated = false;
        for (const auto& read :
             memo.animationReads ? std::span<const EvalRead>(memo.reads) : std::span<const EvalRead>()) {
            if (read.kind != EvalRead::Kind::Animation)
                continue;
            animated = true;
            if (const auto rec = host->recs.find(read.a); rec != host->recs.end()) {
                rec->second.seen = epoch;
                rec->second.lastTick = host->now;
            }
            for (const auto& event : read.track->events)
                host->observedEvents.insert(event.first);
        }
        if (animated)
            host->evaluatedAnimationOwners.insert(detail::hashed_view(n.instanceKey, memo.keyHash));
        // Keep binding records alive and their visibility history exactly as a rebuild would.
        for (auto* rec : memo.bindingRecs)
            if (rec->seen != epoch) {
                rec->previousVisible = rec->seen + 1 == epoch && rec->visible;
                rec->seen = epoch;
                ++host->seenBindingRecs;
            }
    };
    if (keptLayout && retained && *retained) {
        const auto& index = **retained;
        root.memo->adopted = true;
        reused += index.controls;
        if (host) {
            host->liveInstances.swap(previousInstances);
            for (auto* node : index.tracked)
                refresh(*node);
        }
        return;
    }
    if (!keptLayout && root.memo->subtree) {
        const auto& index = *root.memo->subtree;
        idFilter |= index.ids;
        root.memo->adopted = true;
        reused += index.controls;
        if (host) {
            for (const auto& key : index.instances)
                host->liveInstances.insert(key);
            for (auto* node : index.tracked)
                refresh(*node);
        }
        for (auto* control : index.placed)
            ResetLayout(*control);
        return;
    }
    const auto visit = [&](const auto& self, LNode& n) -> void {
        auto& memo = *n.memo;
        memo.adopted = true;
        memo.nextRank = 0;
        ++reused;
        if (host) {
            host->liveInstances.insert(detail::hashed_view(n.instanceKey, memo.keyHash));
            refresh(n);
        }
        // No name lookups, placement or measurement follow an intact root. Still advance the
        // animation epoch and keep binding records live, including those in hidden subtrees.
        if (keptLayout) {
            for (auto& kid : n.kids)
                self(self, *kid);
            return;
        }
        ResetLayout(n);
        VisitChildren(n, host != nullptr, [&](LNode& child) {
            self(self, child);
        });
        NoteId(n.id);
    };
    const auto start = reused;
    visit(visit, root);
    // Amortize the index over large, independently retained branches only.
    if (child && !hasScroll && !hasTooltip && !root.memo->subtree && reused - start >= 64 &&
        CanIndex(services))
        root.memo->subtree = IndexSubtree(root, reused - start, host != nullptr);
    if (keptLayout && retained && !hasScroll && CanIndex(services))
        *retained = IndexLayout(root, reused, host);
}

} // namespace jsonui::engine::layout
