fn main() {
    for path in ["backend", "include", "shared", "src", "port"] {
        println!("cargo:rerun-if-changed={path}");
    }
    let mut build = cc::Build::new();
    build
        .cpp(true)
        .std("c++20")
        .pic(true)
        .include("backend")
        .include("include")
        .include("shared")
        .include("src")
        .include("port/src")
        .include("port/third_party")
        .flag("-fvisibility=hidden")
        .flag("-pthread")
        .warnings(true);
    let libraries: Vec<_> = [
        "dbus-1",
        "libpipewire-0.3",
        "libcurl",
        "libcrypto",
        "libavformat",
        "libavcodec",
        "libavutil",
        "libswresample",
        "gdk-pixbuf-2.0",
        "taglib",
    ]
    .into_iter()
    .map(|name| {
        let library = pkg_config::Config::new()
            .cargo_metadata(false)
            .probe(name)
            .unwrap_or_else(|e| panic!("Custom Radio needs {name}: {e}"));
        for path in library.include_paths {
            build.include(path);
        }
        name
    })
    .collect();
    for source in [
        "src/radio_engine.cpp",
        "src/decoders_impl.c",
        "src/vorbis_impl.c",
        "src/mf_audio.cpp",
        "src/tags.cpp",
        "src/level.cpp",
        "src/loudness.cpp",
        "src/shell_tags.cpp",
        "src/youtube.cpp",
        "src/plex.cpp",
        "src/subsonic.cpp",
        "src/server_music.cpp",
        "src/spotify.cpp",
        "src/spotify_capture.cpp",
        "src/apple_music.cpp",
        "src/cover_art.cpp",
        "src/lyrics.cpp",
        "src/config.cpp",
        "src/input_router.cpp",
        "src/menu_settings.cpp",
        "src/menu_ui.cpp",
        "src/native_menu.cpp",
        "src/native_sources.cpp",
        "src/full_runtime.cpp",
        "src/platform/http.cpp",
        "src/platform/programs.cpp",
        "src/platform/audio_sink.cpp",
        "src/platform/game_audio.cpp",
        "src/platform/music_watch.cpp",
        "src/platform/media_lrc.cpp",
        "src/platform/media_mpris.cpp",
        "src/platform/media_pipewire.cpp",
    ] {
        build.file(format!("port/{source}"));
    }
    build
        .file("backend/personal.cpp")
        .file("src/controller.cpp")
        .file("src/controller_bridge.cpp")
        .compile("radio_backend");
    for name in libraries {
        pkg_config::probe_library(name).expect("native dependency already checked");
    }
    println!("cargo:rustc-link-lib=stdc++");
}
