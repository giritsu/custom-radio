// LarpCity's opt-in trainer input channel (gameinput.rs::menu_share, protocol 1).
// The runner drops physical LB/RB and navigation buttons here *before* gameplay
// can interpret them. In particular LB is the weapon wheel / tap-to-holster.
// We keep polling the original XInput / DualSense state for the radio menu.
struct LarpMenuPage {
    volatile LONG magic, version, buttons, menu_open, heartbeat;
};
struct LarpMenuHold {
    LarpMenuPage* owned = nullptr;
    LONG beat = 0;
    static LONG read(volatile LONG& x) { return InterlockedCompareExchange(&x, 0, 0); }
    static constexpr LONG magic = 0x5A52'4F58;

    static LarpMenuPage* page() {
        wchar_t enabled[4]{};
        if (GetEnvironmentVariableW(L"LARP_TRAINER", enabled, DWORD(std::size(enabled))) != 1 || enabled[0] != L'1')
            return nullptr;
        auto p = reinterpret_cast<LarpMenuPage*>(uintptr_t{0x5A52'4F58'0000});
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(p,&info,sizeof(info)) || info.BaseAddress!=p || info.RegionSize<sizeof(*p)
            || info.State!=MEM_COMMIT || info.Protect!=PAGE_READWRITE || info.Type!=MEM_PRIVATE)
            return nullptr;
        return read(p->magic)==magic && read(p->version)==1 ? p : nullptr;
    }
    bool tick(bool want, LarpMenuPage* p) {
        if (owned) {
            // Another menu changed the heartbeat. Stop touching its state.
            if (owned!=p || read(p->menu_open)!=1 || read(p->heartbeat)!=beat) {
                owned=nullptr;
                return false;
            }
            if (!want) {
                InterlockedCompareExchange(&p->menu_open,0,1);
                owned=nullptr;
                return false;
            }
        } else {
            if (!want || !p || read(p->magic)!=magic || read(p->version)!=1 ||
                InterlockedCompareExchange(&p->menu_open,1,0)!=0)
                return false;
            owned=p;
        }
        beat=InterlockedIncrement(&p->heartbeat); // if script ticks stop, upstream expires the hold itself
        return true;
    }
    bool tick(bool want) { return tick(want, want || owned ? page() : nullptr); }
} g_larp_menu_hold;
