// Native pause entry and Settings host. Only game UI callbacks cross this bridge.
#include "menu_pause_row.hpp"
#include "menu_native.hpp"
#include "text_hook.hpp"
#include "wheel_probe.hpp"
#include <windows.h>
#include <MinHook.h>
#include <array>
#include <atomic>
#include <vector>
#include "menu_shared_pause.hpp"
#include "menu_vise_route.hpp"
#include "menu_vise_pause.hpp"

namespace fm::pause_row {
namespace {
struct Wire {
    const char *tab,*section,*label,*help;
    unsigned kind;
    int current,maximum;
    unsigned availability,token,flags; // 0 locked, 1 enabled, 2 hidden
    int minimum,step;
};
struct Event { unsigned kind,row; int value; unsigned token; };
static_assert(sizeof(Wire)==64 && sizeof(Event)==16);
extern "C" {
    bool cr_publish(const Wire*,size_t);
    bool cr_install(uintptr_t,bool,bool);
    void cr_request_settings();
    void cr_cancel_sidebar_return();
    bool cr_settings_input(void*);
    bool cr_uses_dictionary();
    bool cr_active();
    bool cr_shared_ui();
    bool cr_poll(Event*);
    void cr_shutdown();
}
std::atomic<LogFn> report{};
std::array<void*,5> callbacks{};
unsigned count=0;
bool ready=false, shared=false, via_vise=false;
SharedPause companion;
api15::PausePage official;
}
// Native UI commands can arrive after the key was released. Default to
// keyboard ownership in a draft instead of guessing from the held keys.
// Retain a click or controller press briefly for the native release event.
static std::atomic<ULONGLONG> navigation_until{}, submitted_until{};
extern "C" bool cr_pointer_down(){return (GetAsyncKeyState(VK_LBUTTON)&0x8000)!=0;}
void editor_controls(bool active,bool keyboard,bool pad,bool submitted){
    const auto now=GetTickCount64();
    if(!active || keyboard || submitted)navigation_until.store(0);
    else if(pad || cr_pointer_down())navigation_until.store(now+140);
    if(submitted)submitted_until.store(now+160);
}
extern "C" bool cr_editor_navigation(){
    return cr_pointer_down() || GetTickCount64()<navigation_until.load();
}
extern "C" bool cr_editor_released(){
    return GetTickCount64()<submitted_until.load() && !cr_editor_navigation();
}
extern "C" void cr_log(const char* text){
    if(auto fn=report.load())fn("native radio: %s",text);
}
extern "C" bool cr_vise_activate() {
    if(official.activate())return true;
    cr_log("VISE pause page busy; keeping normal Settings");
    return false;
}
extern "C" bool cr_vise_return() {
    if(official.finish())return true;
    cr_log("VISE could not restore radio row focus");
    return false;
}
extern "C" uintptr_t cr_vise_route(const unsigned char* entry) noexcept {
    const auto route=vise_route::resolve(entry);
    if(!route)cr_log("unrecognized pause input handler; keeping the existing provider");
    via_vise=route!=0;
    return route;
}
// Only the prevalidated native Settings callbacks are registered.
// Defer activation until all of them and the sidebar are ready.
extern "C" uintptr_t cr_prepare(uintptr_t target,uintptr_t hook){
    if(count==callbacks.size())return 0;
    void* original=nullptr;
    void* ui=reinterpret_cast<void*>(target);
    if(MH_CreateHook(ui,reinterpret_cast<void*>(hook),&original)!=MH_OK)return 0;
    callbacks[count++]=ui;
    return reinterpret_cast<uintptr_t>(original);
}
bool publish(const menu::NativePane& model){
    if(shared){companion.refresh=true;return true;}
    std::vector<Wire> items;
    items.reserve(model.items().size());
    for(const auto& r:model.items())
        items.push_back({r.tab.c_str(),r.section.c_str(),r.label.c_str(),r.help.c_str(),
                         unsigned(r.kind),r.current,r.maximum,unsigned(r.enabled),r.token,r.flags,r.minimum,r.step});
    if(cr_publish(items.data(),items.size()))return true;
    cr_log("rejected inconsistent Settings model");
    return false;
}
void shutdown(){
    ready=false;
    shared=false;
    via_vise=false;
    official.stop();
    companion.stop();
    radio_menu_dictionary(false);
    cr_shutdown();
    for(unsigned i=0;i<count;++i)MH_QueueDisableHook(callbacks[i]);
    if(count)MH_ApplyQueued();
    while(count)MH_RemoveHook(callbacks[--count]);
    report=nullptr;
}
void install(LogFn log,const menu::Actions& actions,const vise_host_api_v1* host){
    if(ready || shared)return;
    auto game=find_game_base();
    if(!game){log("native radio: game UI unavailable");return;}
    report=log;
    menu::NativePane model;
    model.open(actions);
    if(!publish(model))return;
    auto init=MH_Initialize();
    if(init!=MH_OK && init!=MH_ERROR_ALREADY_INITIALIZED){cr_log("UI initialization failed");return;}
    const bool can_share=radio_menu_dictionary(false);
    const bool use_api=official.supported(host);
    const bool installed=cr_install(reinterpret_cast<uintptr_t>(game),can_share,use_api);
    const bool dictionary=cr_uses_dictionary();
    // Three Settings widgets, plus text if needed and routing only on old hosts.
    bool ok=installed && count==3u+unsigned(!dictionary)+unsigned(!use_api);
    if(!ok && count==0 && cr_shared_ui()){
        shutdown();
        shared=true;
        log("native radio: Settings already in use. Using the pause-only compatibility panel.");
        return;
    }
    for(unsigned i=0;ok && i<count;++i)ok=MH_QueueEnableHook(callbacks[i])==MH_OK;
    if(!ok || MH_ApplyQueued()!=MH_OK){
        const bool use_panel=via_vise || use_api;
        cr_log("game UI check or registration failed; original Settings unchanged");
        shutdown();
        if(use_panel){
            shared=true;
            log("native radio: VISE sharing unavailable; using the pause-only compatibility panel.");
        }
        return;
    }
    if(dictionary){
        radio_menu_dictionary(true);
        log("native radio: preserving runner text lookup; using shared radio dictionary");
    }
    if(use_api){
        if(!official.defer(cr_request_settings,cr_settings_input)){
            shutdown();
            shared=true;
            log("native radio: VISE pause setup failed; using the pause-only compatibility panel.");
            return;
        }
        log("native radio: deferring VISE pause entry until first script tick");
    }
    ready=true;
    if(via_vise)log("native radio: sharing pause commands with VISE (verified UI handler)");
    log("native radio: registered Settings callbacks, %zu rows",model.items().size());
}
bool active(){return shared ? companion.open : ready && cr_active();}
bool service(menu::NativePane& model,const menu::Actions& actions,bool paused,bool focused){
    if(shared)return companion.tick(model,actions,paused && pause_hud_visible(),focused);
    if(!ready)return false;
    // A subsequent fresh pause must start on the game's normal selection.
    static bool was_paused=false;
    if(was_paused && !paused)cr_cancel_sidebar_return();
    was_paused=paused;
    // service() runs on the game's script tick. Legacy hosts have no pending row.
    const auto result=official.register_on_tick();
    if(result==api15::PausePage::Result::failed){
        cr_log("VISE pause registration failed on first tick; using the pause-only compatibility panel.");
        shutdown();
        shared=true;
        return false;
    }
    if(result==api15::PausePage::Result::added)
        cr_log("Custom Radio Settings registered via VISE pause_menu API on first script tick");
    bool refresh=false;
    Event e{};
    while(cr_poll(&e)){
        switch(e.kind){
        case 1: model.open(actions);break;
        case 2: {
            model.close();
            menu::NativePane idle;
            idle.open(actions);
            publish(idle);
            refresh=false;
            continue;
        }
        case 3: case 4:
            if(!model.apply(e.row,e.value,e.token))cr_log("ignored stale or unavailable radio edit");
            break;
        case 5: model.tab(e.row);break;
        case 6: case 7: case 8: case 9:
            model.command(e.kind,e.row,e.token);break;
        }
        refresh=true;
    }
    if(model.update(GetTickCount64()) || refresh)publish(model);
    return model.active() || active();
}
} // namespace fm::pause_row
