#pragma once
#include "jsonui/detail/FastHash.hpp"

#include <jsonui/detail/JsonUi.hpp>
#include <jsonui/frame.hpp>
#include <jsonui/input.hpp>

#include <optional>
#include <unordered_map>

namespace jsonui::engine { struct UiServices; }

namespace jsonui::detail {

struct binding_write {
    std::string name;
    std::string collection;
    std::string path;
    int row = -1;
    value data;
};

class widget_state {
  public:
    std::unordered_map<std::string, engine::Vars> properties;
    std::unordered_map<std::string, engine::Vars> overrides;
    std::unordered_map<std::string, float> scroll_offsets;
    std::unordered_map<std::string, std::size_t> cycler_pages;
    std::unordered_map<std::string, int> wheel_selections;
    std::unordered_map<std::string, int> radio_selection;

    struct ScrollGesture {
        int pointer = 0;
        bool held = false, release = false;
        float velocity = 0, target = 0;
        float pending = 0, sample = 0, sampleTime = 0, previousSample = 0, currentSample = 0;
        void advance(float& offset, float range, float overscroll, float dt);
    };
    struct ThumbFade {
        std::optional<int> pointer;
        float alpha = 1;
    };
    std::unordered_map<std::string, ScrollGesture> scroll_gestures;
    std::unordered_map<std::string, ThumbFade> thumb_fades;
    bool update_scroll(const frame& scene, double dt);
    bool scrolling() const;
    void reset_scroll_motion(const std::string& path, float offset);

    struct edit_session {
        std::string text;
        std::size_t caret = 0, anchor = 0;
        std::optional<std::size_t> column;
        bool selected = false;
    };

    std::unordered_map<std::string, edit_session> edits;

    std::vector<binding_write> apply(const frame& scene, const input_event& event,
                                     const engine::UiServices& services, std::vector<input_event>* notifications);
    input_event edit_notification(const frame& scene, const control& node, input_phase phase) const;
    using key_set = hashed_view_set;
    void prune(const key_set& previous, const key_set& live);
    void cycle(const frame& scene, std::string_view action);
    std::vector<std::string> wheel_action(const frame& scene, std::string_view action, input_mode mode);
    void set(std::string_view path, std::string_view key, value data);
    std::vector<std::string> external_write(std::string_view name, std::string_view collection = {});

  private:
    std::unordered_map<int, std::string> pressed;
    std::unordered_map<std::string, binding_write> local_writes;
    const value* get(const control& node, std::string_view key) const;
    std::optional<binding_write> write(const control& node, std::string_view key, value data);
    edit_session& session(const frame& scene, std::size_t index);
    void project(const control& node, edit_session& state);
};

}
