#ifndef THORNE_LSP_PROTOCOL_HPP
#define THORNE_LSP_PROTOCOL_HPP

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <istream>
#include <optional>
#include <string>
#include <string_view>

namespace lang::lsp::protocol {

enum class Frame { ok, eof, invalid };

inline bool ascii_equal(std::string_view a, std::string_view b) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : int(c); };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [&](char x, char y) { return lower(x) == lower(y); });
}

inline Frame read_frame(std::istream& in, std::string& payload) {
    constexpr std::size_t max_headers = 8192, max_message = 16 * 1024 * 1024;
    std::optional<std::size_t> length;
    std::string line;
    std::size_t count = 0;
    for (char c; ; ) {
        if (!in.get(c)) return in.eof() && count == 0 ? Frame::eof : Frame::invalid;
        if (++count > max_headers) return Frame::invalid;
        if (c != '\n') { line += c; continue; }
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        const auto sep = line.find(':');
        if (sep == std::string::npos) return Frame::invalid;
        if (ascii_equal(std::string_view(line).substr(0, sep), "Content-Length")) {
            if (length) return Frame::invalid;
            std::string_view value(line);
            value.remove_prefix(sep + 1);
            auto first = value.find_first_not_of(" \t");
            if (first == std::string_view::npos) return Frame::invalid;
            value = value.substr(first, value.find_last_not_of(" \t") - first + 1);
            std::size_t n = 0;
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
            if (ec != std::errc{} || end != value.data() + value.size() || n == 0 || n > max_message)
                return Frame::invalid;
            length = n;
        }
        line.clear();
    }
    if (!length) return Frame::invalid;
    payload.resize(*length);
    return in.read(payload.data(), static_cast<std::streamsize>(*length)) ? Frame::ok : Frame::invalid;
}

inline std::optional<std::filesystem::path> file_path(std::string_view uri) {
    if (!uri.starts_with("file://")) return std::nullopt;
    uri.remove_prefix(7);
    auto slash = uri.find('/');
    if (slash == std::string_view::npos ||
        (slash != 0 && !ascii_equal(uri.substr(0, slash), "localhost"))) return std::nullopt;
    uri.remove_prefix(slash);
    if (uri.find_first_of("?#") != std::string_view::npos) return std::nullopt;
    std::u8string bytes;
    for (std::size_t i = 0; i < uri.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(uri[i]);
        if (c == '%') {
            if (i + 2 >= uri.size()) return std::nullopt;
            unsigned n = 0;
            const auto hi = uri.data() + i + 1;
            const auto [end, ec] = std::from_chars(hi, hi + 2, n, 16);
            if (ec != std::errc{} || end != hi + 2) return std::nullopt;
            c = static_cast<unsigned char>(n);
            i += 2;
        }
        if (!c) return std::nullopt;
        bytes.push_back(static_cast<char8_t>(c));
    }
#ifdef _WIN32
    // file:///C:/... (including an escaped colon). Only local absolute files.
    if (bytes.size() < 4 || bytes[0] != u8'/' || bytes[2] != u8':' || bytes[3] != u8'/')
        return std::nullopt;
    bytes.erase(0, 1);
#endif
    try {
        std::filesystem::path path(bytes);
        return path.is_absolute() ? std::optional(path) : std::nullopt;
    } catch (const std::filesystem::filesystem_error&) {
        return std::nullopt; // Cannot represent the URI in the native path encoding.
    }
}

inline std::string_view line_at(std::string_view text, std::size_t line) {
    while (line-- > 0) {
        const auto newline = text.find('\n');
        if (newline == std::string_view::npos) return {};
        text.remove_prefix(newline + 1);
    }
    return text.substr(0, text.find_first_of("\r\n"));
}

// JSON text is UTF-8. LLVM lexer columns are bytes, LSP columns default to UTF-16.
struct Column {
    std::size_t byte = 0;
    std::size_t utf16 = 0;
};
inline Column column_at(std::string_view text, std::size_t limit, bool limit_is_utf16) {
    Column col;
    while (col.byte < text.size()) {
        auto c = static_cast<unsigned char>(text[col.byte]);
        const std::size_t bytes = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        const std::size_t units = bytes == 4 ? 2 : 1;
        if ((limit_is_utf16 ? col.utf16 + units : col.byte + bytes) > limit ||
            bytes > text.size() - col.byte) break;
        col.byte += bytes;
        col.utf16 += units;
    }
    return col;
}
} // namespace lang::lsp::protocol
#endif
