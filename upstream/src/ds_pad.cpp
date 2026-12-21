#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ds_pad.hpp"

#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <xinput.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace fm {
namespace {

constexpr USHORT kSony = 0x054C;
enum class Kind { None, DualSense, DualShock4 };

Kind kind_of(USHORT pid)
{
    switch (pid) {
    case 0x0CE6: case 0x0DF2: return Kind::DualSense;   // DualSense, DualSense Edge
    case 0x05C4: case 0x09CC: case 0x0BA0: return Kind::DualShock4;
    default: return Kind::None;
    }
}

std::atomic<bool> g_run{false};
std::thread g_thread;
std::atomic<uint32_t> g_state{0};                  // buttons | lt << 16 | rt << 24
std::atomic<unsigned long long> g_state_ms{0};
LogFn g_log = nullptr;

// Hat switch (0 = up, clockwise, 8 = none) and the face/shoulder bytes to XInput bits.
uint16_t map_buttons(uint8_t b0, uint8_t b1)
{
    static const uint16_t hat[9] = {
        XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT,
        XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_DOWN,
        XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_LEFT,
        XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT, 0};
    uint16_t r = hat[(b0 & 0x0F) <= 8 ? (b0 & 0x0F) : 8];
    if (b0 & 0x10) r |= XINPUT_GAMEPAD_X;              // Square
    if (b0 & 0x20) r |= XINPUT_GAMEPAD_A;              // Cross
    if (b0 & 0x40) r |= XINPUT_GAMEPAD_B;              // Circle
    if (b0 & 0x80) r |= XINPUT_GAMEPAD_Y;              // Triangle
    if (b1 & 0x01) r |= XINPUT_GAMEPAD_LEFT_SHOULDER;  // L1
    if (b1 & 0x02) r |= XINPUT_GAMEPAD_RIGHT_SHOULDER; // R1
    if (b1 & 0x10) r |= XINPUT_GAMEPAD_BACK;           // Create / Share
    if (b1 & 0x20) r |= XINPUT_GAMEPAD_START;          // Options
    if (b1 & 0x40) r |= XINPUT_GAMEPAD_LEFT_THUMB;     // L3
    if (b1 & 0x80) r |= XINPUT_GAMEPAD_RIGHT_THUMB;    // R3
    return r;
}

// One input report -> state. Layouts: report 0x01 over USB (64 bytes; also DualSense's short Bluetooth
// report, 10 bytes), DualSense 0x31 and DualShock 4 0x11 over Bluetooth (2 or 3 more header bytes).
bool parse(Kind k, const uint8_t* r, DWORD n)
{
    size_t b0 = 0, b1 = 0, lt = 0, rt = 0;
    if (k == Kind::DualSense) {
        if (r[0] == 0x01 && n >= 64) { b0 = 8; b1 = 9; lt = 5; rt = 6; }
        else if (r[0] == 0x01 && n >= 10) { b0 = 5; b1 = 6; lt = 8; rt = 9; }
        else if (r[0] == 0x31 && n >= 12) { b0 = 9; b1 = 10; lt = 6; rt = 7; }
        else return false;
    } else {
        if (r[0] == 0x01 && n >= 10) { b0 = 5; b1 = 6; lt = 8; rt = 9; }
        else if (r[0] == 0x11 && n >= 12) { b0 = 7; b1 = 8; lt = 10; rt = 11; }
        else return false;
    }
    const uint32_t s = map_buttons(r[b0], r[b1]) | (uint32_t)r[lt] << 16 | (uint32_t)r[rt] << 24;
    g_state.store(s, std::memory_order_relaxed);
    g_state_ms.store(GetTickCount64(), std::memory_order_relaxed);
    return true;
}

// Finds the first Sony controller among the HID devices: opened read-only, shared with the game.
HANDLE open_pad(Kind* kind, USHORT* pid, DWORD* report_len)
{
    GUID hid;
    HidD_GetHidGuid(&hid);
    HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    HANDLE found = INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA ifd{sizeof ifd};
    for (DWORD i = 0; found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &ifd); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::vector<uint8_t> buf(need);
        auto* det = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, nullptr, nullptr)) continue;
        HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES at{sizeof at};
        const Kind k = HidD_GetAttributes(h, &at) && at.VendorID == kSony ? kind_of(at.ProductID) : Kind::None;
        PHIDP_PREPARSED_DATA pp = nullptr;
        HIDP_CAPS caps{};
        if (k != Kind::None && HidD_GetPreparsedData(h, &pp)) {
            HidP_GetCaps(pp, &caps);
            HidD_FreePreparsedData(pp);
        }
        // The gamepad collection only (usage page 1, usage 5 = game pad).
        if (k != Kind::None && caps.UsagePage == 0x01 && caps.Usage == 0x05 && caps.InputReportByteLength > 0) {
            found = h;
            *kind = k;
            *pid = at.ProductID;
            *report_len = caps.InputReportByteLength;
        } else {
            CloseHandle(h);
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

void reader()
{
    bool told_missing = false;
    while (g_run.load()) {
        Kind kind = Kind::None;
        USHORT pid = 0;
        DWORD len = 0;
        HANDLE h = open_pad(&kind, &pid, &len);
        if (h == INVALID_HANDLE_VALUE) {
            if (!told_missing && g_log) { g_log("controller: no PlayStation controller found yet (keeps looking)"); told_missing = true; }
            for (int i = 0; i < 20 && g_run.load(); ++i) Sleep(100);
            continue;
        }
        told_missing = false;
        if (g_log) g_log("controller: reading the %s directly (product %04X)", kind == Kind::DualSense ? "DualSense" : "DualShock 4", pid);
        std::vector<uint8_t> rep((std::max)(len, (DWORD)128));
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool ok = true;
        while (g_run.load() && ok) {
            ResetEvent(ov.hEvent);
            DWORD got = 0;
            if (!ReadFile(h, rep.data(), len, &got, &ov)) {
                if (GetLastError() != ERROR_IO_PENDING) { ok = false; break; }
                const DWORD w = WaitForSingleObject(ov.hEvent, 500);
                if (w == WAIT_TIMEOUT) { CancelIo(h); GetOverlappedResult(h, &ov, &got, TRUE); continue; }
                if (!GetOverlappedResult(h, &ov, &got, FALSE)) { ok = false; break; }
            }
            if (got) parse(kind, rep.data(), got);
        }
        CancelIo(h);
        CloseHandle(ov.hEvent);
        CloseHandle(h);
        if (g_log && g_run.load()) g_log("controller: the PlayStation controller went away (keeps looking)");
    }
}

} // namespace

void ds_pad_start(LogFn log)
{
    if (g_run.exchange(true)) return;
    g_log = log;
    g_thread = std::thread(reader);
}

void ds_pad_stop()
{
    if (!g_run.exchange(false)) return;
    if (g_thread.joinable()) g_thread.join();
}

bool ds_pad_state(uint16_t* buttons, uint8_t* lt, uint8_t* rt)
{
    const unsigned long long t = g_state_ms.load(std::memory_order_relaxed);
    if (!t || GetTickCount64() - t > 1000) return false;
    const uint32_t s = g_state.load(std::memory_order_relaxed);
    *buttons = (uint16_t)s;
    *lt = (uint8_t)(s >> 16);
    *rt = (uint8_t)(s >> 24);
    return true;
}

} // namespace fm
