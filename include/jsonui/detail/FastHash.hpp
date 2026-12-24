#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace jsonui::detail {

// Hashes eight bytes per step. Control paths and instance keys are long and hashed for every
// control on every layout; std::hash walks them a byte at a time.
struct fast_string_hash {
    using is_transparent = void;

    std::size_t operator()(std::string_view text) const noexcept {
        std::uint64_t h = 0x9e3779b97f4a7c15ull ^ text.size();
        const char* p = text.data();
        std::size_t n = text.size();
        for (; n >= 8; p += 8, n -= 8) {
            std::uint64_t word;
            std::memcpy(&word, p, 8);
            h = (h ^ word) * 0xff51afd7ed558ccdull;
            h ^= h >> 32;
        }
        std::uint64_t tail = 0;
        std::memcpy(&tail, p, n);
        h = (h ^ tail) * 0xc4ceb9fe1a85ec53ull;
        h ^= h >> 29;
        return static_cast<std::size_t>(h);
    }

    std::size_t operator()(const std::string& text) const noexcept {
        return (*this)(std::string_view(text));
    }

    std::size_t operator()(const char* text) const noexcept {
        return (*this)(std::string_view(text));
    }
};

// A string view with its hash computed once. Sets of these take a control's key on every layout
// without hashing its (long) text again; lookups by plain text still work.
struct hashed_view {
    std::string_view text;
    std::size_t hash = 0;

    explicit hashed_view(std::string_view text) : text(text), hash(fast_string_hash{}(text)) {
    }

    hashed_view(std::string_view text, std::size_t hash) : text(text), hash(hash) {
    }
};

struct hashed_view_hash {
    using is_transparent = void;

    std::size_t operator()(const hashed_view& key) const noexcept {
        return key.hash;
    }

    std::size_t operator()(std::string_view text) const noexcept {
        return fast_string_hash{}(text);
    }
};

struct hashed_view_equal {
    using is_transparent = void;

    static std::string_view view(const hashed_view& key) noexcept {
        return key.text;
    }

    static std::string_view view(std::string_view text) noexcept {
        return text;
    }

    template <class A, class B> bool operator()(const A& a, const B& b) const noexcept {
        return view(a) == view(b);
    }
};

// A set of hashed views kept in two arrays: filling it on every layout allocates nothing once it
// has grown. Of equal keys it keeps the first, like the standard sets.
class hashed_view_set {
  public:
    using const_iterator = std::vector<hashed_view>::const_iterator;

    bool insert(hashed_view key) {
        if ((keys_.size() + 1) * 2 > slots_.size())
            rehash(slots_.empty() ? 16 : slots_.size() * 2);
        auto& slot = slots_[find(key)];
        if (slot)
            return false;
        keys_.push_back(key);
        slot = static_cast<std::uint32_t>(keys_.size());
        return true;
    }

    bool contains(const hashed_view& key) const noexcept {
        return !keys_.empty() && slots_[find(key)] != 0;
    }

    bool contains(std::string_view text) const noexcept {
        return !keys_.empty() && contains(hashed_view(text));
    }

    std::size_t erase(const hashed_view& key) noexcept {
        if (keys_.empty())
            return 0;
        const std::size_t mask = slots_.size() - 1;
        std::size_t hole = find(key);
        if (!slots_[hole])
            return 0;
        const auto index = slots_[hole];
        for (std::size_t at = (hole + 1) & mask; slots_[at]; at = (at + 1) & mask) {
            const auto home = keys_[slots_[at] - 1].hash & mask;
            if (((at - home) & mask) >= ((at - hole) & mask)) {
                slots_[hole] = slots_[at];
                hole = at;
            }
        }
        slots_[hole] = 0;
        if (index != keys_.size()) {
            slots_[find(keys_.back())] = index;
            keys_[index - 1] = keys_.back();
        }
        keys_.pop_back();
        return 1;
    }

    void clear() noexcept {
        if (!keys_.empty())
            slots_.assign(slots_.size(), 0);
        keys_.clear();
    }

    void reserve(std::size_t count) {
        keys_.reserve(count);
        std::size_t slots = 16;
        while (slots < count * 2)
            slots *= 2;
        if (slots > slots_.size())
            rehash(slots);
    }

    void swap(hashed_view_set& other) noexcept {
        keys_.swap(other.keys_);
        slots_.swap(other.slots_);
    }

    std::size_t size() const noexcept {
        return keys_.size();
    }

    bool empty() const noexcept {
        return keys_.empty();
    }

    const_iterator begin() const noexcept {
        return keys_.begin();
    }

    const_iterator end() const noexcept {
        return keys_.end();
    }

  private:
    std::vector<hashed_view> keys_;
    std::vector<std::uint32_t> slots_; // 1 + the position in keys_, or 0; the size is a power of two

    // The slot that holds the key, or the free one where it belongs.
    std::size_t find(const hashed_view& key) const noexcept {
        const std::size_t mask = slots_.size() - 1;
        std::size_t at = key.hash & mask;
        while (slots_[at]) {
            const auto& held = keys_[slots_[at] - 1];
            if (held.hash == key.hash && held.text == key.text)
                break;
            at = (at + 1) & mask;
        }
        return at;
    }

    void rehash(std::size_t count) {
        slots_.assign(count, 0);
        for (std::size_t i = 0; i < keys_.size(); ++i) {
            std::size_t at = keys_[i].hash & (count - 1);
            while (slots_[at])
                at = (at + 1) & (count - 1);
            slots_[at] = static_cast<std::uint32_t>(i + 1);
        }
    }
};

} // namespace jsonui::detail
