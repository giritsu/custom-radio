// SPDX-License-Identifier: GPL-3.0-or-later
// Ad and news breaks (#106), adapted from upstream's plugin state machine.
//
// After a song, now and then, the game itself plays one of its own adverts or a news
// bulletin on Custom. The engine holds the next song (and pauses Spotify), songs-only is
// lifted so the game's scheduler can pick non-song items from Custom's track table, the
// schedule is skipped through until a 40-120 s item comes up, then songs-only is put back
// and the break plays out before the held music carries on. All game/engine access goes
// through AdBreakActions so the state machine can be tested without the title.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <random>
#include <string>

namespace fm {

struct AdBreakActions {
    std::function<bool()> tuned;               // Custom is the player's car radio right now
    std::function<uint32_t()> item;            // AUDIO::GET_CURRENT_TRACK_SOUND_NAME
    std::function<float()> length;             // AUDIO::_GET_CURRENT_TRACK_DURATION
    std::function<float()> left;               // AUDIO::_GET_CURRENT_TRACK_TIME_REMAINING
    std::function<bool(float)> skip;           // AUDIO::_SKIP_RADIO_STATION_FORWARD
    std::function<void(bool)> songs_only;      // AUDIO::_SET_RADIO_STATION_MUSIC_ONLY
    std::function<void(bool)> hold;            // engine: hold next song / pause Spotify
    std::function<bool()> heard;               // Custom's music is being heard now
    std::function<void(const std::string&)> log;
};

class AdBreak {
public:
    enum class State { idle, searching, on_air, back };
    static constexpr float kItemMin = 40.f, kItemMax = 120.f, kSongMin = 100.f, kSkipMax = 7200.f;
    static constexpr double kSearchMax = 2.0, kBackMax = 4.0, kHeardNeed = 0.2, kUnheardMax = 0.7;
    static constexpr double kOnAirMax = 150.0;

    explicit AdBreak(std::uint64_t seed = 0)
        : rng_(seed ? seed : static_cast<std::uint64_t>(
                                        std::chrono::steady_clock::now().time_since_epoch().count()))
    {
    }

    void set_actions(AdBreakActions actions) { actions_ = std::move(actions); }
    void set_chance(int percent) { chance_ = std::clamp(percent, 0, 100); }
    State state() const { return state_; }
    bool active() const { return state_ != State::idle; }

    // Fresh game: stop holding anything and put the station back to songs only.
    void cancel()
    {
        if (state_ != State::idle) {
            if (actions_.songs_only) actions_.songs_only(true);
            if (actions_.hold) actions_.hold(false);
        }
        state_ = State::idle;
        time_ = wait_ = heard_ = unheard_ = 0.0;
        skips_ = 0;
        station_ = -1;
    }

    // One script tick. `allowed`: game sound active, player's car on Custom, game running;
    // `music_ready`: the natives needed to search and restore songs-only resolved.
    // `pos_s`/`len_s`: current song position/length; `seq`: now-playing sequence.
    void tick(double dt, bool allowed, double pos_s, double len_s, unsigned seq, bool music_ready)
    {
        dt = std::clamp(dt, 0.0, 0.25);
        time_ += dt;
        wait_ -= dt;
        if (state_ == State::searching) quiet_ = 0.2;
        else if (quiet_ > 0.0) quiet_ -= dt;

        switch (state_) {
        case State::idle: {
            if (!allowed || chance_ <= 0 || !music_ready) return;
            if (!(len_s >= 20.0) || pos_s <= 0.0 || len_s - pos_s > 1.0) return;
            if (seq == rolled_seq_) return;
            rolled_seq_ = seq;   // one roll per song, hit or miss
            if (static_cast<int>(rng_() % 100u) >= chance_) return;
            time_ = wait_ = heard_ = unheard_ = 0.0;
            skips_ = 0;
            last_item_ = actions_.item ? actions_.item() : 0u;
            if (actions_.hold) actions_.hold(true);
            if (actions_.songs_only) actions_.songs_only(false);
            if (actions_.log)
                actions_.log("break: on Custom: looking for an advert or the news");
            state_ = State::searching;
            return;
        }
        case State::searching: {
            if (!actions_.tuned || !actions_.tuned()) {
                if (actions_.log) actions_.log("break: dropped (the station isn't on in your car)");
                restore_idle();
                return;
            }
            if (actions_.item) {
                const std::uint32_t h = actions_.item();
                if (h && h != last_item_) {
                    last_item_ = h;
                    wait_ = 0.0;
                    const float len = actions_.length ? actions_.length() : 0.f;
                    if (len >= kItemMin && len <= kItemMax) {
                        const bool known = std::binary_search(std::begin(kKnownItems), std::end(kKnownItems), h);
                        if (actions_.log)
                            actions_.log(std::string("break: ") + (known ? "an advert" : "the news") +
                                         " on, after " + std::to_string(skips_) + " items and " +
                                         std::to_string(time_) + " s");
                        if (actions_.songs_only) actions_.songs_only(true);
                        state_ = State::on_air;
                        time_ = 0.0;
                        return;
                    }
                }
            }
            if (time_ > kSearchMax) {
                if (actions_.log)
                    actions_.log("break: none came up (" + std::to_string(skips_) + " items passed); on with the songs");
                if (actions_.songs_only) actions_.songs_only(true);
                if (actions_.hold) actions_.hold(false);
                state_ = State::back;
                time_ = heard_ = unheard_ = 0.0;
                return;
            }
            if (wait_ <= 0.0) do_skip();
            return;
        }
        case State::on_air: {
            if (!actions_.tuned || !actions_.tuned()) {
                if (actions_.log) actions_.log("break: you left the station");
            } else if (time_ > kOnAirMax) {
                if (actions_.log)
                    actions_.log("break: timed out after " + std::to_string(time_) + " s");
            } else if (actions_.item) {
                const std::uint32_t h = actions_.item();
                if (!h || h == last_item_) return;
                if (actions_.log)
                    actions_.log("break: over after " + std::to_string(time_) + " s");
            } else {
                return;
            }
            if (actions_.hold) actions_.hold(false);
            state_ = State::back;
            time_ = heard_ = unheard_ = 0.0;
            return;
        }
        case State::back:
        default: {
            const bool on_air_here = actions_.tuned && actions_.tuned();
            if (on_air_here && time_ < kBackMax && heard_ < kHeardNeed) {
                if (wait_ > 0.0) return;
                const float len = actions_.length ? actions_.length() : 0.f;
                const bool song = len >= kSongMin;
                const bool heard_now = song && actions_.heard && actions_.heard();
                if (heard_now) heard_ += dt;
                else {
                    heard_ = 0.0;
                    unheard_ += dt;
                }
                if (!song || unheard_ > kUnheardMax) do_skip();
                return;
            }
            if (actions_.log)
                actions_.log("break: back to your music after " + std::to_string(time_) + " s");
            state_ = State::idle;
            time_ = 0.0;
            station_ = -1;
            return;
        }
        }
    }

private:
    void restore_idle()
    {
        if (actions_.songs_only) actions_.songs_only(true);
        if (actions_.hold) actions_.hold(false);
        state_ = State::idle;
        time_ = wait_ = heard_ = unheard_ = 0.0;
        station_ = -1;
    }

    void do_skip()
    {
        const float left = actions_.left ? actions_.left() : 0.f;
        if (actions_.skip && left > 0.f && left < kSkipMax) actions_.skip(left + 0.2f);
        wait_ = 0.12;
        heard_ = unheard_ = 0.0;
        ++skips_;
    }

    AdBreakActions actions_;
    std::mt19937 rng_;
    State state_ = State::idle;
    int chance_ = 0, skips_ = 0, station_ = -1;
    unsigned rolled_seq_ = 0;
    std::uint32_t last_item_ = 0;
    double time_ = 0.0, wait_ = 0.0, heard_ = 0.0, unheard_ = 0.0, quiet_ = 0.0;

    static constexpr std::uint32_t kKnownItems[] = {
#include "known_items.inc"
    };
};

} // namespace fm
