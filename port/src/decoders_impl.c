/* Single translation unit holding the implementations of the header-only decoders
 * that GTA6-FM ships in src/third_party (dr_mp3, dr_flac, dr_wav, stb_vorbis). */
/* Their files are opened so that Windows can still delete them while a song plays (share_open.h). */
#include "share_open.h"
#define _wfopen_s fm_wfopen_s

#define DR_MP3_IMPLEMENTATION
#include "../third_party/dr_mp3.h"

#define DR_FLAC_IMPLEMENTATION
#include "../third_party/dr_flac.h"

#define DR_WAV_IMPLEMENTATION
#include "../third_party/dr_wav.h"

