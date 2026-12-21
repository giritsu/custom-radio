// radio_objects.hpp  --  radios in the world (portable speakers, stereos) that the player can use.
//
// These are game objects, not the static ambient emitters. Their handles change every session, but the
// game's script calls AUDIO::_PUSH_ENTITY_RADIO_OVERRIDE(entity, out*) as soon as one is loaded or used,
// so a hook on that native learns each radio object. Whether it is on and which station it plays comes
// from _GET_ENTITY_RADIO_IS_ON / _GET_ENTITY_RADIO_STATION like for a car.
#pragma once

#include "radio_engine.hpp"

#include <cstdint>
#include <vector>

namespace fm {

struct RadioObject {
    uint64_t lo = 0, hi = 0;   // the entity's 16-byte handle
};

bool radio_objects_install(LogFn log);
void radio_objects_uninstall();
// Radio objects seen so far this session (newest last).
std::vector<RadioObject> radio_objects_list();
// Forget one (it no longer exists).
void radio_objects_forget(const RadioObject& o);

} // namespace fm
