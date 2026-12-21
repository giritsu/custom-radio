"""Writes station_table.inc (audio.rpf offset -> station/item/length) from the research catalog.json.

usage: python -I make_station_table.py <catalog.json> <station_table.inc>
"""
import json
import sys


def joaat(s):
    h = 0
    for c in s.lower().encode():
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


def main():
    d = json.load(open(sys.argv[1], encoding='utf-8'))
    names = sorted(d['stations'])
    rows = {}
    for si, n in enumerate(names):
        for pool in d['stations'][n]['pools'].values():
            for it in pool:
                off = it.get('awc_offset')
                if off is None:
                    continue
                title = (it.get('title') or it.get('role') or '')[:40]
                title = ''.join(ch if ch.isalnum() or ch in ' _-.' else '_' for ch in title)
                rows.setdefault(off, (si, title, it.get('role') or '', float(it.get('duration_s') or 0)))
    nl = chr(10)
    with open(sys.argv[2], 'w') as f:
        f.write('// Generated from catalog.json: audio.rpf offsets of each station item (sorted).' + nl)
        f.write('static const char* const kStationNames[] = {%s};' % ', '.join('"%s"' % n for n in names) + nl)
        f.write('static const uint32_t kStationHashes[] = {%s};' % ', '.join('0x%08Xu' % joaat(n) for n in names) + nl)
        f.write('struct CatItem { uint64_t off; uint8_t station; const char* title; const char* role; float seconds; };' + nl)
        f.write('static const CatItem kCatalog[] = {' + nl)
        for off in sorted(rows):
            si, t, r, sec = rows[off]
            f.write('{%dull, %d, "%s", "%s", %.2ff},' % (off, si, t, r, sec) + nl)
        f.write('};' + nl)
    print(len(names), 'stations,', len(rows), 'items; radio_mudclub =', names.index('radio_mudclub'))


if __name__ == '__main__':
    main()
