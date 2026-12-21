#pragma once
#include "radio_engine.hpp"
#include "menu_native.hpp"

struct vise_host_api_v1;

namespace fm::pause_row {
void install(LogFn log,const menu::Actions&,const vise_host_api_v1*);
void shutdown();
bool active();
void editor_controls(bool active, bool keyboard, bool pad, bool submitted=false);
bool service(menu::NativePane&,const menu::Actions&,bool paused,bool focused);
bool publish(const menu::NativePane&);
}
