#pragma once
#include <cstddef>
#include <cstdint>
namespace fm {
void game_feed_push(const std::int16_t*, std::size_t, unsigned, float);
void game_feed_flush();
long long game_feed_depth();
long long game_feed_hand_depth();
void game_feed_set_live(bool);
}
