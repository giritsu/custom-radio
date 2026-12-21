#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <filesystem>
#include <locale>
#include <codecvt>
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

inline std::string narrow(std::wstring_view text)
{
    if (text.empty()) return {};
    std::wstring_convert<std::codecvt_utf8<wchar_t>> conv;
    return conv.to_bytes(text.data(), text.data() + text.size());
}

inline std::wstring widen(std::string_view text)
{
    if (text.empty()) return {};
    std::wstring_convert<std::codecvt_utf8<wchar_t>> conv;
    auto value = conv.from_bytes(text.data(), text.data() + text.size());
    return {value.begin(), value.end()};
}

inline std::filesystem::path path(std::wstring_view text)
{
    std::string value = narrow(text);
    std::replace(value.begin(), value.end(), '\\', '/');
    return std::filesystem::path(value);
}
inline std::wstring path_text(const std::filesystem::path& path)
{
    auto value = path.generic_u8string();
    return widen({reinterpret_cast<const char*>(value.data()), value.size()});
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
