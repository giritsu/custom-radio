# Custom Radio

Add your own station to GTA VI's radio wheel. Custom Radio plays local music, YouTube and YouTube Music playlists, SoundCloud links, Plex, Subsonic servers (Navidrome, Gonic) and streaming apps (Spotify, Apple Music, TIDAL) through the game's radio, with the game's own car/world spatial audio when `game_sound` is on.

This is a native Linux PengVIn port of [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) by **kunaiss**, itself a PC/VISE port of **GTA6-FM** by **mastersword64**. The original upstream source is kept under [`upstream/`](upstream/).

## Port status and known limitations

> **This is a community Linux port, not the official Windows/VISE build.** The PengVIn native mod runs through a different ABI, audio path and system media integration than the upstream Windows/VISE version, so some features may be buggy or behave differently from the original. Please report issues with the relevant log lines instead of assuming Windows instructions apply unchanged.

- **It is not a 1:1 Windows build.** The upstream code was ported to PengVIn's native Linux mod ABI 1.4; platform pieces (game radio hooks, audio routing, overlay/menu drawing, media integration and networking) were rewritten or adapted for Linux.
- **Desktop media apps differ.** Spotify/Apple Music/TIDAL integration reads the player through the Linux media stack (MPRIS/PipeWire) instead of Windows media controls. Results depend on the desktop player, its MPRIS support and the running desktop session.
- **Network sources need PengVIn's host helper.** The game runs in a network-isolated namespace, so YouTube/YouTube Music/SoundCloud/Plex/Subsonic go through PengVIn's host program helper (`network = true`). If the helper is unavailable, those sources will not work even when `curl`, `ffmpeg` and internet access work in a terminal.
- **The game build is targeted.** Native hooks and `game_sound` mode are validated for GTA VI 1.0.2.1 on PengVIn; another title build or a different PengVIn version may break audio, radio text or HUD behavior.
- **Some features are best-effort.** Game-sound spatial audio, radio wheel/HUD detection, lyric fetching, cover art, streaming-app launch/control and YouTube preload/cache are areas where Linux differences can show up. Local files are the most predictable source when troubleshooting.
- **Upstream docs describe Windows behavior.** Files under [`upstream/`](upstream/) and upstream README/SETTINGS notes are useful references, but this README documents the PengVIn port.
- **Reporting a bug:** include the source type (local / YouTube / Spotify / Plex / Subsonic / `game_sound`), what happened, and the relevant lines from `~/.local/share/PengVIn/mods/.pengvin/logs/custom-radio.log` (for example `youtube:`, `game-sound:`, `subsonic:` or `plex:`). Remove tokens, passwords and personal paths before posting publicly.

## Install

- With the PengVIn community launcher, install **Custom Radio** from the Mods catalog and enable it in the Launcher **Mods** tab.
- From **GitHub Releases**, download the archive matching your distro (`ubuntu24`, `fedora`, or `arch`), extract it into `~/.local/share/PengVIn/mods/`:

  ```sh
  mkdir -p ~/.local/share/PengVIn/mods
  tar -xzf custom-radio-<version>-linux-<distro>.tar.gz -C ~/.local/share/PengVIn/mods/
  ```

  then enable **Custom Radio** in the Launcher **Mods** tab and start the game.
- To build manually from source, run `cargo build --release`, copy `mod.toml`, `target/release/libcustom_radio.so`, `LICENSE`, `README.md`, and `CREDITS.md` into `~/.local/share/PengVIn/mods/custom-radio/`, then enable **Custom Radio** in the Launcher **Mods** tab.
- The repository `mod.toml` ships with `abi = "1.4"`, `enabled = false` for packaging; the launcher or the user enables it locally. Keep `network = true` — YouTube / YouTube Music / SoundCloud / Plex / Subsonic need PengVIn's host program helper because the game runs inside a network-isolated namespace.
- All player data lives in the persistent mod data folder `mods/.pengvin/data/custom-radio/`: `music/`, `youtube.txt`, `radio.ini`, `config.ini`, `state.ini`, `plex.txt`, `subsonic.ini`, `tools/`, `cache/`, `artwork-cache/`. The launcher may replace or delete `mods/custom-radio/` on update/removal, so songs and links are deliberately kept out of the mod folder. On first run after upgrading from an older build, `music/` and `youtube.txt` beside `libcustom_radio.so` are moved into the data folder automatically.

## How to use

- Enable **Custom Radio** in the PengVIn Launcher **Mods** tab, then start the game.
- Get in a car, open the radio wheel and select **Custom**. While the wheel is open, switch sources, change songs, toggle shuffle/repeat and control volume with the controls shown in the wheel's controls box (keyboard source switching is Page Down / Page Up in the default layout; change it under **F2 → Controls**).
- Press **F2** (rebindable under PengVIn Hotkeys) or open **Pause → Settings → PengVIn → Mods → Custom Radio** for the full settings menu: sources, playback (including crossfade and equalizer), queue / track picker with live search, HUD, controls, appearance and advanced settings — navigable with keyboard, gamepad or mouse.
- Some settings are marked INI / restart (for example `game_sound`, station activation mode, controls presets and appearance settings); restart the game after changing those.

### Local music

- Put songs in `~/.local/share/PengVIn/mods/.pengvin/data/custom-radio/music/`. On a fresh install the folder is created automatically in the persistent data directory; an existing `music/` folder or symlink beside `libcustom_radio.so` from an earlier build is moved there on first run.
- To use a separate library, replace the `music` folder with a symlink, for example:

  ```sh
  ln -sfn /path/to/your/music ~/.local/share/PengVIn/mods/.pengvin/data/custom-radio/music
  ```

  You can point the symlink at any existing library, for example `~/Music`. If `music` is already a directory, move its contents or replace it with the symlink.
- Supported extensions: `.mp3`, `.flac`, `.wav`, `.ogg`, `.mp4`, `.m4a`, `.aac`, `.wma`. Subfolders are scanned recursively (up to 8 levels, up to 100,000 files) and changes are picked up while playing (about two seconds after copying/removing files).
- The F2 menu has **Music sources → Local Files** actions to open the folder, rescan, browse songs and remove songs (removed songs are moved to `music/removed-music/`).
- Cover art is read from the track's embedded tags, or from `cover.jpg/jpeg/png`, `folder.jpg/jpeg/png`, `front.jpg/png`, `albumart.jpg` or `albumartsmall.jpg` in the track's folder. YouTube songs without a picture of their own use their video thumbnail.
- Without a `logo.png` in the mod data folder, the radio wheel's station logo is made from the first song's cover (local folder/embedded picture, or the first YouTube song's picture) and kept as `logo-from-songs.jpg`. Put your own `logo.png` (or another file name in `custom_logo`) to override it.

### YouTube / YouTube Music / SoundCloud links

- Edit `~/.local/share/PengVIn/mods/.pengvin/data/custom-radio/youtube.txt`. Put one link per line; blank lines and lines starting with `#` or `;` are ignored. An optional `Name=` before the link names the source:

  ```text
  # YouTube Music playlist
  lawas=https://music.youtube.com/playlist?list=PL35IhPjkywSq7e2U5BrWNVf3IIjFh6i5Q
  Chill Mix=https://www.youtube.com/playlist?list=...
  https://www.youtube.com/watch?v=...
  SoundCloud Set=https://soundcloud.com/artist/sets/...
  ```

- Supported links: YouTube playlists, albums and single videos; YouTube Music playlists and albums; SoundCloud tracks, sets, artist tracks and artist likes pages. Each link becomes its own source on the Custom station. Switch to it with the source control shown on the radio wheel (Page Down / Page Up default, or `,` / `.` in some presets).
- You can also add a copied link from the settings menu: **F2 → Sources → YouTube Links → Add copied link**. After you select it, the menu asks for an optional **Link name** (leave it blank to use the YouTube title, or choose **Add without a name**); the name is saved as `Name = URL` in `youtube.txt`. Select a saved link → **Rename link** to change or clear its name later; in **Multiple stations** mode an auto-created station folder follows the link name unless you renamed that station in the **Stations** tab. Edits to `youtube.txt` are detected while the game runs (usually within one to two seconds); removing a link removes its source.
- Requirements for these sources: `ffmpeg` and `curl` on `PATH`, plus `network = true` in `mod.toml`. `ffmpeg` may also be placed at `mods/.pengvin/data/custom-radio/tools/ffmpeg` (checked before `PATH`, useful on Bazzite/SteamOS where Homebrew tools may not be on the game's `PATH`). On first use the mod downloads `yt-dlp` and Deno into `mods/.pengvin/data/custom-radio/tools/`; playback downloads are cached under `cache/` (default limit 2048 MiB, configurable under **Music sources → YouTube cache size**).
- If a link shows `Checking` or fails, check the log at `~/.local/share/PengVIn/mods/.pengvin/logs/custom-radio.log` for lines beginning with `youtube:` and ensure the log contains `host program helper connected` and `youtube: N song(s) in ...`.

### Internet radio streams (`streams.txt`)

- Edit `~/.local/share/PengVIn/mods/.pengvin/data/custom-radio/streams.txt`. Put one stream per line as `Name=https://...` (the name is optional); blank lines and lines starting with `#` or `;` are ignored. Restart the game after changing it.
- AAC, HLS (`.m3u8`) and MP3/ICY streams are played live through `ffmpeg` (`PATH` or `mods/.pengvin/data/custom-radio/tools/ffmpeg`). Each stream becomes its own source on the Custom station.

### Streaming apps, Plex and Subsonic

- **Spotify / Apple Music / TIDAL / Media app** are enabled under **F2 → Music sources** (`spotify`, `apple_music`, `tidal`, `media_app`). Start the matching desktop player first; the mod reads its song metadata and cover through the system media integration (MPRIS/PipeWire) and can launch the app when selected if **Open ... if closed** is enabled. **Media app** plays any other MPRIS player or browser tab (e.g. VLC, a music player, a web player) — pick the music in that app. While a source is active and before a song cover is available, the radio wheel shows that source's logo; radio off or the default Custom source shows the Custom Radio logo.
- **Song cover on the wheel** (`wheel_cover` under **Wheel & appearance**): `0` station logo only, `1` stations without their own logo (default), `2` every station. In **Multiple stations** mode only the currently playing station's tile shows the song cover; every other tile keeps its own logo (`logo.png` in its `stations/<folder>/`, or Custom's logo when it has none).
- **World radios**: with `world_genre=any`, `world_share` (or `car_share` / `place_share`) sets the chance that traffic cars and places pick Custom. `place_music=1` also lets clubs, bars and shops with one fixed station play Custom while no mission runs; a place keeps its station for the session, and hashes listed in `place_keep` stay untouched. **Double-tap Right** (`double_tap_custom`) tunes the radio to Custom when you double-tap D-pad Right in a vehicle; it acts only after sitting in the same car for two seconds and while the radio isn't retuning.
- **Club lights follow your music** (`club_lights`, under **World radios**, game sound): club light shows and dancers follow the calm/normal/wild parts and the beat of your songs instead of the copied game song's marks.
- **Ad breaks** (`ad_breaks`, 0–100 under **Playback & volume**, game sound): chance of a real game advert or news bulletin after a song, played by the game itself and followed by your next song.
- **Multiple stations** (`separate_stations`, under **Stations**; restart): Custom plays your local music folder and each enabled source (Spotify, Apple Music, TIDAL, Media app, every YouTube link, internet stream and Plex/Subsonic playlist) becomes its own named station on the radio wheel. A folder in `stations/` is a station of its own (put songs and an optional `logo.png` in it); without a logo the first song's cover is used for local folders, and other stations fall back to Custom's logo. Source stations get an auto-created folder under `stations/` with `source=` and `auto=1`, so they keep their number, logo and settings. Put a `logo.png` in a station folder and restart to give that station its own wheel picture. Every station has a permanent ID (`stations/used-ids.txt`), stored in its `station.ini`.
  - In **Stations**, **Multiple stations** is global; **Custom on the radio wheel** (`show_custom`) hides Custom immediately and stops world radios picking it (switch it back on to restore it); **Double-tap Right goes to** (`double_tap_station`) is `previous` or a station name/number. The tab lists all stations and lets you edit **Name**, **Shuffle**, **Volume**, **Show on the radio wheel**, **Position**, **Group**, and **World radios** (`world_genre`, `world_share`, per station; empty / `-1` inherit Custom's). Changes to hiding, position and group apply at the next start; the rest apply immediately. Values missing from a station's page inherit Custom's.
  - **Groups**: a folder in `stations/` with `group.ini` is one wheel station; its subfolders are member stations and the **source button** switches between them. A group has its own name, logo, number/position, volume/shuffle defaults and world radio settings. Set a station's **Group** on its page (or edit `move_to_group` in `station.ini`; `-` moves out) and restart.
  - App-backed stations are only offered to other radios while you are listening to them, and extra stations use the shared engine feed, so a world radio is only offered an extra station while that station is the one currently playing (PR #150-style gate). Upstream parity: the wheel window hook raises the list window from 30 to 112 entries, giving room for up to 89 extra stations; if the title signature is unavailable, the port keeps the safe 30-entry wheel and 7 extra stations. `station_limit` in `radio.ini` (0–89) can lower the number of stations put on the wheel; the rest stay listed in **Stations**.
  - Turn `separate_stations` off again to put everything back on Custom (the folders and settings are kept).
- **Spotify in the car / parked speaker**: `spotify_auto_car` selects Spotify on entering a vehicle (standalone own-player mode); `spotify_keep_pause` keeps a manual pause across cars; `spotify_exit_y` + `spotify_double_tap` keep Spotify playing near the parked car when you double-tap Y/Triangle as you exit (one tap if `spotify_double_tap=0`); `spotify_parked_seconds` stops it after a timer, and `spotify_door_muffle` cuts the volume with closed car doors. Volume fades with distance from the parked car and stops at `outside_range`. With game sound on, captured Spotify desktop audio plays through a local spatial speaker while parked (the game's readers of the inner ring are muted and resume from the parked cursor when you get back in); without capture the direct player path is used as fallback.
- **Spotify dialogue ducking** (Playback & volume): Spotify (direct, game-sound capture and parked speaker) lowers temporarily during speech, calls and cutscenes and returns afterwards. `spotify_dialogue_volume` (25%), `spotify_call_volume` (15%), `spotify_cutscene_volume` (20%); `spotify_fade_ms` (120), `spotify_hold_ms` (600), `spotify_recovery_ms` (900), and `speech_hold_ms` (3000, radio.ini) keep the volume steady between lines. Priority is call > cutscene > dialogue. Phone calls duck Spotify only; `pause_on_calls` is intentionally not included.
- **Plex**: fill in `mods/.pengvin/data/custom-radio/plex.txt` (`server=`, `token=`, optional `cache_mb=`) and put `*` for every playlist, `library` for the whole library, or one playlist name per line. Keep the token private. Restart the game after changing it.
- **Subsonic / Navidrome / Gonic**: fill in `mods/.pengvin/data/custom-radio/subsonic.ini` (`server=`, `username=`, `password=`, then `library=`, `shuffle=`, `playlist=`, `max_bitrate=`, `cache_mb=`). Use an `https://` address outside your home network and keep the file private. Restart the game after changing it.
- Plex and Subsonic keep their own download caches under `mods/.pengvin/data/custom-radio/cache/` and work through the same host network helper (`network = true`).

## Requirements

- PengVIn running GTA VI 1.0.2.1 (native Linux mod ABI).
- `ffmpeg` and `curl` on `PATH` for YouTube / YouTube Music / SoundCloud and internet-stream sources; `ffmpeg` is also picked up from `mods/.pengvin/data/custom-radio/tools/ffmpeg` when it is not on `PATH`. The first use downloads yt-dlp and Deno into the mod data folder. `network = true` in `mod.toml` is required so PengVIn's program helper can give the downloader network access; the game itself runs in an isolated network namespace.
- Local files, Plex and Subsonic work without YouTube tools. Spotify/Apple Music/TIDAL use the existing system media integration.

## Build and community packaging

From this folder:

```sh
cargo build --release --manifest-path Cargo.toml
```

The library is written to `target/release/libcustom_radio.so`. The standalone `[profile.quick]` is also defined, so the PengVIn community repository builds it with:

```sh
cargo build --profile quick --manifest-path custom-radio/Cargo.toml
```

For the PengVIn community mods repository:

- Put the full source tree in `custom-radio/`, including `upstream/` because `src/lib.rs` embeds `upstream/package/plugins/gta6-custom-radio/custom-index.lsix` and `dj-index.lsix` with `include_bytes!` at compile time. The community `build.sh` `stage_mod` excludes `upstream/`, `src/`, `port/`, etc. from the final package; it ships `mod.toml`, `libcustom_radio.so`, `LICENSE`, `README.md` and `icon.png`.
- Put `icon.png` in `custom-radio/` so the launcher's mod browser shows the Custom Radio logo (copy `port/assets/custom.png`).
- Add `"custom-radio"` to the root `Cargo.toml` workspace `exclude` list.
- Add `"custom-radio:libcustom_radio.so"` to the `STANDALONE_MODS` list in `build.sh`.
- Add a `catalog.json` entry with `"id": "custom-radio"`, `"name": "Custom Radio"`, `"library": "libcustom_radio.so"`, `"path": "custom-radio"`, `"workspace": false`, `"cxx": true`, `"category": "Audio"`, `"requires": []`, and the upstream URL `https://github.com/kunaiss/GTA-6-Custom-Radio-Station`.
- Keep the packaged `mod.toml` at `enabled = false` and `network = true`; note the `ffmpeg` / `curl` requirement and that it conflicts with other mods that add or replace radio stations (Spotify Radio, VISE radio mods, Nightwave Plaza Radio, YouTube Music Radio).

Build dependencies: C++20 compiler, `pkg-config`, Rust 1.100+, and required development packages for `dbus-1`, `libpipewire-0.3`, and `libcurl`. Optional development packages for `libavformat`/`libavcodec`/`libavutil`/`libswresample`, `gdk-pixbuf-2.0`, and `taglib` are auto-detected at build time; when absent, the mod automatically falls back to runtime `ffmpeg` decoding for M4A/MP4/AAC/WMA, direct JPEG/PNG cover passthrough, and built-in MP3/FLAC embedded cover parsing. Building from a clean checkout needs the Cargo registry available once for `cc` and `pkg-config` build dependencies.

## Troubleshooting

- Log file: `~/.local/share/PengVIn/mods/.pengvin/logs/custom-radio.log`. Debug logging is **off by default** for performance; enable **F2 → Advanced → Diagnostics → Debug logging** (or set `logging=1` in `radio.ini`) before reproducing an issue.
- YouTube sources: look for `host program helper connected`, `youtube: yt-dlp ready`, `youtube: deno ready`, `youtube: reading <url>` and `youtube: N song(s) in <url>`. Tools live in `mods/.pengvin/data/custom-radio/tools/`; `ffmpeg` can be on `PATH` or in that folder (`tools/ffmpeg`), and `curl` must be on `PATH`.
- Local music is not listed: confirm files use a supported extension, are readable, and are inside `mods/.pengvin/data/custom-radio/music/` (following symlinks). Use the F2 menu's rescan action after adding files if the watcher missed a change.
- Radio wheel shows no logo or the wrong source logo: confirm the installed `libcustom_radio.so` is from the latest build and the radio source is selected (radio off intentionally shows the Custom Radio logo).

## Credits

Original GTA6 Custom Radio by [kunaiss](https://github.com/kunaiss/GTA-6-Custom-Radio-Station). Built on GTA6-FM by [mastersword64](https://github.com/mastersword64/GTA6-FM) and VISE by [letilav0](https://github.com/letilav0/VISE). See [CREDITS.md](CREDITS.md) for the full provenance and contributor list.

PengVIn native Linux port by **giritsu**.

## License

This port and the upstream [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) codebase (licensed under GPL-3.0-or-later since upstream commit `3e3dbe3`) are free software under the **GNU General Public License v3.0 or later** (see [LICENSE](LICENSE)).

The license covers the mod's own code only, not GTA VI or anything derived from the game (such as game music, sounds, station/song data, names, logos, or song fingerprint index files like `.lsix`), which belong to Rockstar Games and Take-Two Interactive. No game executables or extracted game audio are included. Third-party components retain their own licenses under `upstream/` and `vendor/`; see [CREDITS.md](CREDITS.md).
