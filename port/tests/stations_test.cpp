#include "../src/stations.hpp"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace fm::stations;

int main()
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "custom-radio-stations-test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "Rock", ec);
    assert(write_key(dir / "Rock" / "station.ini", "name", "Classic Rock"));
    assert(write_key(dir / "Rock" / "station.ini", "volume", "70"));
    assert(write_key(dir / "Rock" / "station.ini", "id", "12"));
    assert(write_key(dir / "Rock" / "station.ini", "volume", "80"));
    assert(write_key(dir / "Rock" / "station.ini", "world_genre", "any"));
    assert(write_key(dir / "Rock" / "station.ini", "move_to_group", "-"));
    Config c = load_config(dir / "Rock", "Rock", false);
    assert(c.name == "Classic Rock");
    assert(c.id == 12);
    assert(c.volume == 80);
    assert(c.world_genre == "any");
    assert(c.move_to_group == "-");
    assert(c.shuffle == -1);
    assert(c.on_wheel);
    // Existing comments/keys survive an edit.
    assert(write_key(dir / "Rock" / "station.ini", "shuffle", "1"));
    {
        std::ifstream in(dir / "Rock" / "station.ini");
        std::string text((std::istreambuf_iterator<char>(in)), {});
        assert(text.find("name=Classic Rock") != std::string::npos);
        assert(text.find("shuffle=1") != std::string::npos);
    }
    Config reloaded = load_config(dir / "Rock", "Rock", false);
    assert(reloaded.shuffle == 1);
    assert(reloaded.volume == 80);
    assert(sanitize_folder("A/B:C*?") == "A_B_C__");
    assert(sanitize_folder("... ") == "Station");
    assert(normalize_source(" Stream: HTTPS://X ") == "stream:https://x");
    assert(source_key_for(1, "", false, false) == "spotify");
    assert(source_key_for(0, "https://s", true, false) == "stream:https://s");
    assert(source_key_for(0, "https://youtu.be/x", false, true) == "https://youtu.be/x");
    fs::remove_all(dir, ec);
    std::puts("stations_test: ok");
    return 0;
}
