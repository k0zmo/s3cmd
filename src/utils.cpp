#include "utils.hpp"

#ifdef _WIN32
#  include <Windows.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace s3cmd {

namespace {

bool is_continuation(unsigned char byte) noexcept
{
    return (byte & 0xC0) == 0x80;
}

} // namespace

int caseicmp(const char16_t* lhs, const char16_t* rhs)
{
    return ncaseicmp(lhs, rhs, std::u16string_view::npos);
}

int ncaseicmp(const char16_t* lhs, const char16_t* rhs, std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto left = std::towlower(lhs[i]);
        const auto right = std::towlower(rhs[i]);
        if (left != right)
            return left < right ? -1 : 1;
        if (lhs[i] == u'\0')
            break;
    }
    return 0;
}

std::u16string to_utf16(std::string_view text)
{
    std::u16string result;
    result.reserve(text.size());

    for (std::size_t i = 0; i < text.size();)
    {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 < 0x80)
        {
            result.push_back(static_cast<char16_t>(b0));
            ++i;
            continue;
        }

        if (b0 >= 0xC2 && b0 <= 0xDF)
        {
            if (i + 1 >= text.size())
                throw std::runtime_error("Invalid UTF-8 provided");
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            if (!is_continuation(b1))
                throw std::runtime_error("Invalid UTF-8 provided");
            const auto cp = (std::uint32_t{b0 & 0x1Fu} << 6) | (b1 & 0x3Fu);
            result.push_back(static_cast<char16_t>(cp));
            i += 2;
            continue;
        }

        if (b0 >= 0xE0 && b0 <= 0xEF)
        {
            if (i + 2 >= text.size())
                throw std::runtime_error("Invalid UTF-8 provided");
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            if (!is_continuation(b1) || !is_continuation(b2))
                throw std::runtime_error("Invalid UTF-8 provided");
            const auto cp = (std::uint32_t{b0 & 0x0Fu} << 12) |
                            (std::uint32_t{b1 & 0x3Fu} << 6) | (b2 & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
                throw std::runtime_error("Invalid UTF-8 provided");
            result.push_back(static_cast<char16_t>(cp));
            i += 3;
            continue;
        }

        if (b0 >= 0xF0 && b0 <= 0xF4)
        {
            if (i + 3 >= text.size())
                throw std::runtime_error("Invalid UTF-8 provided");
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            const auto b3 = static_cast<unsigned char>(text[i + 3]);
            if (!is_continuation(b1) || !is_continuation(b2) || !is_continuation(b3))
                throw std::runtime_error("Invalid UTF-8 provided");
            auto cp = (std::uint32_t{b0 & 0x07u} << 18) | (std::uint32_t{b1 & 0x3Fu} << 12) |
                      (std::uint32_t{b2 & 0x3Fu} << 6) | (b3 & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF)
                throw std::runtime_error("Invalid UTF-8 provided");
            cp -= 0x10000;
            result.push_back(static_cast<char16_t>(0xD800u | (cp >> 10)));
            result.push_back(static_cast<char16_t>(0xDC00u | (cp & 0x3FFu)));
            i += 4;
            continue;
        }

        throw std::runtime_error("Invalid UTF-8 provided");
    }

    return result;
}

std::string to_utf8(std::u16string_view text)
{
    std::string result;
    result.reserve(text.size());

    for (std::size_t i = 0; i < text.size(); ++i)
    {
        std::uint32_t cp = text[i];
        if (cp < 0x80)
        {
            result.push_back(static_cast<char>(cp));
        }
        else if (cp < 0x800)
        {
            result.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            result.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
        else if (cp >= 0xD800 && cp <= 0xDBFF)
        {
            if (i + 1 >= text.size())
                throw std::runtime_error("Invalid UTF-16 provided");
            const std::uint32_t low = text[++i];
            if (low < 0xDC00 || low > 0xDFFF)
                throw std::runtime_error("Invalid UTF-16 provided");
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
            result.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            result.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            result.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            result.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
        else if (cp >= 0xDC00 && cp <= 0xDFFF)
        {
            throw std::runtime_error("Invalid UTF-16 provided");
        }
        else
        {
            result.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            result.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            result.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    return result;
}

bool commit_file(const std::filesystem::path& source, const std::filesystem::path& target,
                 bool replace)
{
#ifdef _WIN32
    auto flags = MOVEFILE_WRITE_THROUGH;
    if (replace)
        flags |= MOVEFILE_REPLACE_EXISTING;
    return MoveFileExW(source.c_str(), target.c_str(), flags) != FALSE;
#else
    std::error_code ec;
    if (replace)
    {
        std::filesystem::rename(source, target, ec);
        return !ec;
    }
    std::filesystem::create_hard_link(source, target, ec);
    if (ec)
        return false;
    std::filesystem::remove(source, ec);
    return !ec;
#endif
}

bool write_file_atomically(const std::filesystem::path& path, std::string_view content)
{
    std::error_code ec;
    if (const auto parent = path.parent_path(); !parent.empty())
    {
        std::filesystem::create_directories(parent, ec);
        if (ec)
            return false;
    }

    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output)
            return false;
        output.write(content.data(), static_cast<std::streamsize>(content.size()));
        output.close();
        if (!output)
        {
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }

    if (commit_file(temporary, path, /*replace=*/true))
        return true;

    std::filesystem::remove(temporary, ec);
    return false;
}

std::string_view guess_content_type(std::string_view path) noexcept
{
    using Entry = std::pair<std::string_view, std::string_view>;
    static constexpr Entry mime_types[] = {
        {"7z",       "application/x-7z-compressed"},
        {"aac",      "audio/aac"},
        {"avi",      "video/x-msvideo"},
        {"avif",     "image/avif"},
        {"bmp",      "image/bmp"},
        {"bz2",      "application/x-bzip2"},
        {"css",      "text/css"},
        {"csv",      "text/csv"},
        {"doc",      "application/msword"},
        {"docx",     "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
        {"flac",     "audio/flac"},
        {"gif",      "image/gif"},
        {"gz",       "application/gzip"},
        {"heic",     "image/heic"},
        {"heif",     "image/heif"},
        {"htm",      "text/html"},
        {"html",     "text/html"},
        {"ico",      "image/vnd.microsoft.icon"},
        {"ini",      "text/plain"},
        {"jpeg",     "image/jpeg"},
        {"jpg",      "image/jpeg"},
        {"js",       "text/javascript"},
        {"json",     "application/json"},
        {"jsonl",    "application/x-ndjson"},
        {"log",      "text/plain"},
        {"m4a",      "audio/mp4"},
        {"map",      "application/json"},
        {"markdown", "text/markdown"},
        {"md",       "text/markdown"},
        {"mjs",      "text/javascript"},
        {"mkv",      "video/x-matroska"},
        {"mov",      "video/quicktime"},
        {"mp3",      "audio/mpeg"},
        {"mp4",      "video/mp4"},
        {"ndjson",   "application/x-ndjson"},
        {"ods",      "application/vnd.oasis.opendocument.spreadsheet"},
        {"odt",      "application/vnd.oasis.opendocument.text"},
        {"ogg",      "audio/ogg"},
        {"opus",     "audio/opus"},
        {"otf",      "font/otf"},
        {"parquet",  "application/vnd.apache.parquet"},
        {"pdf",      "application/pdf"},
        {"png",      "image/png"},
        {"ppt",      "application/vnd.ms-powerpoint"},
        {"pptx",     "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
        {"rtf",      "application/rtf"},
        {"sql",      "application/sql"},
        {"svg",      "image/svg+xml"},
        {"tar",      "application/x-tar"},
        {"tif",      "image/tiff"},
        {"tiff",     "image/tiff"},
        {"toml",     "application/toml"},
        {"tsv",      "text/tab-separated-values"},
        {"ttf",      "font/ttf"},
        {"txt",      "text/plain"},
        {"wasm",     "application/wasm"},
        {"wav",      "audio/wav"},
        {"weba",     "audio/webm"},
        {"webm",     "video/webm"},
        {"webp",     "image/webp"},
        {"woff",     "font/woff"},
        {"woff2",    "font/woff2"},
        {"xhtml",    "application/xhtml+xml"},
        {"xls",      "application/vnd.ms-excel"},
        {"xlsx",     "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
        {"xml",      "application/xml"},
        {"xz",       "application/x-xz"},
        {"yaml",     "application/yaml"},
        {"yml",      "application/yaml"},
        {"zip",      "application/zip"},
        {"zst",      "application/zstd"},
    };
    static_assert(std::ranges::is_sorted(mime_types, {}, &Entry::first));

    const auto slash = path.find_last_of("/\\");
    const auto filename = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const auto dot = filename.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= filename.size())
        return {};

    const auto ext = filename.substr(dot + 1);
    constexpr auto ascii_lower = [](char c) noexcept {
        return static_cast<unsigned char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    };
    const auto iless = [&](std::string_view a, std::string_view b) noexcept {
        return std::ranges::lexicographical_compare(a, b, {}, ascii_lower, ascii_lower);
    };
    const auto iequal = [&](std::string_view a, std::string_view b) noexcept {
        return std::ranges::equal(a, b, {}, ascii_lower, ascii_lower);
    };

    const auto it = std::ranges::lower_bound(mime_types, ext, iless, &Entry::first);
    return (it != std::end(mime_types) && iequal(it->first, ext)) ? it->second : std::string_view{};
}

} // namespace s3cmd
