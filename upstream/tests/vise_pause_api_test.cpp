// Link the radio adapter to VISE's real offline plugin host. Only the game's
// widget backend is simulated. No UI, game executable or files are required.
#include <vise/offline_core.hpp>
#include <vise.hpp>
#include "../src/menu_vise_pause.hpp"
#include <cstdio>
#include <string_view>

using vise::offline::Core;
using fm::pause_row::api15::PausePage;
#define REQUIRE(x) do { if(!(x)){std::fprintf(stderr,"Failed at %d: %s\n",__LINE__,#x);return 1;} } while(0)

namespace {
const vise_host_api_v1* api{};
PausePage page;
PausePage::Result result=PausePage::Result::idle;
void VISE_CALL tick(void*,double){result=page.register_on_tick();}
int add_count{},remove_count{},requests{},routed{},restored{};
bool busy{},fail_restore{};
uint32_t active{};
int edit{},back{};

void request(){++requests;}
bool input(void* event){++routed;return event==&edit;}
vise_status_t VISE_CALL init(const vise_host_api_v1* h,vise_plugin_info_v1* info){
    api=h;
    return vise::fill_info(info,"radio-test","1","test");
}
vise_status_t add(void*,std::string_view label,uint32_t* id) noexcept{
    if(label!="Custom Radio Settings")return VISE_ERR_INVALID_ARG;
    *id=100+add_count++;
    return VISE_OK;
}
vise_status_t remove(void*,uint32_t id) noexcept{
    if(id!=100u)return VISE_ERR_NOT_FOUND;
    ++remove_count;
    return VISE_OK;
}
vise_status_t set(void*,uint32_t id,bool open,bool focus) noexcept{
    if(busy && open)return VISE_ERR_ALREADY_REGISTERED;
    if(focus && fail_restore)return VISE_ERR_UNAVAILABLE;
    active=open ? id : 0;
    if(focus)restored=id;
    return VISE_OK;
}
}

int main(){
    const Core::PauseMenuBackend backend{nullptr,add,remove,set};
    Core core;
    Core::Plugin plugin(core);
    REQUIRE(plugin.start(init)==VISE_OK);
    REQUIRE(!page.supported(nullptr) && !page.supported(api));
    core.set_pause_menu_backend(&backend);
    auto bad=*api;
    bad.size=88;
    REQUIRE(!page.supported(&bad));
    bad=*api;bad.abi_minor=4;
    REQUIRE(!page.supported(&bad));
    bad=*api;bad.return_to_pause_entry=nullptr;
    REQUIRE(!page.supported(&bad));
    bad=*api;bad.query_capability=nullptr;
    REQUIRE(!page.supported(&bad));
    REQUIRE(page.supported(api) && page.defer(request,input));
    REQUIRE(!page.defer(request,input));
    page.stop(); // shutdown before the first tick cancels the queued entry
    REQUIRE(page.register_on_tick()==PausePage::Result::idle && remove_count==0);
    REQUIRE(page.supported(api) && page.defer(request,input));
    std::printf("Before first tick: %zu row(s)\n",core.pause_entry_count());
    REQUIRE(core.pause_entry_count()==0u && add_count==0);
    vise_handle_t tick_handle{};
    REQUIRE(api->register_tick(api->ctx,tick,nullptr,&tick_handle)==VISE_OK);
    REQUIRE(core.dispatch(0.016)==VISE_OK && result==PausePage::Result::added);
    REQUIRE(core.dispatch(0.016)==VISE_OK && result==PausePage::Result::idle);
    REQUIRE(!page.defer(request,input) && add_count==1 && core.pause_entry_count()==1u);
    std::puts("PASS first tick adds exactly one row; early shutdown cancels it");
    std::puts("PASS API capability, version, size and optional slots; one radio row");

    vise_pause_command_v1 cmd{sizeof(cmd),VISE_PAUSE_CMD_UNKNOWN,0,nullptr,&edit};
    REQUIRE(!core.dispatch_pause_select_row(99u) && !requests);
    REQUIRE(!core.dispatch_pause_select_row(100u) && requests==1); // launch Settings once
    REQUIRE(!core.dispatch_pause_command(cmd) && !routed && !active);
    busy=true;
    REQUIRE(!page.activate() && !active); // no other page stolen
    busy=false;
    REQUIRE(!core.dispatch_pause_select_row(100u) && requests==2);
    REQUIRE(page.activate() && active==100u);
    REQUIRE(core.dispatch_pause_command(cmd) && routed==1);
    cmd.event=nullptr;
    REQUIRE(!core.dispatch_pause_command(cmd) && routed==1);
    cmd.event=&back;
    REQUIRE(!core.dispatch_pause_command(cmd) && routed==2); // let stock exit run
    REQUIRE(page.finish() && restored==100 && !active);
    REQUIRE(!core.dispatch_pause_command(cmd) && routed==2);
    std::puts("PASS launch pass-through, ownership, edits, root Back and same-row focus");

    REQUIRE(!core.dispatch_pause_select_row(100u) && requests==3);
    REQUIRE(page.activate());
    fail_restore=true;
    REQUIRE(!page.finish() && !active);
    REQUIRE(!core.dispatch_pause_command(cmd) && routed==2);
    REQUIRE(page.activate());
    core.notify_pause_menu_rebuilt();
    REQUIRE(!core.dispatch_pause_command(cmd) && routed==2);
    fail_restore=false;
    REQUIRE(!core.dispatch_pause_select_row(100u) && requests==4);
    REQUIRE(page.activate());
    cmd.event=&edit;
    REQUIRE(core.dispatch_pause_command(cmd) && routed==3);
    page.stop();
    page.stop();
    REQUIRE(!active && remove_count==1 && !core.pause_entry_count());
    REQUIRE(!core.dispatch_pause_select_row(100u) && requests==4);
    // A backend refusal must not cause an attempt on every tick.
    REQUIRE(page.supported(api) && page.defer(request,input));
    core.set_pause_menu_backend(nullptr);
    REQUIRE(core.dispatch(0.016)==VISE_OK && result==PausePage::Result::failed);
    REQUIRE(core.dispatch(0.016)==VISE_OK && result==PausePage::Result::idle);
    page.stop();
    REQUIRE(api->unregister_tick(api->ctx,tick_handle)==VISE_OK);
    plugin.stop();
    std::puts("PASS failed registration is not retried");
    std::puts("PASS failed focus releases page; rebuild, unregister and shutdown clean");
}
