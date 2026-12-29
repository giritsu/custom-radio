cmake_minimum_required(VERSION 3.20)
project(native_provider_tests CXX)

find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

add_library(native_providers STATIC
    ../src/youtube.cpp
    ../src/plex.cpp
    ../src/subsonic.cpp
    ../src/server_music.cpp
    ../src/platform/http.cpp
    ../src/platform/programs.cpp
)
target_compile_features(native_providers PUBLIC cxx_std_20)
target_compile_options(native_providers PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(native_providers PUBLIC CURL::libcurl Threads::Threads)

add_executable(native_subsonic_tests subsonic_test.cpp)
target_link_libraries(native_subsonic_tests PRIVATE native_providers)
add_executable(native_http_tests http_test.cpp)
target_link_libraries(native_http_tests PRIVATE native_providers)
add_executable(native_provider_runtime_tests provider_runtime_test.cpp)
target_link_libraries(native_provider_runtime_tests PRIVATE native_providers)

enable_testing()
add_test(NAME native_subsonic COMMAND native_subsonic_tests "${CMAKE_CURRENT_BINARY_DIR}/subsonic-fixture")
add_test(NAME native_http COMMAND native_http_tests)
add_test(NAME native_provider_runtime COMMAND native_provider_runtime_tests "${CMAKE_CURRENT_BINARY_DIR}/runtime-fixture")

find_package(PkgConfig REQUIRED)
pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(GDK_PIXBUF REQUIRED IMPORTED_TARGET gdk-pixbuf-2.0)
pkg_check_modules(TAGLIB REQUIRED IMPORTED_TARGET taglib)

add_library(native_media OBJECT
    ../src/spotify.cpp
    ../src/spotify_capture.cpp
    ../src/apple_music.cpp
    ../src/cover_art.cpp
    ../src/lyrics.cpp
    ../src/platform/http.cpp
    ../src/platform/media_lrc.cpp
    ../src/platform/media_mpris.cpp
    ../src/platform/media_pipewire.cpp
)
target_compile_features(native_media PUBLIC cxx_std_20)
target_compile_options(native_media PRIVATE -Wall -Wextra)
target_link_libraries(native_media PUBLIC CURL::libcurl PkgConfig::DBUS PkgConfig::PIPEWIRE
    PkgConfig::GDK_PIXBUF PkgConfig::TAGLIB Threads::Threads ${CMAKE_DL_LIBS})

add_executable(native_media_tests media_test.cpp $<TARGET_OBJECTS:native_media>)
target_compile_features(native_media_tests PRIVATE cxx_std_20)
target_link_libraries(native_media_tests PRIVATE native_media native_providers)
add_test(NAME native_media COMMAND native_media_tests "${CMAKE_CURRENT_BINARY_DIR}/media-fixture")

add_executable(native_beat_track_tests beat_track_test.cpp)
target_compile_features(native_beat_track_tests PRIVATE cxx_std_20)
target_include_directories(native_beat_track_tests PRIVATE ../src/platform)
target_link_libraries(native_beat_track_tests PRIVATE Threads::Threads)
add_test(NAME native_beat_track COMMAND native_beat_track_tests)

add_executable(native_vehicle_music_tests vehicle_music_test.cpp)
target_compile_features(native_vehicle_music_tests PRIVATE cxx_std_20)
target_include_directories(native_vehicle_music_tests PRIVATE ../src)
add_test(NAME native_vehicle_music COMMAND native_vehicle_music_tests)
add_executable(native_spotify_route_tests spotify_route_test.cpp)
target_compile_features(native_spotify_route_tests PRIVATE cxx_std_20)
target_include_directories(native_spotify_route_tests PRIVATE ../src)
add_test(NAME native_spotify_route COMMAND native_spotify_route_tests)
add_executable(native_parked_volume_tests parked_volume_test.cpp)
target_compile_features(native_parked_volume_tests PRIVATE cxx_std_20)
target_include_directories(native_parked_volume_tests PRIVATE ../src)
add_test(NAME native_parked_volume COMMAND native_parked_volume_tests)

add_executable(native_ad_break_tests ad_break_test.cpp)
target_compile_features(native_ad_break_tests PRIVATE cxx_std_20)
add_test(NAME native_ad_break COMMAND native_ad_break_tests)

add_executable(native_spotify_dialogue_tests spotify_dialogue_test.cpp)
target_compile_features(native_spotify_dialogue_tests PRIVATE cxx_std_20)
target_include_directories(native_spotify_dialogue_tests PRIVATE ../src)
add_test(NAME native_spotify_dialogue COMMAND native_spotify_dialogue_tests)

add_executable(native_stations_tests stations_test.cpp)
target_compile_features(native_stations_tests PRIVATE cxx_std_20)
target_include_directories(native_stations_tests PRIVATE ../src)
add_test(NAME native_stations COMMAND native_stations_tests)

add_executable(native_youtube_links_tests youtube_links_test.cpp ../src/native_sources.cpp ../src/menu_settings.cpp)
target_compile_features(native_youtube_links_tests PRIVATE cxx_std_20)
target_include_directories(native_youtube_links_tests PRIVATE ../src)
add_test(NAME native_youtube_links COMMAND native_youtube_links_tests)

add_executable(native_game_audio_hook_tests game_audio.cpp ../src/platform/game_audio.cpp)
target_compile_features(native_game_audio_hook_tests PRIVATE cxx_std_20)
target_include_directories(native_game_audio_hook_tests PRIVATE ../src ../src/platform)
target_link_libraries(native_game_audio_hook_tests PRIVATE Threads::Threads)
add_test(NAME native_game_audio_hook COMMAND native_game_audio_hook_tests)
