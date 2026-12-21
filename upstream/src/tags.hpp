// tags.hpp  --  read song title / artist from music file tags (no game code, no Windows code).
//
// Supported: MP3 (ID3v2.2/2.3/2.4, ID3v1), FLAC (Vorbis comment block), OGG Vorbis (comment
// header), WAV (RIFF LIST/INFO and an embedded "id3 " chunk), MP4 / M4A (iTunes-style ilst tags).
// Text comes back as UTF-8.
// Also reads ReplayGain values from the same tags.
#pragma once

#include <cstdio>
#include <limits>
#include <string>

namespace fm {

struct TrackTags {
    std::string title;
    std::string artist;
    // ReplayGain: dB to apply so the song (or its album) sits at the ReplayGain reference, -18 LUFS.
    // NaN when the file has no such tag. Read from REPLAYGAIN_TRACK_GAIN / REPLAYGAIN_ALBUM_GAIN
    // (ID3 TXXX frames, Vorbis comments) and R128_TRACK_GAIN / R128_ALBUM_GAIN (Opus, relative to -23 LUFS).
    float rg_track = std::numeric_limits<float>::quiet_NaN();
    float rg_album = std::numeric_limits<float>::quiet_NaN();
};

// Reads tags from an open file (any position; the file position is changed). Returns true if a
// title or an artist was found. Never throws; a damaged or truncated tag just yields nothing.
bool read_tags(FILE* f, TrackTags& out);

// "Artist - Title", "Title", or fallback (usually the file name) when the tags are empty.
std::string format_track(const TrackTags& t, const std::string& fallback);

} // namespace fm
