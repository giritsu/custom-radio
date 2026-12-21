#pragma once
#include "menu_settings_layout.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

namespace fm::menu {
constexpr unsigned gradient[] = {0x915187ff, 0x5f3c67ff, 0x503359ff, 0x432b4fff};
constexpr unsigned accent = 0xfd8ab4ff, ink = 0xf9f9f9ff, body = 0xe6e6e6ff;
constexpr unsigned muted = 0xc4afc7ff, meter_track = 0x604666ff, cursor_color = 0xf8f7ffff;
constexpr unsigned focus_fill = 0xf9f9f9ff, focus_ink=0x22222fff, stroke=0x24202bff;
constexpr float focus_w = .003f, focus_end = .36f;
constexpr unsigned mix_rgb(unsigned a, unsigned b, float t) {
    unsigned out = 0xff;
    for (int shift : {8, 16, 24}) {
        const float x = float((a >> shift) & 255), y = float((b >> shift) & 255);
        out |= unsigned(x + (y-x)*t + .5f) << shift;
    }
    return out;
}
constexpr unsigned stock_gradient(float x, float y) {
    const float p = std::clamp(.462f + .722f*(y-x),0.f,1.f);
    return p < .5f ? mix_rgb(gradient[0], gradient[1], p * 2)
         : p < .75f ? mix_rgb(gradient[1], gradient[2], (p - .5f) * 4)
                    : mix_rgb(gradient[2], gradient[3], (p - .75f) * 4);
}
inline constexpr float font_scales[]{.019f,stock::body_em/2160,stock::heading_em/2160,stock::tab_em/2160,.027f};
inline constexpr unsigned exit_ms = 200, tab_exit_ms=100;
inline constexpr unsigned row_delay=13, row_duration=158;
struct Motion {
    unsigned scene = 300, page = 500, exit_alpha = 255;
    bool operator==(const Motion &) const = default;
};
constexpr Motion stock_motion(unsigned long long now, unsigned long long opened, unsigned long long page,
                              unsigned long long exit_at = 0) {
    auto age = [](unsigned long long t, unsigned long long at, unsigned cap) {
        return !t ? cap : t < at ? 0 : (unsigned)std::min<unsigned long long>(t - at, cap);
    };
    const unsigned alpha = exit_at && now ? ((exit_ms-age(now,exit_at,exit_ms))*255+exit_ms/2)/exit_ms : 255;
    const auto frame=exit_at && now ? std::min(now,exit_at) : now;
    return {age(frame,opened,300),age(frame,page,500),alpha};
}
constexpr float list_age(Motion a, int index) {
    return std::clamp((float(a.page) - row_delay * (1 + index)) / row_duration, 0.f, 1.f);
}
constexpr float quad_out(float t) { return 1.f - (1.f - t) * (1.f - t); }
inline float row_offset(float p) {
    // Invert the stock cubic-bezier's x component before evaluating y.
    if (p <= 0 || p >= 1) return (p - 1.f) * (20.f / 2160);
    auto cubic = [](float x, float a, float b) {
        float u = 1.f - x;
        return 3.f*u*u*x*a + 3.f*u*x*x*b + x*x*x;
    };
    float lo=0.f, hi=1.f;
    for (int i=0;i<10;++i) {
        const float m=(lo+hi)*.5f;
        if (cubic(m,.28f,0.f)<p) lo=m; else hi=m;
    }
    return (cubic((lo+hi)*.5f,0.f,1.f)-1.f)*(20.f/2160);
}
}
