#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace jsonui::json {
class Value {
  public:
    enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };

    using Array = std::vector<Value>;
    using Object = std::vector<std::pair<std::string, Value>>;

    Value() = default;

    explicit Value(bool v) : storage_(v) {
    }

    explicit Value(double v) : storage_(v) {
    }

    explicit Value(int v) : storage_(static_cast<std::int64_t>(v)) {
    }

    explicit Value(long v) : storage_(static_cast<std::int64_t>(v)) {
    }

    explicit Value(long long v) : storage_(static_cast<std::int64_t>(v)) {
    }

    explicit Value(unsigned v) : storage_(static_cast<std::int64_t>(v)) {
    }

    explicit Value(unsigned long v) : Value(Unsigned(v)) {
    }

    explicit Value(unsigned long long v) : Value(Unsigned(v)) {
    }

    static Value Integer(std::int64_t v) {
        Value result;
        result.storage_ = v;
        return result;
    }

    static Value Unsigned(std::uint64_t v) {
        if (v <= std::uint64_t(std::numeric_limits<std::int64_t>::max()))
            return Integer(static_cast<std::int64_t>(v));
        Value result;
        result.storage_ = v;
        return result;
    }

    explicit Value(std::string v) : storage_(std::move(v)) {
    }

    static Value MakeLiteralString(std::string v) {
        Value result(std::move(v));
        result.literalString_ = true;
        return result;
    }

    bool IsLiteralString() const noexcept {
        return IsString() && literalString_;
    }

    explicit Value(const char* v) : storage_(std::string(v)) {
    }

    explicit Value(Array v) : storage_(std::move(v)) {
    }

    explicit Value(Object v) : storage_(std::move(v)) {
    }

    static Value MakeArray() {
        return Value(Array{});
    }

    static Value MakeObject() {
        return Value(Object{});
    }

    Type GetType() const noexcept {
        if (storage_.valueless_by_exception())
            return Type::Null;
        const auto index = storage_.index();
        return index >= 6 ? Type::Number : static_cast<Type>(index);
    }

    bool IsNull() const noexcept {
        return GetType() == Type::Null;
    }

    bool IsBool() const noexcept {
        return std::holds_alternative<bool>(storage_);
    }

    bool IsNumber() const noexcept {
        return IsReal() || IsInteger();
    }

    // True for JSON integer tokens (e.g. 2) and integral program values; false for reals (2.0).
    bool IsInteger() const noexcept {
        return std::holds_alternative<std::int64_t>(storage_) || std::holds_alternative<std::uint64_t>(storage_);
    }

    bool IsReal() const noexcept {
        return std::holds_alternative<double>(storage_);
    }

    std::int64_t IntegerOr(std::int64_t fallback = 0) const noexcept {
        if (const auto* i = std::get_if<std::int64_t>(&storage_))
            return *i;
        if (const auto* d = std::get_if<double>(&storage_))
            return std::isfinite(*d) && std::fabs(*d) < 9.2e18 ? static_cast<std::int64_t>(*d) : fallback;
        return fallback;
    }

    bool IsString() const noexcept {
        return std::holds_alternative<std::string>(storage_);
    }

    bool IsArray() const noexcept {
        return std::holds_alternative<Array>(storage_);
    }

    bool IsObject() const noexcept {
        return std::holds_alternative<Object>(storage_);
    }

    template <class T> const T* GetIf() const noexcept {
        return std::get_if<T>(&storage_);
    }

    template <class T> T* GetIf() noexcept {
        return std::get_if<T>(&storage_);
    }

    template <class T> const T& As() const& {
        return std::get<T>(storage_);
    }

    template <class T> T& As() & {
        return std::get<T>(storage_);
    }

    const std::string& StringOrEmpty() const noexcept {
        return OrEmpty<std::string>();
    }

    const Array& ArrayOrEmpty() const noexcept {
        return OrEmpty<Array>();
    }

    const Object& ObjectOrEmpty() const noexcept {
        return OrEmpty<Object>();
    }

    double NumberOr(double fallback = 0) const noexcept {
        if (const auto* v = GetIf<double>())
            return *v;
        if (const auto* i = GetIf<std::int64_t>())
            return static_cast<double>(*i);
        if (const auto* i = GetIf<std::uint64_t>())
            return static_cast<double>(*i);
        return fallback;
    }

    bool BoolOr(bool fallback = false) const noexcept {
        const auto* v = GetIf<bool>();
        return v ? *v : fallback;
    }

    std::string StringOr(const std::string& fallback) const {
        const auto* v = GetIf<std::string>();
        return v ? *v : fallback;
    }

    const Value* Find(std::string_view key) const;
    Value* Find(std::string_view key);

    bool Has(std::string_view key) const {
        return Find(key) != nullptr;
    }

    Value& Set(std::string_view key, Value value);
    bool Erase(std::string_view key);
    void Push(Value value);

    bool operator==(const Value& other) const;
    bool Equivalent(const Value& other) const;

    static bool Parse(std::string_view text, Value& out, std::string& error);
    // Reads the first value and ignores what follows it, as the game does with UI files.
    static bool ParseFirst(std::string_view text, Value& out, std::string& error);
    // Display text for a scalar: strings verbatim, integers in decimal, reals without a trailing ".0".
    std::string Text() const;
    std::string Dump(int indent = -1) const;

  private:
    friend struct Parser;
    using Storage = std::variant<std::monostate, bool, double, std::string, Array, Object, std::int64_t,
                                 std::uint64_t>;
    Storage storage_;
    bool literalString_ = false;

    template <class T> const T& OrEmpty() const noexcept {
        if (const auto* v = GetIf<T>())
            return *v;
        static const T empty;
        return empty;
    }
};
}
