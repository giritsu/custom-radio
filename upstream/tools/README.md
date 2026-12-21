# Release data tools

The release zip contains both `custom-index.lsix` and `dj-index.lsix`. Put them beside
`radio.ini`. They contain compressed-audio fingerprints (pairs of CRC32 values), not audio.
The mod uses the checked-in data; you don't need Python or the research files to build or install it.

## Regenerating data for GTA VI 1.0.2.1

Run these from the repository root with your own input paths:

| Output | Command |
| --- | --- |
| Radio-item fingerprints (songs, talk, ads and jingles) | `python tools/make_song_index.py <audio.rpf> <catalog.json> package/plugins/gta6-custom-radio/custom-index.lsix` |
| Back Country DJ end-of-song line fingerprints | `python tools/make_dj_index.py <audio.rpf> package/plugins/gta6-custom-radio/dj-index.lsix` |
| Compiled station names, hashes and item lookup | `python tools/make_station_table.py <catalog.json> src/station_table.inc` |

`make_dj_index.py` only reads Back Country's end-of-song lines. The area once used for song intros
is the game's bank of vehicle horns and car alarms (steady tones, no speech), which made the mod mute
horns and alarms on Custom. `tools/dj-not-dj.txt` and `drop_dj_runs.py` can still leave out any single
recording that turns out not to be the DJ.

Use matching `audio.rpf` and `catalog.json` files. The song-index generator also needs the
research `song_index` module and its `native` helper on `PYTHONPATH`. The catalog and those
helpers are not included in this repository.

The tools read the game archive; they don't change it. A different game version needs a
matching catalog, updated DJ file locations and a separate plugin compatibility check.
