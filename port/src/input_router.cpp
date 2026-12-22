#include "input_router.hpp"
#include "spotify.hpp"

#include <cmath>

namespace fm::input {
ControlRouter::Hold::Gesture ControlRouter::Hold::poll(std::uint16_t chord, bool has_tap, bool has_hold,
    std::uint64_t hold_ms, bool open, std::uint16_t pad, std::uint64_t now)
{
    const bool is_down = chord && (pad & chord) == chord && !(pad & XI_SHOULDERS & ~chord);
    Gesture gesture = none;
    if (!open) armed = false;
    if (is_down && !down) {
        since = now;
        fired = false;
        armed = open;
        if (armed && has_tap && !has_hold) gesture = tap;
    } else if (!is_down && down && armed && has_tap && has_hold && !fired) {
        gesture = tap;
    }
    if (is_down && armed && has_hold && !fired && now - since >= hold_ms) {
        fired = true;
        gesture = hold;
    }
    down = is_down;
    return gesture;
}

bool ControlRouter::hold_shared(std::uint16_t chord) const
{
    return chord && (chord == g_cfg.pad_wheel_pause || chord == g_cfg.pad_wheel_hold_next_source ||
        chord == g_cfg.pad_wheel_hold_prev_source || chord == g_cfg.pad_wheel_hold_repeat);
}

bool ControlRouter::pause_shares_repeat() const
{
    return g_cfg.pad_wheel_pause && g_cfg.pad_wheel_pause == g_cfg.pad_wheel_hold_repeat;
}

bool ControlRouter::anytime_pause(const Frame& frame)
{
    const auto chord = g_cfg.pad_pause;
    if (!chord) return false;
    if (chord != g_cfg.pad_wheel_hold_repeat)
        return (frame.pad & chord) == chord && (previous_pad_ & chord) != chord;
    const auto ms = static_cast<std::uint64_t>(std::lround(std::clamp(g_cfg.repeat_hold_seconds, 0.f, 10.f) * 1000));
    return anytime_pause_hold_.poll(chord, true, true, ms, true, frame.pad, frame.now_ms) == Hold::tap;
}

void ControlRouter::toggle_repeat()
{
    if (g_engine.media_source(g_engine.station_index())) {
        const bool on = !spotify_state().repeat;
        spotify_repeat(on, g_cfg.repeat_count);
        return;
    }
    const bool on = !g_engine.repeat();
    g_engine.set_repeat_count(g_cfg.repeat_count);
    g_engine.set_repeat(on);
}

int ControlRouter::adjust_volume(bool custom, int delta, std::uint64_t now, bool& changed)
{
    int& game = game_volume_;
    const int before = custom ? g_engine.volume() : game;
    if (custom) g_engine.change_volume(delta);
    else game = std::clamp(game + delta, 0, 100);
    const int level = custom ? g_engine.volume() : game;
    changed = level != before;
    if (changed) {
        auto& pending = custom ? custom_save_ : builtin_save_;
        pending = {};
        if (level != (custom ? g_cfg.volume : g_cfg.game_radio_volume)) pending.due = now + 550;
    }
    return level;
}

void ControlRouter::flush_volume(std::uint64_t now, bool force)
{
    if (!config_) return;
    auto persist = [&](PendingSave& pending, const char* key, int saved, int live) {
        if (!pending.due || (!force && now < pending.due)) return;
        if (saved == live) { pending = {}; return; }
        const auto error = config_->save_option(*menu::field(key), std::to_string(saved), std::to_string(live));
        if (error.empty()) { volume_error_.clear(); return; }
        volume_error_ = error;
        if (!force && error != "Changed outside the menu. Close and reopen." && ++pending.failures <= 2)
            pending.due = now + 1500;
        else pending = {};
    };
    persist(custom_save_, "volume", g_cfg.volume, g_engine.volume());
    persist(builtin_save_, "game_radio_volume", g_cfg.game_radio_volume, game_volume_);
}

Effects ControlRouter::tick(const Frame& frame, const Context& context)
{
    Effects effects;
    effects.paused = paused_;
    effects.volume = g_engine.volume();
    effects.game_volume = game_volume_;
    flush_volume(frame.now_ms);

    const bool allowed = context.focused && !context.game_paused && !context.settings_open;
    const bool ready = gate_enabled_ && allowed;
    gate_enabled_ = allowed;
    blocked_ = ready ? static_cast<std::uint16_t>(blocked_ & frame.pad) : frame.pad;
    const auto key_edge = [&](int vk) {
        return allowed && down(frame.keys, vk) && (vk <= 0 || vk >= 256 || !focused_keys_[static_cast<size_t>(vk)]);
    };
    const auto pad_edge = [&](std::uint16_t chord) {
        return chord && (frame.pad & chord) == chord && (previous_pad_ & chord) != chord;
    };
    const bool toggle = (key_edge(g_cfg.key_toggle) || pad_edge(g_cfg.pad_toggle)) && ready;
    const bool next = (key_edge(g_cfg.key_next) || pad_edge(g_cfg.pad_next)) && ready;
    const bool prev = (key_edge(g_cfg.key_prev) || pad_edge(g_cfg.pad_prev)) && ready;
    const bool pause = (key_edge(g_cfg.key_pause) || anytime_pause(frame)) && ready;
    const bool next_track = (key_edge(g_cfg.key_next_track) || pad_edge(g_cfg.pad_next_track)) && ready;
    const bool prev_track = (key_edge(g_cfg.key_prev_track) || pad_edge(g_cfg.pad_prev_track)) && ready;
    const bool vol_up = (key_edge(g_cfg.key_vol_up) || pad_edge(g_cfg.pad_vol_up)) && ready;
    const bool vol_down = (key_edge(g_cfg.key_vol_down) || pad_edge(g_cfg.pad_vol_down)) && ready;
    const bool shuffle = (key_edge(g_cfg.key_shuffle) || pad_edge(g_cfg.pad_shuffle)) && ready;
    const bool repeat_on_hold = g_cfg.pad_repeat && g_cfg.pad_repeat == g_cfg.pad_wheel_hold_repeat;
    const bool repeat = (key_edge(g_cfg.key_repeat) || (!repeat_on_hold && pad_edge(g_cfg.pad_repeat))) && ready;

    if (shuffle) {
        const bool before = g_cfg.shuffle;
        const bool next_shuffle = !before;
        if (config_ && menu::field("shuffle")) {
            const auto error = config_->save_option(
                *menu::field("shuffle"), before ? "1" : "0", next_shuffle ? "1" : "0");
            if (!error.empty()) {
                g_cfg.shuffle = next_shuffle;
                g_engine.set_shuffle(next_shuffle);
            }
        } else {
            g_cfg.shuffle = next_shuffle;
            g_engine.set_shuffle(next_shuffle);
        }
        effects.shuffle_changed = true;
    }
    if (repeat) {
        toggle_repeat();
        effects.repeat_changed = true;
    }
    if (toggle && !g_cfg.radio_off_mode) effects.toggle_custom = true;

    const bool speaker = context.playback == PlaybackContext::speaker;
    const bool wheel = context.playback == PlaybackContext::wheel;
    const bool menu = wheel || speaker;
    const bool selected_for_skip = context.custom_selected || speaker;
    const bool open = ready && menu && selected_for_skip;
    auto resume = [&] {
        if (!paused_) return;
        paused_ = false;
        effects.paused = false;
        effects.pause_changed = true;
        g_engine.set_playing(true);
    };
    if ((next || prev) && context.custom_selected && g_engine.visible_count() > 1) {
        if (next) g_engine.next_station(); else g_engine.prev_station();
        g_engine.request_media();
        resume();
        effects.source_changed = true;
    }
    if (pause && context.custom_selected) {
        paused_ = !paused_;
        effects.paused = paused_;
        effects.pause_changed = true;
        g_engine.set_playing(!paused_);
    }

    const auto ms = [](float seconds) {
        return static_cast<std::uint64_t>(std::lround(std::clamp(seconds, 0.f, 10.f) * 1000));
    };
    const auto partner_ms = [&](std::uint16_t chord) {
        return chord == g_cfg.pad_wheel_hold_repeat ? ms(g_cfg.repeat_hold_seconds)
            : chord == g_cfg.pad_wheel_pause ? ms(g_cfg.pause_hold_seconds) : ms(g_cfg.source_hold_seconds);
    };
    auto tap = [&](Hold& state, std::uint16_t chord) {
        return hold_shared(chord) && state.poll(chord, true, true, partner_ms(chord), open, frame.pad, frame.now_ms) == Hold::tap;
    };
    auto held = [&](Hold& state, std::uint16_t chord, std::uint64_t duration) {
        return state.poll(chord, false, true, duration, open, frame.pad, frame.now_ms) == Hold::hold;
    };
    const bool tap_next = tap(next_song_, g_cfg.pad_wheel_next_track);
    const bool tap_prev = tap(prev_song_, g_cfg.pad_wheel_prev_track);
    const bool held_next_source = held(next_source_, g_cfg.pad_wheel_hold_next_source, ms(g_cfg.source_hold_seconds));
    const bool held_prev_source = held(prev_source_, g_cfg.pad_wheel_hold_prev_source, ms(g_cfg.source_hold_seconds));
    bool held_pause = false, held_repeat = false;
    if (pause_shares_repeat()) {
        auto gesture = repeat_hold_.poll(g_cfg.pad_wheel_hold_repeat, true, true,
            ms(g_cfg.repeat_hold_seconds), open, frame.pad, frame.now_ms);
        held_pause = gesture == Hold::tap && g_cfg.pad_pause != g_cfg.pad_wheel_pause;
        held_repeat = gesture == Hold::hold;
    } else {
        held_pause = held(pause_hold_, g_cfg.pad_wheel_pause, ms(g_cfg.pause_hold_seconds)) &&
            g_cfg.pad_pause != g_cfg.pad_wheel_pause;
        held_repeat = held(repeat_hold_, g_cfg.pad_wheel_hold_repeat, ms(g_cfg.repeat_hold_seconds));
    }
    if (held_pause) {
        paused_ = !paused_;
        effects.paused = paused_;
        effects.pause_changed = true;
        g_engine.set_playing(!paused_);
    }
    if (held_repeat) {
        toggle_repeat();
        effects.repeat_changed = true;
    } else if (repeat_on_hold && ready && !open && pad_edge(g_cfg.pad_repeat)) {
        toggle_repeat();
        effects.repeat_changed = true;
    }

    auto wheel_track = [&](std::uint16_t chord) {
        return open && !hold_shared(chord) && pad_edge(chord) && !(frame.pad & XI_SHOULDERS & ~chord);
    };
    const int track_step = int((next_track && selected_for_skip) || tap_next || wheel_track(g_cfg.pad_wheel_next_track)) -
        int((prev_track && selected_for_skip) || tap_prev || wheel_track(g_cfg.pad_wheel_prev_track));

    // Trigger and keyboard seeking starts only on a newly confirmed wheel/speaker
    // press, blocks controls held before opening, then repeats every 250 ms.
    constexpr unsigned right = 1, left = 2, forward = 4, back = 8;
    const unsigned seek_down = (frame.right_trigger > 30 ? right : 0) | (frame.left_trigger > 30 ? left : 0) |
        (allowed && down(frame.keys, g_cfg.key_scrub_fwd) ? forward : 0) |
        (allowed && down(frame.keys, g_cfg.key_scrub_back) ? back : 0);
    int seek = 0;
    if (!open || !context.custom_active || paused_ || track_step) {
        seek_blocked_ = seek_down;
        seek_direction_ = 0;
    } else {
        seek_blocked_ &= seek_down;
        const unsigned pressed = seek_down & ~seek_blocked_;
        const int direction = int(bool(pressed & (right | forward))) - int(bool(pressed & (left | back)));
        if (!direction) seek_direction_ = 0;
        else if (direction != seek_direction_ || frame.now_ms >= seek_repeat_at_) {
            seek_direction_ = direction;
            seek_repeat_at_ = frame.now_ms + 250;
            const bool full = ((pressed & right) && frame.right_trigger > 200) ||
                ((pressed & left) && frame.left_trigger > 200);
            seek = direction * (full ? std::clamp(g_cfg.scrub_step, 1, menu::max_seek_step_seconds) : 1) * 1000;
        }
    }
    if (track_step) {
        if (track_step > 0) g_engine.next_track(); else g_engine.prev_track();
        effects.track_changed = true;
    } else if (seek) {
        g_engine.seek_by(seek);
        effects.seek_ms = seek;
    }

    const bool wheel_next = open && pad_edge(g_cfg.pad_wheel_source) &&
        !(frame.pad & XI_SHOULDERS & ~g_cfg.pad_wheel_source) && !hold_shared(g_cfg.pad_wheel_source);
    const bool any_source = wheel_next || held_next_source || held_prev_source;
    if (g_engine.visible_count() > 1 && any_source) {
        if (held_prev_source && !held_next_source && !wheel_next) g_engine.prev_station();
        else g_engine.next_station();
        g_engine.request_media();
        resume();
        effects.source_changed = true;
    }

    const auto held_wheel = [&](std::uint16_t chord) {
        return chord && !(blocked_ & chord) && (frame.pad & chord) == chord &&
            !(frame.pad & XI_SHOULDERS & ~chord);
    };
    const bool wheel_volume = g_cfg.wheel_volume && ready && menu;
    const bool up = wheel_volume && held_wheel(g_cfg.pad_wheel_vol_up);
    const bool down_volume = wheel_volume && held_wheel(g_cfg.pad_wheel_vol_down);
    const int direction = up == down_volume ? 0 : up ? 1 : -1;
    bool volume_step = false;
    if (direction != volume_direction_) {
        volume_direction_ = direction;
        volume_repeat_at_ = frame.now_ms + 450;
        volume_step = direction != 0;
    } else if (direction && frame.now_ms >= volume_repeat_at_) {
        volume_step = true;
        volume_repeat_at_ = frame.now_ms + 120;
    }
    if (volume_step) {
        bool changed = false;
        const int delta = direction * std::clamp(g_cfg.volume_step, 1, menu::max_wheel_volume_step);
        const int level = adjust_volume(context.custom_selected || speaker, delta, frame.now_ms, changed);
        effects.volume_changed = changed && (context.custom_selected || speaker);
        effects.game_volume_changed = changed && !(context.custom_selected || speaker);
        effects.volume = g_engine.volume();
        effects.game_volume = game_volume_;
        (void)level;
    }
    if (vol_up != vol_down) {
        bool changed = false;
        effects.volume = adjust_volume(true, vol_up ? 5 : -5, frame.now_ms, changed);
        effects.volume_changed = changed;
    }
    effects.paused = paused_;
    if (!effects.volume_changed) effects.volume = g_engine.volume();
    if (!effects.game_volume_changed) effects.game_volume = game_volume_;
    previous_pad_ = frame.pad;
    for (size_t i = 0; i < focused_keys_.size(); ++i)
        focused_keys_[i] = context.focused ? frame.keys[i] : 0;
    return effects;
}
} // namespace fm::input
