#pragma once
#include <windows.h>
#include <cstdint>

// Private, unnamed, inherited mapping. Only the helper writes events, only the game consumes them.
namespace fm::surface {
enum Kind : int { Key, Character, PointerDown, PointerUp, CancelDrag, Wheel, Back };
struct Event {
    Kind kind; int value, x, y; bool ctrl, repeat, shift; LONG epoch{}; LONG64 queued_us{};
    unsigned list_generation{};
    int list_first=-1;
    bool moving=false;
};
struct Draw { float x,y,w,h; uint32_t color; char text[384]; }; // w==0: text
inline constexpr int draw_capacity=128;
// At most two animated pieces per toggle on an eight-row page. Model actions stay on the game thread.
struct Glide { int item; float dx; ULONGLONG at; };
struct Scene {
    int count; Draw items[draw_capacity]; int glides; Glide thumb[16]; ULONGLONG fade_at;
    // Stable targets only. Animation frames are generated in the helper.
    unsigned generation;
    int first,total,selected,section;
    ULONGLONG panel_exit;
    signed char layer[draw_capacity];
};
inline float glide_position(ULONGLONG now,ULONGLONG at) {
    if (now<=at) return 0;
    if (now-at>=150) return 1;
    const auto remaining=1.f-float(now-at)/150.f;
    return 1.f-remaining*remaining;
}
inline ULONGLONG animate_scene(Scene &s,ULONGLONG now) {
    ULONGLONG until=s.fade_at ? s.fade_at+200 : 0;
    for (int i=0;i<s.glides && i<16;++i) {
        const auto &g=s.thumb[i];
        if (g.item<0 || g.item>=s.count) continue;
        s.items[g.item].x+=g.dx*glide_position(now,g.at);
        if (until<g.at+150) until=g.at+150;
    }
    return until;
}
// The first draw is a box, so its text buffer is unused by older helpers.
inline void set_scene_opacity(Scene &s,unsigned char opacity) {
    if (s.count>0 && s.items[0].w>0) {
        s.items[0].text[0]='O';
        s.items[0].text[1]=(char)opacity;
    }
}
inline BYTE scene_opacity(const Scene &s) {
    return s.count>0 && s.items[0].w>0 && s.items[0].text[0]=='O'
           ? (BYTE)s.items[0].text[1] : 255;
}
struct Channel {
    volatile LONG head, tail, close, overflow;
    volatile LONG focus_epoch; // helper increments on deactivation; reject input queued for an old session
    volatile LONG guard, revision, pointer; // packed client coordinates in ten-thousandths
    DWORD parent;
    uint64_t owner;
    Event events[128];
    Scene scene;
    alignas(8) LONG64 published_us;  // guarded alongside Scene
    alignas(8) volatile LONG64 presented, queue_us, queue_max_us, draw_us, draw_max_us;
    alignas(8) volatile LONG64 anim_steps,anim_time,anim_max;
    volatile LONG submit_failures;
};
inline LONG64 clock_us() {
    static const LONG64 frequency=[] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER t{}; QueryPerformanceCounter(&t);
    return t.QuadPart/frequency*1000000 + (t.QuadPart%frequency)*1000000/frequency;
}
inline LONG64 read64(volatile LONG64 &v) { return InterlockedCompareExchange64(&v,0,0); }
inline void max64(volatile LONG64 &v,LONG64 value) {
    // The helper is the sole writer; the host only reads.
    if (value>read64(v)) InterlockedExchange64(&v,value);
}
inline LONG load(volatile LONG& v) { return InterlockedCompareExchange(&v, 0, 0); }
enum class MenuFocus { active, owner_returned, elsewhere };
inline MenuFocus menu_focus(HWND foreground,HWND owner,HWND helper) {
    if (foreground && foreground==helper) return MenuFocus::active;
    if (foreground && foreground==owner) return MenuFocus::owner_returned;
    return MenuFocus::elsewhere;
}
inline bool send(Channel& c, Event e) {
    LONG w = load(c.head), next = (w + 1) % 128;
    if (next == load(c.tail)) { InterlockedExchange(&c.overflow, 1); return false; }
    e.epoch=load(c.focus_epoch);
    e.queued_us=clock_us();
    c.events[w] = e;
    InterlockedExchange(&c.head, next);
    return true;
}
inline bool pop(Channel& c, Event& e) {
    LONG r = load(c.tail);
    if (r == load(c.head)) return false;
    e = c.events[r];
    InterlockedExchange(&c.tail, (r + 1) % 128);
    return true;
}
}
