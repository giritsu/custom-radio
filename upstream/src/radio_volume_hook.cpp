// radio_volume_hook.cpp  --  a volume for the game's radio stations, separate from the Media slider.
//
// Found in game_scarlett_master.exe (1.0.2.1): every audio frame the game turns the volume sliders
// (an int array at 0x9F15E94, read by 0x53A58C0(index)) into attenuation variables of the global
// audio variable set (*0x9E25DC0), through 0x5320C60(set, hash, value):
//     var[hash_i] = 1 - slider(i)
// The radio's sound uses the Media slider's variable. This hooks 0x5320C60 and, for that one
// variable in that one set, applies the radio volume on top: 1 - slider * radio_volume.
// Every other variable and caller goes through unchanged.

#include "radio_volume_hook.hpp"
#include "wheel_probe.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>

namespace fm {
namespace {

constexpr uintptr_t kSetVarRva = 0x5320C60;
constexpr uintptr_t kVarSetPtrRva = 0x9E25DC0;
constexpr uintptr_t kSlidersRva = 0x9F15E94;
// movsxd r8,[rcx+0D0h] / test r8,r8 / je +28h / lea r9,[r8*8+0]   (20 bytes)
constexpr uint8_t kPrologue[20] = {0x4C, 0x63, 0x81, 0xD0, 0x00, 0x00, 0x00, 0x4D, 0x85, 0xC0,
                                   0x74, 0x28, 0x4E, 0x8D, 0x0C, 0xC5, 0x00, 0x00, 0x00, 0x00};

using SetVarFn = void(__fastcall*)(void* set, uint32_t hash, float v);
SetVarFn g_orig = nullptr;
uint8_t* g_base = nullptr;
std::atomic<uint32_t> g_media_var{0};
std::atomic<float> g_factor{1.0f};
bool g_installed = false;

void __fastcall detour(void* set, uint32_t hash, float v)
{
    const float f = g_factor.load(std::memory_order_relaxed);
    if (f != 1.0f && hash == g_media_var.load(std::memory_order_relaxed) &&
        set == *reinterpret_cast<void**>(g_base + kVarSetPtrRva)) {
        v = 1.0f - (1.0f - v) * f;   // v = 1 - slider  ->  1 - slider * f
    }
    g_orig(set, hash, v);
}

bool rd(uintptr_t a, void* out, size_t n)
{
    __try { memcpy(out, reinterpret_cast<const void*>(a), n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void put_abs_jmp(uint8_t* at, uint64_t to)
{
    at[0] = 0xFF; at[1] = 0x25;
    memset(at + 2, 0, 4);
    memcpy(at + 6, &to, 8);
}

} // namespace

bool radio_volume_hook_install(LogFn L, uint32_t media_var)
{
    if (g_installed) return true;
    g_base = find_game_base();
    if (!g_base) return false;
    uint8_t* target = g_base + kSetVarRva;
    uint8_t cur[20] = {};
    if (!rd((uintptr_t)target, cur, 20) || memcmp(cur, kPrologue, 20) != 0) {
        L("radiovol: audio variable setter not where expected; game station volume unavailable");
        return false;
    }
    g_media_var = media_var;
    uint8_t* t = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!t) return false;
    // Trampoline: movsxd + test (10 bytes), je rel32 -> stub (jmp to target+0x34), lea (8 bytes), jmp back.
    uint8_t* p = t;
    memcpy(p, kPrologue, 10); p += 10;
    p[0] = 0x0F; p[1] = 0x84;
    uint8_t* je_rel = p + 2;
    p += 6;
    memcpy(p, kPrologue + 12, 8); p += 8;
    put_abs_jmp(p, (uint64_t)(uintptr_t)(target + 20)); p += 14;
    uint8_t* stub = p;
    put_abs_jmp(stub, (uint64_t)(uintptr_t)(target + 12 + 0x28));   // original je destination (0x5320C94)
    const int32_t rel = (int32_t)(stub - (je_rel + 4));
    memcpy(je_rel, &rel, 4);
    g_orig = reinterpret_cast<SetVarFn>(t);

    uint8_t patch[20];
    put_abs_jmp(patch, (uint64_t)(uintptr_t)&detour);
    memset(patch + 14, 0x90, 6);
    DWORD old = 0;
    if (!VirtualProtect(target, 20, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(target, patch, 20);
    FlushInstructionCache(GetCurrentProcess(), target, 20);
    DWORD tmp;
    VirtualProtect(target, 20, old, &tmp);
    g_installed = true;
    L("radiovol: hooked the audio variable setter at game+%X (radio volume on variable %08X)", (unsigned)kSetVarRva,
      media_var);
    return true;
}

void radio_volume_set(float factor) { g_factor = factor < 0 ? 0.f : (factor > 1 ? 1.f : factor); }

bool radio_volume_sliders(int out[6])
{
    if (!g_base) g_base = find_game_base();
    return g_base && rd((uintptr_t)(g_base + kSlidersRva), out, 6 * sizeof(int));
}

} // namespace fm
