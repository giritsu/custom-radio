fn env_disabled(var: &str) -> bool {
    println!("cargo:rerun-if-env-changed={var}");
    matches!(std::env::var(var).as_deref(), Ok("1") | Ok("true") | Ok("TRUE"))
}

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

    // Core libraries required for PengVIn host media, audio, and provider access.
    let core_libs = ["dbus-1", "libpipewire-0.3", "libcurl", "libcrypto"];
    let mut link_libs: Vec<&'static str> = Vec::new();
    let mut missing_core: Vec<(&'static str, String)> = Vec::new();
    for name in core_libs {
        match pkg_config::Config::new().cargo_metadata(false).probe(name) {
            Ok(library) => {
                for path in library.include_paths {
                    build.include(path);
                }
                link_libs.push(name);
            }
            Err(err) => missing_core.push((name, err.to_string())),
        }
    }
    if !missing_core.is_empty() {
        let names: Vec<_> = missing_core.iter().map(|(n, _)| *n).collect();
        let details: Vec<_> = missing_core
            .iter()
            .map(|(n, e)| format!("  - {n}: {e}"))
            .collect();
        panic!(
            "Custom Radio is missing required system development libraries: {}\n{}\n\n\
             Install the development packages for your distro and retry:\n\
             - Ubuntu / Debian / Mint: sudo apt install build-essential pkg-config libdbus-1-dev libpipewire-0.3-dev libcurl4-openssl-dev libssl-dev\n\
             - Fedora / Nobara:        sudo dnf install gcc-c++ pkgconf-pkg-config dbus-devel pipewire-devel libcurl-devel openssl-devel\n\
             - Arch / CachyOS:         sudo pacman -S base-devel pkgconf dbus pipewire curl openssl\n",
            names.join(", "),
            details.join("\n"),
        );
    }

    // Optional FFmpeg dev libraries (in-process M4A/MP4/AAC/WMA decoding).
    // When absent, MfAudioFile falls back to the runtime `ffmpeg` binary on PATH,
    // while MP3/FLAC/WAV/OGG use built-in decoders.
    let ffmpeg_libs = ["libavformat", "libavcodec", "libavutil", "libswresample"];
    let mut ffmpeg_probed = Vec::new();
    if !env_disabled("CUSTOM_RADIO_NO_FFMPEG") {
        for name in ffmpeg_libs {
            if let Ok(lib) = pkg_config::Config::new().cargo_metadata(false).probe(name) {
                ffmpeg_probed.push((name, lib));
            }
        }
    }
    if ffmpeg_probed.len() == ffmpeg_libs.len() {
        build.define("CUSTOM_RADIO_HAVE_FFMPEG", "1");
        for (name, lib) in ffmpeg_probed {
            for path in lib.include_paths {
                build.include(path);
            }
            link_libs.push(name);
        }
    } else {
        build.define("CUSTOM_RADIO_HAVE_FFMPEG", "0");
        println!(
            "cargo:warning=Custom Radio: FFmpeg dev headers (libavformat/libavcodec/libavutil/libswresample) not found; \
             using runtime ffmpeg CLI fallback for M4A/MP4/AAC/WMA (MP3/FLAC/WAV/OGG use built-in decoders)"
        );
    }

    // Optional GDK-Pixbuf dev library (downscaling cover art to 192x192).
    // When absent, raw JPEG/PNG cover bytes are passed straight through to PengVIn.
    let gdk_pixbuf = if env_disabled("CUSTOM_RADIO_NO_GDK_PIXBUF") {
        None
    } else {
        pkg_config::Config::new()
            .cargo_metadata(false)
            .probe("gdk-pixbuf-2.0")
            .ok()
    };
    if let Some(lib) = gdk_pixbuf {
        build.define("CUSTOM_RADIO_HAVE_GDK_PIXBUF", "1");
        for path in lib.include_paths {
            build.include(path);
        }
        link_libs.push("gdk-pixbuf-2.0");
    } else {
        build.define("CUSTOM_RADIO_HAVE_GDK_PIXBUF", "0");
        println!(
            "cargo:warning=Custom Radio: gdk-pixbuf-2.0 dev headers not found; \
             cover art will pass raw JPEG/PNG bytes directly to PengVIn"
        );
    }

    // Optional TagLib dev library (embedded cover art in M4A/OGG/Opus/MP3/FLAC).
    // When absent, a built-in parser still extracts embedded MP3 (ID3v2) and FLAC covers,
    // and folder/streaming covers remain unaffected.
    let taglib = if env_disabled("CUSTOM_RADIO_NO_TAGLIB") {
        None
    } else {
        pkg_config::Config::new()
            .cargo_metadata(false)
            .probe("taglib")
            .ok()
    };
    if let Some(lib) = taglib {
        build.define("CUSTOM_RADIO_HAVE_TAGLIB", "1");
        for path in lib.include_paths {
            build.include(path);
        }
        link_libs.push("taglib");
    } else {
        build.define("CUSTOM_RADIO_HAVE_TAGLIB", "0");
        println!(
            "cargo:warning=Custom Radio: taglib dev headers not found; \
             using built-in MP3/FLAC cover parser (folder & streaming cover art unaffected)"
        );
    }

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
    for name in link_libs {
        pkg_config::probe_library(name).expect("native dependency already checked");
    }
    println!("cargo:rustc-link-lib=stdc++");
}
