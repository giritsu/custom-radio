"""Fingerprint index (LSIX) of every radio sound in the game: songs, DJ, idents, ads, for all stations.

Custom can stream items from several radio stations. Index the first 64 packet pairs and then
sample every eighth packet so the plugin can recognize the game's radio audio on Custom.
Usage: python make_song_index.py <audio.rpf> <catalog.json> <out.lsix>
"""
import json
import struct
import sys
from pathlib import Path

from song_index import keys

archive, catalog_path, out = sys.argv[1:4]
stations = json.loads(Path(catalog_path).read_text(encoding='utf-8-sig'))['stations']
banks = sorted({row['awc_offset'] for data in stations.values() for rows in data['pools'].values() for row in rows})
index, skipped = {}, 0
with open(archive, 'rb') as f:
    for n, off in enumerate(banks, 1):
        try:
            seen = 0
            for i, k in enumerate(keys(f, off)):
                if k is None:
                    continue
                seen += 1
                if seen > 64 and i % 8:
                    continue
                index[k] = n
        except (KeyError, ValueError, IndexError, struct.error):
            skipped += 1
assert index and len(index) <= 2_000_000, len(index)
Path(out).write_bytes(b'LSIX' + struct.pack('<II', 1, len(index)) +
                      b''.join(struct.pack('<QI', k, v) for k, v in sorted(index.items())))
print(f'{len(stations)} stations, {len(banks)} banks ({skipped} unreadable, skipped); {len(index)} fingerprint pairs')
