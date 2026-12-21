// radio_objects.cpp  --  learn the radio objects the game's script uses (see radio_objects.hpp).
//
// Found in game_scarlett_master.exe (1.0.2.1): the handler of AUDIO::_PUSH_ENTITY_RADIO_OVERRIDE
// (0x334FA1E99A0A0520) is at 0x4BF73E0 and starts "push rsi; sub rsp,40h; cmp dword [rcx+10h],0".
// Its first 5 bytes become a jump to a stub near the game image; the stub runs detour(), which reads
// the entity (args 0-1 of the native call context) and then runs the original through a trampoline.

#include "radio_objects.hpp"
#include "wheel_probe.hpp"

#include <windows.h>

#include <cstring>
#include <mutex>

namespace fm {
namespace {

constexpr uintptr_t kPushOverrideRva = 0x4BF73E0;
// push rsi / sub rsp,40h / cmp dword ptr [rcx+10h],0
constexpr uint8_t kPrologue[9] = {0x56, 0x48, 0x83, 0xEC, 0x40, 0x83, 0x79, 0x10, 0x00};
constexpr int kStolen = 5;   // push rsi + sub rsp,40h
constexpr size_t kMaxObjects = 32;

using HandlerFn = void (*)(void* ctx);
HandlerFn g_orig = nullptr;
uint8_t* g_target = nullptr;
uint8_t* g_page = nullptr;
uint8_t g_saved[kStolen] = {};

std::mutex g_mu;
std::vector<RadioObject> g_objects;

bool rd(const void* a, void* out, size_t n)
{
    __try { memcpy(out, a, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void remember(uint64_t lo, uint64_t hi)
{
    if (!lo && !hi) return;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const RadioObject& o : g_objects)
        if (o.lo == lo && o.hi == hi) return;
    if (g_objects.size() >= kMaxObjects) g_objects.erase(g_objects.begin());
    g_objects.push_back({lo, hi});
}

void detour(void* ctx)
{
    // Native call context: [ctx] = argument slots (8 bytes each), [ctx+10h] = argument count.
    uint64_t* args = nullptr;
    int32_t count = 0;
    uint64_t ent[2] = {};
    if (rd(ctx, &args, 8) && rd((uint8_t*)ctx + 0x10, &count, 4) && count >= 2 && args && rd(args, ent, 16))
        remember(ent[0], ent[1]);
    g_orig(ctx);
}

uint8_t* alloc_near(uint8_t* where)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    for (uintptr_t step = 1; step < 0x7000; ++step) {   // up to ~1.75 GB below the image
        const uintptr_t at = ((uintptr_t)where & ~(gran - 1)) - step * gran;
        if (void* p = VirtualAlloc((void*)at, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
            return (uint8_t*)p;
    }
    return nullptr;
}

void put_abs_jmp(uint8_t* at, uint64_t to)
{
    at[0] = 0xFF; at[1] = 0x25;
    memset(at + 2, 0, 4);
    memcpy(at + 6, &to, 8);
}

} // namespace

bool radio_objects_install(LogFn L)
{
    if (g_target) return true;
    uint8_t* base = find_game_base();
    if (!base) return false;
    uint8_t* target = base + kPushOverrideRva;
    uint8_t cur[sizeof(kPrologue)] = {};
    if (!rd(target, cur, sizeof(cur)) || memcmp(cur, kPrologue, sizeof(kPrologue)) != 0) {
        L("radios: the entity radio override function is not where expected; radio objects unavailable");
        return false;
    }
    g_page = alloc_near(base);
    if (!g_page) { L("radios: no memory near the game; radio objects unavailable"); return false; }
    // Trampoline: the stolen instructions, then jump back after them.
    memcpy(g_page, target, kStolen);
    put_abs_jmp(g_page + kStolen, (uint64_t)(uintptr_t)(target + kStolen));
    g_orig = reinterpret_cast<HandlerFn>(g_page);
    // Stub (reachable with a 5-byte jump): jump to the detour.
    uint8_t* stub = g_page + 32;
    put_abs_jmp(stub, (uint64_t)(uintptr_t)&detour);
    const int64_t rel = (int64_t)(stub - (target + 5));
    if (rel > INT32_MAX || rel < INT32_MIN) { VirtualFree(g_page, 0, MEM_RELEASE); g_page = nullptr; return false; }

    uint8_t patch[kStolen];
    patch[0] = 0xE9;
    const int32_t r32 = (int32_t)rel;
    memcpy(patch + 1, &r32, 4);
    DWORD old = 0;
    if (!VirtualProtect(target, kStolen, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(g_saved, target, kStolen);
    memcpy(target, patch, kStolen);
    FlushInstructionCache(GetCurrentProcess(), target, kStolen);
    DWORD tmp;
    VirtualProtect(target, kStolen, old, &tmp);
    g_target = target;
    L("radios: watching the game's radio objects (hook at game+%X)", (unsigned)kPushOverrideRva);
    return true;
}

void radio_objects_uninstall()
{
    if (!g_target) return;
    DWORD old = 0;
    if (VirtualProtect(g_target, kStolen, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(g_target, g_saved, kStolen);
        FlushInstructionCache(GetCurrentProcess(), g_target, kStolen);
        DWORD tmp;
        VirtualProtect(g_target, kStolen, old, &tmp);
    }
    g_target = nullptr;   // the trampoline page stays: a call may still be running through it
}

std::vector<RadioObject> radio_objects_list()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_objects;
}

void radio_objects_forget(const RadioObject& o)
{
    std::lock_guard<std::mutex> lk(g_mu);
    for (size_t i = 0; i < g_objects.size(); ++i)
        if (g_objects[i].lo == o.lo && g_objects[i].hi == o.hi) { g_objects.erase(g_objects.begin() + i); return; }
}

} // namespace fm
