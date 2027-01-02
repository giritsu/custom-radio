# Credits and source provenance

Custom Radio for PengVIn is a native Linux port of **GTA6 Custom Radio** by
[kunaiss](https://github.com/kunaiss/GTA-6-Custom-Radio-Station), which is itself
the PC/VISE port of **GTA6-FM** by **mastersword64**. The PengVIn port is
maintained by **giritsu**.

The original upstream repository is preserved in [`upstream/`](upstream/) with
its own README, settings documentation, packaging files, third-party notices and
licenses. Only the native Linux moderation layer and compatibility changes are
new in this port.

| Resource | Author / project | How it was used | License / notice |
| --- | --- | --- | --- |
| [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) | kunaiss and contributors (v1.9.1 snapshot in `upstream/` + ported v1.9.2 features) | Original Windows VISE plugin, settings UI, radio engine, HUD, asset indexes, radio/YouTube/Plex/Subsonic/Spotify logic and documentation. Ported to PengVIn native Linux ABI and adapted for the PengVIn host environment. | **GPL-3.0-or-later** for the mod's own code (upstream commit `3e3dbe3`, text in [`upstream/LICENSE`](upstream/LICENSE)). Does not cover GTA VI game data or derived fingerprint indexes (`.lsix`), which belong to Rockstar Games / Take-Two Interactive. Included third-party components retain their own licenses (MinHook BSD 2-Clause, `dr_*`/`stb_vorbis` public domain/MIT, VISE SDK MIT, Barlow fonts OFL). |
| [GTA6-FM](https://github.com/mastersword64/GTA6-FM) | mastersword64 | Original PS5 mod whose radio-wheel approach, music player design and audio decoders GTA6 Custom Radio is built on. | Original project notice: provided as-is for educational and personal use. |
| [VISE](https://github.com/letilav0/VISE) | letilav0 and contributors | Windows script extender and SDK targeted by upstream GTA6 Custom Radio. The native settings adapter in `upstream/third_party/radio-native/` is GPL-3.0-or-later; VISE itself is installed separately and is not bundled. | MIT for VISE; the adapter's GPL-3.0-or-later license text is in `upstream/third_party/radio-native/LICENSE`. |
| PengVIn | PengVIn contributors | Native Linux title host and mod API this port runs on. The host program-helper ABI (network-enabled child processes) is used for yt-dlp/curl downloads and provider access. | See the PengVIn project and `sdk/pengvin-mod` in the community repository. |
| PengVIn mod SDK | PengVIn contributors | `vendor/pengvin-mod-v1/` is the current `pengvin_mod_entry` ABI v1.4 SDK (`pengvin-mod` 0.2.3) used directly across the port for host entry, hooks, HUD, input, actions, config UI and programs table. | GPL-3.0-or-later; the vendored crate declares the same license, with license text in the repository's root [`LICENSE`](LICENSE). |
| Audio decoders | David Reid (dr_mp3, dr_flac, dr_wav) and Sean Barrett (stb_vorbis) | Bundled in `upstream/src/` and `upstream/third_party/` by the original project; retained in the port. | Public domain / MIT-style licenses as stated in the original files. |
| Native settings adapter | GTA6 Custom Radio / VISE contributors | C++ menu/settings adaptation used by the original Windows build and referenced by the port. | GPL-3.0-or-later (`upstream/third_party/radio-native/LICENSE`). |
| MinHook | Tsuda Kageyu and contributors | Upstream Windows hook library, retained under `upstream/third_party/minhook/`. | BSD 2-Clause (`upstream/third_party/minhook/LICENSE.txt`). |
| Barlow fonts / menu theme | Upstream packaging | Fonts and menu theme in `upstream/package/plugins/gta6-custom-radio/`; retained with upstream notices, including OFL. | SIL Open Font License 1.1 and upstream notices. |
| yt-dlp, Deno, FFmpeg | yt-dlp, Deno and FFmpeg projects | Downloaded or invoked at runtime as external tools for YouTube / YouTube Music / SoundCloud support; not bundled in this repository. | Their respective upstream licenses. |
| Station logo icons | kunaiss / GTA6 Custom Radio (`port/assets/custom.png`, also copied to `icon.png` for the launcher's mod browser); brand marks for Spotify, Apple Music and TIDAL derived from [Simple Icons](https://github.com/simple-icons/simple-icons) (`port/assets/spotify.png`, `apple_music.png`, `tidal.png`) | The Custom Radio CUSTOM artwork is the default station/radio-off logo; the streaming-source icons identify the active Spotify/Apple Music/TIDAL source before a song cover is available, then the playing song's cover replaces the logo. | Custom artwork from upstream; Simple Icons is CC0 1.0 Universal. Brand names and marks belong to their owners. |

## Upstream contributors

The original GTA6 Custom Radio README credits:

| Contributor | Contribution |
| --- | --- |
| [mastersword64](https://github.com/mastersword64) | [GTA6-FM](https://github.com/mastersword64/GTA6-FM): the original PS5 mod this is built on |
| [letilav0](https://github.com/letilav0) | [VISE](https://github.com/letilav0/VISE): the script extender and SDK the mod runs on |
| [kunaiss](https://github.com/kunaiss) | GTA6 Custom Radio: the PC/VISE port |
| [gcardoso93](https://github.com/gcardoso93) | Song title and artist on the radio wheel, save-loading crash fix, YouTube HTTP 403 fix, faster start and scrubbing |
| [Switchbladd](https://github.com/Switchbladd) | Native Custom Radio Settings menu, control remapping, custom station logos, settings guide, controls/HUD, music-library management and audio improvements |
| [JaredWogan](https://github.com/JaredWogan) | In-game audio on runners that decode sound on their own threads |
| [Mbappinho](https://github.com/Mbappinho) | Fix for a crash when a media player returns an empty session |

## Trademarks and game files

GTA VI and its assets belong to their respective owners. This repository contains
only source code, SDK headers, build scripts, documentation and the original
upstream project files/asset indexes. It does not distribute game executables or
extracted game audio.
