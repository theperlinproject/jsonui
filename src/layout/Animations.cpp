#include "jsonui/detail/LabelText.hpp"
#include "jsonui/detail/UiColor.hpp"
#include "jsonui/detail/UiExpr.hpp"
#include "jsonui/detail/UiLayout.hpp"
#include "jsonui/detail/layout/Dimensions.hpp"
#include "jsonui/detail/layout/Evaluator.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>

namespace jsonui::engine::layout {
namespace {
struct FlipBook {
    float interval = 10.f;
    int frames = 1;
    bool looping = true;
    bool reversible = false;
    std::size_t axis = 0;
};

FlipBook ReadFlipBook(const json::Value& def) {
    FlipBook sheet;
    if (const auto* fps = def.Find("fps")) {
        const auto rate = static_cast<float>(fps->IsBool() ? fps->BoolOr() : fps->NumberOr(0));
        if (std::isfinite(rate))
            sheet.interval = 1.f / std::max(rate, 0.1f);
    }
    if (const auto* frames = def.Find("frame_count"))
        sheet.frames = static_cast<int>(
            std::clamp<std::int64_t>(frames->IsInteger() ? frames->IntegerOr(1) : 1, 0,
                                     std::numeric_limits<int>::max()));
    if (const auto* loop = def.Find("looping"))
        sheet.looping = loop->BoolOr(!loop->IsInteger() || loop->IntegerOr(1) != 0);
    if (const auto* reversible = def.Find("reversible"))
        sheet.reversible = reversible->BoolOr(reversible->IsInteger() && reversible->IntegerOr() != 0);
    if (const auto* orientation = def.Find("orientation"); orientation && orientation->IsString())
        sheet.axis = orientation->StringOrEmpty() == "vertical" || orientation->StringOrEmpty() == "none";
    return sheet;
}

json::Value ScaleUvExtent(const json::Value& component, float ratio) {
    if (ratio == 1.f)
        return component;
    const auto value = static_cast<float>(component.IsBool() ? component.BoolOr() : component.NumberOr(0));
    return json::Value(value * ratio);
}

double SampleSine(float index) {
    constexpr double turn = 6.28318530717958647692;
    return std::sin(static_cast<uint16_t>(static_cast<int>(index)) * (turn / 65536.0));
}

double Ease(std::string name, double t) {
    std::ranges::transform(name, name.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    t = std::clamp(t, 0.0, 1.0);
    if (name.empty() || name == "linear")
        return t;
    const bool in = !name.starts_with("in_out_") && name.starts_with("in_");
    const bool out = name.starts_with("out_");
    const bool inOut = name.starts_with("in_out_");
    std::string kind = name;
    if (inOut)
        kind = name.substr(7);
    else if (in)
        kind = name.substr(3);
    else if (out)
        kind = name.substr(4);
    constexpr float pi = 3.14159265358979323846f;
    constexpr float angleToIndex = 10430.378f;
    const float x = static_cast<float>(t);
    if (kind == "expo") {
        if (in)
            return std::exp2(10 * (t - 1));
        if (out)
            return 1 - std::exp2(-10 * t);
        if (inOut)
            return t < 0.5 ? std::exp2(20 * t - 10) / 2 : 1 - std::exp2(10 - 20 * t) / 2;
        return t;
    }
    if (t == 0 || t == 1)
        return t;
    if (name == "spring") {
        const auto wave = SampleSine(((2.5f * x * x * x + .2f) * (pi * x)) * angleToIndex);
        return (std::pow(1 - t, 2.2) * wave + t) * (1 + 1.2 * (1 - t));
    }
    if (kind == "sine") {
        const float quarter = (x * (pi / 2)) * angleToIndex;
        if (in)
            return 1 - SampleSine(quarter + 16384);
        if (out)
            return SampleSine(quarter);
        if (inOut)
            return (1 - SampleSine((x * pi) * angleToIndex + 16384)) / 2;
        return t;
    }
    if (kind == "back" && inOut) {
        constexpr double overshoot = 2.5949094;
        const double half = t < .5 ? t : 1 - t;
        const double p = 2 * half;
        const double eased = p * p * ((1 + overshoot) * p - overshoot) / 2;
        return t < .5 ? eased : 1 - eased;
    }
    if (kind == "elastic") {
        const float phase = inOut ? 2 * x - 1 : (in ? x - 1 : x);
        const double wave = SampleSine(((phase - .075f) * (2 * pi) / .3f) * angleToIndex);
        if (inOut)
            return t < .5 ? -.5 * std::exp2(10 * phase) * wave : 1 + .5 * std::exp2(-10 * phase) * wave;
        if (in)
            return -std::exp2(10 * phase) * wave;
        if (out)
            return 1 + std::exp2(-10 * phase) * wave;
        return t;
    }
    auto easeIn = [&](double x) -> double {
        if (kind == "quad")
            return x * x;
        if (kind == "cubic")
            return x * x * x;
        if (kind == "quart")
            return x * x * x * x;
        if (kind == "quint")
            return x * x * x * x * x;
        if (kind == "circ")
            return 1 - std::sqrt(1 - x * x);
        if (kind == "back") {
            const double c1 = 1.70158;
            return (c1 + 1) * x * x * x - c1 * x * x;
        }
        if (kind == "bounce") {
            const double y = 1 - x;
            const double n1 = 7.5625, d1 = 2.75;
            double b;
            if (y < 1 / d1)
                b = n1 * y * y;
            else if (y < 2 / d1) {
                const double z = y - 1.5 / d1;
                b = n1 * z * z + 0.75;
            } else if (y < 2.5 / d1) {
                const double z = y - 2.25 / d1;
                b = n1 * z * z + 0.9375;
            } else {
                const double z = y - 2.625 / d1;
                b = n1 * z * z + 0.984375;
            }
            return 1 - b;
        }
        return x;
    };
    if (in)
        return easeIn(t);
    if (out)
        return 1 - easeIn(1 - t);
    if (inOut)
        return t < 0.5 ? easeIn(t * 2) / 2 : 1 - easeIn((1 - t) * 2) / 2;
    return t;
}

json::Value LerpJson(const json::Value& a, const json::Value& b, double t) {
    if (a.IsArray() && b.IsArray()) {
        json::Value out = json::Value::MakeArray();
        for (size_t i = 0; i < std::min(a.ArrayOrEmpty().size(), b.ArrayOrEmpty().size()); i++)
            out.Push(LerpJson(a.ArrayOrEmpty()[i], b.ArrayOrEmpty()[i], t));
        return out;
    }
    if (a.IsNumber() && b.IsNumber())
        return json::Value(a.NumberOr() + (b.NumberOr() - a.NumberOr()) * t);

    const Dim ad = ParseDim(a), bd = ParseDim(b);
    if (ad.empty() || bd.empty())
        return t < 1 ? a : b;
    std::array<double, Term::Fill> terms{};
    for (const Term& term : ad) {
        if (term.kind >= Term::Fill)
            return t < 1 ? a : b;
        terms[term.kind] += term.value * term.sign * (1 - t);
    }
    for (const Term& term : bd) {
        if (term.kind >= Term::Fill)
            return t < 1 ? a : b;
        terms[term.kind] += term.value * term.sign * t;
    }
    constexpr const char* units[] = {"px", "%", "%c", "%cm", "%sm", "%x", "%y"};
    std::string value;
    for (size_t i = 0; i < terms.size(); ++i) {
        if (std::abs(terms[i]) < 0.000001)
            continue;
        if (!value.empty())
            value += terms[i] < 0 ? " - " : " + ";
        else if (terms[i] < 0)
            value += '-';
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6f", std::abs(terms[i]));
        value += buf;
        value += units[i];
    }
    return value.empty() ? json::Value(0.0) : json::Value(std::move(value));
}

// Whether substituting variables could change the value (see Substitute).
bool UsesVariables(const json::Value& value) {
    if (value.IsString())
        return !value.IsLiteralString() && value.StringOrEmpty().contains('$');
    if (value.IsArray())
        return std::ranges::any_of(value.ArrayOrEmpty(), UsesVariables);
    return std::ranges::any_of(value.ObjectOrEmpty(), [](const auto& member) {
        return !member.first.starts_with('$') &&
               (member.first == "factory_variables" || UsesVariables(member.second));
    });
}

}

std::shared_ptr<const json::Value> Evaluator::DefineAnimation(const std::string& ref, const std::string& ns,
                                                              const Vars* vars) {
    if (!services.animDef)
        return nullptr;
    if (!services.cacheHostReads) {
        auto value = services.animDef(ref, ns);
        return std::make_shared<const json::Value>(vars ? SubstituteVars(value, vars) : std::move(value));
    }
    const auto [entry, added] = animationDefinitions.try_emplace(ref + '\n' + ns);
    auto& definition = entry->second;
    if (added) {
        definition.value = std::make_shared<const json::Value>(services.animDef(ref, ns));
        definition.usesVariables = UsesVariables(*definition.value);
    }
    if (!vars || !definition.usesVariables)
        return definition.value;
    return std::make_shared<const json::Value>(SubstituteVars(*definition.value, vars));
}

void Evaluator::RunAnimation(const std::string& ref, const std::string& ns, const std::string& key, LNode* n,
                             std::unordered_map<std::string, json::Value>& out, const Vars* vars,
                             const json::Value* inlineHead) {
    AnimHost* host = services.anim;
    if (!host || (!inlineHead && (!services.animDef || ref.empty())))
        return;
    const bool spriteOwner = n && (n->type == "image" || n->type == "image_cycler" ||
                                   (n->type == "custom" && n->Str("renderer") == "panorama_renderer"));

    struct Step {
        std::shared_ptr<const json::Value> def;
        double duration = 0;
        FlipBook flipBook;
        bool sheet = false;
        bool aseprite = false;
        bool waitForSprite = false;
    };

    std::vector<Step> chain;
    std::unordered_map<std::string, size_t> visited;
    size_t loopStart = SIZE_MAX;
    std::string cur = ref, currentNs = ns;
    json::Value inlineDef = inlineHead ? *inlineHead : json::Value();
    while ((!cur.empty() || inlineDef.IsObject()) && chain.size() < 64) {
        if (!cur.empty()) {
            const auto reference = cur.starts_with('@') ? cur.substr(1) : cur;
            const auto qualified = reference.contains('.') ? reference : currentNs + "." + reference;
            const auto hit = visited.find(qualified);
            if (hit != visited.end()) {
                loopStart = hit->second;
                break;
            }
            visited[qualified] = chain.size();
        }
        Step s;
        if (inlineDef.IsObject())
            s.def = std::make_shared<const json::Value>(vars ? SubstituteVars(inlineDef, vars)
                                                             : std::move(inlineDef));
        else
            s.def = DefineAnimation(cur, currentNs, vars);
        inlineDef = {};
        if (!s.def || !s.def->IsObject())
            break;
        const auto& def = *s.def;
        if (const auto* wait = def.Find("wait_until_rendered_to_play"))
            s.waitForSprite = wait->BoolOr(false);
        const std::string type = def.Find("anim_type") ? def.Find("anim_type")->StringOr("") : "";
        if (type != "alpha" && type != "offset" && type != "size" && type != "uv" && type != "color" &&
            type != "clip" && type != "wait" && type != "flip_book" && type != "aseprite_flip_book")
            break;
        s.aseprite = type == "aseprite_flip_book";
        s.sheet = type == "flip_book" || s.aseprite;
        const auto* authoredDuration = def.Find("duration");
        const auto duration = authoredDuration && n ? ResolveValue(*n, *authoredDuration, vars)
                              : authoredDuration    ? *authoredDuration
                                                    : json::Value();
        s.duration = duration.NumberOr(s.sheet ? 0.0 : 1.0);
        if (!std::isfinite(s.duration))
            s.duration = s.sheet ? 0.0 : 1.0;
        s.duration = std::clamp(s.duration, 0.0, 86400.0);
        if (type == "wait" && n) {
            json::Value scaler;
            if (Lookup(*n, "#wait_duration_scaler", vars, scaler) && scaler.IsNumber() &&
                std::isfinite(scaler.NumberOr()))
                s.duration = std::clamp(s.duration * std::max(0.0, scaler.NumberOr()), 0.0, 86400.0);
        }
        if (!s.sheet)
            s.duration = std::max(0.01, s.duration);
        if (type == "flip_book") {
            s.flipBook = ReadFlipBook(def);
            s.duration = static_cast<double>(s.flipBook.frames) * s.flipBook.interval;
        }
        if (const auto dot = cur.find('.'); dot != std::string::npos)
            currentNs = cur.substr(cur.starts_with('@') ? 1 : 0, dot - (cur.starts_with('@') ? 1 : 0));
        const auto* next = def.Find("next");
        cur = next && next->IsString() ? next->StringOrEmpty() : std::string();
        if (next && next->IsObject())
            inlineDef = *next;
        chain.push_back(std::move(s));
    }
    if (chain.empty())
        return;
    constexpr std::size_t maxTracks = 16384;
    if (!host->recs.contains(key) && host->recs.size() >= maxTracks)
        return;
    auto& rec = host->recs[key];
    const auto signature = inlineHead ? inlineHead->Dump() : std::string();
    if (rec.seen == 0 || rec.step >= chain.size() || rec.definitionSignature != signature) {
        rec = AnimHost::Rec{};
        rec.start = rec.lastTick = rec.activation =
            host->now - (n && artworkDepth == 0 ? std::max(0.0, n->initialAnimationAge) : 0.0);
        rec.definitionSignature = signature;
    }
    {
        static const char* debugKey = std::getenv("JSONUI_DEBUG_ANIM");
        if (debugKey && key.find(debugKey) != std::string::npos)
            std::fprintf(stderr, "anim %s now=%g start=%g act=%g step=%zu started=%d fin=%d seen=%llu epoch=%llu\n",
                         key.c_str(), host->now, rec.start, rec.activation, rec.step, rec.started, rec.finished,
                         (unsigned long long)rec.seen, (unsigned long long)host->epoch);
    }
    rec.seen = host->epoch;
    rec.needsPresentation = std::ranges::any_of(chain, &Step::waitForSprite);
    if (n)
        rec.ownerKey = n->instanceKey;
    const double previousTick = std::exchange(rec.lastTick, host->now);
    auto eventSerial = [&](const std::string& name) -> uint64_t {
        if (name.empty())
            return 0;
        host->observedEvents.insert(name);
        const auto it = host->eventSerials.find(name);
        const uint64_t serial = it == host->eventSerials.end() ? 0 : it->second;
        if (animTrace && std::ranges::find(animTrace->events, name, &std::pair<std::string, uint64_t>::first) ==
                             animTrace->events.end())
            animTrace->events.emplace_back(name, serial);
        return serial;
    };
    // Settled-track detection: whatever this run sets `animating` for is still moving.
    const bool animatingBefore = std::exchange(host->animating, false);
    struct AnimatingRestore {
        AnimHost& host;
        bool before;
        ~AnimatingRestore() { host.animating = host.animating || before; }
    } animatingRestore{*host, animatingBefore};
    auto str = [](const json::Value& v, const char* field) {
        const auto* x = v.Find(field);
        return x ? x->StringOr("") : std::string();
    };
    const auto notify = [&](const std::string& name, double time) {
        if (!name.empty())
            host->Notify(
                {name, n ? n->instanceKey : key, n ? n->collection : std::string(), n ? n->index : -1, time});
    };
    const auto& head = *chain.front().def;
    const auto& active = chain[rec.step];
    const bool resettable = !head.Find("resettable") || Truthy(*head.Find("resettable"));
    const auto restart = [&](double time, std::size_t step = 0) {
        rec.step = step;
        rec.started = rec.finished = false;
        rec.written.clear();
        rec.stepFrom = {};
        rec.stepTo = {};
        rec.destroyName.clear();
        rec.transitionEvent.clear();
        rec.activation = std::max(rec.start, time);
    };
    const auto sheetState = [&](std::size_t index) -> AnimHost::Rec::SheetState& {
        if (rec.sheets.size() <= index)
            rec.sheets.resize(index + 1);
        return rec.sheets[index];
    };
    const auto resetSheet = [&](std::size_t index, double time) {
        auto extent = rec.written.extract("uv_size");
        restart(time, index);
        if (!extent.empty())
            rec.written.insert(std::move(extent));
        auto& state = sheetState(index);
        if (!chain[index].aseprite) {
            state.elapsed = 0;
            state.frame = 0;
        }
        if (!spriteOwner)
            return;
        state.resetAt = time;
        auto uv = json::Value::MakeArray();
        uv.Push(json::Value(0));
        uv.Push(json::Value(0));
        rec.written["uv"] = std::move(uv);
    };
    std::size_t resetStep = 0;
    double resetTime = host->now;
    uint64_t reset = rec.resetSerial;
    const auto considerReset = [&](const std::string& event, std::size_t step) {
        if (const auto serial = eventSerial(event); serial > reset) {
            reset = serial;
            resetStep = step;
            resetTime = host->events.at(event);
        }
    };
    if (resettable) {
        if (n)
            considerReset(n->Str("animation_reset_name"), 0);
        considerReset(str(head, "animation_reset_name"), 0);
    }
    const auto activeReset = str(*active.def, "reset_event");
    if (active.sheet && activeReset != str(*active.def, "play_event") && (resettable || !rec.finished))
        considerReset(activeReset, rec.step);
    if (resettable && !active.sheet) {
        considerReset(activeReset, 0);
        if (!chain.front().sheet)
            considerReset(str(head, "reset_event"), 0);
    }
    if (reset > rec.resetSerial) {
        rec.resetSerial = reset;
        rec.playSerial = std::max(rec.playSerial, reset);
        rec.headPlaySerial = std::max(rec.headPlaySerial, reset);
        if (chain[resetStep].sheet)
            resetSheet(resetStep, resetTime);
        else
            restart(resetTime, resetStep);
    }
    const std::string headPlay = str(head, "play_event");
    const auto play = eventSerial(headPlay);
    if ((rec.started || rec.finished || rec.step != 0) && play > rec.headPlaySerial && resettable) {
        if (chain.front().sheet && rec.started && !rec.finished && rec.step == 0) {
            rec.playSerial = rec.headPlaySerial = play;
        } else {
            rec.playSerial = rec.headPlaySerial;
            restart(host->events.at(headPlay));
        }
    }
    auto currentOf = [&](const std::string& type) -> json::Value {
        if (const auto it = rec.written.find(type); it != rec.written.end())
            return it->second;
        if (n) {
            const auto* v = n->Get(type == "clip" ? "clip_ratio" : type.c_str());
            if (v && (v->IsArray() || v->IsNumber() || (v->IsString() && !v->StringOrEmpty().starts_with('@'))))
                return *v;
        }
        if (type == "alpha")
            return json::Value(1.0);
        if (type == "clip")
            return json::Value(0.0);
        auto z = json::Value::MakeArray();
        const size_t count = type == "color" ? 4 : 2;
        for (size_t i = 0; i < count; ++i)
            z.Push(json::Value(type == "color" ? 1.0 : 0.0));
        return z;
    };
    using TextureExtent = AnimHost::Rec::SheetState::TextureExtent;

    struct SheetTexture {
        TextureExtent extent;
        std::shared_ptr<const AsepriteAnimation> animation;
    };

    std::optional<SheetTexture> sheetTexture;
    const auto textureOf = [&]() -> const SheetTexture& {
        if (sheetTexture)
            return *sheetTexture;
        auto& texture = sheetTexture.emplace();
        auto& extent = texture.extent;
        extent.texture = n->Str("texture");
        extent.provider = texture_file_system(n->p);
        if (services.textureAsset)
            if (const auto asset = services.textureAsset(extent.texture, extent.provider)) {
                extent.physical = {asset->width, asset->height};
                extent.authored = asset->metadata.authoredUvExtent;
                texture.animation = asset->metadata.animation;
                const std::array fallback{asset->metadata.baseW, asset->metadata.baseH};
                for (std::size_t axis = 0; axis < 2; ++axis)
                    if (extent.authored[axis] == 0)
                        extent.authored[axis] = static_cast<float>(fallback[axis]);
                if (texture.animation)
                    extent.authored = {float(texture.animation->sheetWidth),
                                       float(texture.animation->sheetHeight)};
            }
        if (extent.provider == default_texture_file_system && services.textureSize &&
            (extent.physical[0] <= 0 || extent.physical[1] <= 0))
            services.textureSize(extent.texture, extent.physical[0], extent.physical[1]);
        return texture;
    };
    for (int transitions = 0; !rec.finished && transitions < 64; ++transitions) {
        const auto& step = chain[rec.step];
        const auto& def = *step.def;
        const std::string type = str(def, "anim_type");
        const std::string gate = str(def, "play_event");
        auto* state = step.sheet ? &sheetState(rec.step) : nullptr;
        const auto* texture = state && spriteOwner ? &textureOf() : nullptr;
        auto authored = texture ? texture->extent.authored : std::array<float, 2>{};
        auto animation = texture && step.aseprite ? texture->animation : nullptr;
        if (!animation && texture && step.aseprite && services.textureAnimation &&
            texture->extent.provider == default_texture_file_system)
            animation = services.textureAnimation(texture->extent.texture);
        if (animation)
            authored = {float(animation->sheetWidth), float(animation->sheetHeight)};
        std::array<float, 2> uvScale{1.f, 1.f};
        if (texture)
            for (std::size_t axis = 0; axis < 2; ++axis)
                if (authored[axis] != 0 && texture->extent.physical[axis] > 0)
                    uvScale[axis] = float(texture->extent.physical[axis]) / authored[axis];
        if (texture && !step.aseprite) {
            if (uvScale[step.flipBook.axis] == 1.f) {
                state->extent.reset();
                state->extentPresentedAt.reset();
            } else if (state->extent != texture->extent) {
                state->extent = texture->extent;
                state->extentPresentedAt.reset();
            }
        }
        const auto scaleAuthoredSize = [&] {
            if (const auto* authoredSize = n->Get("uv_size"); authoredSize && authoredSize->IsArray()) {
                auto size = *authoredSize;
                for (std::size_t axis = 0; axis < 2 && axis < size.ArrayOrEmpty().size(); ++axis)
                    size.As<json::Value::Array>()[axis] = ScaleUvExtent(size.ArrayOrEmpty()[axis], uvScale[axis]);
                rec.written["uv_size"] = std::move(size);
            }
        };
        if (!rec.started) {
            if (texture && !step.aseprite && (step.waitForSprite || !gate.empty()) &&
                uvScale != std::array{1.f, 1.f} && !rec.written.contains("uv_size"))
                scaleAuthoredSize();
            if (step.waitForSprite) {
                if (!rec.presentedAt)
                    break;
                rec.activation = std::max(rec.activation, *rec.presentedAt);
            }
            if (!gate.empty()) {
                const uint64_t serial = eventSerial(gate);
                if (serial <= rec.playSerial)
                    break;
                const double eventTime = host->events.at(gate);

                if (rec.step != 0 && eventTime < rec.activation)
                    break;
                rec.playSerial = serial;
                if (rec.step == 0)
                    rec.headPlaySerial = serial;
                rec.activation = std::max(rec.activation, eventTime);
                if (gate.starts_with("screen.")) {
                    rec.transitionEvent = gate;

                    double duration = 0;
                    for (size_t i = rec.step; i < chain.size(); ++i) {
                        if (i != rec.step && !str(*chain[i].def, "play_event").empty())
                            break;
                        duration += chain[i].duration;
                    }
                    rec.transitionUntil = rec.activation + duration;
                }
            }
            rec.started = true;
            rec.stepStart = rec.activation;
            rec.stepDuration = step.duration;
            const auto endpoint = [&](const char* field, const json::Value& fallback) {
                const auto* authored = def.Find(field);
                if (type == "color") {
                    if (!authored)
                        return WhiteUiColor();
                    return ReadUiColor(n ? ResolveValue(*n, *authored, vars) : *authored);
                }
                if (type == "offset") {
                    const auto resolved =
                        authored ? (n ? ResolveValue(*n, *authored, vars) : *authored) : json::Value();
                    auto offset = json::Value::MakeArray();
                    for (std::size_t axis = 0; axis < 2; ++axis) {
                        json::Value component(0.0);
                        if (resolved.IsArray() && axis < resolved.ArrayOrEmpty().size()) {
                            const auto& item = resolved.ArrayOrEmpty()[axis];
                            if (item.IsBool())
                                component = json::Value(double(item.BoolOr()));
                            else if (!ParseDim(item).empty())
                                component = item;
                        }
                        offset.Push(std::move(component));
                    }
                    return offset;
                }
                if (!authored)
                    return fallback;
                auto resolved = n ? ResolveValue(*n, *authored, vars) : *authored;
                return resolved.IsNull() ? fallback : resolved;
            };
            rec.stepFrom = endpoint("from", currentOf(type));
            rec.stepTo = endpoint("to", rec.stepFrom);
            notify(str(def, "start_event"), rec.stepStart);
        }
        const double d = rec.stepDuration;
        double deadline = rec.stepStart + d;
        bool complete = !step.sheet && host->now >= deadline;
        const double elapsed = complete ? d : std::clamp(host->now - rec.stepStart, 0.0, d);
        if (state && state->resetAt && host->now <= *state->resetAt) {
            host->animating = true;
            break;
        }
        if (state)
            state->resetAt.reset();
        const auto consumeSheetUpdates = [&](const auto& tick) {
            if (!host->explicitUpdates) {
                const double since = std::max(previousTick, rec.stepStart);
                if (host->now > since)
                    tick(static_cast<float>(host->now - since), host->now);
                return;
            }
            double since = std::max(rec.stepStart, state->lastUpdate.value_or(rec.start));
            const auto& updates = host->pendingUpdates;
            // Factory controls can start with an age from before the retained updates.
            if (!state->lastUpdate && n && n->initialAnimationAge > 0) {
                const double oldestUpdate = updates.empty() ? host->now : updates.front().begin;
                if (oldestUpdate > since) {
                    state->lastUpdate = oldestUpdate;
                    if (!tick(static_cast<float>(oldestUpdate - since), oldestUpdate))
                        return;
                    since = oldestUpdate;
                }
            }
            auto update = std::ranges::upper_bound(updates, since, {}, &AnimHost::UpdateInterval::end);
            for (; update != updates.end(); ++update) {
                state->lastUpdate = update->end;
                if (!tick(static_cast<float>(update->end - std::max(since, update->begin)), update->end))
                    break;
            }
        };
        if (step.sheet && !spriteOwner) {
            complete = true;
            deadline = host->now;
        } else if (step.aseprite) {
            deadline = host->now;
            consumeSheetUpdates([&](float dt, double) {
                if (animation)
                    state->elapsed += dt;
                return true;
            });
            if (animation) {
                const auto* frame = animation->SampleMilliseconds(state->elapsed * 1000.f);
                auto uv = json::Value::MakeArray();
                uv.Push(json::Value(frame ? frame->x : 0));
                uv.Push(json::Value(frame ? frame->y : 0));
                rec.written["uv"] = std::move(uv);
                scaleAuthoredSize();
            }
        } else if (state) {
            const auto& sheet = step.flipBook;
            const bool writeFrame = sheet.looping || state->frame + 1 < sheet.frames;
            consumeSheetUpdates([&](float dt, double end) {
                if (!sheet.looping && state->frame + 1 >= sheet.frames) {
                    complete = true;
                    deadline = end;
                    return false;
                }
                state->elapsed += dt;
                if (state->elapsed >= sheet.interval) {
                    state->elapsed -= sheet.interval;
                    if (++state->frame >= sheet.frames) {
                        state->frame = 0;
                        if (sheet.reversible)
                            state->descending = !state->descending;
                    }
                }
                return true;
            });
            if (writeFrame) {
                const int extent = std::max(0, texture->extent.physical[sheet.axis]);
                const float stride = sheet.frames > 0 ? static_cast<float>(extent) / sheet.frames : 0.f;
                const int frame = state->descending ? sheet.frames - state->frame - 1 : state->frame;
                constexpr float inset = 1.f / 256;
                auto uv = json::Value::MakeArray();
                auto size = json::Value::MakeArray();
                const auto authoredSize = n->Get("uv_size");
                const auto originalSize = authoredSize ? *authoredSize : currentOf("uv_size");
                for (std::size_t axis = 0; axis < 2; ++axis) {
                    uv.Push(json::Value(axis == sheet.axis ? double(frame * stride + inset) : 0.0));
                    const auto* original = originalSize.IsArray() && axis < originalSize.ArrayOrEmpty().size()
                                               ? &originalSize.ArrayOrEmpty()[axis]
                                               : nullptr;
                    if (axis == sheet.axis) {
                        const bool applyPresentationScale =
                            state->extent &&
                            (!state->extentPresentedAt || host->now <= *state->extentPresentedAt);
                        const float span = stride - 2 * inset;
                        size.Push(json::Value(applyPresentationScale ? span * uvScale[axis] : span));
                    } else
                        size.Push(original ? ScaleUvExtent(*original, authoredSize ? uvScale[axis] : 1.f)
                                           : json::Value(0));
                }
                rec.written["uv"] = std::move(uv);
                rec.written["uv_size"] = std::move(size);
            }
        } else if (type == "alpha" || type == "offset" || type == "size" || type == "uv" || type == "color" ||
                   type == "clip") {
            const auto weight = Ease(str(def, "easing"), complete ? 1 : elapsed / d);
            auto value = complete && weight == 1 ? rec.stepTo : LerpJson(rec.stepFrom, rec.stepTo, weight);
            if (type == "alpha" && value.IsNumber() && def.Find("scale_from_starting_alpha") &&
                Truthy(*def.Find("scale_from_starting_alpha")))
                value = json::Value(value.NumberOr() * (n ? n->Num("alpha", 1) : 1));
            rec.written[type] = std::move(value);
        }
        if (!complete) {
            host->animating = true;

            if (n && (loopStart == SIZE_MAX || rec.step < loopStart)) {
                const size_t limit = std::min(chain.size(), loopStart);
                for (size_t j = rec.step; j < limit; ++j) {
                    const auto& pending = *chain[j].def;
                    if (j != rec.step && !str(pending, "play_event").empty())
                        break;
                    const auto property = str(pending, "anim_type");
                    if (property == "alpha" || property == "size" || property == "offset" ||
                        property == "clip") {
                        n->layoutAnimationPending = true;
                        break;
                    }
                }
            }
            break;
        }
        notify(str(def, "end_event"), deadline);
        const auto* destroy = def.Find("destroy_at_end");
        if (destroy && n) {
            const std::string name = destroy->IsBool() && destroy->BoolOr() ? n->id : destroy->StringOr("");

            for (const auto* scope = activeScope; !name.empty() && scope; scope = scope->parent) {
                if (scope->owner && scope->owner->id == name) {
                    rec.destroyName = scope->owner->instanceKey;
                    break;
                }
            }
            if (!rec.destroyName.empty()) {
                host->destroyed.insert(rec.destroyName);
                rec.finished = true;
                host->animating = true;
                break;
            }
        }
        if (rec.step + 1 < chain.size())
            ++rec.step;
        else if (loopStart != SIZE_MAX) {
            if (!step.sheet && loopStart == rec.step && d > 0 && str(def, "start_event").empty() &&
                str(def, "end_event").empty()) {

                const auto remainder = std::fmod(std::max(0.0, host->now - deadline), d);
                rec.activation = rec.stepStart = host->now - remainder;
                continue;
            }
            rec.step = loopStart;
        } else {
            rec.finished = true;
            if (def.Find("reset_on_end") && Truthy(*def.Find("reset_on_end")))
                rec.written.clear();
            break;
        }
        rec.started = false;
        const auto* noFastForward = chain[rec.step].def->Find("disable_anim_fast_forward");
        rec.activation =
            ((n && n->Bool("disable_anim_fast_forward", false)) || (noFastForward && Truthy(*noFastForward)))
                ? (step.sheet ? deadline : host->now)
                : deadline;
        if (transitions == 63) {

            rec.activation = host->now;
            host->animating = true;
        }
    }
    for (const auto& [prop, value] : rec.written)
        out.insert_or_assign(prop, value);
    if (animTrace) {
        animTrace->hasRec = true;
        // Finished, or not started because a play event has not come: the output stays as it is
        // until an event or the record changes. A step waiting to be presented depends on the host.
        const bool waitingForPresentation =
            !rec.finished && !rec.started && rec.step < chain.size() && chain[rec.step].waitForSprite &&
            !rec.presentedAt;
        animTrace->settled = !host->animating && (rec.finished || (!rec.started && !waitingForPresentation));
    }
}

json::Value Evaluator::SubstituteVars(const json::Value& value, const Vars* vars) const {
    // Look each variable up through the layers (recording the read) instead of flattening the
    // whole scope, which would make the control depend on every variable in it.
    return Substitute(value, [&](const std::string& name) { return FindVar(vars, name); });
}

void Evaluator::RunTracked(const std::string& ref, const std::string& ns, const std::string& key, LNode* n,
                           std::unordered_map<std::string, json::Value>& out, const Vars* vars,
                           const json::Value* inlineHead) {
    if (!memoize) {
        RunAnimation(ref, ns, key, n, out, vars, inlineHead);
        return;
    }
    AnimTrace trace;
    AnimTrace* const outer = std::exchange(animTrace, &trace);
    RunAnimation(ref, ns, key, n, out, vars, inlineHead);
    animTrace = outer;
    const AnimHost* host = services.anim;
    if (!trace.hasRec) {
        // No definition (constant), or no record because the track table is full (it may get one).
        if (host && host->recs.size() >= 16384)
            Volatile("animation track table full");
        return;
    }
    if (!trace.settled) {
        Volatile("animation running");
        return;
    }
    const auto& rec = host->recs.at(key);
    EvalRead read{.kind = EvalRead::Kind::Animation, .found = rec.finished, .index = rec.started ? 1 : 0, .a = key};
    read.track = std::make_unique<const EvalRead::Track>(
        EvalRead::Track{.serials = {rec.playSerial, rec.resetSerial, rec.headPlaySerial, rec.step},
                        .epoch = host->nextEventSerial,
                        .events = std::move(trace.events)});
    Record(std::move(read));
}

void Evaluator::ApplyAnimations(LNode& n, const std::string& instanceKey, const Vars* vars) {
    if (!services.anim || !n.src)
        return;
    // Owners are consulted only to retire tracks from a previous evaluation.
    if (!services.anim->recs.empty())
        services.anim->evaluatedAnimationOwners.insert(detail::hashed_view(instanceKey));
    const auto isTrack = [](const json::Value* v) {
        return v && ((v->IsString() && v->StringOrEmpty().starts_with('@')) ||
                     (v->IsObject() && v->Find("anim_type")));
    };
    constexpr const char* properties[] = {"alpha", "offset", "size", "uv", "color", "clip_ratio"};
    if (!n.Get("anims") && std::none_of(std::begin(properties), std::end(properties), [&](const char* name) {
            return isTrack(n.Get(name));
        }))
        return;
    // Animated controls are reused once every track has settled (RunTracked records each one).
    if (artworkDepth > 0) {
        n.hasArtworkAnimation = true;
        if (!artworkAnimationActive)
            return; // no clock or events for a state control which is not being presented
    }
    std::unordered_set<std::string> seen;
    std::unordered_map<std::string, json::Value> out;
    std::unordered_map<std::string, uint64_t> priorities;
    auto run = [&](const json::Value& v, const std::string& slot) {
        std::string key;
        std::unordered_map<std::string, json::Value> changes;
        if (v.IsString() && v.StringOrEmpty().starts_with('@') && seen.insert(v.StringOrEmpty()).second) {
            key = instanceKey + "|" + v.StringOrEmpty();
            RunTracked(v.StringOrEmpty(), n.src->ns, key, &n, changes, vars);
        } else if (v.IsObject() && v.Find("anim_type")) {
            key = instanceKey + "|inline:" + slot;
            RunTracked("", n.src->ns, key, &n, changes, vars, &v);
        }
        if (key.empty())
            return;
        const auto rec = services.anim->recs.find(key);
        const auto serial = rec == services.anim->recs.end() ? 0 : rec->second.playSerial;
        for (auto& [prop, value] : changes) {
            if (serial < priorities[prop])
                continue;
            priorities[prop] = serial;
            out.insert_or_assign(prop, std::move(value));
        }
    };
    if (const auto* list = n.Get("anims")) {
        constexpr std::size_t maxEntries = 256;
        if (list->IsArray()) {
            for (size_t i = 0; i < std::min(list->ArrayOrEmpty().size(), maxEntries); ++i)
                run(list->ArrayOrEmpty()[i], "anims:" + std::to_string(i));
        } else if (list->IsObject() && !list->Find("anim_type")) {
            std::size_t count = 0;
            for (const auto& [name, track] : list->ObjectOrEmpty()) {
                if (count++ >= maxEntries)
                    break;
                run(track, "anims:name:" + name);
            }
        } else {
            run(*list, "anims:single");
        }
    }
    for (const char* key : {"alpha", "offset", "size", "uv", "color", "clip_ratio"})
        if (const auto* v = n.Get(key))
            run(*v, key);
    for (auto& [type, value] : out) {
        if (type == "clip") {
            if (value.IsNumber())
                n.bag.Set("#clip_ratio", value);
        } else
            n.p.Set(type, value);
    }
}

const std::string& Evaluator::AnimKey(const LNode& n) const {
    return n.instanceKey.empty() ? n.id : n.instanceKey;
}

float Evaluator::AnimatedAlpha(const std::string& reference, std::string_view path) const {
    if (services.alphaOverride) {
        if (const auto alpha = services.alphaOverride(reference, path))
            return *alpha;
    }
    return 1.0f;
}

}
