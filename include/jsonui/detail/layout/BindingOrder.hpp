#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace jsonui::engine {
struct Node;

namespace layout {
std::vector<std::size_t> ChildBindingOrder(const Node& node);

// Controls that the view bindings of a branch look up by name.
struct ViewReferences {
    std::unordered_set<std::string> siblings; // by its topmost control, next to itself
    std::unordered_set<std::string> anywhere; // by any of its controls, in the whole tree
};

// The same order while a tree is built from the bottom up: takes what was kept for the children
// and keeps what the branch of `node` references.
using BranchReferences = std::unordered_map<const Node*, ViewReferences>;
std::vector<std::size_t> ChildBindingOrder(const Node& node, BranchReferences& branches);
std::vector<std::size_t> PropertyBindingOrder(const Node& node);
}
}
