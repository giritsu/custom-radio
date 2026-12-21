// apple_uia.cpp  --  the Apple Music app through UI Automation (see apple_uia.hpp).
// Element names follow the app's own layout: TransportBar > LCD > myScrollViewer (x2),
// LCDScrubber, CurrentTime, Duration; TransportControl_PlayPauseStop. The Mini Player window
// has the same fields under InputSiteWindowClass (Scrubber instead of LCDScrubber).
#include "apple_uia.hpp"

#include <windows.h>
#include <tlhelp32.h>
#include <oleauto.h>
#include <UIAutomation.h>

#include <algorithm>
#include <cwctype>
#include <set>
#include <string>
#include <vector>

namespace fm {
namespace {

LogFn g_log = nullptr;
#define L(...) do { if (g_log) g_log(__VA_ARGS__); } while (0)

IUIAutomation* g_uia = nullptr;
IUIAutomationElement* g_panel = nullptr;   // TransportBar (main window) or the Mini Player panel
bool g_mini = false;
bool g_listed = false;                      // the buttons were written to the log once
ULONGLONG g_next_find = 0;
std::wstring g_last_raw;
ULONGLONG g_unlock_at = 0;                  // when to lift the focus lock (0 = not locked)
bool g_said_lock = false;                    // last song line pair, for the scrubber log

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

bool ensure_uia()
{
    if (g_uia) return true;
    const HRESULT hr = CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                                        reinterpret_cast<void**>(&g_uia));
    if (FAILED(hr)) {
        static bool said = false;
        if (!said) { said = true; L("apple: UI Automation unavailable (0x%08X)", (unsigned)hr); }
        g_uia = nullptr;
        return false;
    }
    return true;
}

std::set<DWORD> apple_pids()
{
    std::set<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{sizeof pe};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, L"AppleMusic.exe") == 0) pids.insert(pe.th32ProcessID);
    CloseHandle(snap);
    return pids;
}

std::wstring bstr_take(BSTR b)
{
    std::wstring s = b ? std::wstring(b, SysStringLen(b)) : std::wstring();
    if (b) SysFreeString(b);
    return s;
}

std::wstring name_of(IUIAutomationElement* e)
{
    BSTR b = nullptr;
    if (!e || FAILED(e->get_CurrentName(&b))) return {};
    return bstr_take(b);
}

std::wstring id_of(IUIAutomationElement* e)
{
    BSTR b = nullptr;
    if (!e || FAILED(e->get_CurrentAutomationId(&b))) return {};
    return bstr_take(b);
}

IUIAutomationCondition* prop_cond(PROPERTYID prop, const wchar_t* value)
{
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(value);
    IUIAutomationCondition* c = nullptr;
    g_uia->CreatePropertyCondition(prop, v, &c);
    VariantClear(&v);
    return c;
}

IUIAutomationElement* find(IUIAutomationElement* root, TreeScope scope, PROPERTYID prop, const wchar_t* value)
{
    if (!root) return nullptr;
    IUIAutomationCondition* c = prop_cond(prop, value);
    if (!c) return nullptr;
    IUIAutomationElement* e = nullptr;
    root->FindFirst(scope, c, &e);
    c->Release();
    return e;
}

std::vector<IUIAutomationElement*> find_all(IUIAutomationElement* root, TreeScope scope, PROPERTYID prop, const wchar_t* value)
{
    std::vector<IUIAutomationElement*> out;
    if (!root) return out;
    IUIAutomationCondition* c = prop_cond(prop, value);
    if (!c) return out;
    IUIAutomationElementArray* arr = nullptr;
    if (SUCCEEDED(root->FindAll(scope, c, &arr)) && arr) {
        int n = 0;
        arr->get_Length(&n);
        for (int i = 0; i < n; ++i) {
            IUIAutomationElement* e = nullptr;
            if (SUCCEEDED(arr->GetElement(i, &e)) && e) out.push_back(e);
        }
        arr->Release();
    }
    c->Release();
    return out;
}

// Apple Music adds invisible direction marks to its text.
std::wstring clean(std::wstring s)
{
    s.erase(std::remove_if(s.begin(), s.end(), [](wchar_t c) {
                return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E);
            }),
            s.end());
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
    return s;
}

// The Mini Player repeats the scrolling text to fake an endless scroll: halve it back.
std::wstring dedupe(const std::wstring& s)
{
    if (s.size() < 3) return s;
    const std::wstring a = s.substr(0, (s.size() + 1) / 2 - 1), b = s.substr((s.size() + 1) / 2);
    return a == b ? dedupe(a) : s;
}

// "-1:30" or "3:05" -> seconds; -1 if it isn't a time.
int parse_time(std::wstring t)
{
    t = clean(t);
    if (!t.empty() && (t[0] == L'-' || t[0] == 0x2212)) t.erase(t.begin());
    int m = 0, s = 0;
    wchar_t extra = 0;
    if (swscanf(t.c_str(), L"%d:%d%lc", &m, &s, &extra) != 2) return -1;
    return m * 60 + s;
}

struct WinSearch { std::set<DWORD> pids; std::vector<HWND> wins; };
BOOL CALLBACK enum_win(HWND h, LPARAM lp)
{
    auto* ws = reinterpret_cast<WinSearch*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    wchar_t title[256] = {};
    GetWindowTextW(h, title, 255);
    // The app's own windows, and Store-app frames (ApplicationFrameHost) titled "Apple Music" / "Mini Player".
    const std::wstring t = title;
    if (ws->pids.count(pid) || t.find(L"Apple Music") != std::wstring::npos || t.find(L"Mini Player") != std::wstring::npos ||
        t.find(L"MiniPlayer") != std::wstring::npos)
        ws->wins.push_back(h);
    return TRUE;
}

int g_diag = 0;   // detailed search log, the first few tries only

std::string describe(HWND h)
{
    wchar_t title[128] = {}, cls[128] = {};
    GetWindowTextW(h, title, 127);
    GetClassNameW(h, cls, 127);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    char buf[400];
    snprintf(buf, sizeof buf, "'%s' class %s pid %lu%s%s", narrow(title).c_str(), narrow(cls).c_str(), pid,
             IsWindowVisible(h) ? "" : " hidden", IsIconic(h) ? " minimized" : "");
    return buf;
}

// Writes up to 60 named elements under a window (only while searching, the first few tries).
void dump_ids(IUIAutomationElement* w)
{
    IUIAutomationCondition* c = nullptr;
    g_uia->CreateTrueCondition(&c);
    if (!c) return;
    IUIAutomationElementArray* arr = nullptr;
    std::string line;
    int shown = 0, total = 0;
    if (SUCCEEDED(w->FindAll(TreeScope_Descendants, c, &arr)) && arr) {
        arr->get_Length(&total);
        for (int i = 0; i < total && shown < 60; ++i) {
            IUIAutomationElement* e = nullptr;
            if (FAILED(arr->GetElement(i, &e)) || !e) continue;
            const std::string id = narrow(id_of(e));
            if (!id.empty()) {
                ++shown;
                std::string nm = narrow(name_of(e));
                if (nm.size() > 30) nm.resize(30);
                const std::string item = id + (nm.empty() ? "" : "='" + nm + "'");
                if (line.size() + item.size() > 160) { L("apple:     ids: %s", line.c_str()); line.clear(); }
                line += (line.empty() ? "" : ", ") + item;
            }
            e->Release();
        }
        arr->Release();
    }
    c->Release();
    if (!line.empty()) L("apple:     ids: %s", line.c_str());
    L("apple:     (%d elements under this window)", total);
}

// Looks for the player bar under one window: Mini Player panel or TransportBar.
bool try_window(IUIAutomationElement* w, IUIAutomationElement*& bar)
{
    std::wstring n = name_of(w);
    n.erase(std::remove(n.begin(), n.end(), L' '), n.end());
    if (n == L"MiniPlayer") {
        if (IUIAutomationElement* p = find(w, TreeScope_Descendants, UIA_ClassNamePropertyId, L"InputSiteWindowClass")) {
            release(bar);
            g_panel = p;
            g_mini = true;
            return true;
        }
    }
    if (!bar) bar = find(w, TreeScope_Descendants, UIA_AutomationIdPropertyId, L"TransportBar");
    return false;
}

// The app's player bar: the Mini Player first (it always shows the times), else TransportBar.
bool find_panel()
{
    release(g_panel);
    WinSearch ws;
    ws.pids = apple_pids();
    if (ws.pids.empty()) return false;
    const bool diag = g_diag < 3;
    ++g_diag;
    EnumWindows(enum_win, reinterpret_cast<LPARAM>(&ws));
    if (diag) {
        std::string p;
        for (DWORD id : ws.pids) p += std::to_string(id) + " ";
        L("apple: search: AppleMusic.exe pid %s, %zu candidate window(s)", p.c_str(), ws.wins.size());
    }
    IUIAutomationElement* bar = nullptr;
    for (HWND h : ws.wins) {
        IUIAutomationElement* w = nullptr;
        const HRESULT hr = g_uia->ElementFromHandle(h, &w);
        if (FAILED(hr) || !w) {
            if (diag) L("apple:   %s: no UI Automation element (0x%08X)", describe(h).c_str(), (unsigned)hr);
            continue;
        }
        const bool mini = try_window(w, bar);
        if (diag) L("apple:   %s: automation name '%s'%s", describe(h).c_str(), narrow(name_of(w)).c_str(),
                    mini ? " -> Mini Player" : bar ? " -> player bar found" : "");
        if (diag && g_diag == 1 && !mini && !bar && IsWindowVisible(h)) dump_ids(w);
        w->Release();
        if (mini) return true;
    }
    // Same as the Apple Music status apps: the desktop's children that belong to the app.
    if (!bar) {
        IUIAutomationElement* desk = nullptr;
        if (SUCCEEDED(g_uia->GetRootElement(&desk)) && desk) {
            for (DWORD pid : ws.pids) {
                VARIANT v;
                VariantInit(&v);
                v.vt = VT_I4;
                v.lVal = (LONG)pid;
                IUIAutomationCondition* c = nullptr;
                g_uia->CreatePropertyCondition(UIA_ProcessIdPropertyId, v, &c);
                if (!c) continue;
                IUIAutomationElementArray* arr = nullptr;
                if (SUCCEEDED(desk->FindAll(TreeScope_Children, c, &arr)) && arr) {
                    int n = 0;
                    arr->get_Length(&n);
                    if (diag) L("apple:   desktop has %d element(s) of pid %lu", n, pid);
                    for (int i = 0; i < n && !g_panel; ++i) {
                        IUIAutomationElement* w = nullptr;
                        if (FAILED(arr->GetElement(i, &w)) || !w) continue;
                        const bool mini = try_window(w, bar);
                        if (diag) L("apple:   desktop element '%s'%s", narrow(name_of(w)).c_str(),
                                    mini ? " -> Mini Player" : bar ? " -> player bar found" : "");
                        w->Release();
                    }
                    arr->Release();
                }
                c->Release();
                if (g_panel) break;
            }
            desk->Release();
        }
        if (g_panel) { release(bar); return true; }
    }
    if (!bar) {
        if (diag) L("apple: search: no player bar in any Apple Music window");
        return false;
    }
    g_panel = bar;
    g_mini = false;
    return true;
}

// Writes the player bar's buttons to the log once (helps when Apple changes the app).
void list_buttons()
{
    if (g_listed || !g_panel) return;
    g_listed = true;
    IUIAutomationCondition* c = nullptr;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_I4;
    v.lVal = UIA_ButtonControlTypeId;
    g_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &c);
    if (!c) return;
    IUIAutomationElementArray* arr = nullptr;
    std::string line;
    if (SUCCEEDED(g_panel->FindAll(TreeScope_Descendants, c, &arr)) && arr) {
        int n = 0;
        arr->get_Length(&n);
        for (int i = 0; i < n; ++i) {
            IUIAutomationElement* e = nullptr;
            if (FAILED(arr->GetElement(i, &e)) || !e) continue;
            const std::string item = narrow(id_of(e)) + "='" + narrow(name_of(e)) + "'";
            if (line.size() + item.size() > 150) { L("apple: buttons: %s", line.c_str()); line.clear(); }
            line += (line.empty() ? "" : ", ") + item;
            e->Release();
        }
        arr->Release();
    }
    c->Release();
    if (!line.empty()) L("apple: buttons: %s", line.c_str());
}

IUIAutomationElement* button(std::initializer_list<const wchar_t*> ids)
{
    for (const wchar_t* id : ids)
        if (IUIAutomationElement* e = find(g_panel, TreeScope_Descendants, UIA_AutomationIdPropertyId, id)) return e;
    return nullptr;
}

bool invoke(IUIAutomationElement* e)
{
    if (!e) return false;
    IUIAutomationInvokePattern* ip = nullptr;
    bool ok = false;
    if (SUCCEEDED(e->GetCurrentPatternAs(UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern), reinterpret_cast<void**>(&ip))) && ip) {
        ok = SUCCEEDED(ip->Invoke());
        ip->Release();
    }
    e->Release();
    return ok;
}

IUIAutomationRangeValuePattern* scrubber()
{
    IUIAutomationElement* s = nullptr;
    if (g_mini) {
        s = find(g_panel, TreeScope_Children, UIA_AutomationIdPropertyId, L"Scrubber");
    } else if (IUIAutomationElement* lcd = find(g_panel, TreeScope_Children, UIA_AutomationIdPropertyId, L"LCD")) {
        s = find(lcd, TreeScope_Children, UIA_AutomationIdPropertyId, L"LCDScrubber");
        lcd->Release();
    }
    if (!s) return nullptr;
    IUIAutomationRangeValuePattern* rv = nullptr;
    s->GetCurrentPatternAs(UIA_RangeValuePatternId, __uuidof(IUIAutomationRangeValuePattern), reinterpret_cast<void**>(&rv));
    s->Release();
    return rv;
}

// ---- keeping Apple Music's windows out of sight while its slider is moved -------------------
// Moving the slider makes Apple Music show / raise its window over the game (without taking the
// focus). During a scrub and 1.5 s after it: its windows are fully transparent, pushed behind the
// game, minimized again if they were, and windows that pop up are hidden again.
struct WinSnap {
    HWND h;
    bool vis, min, layered, had_attr;
    LONG_PTR ex;
    COLORREF key;
    BYTE alpha;
    DWORD flags;
};
std::vector<WinSnap> g_snaps;
ULONGLONG g_guard_until = 0;
HWND g_game = nullptr;
std::set<DWORD> g_guard_pids;
bool g_said_guard = false;

struct AllWins { std::set<DWORD> pids; std::vector<HWND> wins; };
BOOL CALLBACK enum_all(HWND h, LPARAM lp)
{
    auto* a = reinterpret_cast<AllWins*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (a->pids.count(pid)) a->wins.push_back(h);
    return TRUE;
}

void make_clear(WinSnap& w)
{
    if (!w.layered) SetWindowLongPtrW(w.h, GWL_EXSTYLE, w.ex | WS_EX_LAYERED);
    SetLayeredWindowAttributes(w.h, 0, 0, LWA_ALPHA);
}

WinSnap snap_of(HWND h)
{
    WinSnap w{};
    w.h = h;
    w.vis = IsWindowVisible(h) != FALSE;
    w.min = IsIconic(h) != FALSE;
    w.ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    w.layered = (w.ex & WS_EX_LAYERED) != 0;
    if (w.layered) w.had_attr = GetLayeredWindowAttributes(h, &w.key, &w.alpha, &w.flags) != FALSE;
    return w;
}

void guard_begin(const std::set<DWORD>& pids, HWND game)
{
    g_guard_until = GetTickCount64() + 1500;
    // While the game is in front it can stop other apps from taking the focus.
    if (!g_unlock_at) {
        const BOOL locked = LockSetForegroundWindow(LSFW_LOCK);
        if (!g_said_lock) {
            g_said_lock = true;
            L("apple: focus lock during scrubbing: %s", locked ? "on" : "not available (the game isn't the foreground app)");
        }
        if (locked) g_unlock_at = g_guard_until;
    } else {
        g_unlock_at = g_guard_until;
    }
    if (!g_snaps.empty()) return;   // already guarding: just extend
    g_guard_pids = pids;
    g_game = game;
    AllWins a;
    a.pids = pids;
    EnumWindows(enum_all, reinterpret_cast<LPARAM>(&a));
    for (HWND h : a.wins) {
        WinSnap w = snap_of(h);
        make_clear(w);
        g_snaps.push_back(w);
    }
}

void guard_enforce()
{
    if (g_snaps.empty()) return;
    // New windows that appeared meanwhile: guard them too.
    AllWins a;
    a.pids = g_guard_pids;
    EnumWindows(enum_all, reinterpret_cast<LPARAM>(&a));
    for (HWND h : a.wins) {
        if (std::none_of(g_snaps.begin(), g_snaps.end(), [h](const WinSnap& w) { return w.h == h; })) {
            WinSnap w = snap_of(h);
            w.vis = false;   // it wasn't there before: keep it hidden
            make_clear(w);
            g_snaps.push_back(w);
        }
    }
    for (auto& w : g_snaps) {
        if (!IsWindow(w.h)) continue;
        const bool vis = IsWindowVisible(w.h) != FALSE, mn = IsIconic(w.h) != FALSE;
        if (!w.vis && vis) {
            ShowWindow(w.h, SW_HIDE);
            if (!g_said_guard) {
                g_said_guard = true;
                wchar_t t[128] = {}, c[128] = {};
                GetWindowTextW(w.h, t, 127);
                GetClassNameW(w.h, c, 127);
                L("apple: hid a window Apple Music showed while scrubbing: '%s' (%s)", narrow(t).c_str(), narrow(c).c_str());
            }
        } else if (w.min && !mn) {
            ShowWindow(w.h, SW_SHOWMINNOACTIVE);
        } else if (vis) {
            SetWindowPos(w.h, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }
    if (g_game && IsWindow(g_game) && GetForegroundWindow() != g_game) SetForegroundWindow(g_game);
}

void guard_end()
{
    guard_enforce();
    for (auto& w : g_snaps) {
        if (!IsWindow(w.h)) continue;
        if (w.layered) {
            if (w.had_attr) SetLayeredWindowAttributes(w.h, w.key, w.alpha, w.flags);
            else SetLayeredWindowAttributes(w.h, 0, 255, LWA_ALPHA);
        } else {
            SetWindowLongPtrW(w.h, GWL_EXSTYLE, GetWindowLongPtrW(w.h, GWL_EXSTYLE) & ~(LONG_PTR)WS_EX_LAYERED);
        }
    }
    g_snaps.clear();
    g_guard_until = 0;
}

} // namespace

void apple_uia_init(LogFn log) { g_log = log; }

bool apple_uia_running() { return !apple_pids().empty(); }

void apple_uia_reset()
{
    release(g_panel);
    g_next_find = 0;
}

bool apple_uia_poll(AppleUiaState& st)
{
    st = AppleUiaState{};
    if (!ensure_uia()) return false;
    if (!g_panel) {
        if (GetTickCount64() < g_next_find) return false;
        g_next_find = GetTickCount64() + 1000;
        if (!find_panel()) return false;
        L("apple: reading the Apple Music %s", g_mini ? "Mini Player" : "window");
        list_buttons();
    }
    st.window = true;

    IUIAutomationElement* fields_panel = g_mini ? g_panel : find(g_panel, TreeScope_Children, UIA_AutomationIdPropertyId, L"LCD");
    if (!fields_panel) {
        // The element went stale (the app rebuilt its window): look again next time.
        BOOL off = FALSE;
        if (FAILED(g_panel->get_CurrentIsOffscreen(&off))) { apple_uia_reset(); st.window = false; return false; }
        return true;
    }
    if (g_mini) fields_panel->AddRef();   // released below like a found element

    auto fields = find_all(fields_panel, TreeScope_Children, UIA_AutomationIdPropertyId, L"myScrollViewer");
    if (fields.size() >= 2) {
        IUIAutomationElement *song = fields[0], *sub = fields[1];
        RECT r0{}, r1{};
        song->get_CurrentBoundingRectangle(&r0);
        sub->get_CurrentBoundingRectangle(&r1);
        if (r0.bottom > r1.bottom) std::swap(song, sub);   // the song line is the upper one
        std::wstring title = clean(name_of(song)), line2 = clean(name_of(sub));
        if (g_mini) { title = dedupe(title); line2 = dedupe(line2); }
        // "Artist — Album" (an em dash); classical: "By Composer — Performer — Album".
        std::wstring artist = line2;
        const size_t d = line2.find(L" — ");
        if (d != std::wstring::npos) {
            artist = line2.substr(0, d);
            if (artist.rfind(L"By ", 0) == 0) {
                const size_t d2 = line2.find(L" — ", d + 3);
                artist = line2.substr(d + 3, d2 == std::wstring::npos ? std::wstring::npos : d2 - d - 3);
            }
        }
        st.has_song = !title.empty();
        st.title = title;
        st.artist = artist;
    }
    for (auto* e : fields) e->Release();

    // Times: shown in the Mini Player, and in the main window while the pointer is over it.
    int cur = -1, remain = -1;
    if (IUIAutomationElement* e = find(fields_panel, TreeScope_Children, UIA_AutomationIdPropertyId, L"CurrentTime")) {
        cur = parse_time(name_of(e));
        e->Release();
    }
    if (IUIAutomationElement* e = find(fields_panel, TreeScope_Children, UIA_AutomationIdPropertyId, L"Duration")) {
        remain = parse_time(name_of(e));
        e->Release();
    }
    fields_panel->Release();

    double val = 0, mx = 0, mn = 0;
    bool have_rv = false;
    if (IUIAutomationRangeValuePattern* rv = scrubber()) {
        have_rv = SUCCEEDED(rv->get_CurrentValue(&val)) && SUCCEEDED(rv->get_CurrentMaximum(&mx));
        rv->get_CurrentMinimum(&mn);
        rv->Release();
    }
    if (cur >= 0 && remain >= 0) {
        st.pos_s = cur;
        st.len_s = cur + remain;
    } else if (have_rv && mx - mn > 0) {
        // Without the times the slider is all there is; it counts in seconds when its range is long enough.
        if (mx - mn > 20) { st.pos_s = val - mn; st.len_s = mx - mn; }
    }
    const std::wstring raw = st.title + L"\n" + st.artist;
    if (st.has_song && raw != g_last_raw) {
        g_last_raw = raw;
        L("apple: song '%s' by '%s', times %d / -%d, slider %.1f of %.1f..%.1f", narrow(st.title).c_str(), narrow(st.artist).c_str(),
          cur, remain, val, mn, mx);
    }

    // Play / pause: the button's name says what pressing it would do ("Play" = paused now).
    if (IUIAutomationElement* pp = find(g_panel, TreeScope_Descendants, UIA_AutomationIdPropertyId, L"TransportControl_PlayPauseStop")) {
        const std::wstring n = name_of(pp);
        pp->Release();
        if (n == L"Play") { st.known_play = true; st.playing = false; }
        else if (n == L"Pause" || n == L"Stop") { st.known_play = true; st.playing = true; }
    }
    return true;
}

void apple_uia_play_pause()
{
    if (!g_panel) return;
    if (!invoke(button({L"TransportControl_PlayPauseStop"}))) L("apple: couldn't press play / pause");
}

void apple_uia_next()
{
    if (!g_panel) return;
    if (!invoke(button({L"TransportControl_SkipForward", L"TransportControl_Next", L"TransportControl_NextTrack", L"SkipForward",
                        L"Next"})))
        L("apple: couldn't find the next-song button");
}

void apple_uia_prev()
{
    if (!g_panel) return;
    if (!invoke(button({L"TransportControl_SkipBack", L"TransportControl_Previous", L"TransportControl_PreviousTrack", L"SkipBack",
                        L"Previous"})))
        L("apple: couldn't find the previous-song button");
}

bool apple_uia_seek(double target_s, double len_s)
{
    if (!g_panel || len_s <= 0) return false;
    IUIAutomationRangeValuePattern* rv = scrubber();
    if (!rv) return false;
    double mx = 0, mn = 0;
    rv->get_CurrentMaximum(&mx);
    rv->get_CurrentMinimum(&mn);
    const double frac = std::clamp(target_s / len_s, 0.0, 1.0);
    const bool ok = SUCCEEDED(rv->SetValue(mn + frac * (mx - mn)));
    rv->Release();
    return ok;
}

void apple_uia_tick()
{
    if (g_guard_until) {
        if (GetTickCount64() >= g_guard_until) guard_end();
        else guard_enforce();
    }
    if (g_unlock_at && GetTickCount64() >= g_unlock_at) {
        g_unlock_at = 0;
        LockSetForegroundWindow(LSFW_UNLOCK);
    }
}

bool apple_uia_seek_any(double target_s, double len_s)
{
    if (len_s <= 0 || !ensure_uia()) return false;
    WinSearch ws;
    ws.pids = apple_pids();
    if (ws.pids.empty()) return false;
    EnumWindows(enum_win, reinterpret_cast<LPARAM>(&ws));
    static int listed = 0;
    bool ok = false;
    for (HWND h : ws.wins) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (!ws.pids.count(pid)) continue;
        IUIAutomationElement* w = nullptr;
        if (FAILED(g_uia->ElementFromHandle(h, &w)) || !w) continue;
        IUIAutomationElement* sl = nullptr;
        for (const wchar_t* id : {L"LCDScrubber", L"Scrubber"})
            if (!sl) sl = find(w, TreeScope_Descendants, UIA_AutomationIdPropertyId, id);
        if (sl) {
            IUIAutomationRangeValuePattern* rv = nullptr;
            if (SUCCEEDED(sl->GetCurrentPatternAs(UIA_RangeValuePatternId, __uuidof(IUIAutomationRangeValuePattern),
                                                  reinterpret_cast<void**>(&rv))) && rv) {
                double mx = 0, mn = 0;
                rv->get_CurrentMaximum(&mx);
                rv->get_CurrentMinimum(&mn);
                const double frac = std::clamp(target_s / len_s, 0.0, 1.0);
                const HWND fg = GetForegroundWindow();
                guard_begin(ws.pids, fg);
                const HRESULT hr = rv->SetValue(mn + frac * (mx - mn));
                guard_enforce();
                ok = SUCCEEDED(hr);
                L("apple: moved the progress slider to %.0f s: %s", target_s, ok ? "ok" : "refused");
                rv->Release();
            }
            sl->Release();
        } else if (listed < 2) {
            // No known slider: list the sliders this window has (for fixing the names).
            ++listed;
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_I4;
            v.lVal = UIA_SliderControlTypeId;
            IUIAutomationCondition* c = nullptr;
            g_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &c);
            IUIAutomationElementArray* arr = nullptr;
            int n = 0;
            if (c && SUCCEEDED(w->FindAll(TreeScope_Descendants, c, &arr)) && arr) {
                arr->get_Length(&n);
                for (int i = 0; i < n; ++i) {
                    IUIAutomationElement* e = nullptr;
                    if (FAILED(arr->GetElement(i, &e)) || !e) continue;
                    L("apple: slider in '%s': id '%s' name '%s'", describe(h).c_str(), narrow(id_of(e)).c_str(),
                      narrow(name_of(e)).c_str());
                    e->Release();
                }
                arr->Release();
            }
            if (c) c->Release();
            if (!n) L("apple: no sliders in %s", describe(h).c_str());
        }
        w->Release();
        if (ok) break;
    }
    return ok;
}

} // namespace fm
