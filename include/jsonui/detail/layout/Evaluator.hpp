#pragma once
#include "jsonui/detail/FastHash.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiLayout.hpp"
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace jsonui::engine::layout {
class Dim;

struct Collection {
    std::string name;
    int index;
    std::string identity{};
    double age = 0;
};

class Evaluator {
  public:
    Evaluator(const UiData& data, const UiServices& services);

    std::unique_ptr<LNode> Instantiate(const Node& node, const std::vector<Collection>& outerCollections,
                                       const Vars* factoryVars, int parentLayer, float inheritedAlpha,
                                       bool parentEnabled = true, bool parentVisible = true,
                                       const char* runtimeName = nullptr, bool artwork = false,
                                       std::string_view generatedScope = {},
                                       const LNode* propertyBagOwner = nullptr,
                                       const Vars* creationProperties = nullptr);

    void Measure(LNode& n, float pw, float ph, float fillW, float fillH, float sibW, float sibH,
                 bool viewport = false);

    void Place(LNode& n, float ax, float ay);

    void FitScrollbars(LNode& n, bool provisional = false);
    void ResolvePageIndicators(LNode& n);
    void LayoutTooltips(LNode& root, float width, float height);

    void FitSliders(LNode& n);

    // Incremental evaluation: index `previous` (the last tree) and mark which of its controls no
    // longer match the host data. Instantiate then reuses the rest.
    void PrepareReuse(std::unique_ptr<LNode>& previous);

    void EnableMemo(bool on) noexcept {
        memoize = on;
    }

    // Ends reuse: controls instantiated later (fitted grid items built while measuring) are built
    // anew, like a full evaluation does; the binding records the previous tree points to may be
    // gone by then.
    void EndReuse() noexcept {
        previous.clear();
        previousRoot = nullptr;
    }

    AnimHost::KeyViews previousInstances;
    std::unique_ptr<RetainedLayout>* retained = nullptr;
    bool mayKeepLayout = false, keptLayout = false;
    bool reopened = false; // the host opened the screen again since the previous tree
    // Valid only for a fully adopted, single ordinary scroll view.
    LNode* retainedView = nullptr;
    LNode* retainedViewport = nullptr;
    LNode* retainedThumb = nullptr;
    std::vector<LNode*> retainedContent;
    bool UpdateScrollPlacement();
    bool hasScroll = false, hasSlider = false, hasTooltip = false;
    void NoteType(std::string_view type) {
        hasScroll |= type == "scroll_view";
        hasSlider |= type == "slider";
        hasTooltip |= type == "tooltip_trigger";
    }

    bool HasFittedGrids() const {
        return !fittedGrids.empty();
    }

    std::size_t reused = 0;
    std::size_t built = 0; // controls instantiated anew (kept or dropped), not reused
    size_t instantiated = 0;

    // A collision only triggers an extra tree search. FindControl compares the full id.
    ControlIdFilter idFilter;
    void NoteId(std::string_view id) {
        if (!id.empty())
            idFilter[detail::fast_string_hash{}(id) % idFilter.size()] = true;
    }

  private:
    const UiData& data;
    const UiServices& services;
    mutable std::unordered_map<std::string, std::optional<json::Value>> globals;
    mutable std::unordered_map<std::string, int> collectionSizes;
    bool Global(const std::string& name, json::Value& out) const;
    int CollectionSize(const std::string& name) const;
    bool ReadGlobal(const std::string& name, json::Value& out) const;
    int ReadCollectionSize(const std::string& name) const;
    bool CollectionValue(const std::string& collection, int index, const std::string& binding,
                         json::Value& out) const;
    FactoryItems Factory(const std::string& name) const;
    FactoryItems ReadFactory(const std::string& name) const;
    mutable std::unordered_map<std::string, FactoryItems> factories;

    std::unordered_map<std::string, int> radioIndices;
    std::unordered_map<const Node*, std::vector<std::size_t>> childOrders;
    std::unordered_map<const Node*, std::vector<std::size_t>> propertyOrders;

    struct NameScope {
        NameScope* parent = nullptr;
        const LNode* owner = nullptr;
        std::vector<const LNode*> pendingChildren;
        std::size_t childIndex = 0;
    };

    struct ScopeGuard {
        NameScope*& current;
        NameScope* previous;

        ScopeGuard(NameScope*& current, NameScope& next) : current(current), previous(current) {
            current = &next;
        }

        ~ScopeGuard() {
            current = previous;
        }
    };

    NameScope* activeScope = nullptr;

    // The control whose instantiation is running; host reads are logged into its memo.
    LNode* recording = nullptr;
    bool memoize = false;
    void Record(EvalRead read) const;
    // The control being built depends on something reads cannot capture (animation, other controls).
    void Volatile(const char* reason = "unspecified") const;
    void SiblingView() const;
    // The control being built reads a control found by searching the whole tree.
    void TreeView() const;
    static std::uint8_t ParentEscape(std::uint8_t childEscape) noexcept {
        return childEscape == NodeMemo::kEscapeRoot ? childEscape : childEscape > 0 ? childEscape - 1 : 0;
    }
    bool Requery(const EvalRead& read) const;
    bool SameReads(const std::vector<const EvalRead*>& reads) const;

    struct PreviousNode {
        LNode* node;
        LNode* parent;
        std::size_t index;
    };

    // Several controls can share an instance key (siblings repeated from the same path); they are
    // told apart by their source node and taken in build order.
    // Most paths have one candidate. Allocate extra storage only for duplicate siblings.
    struct Candidates {
        PreviousNode first{};
        std::vector<PreviousNode> more;
        void add(PreviousNode entry) {
            if (!first.node)
                first = entry;
            else
                more.push_back(entry);
        }
    };
    std::unordered_map<std::string_view, Candidates, detail::fast_string_hash> previous;
    std::unique_ptr<LNode>* previousRoot = nullptr;
    std::unique_ptr<LNode> spare; // a control that was given up for a kept one, ready for the next
    std::unique_ptr<LNode> TryReuse(const std::string& key, const Node& node, const Vars* factoryVars,
                                    int parentLayer, float inheritedAlpha, bool parentEnabled,
                                    bool parentVisible, const char* runtimeName, bool artwork, double age,
                                    const std::shared_ptr<const Vars>& inheritedCreation,
                                    const Vars* creationProperties);
    void Adopt(LNode& reused, bool child);
    static void Inherit(LNode& n, float inheritedAlpha, int parentLayer);
    // Folds a kept child's memo into its parent's (variable reads, reusability, build order).
    static void Keep(NodeMemo& parent, NodeMemo& child);
    static void MergeVarReads(NodeMemo& into, const NodeMemo& from);
    // `levels`: how far `from`'s control is below `into`'s.
    static void MergeViewSources(NodeMemo& into, const NodeMemo& from, std::uint8_t levels);
    int widgetDepth = 0;
    // Nesting depth of the control being instantiated, and that of the innermost control whose
    // widget visuals rewrite its descendants (an edit box): those descendants are reused only
    // together with it.
    int buildDepth = 0, rewriteDepth = -1;
    // While measuring a control's children: whether its width / height is derived from them
    // (its "100%c" or content-sized stack). A stack panel's default extent is its children's
    // sum then, as when the parent's extent is unknown.
    bool parentWFromChildren = false, parentHFromChildren = false;
    int artworkDepth = 0;
    bool artworkAnimationActive = true;

    // Variables are layered instead of copied: a control's conditional variables (and a factory
    // item's variables) live in their own small map whose parent is the enclosing scope's map.
    // Copying every inherited $variable for every control used to dominate layout time.
    std::unordered_map<const Vars*, const Vars*> varParents;

    struct VarLayer {
        Evaluator& owner;
        const Vars* layer;

        VarLayer(Evaluator& owner, const Vars& layer, const Vars* parent) : owner(owner), layer(&layer) {
            owner.varParents.insert_or_assign(&layer, parent);
        }

        ~VarLayer() {
            owner.varParents.erase(layer);
        }

        VarLayer(const VarLayer&) = delete;
        VarLayer& operator=(const VarLayer&) = delete;
    };

    const json::Value* FindVar(const Vars* vars, const std::string& name) const;
    // All variables visible from `vars`, nearest layer winning (for whole-map substitution).
    Vars FlattenVars(const Vars* vars) const;
    Collection Row(const std::string& name, int index) const;
    mutable std::vector<std::pair<const LNode*, std::string>> defaultReads;
    void MaterializeDefaults(LNode& n, const Vars* vars) const;

    static std::string ControlName(std::string control);
    const LNode* FindControl(const std::string& name, bool siblingOnly, bool ancestorOnly = false,
                             const NameScope** anchor = nullptr) const;
    // Ids of controls instantiated (not reused) so far in this evaluation, for view lookups.
    std::unordered_set<std::string, detail::fast_string_hash, std::equal_to<>> freshNames;
    // A factory or collection read changed since the previous evaluation (controls may reorder).
    bool structuralChange = false;
    const LNode* FindViewSource(const LNode& node, const json::Value& binding, const Vars* vars) const;

    void WrapFinal(LNode& n);

    void WrapLines(const std::string& text, float scale, FontKind font, float wrapWidth,
                   std::vector<std::string>& out, bool breakLongWords) const;

    bool Lookup(const LNode& n, const std::string& name, const Vars* vars, json::Value& out) const;

    json::Value Resolve(const LNode& n, const json::Value& v, const Vars* vars) const;

    std::string bindingKey; // scratch space of ApplyBindings
    void ApplyBindings(LNode& n, const std::vector<Collection>& collections, const Vars* vars,
                       bool parentVisible);
    void ApplyOffsetBinding(LNode& n, std::string_view target, const Vars* vars) const;

    json::Value ResolveValue(const LNode& n, const json::Value& v, const Vars* vars) const;
    static bool Dynamic(const json::Value& v);
    void ResolveProps(LNode& n, const Vars* vars, bool dynamicOnly = false);

    std::string ResolveText(LNode& n, const Vars* vars);

    void RunAnimation(const std::string& ref, const std::string& ns, const std::string& key, LNode* n,
                      std::unordered_map<std::string, json::Value>& out, const Vars* vars = nullptr,
                      const json::Value* inlineHead = nullptr);

    void ApplyAnimations(LNode& n, const std::string& instanceKey, const Vars* vars);
    // What one RunAnimation call depended on, for settled-track reuse.
    struct AnimTrace {
        std::vector<std::pair<std::string, std::uint64_t>> events;
        bool settled = false; // finished, or waiting on an event: output is constant until a read changes
        bool hasRec = false;
    };
    AnimTrace* animTrace = nullptr;
    // Definitions asked for in this evaluation: rows of a list usually run the same animation.
    struct AnimationDefinition {
        std::shared_ptr<const json::Value> value;
        bool usesVariables = false;
    };
    std::unordered_map<std::string, AnimationDefinition> animationDefinitions;
    std::shared_ptr<const json::Value> DefineAnimation(const std::string& ref, const std::string& ns,
                                                       const Vars* vars);
    // Runs one track and records a settled read for it, or marks the control volatile.
    void RunTracked(const std::string& ref, const std::string& ns, const std::string& key, LNode* n,
                    std::unordered_map<std::string, json::Value>& out, const Vars* vars,
                    const json::Value* inlineHead = nullptr);
    json::Value SubstituteVars(const json::Value& value, const Vars* vars) const;
    void ResolveCycler(LNode& n);
    void ResolveWheelStates(LNode& wheel, const Vars* vars) const;

    const std::string& AnimKey(const LNode& n) const;

    float AnimatedAlpha(const std::string& reference, std::string_view path) const;

    void GridDimensions(const LNode& n, int& cols, int& rows) const;
    static bool GridVertical(const LNode& grid);
    struct FittedGrid {
        std::vector<Collection> collections;
        Vars variables;
        std::string generatedScope;
        std::vector<const LNode*> ancestors;
        bool parentVisible;
        std::size_t first, count;
        int limit;
    };
    std::unordered_map<const LNode*, FittedGrid> fittedGrids;
    struct PageIndicator {
        std::vector<Collection> collections;
        Vars variables;
        std::string generatedScope;
        bool parentVisible;
    };
    std::unordered_map<const LNode*, PageIndicator> pageIndicators;
    struct SiblingFactoryOutput {
        std::vector<std::unique_ptr<LNode>> children;
        int maximum;
        bool front;
    };
    std::unordered_map<const LNode*, SiblingFactoryOutput> siblingFactoryOutputs;
    std::vector<std::shared_ptr<Node>> factoryVariants;
    void AttachSiblingFactoryOutputs(LNode& owner);
    void ArrangeFactoryChildren(LNode& owner, std::size_t generated, int maximum, bool front);
    std::unique_ptr<LNode> InstantiateGridItem(LNode& grid, const std::vector<Collection>& collections,
                                               const Vars* vars, bool parentVisible,
                                               std::string_view generatedScope, int index);
    void ForgetSubtree(const LNode& child);
    void FitGridChildren(LNode& grid, FittedGrid& fit, float width, float height);

    static bool StackVertical(const LNode& n);

    void SizeSpecs(LNode& n, Dim& w, Dim& h) const;

    void Intrinsic(LNode& n, float pw, float ph, const Dim& wd, float fillW, float sibW,
                   float& iw, float& ih);
    void MeasureLabel(LNode& n, float wrap, float& iw, float& ih);

    float FontScale(const LNode& n) const;

    FontKind LabelFont(const LNode& n) const;

    struct WidthKey {
        std::string text;
        uint32_t scale;
        FontKind font;
        bool operator==(const WidthKey&) const = default;
    };

    struct WidthHash {
        size_t operator()(const WidthKey& key) const {
            return std::hash<std::string>{}(key.text) ^ (static_cast<size_t>(key.scale) * 0x9e3779b9u) ^
                   static_cast<size_t>(key.font);
        }
    };

    mutable std::unordered_map<WidthKey, float, WidthHash> widths;
    float Measure(const std::string& text, float scale, FontKind font) const;

    float LineHeight(float scale, FontKind font) const;
    float FirstLineBox(float scale, FontKind font, float padding) const;
    float LineStep(float scale, FontKind font, float padding) const;

    void LayoutText(const std::string& text, float scale, FontKind font, float wrapWidth, int& lines,
                    float& width, bool breakLongWords) const;

    void ClampSize(const LNode& n, float pw, float ph, float& w, float& h, int onlyAxis = -1) const;

    void MeasureChildren(LNode& n, std::vector<LNode*>& live, float w, float h, bool isStack, bool vertical,
                         bool isGrid);

    bool KnownAtFirst(const Dim& d, float parent, float fill, float sib, float intrinsic) const;

    void GridShape(const LNode& n, const std::vector<LNode*>& live, float width, float height, int& cols,
                   int& rows) const;

    static bool GridCell(const LNode& grid, const LNode& child, size_t index, int cols, int rows, size_t& col,
                         size_t& row);

    void GridMetrics(LNode& n, const std::vector<LNode*>& live, float availW, float availH,
                     std::vector<float>& colWidth, std::vector<float>& rowHeight) const;

    void GridExtent(LNode& n, std::vector<LNode*>& live, float availW, float availH, float& w,
                    float& h) const;

    void PlaceGrid(LNode& n, std::vector<LNode*>& live, float ax, float ay);

    static void AnchorFraction(std::string_view name, float& fx, float& fy);

    void AnchorPosition(const LNode& k, float pw, float ph, float& x, float& y) const;

    void Offset(const LNode& k, float pw, float ph, float& x, float& y) const;

    NodeMemo::Placement PlacementOf(LNode& k, float pw, float ph, bool anchored) const;
};
}
