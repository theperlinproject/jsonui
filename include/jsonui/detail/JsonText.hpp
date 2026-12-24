#pragma once
#include <string>
#include <string_view>

namespace jsonui::json {
inline void AppendEscaped(std::string& out, std::string_view text) {
    constexpr char kHex[] = "0123456789abcdef";
    for (std::size_t at = 0; at < text.size(); ++at) {
        const auto start = at;
        while (at < text.size() && static_cast<unsigned char>(text[at]) >= 0x20 && text[at] != '"' &&
               text[at] != '\\')
            ++at;
        out.append(text.data() + start, at - start);
        if (at == text.size())
            break;
        const char c = text[at];
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out += "\\u00";
            out += kHex[(c >> 4) & 0xF];
            out += kHex[c & 0xF];
        }
    }
}

inline std::string Escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    AppendEscaped(out, text);
    return out;
}

inline std::string Quote(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out += '"';
    AppendEscaped(out, text);
    out += '"';
    return out;
}
}
