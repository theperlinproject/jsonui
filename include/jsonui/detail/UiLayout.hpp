#pragma once
#include "jsonui/animation.hpp"
#include "jsonui/assets.hpp"
#include "jsonui/detail/FastHash.hpp"
#include "jsonui/detail/FontKind.hpp"
#include "jsonui/detail/JsonUi.hpp"
#include "jsonui/detail/UiTextureMeta.hpp"
#include "jsonui/value.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace jsonui {
class font_system;
}

namespace jsonui::engine {
struct FactoryItem {
    std::string id;
    Vars vars;
    std::string collection{};
    int index = -1;
    std::string identity{};
    double age = 0;
    Vars properties;
    std::string name;
};

// Shared by the evaluation that asked for them and the controls built from them.
using FactoryItems = std::shared_ptr<const std::vector<FactoryItem>>;

class UiData {
  public:
    virtual ~UiData() = default;
    virtual bool Global(const std::string& name, json::Value& out) const = 0;

    virtual int CollectionSize(const std::string& collection) const {
        return 0;
    }

    virtual std::string CollectionIdentity(const std::string&, int) const {
        return {};
    }

    virtual bool CollectionValue(const std::string& collection, int index, const std::string& binding,
                                 json::Value& out) const {
        return false;
    }

    virtual std::vector<FactoryItem> Factory(const std::string& name) const {
        return {};
    }
};

struct AnimHost {
    struct Rec {
        struct SheetState {
            struct TextureExtent {
                std::string texture;
                std::string provider;
                std::array<int, 2> physical{};
                std::array<float, 2> authored{};
                bool operator==(const TextureExtent&) const = default;
            };

            std::optional<double> resetAt;
            std::optional<double> lastUpdate;
            std::optional<TextureExtent> extent;
            std::optional<double> extentPresentedAt;
            float elapsed = 0;
            int frame = 0;
            bool descending = false;
        };

        double start = 0;
        uint64_t seen = 0;
        bool finished = false;
        std::string destroyName, transitionEvent;
        double lastTick = 0, activation = 0, transitionUntil = 0;
        double stepStart = 0, stepDuration = 0;
        std::string ownerKey;
        size_t step = 0;
        std::vector<SheetState> sheets;
        bool started = false;
        bool needsPresentation = false;
        std::optional<double> presentedAt;
        uint64_t playSerial = 0, resetSerial = 0, headPlaySerial = 0;
        std::string definitionSignature;
        std::unordered_map<std::string, json::Value> written;
        json::Value stepFrom, stepTo;

        bool WaitingForSheetExtent() const {
            return step < sheets.size() && sheets[step].extent && !sheets[step].extentPresentedAt;
        }
    };

    double now = 0;

    struct UpdateInterval {
        double begin;
        double end;
    };

    std::vector<UpdateInterval> pendingUpdates;
    bool explicitUpdates = false;
    uint64_t epoch = 0;
    bool animating = false;
    std::unordered_map<std::string, Rec> recs;

    struct BindingRec {
        json::Value value;
        std::size_t ownerSize = 0; // the record's key starts with the instance key of its control
        uint64_t seen = 0;
        bool hasValue = false, visible = false, previousVisible = false;
        bool readOnce = false, delivered = false;
    };

    // Keys are long (instance path + binding signature). The transparent hash lets incremental
    // validation look a record up with a hash computed once, when the read was recorded.
    std::unordered_map<std::string, BindingRec, detail::hashed_view_hash, detail::hashed_view_equal> bindingRecs;
    std::size_t seenBindingRecs = 0; // how many of them were seen in this epoch
    std::unordered_map<std::string, std::array<float, 4>> imageSlices;
    struct AnchoredOffset {
        std::array<float, 2> fractions{};
        bool relative = true;
    };
    std::unordered_map<std::string, AnchoredOffset> anchoredOffsets;
    using KeySet = std::unordered_set<std::string, detail::fast_string_hash, std::equal_to<>>;
    // Views of the instance keys of the controls in the evaluated tree: valid while that tree lives
    // (an EvaluationCache can retain replaced trees; see EvaluationCache::retainRetired).
    using KeyViews = detail::hashed_view_set;
    // Only selected artwork subtrees that contain authored animation tracks.
    KeySet activeWidgetArtwork;
    KeyViews liveInstances;
    KeyViews evaluatedAnimationOwners;
    std::deque<std::string> liveStorage; // keys of live controls that were not kept in the tree
    std::unordered_map<std::string, double> events;
    std::unordered_map<std::string, uint64_t> eventSerials;
    uint64_t nextEventSerial = 0;
    std::unordered_set<std::string> observedEvents;
    bool replayNeeded = false;
    // Set by Reopen() for the next evaluation.
    bool reopened = false;
    animation_notifications notifications;
    std::string rootKey;
    KeySet destroyed;
    KeySet destroyedSeen;

    double TransitionRemaining(const std::string& event) const {
        const auto serial = eventSerials.find(event);
        if (serial == eventSerials.end())
            return 0;
        if (event == "screen.exit_pop") {
            const auto end = eventSerials.find("screen.exit_end");
            if (end != eventSerials.end() && end->second > serial->second)
                return 0;
        }
        double remaining = 0;
        for (const auto& [key, rec] : recs)
            if (rec.transitionEvent == event && rec.playSerial == serial->second && rec.started &&
                !rec.finished && rec.seen == epoch)
                remaining = std::max(remaining, rec.transitionUntil - now);
        return remaining;
    }

    bool TransitionActive(const std::string& event) const {
        return TransitionRemaining(event) > 0;
    }

    void FireAt(const std::string& name, double time) {
        if (name.empty())
            return;

        const auto existing = events.find(name);
        if (existing != events.end() && existing->second > time)
            return;
        events[name] = time;
        eventSerials[name] = ++nextEventSerial;
        replayNeeded |= observedEvents.contains(name);
        animating = true;
    }

    void Fire(const std::string& name) {
        FireAt(name, now);
    }

    // Opens the screen again while its evaluated tree is kept: animations, artwork and one-time
    // bindings start over, as they would on a new tree. Binding records are emptied in place,
    // because the controls of the kept tree point at them.
    void Reopen() {
        if (rootKey.empty())
            return;
        recs.clear();
        events.clear();
        eventSerials.clear();
        activeWidgetArtwork.clear();
        notifications = {};
        for (auto& [key, record] : bindingRecs) {
            record.value = {};
            record.hasValue = record.readOnce = record.delivered = false;
            record.visible = record.previousVisible = false;
        }
        reopened = true;
        Fire("screen.entrance_push");
    }

    void Notify(animation_event event) {
        if (event.name.empty())
            return;
        FireAt(event.name, event.time);
        constexpr std::size_t maxPending = 4096;
        if (notifications.events.size() < maxPending)
            notifications.events.push_back(std::move(event));
        else
            ++notifications.dropped;
    }
};

class EvaluationCache;

struct UiServices {
    bool hostWidgetPresentation = false;
    // A host supplies #hovered/#pressed by instance key and presents animated button/toggle artwork.
    bool hostWidgetAnimationState = false;
    // Bump when anything that evaluation reads without going through UiData changes (language,
    // fonts, packs, texture metadata). An EvaluationCache starts over when it differs.
    std::uint64_t contentGeneration = 0;
    float scrollOffset = 0;
    const std::unordered_map<std::string, float>* scrollOffsets = nullptr;
    std::function<bool(const std::string&)> scrollElastic;
    std::function<std::optional<float>(const std::string&)> touchScrollbarAlpha;

    std::function<const Vars*(std::string_view)> controlProperties;

    std::function<const Vars*(std::string_view)> controlOverrides;
    std::function<FontKind(FontKind)> resolveFont;
    std::function<std::optional<float>(std::string_view, std::string_view)> alphaOverride;
    const std::unordered_map<std::string, int>* radioSelection = nullptr;
    std::function<std::shared_ptr<Node>(DeferredFactory&)> factoryTemplate;
    std::function<json::Value(const std::string& ref, const std::string& ns)> animDef;
    AnimHost* anim = nullptr;
    std::function<float(const std::string& text, float scale, FontKind font)> textWidth;
    std::function<float(float scale, FontKind font)> lineHeight;
    std::function<bool(const std::string& texture, int& width, int& height)> textureSize;
    std::function<bool(const std::string& texture, int& width, int& height)> textureBaseSize;
    std::function<std::shared_ptr<const AsepriteAnimation>(const std::string& texture)> textureAnimation;
    std::function<std::optional<texture_asset>(std::string_view, std::string_view)> textureAsset;
    std::function<std::shared_ptr<Node>(const DeferredFactory&, const Vars&)> specializedFactoryTemplate;
    const std::unordered_map<std::string, std::size_t>* cyclerPages = nullptr;
    const std::unordered_map<std::string, int>* wheelSelections = nullptr;
    std::unordered_set<std::string>* controlDiagnostics = nullptr;
    std::function<std::string(const std::string& key)> localize;
    // When set, label measurement uses the Bedrock text layout engine (fonts from the pack).
    std::shared_ptr<const font_system> fonts;
    float guiScale = 1;
    // Scroll ranges from the previous layout (for jump_to_bottom_on_update) and offsets the
    // layout itself decided this pass (written back to the widget state).
    const std::unordered_map<std::string, float>* scrollRanges = nullptr;
    const std::unordered_set<std::string>* scrollForceLatched = nullptr;
    std::unordered_set<std::string>* scrollForceWrites = nullptr;
    std::unordered_map<std::string, float>* scrollWrites = nullptr;
    // Host data is a read-only snapshot for the duration of one evaluation.
    // Opt in when callbacks are pure; never reuse these reads between frames.
    bool cacheHostReads = false;
};

// One host read made while instantiating a control, kept so the next evaluation can tell whether
// the control (and everything under it) would come out the same.
struct EvalRead {
    enum class Kind : std::uint8_t {
        Global,
        CollectionValue,
        CollectionSize,
        CollectionIdentity,
        Factory,
        State,
        Override,
        Alpha,
        Destroyed,
        Radio,     // the host's selected index of radio group `a`
        Animation, // a settled animation track `a`: its record state and the events it consults
        Cycler,    // the host's page of cycler `a`
        Wheel,     // the host's selected slice of selection wheel `a`
        Artwork,   // whether widget artwork `a` is being presented (AnimHost::activeWidgetArtwork)
        BindingRec // a binding fell back to its record's previous value: record `a`'s value then
    };
    Kind kind = Kind::Global;
    bool found = false;
    int index = -1;
    std::string a, b;
    json::Value value;
    std::optional<float> number;
    std::unique_ptr<const Vars> vars;
    FactoryItems items;

    // Animation: record state (playSerial, resetSerial, headPlaySerial, step) and, in `events`,
    // every event name the track consulted with the serial it had. `epoch` is the host's event
    // counter when recorded: while no event fired since, the per-event check is skipped.
    struct Track {
        std::array<std::uint64_t, 4> serials{};
        std::uint64_t epoch = 0;
        std::vector<std::pair<std::string, std::uint64_t>> events;
    };
    std::unique_ptr<const Track> track;
    // BindingRec: fast_string_hash of `a`, so validation does not hash the long key again.
    std::size_t keyHash = 0;
};

struct LNode;

using ControlIdFilter = std::bitset<8192>;

// An adopted subtree owns the controls and reads referenced here. Rebuilding
// its root invalidates this index before any children can move elsewhere.
struct SubtreeIndex {
    std::size_t controls = 0;
    std::vector<LNode*> placed;
    std::vector<detail::hashed_view> instances;
    std::vector<LNode*> tracked;
    std::vector<const EvalRead*> reads;
    ControlIdFilter ids;
    bool hasGrid = false;
};

// Bookkeeping for incremental evaluation; only present when an EvaluationCache is in use.
struct NodeMemo {
    std::vector<EvalRead> reads;                                          // made by this control itself
    std::vector<std::pair<std::string, std::optional<json::Value>>> vars; // $variables read in the subtree
    std::vector<AnimHost::BindingRec*> bindingRecs;                       // binding records it owns
    // How far above this control its subtree reads other controls (view bindings, factories that
    // insert into the parent): 1 reaches into the parent's subtree (resolve_sibling_scope),
    // kEscapeRoot anywhere in the tree. Such a control is reused only together with the ancestor
    // it reaches, never re-parented on its own.
    static constexpr std::uint8_t kEscapeRoot = 255;
    std::uint8_t escape = 0;
    // Controls outside the subtree that its view bindings found by searching the whole tree. They
    // do not tie the subtree to an ancestor: it is valid wherever the same search still ends at
    // the same, kept control. `up` counts the levels to the closest ancestor holding both.
    struct ViewSource {
        std::string name;
        std::uint64_t stamp;
        std::uint8_t up;
        bool operator==(const ViewSource&) const = default;
    };
    std::vector<ViewSource> viewSources;
    // Names other controls were looked up by in the subtree (view bindings): a subtree is not
    // reused when a control of such a name was newly built before it in the same evaluation.
    std::vector<std::string> viewNames;
    // The subtree searched the whole tree for a control (view binding without sibling scope):
    // besides `viewNames`, its result can change only when host factories or collections
    // reorder existing controls, which then makes it depend on the whole tree.
    bool treeLookup = false;
    // Null state reads borrow the retained control's instance key. A dropped
    // control transfers these dependencies to its parent with an owned key.
    bool absentState = false;
    bool absentOverride = false;
    // A binding condition kept the value of its record without asking the host, which `reads`
    // does not show. Records start over when the screen is opened again.
    bool fromRecord = false;
    // Radio toggles number themselves in build order per group: the group counters this subtree
    // started from (first toggle of each group) and left behind (after its last toggle).
    std::vector<std::pair<std::string, int>> radioIn, radioOut;
    // Instantiate arguments that shape the result besides the reads.
    const Node* node = nullptr;
    std::shared_ptr<const json::Value> inheritedBag;
    // Factory creation properties: inherited from above, and the ones given to this control.
    std::shared_ptr<const Vars> inheritedCreation;
    std::optional<Vars> creationProperties;
    std::string runtimeName;
    double age = 0;
    float inheritedAlpha = 1;
    int parentLayer = 0;
    bool parentEnabled = true, parentVisible = true, artwork = false, hasRuntimeName = false;
    bool artworkActive = true; // widget artwork tracks run in this subtree (presented artwork)
    // State right after instantiation; layout and widget visuals change these afterwards.
    bool visible = true, paint = true;
    bool reusable = true;        // false when it depends on animation, other controls or time
    const char* volatileReason = nullptr; // why `reusable` is false (diagnostics)
    bool animationOwner = false; // visible when built, so it registered as an animation owner
    bool animationReads = false; // `reads` holds an Animation read (Adopt refreshes those tracks)
    // Own contributions to the inherited alpha and layer, so a reused subtree follows a parent fade.
    float ownAlpha = 1;
    int ownLayer = 0;
    bool propagateAlpha = false;
    bool simplePlacement = false; // root only: no scrollbar or tooltip projection last frame
    bool adopted = false; // reused into the current tree

    // Only host-owned presentation can reuse placement. Built-in widget
    // projection can edit a child label after the dependency check.
    struct LabelWrap {
        float w, h;
        std::vector<std::string> lines;
    };

    std::unique_ptr<LabelWrap> wrap;
    std::unique_ptr<SubtreeIndex> subtree;

    // Where the control's own properties put it in a parent of that size.
    struct Placement {
        float pw, ph, w, h;
        float offsetX = 0, offsetY = 0, anchorX = 0, anchorY = 0;
        bool anchored = false; // whether the anchor was asked for (rows of a stack often have none)
    };

    std::optional<Placement> placement;
    bool stale = false;   // set while validating against a new frame
    std::uint32_t buildRank = 0, nextRank = 0;
    std::size_t keyHash = 0; // fast_string_hash of the instance key
};

struct LNode {
    const Node* src = nullptr;
    // Unique per instantiation: a reused control keeps it, a rebuilt one gets a new one.
    std::uint64_t stamp = 0;
    std::shared_ptr<const Node> ownedSource;
    std::unique_ptr<NodeMemo> memo;
    std::string type;
    std::size_t cyclePage = 0, cyclePages = 0;
    int pageIndicatorSlot = -1;
    int wheelSlice = -1;
    std::vector<std::string> wheelStates;
    bool IsImage() const { return type == "image" || type == "image_cycler"; }
    bool IsLabel() const { return type == "label" || type == "label_cycler"; }
    std::string id;
    bool visible = true, enabled = true;
    bool paint = true;

    // Widget state artwork is selected after binding evaluation. Its authored tracks
    // are activated on the same layout pass (a replay is needed only on selection changes).
    bool widgetArtwork = false, hasArtworkAnimation = false;
    bool layoutAnimationPending = false;
    std::string instanceKey;
    double initialAnimationAge = 0;
    // The age came from a factory row with a stable identity. Such a row is the same item as it
    // ages, so its age only seeds new animation tracks and must not force a rebuild.
    bool animationAgeKeyed = false;
    json::Value bag = json::Value::MakeObject();
    // Child-bag entries are separate from private properties and shared through unchanged branches.
    std::shared_ptr<const json::Value> childBag;
    std::shared_ptr<const Vars> descendantCreationProperties;

    std::vector<std::string> defaultKeys;
    std::vector<std::string> gatedBindingTargets;
    json::Value p = json::Value::MakeObject();
    std::optional<AnimHost::AnchoredOffset> anchoredOffset;
    float x = 0, y = 0, w = 0, h = 0;
    float ax = 0, ay = 0;

    float scrollTrackTop = 0, scrollTrackHeight = 0, scrollMax = 0;
    float scrollTrackX = 0, scrollTrackWidth = 0;
    float scrollOffset = 0, scrollRange = 0;
    bool scrollGesture = false, scrollGestureMotion = false, touchScrollbar = false;
    float scrollViewportLength = 0;
    bool scrollContent = false, scrollViewport = false;
    // During projection the content may be a sibling of its named viewport.
    const LNode* scrollClipSource = nullptr;
    bool scrollHorizontal = false;
    float sliderStart = 0, sliderEnd = 0;
    std::array<float, 4> sliderThumb{};
    bool sliderVertical = false;
    std::optional<float> sliderProgressRatio;
    std::optional<std::array<float, 4>> nineSliceOverride;
    int layer = 0;
    float alpha = 1.0f;
    float descendantAlpha = 1.0f;
    std::string collection;
    int index = -1;
    std::vector<std::pair<std::string, int>> outerCollectionRows;
    int CollectionIndex(std::string_view name) const {
        if (collection == name)
            return index;
        for (auto it = outerCollectionRows.rbegin(); it != outerCollectionRows.rend(); ++it) {
            if (it->first == name)
                return it->second;
        }
        return -1;
    }
    int rawChatIndex = -1;
    std::string text;
    std::vector<std::unique_ptr<LNode>> kids;

    bool measured = false;
    std::array<float, 8> measureInputs{};
    bool dependsW = false, dependsH = false;
    bool fromFactory = false;
    bool needSibW = false, needSibH = false;
    int textLines = 1;
    float textWidth = 0;
    float negativeW = 0, negativeH = 0; // authored below zero: pulls the next child of a stack back
    float textMeasureWrap = 0;
    std::vector<std::string> lines;

    std::string Str(const char* key, const std::string& fallback = {}) const {
        const json::Value* v = p.Find(key);
        return v && v->IsString() ? v->StringOrEmpty() : fallback;
    }

    double Num(const char* key, double fallback) const {
        const json::Value* v = p.Find(key);
        return v && v->IsNumber() ? v->NumberOr() : fallback;
    }

    bool Bool(const char* key, bool fallback) const {
        const json::Value* v = p.Find(key);
        if (!v)
            return fallback;
        if (v->IsBool())
            return v->BoolOr();
        if (v->IsNumber())
            return v->NumberOr() != 0;
        return fallback;
    }

    const json::Value* Get(const char* key) const {
        return p.Find(key);
    }
};

std::unique_ptr<LNode> EvaluateTree(const Node& root, const UiData& data, const UiServices& services,
                                    float guiW, float guiH);

// Non-owning index of a fully retained tree. Discard before moving any child out of it.
struct RetainedLayout {
    std::vector<const EvalRead*> reads;
    std::vector<detail::hashed_view> instances;
    std::vector<LNode*> tracked;
    std::size_t controls = 0;
};

// Keeps the previous evaluation so the next one can reuse every control whose inputs (bindings,
// collections, variables, widget state) did not change, instead of rebuilding the whole tree.
class EvaluationCache {
  public:
    void Reset() {
        retained_.reset();
        if (retainRetired && tree_)
            retired_.push_back(std::move(tree_));
        else
            tree_.reset();
        root_ = nullptr;
        digest_.reset();
        keptLayout = scrollPlacementOnly = false;
    }

    const LNode* Tree() const noexcept {
        return tree_.get();
    }

    // Compute once on demand. Kept layouts have exactly the same geometry and stamps.
    std::uint64_t Digest();

    // True only when the entire previous layout, including its placement, survived this pass.
    bool keptLayout = false;
    // Identical controls and paint properties, with new scroll placement and clips.
    bool scrollPlacementOnly = false;
    // Number of controls moved over from the previous tree and instantiated anew.
    std::size_t reusedControls = 0;
    std::size_t rebuiltControls = 0;
    // When set, the reasons that kept controls from being reused in the last evaluation, with
    // how many controls each one made volatile.
    bool collectVolatileReasons = false;
    std::vector<std::pair<std::string, std::size_t>> volatileReasons;
    // Keep replaced trees (and with them the keys AnimHost::liveInstances views) until
    // ReleaseRetired(), for hosts that compare live sets across evaluations.
    bool retainRetired = false;

    void ReleaseRetired() noexcept {
        retired_.clear();
    }

  private:
    friend const LNode* EvaluateTree(const Node&, const UiData&, const UiServices&, EvaluationCache&, float,
                                     float);
    std::unique_ptr<RetainedLayout> retained_;
    std::unique_ptr<LNode> tree_;
    std::optional<std::uint64_t> digest_;
    std::vector<std::unique_ptr<LNode>> retired_;
    const Node* root_ = nullptr;
    const AnimHost* anim_ = nullptr;
    std::uint64_t generation_ = 0, recEpoch_ = 0;
    float guiScale_ = 0;
    bool hostPresentation_ = false, hostAnimations_ = false;
    std::string rootKey_;
};

// A fingerprint of everything a scene emitter reads from an evaluated tree: which controls were
// built (stamps), their placement, alpha, flags, text and wrapped lines. Invisible subtrees and
// subtrees that are fully transparent (alpha and descendant alpha 0) are left out, as emitters
// skip them. Equal digests of trees evaluated from the same compiled root mean the emitted scene
// is unchanged, so a host can keep last frame's draw data.
std::uint64_t LayoutDigest(const LNode& root);

// Incremental form of EvaluateTree: the result is owned by `cache` and stays valid until the next
// call with the same cache. Call cache.Reset() whenever the compiled tree is rebuilt.
const LNode* EvaluateTree(const Node& root, const UiData& data, const UiServices& services,
                          EvaluationCache& cache, float guiW, float guiH);
}
