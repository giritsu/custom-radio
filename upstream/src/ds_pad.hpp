#pragma once
// PlayStation controllers (DualSense, DualSense Edge, DualShock 4) read directly over USB or Bluetooth,
// so the plugin's controller buttons work without DSX / DS4Windows (the game reads the pad itself too).
// Buttons come back in XInput's bit layout (Cross = A, Circle = B, Square = X, Triangle = Y,
// L1/R1 = LB/RB, Create = BACK, Options = START, L3/R3 = LS/RS, D-pad = DPAD_*).
#include <cstdint>

namespace fm {

using LogFn = void (*)(const char* fmt, ...);

// Starts the background reader (once). It finds a controller, reconnects when it comes back, and never
// writes to it.
void ds_pad_start(LogFn log);
void ds_pad_stop();
// The latest state; false if no PlayStation controller sent a report in the last second.
bool ds_pad_state(uint16_t* buttons, uint8_t* lt, uint8_t* rt);

} // namespace fm
