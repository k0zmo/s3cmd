#include "utils.hpp"

#include <cstdint>
#include <cwctype>
#include <stdexcept>
#include <string>
#include <string_view>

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

} // namespace s3cmd
