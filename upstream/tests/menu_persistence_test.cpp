#include <windows.h>
#include <cstdio>
static HWND fake_fg=nullptr, away=nullptr;
static unsigned stolen=0, forwarded=0;
static HWND close_target=nullptr;
static BOOL WINAPI test_post(HWND h,UINT msg,WPARAM w,LPARAM l){
    if(msg==WM_SYSCOMMAND && (w&0xfff0)==SC_CLOSE){++forwarded;close_target=h;return TRUE;}
    return PostMessageW(h,msg,w,l);
}
#define PostMessageW test_post
static HWND WINAPI test_foreground(){return fake_fg;}
static BOOL WINAPI test_activate(HWND h){if(fake_fg==away) ++stolen; fake_fg=h;return TRUE;}
#define GetForegroundWindow test_foreground
#define SetForegroundWindow test_activate
#include "../src/menu_surface_main.cpp"
#undef PostMessageW
#undef GetForegroundWindow
#undef SetForegroundWindow

// Real windows and the production message loop on an unshown desktop. Mock only
// foreground access and the outgoing close request, so this check never activates a user's application.
static unsigned step=0,errors=0,waits=0;
static HWND original;
static LONG64 before_scroll=0,scroll_time=0,started_for_test=0;
static LONG epoch;
static void check(bool value,const char* why){if(!value){++errors;std::fprintf(stderr,"FAIL: %s\n",why);}}
static bool above(HWND a, HWND b){for(HWND h=GetTopWindow(nullptr);h;h=GetWindow(h,GW_HWNDNEXT)){if(h==a)return true;if(h==b)return false;}return false;}
static void CALLBACK cycle(HWND,UINT,UINT_PTR,DWORD) {
    if(++waits>100){check(false,"timeout");if(channel)InterlockedExchange(&channel->close,1);return;}
    if(!window || !IsWindow(window))return;
    if(step==0){
        if(fake_fg!=window || !IsWindowVisible(window))return;
        SendMessageW(window,WM_ACTIVATEAPP,TRUE,0);original=window;epoch=load(channel->focus_epoch);
        check(GetWindow(window,GW_OWNER)==game,"popup belongs to the game");
        check(!(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST),"not globally topmost");
        fake_fg=away;SendMessageW(window,WM_ACTIVATEAPP,FALSE,0);
        SetWindowPos(away,HWND_TOP,0,0,0,0,SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW);
        ++step;return;
    }
    if(step==1){
        check(original==window && IsWindowVisible(window),"same menu stays visible while another app has focus");
        check(above(away,window)&&above(window,game),"unrelated app can cover menu; menu stays above game");
        check(load(channel->focus_epoch)==epoch+1,"pending input invalidated once");
        SendMessageW(window,WM_KEYDOWN,'W',0);SendMessageW(window,WM_MOUSEWHEEL,MAKEWPARAM(0,120),0);
        check(load(channel->head)==load(channel->tail) && fake_fg==away && !stolen,"no background input or focus theft");
        SendMessageW(window,WM_SYSKEYDOWN,VK_F4,1u<<29);
        check(!forwarded && IsWindow(window),"background Alt+F4 ignored");
        fake_fg=game;++step;return;
    }
    if(step==2 && fake_fg==window){
        SendMessageW(window,WM_ACTIVATEAPP,TRUE,0);
        check(original==window && IsWindowVisible(window) && load(channel->focus_epoch)==epoch+1,"return resumes same instance");
        POINT pt{320,180}; ClientToScreen(window,&pt);
        SendMessageW(window,WM_MOUSEWHEEL,MAKEWPARAM(0,60),MAKELPARAM(pt.x,pt.y));
        check(load(channel->head)==load(channel->tail),"trackpad fractions accumulate");
        SendMessageW(window,WM_MOUSEWHEEL,MAKEWPARAM(0,60),MAKELPARAM(pt.x,pt.y));
        Event e{};
        check(pop(*channel,e) && e.kind==Wheel && e.value==-1 && e.x==50000 && e.y==50000,
            "client-relative wheel direction and coordinates");
        ++step;return;
    }
    if(step==3){
        if(clock_us()/1000-started_for_test<360)return;
        before_scroll=read64(channel->anim_steps);
        check(before_scroll>2,"helper animated without host ticks");
        auto& scene=channel->scene;
        scene.first=1;scene.selected=8;
        InterlockedIncrement(&channel->revision);
        scroll_time=clock_us();
        ++step;return;
    }
    if(step==4){
        if(clock_us()-scroll_time<250000)return;
        const auto frames=read64(channel->anim_steps)-before_scroll;
        check(frames>=2 && load(channel->submit_failures)==0,"smooth scroll from one scene change");
        std::printf("Hidden helper: %lld opening frames, %lld scroll frames from one update.\n",before_scroll,frames);
        SendMessageW(window,WM_SYSKEYDOWN,VK_F4,(1u<<29)|(1u<<30));
        check(!forwarded && IsWindow(window),"held Alt+F4 ignored");
        SendMessageW(window,WM_SYSKEYDOWN,VK_F4,1u<<29);
        check(forwarded==1 && close_target==game && fake_fg==game,"one ordinary close to game on Alt+F4");
        ++step;
    }
}
static HWND make_fixture(const wchar_t* title, int x){
    return CreateWindowExW(0,L"STATIC",title,WS_POPUP,x,0,640,360,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
}
int main(int argc,char** argv){
    if(argc==2 && std::strcmp(argv[1],"--owner")==0){
        HWND h=make_fixture(L"Radio game fixture",0);if(!h)return 2;
        ShowWindow(h,SW_SHOWNOACTIVATE);
        auto timer=SetTimer(nullptr,0,15000,nullptr);
        MSG msg{};while(GetMessageW(&msg,nullptr,0,0)>0){
            if(msg.message==WM_TIMER && msg.wParam==timer)break;
            DispatchMessageW(&msg);
        }
        DestroyWindow(h);return 0;
    }
    auto name=L"RadioMenuFocusTest_"+std::to_wstring(GetCurrentProcessId());
    HDESK desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,GENERIC_ALL,nullptr);
    if(!desktop || !SetThreadDesktop(desktop))return 2; // deliberately never SwitchDesktop
    wchar_t exe[MAX_PATH]{};if(!GetModuleFileNameW(nullptr,exe,MAX_PATH))return 3;
    auto cmd=L"\""+std::wstring(exe)+L"\" --owner";
    STARTUPINFOW si{sizeof(si)};si.lpDesktop=name.data();PROCESS_INFORMATION pi{};
    if(!CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi))return 3;
    HWND owner=nullptr;
    for(int i=0;i<200 && !owner;++i){owner=FindWindowW(L"STATIC",L"Radio game fixture");if(!owner)Sleep(10);}
    away=make_fixture(L"Radio other app fixture",20);if(!owner||!away||owner_pid(owner)!=pi.dwProcessId)return 3;
    fake_fg=owner;
    HANDLE m=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Channel),nullptr);
    auto* c=(Channel*)MapViewOfFile(m,FILE_MAP_ALL_ACCESS,0,0,sizeof(Channel));
    auto e=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!c||!e)return 4;
    c->parent=pi.dwProcessId;c->owner=(uintptr_t)owner;c->revision=1;c->scene.count=1;c->scene.items[0].w=1;c->scene.items[0].color=0xff203040;
    auto args=std::to_wstring((uintptr_t)m)+L" "+std::to_wstring((uintptr_t)e);
    auto timer=SetTimer(nullptr,0,35,cycle);if(!timer)return 5;
    c->scene.total=30;c->scene.first=0;c->scene.selected=7;
    c->scene.items[0].color=0x432b4fff;
    for(int i=0;i<8;++i){
        const auto a=fm::menu::row_area(i);
        int k=c->scene.count++;
        c->scene.layer[k]=(signed char)(i+1);
        c->scene.items[k]={a.x,a.y,a.w,a.h,0xf9f9f9ff};
        c->scene.items[k].text[2]=char(i==7 ? fm::menu::Shape::selected : fm::menu::Shape::rect);
    }
    started_for_test=clock_us()/1000;
    int code=wWinMain(GetModuleHandleW(nullptr),nullptr,args.data(),0);
    KillTimer(nullptr,timer);check(code==0&&step==5,"explicit close and release");
    UnmapViewOfFile(c);DestroyWindow(away);
    PostThreadMessageW(pi.dwThreadId,WM_QUIT,0,0);WaitForSingleObject(pi.hProcess,2000);
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
    if(!errors)std::puts("PASS: persistent cross-process owned menu, external window stacking, input suspension, focus return and Alt+F4 forwarding.");
    return errors?1:0;
}
