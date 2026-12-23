#include "jsonui/value.hpp"
#include "jsonui/detail/JsonText.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

struct Parser {
    std::string_view text;
    size_t pos = 0;
    std::string error;
    int depth = 0;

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
            if (static_cast<unsigned char>(c) <= ' ' &&
                (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v')) {
                pos++;
            } else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '/') {
                while (pos < text.size() && text[pos] != '\n')
                    pos++;
            } else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '*') {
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
        out.clear();
        while (pos < text.size()) {
            // Copy the run up to the next quote or escape in one step.
            std::size_t run = pos;
            while (run < text.size() && text[run] != '"' && text[run] != '\\')
                ++run;
            out.append(text.data() + pos, run - pos);
            pos = run;
            if (pos >= text.size())
                break;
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

    bool ParseValueInner(Value& out) {
        const char c = text[pos];
        if (c == '{') {
            pos++;
            out = Value::MakeObject();
            for (;;) {
                SkipSpace();
                if (pos >= text.size())
                    return Fail("unterminated object");
                if (text[pos] == '}') {
                    pos++;
                    return true;
                }
                std::string key;
                if (!ParseString(key))
                    return false;
                SkipSpace();
                if (pos >= text.size() || text[pos] != ':')
                    return Fail("expected ':'");
                pos++;
                Value value;
                if (!ParseValue(value))
                    return false;
                out.As<Value::Object>().emplace_back(std::move(key), std::move(value));
                SkipSpace();
                if (pos >= text.size() || (text[pos] != ',' && text[pos] != '}'))
                    return Fail("expected ',' or '}'");
                if (text[pos] == ',')
                    pos++;
            }
        }
        if (c == '[') {
            pos++;
            out = Value::MakeArray();
            for (;;) {
                SkipSpace();
                if (pos >= text.size())
                    return Fail("unterminated array");
                if (text[pos] == ']') {
                    pos++;
                    return true;
                }
                Value value;
                if (!ParseValue(value))
                    return false;
                out.Push(std::move(value));
                SkipSpace();
                if (pos >= text.size() || (text[pos] != ',' && text[pos] != ']'))
                    return Fail("expected ',' or ']'");
                if (text[pos] == ',')
                    pos++;
            }
        }
        if (c == '"') {
            std::string text;
            if (!ParseString(text))
                return false;
            out = Value(std::move(text));
            return true;
        }
        if (text.compare(pos, 4, "true") == 0) {
            pos += 4;
            out = Value(true);
            return true;
        }
        if (text.compare(pos, 5, "false") == 0) {
            pos += 5;
            out = Value(false);
            return true;
        }
        if (text.compare(pos, 4, "null") == 0) {
            pos += 4;
            out = Value();
            return true;
        }
        const size_t start = pos;
        if (text[pos] == '-' || text[pos] == '+')
            pos++;
        while (pos < text.size() &&
               (std::isdigit(static_cast<unsigned char>(text[pos])) || text[pos] == '.' || text[pos] == 'e' ||
                text[pos] == 'E' || text[pos] == '-' || text[pos] == '+'))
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
