#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <filesystem>
#include <chrono>
#include <thread>

using BOOL = int;
using DWORD = std::uint32_t;
using WORD = std::uint16_t;
using BYTE = std::uint8_t;
using HANDLE = void*;
using HINTERNET = void*;
using ULONG_PTR = std::uintptr_t;
using DWORD_PTR = std::uintptr_t;
using SIZE_T = std::size_t;
using DWORD64 = std::uint64_t;

#ifndef FALSE
#define FALSE 0
#define TRUE 1
#endif
#ifndef _WIN32
using HRESULT = long;
#endif

namespace fm::platform {

// Exception-free UTF-8 <-> wchar_t conversions using PEP-383 surrogateescape
// (U+DC80..U+DCFF) for stray non-UTF-8 Linux path bytes so invalid filenames or
// metadata never throw std::range_error / std::terminate and raw paths round-trip.
inline std::string narrow(std::wstring_view text) noexcept
{
    if (text.empty()) return {};
    std::string out;
    out.reserve(text.size());
    for (const wchar_t wc : text) {
        const auto cp = static_cast<std::uint32_t>(wc);
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp >= 0xDC80u && cp <= 0xDCFFu) {
            out.push_back(static_cast<char>(cp & 0xFFu));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp >= 0xD800u && cp <= 0xDFFFu) {
            out.append("\xEF\xBF\xBD", 3);
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.append("\xEF\xBF\xBD", 3);
        }
    }
    return out;
}

inline std::wstring widen(std::string_view text) noexcept
{
    if (text.empty()) return {};
    std::wstring out;
    out.reserve(text.size());
    const size_t n = text.size();
    for (size_t i = 0; i < n;) {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 < 0x80u) {
            out.push_back(static_cast<wchar_t>(b0));
            ++i;
            continue;
        }
        if ((b0 & 0xE0u) == 0xC0u && i + 1 < n) {
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            if ((b1 & 0xC0u) == 0x80u) {
                const std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (cp >= 0x80u) {
                    out.push_back(static_cast<wchar_t>(cp));
                    i += 2;
                    continue;
                }
            }
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < n) {
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
                const std::uint32_t cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (cp >= 0x800u && (cp < 0xD800u || cp > 0xDFFFu)) {
                    out.push_back(static_cast<wchar_t>(cp));
                    i += 3;
                    continue;
                }
            }
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < n) {
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            const auto b3 = static_cast<unsigned char>(text[i + 3]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
                const std::uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                                         ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                    out.push_back(static_cast<wchar_t>(cp));
                    i += 4;
                    continue;
                }
            }
        }
        out.push_back(static_cast<wchar_t>(0xDC00u | b0));
        ++i;
    }
    return out;
}

inline std::filesystem::path path(std::wstring_view text)
{
    std::string value = narrow(text);
    std::replace(value.begin(), value.end(), '\\', '/');
    return std::filesystem::path(value);
}
inline std::wstring path_text(const std::filesystem::path& path)
{
    return widen(path.generic_string());
}
inline std::uint64_t ticks()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
inline void sleep_ms(unsigned milliseconds)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

} // namespace fm::platform
