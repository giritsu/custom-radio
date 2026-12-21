// Real level worker, local PCM and a disposable measurement cache. No audio device or network.
#include "../src/tags.hpp"
static int check_menu_level_live(const fs::path& root) {
    const auto dir = root / L"level";
    fs::create_directory(dir);
    const auto cache = dir / L"loudness.txt";
    const std::string seeded = "L\t-21.00\t0.5000\t0\t0\tyt:already-measured\n";
    put(cache, seeded);
    const auto wave = dir / L"added-while-off.wav";
    {
        std::ofstream out(wave, std::ios::binary);
        auto le = [&](unsigned n, int bytes) { while (bytes--) { out.put(char(n & 255)); n >>= 8; } };
        constexpr int rate = 48000, samples = 2 * rate;
        out.write("RIFF",4); le(36+2*samples,4); out.write("WAVEfmt ",8); le(16,4); le(1,2);
        le(1,2); le(rate,4); le(2*rate,4); le(2,2); le(16,2); out.write("data",4); le(2*samples,4);
        for (int i=0; i<samples; ++i) le((i/24)%2 ? 4000u : unsigned(-4000),2);
    }
    fm::TrackTags tags;
    tags.rg_track = -3; tags.rg_album = -8;
    float db = 0;
    std::string why;
    auto gain = [&](fm::LevelConfig track, const fm::TrackTags* t) {
        return fm::level_gain(track, "yt:already-measured", t, &db, &why);
    };
    struct Stop { ~Stop(){ fm::level_stop(); } };
    {
        fm::level_start(nullptr, dir.wstring(), {false, -12, false}, {});
        Stop stop;
        REQUIRE(!gain(fm::level_track_config(), &tags));
        fm::level_add_files({wave.wstring()});
        fm::level_configure({true, -18, false});
        const auto first = fm::level_track_config();
        REQUIRE(gain(first, &tags) && db == -3);
        REQUIRE(gain(first, nullptr) && db == 3);
        fm::level_configure({true, -14, true});
        REQUIRE(gain(first, &tags) && db == -3);  // in-flight song (including late measurements) stays consistent
        const auto second = fm::level_track_config();
        REQUIRE(gain(second, &tags) && db == -4 && why.find("album") != std::string::npos);
        REQUIRE(gain(second, nullptr) && db == 7);
        // File added while off was measured on enable, without level_gain queuing it on demand.
        const auto key = fm::level_key_file(wave.wstring());
        for (int i=0; i<250 && get(cache).find(key) == std::string::npos; ++i) Sleep(20);
        REQUIRE(get(cache).find(key) != std::string::npos);
        REQUIRE(fm::level_gain(second, key, nullptr, &db, &why));
    }
    {
        fm::level_start(nullptr, dir.wstring(), {true, -18, false}, {wave.wstring()});
        Stop stop;
        const auto saved = get(cache);
        REQUIRE(gain(fm::level_track_config(), nullptr) && db == 3);
        fm::level_configure({false, -18, false});
        REQUIRE(!gain(fm::level_track_config(), nullptr));
        fm::level_configure({true, -10, false});
        REQUIRE(gain(fm::level_track_config(), nullptr) && db == 11);
        REQUIRE(fm::level_gain(fm::level_track_config(), fm::level_key_file(wave.wstring()), nullptr, &db, &why));
        REQUIRE(get(cache) == saved);
    }
    std::cout << "Loudness: next-track settings, background resume and cached gain passed.\n";
    return 0;
}
