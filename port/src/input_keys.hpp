#pragma once

#include <array>
#include <cstdint>
#include <string>

// PengVIn supplies Windows-compatible virtual-key semantics without Win32. These
// numeric values are part of radio.ini's public key_token format.
enum WinVK : int {
    VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0d,
    VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12, VK_PAUSE = 0x13,
    VK_CAPITAL = 0x14, VK_ESCAPE = 0x1b, VK_SPACE = 0x20,
    VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_END = 0x23, VK_HOME = 0x24,
    VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28,
    VK_SNAPSHOT = 0x2c, VK_INSERT = 0x2d, VK_DELETE = 0x2e,
    VK_LWIN = 0x5b, VK_RWIN = 0x5c,
    VK_F1 = 0x70, VK_F24 = 0x87,
    VK_NUMLOCK = 0x90, VK_SCROLL = 0x91,
    VK_LSHIFT = 0xa0, VK_RSHIFT = 0xa1, VK_LCONTROL = 0xa2, VK_RCONTROL = 0xa3,
    VK_LMENU = 0xa4, VK_RMENU = 0xa5,
    VK_OEM_PLUS = 0xbb, VK_OEM_COMMA = 0xbc, VK_OEM_MINUS = 0xbd,
    VK_OEM_PERIOD = 0xbe, VK_OEM_4 = 0xdb, VK_OEM_6 = 0xdd,
    VK_ADD = 0x6b, VK_SUBTRACT = 0x6d,
};

// XInput bit layout is shared by XInput and PengVIn/Nouveau controller adapters.
inline constexpr std::uint16_t XI_DPAD_UP = 0x0001;
inline constexpr std::uint16_t XI_DPAD_DOWN = 0x0002;
inline constexpr std::uint16_t XI_DPAD_LEFT = 0x0004;
inline constexpr std::uint16_t XI_DPAD_RIGHT = 0x0008;
inline constexpr std::uint16_t XI_START = 0x0010;
inline constexpr std::uint16_t XI_BACK = 0x0020;
inline constexpr std::uint16_t XI_LEFT_THUMB = 0x0040;
inline constexpr std::uint16_t XI_RIGHT_THUMB = 0x0080;
inline constexpr std::uint16_t XI_LEFT_SHOULDER = 0x0100;
inline constexpr std::uint16_t XI_RIGHT_SHOULDER = 0x0200;
inline constexpr std::uint16_t XI_A = 0x1000;
inline constexpr std::uint16_t XI_B = 0x2000;
inline constexpr std::uint16_t XI_X = 0x4000;
inline constexpr std::uint16_t XI_Y = 0x8000;
inline constexpr std::uint16_t XI_SHOULDERS = XI_LEFT_SHOULDER | XI_RIGHT_SHOULDER;

#define XINPUT_GAMEPAD_DPAD_UP XI_DPAD_UP
#define XINPUT_GAMEPAD_DPAD_DOWN XI_DPAD_DOWN
#define XINPUT_GAMEPAD_DPAD_LEFT XI_DPAD_LEFT
#define XINPUT_GAMEPAD_DPAD_RIGHT XI_DPAD_RIGHT
#define XINPUT_GAMEPAD_START XI_START
#define XINPUT_GAMEPAD_BACK XI_BACK
#define XINPUT_GAMEPAD_LEFT_THUMB XI_LEFT_THUMB
#define XINPUT_GAMEPAD_RIGHT_THUMB XI_RIGHT_THUMB
#define XINPUT_GAMEPAD_LEFT_SHOULDER XI_LEFT_SHOULDER
#define XINPUT_GAMEPAD_RIGHT_SHOULDER XI_RIGHT_SHOULDER
#define XINPUT_GAMEPAD_A XI_A
#define XINPUT_GAMEPAD_B XI_B
#define XINPUT_GAMEPAD_X XI_X
#define XINPUT_GAMEPAD_Y XI_Y

namespace fm::input {
using Keys = std::array<std::uint8_t, 256>;

struct Frame {
    Keys keys{};
    std::uint16_t pad = 0;
    std::uint8_t left_trigger = 0, right_trigger = 0;
    std::uint64_t now_ms = 0;
    // UTF-8 from the host's text-input event; never inferred from a virtual key.
    std::string text;
};

inline bool down(const Keys& keys, int vk)
{
    return vk > 0 && vk < 256 && keys[static_cast<size_t>(vk)] != 0;
}
} // namespace fm::input
