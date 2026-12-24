#include "jsonui/detail/layout/BindingOrder.hpp"
#include "jsonui/detail/JsonUi.hpp"
#include "jsonui/detail/UiExpr.hpp"

#include <algorithm>
#include <functional>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace jsonui::engine::layout {
namespace {
using Edges = std::vector<std::vector<std::size_t>>;
constexpr auto ambiguous = static_cast<std::size_t>(-1);

const std::string& Property(const json::Value& binding, const char* key) {
    static const json::Value missing;
    const auto* value = binding.Find(key);
    return (value ? *value : missing).StringOrEmpty();
}

std::string SourceName(const json::Value& binding) {
    auto name = Property(binding, "source_control_name");
    if (IsExpression(name) && name.find_first_of("#$") == std::string::npos) {
        json::Value resolved;
        if (EvalExpression(name, {}, resolved))
            name = resolved.StringOr("");
    }
    const auto first = name.find_first_not_of(" ('\"\t");
    if (first == std::string::npos)
        return {};
    const auto last = name.find_last_not_of(" )'\"\t");
    return name.substr(first, last - first + 1);
}

bool Flag(const json::Value& binding, const char* key) {
    const auto* value = binding.Find(key);
    return value && (value->BoolOr(false) || value->NumberOr(0) != 0);
}

bool IsView(const json::Value& binding) {
    return Property(binding, "binding_type") == "view";
}

bool Gated(const json::Value& binding) {
    if (IsView(binding) || Property(binding, "binding_type") == "collection_details")
        return false;
    const auto& condition = Property(binding, "binding_condition");
    return condition == "visible" || condition == "always_when_visible" || condition == "visibility_changed";
}

std::vector<std::size_t> Sort(const Edges& dependencies) {
    const auto count = dependencies.size();
    std::vector<std::size_t> remaining(count);
    Edges dependents(count);
    bool any = false;
    for (std::size_t i = 0; i < count; ++i) {
        remaining[i] = dependencies[i].size();
        any |= remaining[i] != 0;
        for (const auto source : dependencies[i])
            dependents[source].push_back(i);
    }
    if (!any)
        return {};
    std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<>> ready;
    for (std::size_t i = 0; i < count; ++i)
        if (!remaining[i])
            ready.push(i);
    std::vector<std::size_t> result;
    result.reserve(count);
    while (!ready.empty()) {
        const auto i = ready.top();
        ready.pop();
        result.push_back(i);
        for (const auto dependent : dependents[i])
            if (!--remaining[dependent])
                ready.push(dependent);
    }
    for (std::size_t i = 0; i < count; ++i)
        if (remaining[i])
            result.push_back(i);
    return result;
}

void Add(Edges& edges, std::size_t target, std::size_t source) {
    if (target != source && std::ranges::find(edges[target], source) == edges[target].end())
        edges[target].push_back(source);
}

void Index(std::unordered_map<std::string_view, std::size_t>& index, std::string_view name, std::size_t i) {
    const auto [it, inserted] = index.try_emplace(name, i);
    if (!inserted && it->second != i)
        it->second = ambiguous;
}

ViewReferences OwnReferences(const Node& node) {
    ViewReferences references;
    for (const auto& binding : node.bindings) {
        if (!IsView(binding))
            continue;
        const bool sibling = Flag(binding, "resolve_sibling_scope");
        if (!sibling && Flag(binding, "resolve_ancestor_scope"))
            continue;
        if (auto source = SourceName(binding); !source.empty())
            (sibling ? references.siblings : references.anywhere).insert(std::move(source));
    }
    return references;
}

// Moves what a child's branch looks up in the whole tree to the branch of its parent.
void Lift(ViewReferences& into, ViewReferences& child) {
    if (into.anywhere.size() < child.anywhere.size())
        into.anywhere.swap(child.anywhere);
    into.anywhere.merge(child.anywhere);
}

ViewReferences CollectReferences(const Node& node) {
    auto references = OwnReferences(node);
    for (const auto& child : node.children) {
        auto below = CollectReferences(*child);
        Lift(references, below);
    }
    return references;
}

std::vector<std::size_t> OrderChildren(const Node& node, const std::vector<ViewReferences>& references) {
    const auto count = node.children.size();
    if (count < 2)
        return {};
    struct Sources {
        std::vector<std::size_t> branches;
        bool certain = false;
    };

    struct Candidate {
        const Node* node;
        std::size_t branch;
        bool canBeIgnored;
    };

    std::unordered_map<std::string_view, Sources> sources;
    for (const auto& branch : references) {
        for (const auto& name : branch.siblings)
            sources.try_emplace(name);
        for (const auto& name : branch.anywhere)
            sources.try_emplace(name);
    }
    auto uncertain = sources.size();
    if (const auto own = sources.find(node.name); own != sources.end()) {
        own->second.certain = true;
        --uncertain;
    }
    if (!uncertain)
        return {};
    std::vector<Candidate> queue;
    for (std::size_t i = 0; i < count; ++i)
        queue.push_back({node.children[i].get(), i, false});
    for (std::size_t i = 0; i < queue.size() && uncertain; ++i) {
        const auto [candidate, branch, ancestorCanBeIgnored] = queue[i];
        const auto source = sources.find(candidate->name);
        if (source == sources.end() && candidate->children.empty())
            continue;
        const bool canBeIgnored = ancestorCanBeIgnored || candidate->props.Find("ignored");
        if (source != sources.end() && !source->second.certain) {
            source->second.branches.push_back(branch);
            source->second.certain = !canBeIgnored;
            uncertain -= !canBeIgnored;
        }
        for (const auto& child : candidate->children)
            queue.push_back({child.get(), branch, canBeIgnored});
    }
    Edges edges(count);
    for (std::size_t i = 0; i < count; ++i)
        for (const auto* names : {&references[i].siblings, &references[i].anywhere})
            for (const auto& name : *names)
                for (const auto branch : sources.at(name).branches)
                    Add(edges, i, branch);
    return Sort(edges);
}
}

std::vector<std::size_t> ChildBindingOrder(const Node& node) {
    if (node.children.size() < 2)
        return {};
    std::vector<ViewReferences> references;
    references.reserve(node.children.size());
    for (const auto& child : node.children)
        references.push_back(CollectReferences(*child));
    return OrderChildren(node, references);
}

std::vector<std::size_t> ChildBindingOrder(const Node& node, BranchReferences& branches) {
    std::vector<ViewReferences> references(node.children.size());
    for (std::size_t i = 0; i < references.size(); ++i)
        if (auto kept = branches.extract(node.children[i].get()); !kept.empty())
            references[i] = std::move(kept.mapped());
    auto order = OrderChildren(node, references);
    auto own = OwnReferences(node);
    for (auto& child : references)
        Lift(own, child);
    // Controls that were dropped leave their entry behind: replace one at the same address.
    if (own.siblings.empty() && own.anywhere.empty())
        branches.erase(&node);
    else
        branches.insert_or_assign(&node, std::move(own));
    return order;
}

std::vector<std::size_t> PropertyBindingOrder(const Node& node) {
    const auto count = node.bindings.size();
    if (count < 2 || std::ranges::none_of(node.bindings, IsView))
        return {};
    std::unordered_map<std::string_view, std::size_t> producers;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& binding = node.bindings[i];
        const auto& type = Property(binding, "binding_type");
        if (type == "none" || type == "collection_details")
            continue;
        std::string_view target =
            Property(binding, IsView(binding) ? "target_property_name" : "binding_name_override");
        if (target.empty() && !IsView(binding))
            target = Property(binding, "binding_name");
        if (target.starts_with('#') && target.find_first_of(" ()\t") == std::string_view::npos)
            Index(producers, target, i);
    }
    Edges edges(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& binding = node.bindings[i];
        if (!IsView(binding))
            continue;
        const auto source = SourceName(binding);
        if (!source.empty() && source != node.name)
            continue;
        const auto it = producers.find(Property(binding, "source_property_name"));
        if (it == producers.end() || it->second == ambiguous || it->second == i ||
            Gated(node.bindings[it->second]) != Gated(binding))
            continue;
        Add(edges, i, it->second);
    }
    return Sort(edges);
}
}
