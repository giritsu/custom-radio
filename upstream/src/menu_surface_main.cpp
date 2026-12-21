// Keyboard/mouse foreground for LarpCity. Its gameinput::host::focused() compares
// process IDs, so an in-process popup would still forward keys to the title.
#include "menu_surface.hpp"
#include "menu_motion.hpp"
#include "menu_gdi.hpp"
#include <windowsx.h>
#include <algorithm>
#include <cwchar>
#include <vector>
using namespace fm::surface;
static Channel* channel;
static HWND game, window;
static bool activated=false, suspended=false, awaiting_fresh_key=false;
static ULONGLONG last_focus_request=0;
static int revision=-1, downButton=0, wheelRemainder=0;
static int exit_status=0;
static RECT bounds{};
static ULONGLONG started;
static DWORD owner_pid(HWND w) { DWORD p=0; GetWindowThreadProcessId(w,&p); return p; }
static bool alive() { return IsWindow(game) && owner_pid(game)==channel->parent; }
static RECT game_rect() {
    RECT r{}; POINT pt{};
    if (alive() && !IsIconic(game) && GetClientRect(game,&r) && ClientToScreen(game,&pt) && r.right>0 && r.bottom>0) {
        OffsetRect(&r,pt.x,pt.y); return r;
    }
    return bounds; // exclusive fullscreen may minimize the title while the menu is foreground
}
static bool drain_visual=false;
static unsigned painted_generation=0;
static int painted_first=-1;
static float painted_dy=0;
static void redraw() {
    RECT r=game_rect(); const int w=r.right-r.left,h=r.bottom-r.top;
    if(w<=0 || h<=0) return;
    static bool animate=false;
    static Scene target{},departing{};
    static ListMotion motion;
    const bool changed=revision!=load(channel->revision);
    if(!animate && !changed && EqualRect(&r,&bounds)) return;
    int version=revision;
    LONG64 published=0;
    if(changed){
        Scene incoming{};
        if(InterlockedCompareExchange(&channel->guard,1,0)!=0)return;
        incoming=channel->scene;
        version=load(channel->revision);
        published=channel->published_us;
        InterlockedExchange(&channel->guard,0);
        if(incoming.count<1 || incoming.count>draw_capacity)return;
        if(incoming.generation!=target.generation)departing.count=0;
        else if(incoming.first!=target.first)departing=target;
        target=incoming;
    }
    static const auto theme=fm::menu::stock_local_theme(false);
    static const fm::menu::StockArtwork art(theme);
    static const fm::menu::StockFaces faces(theme);
    static fm::menu::MenuRaster raster;
    const auto paint_start=clock_us();
    if(!raster.begin(w,h,target.items[0].color,&art,&faces))return;
    // Start the opening transition after first-use decoding, not at process launch.
    const auto time=ULONGLONG(clock_us()/1000);
    if(changed)motion.accept(target,time);
    Scene s=target;
    const auto now=GetTickCount64();
    const auto until=animate_scene(s,now);
    using namespace fm::menu;
    if(s.fade_at)set_scene_opacity(s,(BYTE)stock_motion(now,0,0,s.fade_at).exit_alpha);
    const float strength=s.panel_exit && now>s.panel_exit
        ? 1.f-std::min(1.f,float(now-s.panel_exit)/tab_exit_ms) : 1.f;
    auto dc=raster.frame.dc;
    const auto current=motion.first.value(time);
    const float focus=motion.focus.value(time);
    const bool scrolling=motion.first.moving(time);
    auto draw=[&](Draw a,float dy,float alpha) {
        if(alpha<=0)return;
        a.y+=dy;
        if(alpha<1.f){
            const auto rgb=mix_rgb(stock_gradient(a.x,a.y),a.color,alpha);
            a.color=(rgb&0xffffff00u)|unsigned((a.color&255)*alpha+.5f);
        }
        if(a.w>0){
            const auto raw=(unsigned char)a.text[2];
            auto kind=raw<=(unsigned)Shape::switch_part ? Shape(raw) : Shape::rect;
            auto p=viewport_shape({a.x,a.y,a.w,a.h},kind,float(w),float(h));
            RECT box{int(p.x*w),int(p.y*h),int((p.x+p.w)*w+.5f),int((p.y+p.h)*h+.5f)};
            gdi_stock_shape(dc,box,a.color,kind);
        }else{
            const auto face=a.h>=0 && a.h<=(float)Face::choice_label ? Face((unsigned char)a.h) : Face::automatic;
            raster.fonts->draw(dc,a.x,a.y,w,h,a.text,(int)strnlen(a.text,sizeof a.text),a.color,face);
        }
    };
    // A fixed viewport clips entering and outgoing rows without cutting off
    // the title, scrollbar or contextual details. Retain the departing edge.
    int saved=0;
    if(scrolling){
        saved=SaveDC(dc);
        if(saved)IntersectClipRect(dc,0,int(row_y*h),int((list_x+list_w)*w+.5f),
            int((row_y+row_h*page_size+(s.section ? section_h : 0.f))*h+.5f));
    }
    // Paint the highlight before the letters so it can slide between rows.
    for(int i=1;i<s.count;++i){
        const auto& a=s.items[i];
        if(s.layer[i]>0 && a.w>0 && a.text[2]==char(Shape::selected)){
            const float age=motion.row_age(s.layer[i]-1,time);
            draw(a,focus-a.y+row_offset(age),strength*quad_out(age));
            break;
        }
    }
    auto rows=[&](const Scene& src,bool old){
        for(int i=1;i<src.count;++i){
            const int slot=src.layer[i]-1;
            if(slot<0 || slot>=page_size)continue;
            const int index=src.first+slot;
            if(old && index>=s.first && index<s.first+page_size)continue;
            auto a=src.items[i];
            if(a.w>0 && a.text[2]==char(Shape::selected))continue;
            const float age=motion.row_age(slot,time);
            if(age<=0)continue;
            const float dy=(src.first-current)*row_h+row_offset(age);
            if((old || scrolling || motion.focus.moving(time)) && !a.w &&
               (a.color==focus_ink || a.color==body)){
                const float center=row_area(slot,src.section!=0).y+dy;
                a.color=motion.highlight && std::abs(center-focus)<row_h*.5f ? focus_ink : body;
            }
            draw(a,dy,strength*quad_out(age));
        }
    };
    if(scrolling && departing.count)rows(departing,true);
    rows(s,false);
    if(saved)RestoreDC(dc,saved);
    for(int i=1;i<s.count;++i){
        const auto layer=s.layer[i];
        if(layer>0)continue;
        const float dy=layer==-2 && s.total>0 ? (current-s.first)*list_scrollbar.h/s.total : 0;
        const float alpha=layer==-3 ? quad_out(motion.row_age(0,time)) : 1.f;
        draw(s.items[i],dy,layer ? alpha*strength : 1.f);
    }
    GdiFlush();
    POINT dst{r.left,r.top},src{};
    SIZE size{w,h};
    // The backdrop is opaque; only the entire window fades. Windows can apply
    // that constant opacity directly instead of scanning every pixel for alpha.
    BLENDFUNCTION blend{AC_SRC_OVER,0,BYTE(drain_visual ? 0 : scene_opacity(s)*motion.opacity(time)+.5f),0};
    if(UpdateLayeredWindow(window,nullptr,&dst,&size,dc,&src,0,&blend,ULW_ALPHA)){
        if(revision>=0 && revision!=version && published){
            const auto paint_us=clock_us()-paint_start;
            const auto queue_delay=std::max<LONG64>(0,paint_start-published);
            InterlockedAdd64(&channel->queue_us,queue_delay);
            InterlockedAdd64(&channel->draw_us,paint_us);
            max64(channel->queue_max_us,queue_delay);
            max64(channel->draw_max_us,paint_us);
            InterlockedIncrement64(&channel->presented);
        }
        static LONG64 previous=0;
        const auto submitted=clock_us();
        if(animate && previous && !suspended){
            const auto elapsed=submitted-previous;
            InterlockedIncrement64(&channel->anim_steps);
            InterlockedAdd64(&channel->anim_time,elapsed);
            max64(channel->anim_max,elapsed);
        }
        previous=submitted;
        painted_generation=s.generation;
        painted_first=s.first;
        painted_dy=(s.first-current)*row_h;
        bounds=r;revision=version;
        animate=now<until || motion.moving(time) || (s.panel_exit && now<s.panel_exit+tab_exit_ms);
    }else InterlockedIncrement(&channel->submit_failures);
}
static void quit(bool restore) {
    if(restore && GetForegroundWindow()==window && alive())SetForegroundWindow(game); // never pull focus back from Explorer or another app
    if(IsWindow(window))DestroyWindow(window);
}
static void suspend_menu(HWND h) {
    if (!suspended) {
        suspended=true;
        InterlockedIncrement(&channel->focus_epoch);
        InterlockedExchange(&channel->pointer,-1);
        downButton=wheelRemainder=0;
        if (GetCapture()==h) ReleaseCapture();
        awaiting_fresh_key=true;
        last_focus_request=0;
    }
    // Suspend input only. Windows stacks the owned popup with the game.
}
static void post(Event e) {
    if(GetForegroundWindow()!=window || load(channel->close))return;
    using namespace fm::menu;
    if((e.kind==Wheel || e.kind==PointerDown || e.kind==PointerUp) &&
       e.x>=list_x*100000 && e.x<(list_x+list_w)*100000 &&
       e.y>=row_y*100000 && e.y<(row_y+page_size*row_h+section_h)*100000){
        // Associate clicks with the rendered row, not a new row which might
        // occupy that same screen position before the next script tick.
        e.list_generation=painted_generation;e.list_first=painted_first;
        e.moving=std::abs(painted_dy)>.0001f;
        if(e.moving)e.y-=int(std::lround(painted_dy*100000));
    }
    send(*channel,e);
}
static void pointer_event(HWND h, LPARAM l, Kind kind) {
    RECT r{}; if(!GetClientRect(h,&r) || r.right<=0 || r.bottom<=0)return;
    InterlockedExchange(&channel->pointer,std::clamp(MulDiv(GET_X_LPARAM(l),10000,r.right),0,10000) |
        (std::clamp(MulDiv(GET_Y_LPARAM(l),10000,r.bottom),0,10000)<<16));
    post({kind,0,MulDiv(GET_X_LPARAM(l),100000,r.right),MulDiv(GET_Y_LPARAM(l),100000,r.bottom)});
}
static LRESULT CALLBACK procedure(HWND h,UINT m,WPARAM w,LPARAM l) {
    switch(m) {
    case WM_MOUSEACTIVATE: return MA_ACTIVATE;
    case WM_ACTIVATEAPP:
        if(w){activated=true;suspended=false;}
        else if(activated) suspend_menu(h); // keep page/draft; never activate a window while another app owns focus
        break;
    case WM_SYSKEYDOWN:
        // Alt+F4 targets the application, not this owned popup. Forward only
        // a real first press; regular Back/WM_CLOSE must never close the game.
        if(w==VK_F4 && (l&(1u<<29))){
            if(!(l&(1u<<30)) && GetForegroundWindow()==h && alive() &&
               // LarpCity's lifecycle handler consumes the system command,
               // not the later WM_CLOSE generated by DefWindowProc.
               PostMessageW(game,WM_SYSCOMMAND,SC_CLOSE,0))quit(true);
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if(GetForegroundWindow()!=h)return 0;
        if(awaiting_fresh_key && (l&(1u<<30)))return 0; // key held while switching apps
        awaiting_fresh_key=false;
        post({Key,int(w),0,0,(GetKeyState(VK_CONTROL)&0x8000)!=0,(l&(1u<<30))!=0,
            (GetKeyState(VK_SHIFT)&0x8000)!=0});return 0;
    case WM_CHAR: if(!awaiting_fresh_key && w>=32 && w!=127)post({Character,int(w)});return 0;
    case WM_MOUSEMOVE:{
        RECT r{};GetClientRect(h,&r);const int x=GET_X_LPARAM(l),y=GET_Y_LPARAM(l);
        if(r.right>0 && r.bottom>0 && GetForegroundWindow()==h && (downButton || PtInRect(&r,POINT{x,y})))
            InterlockedExchange(&channel->pointer,std::clamp(MulDiv(x,10000,r.right),0,10000) |
                (std::clamp(MulDiv(y,10000,r.bottom),0,10000)<<16));
        return 0;}
    case WM_LBUTTONDOWN: if(GetForegroundWindow()!=h)return 0;SetCapture(h);downButton=1;pointer_event(h,l,PointerDown);return 0;
    case WM_LBUTTONUP:
        if(downButton){ downButton=0;pointer_event(h,l,PointerUp);ReleaseCapture();
        }return 0;
    case WM_CAPTURECHANGED:if(downButton){downButton=0;post({CancelDrag});}return 0;
    case WM_RBUTTONUP:post({Back});return 0;
    case WM_MOUSEWHEEL:
        if(GetForegroundWindow()!=h)return 0;
        wheelRemainder+=GET_WHEEL_DELTA_WPARAM(w);
        if(int lines=wheelRemainder/WHEEL_DELTA) {
            wheelRemainder%=WHEEL_DELTA;
            POINT pt{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
            RECT rc{};
            if(!ScreenToClient(h,&pt) || !GetClientRect(h,&rc) || !PtInRect(&rc,pt))return 0;
            post({Wheel,-lines,MulDiv(pt.x,100000,rc.right),MulDiv(pt.y,100000,rc.bottom)});
        }
        return 0;
    case WM_TIMER:
        if(!alive()){quit(false);return 0;}
        if(load(channel->close) || load(channel->overflow)){
            // Only drain the dismissal key; a held movement key must not trap the menu.
            int k=load(channel->close)-1;
            bool held=k>0 && k<256 && GetForegroundWindow()==h && (GetAsyncKeyState(k)&0x8000);
            if(!held)quit(true);
            else if(!drain_visual){
                // The visual fade is finished even if the dismissal key is still down.
                drain_visual=true;revision=-1;redraw();
            }
            return 0;
        }
        switch(menu_focus(GetForegroundWindow(),game,h)){
        case MenuFocus::elsewhere:
            suspend_menu(h);
            if(activated && IsWindowVisible(h) && !IsIconic(game))redraw();
            return 0;
        case MenuFocus::owner_returned: {
            // The parent grants the helper foreground permission on returning to
            // the game. The exact HWND check also excludes Explorer and Win/Start.
            const auto now=GetTickCount64();
            if(!activated && !suspended && now-started>1500){exit_status=3;quit(false);return 0;}
            if(!last_focus_request || now-last_focus_request>=120) {
                last_focus_request=now;
                if(!IsWindowVisible(h)) ShowWindow(h,SW_SHOWNOACTIVATE);
                if(GetForegroundWindow()==game) SetForegroundWindow(h);
            }
            return 0;
        }
        case MenuFocus::active:
            suspended=false;redraw();return 0;
        }
        return 0;
    case WM_CLOSE: quit(GetForegroundWindow()==h);return 0;
    case WM_DESTROY:PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(h,m,w,l);
}
int WINAPI wWinMain(HINSTANCE app,HINSTANCE,LPWSTR arg,int) {
    wchar_t *end=nullptr; const auto value=wcstoull(arg,&end,10);
    if(!value || *end!=L' ') return 2;
    const auto event_value=wcstoull(end,&end,10);
    if(!event_value || *end) return 2;
    HANDLE map=(HANDLE)(uintptr_t)value,scene_ready=(HANDLE)(uintptr_t)event_value;
    channel=(Channel*)MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(Channel));CloseHandle(map);
    if(!channel)return 2;
    game=(HWND)(uintptr_t)channel->owner;
    if(!alive())return 3;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bounds=game_rect();if(IsRectEmpty(&bounds))return 3;
    WNDCLASSW wc{};wc.hInstance=app;wc.lpfnWndProc=procedure;wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    wc.lpszClassName=L"GTA6CR_KeyboardMenu";if(!RegisterClassW(&wc))return 4;
    window=CreateWindowExW(WS_EX_LAYERED|WS_EX_TOOLWINDOW,wc.lpszClassName,L"Custom Radio Settings",WS_POPUP,
        bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,game,nullptr,app,nullptr);
    if(!window)return 4;
    redraw();if(revision<0){DestroyWindow(window);return 4;}
    started=GetTickCount64();
    // Owned, not globally topmost: stay over the game, not over the browser.
    SendMessageW(window,WM_TIMER,1,0); // show only if the owner is still foreground
    // WM_TIMER is a low-priority message and can round 16 ms up to two default
    // timer ticks. Wait on a process-local high-resolution timer and UI messages.
    auto timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_MODIFY_STATE|SYNCHRONIZE);
    LARGE_INTEGER first{};first.QuadPart=-160000; // 16 ms, in 100 ns units
    if(timer && !SetWaitableTimer(timer,&first,16,nullptr,nullptr,FALSE)){CloseHandle(timer);timer=nullptr;}
    MSG msg{};
    if(!timer)SetTimer(window,1,16,nullptr);
    HANDLE wakes[]={scene_ready,timer};
    bool done=false;
    while(!done){
        const auto status=MsgWaitForMultipleObjectsEx(timer ? 2 : 1,wakes,INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        if(status==WAIT_FAILED){quit(true);break;}
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){
            if(msg.message==WM_QUIT){done=true;break;}
            TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        // Producer notifies us as soon as a distinct scene is ready; the timer
        // still checks resize, parent liveness and release when nothing changes.
        if(!done && (status==WAIT_OBJECT_0 || (timer && (status==WAIT_OBJECT_0+1 ||
             WaitForSingleObject(timer,0)==WAIT_OBJECT_0)) ||
             WaitForSingleObject(scene_ready,0)==WAIT_OBJECT_0))
            SendMessageW(window,WM_TIMER,1,0);
    }
    if(timer)CloseHandle(timer);
    CloseHandle(scene_ready);
    // No event is forwarded to the title; Windows restores normal input ownership on focus return.
    UnmapViewOfFile(channel);return exit_status;
}
