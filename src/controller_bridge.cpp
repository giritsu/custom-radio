#include "controller.h"
#include "spotify_radio.h"
#include "full_runtime.hpp"
#include "platform/audio_sink.hpp"
#include <chrono>
#include <cstring>
#include <new>
#include <utility>

namespace {
struct Adapter {
    void* controller = radio_controller_create();
    void* runtime = nullptr;
    fm::native::MenuHeader menu{};
    sr_info info{};
};
}
extern "C" uint64_t spotify_radio_now()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
extern "C" void* radio_adapter_create(
    const char* data, const sr_output* output, const fm::platform::AudioOps* audio,
    const NativeBlock* native, char* error, uint32_t error_size, uint32_t wheel_room)
{
    auto* adapter = new(std::nothrow) Adapter{};
    if (!adapter) return nullptr;
    adapter->runtime = fm::native::full_runtime_create(data, output, audio, native, error, error_size,
                                                      wheel_room);
    if (adapter->runtime) fm::native::full_runtime_set_controller(adapter->runtime, adapter->controller);
    if (!adapter->runtime) {
        radio_controller_destroy(adapter->controller);
        delete adapter;
        return nullptr;
    }
    return adapter;
}
extern "C" void radio_adapter_tick(void* pointer, const NativeBlock* native, RadioSource* source)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (!adapter || !adapter->controller || !adapter->runtime) {
        if (source) *source = {};
        return;
    }
    radio_controller_tick(adapter->controller, native, source, nullptr);
}
extern "C" void radio_adapter_vehicle(void* pointer, const RadioSource* source)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter && source) fm::native::full_runtime_vehicle(adapter->runtime, source);
}
extern "C" int radio_adapter_publish(void* pointer, const sr_state* state)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (!adapter || !state) return -1;
    fm::native::full_runtime_frame(adapter->runtime, state);
    return 0;
}
extern "C" int radio_adapter_command(void* pointer, uint32_t command)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_command(adapter->runtime, command) : -1;
}
extern "C" int radio_adapter_info(void* pointer, sr_info* info)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_info(adapter->runtime, info) : -1;
}
extern "C" int radio_adapter_playback(void* pointer, fm::native::PlaybackInfo* playback)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_playback(adapter->runtime, playback) : -1;
}
extern "C" size_t radio_adapter_artwork(void* pointer, uint64_t revision, unsigned char* bytes, size_t capacity)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_artwork(adapter->runtime, revision, bytes, capacity) : 0;
}
extern "C" size_t radio_adapter_artwork_rgba(
    void* pointer, uint64_t revision, unsigned char* bytes, size_t capacity, uint32_t* width, uint32_t* height)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter
        ? fm::native::full_runtime_artwork_rgba(adapter->runtime, revision, bytes, capacity, width, height)
        : 0;
}
extern "C" uint64_t radio_adapter_station(void* pointer)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? radio_controller_station(adapter->controller) : 0;
}
extern "C" uint64_t radio_adapter_settings(void* pointer)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? radio_controller_settings(adapter->controller) : 0;
}
extern "C" size_t radio_adapter_station_count(void* pointer)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? radio_controller_station_count(adapter->controller) : 0;
}
extern "C" void radio_adapter_station_entry(void* pointer, size_t index, uint32_t* hash,
                                            uint64_t* station, uint64_t* settings)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) radio_controller_station_entry(adapter->controller, index, hash, station, settings);
}
extern "C" void radio_adapter_pause(void* pointer, int paused)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_pause(adapter->runtime, paused != 0);
}
extern "C" void radio_adapter_input(void* pointer, const fm::native::InputPacket& packet, uint32_t flags)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_input(adapter->runtime, packet, flags);
}
extern "C" fm::native::MenuHeader radio_adapter_menu_header(void* pointer)
{
    fm::native::MenuHeader result{};
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_menu_header(adapter->runtime) : result;
}
extern "C" size_t radio_adapter_menu_rows(void* pointer, fm::native::MenuRow* rows, size_t capacity)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_menu_rows(adapter->runtime, rows, capacity) : 0;
}
extern "C" void radio_adapter_menu_open(void* pointer, int active)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_menu_open(adapter->runtime, active != 0);
}
extern "C" void radio_adapter_menu_tab(void* pointer, int tab)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_menu_tab(adapter->runtime, tab);
}
extern "C" void radio_adapter_menu_focus(void* pointer, unsigned pane_index)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_menu_focus(adapter->runtime, pane_index);
}
extern "C" void radio_adapter_menu_action(void* pointer, unsigned row, int value, uint32_t token, int command)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_menu_row_action(adapter->runtime, row, value, token, command);
}
extern "C" void radio_adapter_seek(void* pointer, int delta_ms)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (adapter) fm::native::full_runtime_seek(adapter->runtime, delta_ms);
}
extern "C" size_t radio_adapter_tracks(void* pointer, fm::native::TrackRow* rows, size_t capacity, fm::native::TrackListHeader* header)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_tracks(adapter->runtime, rows, capacity, header) : 0;
}
extern "C" int32_t radio_adapter_jump_track(void* pointer, int32_t station, int32_t index)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_jump_track(adapter->runtime, station, index) : -1;
}
extern "C" const char* radio_adapter_station_name(void* pointer)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    return adapter ? fm::native::full_runtime_station_name(adapter->runtime) : "Custom";
}
extern "C" void radio_adapter_destroy(void* pointer)
{
    auto* adapter = static_cast<Adapter*>(pointer);
    if (!adapter) return;
    fm::native::full_runtime_destroy(adapter->runtime);
    radio_controller_destroy(adapter->controller);
    delete adapter;
}
