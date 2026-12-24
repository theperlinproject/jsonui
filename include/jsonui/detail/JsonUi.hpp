#pragma once
#include "jsonui/value.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace jsonui::engine {
using Vars = std::unordered_map<std::string, json::Value>;

class UiLibrary {
  public:
    struct Def {
        const json::Value* json = nullptr;
        std::string key;
        std::string ns;
        std::size_t sourceFile = 0;
        const json::Value* resolvedJson = nullptr;
    };

    void SetRoots(std::vector<std::string> roots);
    bool Scan();
    bool Changed() const;

    const Def* Find(const std::string& ns, const std::string& name);

    const std::unordered_map<std::string, std::vector<std::pair<std::string, const json::Value*>>>*
    Nested(const std::string& ns);
    const Vars& GlobalVariables();

    using DefinitionFilter = std::function<bool(std::string_view, std::string_view, std::string_view)>;
    using GlobalsObserver = std::function<void(const Vars&)>;

    void SetDefinitionFilter(DefinitionFilter filter) {
        definitionFilter = std::move(filter);
    }

    void SetGlobalsObserver(GlobalsObserver observer) {
        globalsObserver = std::move(observer);
    }

    void SetPackRoots(std::vector<std::string> roots);

    // Native (engine-supplied) variables layered over pack globals.
    void SetNativeVariables(Vars natives) {
        nativeVars = std::move(natives);
        globalsLoaded = false;
        globals.clear();
    }

    std::vector<std::string> References();
    static std::shared_ptr<UiLibrary> WithDocument(std::shared_ptr<UiLibrary> base, json::Value document);

    const std::vector<std::string>& Problems() const {
        return problems;
    }

    size_t FileCount() const {
        return files.size();
    }

    size_t NamespaceCount() const {
        return namespaces.size();
    }

    bool Has(const std::string& ns) const {
        return namespaces.contains(ns);
    }

    bool DefinedBefore(const std::string& ns, size_t root) const;

    size_t RootCount() const {
        return roots.size();
    }

  private:
    struct File {
        std::string rel;
        std::string path;
        size_t root = 0;
        uint64_t stamp = 0;
        std::string ns;
        std::shared_ptr<const json::Value> document;
        bool replaceDefinitions = false;
    };

    struct Namespace {
        std::vector<size_t> files;
        bool loaded = false;
        std::unordered_map<std::string, Def> defs;

        std::unordered_map<std::string, std::vector<std::pair<std::string, const json::Value*>>> nested;
    };

    void LoadNamespace(const std::string& name, Namespace& ns, std::span<const std::size_t> entries);
    void RegisterPackDefinitions();
    void LoadPackResource(std::vector<Def>& definitions, std::span<const File> layers);
    static uint64_t Stamp(const std::string& path);

    std::vector<std::string> roots;
    std::vector<File> files;
    std::unordered_map<std::string, Namespace> namespaces;
    std::deque<json::Value> documents;
    std::shared_ptr<UiLibrary> parentLibrary;
    Vars globals;
    std::vector<std::optional<std::string>> archivedGlobals;
    Vars nativeVars;
    bool globalsLoaded = false;
    bool packRoots = false;
    DefinitionFilter definitionFilter;
    GlobalsObserver globalsObserver;
    std::string globalsPath;
    std::vector<std::string> problems;
    std::vector<std::string> watched;
    std::vector<std::string> watchedArchiveDirectories;
    size_t watchedJsonCount = 0;
    size_t watchedArchiveCount = 0;
    std::vector<std::pair<std::string, uint64_t>> stamps;
};

struct Node;

struct DeferredFactory {
    std::string key, ns, parentPath;
    std::shared_ptr<const Vars> vars;
    int depth = 0;
    bool attempted = false;
    std::shared_ptr<Node> compiled;
};

struct FactoryControl {
    std::string first;
    std::shared_ptr<Node> second;
    std::shared_ptr<DeferredFactory> deferred;
};

inline const json::Value* FactoryConfig(const json::Value& properties, std::string_view type) {
    if (type == "factory") {
        const auto* name = properties.Find("control_name");
        const auto* ids = properties.Find("control_ids");
        if ((name && !name->IsNull()) || (ids && !ids->IsNull()))
            return &properties;
    }
    const auto* config = properties.Find("factory");
    return config && config->IsObject() ? config : nullptr;
}

struct Node {
    std::string name;
    std::string path;
    json::Value props = json::Value::MakeObject();
    std::vector<json::Value> bindings;
    std::vector<std::string> bindingSignatures;
    bool hasBindingPlan = false;
    // Set by a form host only on independent, title-selected panels.
    bool deferDisabledPanel = false;
    std::vector<std::size_t> childBindingOrder, propertyBindingOrder;

    std::vector<json::Value> conditionalVariables;
    std::vector<std::unique_ptr<Node>> children;
    std::unique_ptr<Node> gridTemplate;
    std::vector<FactoryControl> factoryControls;
    std::shared_ptr<const Vars> factoryVariables;
    std::string type;
    std::string ns;
};

struct BuildReport {
    size_t nodes = 0;
    std::unordered_set<std::string> structuralBindings;
    std::unordered_set<std::string> missingControls;
    std::unordered_set<std::string> unresolvedVariables;
    std::unordered_set<std::string> invalidControls;
};

std::unique_ptr<Node> BuildTree(UiLibrary& library, const std::string& reference, const Vars& rootVars,
                                BuildReport& report, bool deferFactories = false,
                                const Vars* screenBindings = nullptr, const Vars* environment = nullptr);
std::shared_ptr<Node> CompileFactory(UiLibrary& library, DeferredFactory& factory, BuildReport& report,
                                     const Vars* environment = nullptr);
std::shared_ptr<Node> SpecializeFactory(UiLibrary& library, const DeferredFactory& factory, const Vars& vars,
                                        BuildReport& report, const Vars* environment = nullptr);

json::Value Substitute(const json::Value& value, const Vars& vars,
                       std::unordered_set<std::string>* unresolved = nullptr);
// Substitution that asks `lookup` for each variable it meets, so a caller can see (and record)
// exactly which variables the value depends on.
using VarLookup = std::function<const json::Value*(const std::string&)>;
json::Value Substitute(const json::Value& value, const VarLookup& lookup);
}
