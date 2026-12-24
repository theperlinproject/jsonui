#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace jsonui::file {
template <class Container> inline void ReadRest(std::istream& in, Container& out) {
    const std::istream::pos_type start = in.tellg();
    if (start != std::istream::pos_type(-1) && in.seekg(0, std::ios::end)) {
        const std::istream::pos_type end = in.tellg();
        if (end != std::istream::pos_type(-1) && end >= start && in.seekg(start)) {
            const size_t n = static_cast<size_t>(end - start);
            out.resize(n);
            if (n) {
                in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(n));
                out.resize(static_cast<size_t>(in.gcount()));
            }
            return;
        }
    }
    in.clear();
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

inline constexpr uintmax_t max_file_bytes = 16u * 1024u * 1024u;

inline bool Readable(const std::filesystem::path& path) {
    std::error_code ec;
    const std::filesystem::directory_entry entry(path, ec);
    if (entry.is_directory(ec))
        return false;
    const auto size = entry.file_size(ec);
    return !ec && size <= max_file_bytes;
}

inline bool Read(const std::filesystem::path& path, std::string& out) {
    if (!Readable(path))
        return false;
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    ReadRest(in, out);
    return out.size() <= max_file_bytes;
}

inline std::string Read(const std::filesystem::path& path) {
    std::string out;
    Read(path, out);
    return out;
}

inline bool ReadBytes(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    if (!Readable(path))
        return false;
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    ReadRest(in, out);
    return out.size() <= max_file_bytes;
}

inline bool Write(const std::filesystem::path& path, std::string_view data) {
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}
}
