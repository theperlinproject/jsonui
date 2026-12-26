#include "jsonui/detail/LabelStyle.hpp"
#include "jsonui/detail/LabelText.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiLayout.hpp"
#include "jsonui/detail/layout/BindingOrder.hpp"
#include "jsonui/detail/layout/Evaluator.hpp"
#include <jsonui/localization.hpp>
#include <ranges>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>

namespace jsonui::engine::layout {
std::string Evaluator::ControlName(std::string control) {
    const auto first = control.find_first_not_of(" ('\"\t");
    if (first == std::string::npos)
        return {};
    const auto last = control.find_last_not_of(" )'\"\t");
    return control.substr(first, last - first + 1);
}

const LNode* Evaluator::FindControl(const std::string& name, bool siblingOnly, bool ancestorOnly,
                                    const NameScope** anchor) const {
    if (!activeScope || name.empty())
        return nullptr;
    if (!siblingOnly && ancestorOnly) {
        for (const NameScope* scope = activeScope; scope; scope = scope->parent)
            if (scope->owner->id == name) {
                if (anchor)
                    *anchor = scope;
                return scope->owner;
            }
        return nullptr;
    }
    // No control of this id has been built or adopted in this evaluation: the search below can
    // only fail (it walks built controls only).
    if (!idFilter[detail::fast_string_hash{}(name) % idFilter.size()])
        return nullptr;
    const auto* root = activeScope;
    if (siblingOnly) {
        root = root->parent;
    } else {
        while (root->parent)
            root = root->parent;
    }
    if (!root)
        return nullptr;

    // For ordinary sibling bindings the first two breadth-first levels
    // are already available in document order. Preserve the full search
    // for reordered siblings, injected factory output and deeper references.
    if (siblingOnly && root->pendingChildren.empty() && siblingFactoryOutputs.empty()) {
        if (root->owner->id == name) {
            if (anchor)
                *anchor = root;
            return root->owner;
        }
        for (const auto& child : root->owner->kids)
            if (child && child->id == name) {
                if (anchor)
                    *anchor = child.get() == activeScope->owner ? activeScope : root;
                return child.get();
            }
        if (activeScope->owner->id == name) {
            if (anchor)
                *anchor = activeScope;
            return activeScope->owner;
        }
    }

    // The searching control's ancestry, as (owner, child scope) pairs: a short chain, searched
    // linearly. Scratch storage is reused across lookups (view bindings run this per control).
    struct Candidate {
        const LNode* node;
        const NameScope* scope;
        const NameScope* anchor; // deepest scope of the searching control's ancestry above `node`
    };
    thread_local std::vector<std::pair<const LNode*, const NameScope*>> chainScratch;
    thread_local std::vector<Candidate> queueScratch;
    auto& activeChain = chainScratch;
    activeChain.clear();
    for (auto* scope = activeScope; scope != root; scope = scope->parent)
        activeChain.emplace_back(scope->parent->owner, scope);
    const auto activeChild = [&](const LNode* owner) -> const NameScope* {
        for (const auto& [o, scope] : activeChain)
            if (o == owner)
                return scope;
        return nullptr;
    };
    auto& queue = queueScratch;
    queue.clear();
    queue.push_back({root->owner, root, root});
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const auto [node, scope, nodeAnchor] = queue[i];
        if (node->id == name) {
            if (anchor)
                *anchor = nodeAnchor;
            return node;
        }

        const auto firstChild = queue.size();
        const auto* childScope = scope ? activeChild(node) : nullptr;
        bool queuedActive = false;
        const auto append = [&](const LNode* child) {
            if (!child)
                return;
            const bool isActive = childScope && childScope->owner == child;
            queue.push_back({child, isActive ? childScope : nullptr, isActive ? childScope : nodeAnchor});
            queuedActive |= isActive;
        };
        if (scope && !scope->pendingChildren.empty()) {
            // Binding dependencies can build a later sibling first. Lookup still uses document order.
            for (std::size_t j = 0; j < scope->pendingChildren.size(); ++j) {
                if (childScope && j == scope->childIndex && !scope->pendingChildren[j] &&
                    node->src->children[j].get() == childScope->owner->src)
                    append(childScope->owner);
                else
                    append(scope->pendingChildren[j]);
            }
        } else {
            for (const auto& child : node->kids)
                append(child.get());
        }
        if (childScope && !queuedActive)
            append(childScope->owner);
        if (!siblingFactoryOutputs.empty()) {
            std::vector<const SiblingFactoryOutput*> outputs;
            const auto collectOutput = [&](const LNode* child) {
                if (const auto found = siblingFactoryOutputs.find(child);
                    found != siblingFactoryOutputs.end())
                    outputs.push_back(&found->second);
            };
            for (std::size_t child = firstChild; child < queue.size(); ++child)
                collectOutput(queue[child].node);
            for (std::size_t outputIndex = 0; outputIndex < outputs.size(); ++outputIndex) {
                const auto& output = *outputs[outputIndex];
                const auto before = queue.size();
                for (const auto& child : output.children) {
                    if (childScope && childScope->owner == child.get())
                        continue;
                    collectOutput(child.get());
                    append(child.get());
                }
                const auto first = queue.begin() + static_cast<std::ptrdiff_t>(firstChild);
                if (output.front)
                    std::rotate(first, queue.begin() + static_cast<std::ptrdiff_t>(before), queue.end());
                if (output.maximum > 0 &&
                    queue.size() - firstChild > static_cast<std::size_t>(output.maximum)) {
                    const auto keep = static_cast<std::ptrdiff_t>(output.maximum);
                    if (output.front)
                        queue.erase(first + keep, queue.end());
                    else
                        queue.erase(first, queue.end() - keep);
                }
            }
        }
    }
    return nullptr;
}

const LNode* Evaluator::FindViewSource(const LNode& node, const json::Value& binding,
                                       const Vars* vars) const {
    const auto* source = binding.Find("source_control_name");
    const auto name = source ? ControlName(ResolveValue(node, *source, vars).StringOr("")) : std::string{};
    if (name.empty())
        return &node;
    const auto flag = [&](const char* property) {
        const auto* value = binding.Find(property);
        return value && ResolveValue(node, *value, vars).BoolOr(false);
    };
    const bool sibling = flag("resolve_sibling_scope");
    const NameScope* anchor = nullptr;
    const auto* found = FindControl(name, sibling, flag("resolve_ancestor_scope"), &anchor);
    // Reading another control (or failing to find one) depends on the tree around this control:
    // on the subtree of the closest ancestor that also contains the source (the anchor), and on
    // no control of that name being built before this one where there was none.
    if (found != &node && memoize && recording && recording->memo) {
        auto& memo = *recording->memo;
        if (std::ranges::find(memo.viewNames, name) == memo.viewNames.end())
            memo.viewNames.push_back(name);
        const bool ancestor = !sibling && flag("resolve_ancestor_scope");
        if (!sibling && !ancestor)
            memo.treeLookup = true;
        if (!found) {
            // A sibling-scope search covers the parent's subtree; a whole-tree search is guarded by
            // `viewNames` and `treeLookup`; an ancestor search depends on every ancestor's id.
            if (sibling)
                memo.escape = std::max<std::uint8_t>(memo.escape, 1);
            else if (ancestor)
                TreeView();
        } else {
            std::size_t up = 0;
            const NameScope* scope = activeScope;
            for (; scope && scope != anchor; scope = scope->parent)
                ++up;
            if (!scope || up >= NodeMemo::kEscapeRoot)
                TreeView();
            else if (!sibling && !ancestor) {
                NodeMemo::ViewSource view{name, found->stamp, static_cast<std::uint8_t>(up)};
                if (up > 0 && std::ranges::find(memo.viewSources, view) == memo.viewSources.end())
                    memo.viewSources.push_back(std::move(view));
            } else
                memo.escape = std::max(memo.escape, static_cast<std::uint8_t>(sibling ? std::max<std::size_t>(up, 1) : up));
        }
    }
    return found;
}

void Evaluator::WrapFinal(LNode& n) {
    const float scale = FontScale(n);
    const FontKind font = LabelFont(n);
    n.lines.clear();
    if (n.text.empty() && !n.bag.Find("#edit_display_text"))
        return;

    if (services.fonts) {
        auto style = detail::label_style(n.p);
        style.wrap_width = n.w > 0 ? n.w : 0;
        style.gui_scale = services.guiScale;
        style.editing = n.bag.Find("#edit_display_text") != nullptr;
        if (!style.editing)
            style.max_height = n.h;
        n.lines = services.fonts->layout_metrics(n.text, style).lines;
        return;
    }
    WrapLines(n.text, scale, font, n.w > 0 ? n.w : 0.f, n.lines, n.bag.Find("#edit_wrap_long_words"));
    if (n.bag.Find("#edit_display_text") || n.h <= 0 || n.lines.size() < 2)
        return;
    // Like the game, keep only the lines whose step fits the label's height and end the last kept
    // line with an ellipsis: drop its last letter, then more until the three dots fit the width.
    const float padding = detail::label_number(n.p, "line_padding", 0.f);
    const float step = LineStep(scale, font, padding), box = FirstLineBox(scale, font, padding);
    std::size_t count = 1;
    while (count < n.lines.size() && step * static_cast<float>(count) + std::min(step, box) <= n.h)
        ++count;
    if (count >= n.lines.size())
        return;
    n.lines.resize(count);
    std::string& last = n.lines.back();
    const auto popLetter = [&] {
        while (!last.empty() && (static_cast<unsigned char>(last.back()) & 0xc0) == 0x80)
            last.pop_back();
        if (!last.empty())
            last.pop_back();
        // Never leave half a formatting code ("\xc2\xa7" + code) behind.
        while (last.size() >= 2 && last.ends_with("\xc2\xa7"))
            last.resize(last.size() - 2);
    };
    const float dots = Measure(".", scale, font) * 3.0f;
    const float limit = n.w > 0 ? n.w : 0.f;
    popLetter();
    while (!last.empty() && Measure(last, scale, font) + dots > limit)
        popLetter();
    if (dots <= limit)
        last += "...";
}

void Evaluator::WrapLines(const std::string& text, float scale, FontKind font, float wrapWidth,
                          std::vector<std::string>& out, bool breakLongWords) const {
    const auto measure = [&](const std::string& s) {
        return Measure(s, scale, font);
    };
    for (std::string& l : WrapLabelText(text, wrapWidth, measure, breakLongWords))
        out.push_back(std::move(l));
}

bool Evaluator::Lookup(const LNode& n, const std::string& name, const Vars* vars, json::Value& out) const {
    if (name.empty())
        return false;
    if (name[0] == '#') {
        if (const json::Value* v = n.bag.Find(name)) {
            out = *v;
            return true;
        }
        if (const auto* defaults = n.src->props.Find("property_bag"); defaults && defaults->IsObject()) {
            if (const auto* declared = defaults->Find(name)) {
                const auto key = std::pair{&n, name};
                if (defaultReads.size() >= 64 || std::ranges::find(defaultReads, key) != defaultReads.end())
                    return false;
                defaultReads.push_back(key);

                struct PopRead {
                    decltype(defaultReads)& reads;

                    ~PopRead() {
                        reads.pop_back();
                    }
                } pop{defaultReads};

                out = ResolveValue(n, *declared, vars);
                return true;
            }
        }
        if (std::ranges::find(n.gatedBindingTargets, name) != n.gatedBindingTargets.end())
            return false;
        if (n.rawChatIndex >= 0 && (name == "#text" || name == "#chat_text") &&
            CollectionValue("chat_text_grid", n.rawChatIndex, "#chat_text", out))
            return true;

        if (name == "#index" && n.index >= 0) {
            out = json::Value(n.index);
            return true;
        }
        if (name == "#collection_name" && !n.collection.empty()) {
            out = json::Value(n.collection);
            return true;
        }
        if (name == "#visible") {
            out = json::Value(n.visible);
            return true;
        }
        if (name == "#enabled") {
            out = json::Value(n.enabled);
            return true;
        }
        if (const auto* value = n.p.Find(std::string_view(name).substr(1)); value && !value->IsNull()) {
            out = *value;
            return true;
        }
        if (const auto* value = n.src->props.Find(std::string_view(name).substr(1));
            value && !value->IsNull() &&
            !(value->IsString() && !value->StringOrEmpty().empty() && value->StringOrEmpty()[0] == '#')) {
            out = *value;
            return true;
        }

        if (n.index >= 0 && !n.collection.empty() && CollectionValue(n.collection, n.index, name, out))
            return true;
        return Global(name, out);
    }
    if (name[0] == '$' && vars) {
        if (const auto* value = FindVar(vars, name)) {
            out = *value;
            return true;
        }
    }
    return false;
}

const json::Value* Evaluator::FindVar(const Vars* vars, const std::string& name) const {
    const json::Value* found = nullptr;
    for (; vars && !found;) {
        if (const auto it = vars->find(name); it != vars->end())
            found = &it->second;
        else {
            const auto parent = varParents.find(vars);
            vars = parent != varParents.end() ? parent->second : nullptr;
        }
    }
    if (memoize && recording && recording->memo) {
        auto& reads = recording->memo->vars;
        const auto same = [&](const auto& read) {
            return read.first == name && read.second.has_value() == (found != nullptr) &&
                   (!found || *read.second == *found);
        };
        if (std::ranges::none_of(reads, same))
            reads.emplace_back(name, found ? std::optional<json::Value>(*found) : std::nullopt);
    }
    return found;
}

Vars Evaluator::FlattenVars(const Vars* vars) const {
    Volatile("flattened variables"); // whole-map substitution: individual reads are not tracked
    std::vector<const Vars*> layers;
    for (; vars;) {
        layers.push_back(vars);
        const auto parent = varParents.find(vars);
        vars = parent != varParents.end() ? parent->second : nullptr;
    }
    if (layers.size() == 1)
        return *layers.front();
    Vars flat;
    for (auto it = layers.rbegin(); it != layers.rend(); ++it)
        for (const auto& [key, value] : **it)
            flat.insert_or_assign(key, value);
    return flat;
}

json::Value Evaluator::Resolve(const LNode& n, const json::Value& v, const Vars* vars) const {
    if (!v.IsString() || v.IsLiteralString())
        return v;
    const std::string& s = v.StringOrEmpty();
    if (s.empty())
        return v;
    if (s[0] == '#' || (s[0] == '$' && s.find_first_of(" ()") == std::string::npos)) {
        json::Value out;
        if (Lookup(n, s, vars, out))
            return out;
        return s[0] == '#' ? json::Value() : v;
    }
    if (IsExpression(s)) {
        ExprEnv env;
        env.binding = [&](const std::string& name, json::Value& out) {
            return Lookup(n, name, vars, out);
        };
        env.variable = [&](const std::string& name, json::Value& out) {
            return Lookup(n, name, vars, out);
        };
        json::Value result;
        if (EvalExpression(s, env, result))
            return result;
        return json::Value();
    }
    return v;
}

void Evaluator::MaterializeDefaults(LNode& n, const Vars* vars) const {
    const auto* defaults = n.src->props.Find("property_bag");
    if (!defaults || !defaults->IsObject())
        return;
    std::vector<std::pair<std::string, json::Value>> resolved;
    for (const auto& [name, declared] : defaults->ObjectOrEmpty()) {
        if (!n.bag.Find(name)) {
            json::Value value;
            if (Lookup(n, name, vars, value))
                resolved.emplace_back(name, std::move(value));
        }
    }
    for (auto& [name, value] : resolved) {
        n.defaultKeys.push_back(name);
        n.bag.Set(name, std::move(value));
    }
}

void Evaluator::ApplyOffsetBinding(LNode& n, std::string_view target, const Vars* vars) const {
    if (target == "#offset") {
        if (!n.anchoredOffset)
            return;
        n.anchoredOffset->relative = false;
    } else {
        const auto* authored = n.src->props.Find("use_anchored_offset");
        if (!authored)
            return;
        const auto flag = ResolveValue(n, *authored, vars);
        if (!flag.BoolOr(flag.IsInteger() && flag.IntegerOr(1) != 0))
            return;
        const auto fraction = [&](const char* name) {
            json::Value value;
            const auto* defaults = n.src->props.Find("property_bag");
            if (n.bag.Find(name) || (defaults && defaults->Find(name)))
                Lookup(n, name, vars, value);
            const float scalar = float(value.IsBool() ? value.BoolOr() : value.NumberOr(0));
            return std::isfinite(scalar) ? scalar : 0.f;
        };
        const std::array fractions{fraction("#anchored_offset_value_x"),
                                   fraction("#anchored_offset_value_y")};
        if (n.anchoredOffset && n.anchoredOffset->fractions == fractions)
            return;
        n.anchoredOffset = AnimHost::AnchoredOffset{fractions};
    }
    if (services.anim)
        services.anim->anchoredOffsets.insert_or_assign(n.instanceKey, *n.anchoredOffset);
}

namespace {
// Whether a property of the control comes only from its own values that wait for the control to show.
bool AwaitsGated(const LNode& n, const std::string& property, std::vector<std::string>& visited) {
    if (std::ranges::find(n.gatedBindingTargets, property) != n.gatedBindingTargets.end())
        return true;
    if (std::ranges::find(visited, property) != visited.end())
        return false;
    visited.push_back(property);
    bool computed = false;
    for (const auto& b : n.src->bindings) {
        const auto* target = b.IsObject() ? b.Find("target_property_name") : nullptr;
        if (!target || target->StringOrEmpty() != property)
            continue;
        const auto* source = b.Find("source_control_name");
        const auto* expression = b.Find("source_property_name");
        if (computed || !expression || (source && source->StringOrEmpty() != n.src->name))
            return false;
        const auto& text = expression->StringOrEmpty();
        bool quoted = false;
        for (std::size_t at = 0; at < text.size(); ++at) {
            quoted ^= text[at] == '\'';
            if (quoted || text[at] != '#')
                continue;
            auto end = at + 1;
            while (end < text.size() &&
                   (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_'))
                ++end;
            if (!AwaitsGated(n, text.substr(at, end - at), visited))
                return false;
            computed = true;
            at = end - 1;
        }
    }
    visited.pop_back();
    return computed;
}
}

void Evaluator::ApplyBindings(LNode& n, const std::vector<Collection>& collections, const Vars* vars,
                              bool parentVisible) {

    for (const auto& key : n.defaultKeys)
        n.bag.Erase(key);
    n.defaultKeys.clear();
    n.gatedBindingTargets.clear();
    if (services.anim) {
        const auto& offsets = services.anim->anchoredOffsets;
        if (const auto it = offsets.find(n.instanceKey); it != offsets.end())
            n.anchoredOffset = it->second;
    }

    const auto& order = [&]() -> const std::vector<std::size_t>& {
        if (n.src->hasBindingPlan || n.src->bindings.size() < 2)
            return n.src->propertyBindingOrder;
        auto [entry, inserted] = propertyOrders.try_emplace(n.src);
        if (inserted)
            entry->second = PropertyBindingOrder(*n.src);
        return entry->second;
    }();
    bool hasGated = false;
    bool hasView = false;
    std::optional<bool> showsItself;
    std::vector<std::string> refreshed;
    for (int pass = 0; pass == 0 || (pass == 1 && hasGated) || (pass == 2 && !refreshed.empty()); ++pass) {
        for (size_t i = 0; i < n.src->bindings.size(); ++i) {
            const auto bi = order.empty() ? i : order[i];
            const auto& b = n.src->bindings[bi];
            if (!b.IsObject())
                continue;

            if (const auto* ignored = b.Find("ignored")) {
                const auto flag = ResolveValue(n, *ignored, vars);
                if ((flag.IsBool() || flag.IsNumber()) && Truthy(flag))
                    continue;
            }
            const auto* bindingType = b.Find("binding_type");
            const auto type = bindingType ? bindingType->StringOr("global") : "global";
            hasView |= type == "view";
            if (type == "none")
                continue;
            const auto* gate = b.Find("binding_condition");
            // View subscriptions and collection membership are maintained independently of controller reads.
            const auto condition = gate && type != "view" && type != "collection_details"
                                       ? ResolveValue(n, *gate, vars).StringOr("none")
                                       : "none";
            const bool gated = condition == "visible" || condition == "always_when_visible" ||
                               condition == "visibility_changed";
            if (pass == 0 && (gated || condition == "once")) {
                const auto* target = b.Find("binding_name_override");
                if (!target || !target->IsString())
                    target = b.Find("binding_name");
                if (target && target->IsString() && target->StringOrEmpty().starts_with('#'))
                    n.gatedBindingTargets.push_back(target->StringOrEmpty());
            }
            // visibility_changed reads the host only on the frame the control's visibility flips;
            // the flip comes from its own recorded reads or its parent's visibility (both rebuild
            // it), and adoption keeps the binding record's visibility history as a rebuild would.
            if (gated)
                hasGated = true;
            // View expressions can use item text supplied by a visibility-gated host
            // binding. Keep the early subscription for visibility, then refresh it after
            // the host values arrive. Only the view expression runs in the last pass.
            if (pass == 2 ? type != "view" : gated != (pass == 1))
                continue;
            bool visible = parentVisible;
            if (gated) {
                const auto* defaults = n.src->props.Find("property_bag");
                if (n.bag.Find("#visible") || (defaults && defaults->Find("#visible"))) {
                    json::Value value;
                    if (visible && Lookup(n, "#visible", vars, value) && !Truthy(value)) {
                        // A control cannot stay hidden for a value it only reads while it shows.
                        if (!showsItself) {
                            std::vector<std::string> visited;
                            showsItself = AwaitsGated(n, "#visible", visited);
                        }
                        visible = *showsItself;
                    }
                } else if (const auto* v = n.src->props.Find("visible")) {
                    const auto resolved = Resolve(n, *v, vars);
                    visible =
                        visible && (Truthy(resolved) || (resolved.IsString() && resolved.StringOrEmpty().empty()));
                }
            }
            AnimHost::BindingRec* rec = nullptr;
            const std::string* recKey = nullptr;
            if (services.anim && type != "collection_details") {
                auto& state = services.anim->bindingRecs;
                auto& key = bindingKey;
                key.clear();
                const std::string temporary = bi < n.src->bindingSignatures.size() ? std::string() : b.Dump();
                const auto& signature =
                    bi < n.src->bindingSignatures.size() ? n.src->bindingSignatures[bi] : temporary;
                key.reserve(n.instanceKey.size() + signature.size() + 32);
                key.append(n.instanceKey)
                    .append("|binding:")
                    .append(std::to_string(bi))
                    .append(":")
                    .append(signature);
                const auto entry =
                    state.size() < 131072 ? state.try_emplace(std::move(key)).first : state.find(key);
                if (entry != state.end()) {
                    rec = &entry->second;
                    recKey = &entry->first;
                    if (n.memo && pass != 2)
                        n.memo->bindingRecs.push_back(rec);
                    rec->ownerSize = n.instanceKey.size();
                    if (rec->seen != services.anim->epoch) {
                        rec->previousVisible = rec->seen + 1 == services.anim->epoch && rec->visible;
                        rec->seen = services.anim->epoch;
                        ++services.anim->seenBindingRecs;
                    }
                    rec->visible = visible;
                }
            }
            const auto deliver = [&](const std::string& target, json::Value value) {
                if (pass != 0 && hasView) {
                    const auto* previous = n.bag.Find(target);
                    if ((!previous || *previous != value) &&
                        std::ranges::find(refreshed, target) == refreshed.end())
                        refreshed.push_back(target);
                }
                n.bag.Set(target, std::move(value));
            };
            const auto apply = [&](const std::string& target, json::Value value) {
                const bool offset = target == "#offset" || target == "#anchored_offset_value_x" ||
                                    target == "#anchored_offset_value_y";
                const bool deliverOffset =
                    offset && (!rec || !rec->delivered || rec->value.Dump() != value.Dump());
                if (rec) {
                    rec->value = value;
                    rec->hasValue = true;
                    rec->delivered = true;
                }
                deliver(target, std::move(value));
                if (deliverOffset)
                    ApplyOffsetBinding(n, target, vars);
            };
            const auto missing = [&](const std::string& target) {
                // The result now depends on what the record holds from earlier evaluations.
                if (rec && recKey && memoize)
                    Record({.kind = EvalRead::Kind::BindingRec,
                            .found = rec->hasValue,
                            .a = *recKey,
                            .value = rec->hasValue ? rec->value : json::Value(),
                            .keyHash = detail::fast_string_hash{}(*recKey)});
                if (rec) {
                    rec->delivered = false;
                    if (rec->hasValue)
                        deliver(target, rec->value);
                }
                if ((!rec || !rec->hasValue) && target == "#visible" && !n.bag.Find(target))
                    deliver(target, json::Value(false));
            };
            if (type == "collection_details") {
                const auto* name = b.Find("binding_collection_name");
                const std::string wanted = name ? ResolveValue(n, *name, vars).StringOr("") : "";
                const auto* prefix = b.Find("binding_collection_prefix");
                const std::string qualifier = prefix ? ResolveValue(n, *prefix, vars).StringOr("") : "";
                const auto property = [&](std::string_view suffix) {
                    return qualifier.empty() ? "#" + std::string(suffix)
                                             : "#" + qualifier + "_" + std::string(suffix);
                };
                if (wanted.empty()) {

                    std::map<std::string, int> memberships;
                    for (const auto& collection : collections)
                        memberships.insert_or_assign(collection.name, collection.index);
                    auto list = json::Value::MakeArray();
                    for (const auto& [collection, index] : memberships) {
                        auto member = json::Value::MakeObject();
                        member.Set("collection_name", json::Value(collection));
                        member.Set("collection_index", json::Value(index));
                        list.Push(std::move(member));
                    }
                    n.bag.Set(property("collections"), std::move(list));
                } else {
                    for (auto it = collections.rbegin(); it != collections.rend(); ++it) {
                        if (it->name != wanted)
                            continue;
                        n.bag.Set(property("collection_name"), json::Value(it->name));
                        n.bag.Set(property("collection_index"), json::Value(it->index));

                        if (qualifier.empty())
                            n.bag.Set("#index", json::Value(it->index));
                        break;
                    }
                }
                continue;
            }
            if (type == "view") {
                const json::Value* expr = b.Find("source_property_name");
                const json::Value* target = b.Find("target_property_name");
                if (!expr || !expr->IsString() || !target || !target->IsString())
                    continue;
                const auto* source = FindViewSource(n, b, vars);
                if (!source) {
                    if (pass == 2)
                        continue;
                    const auto& name = target->StringOrEmpty();
                    missing(name);
                    // With no source control the target keeps its empty default, so expressions
                    // reading it (a search filter on a form without a search box) still evaluate.
                    const auto* defaults = n.src->props.Find("property_bag");
                    if (name.starts_with('#') && name != "#visible" && !n.bag.Find(name) &&
                        !(defaults && defaults->Find(name))) {
                        n.bag.Set(name, json::Value(std::string()));
                        n.defaultKeys.push_back(name);
                    }
                    continue;
                }
                // Repeated evaluation must not write an unrelated view result. In
                // particular, some view expressions read their own previous output.
                bool readsRefreshed = false;
                const auto markRead = [&](const LNode& control, const std::string& name) {
                    readsRefreshed |= pass == 2 && &control == &n &&
                                      std::ranges::find(refreshed, name) != refreshed.end();
                };
                const auto read = [&](const std::string& name, json::Value& out) {
                    markRead(*source, name);
                    return Lookup(*source, name, vars, out);
                };
                json::Value result;
                std::string text = expr->StringOrEmpty();
                bool found;
                if (!IsExpression(text) && !text.empty() && (text[0] == '#' || text[0] == '$')) {
                    found = read(text, result);
                    if (found && result.IsString() && !result.IsLiteralString() &&
                        result.StringOrEmpty().size() > 1 && result.StringOrEmpty()[0] == '#' &&
                        result.StringOrEmpty() != target->StringOrEmpty()) {
                        markRead(n, result.StringOrEmpty());
                        if (const json::Value* named = n.bag.Find(result.StringOrEmpty()))
                            result = *named;
                    }
                } else {
                    ExprEnv env;
                    env.binding = read;
                    env.variable = read;
                    found = EvalExpression(text, env, result);
                }
                if (pass != 2 || readsRefreshed) {
                    if (found)
                        apply(target->StringOrEmpty(), std::move(result));
                    else
                        missing(target->StringOrEmpty());
                }
                continue;
            }
            const json::Value* nameJson = b.Find("binding_name");
            if (!nameJson || !nameJson->IsString() || nameJson->StringOrEmpty().empty())
                continue;
            const std::string name = nameJson->StringOrEmpty();
            std::string target = name;
            if (const json::Value* o = b.Find("binding_name_override"); o && o->IsString())
                target = o->StringOrEmpty();
            json::Value value;
            bool have = false;

            int row = -1;
            std::string rowCollection;
            if (type == "collection") {
                const json::Value* c = b.Find("binding_collection_name");
                rowCollection = c && c->IsString() ? c->StringOrEmpty() : std::string();
                for (size_t i = collections.size(); i-- > 0;)
                    if (collections[i].name == rowCollection) {
                        row = collections[i].index;
                        break;
                    }
            }
            bool blocked = (condition == "visible" || condition == "always_when_visible") && !visible;
            if (condition == "once") {
                blocked = (type == "collection" && row < 0) || (rec && rec->readOnce);
                if (rec && !blocked)
                    rec->readOnce = true;
            } else if (condition == "visibility_changed" && rec) {
                blocked = visible == rec->previousVisible;
            }
            if (blocked) {
                // An empty record would ask the host here, or hold no value to fall back on.
                if (n.memo && rec)
                    n.memo->fromRecord |= rec->hasValue || rec->readOnce ||
                                          (condition == "visibility_changed" && visible);
                if (rec) {
                    rec->delivered = false;
                    if (rec->hasValue)
                        deliver(target, rec->value);
                }
                continue;
            }
            if (IsExpression(name)) {

                ExprEnv env;
                env.binding = [&](const std::string& nm, json::Value& out) {
                    if (row >= 0 && CollectionValue(rowCollection, row, nm, out))
                        return true;
                    return Lookup(n, nm, vars, out);
                };
                env.variable = [&](const std::string& nm, json::Value& out) {
                    return Lookup(n, nm, vars, out);
                };
                have = EvalExpression(name, env, value);
            } else if (type == "collection") {
                if (row >= 0)
                    have = CollectionValue(rowCollection, row, name, value);
            } else {
                have = Global(name, value);
            }
            if (have)
                apply(target, std::move(value));
            else
                missing(target);
        }
    }
}

json::Value Evaluator::ResolveValue(const LNode& n, const json::Value& v, const Vars* vars) const {
    if (v.IsArray()) {
        auto out = json::Value::MakeArray();
        out.As<json::Value::Array>().reserve(v.ArrayOrEmpty().size());
        for (const auto& element : v.ArrayOrEmpty())
            out.Push(ResolveValue(n, element, vars));
        return out;
    }
    return Resolve(n, v, vars);
}

bool Evaluator::Dynamic(const json::Value& v) {
    if (v.IsLiteralString())
        return false;
    if (v.IsString())
        return !v.StringOrEmpty().empty() && (v.StringOrEmpty()[0] == '#' || v.StringOrEmpty()[0] == '$' ||
                                              IsExpression(v.StringOrEmpty()));
    if (v.IsArray())
        return std::ranges::any_of(v.ArrayOrEmpty(), [](const auto& e) {
            return Dynamic(e);
        });
    return false;
}

namespace {
// Properties a "#name" entry in the property bag overrides, sorted for binary search: this runs for
// every bag entry of every control on every layout.
constexpr auto kBagProperties = std::to_array<std::string_view>({
    "allow_clipping",
    "allow_debug_missing_texture",
    "alpha",
    "anchor_from",
    "anchor_to",
    "backup_font_type",
    "bilinear",
    "clip_direction",
    "clip_offset",
    "clip_pixelperfect",
    "clip_ratio",
    "clips_children",
    "color",
    "default_focus_precedence",
    "enabled",
    "fill",
    "focus_change_down",
    "focus_change_left",
    "focus_change_right",
    "focus_change_up",
    "focus_enabled",
    "focus_identifier",
    "font_scale_factor",
    "font_size",
    "font_type",
    "grayscale",
    "grid_dimensions",
    "grid_position",
    "hide_hyphen",
    "ignore_color_codes",
    "ignore_formatting_codes",
    "keep_ratio",
    "layer",
    "line_padding",
    "localize",
    "locked_alpha",
    "locked_color",
    "max_size",
    "min_size",
    "notify_on_ellipses",
    "offset",
    "orientation",
    "priority",
    "propagate_alpha",
    "shadow",
    "show_formatting_symbol",
    "size",
    "text",
    "text_alignment",
    "texture",
    "texture_file_system",
    "use_anchored_offset",
    "use_child_anchors",
    "use_priority",
    "uv",
    "uv_size",
    "visible",
});
static_assert(std::ranges::is_sorted(kBagProperties));

bool BagOverridesProperty(std::string_view prop) {
    return std::ranges::binary_search(kBagProperties, prop);
}
}

void Evaluator::ResolveProps(LNode& n, const Vars* vars, bool dynamicOnly) {
    if (!dynamicOnly)
        n.p.As<json::Value::Object>().reserve(n.src->props.ObjectOrEmpty().size());
    for (const auto& [key, v] : n.src->props.ObjectOrEmpty()) {
        if (key == "controls" || key == "bindings")
            continue;

        const bool literalClipEvent = key == "clip_state_change_event" && v.IsString() &&
                                      v.StringOrEmpty().starts_with('#');
        const bool buttonMappings = key == "button_mappings";
        const bool dynamic = (!literalClipEvent && Dynamic(v)) || buttonMappings;
        if (dynamicOnly && !dynamic && key != "font_type")
            continue;
        auto resolved = dynamic ? ResolveValue(n, v, vars) : v;
        if (buttonMappings && resolved.IsArray())
            for (auto& mapping : resolved.As<json::Value::Array>())
                if (auto* fields = mapping.GetIf<json::Value::Object>())
                    for (auto& [field, value] : *fields)
                        if (Dynamic(value))
                            value = ResolveValue(n, value, vars);
        if (dynamicOnly)
            n.p.Set(key, std::move(resolved));
        else
            n.p.As<json::Value::Object>().emplace_back(key, std::move(resolved));
    }

    if ((n.type == "image")) {
        if (const auto* system = n.p.Find("texture_file_system");
            system && (!system->IsString() || system->StringOrEmpty().empty()))
            n.p.Erase("texture_file_system");
        if (services.anim) {
            const auto& slices = services.anim->imageSlices;
            if (const auto it = slices.find(n.instanceKey); it != slices.end())
                n.nineSliceOverride = it->second;
        }
        std::array<float, 4> margins{};
        if (ReadNineSliceMargins(n.bag.Find("#nineslice_size"), margins)) {
            const auto nonzero = [](float margin) {
                return margin != 0.f;
            };
            std::array<float, 4> authored{};
            if (n.nineSliceOverride || std::ranges::any_of(margins, nonzero) ||
                (ReadNineSliceMargins(n.p.Find("nineslice_size"), authored) &&
                 std::ranges::any_of(authored, nonzero))) {
                n.nineSliceOverride = margins;
                if (services.anim)
                    services.anim->imageSlices.insert_or_assign(n.instanceKey, margins);
            }
        }
    }

    for (const auto& [key, value] : n.bag.ObjectOrEmpty()) {
        if (key == "#offset") {
            auto offset = json::Value::MakeArray();
            for (std::size_t axis = 0; axis < 2; ++axis) {
                float component = 0;
                if (axis < value.ArrayOrEmpty().size()) {
                    const auto& item = value.ArrayOrEmpty()[axis];
                    component = float(item.IsBool() ? item.BoolOr() : item.NumberOr());
                }
                offset.Push(json::Value(std::isfinite(component) ? double(component) : 0.));
            }
            n.p.Set("offset", std::move(offset));
            continue;
        }
        if (key == "#texture_file_system" && (n.type == "image")) {
            n.p.Set("texture_file_system", json::Value(value.StringOr("")));
            continue;
        }
        if (key == "#texture" && (n.type == "image")) {
            auto path = value.StringOr("");
            if (path.size() > 1023)
                path.clear();
            n.p.Set("texture", json::Value(std::move(path)));
            continue;
        }
        if (key.size() < 2 || key[0] != '#' || value.IsNull())
            continue;
        const std::string_view prop = std::string_view(key).substr(1);

        if (prop == "text") {
            const auto* declared = n.src->props.Find("text");
            if (declared && declared->IsString() && declared->StringOrEmpty() != "#text" &&
                Dynamic(*declared))
                continue;
        }
        if (BagOverridesProperty(prop))
            n.p.Set(prop, value);
    }

    // Expose the font chosen by the native host to both layout and its scene renderer.
    if (n.IsLabel() && services.resolveFont && !services.fonts) {
        const auto* backup = n.Get("backup_font_type");
        if (backup && backup->IsString() && !backup->StringOrEmpty().empty()) {
            const auto primary = FindFontKind(n.Str("font_type"));
            if (!primary || services.resolveFont(*primary) != *primary) {
                const auto fallback = FindFontKind(backup->StringOrEmpty());
                if (fallback && services.resolveFont(*fallback) == *fallback)
                    n.p.Set("font_type", *backup);
            }
        }
    }
}

std::string Evaluator::ResolveText(LNode& n, const Vars* vars) {
    if (const auto* display = n.bag.Find("#edit_display_text"); display && display->IsString())
        return display->StringOrEmpty();
    const json::Value* t = n.p.Find("text");
    std::string text;
    if (t && t->IsString())
        text = t->StringOrEmpty();
    else if (t && (t->IsNumber() || t->IsBool()))
        text = t->Text();
    if (!t || t->IsNull()) {
        json::Value b;

        if (Lookup(n, "#text", vars, b))
            text = b.Text();
    }
    if (!n.Bool("localize", true) || !services.localize || text.empty())
        return text;
    text = services.localize(text);
    // Hosts pass format arguments for %s/%d/%1 slots through the "#text_arguments" binding.
    std::vector<std::string> arguments;
    json::Value bound;
    if (const auto* given = n.bag.Find("#text_arguments"))
        bound = *given;
    else
        Lookup(n, "#text_arguments", vars, bound);
    if (bound.IsArray())
        for (const auto& argument : bound.ArrayOrEmpty() | std::views::take(64))
            arguments.push_back(argument.Text());
    else if (!bound.IsNull())
        arguments.push_back(bound.Text());
    return format_localized(text, arguments, [this](std::string_view key) {
        return services.localize(std::string(key));
    });
}

}
