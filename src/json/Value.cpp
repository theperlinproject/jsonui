#include "jsonui/value.hpp"
#include "jsonui/detail/JsonText.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <system_error>

namespace jsonui::json {
namespace {
// Keys of one object mostly differ in length or first byte; check those before comparing bytes.
bool SameKey(const std::string& member, std::string_view key) noexcept {
    return member.size() == key.size() && (key.empty() || (member[0] == key[0] && member == key));
}
}

const Value* Value::Find(std::string_view key) const {
    const auto* members = GetIf<Object>();
    if (!members)
        return nullptr;
    for (auto it = members->rbegin(); it != members->rend(); ++it)
        if (SameKey(it->first, key))
            return &it->second;
    return nullptr;
}

Value* Value::Find(std::string_view key) {
    return const_cast<Value*>(std::as_const(*this).Find(key));
}

Value& Value::Set(std::string_view key, Value value) {
    if (auto* members = GetIf<Object>()) {
        for (auto& [member, current] : *members) {
            if (SameKey(member, key)) {
                current = std::move(value);
                return current;
            }
        }
    }
    std::string name(key);
    if (!IsObject())
        storage_.emplace<Object>();
    return As<Object>().emplace_back(std::move(name), std::move(value)).second;
}

bool Value::Erase(std::string_view key) {
    auto* members = GetIf<Object>();
    if (!members)
        return false;
    for (auto it = members->begin(); it != members->end(); ++it) {
        if (it->first == key) {
            members->erase(it);
            return true;
        }
    }
    return false;
}

void Value::Push(Value value) {
    if (!IsArray())
        storage_.emplace<Array>();
    As<Array>().push_back(std::move(value));
}

bool Value::operator==(const Value& other) const {
    return storage_ == other.storage_ && IsLiteralString() == other.IsLiteralString();
}

bool Value::Equivalent(const Value& other) const {
    if (GetType() != other.GetType())
        return false;
    if (const auto* array = GetIf<Array>()) {
        const auto& rhs = other.As<Array>();
        if (array->size() != rhs.size())
            return false;
        for (size_t i = 0; i < array->size(); ++i)
            if (!(*array)[i].Equivalent(rhs[i]))
                return false;
        return true;
    }
    if (const auto* object = GetIf<Object>()) {
        if (object->size() != other.As<Object>().size())
            return false;
        for (const auto& [key, value] : *object) {
            const auto* match = other.Find(key);
            if (!match || !value.Equivalent(*match))
                return false;
        }
        return true;
    }
    return *this == other;
}

namespace {
void AppendUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80)
        out += static_cast<char>(cp);
    else {
        const int n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        out += static_cast<char>((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | (cp >> (6 * (n - 1))));
        for (int i = n - 2; i >= 0; --i)
            out += static_cast<char>(0x80 | ((cp >> (6 * i)) & 0x3f));
    }
}

constexpr std::uint64_t everyByte = 0x0101010101010101ull;

std::uint64_t ReadWord(const char* at) {
    std::uint64_t word;
    std::memcpy(&word, at, sizeof(word));
    return word;
}

constexpr std::uint64_t ZeroBytes(std::uint64_t word) {
    return (word - everyByte) & ~word & (everyByte << 7);
}

std::size_t FindQuoteOrEscape(std::string_view text, std::size_t at) {
    for (; at + 8 <= text.size(); at += 8) {
        const auto word = ReadWord(text.data() + at);
        const auto found = ZeroBytes(word ^ everyByte * '"') | ZeroBytes(word ^ everyByte * '\\');
        if (!found)
            continue;
        if constexpr (std::endian::native == std::endian::little)
            return at + static_cast<std::size_t>(std::countr_zero(found)) / 8;
        break;
    }
    while (at < text.size() && text[at] != '"' && text[at] != '\\')
        ++at;
    return at;
}

bool IsNumberChar(char c) {
    return (c >= '0' && c <= '9') || c == '.' || c == 'e' || c == 'E' || c == '-' || c == '+';
}
}

struct Parser {
    std::string_view text;
    size_t pos = 0;
    std::string error;
    int depth = 0;

    // Containers grow in one of these and are then stored at their exact size.
    template <class Container> struct Spares {
        std::array<Container, 8> items;
        std::size_t count = 0;
    };

    Spares<Value::Object> objects;
    Spares<Value::Array> arrays;

    bool Fail(const char* message) {
        if (error.empty()) {
            size_t line = 1, column = 1;
            for (size_t i = 0; i < pos && i < text.size(); i++) {
                if (text[i] == '\n') {
                    line++;
                    column = 1;
                } else
                    column++;
            }
            error = std::string(message) + " at line " + std::to_string(line) + " column " +
                    std::to_string(column);
        }
        return false;
    }

    void SkipSpace() {
        while (pos < text.size()) {
            const char c = text[pos];
            if (c == ' ' || (c >= '\t' && c <= '\r')) {
                pos++;
                while (pos + 8 <= text.size() && ReadWord(text.data() + pos) == everyByte * ' ')
                    pos += 8;
            } else if (c != '/' || pos + 1 >= text.size()) {
                break;
            } else if (text[pos + 1] == '/') {
                pos = std::min(text.find('\n', pos), text.size());
            } else if (text[pos + 1] == '*') {
                const size_t end = text.find("*/", pos + 2);
                if (end == std::string_view::npos) {
                    Fail("unterminated block comment");
                    pos = text.size();
                    return;
                }
                pos = end + 2;
            } else {
                break;
            }
        }
    }

    bool ParseString(std::string& out) {
        if (pos >= text.size() || text[pos] != '"')
            return Fail("expected a string");
        pos++;
        const auto first = FindQuoteOrEscape(text, pos);
        out = std::string(text.data() + pos, first - pos);
        pos = first;
        while (pos < text.size()) {
            const char c = text[pos++];
            if (c == '"')
                return true;
            if (pos >= text.size())
                break;
            const char e = text[pos++];
            switch (e) {
            case 'n':
                out += '\n';
                break;
            case 't':
                out += '\t';
                break;
            case 'r':
                out += '\r';
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'u': {
                auto hex4 = [&](uint32_t& value) {
                    if (pos + 4 > text.size())
                        return false;
                    value = 0;
                    for (int i = 0; i < 4; i++) {
                        const char h = text[pos + i];
                        value <<= 4;
                        if (h >= '0' && h <= '9')
                            value |= h - '0';
                        else if (h >= 'a' && h <= 'f')
                            value |= h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F')
                            value |= h - 'A' + 10;
                        else
                            return false;
                    }
                    pos += 4;
                    return true;
                };
                uint32_t cp = 0;
                if (!hex4(cp))
                    return Fail("bad \\u escape");
                if (cp >= 0xD800 && cp < 0xDC00 && pos + 1 < text.size() && text[pos] == '\\' &&
                    text[pos + 1] == 'u') {
                    pos += 2;
                    uint32_t low = 0;
                    if (!hex4(low))
                        return Fail("bad \\u escape");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                }
                AppendUtf8(out, cp);
                break;
            }
            default:
                out += e;
                break;
            }
            const auto run = FindQuoteOrEscape(text, pos);
            out.append(text.data() + pos, run - pos);
            pos = run;
        }
        return Fail("unterminated string");
    }

    bool ParseValue(Value& out) {
        SkipSpace();
        if (pos >= text.size())
            return Fail("unexpected end of input");
        if (++depth > 256)
            return Fail("nesting too deep");
        const bool ok = ParseValueInner(out);
        depth--;
        return ok;
    }

    template <class Container> static Container Take(Spares<Container>& spares) {
        return spares.count ? std::move(spares.items[--spares.count]) : Container();
    }

    template <class Container> static void Store(Value& out, Container& items, Spares<Container>& spares) {
        if (items.size() == items.capacity()) {
            out.storage_ = std::move(items);
            return;
        }
        out.storage_.template emplace<Container>(std::make_move_iterator(items.begin()),
                                                 std::make_move_iterator(items.end()));
        if (spares.count < spares.items.size()) {
            items.clear();
            spares.items[spares.count++] = std::move(items);
        }
    }

    bool ParseObject(Value& out) {
        auto members = Take(objects);
        for (;;) {
            SkipSpace();
            if (pos >= text.size())
                return Fail("unterminated object");
            if (text[pos] == '}') {
                pos++;
                Store(out, members, objects);
                return true;
            }
            auto& [key, value] = members.emplace_back();
            if (!ParseString(key))
                return false;
            SkipSpace();
            if (pos >= text.size() || text[pos] != ':')
                return Fail("expected ':'");
            pos++;
            if (!ParseValue(value))
                return false;
            SkipSpace();
            if (pos >= text.size() || (text[pos] != ',' && text[pos] != '}'))
                return Fail("expected ',' or '}'");
            if (text[pos] == ',')
                pos++;
        }
    }

    bool ParseArray(Value& out) {
        auto items = Take(arrays);
        for (;;) {
            SkipSpace();
            if (pos >= text.size())
                return Fail("unterminated array");
            if (text[pos] == ']') {
                pos++;
                Store(out, items, arrays);
                return true;
            }
            if (!ParseValue(items.emplace_back()))
                return false;
            SkipSpace();
            if (pos >= text.size() || (text[pos] != ',' && text[pos] != ']'))
                return Fail("expected ',' or ']'");
            if (text[pos] == ',')
                pos++;
        }
    }

    // Digits with at most one point, short enough that one exact division gives the nearest double.
    bool ParseShortNumber(Value& out) {
        static constexpr double powers[] = {1e0, 1e1, 1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                            1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15};
        size_t at = pos;
        const bool negative = text[at] == '-';
        if (negative || text[at] == '+')
            at++;
        std::int64_t digits = 0;
        size_t count = 0, fraction = 0;
        bool real = false;
        for (; at < text.size(); ++at) {
            const char c = text[at];
            if (c >= '0' && c <= '9') {
                digits = digits * 10 + (c - '0');
                if (++count > 15)
                    return false;
                fraction += real;
            } else if (c == '.' && !real) {
                real = true;
            } else if (IsNumberChar(c)) {
                return false;
            } else {
                break;
            }
        }
        if (!count)
            return false;
        pos = at;
        if (real) {
            const double magnitude = static_cast<double>(digits) / powers[fraction];
            out.storage_ = negative ? -magnitude : magnitude;
        } else {
            out.storage_ = negative ? -digits : digits;
        }
        return true;
    }

    bool ParseValueInner(Value& out) {
        const char c = text[pos];
        if (c == '{') {
            pos++;
            return ParseObject(out);
        }
        if (c == '[') {
            pos++;
            return ParseArray(out);
        }
        if (c == '"')
            return ParseString(out.storage_.emplace<std::string>());
        if (c == 't' && text.compare(pos, 4, "true") == 0) {
            pos += 4;
            out.storage_ = true;
            return true;
        }
        if (c == 'f' && text.compare(pos, 5, "false") == 0) {
            pos += 5;
            out.storage_ = false;
            return true;
        }
        if (c == 'n' && text.compare(pos, 4, "null") == 0) {
            pos += 4;
            return true;
        }
        if (ParseShortNumber(out))
            return true;
        const size_t start = pos;
        while (pos < text.size() && IsNumberChar(text[pos]))
            pos++;
        if (pos == start)
            return Fail("unexpected character");
        const std::string number(text.substr(start, pos - start));
        const bool real = number.find_first_of(".eE") != std::string::npos;
        if (!real) {
            const char* first = number.c_str() + (number[0] == '+' ? 1 : 0);
            std::int64_t integer = 0;
            const auto parsed = std::from_chars(first, number.c_str() + number.size(), integer);
            if (parsed.ec == std::errc{} && parsed.ptr == number.c_str() + number.size()) {
                out = Value::Integer(integer);
                return true;
            }
            if (*first != '-') {
                std::uint64_t large = 0;
                const auto unsignedResult = std::from_chars(first, number.c_str() + number.size(), large);
                if (unsignedResult.ec == std::errc{} && unsignedResult.ptr == number.c_str() + number.size()) {
                    out = Value::Unsigned(large);
                    return true;
                }
            }
        }
        char* end = nullptr;
        const double v = std::strtod(number.c_str(), &end);
        if (end != number.c_str() + number.size() || !std::isfinite(v))
            return Fail("bad number");
        out = Value(v);
        return true;
    }
};

namespace {
void DumpString(std::string& out, const std::string& s) {
    out += '"';
    AppendEscaped(out, s);
    out += '"';
}

void DumpValue(std::string& out, const Value& j, int indent, int level) {
    const auto newline = [&](int l) {
        if (indent >= 0) {
            out += '\n';
            out.append(static_cast<size_t>(l * indent), ' ');
        }
    };
    switch (j.GetType()) {
    case Value::Type::Null:
        out += "null";
        break;
    case Value::Type::Bool:
        out += j.BoolOr() ? "true" : "false";
        break;
    case Value::Type::Number: {
        char buffer[64];
        if (const auto* integer = j.GetIf<std::uint64_t>()) {
            out += std::to_string(*integer);
            break;
        }
        if (j.IsInteger()) {
            std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(j.IntegerOr()));
            out += buffer;
            break;
        }
        if (!std::isfinite(j.NumberOr())) {
            out += "null";
            break;
        }
        if (j.NumberOr() == std::floor(j.NumberOr()) && std::fabs(j.NumberOr()) < 1e15)
            std::snprintf(buffer, sizeof(buffer), "%.1f", j.NumberOr());
        else
            std::snprintf(buffer, sizeof(buffer), "%.17g", j.NumberOr());
        out += buffer;
        break;
    }
    case Value::Type::String:
        DumpString(out, j.StringOrEmpty());
        break;
    case Value::Type::Array:
        out += '[';
        for (size_t i = 0; i < j.ArrayOrEmpty().size(); i++) {
            if (i)
                out += ',';
            newline(level + 1);
            DumpValue(out, j.ArrayOrEmpty()[i], indent, level + 1);
        }
        if (!j.ArrayOrEmpty().empty())
            newline(level);
        out += ']';
        break;
    case Value::Type::Object:
        out += '{';
        for (size_t i = 0; i < j.ObjectOrEmpty().size(); i++) {
            if (i)
                out += ',';
            newline(level + 1);
            DumpString(out, j.ObjectOrEmpty()[i].first);
            out += indent >= 0 ? ": " : ":";
            DumpValue(out, j.ObjectOrEmpty()[i].second, indent, level + 1);
        }
        if (!j.ObjectOrEmpty().empty())
            newline(level);
        out += '}';
        break;
    }
}
}

namespace {
bool ParseText(std::string_view text, Value& out, std::string& error, bool whole) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    error.clear();
    Parser parser;
    parser.text = text;
    Value value;
    const bool ok = parser.ParseValue(value);
    parser.SkipSpace();
    if (whole && parser.pos != text.size())
        parser.Fail("unexpected trailing data");
    if (!ok || !parser.error.empty()) {
        error = std::move(parser.error);
        return false;
    }
    out = std::move(value);
    return true;
}
}

bool Value::Parse(std::string_view text, Value& out, std::string& error) {
    return ParseText(text, out, error, true);
}

bool Value::ParseFirst(std::string_view text, Value& out, std::string& error) {
    return ParseText(text, out, error, false);
}

std::string Value::Text() const {
    switch (GetType()) {
    case Type::Null:
        return {};
    case Type::Bool:
        return BoolOr() ? "true" : "false";
    case Type::String:
        return StringOrEmpty();
    case Type::Number: {
        char buffer[64];
        if (const auto* integer = GetIf<std::uint64_t>())
            return std::to_string(*integer);
        if (IsInteger())
            std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(IntegerOr()));
        else if (!std::isfinite(NumberOr()))
            return {};
        else if (NumberOr() == std::floor(NumberOr()) && std::fabs(NumberOr()) < 1e15)
            std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(NumberOr()));
        else
            std::snprintf(buffer, sizeof(buffer), "%g", NumberOr());
        return buffer;
    }
    default:
        return Dump();
    }
}

std::string Value::Dump(int indent) const {
    std::string out;
    DumpValue(out, *this, indent, 0);
    return out;
}
}
