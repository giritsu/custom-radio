"""make_dj_index.py <audio.rpf> <out.lsix>  - fingerprints of the DJ's own recordings (Back Country's end-of-song lines in audio.rpf).

Each recording is stored as 160-byte Opus packets, each preceded by its length (u16 = 160). Packets that
follow each other form chains; a key is crc32(previous packet) << 32 | crc32(packet), as the plugin computes
it while the game decodes. Value: 1 = the end-of-song lines. Read-only.

The second range used before (10700529664-10704420864, taken for song intros) is the game's bank of
vehicle horns and car alarms, not speech: every sound in it is a steady tone. It made the mod mute horns
and alarms on Custom (issue #13), so it's left out.
"""
import mmap
import struct
import sys
import zlib

archive, out = sys.argv[1:3]
FILES = {1: (4803571712, 4811153408)}

index = {}
with open(archive, 'rb') as f:
    m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    for tag, (start, end) in FILES.items():
        data = m[start:end]
        n = len(data)
        p = 0
        packets = chains = 0
        prev = None
        while p + 2 <= n:
            ln = data[p] | data[p + 1] << 8
            nxt = data[p + 162] | data[p + 163] << 8 if p + 164 <= n else -1
            if ln == 160 and p + 162 <= n and nxt in (160, 0):
                cur = zlib.crc32(data[p + 2:p + 162])
                if prev is not None:
                    index[(prev << 32) | cur] = tag
                else:
                    chains += 1
                prev = cur
                packets += 1
                p += 162
            else:
                prev = None
                p += 1
        print(f"end-of-song lines: {packets} packets in {chains} runs")
# Sounds that aren't the DJ but sit among its recordings (horn, alarm, siren): see dj-not-dj.txt.
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drop_dj_runs import drop, load_keys
not_dj = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dj-not-dj.txt')
if os.path.exists(not_dj):
    before = len(index)
    index = drop(index, load_keys(not_dj))
    print(f"dj-not-dj.txt: {before - len(index)} fingerprint pairs of other sounds left out")
with open(out, 'wb') as o:
    o.write(b'LSIX' + struct.pack('<II', 1, len(index)))
    for k in sorted(index):
        o.write(struct.pack('<QI', k, index[k]))
print(f"{len(index)} fingerprint pairs -> {out}")
