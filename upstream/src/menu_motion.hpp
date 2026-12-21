#pragma once
#include "menu_surface.hpp"
#include "menu_ui.hpp"
#include "menu_theme.hpp"
#include <algorithm>
#include <cmath>

namespace fm::surface {
// Time is local to the popup. Never integrate a fixed step: a slow host tick or
// late frame must not stretch the animation, snap back or lose a repeated key.
struct Track {
    float from=0,to=0;
    ULONGLONG start=0;
    unsigned duration=0;
    float value(ULONGLONG now) const {
        if(!duration || now>=start+duration)return to;
        if(now<=start)return from;
        return from+(to-from)*menu::quad_out(float(now-start)/duration);
    }
    void snap(float v){from=to=v;duration=0;}
    void aim(float v,ULONGLONG now,unsigned ms){
        if(v==to)return;
        from=value(now);to=v;start=now;duration=ms;
    }
    bool moving(ULONGLONG now) const {return duration && now<start+duration;}
};
struct ListMotion {
    Track first,focus;
    ULONGLONG opened=0,arrived=0;
    unsigned generation=0;
    bool started=false,stagger=false,highlight=false;
    int selected=-1;
    static constexpr unsigned enter_ms=175, travel_ms=135, focus_ms=96;
    static float focus_y(const Scene& s){
        return menu::row_area(s.selected-s.first,s.section!=0).y;
    }
    void accept(const Scene& s,ULONGLONG now){
        const bool changed=!started || generation!=s.generation;
        if(!started){opened=now;started=true;}
        generation=s.generation;
        if(changed){
            arrived=now;stagger=true;
            first.snap(float(s.first));
        } else {
            if(s.selected!=selected || first.to!=s.first)stagger=false;
            if(std::abs(float(s.first)-first.to)>=menu::page_size) first.snap(float(s.first));
            else first.aim(float(s.first),now,travel_ms);
        }
        const float target=focus_y(s);
        if(changed || !highlight || s.selected<0 || std::abs(target-focus.to)>menu::row_h*2.2f)
            focus.snap(target);
        else focus.aim(target,now,focus_ms);
        selected=s.selected;highlight=s.selected>=0;
    }
    float row_age(int slot,ULONGLONG now) const {
        if(!stagger)return 1.f;
        const auto begin=arrived+menu::row_delay*(slot+1);
        return now<=begin ? 0.f : std::min(1.f,float(now-begin)/menu::row_duration);
    }
    float opacity(ULONGLONG now) const {
        const float t=now<=opened ? 0.f : std::min(1.f,float(now-opened)/enter_ms);
        return menu::quad_out(t);
    }
    bool moving(ULONGLONG now) const {
        return first.moving(now) || focus.moving(now) || now<opened+enter_ms ||
            (stagger && now<arrived+menu::row_delay*menu::page_size+menu::row_duration);
    }
};
} // namespace fm::surface
