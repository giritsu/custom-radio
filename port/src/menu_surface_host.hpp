#pragma once
#include "menu_surface.hpp"
#include "menu_draw.hpp"
#include "menu_gdi.hpp"
#include <cstring>
#include <vector>
namespace fm::surface {
struct Host {
    HANDLE process=nullptr, scene_ready=nullptr;
    LONG64 last_tick=0, intervals=0, interval_us=0, longest_us=0;
    struct Samples {
        LONG64 count=0,total=0,peak=0;
        void add(LONG64 us){if(us>=0){++count;total+=us;peak=std::max(peak,us);}}
        double mean_ms() const { return count ? total/(1000.0*count) : 0; }
    } callback_time,input_wait;
    void observe_tick() {
        const auto now=clock_us();
        if(last_tick){
            const auto delta=now-last_tick;
            ++intervals;
            interval_us+=delta;
            longest_us=std::max(longest_us,delta);
        }
        last_tick=now;
    }
    DWORD pid=0;
    Channel* c=nullptr;
    bool running() const {return process && WaitForSingleObject(process,0)==WAIT_TIMEOUT;}
    bool foreground() const {DWORD fg=0;GetWindowThreadProcessId(GetForegroundWindow(),&fg);return pid && fg==pid;}
    void close(int key=0){
        if(c && InterlockedCompareExchange(&c->close,1+key,0)==0 && scene_ready)SetEvent(scene_ready);
    }
    void reset(){
        if(c)UnmapViewOfFile(c); if(process)CloseHandle(process);
        if(scene_ready)CloseHandle(scene_ready);
        process=scene_ready=nullptr;c=nullptr;pid=0;
        last_tick=intervals=interval_us=longest_us=0; callback_time={}; input_wait={};
    }
    struct TextMetrics {
        menu::StockFaces faces{menu::stock_local_theme(true)};
        HDC dc=CreateCompatibleDC(nullptr);
        std::unique_ptr<menu::StockFonts> fonts;
        int w=0,h=0;
        ~TextMetrics(){ if(dc) DeleteDC(dc); }
        void size(HWND owner){
            RECT rc{};if (!owner || !GetClientRect(owner,&rc) || rc.right<=0 || rc.bottom<=0) {
                if(fonts) return;
                rc.right=1280;rc.bottom=720;
            }
            if (!fonts || rc.right!=w || rc.bottom!=h) {
                w=rc.right;h=rc.bottom;fonts=std::make_unique<menu::StockFonts>(w,h,&faces);
            }
        }
    };
    void publish(menu::View v,unsigned long long now=0){
        if(!c || !v.visible)return;
        v.system_cursor=true;
        static TextMetrics metrics;
        metrics.size((HWND)(uintptr_t)c->owner);
        Scene next{};
        next.generation=v.generation;
        next.first=v.first;next.total=v.total;
        next.selected=v.footer==menu::Footer::rows && v.total ? v.selected : -1;
        next.section=(v.services_sections || v.volume_sections) && !v.first;
        next.panel_exit=v.exit_scene ? 0 : v.exit_at;
        int layer=0;
        // Serialize the final layout, never the intermediate frame. In particular
        // don't invalidate the full-size background on each step of a fade.
        menu::paint(v,[&](float x,float y,float w,float h,unsigned color,menu::Shape kind){
            if(next.count<draw_capacity) {
                next.layer[next.count]=(signed char)layer;
                auto &d=next.items[next.count++];
                d={x,y,w,h,color};
                d.text[2]=(char)kind; // Shape tag in the draw record.
            }
        },[&](float x,float y,const std::string& text,unsigned color,menu::Face face){
            if(next.count>=draw_capacity)return;
            next.layer[next.count]=(signed char)layer;
            auto& d=next.items[next.count++]; d.x=x;d.y=y;d.color=color; d.h=(float)face;
            memcpy(d.text,text.data(),std::min(text.size(),sizeof(d.text)-1));
        },menu::Motion{},[&](menu::Area a,unsigned color,ULONGLONG at,float dx) {
            if (next.count>=draw_capacity) return;
            next.layer[next.count]=(signed char)layer;
            auto &d=next.items[next.count]; d={a.x,a.y,a.w,a.h,color}; d.text[2]=(char)menu::Shape::switch_part;
            if (now && now>=at+150) d.x+=dx;
            else if (next.glides<16) next.thumb[next.glides++]={next.count,dx,at};
            ++next.count;
        },[&](const std::string &s){return metrics.fonts->detail_fit(metrics.dc,metrics.w,s);},
          [&](int id){layer=id;});
        next.fade_at=v.exit_scene ? v.exit_at : 0;
        if(v.exit_scene)set_scene_opacity(next,(BYTE)menu::stock_motion(now,0,0,v.exit_at).exit_alpha);
        if(InterlockedCompareExchange(&c->guard,1,0)==0){
            const bool changed=memcmp(&next,&c->scene,sizeof(next))!=0;
            if(changed){
                c->scene=next;
                c->published_us=clock_us();
                InterlockedIncrement(&c->revision);
            }
            InterlockedExchange(&c->guard,0);
            if(changed && scene_ready)SetEvent(scene_ready);
        }
    }
    bool start(const std::wstring& file,HWND owner,const menu::View& view){
        if(process || !owner || owner!=GetForegroundWindow())return false;
        DWORD parent=0;GetWindowThreadProcessId(owner,&parent);
        if(parent!=GetCurrentProcessId())return false;
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        HANDLE map=CreateFileMappingW(INVALID_HANDLE_VALUE,&sa,PAGE_READWRITE,0,sizeof(Channel),nullptr);
        if(!map)return false;
        c=(Channel*)MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(Channel));
        if(!c){CloseHandle(map);return false;}
        scene_ready=CreateEventW(&sa,FALSE,FALSE,nullptr);
        if(!scene_ready){CloseHandle(map);reset();return false;}
        c->owner=(uintptr_t)owner;c->parent=parent;c->pointer=-1;publish(view,GetTickCount64());
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);SIZE_T bytes=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
        std::vector<unsigned char> buffer(bytes);si.lpAttributeList=(LPPROC_THREAD_ATTRIBUTE_LIST)buffer.data();
        PROCESS_INFORMATION pi{};BOOL ok=FALSE;
        if(InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&bytes)){
            HANDLE inherited[]={map,scene_ready};
            if(UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,inherited,sizeof(inherited),nullptr,nullptr)){
                std::wstring cmd=L"\""+file+L"\" "+std::to_wstring((uintptr_t)map)+L" "+std::to_wstring((uintptr_t)scene_ready);
                ok=CreateProcessW(file.c_str(),cmd.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,&si.StartupInfo,&pi);
            }
            DeleteProcThreadAttributeList(si.lpAttributeList);
        }
        CloseHandle(map);
        if(!ok){reset();return false;}
        CloseHandle(pi.hThread);process=pi.hProcess;pid=pi.dwProcessId;
        AllowSetForegroundWindow(pid);
        return true;
    }
};
}
